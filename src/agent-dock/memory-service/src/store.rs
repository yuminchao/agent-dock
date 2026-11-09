use crate::{
    policy,
    protocol::MemoryError,
    reconcile,
    scope::{Actor, Context, Scope},
};
use codync_mem::{
    files::{self, Author, Cause, Change},
    rusqlite::{Connection, OptionalExtension, params},
};
use serde::{Deserialize, Serialize};
use std::{
    fs::{self, File, OpenOptions},
    io::{Read, Write},
    path::{Path, PathBuf},
    time::{SystemTime, UNIX_EPOCH},
};
type Result<T> = std::result::Result<T, MemoryError>;
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Document {
    pub content: String,
    pub version: u64,
}
pub struct Store {
    root: PathBuf,
    conn: Connection,
    _root_guards: Vec<File>,
    _db_guards: Vec<File>,
}
#[derive(Serialize, Deserialize)]
pub(crate) struct Journal {
    pub directory: String,
    pub bot: Option<String>,
    pub name: String,
    pub old_hash: String,
    pub old_version: u64,
    pub content: Option<String>,
    pub author: String,
    pub cause: String,
    pub source: Option<String>,
}
fn err<T>(_: T) -> MemoryError {
    MemoryError::Unavailable
}
fn now() -> i64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis() as i64
}
/// 逐层打开目录并保持禁止删除共享的句柄，拒绝 reparse point。
/// Args: root: 可信根；relative: 已验证相对目录。
/// Returns: 保持到事务结束的目录句柄。
/// Raises: InvalidPath 或 Unavailable。
pub(crate) fn guard(root: &Path, relative: &str) -> Result<Vec<File>> {
    let mut handles = Vec::new();
    let mut path = PathBuf::new();
    for c in root.components() {
        path.push(c);
        if path.is_dir() {
            handles.push(open_dir(&path)?);
        }
    }
    for c in relative.split('/').filter(|s| !s.is_empty()) {
        path.push(c);
        match fs::create_dir(&path) {
            Ok(()) => (),
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => (),
            Err(e) => return Err(err(e)),
        };
        handles.push(open_dir(&path)?);
    }
    Ok(handles)
}
fn open_dir(path: &Path) -> Result<File> {
    let m = fs::symlink_metadata(path).map_err(err)?;
    #[cfg(windows)]
    {
        use std::os::windows::fs::{MetadataExt, OpenOptionsExt};
        if m.file_attributes() & 0x400 != 0 {
            return Err(MemoryError::InvalidPath);
        }
        let f = OpenOptions::new()
            .read(true)
            .share_mode(3)
            .custom_flags(0x02000000 | 0x00200000)
            .open(path)
            .map_err(err)?;
        if f.metadata().map_err(err)?.file_attributes() & 0x400 != 0 {
            return Err(MemoryError::InvalidPath);
        }
        Ok(f)
    }
    #[cfg(not(windows))]
    {
        if m.file_type().is_symlink() {
            return Err(MemoryError::InvalidPath);
        }
        File::open(path).map_err(err)
    }
}
/// 逐层创建根目录，每次向下创建前固定已有祖先。
/// Args: root: 宿主指定绝对路径。
/// Returns: 禁止祖先被移走的句柄。
/// Raises: 非法重解析点或存储错误。
fn guard_create_root(root: &Path) -> Result<Vec<File>> {
    let mut path = PathBuf::new();
    let mut handles = Vec::new();
    for c in root.components() {
        path.push(c);
        if path.as_os_str().len() <= 3 {
            continue;
        }
        match fs::create_dir(&path) {
            Ok(()) => (),
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => (),
            Err(e) => return Err(err(e)),
        };
        handles.push(open_dir(&path)?);
    }
    Ok(handles)
}
/// 使用不跟随重解析点的文件句柄读取正文。
/// Args: path: 已固定父目录内的路径。
/// Returns: UTF-8 正文，文件不存在时为 None。
/// Raises: InvalidPath 或 Unavailable。
pub(crate) fn disk(path: &Path) -> Result<Option<String>> {
    match fs::symlink_metadata(path) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(err(e)),
        Ok(m) => {
            #[cfg(windows)]
            {
                use std::os::windows::fs::MetadataExt;
                if m.file_attributes() & 0x400 != 0 {
                    return Err(MemoryError::InvalidPath);
                }
            }
            if !m.is_file() || m.file_type().is_symlink() {
                return Err(MemoryError::InvalidPath);
            }
            let mut f = open_regular(path, false, false, false)?;
            let mut text = String::new();
            f.read_to_string(&mut text).map_err(err)?;
            Ok(Some(text))
        }
    }
}
pub(crate) fn digest(content: Option<&str>) -> String {
    content.map(files::hash).unwrap_or_default()
}
pub(crate) fn windows_device_name(name: &str) -> bool {
    let stem = name
        .split('.')
        .next()
        .unwrap_or_default()
        .to_ascii_uppercase();
    matches!(stem.as_str(), "CON" | "PRN" | "AUX" | "NUL")
        || (stem.len() == 4
            && (stem.starts_with("COM") || stem.starts_with("LPT"))
            && matches!(stem.as_bytes()[3], b'1'..=b'9'))
}
pub(crate) fn valid_name(name: &str) -> bool {
    files::valid_name(name) && name.split('/').all(|part| !windows_device_name(part))
}
impl Store {
    /// 打开宿主提供的隔离根目录并恢复未完成事务。
    /// Args: root: 应用提供的绝对根目录。
    /// Returns: 文件记忆服务。
    /// Raises: Busy、InvalidPath 或 Unavailable。
    pub fn new(root: PathBuf) -> Result<Self> {
        if !root.is_absolute() {
            return Err(MemoryError::InvalidPath);
        }
        let _g = guard_create_root(&root)?;
        let _lock = lock(&root)?;
        let db = root.join("memory.sqlite");
        let mut db_guards = vec![open_regular(&db, true, true, false)?];
        for suffix in ["-wal", "-shm", "-journal"] {
            let sidecar = root.join(format!("memory.sqlite{suffix}"));
            if sidecar.exists() {
                db_guards.push(open_regular(&sidecar, true, false, false)?);
            }
        }
        let conn = Connection::open(db).map_err(err)?;
        conn.busy_timeout(std::time::Duration::from_millis(500))
            .map_err(err)?;
        crate::vendor_bridge::migrate(&conn)?;
        conn.execute_batch("CREATE TABLE IF NOT EXISTS dock_forgetting (bot TEXT NOT NULL,name TEXT NOT NULL,fingerprint TEXT NOT NULL,source TEXT NOT NULL,isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1)),ctime INTEGER NOT NULL DEFAULT 0,mtime INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(bot,name,fingerprint,source));").map_err(err)?;
        reconcile::recover(&root, &conn)?;
        Ok(Self {
            root,
            conn,
            _root_guards: _g,
            _db_guards: db_guards,
        })
    }
    /// 验证名称与连接作用域，并固定目标所有父目录。
    /// Args: ctx: 可信身份；scope/name: 请求目标。
    /// Returns: 数据库键、目录、文件路径与父目录句柄。
    /// Raises: InvalidPath、Forbidden 或 Unavailable。
    fn target(
        &self,
        ctx: &Context,
        scope: &Scope,
        name: &str,
    ) -> Result<(Option<String>, String, PathBuf, Vec<File>)> {
        if !valid_name(name) {
            return Err(MemoryError::InvalidPath);
        }
        let (bot, _) = scope.resolve(ctx)?;
        let directory = crate::scope::document_directory(bot.as_deref(), name)?;
        let guards = guard(&self.root, &directory)?;
        let path = self
            .root
            .join(&directory)
            .join(name.rsplit('/').next().unwrap());
        Ok((bot, directory, path, guards))
    }
    /// 读取前核对磁盘，将外部修改记录为手动版本。
    /// Args: ctx: 绑定身份；scope: 层；name: Markdown 名称。
    /// Returns: 正文与全局版本；从未存在的文件版本为零。
    /// Raises: 路径、作用域、锁或存储错误。
    pub fn read(&mut self, ctx: &Context, scope: Scope, name: &str) -> Result<Document> {
        let _l = lock(&self.root)?;
        reconcile::recover(&self.root, &self.conn)?;
        let (b, _, p, _g) = self.target(ctx, &scope, name)?;
        self.observe(b.as_deref(), name, &p)
    }
    /// 核对磁盘指纹并将不同内容作为 Computer 版本导入。
    /// Args: bot/name: 目标身份；path: 已固定父目录内文件。
    /// Returns: 磁盘正文及对应版本。
    /// Raises: 存储不可用或路径非法。
    fn observe(&self, bot: Option<&str>, name: &str, path: &Path) -> Result<Document> {
        let content = disk(path)?;
        let old = files::get(&self.conn, bot, name).map_err(err)?;
        let hash = digest(content.as_deref());
        if old.as_ref().map(|v| v.hash.as_str()).unwrap_or("") != hash {
            let j = Journal {
                directory: String::new(),
                bot: bot.map(str::to_owned),
                name: name.into(),
                old_hash: old.as_ref().map(|v| v.hash.clone()).unwrap_or_default(),
                old_version: old.map(|v| v.version as u64).unwrap_or(0),
                content: content.clone(),
                author: "computer".into(),
                cause: "edit".into(),
                source: None,
            };
            record(&self.conn, &j, observed_time(path)?)?;
        }
        let version = files::get(&self.conn, bot, name)
            .map_err(err)?
            .map(|v| v.version as u64)
            .unwrap_or(0);
        Ok(Document {
            content: content.unwrap_or_default(),
            version,
        })
    }
    /// 以预期版本提交正文，冲突时保留磁盘原文。
    /// Args: ctx: 绑定身份；scope/name: 目标；expected: 已读版本；content: 正文。
    /// Returns: 新正文与版本。
    /// Raises: Conflict、Forbidden、InvalidPath 或存储错误。
    pub fn write(
        &mut self,
        ctx: &Context,
        scope: Scope,
        name: &str,
        expected: u64,
        content: &str,
    ) -> Result<Document> {
        self.change(ctx, scope, name, expected, Some(content), Cause::Edit, None)
    }
    /// 携带可信适配器来源提交正文，来源不参与身份提升。
    /// Args: source: 宿主提供的稳定来源；其余参数同 write。
    /// Returns: 新版本。
    /// Raises: 遗忘来源、权限、版本或存储错误。
    pub fn write_with_source(
        &mut self,
        ctx: &Context,
        scope: Scope,
        name: &str,
        expected: u64,
        content: &str,
        source: &str,
    ) -> Result<Document> {
        self.change(
            ctx,
            scope,
            name,
            expected,
            Some(content),
            Cause::Edit,
            Some(source),
        )
    }
    /// 删除并保留规范化指纹与来源抑制信息。
    /// Args: ctx: 身份；scope/name: 目标；expected: 当前版本。
    /// Returns: 空值。
    /// Raises: 权限、版本或存储错误。
    pub fn delete(&mut self, ctx: &Context, scope: Scope, name: &str, expected: u64) -> Result<()> {
        self.change(ctx, scope, name, expected, None, Cause::Delete, None)
            .map(|_| ())
    }
    /// 查询目标的历史版本，不跨作用域。
    /// Args: ctx: 身份；scope/name: 目标。
    /// Returns: 新版本优先的完整版本记录。
    /// Raises: 路径、权限或存储错误。
    pub fn versions(
        &mut self,
        ctx: &Context,
        scope: Scope,
        name: &str,
    ) -> Result<Vec<files::Version>> {
        let _l = lock(&self.root)?;
        reconcile::recover(&self.root, &self.conn)?;
        let (b, _, p, _g) = self.target(ctx, &scope, name)?;
        self.observe(b.as_deref(), name, &p)?;
        files::versions(&self.conn, b.as_deref(), name, usize::MAX).map_err(err)
    }
    /// 恢复旧版本，仍执行当前身份保护与版本校验。
    /// Args: expected: 当前版本；version: 要恢复的版本；其余参数为目标及身份。
    /// Returns: 新版本。
    /// Raises: 无此目标版本、权限、冲突或存储错误。
    pub fn restore(
        &mut self,
        ctx: &Context,
        scope: Scope,
        name: &str,
        expected: u64,
        version: u64,
    ) -> Result<Document> {
        let (bot, _) = scope.resolve(ctx)?;
        let v = files::version(&self.conn, version as i64)
            .map_err(err)?
            .ok_or(MemoryError::InvalidDocument)?;
        if v.bot != bot || v.name != name {
            return Err(MemoryError::Forbidden);
        }
        let source: Option<String> = self
            .conn
            .query_row(
                "SELECT source FROM dock_sources WHERE version=?1",
                [v.id],
                |r| r.get(0),
            )
            .optional()
            .map_err(err)?;
        self.change(
            ctx,
            scope,
            name,
            expected,
            v.content.as_deref(),
            Cause::Restore,
            source.as_deref(),
        )
    }
    /// 以磁盘核对后的正文导出给宿主，由宿主选择保存位置。
    /// Args: ctx/scope/name: 目标与身份。
    /// Returns: UTF-8 正文字节。
    /// Raises: 与 read 相同。
    pub fn export(&mut self, ctx: &Context, scope: Scope, name: &str) -> Result<Vec<u8>> {
        self.read(ctx, scope, name).map(|d| d.content.into_bytes())
    }
    /// 在单写者锁下执行校验、持久日志、原子替换和元数据提交。
    /// Args: 所有参数来自可信连接和写入请求。
    /// Returns: 已核对的新正文与版本。
    /// Raises: 冲突时保留两份正文；其他权限及持久化错误有界返回。
    #[allow(clippy::too_many_arguments)]
    fn change(
        &mut self,
        ctx: &Context,
        scope: Scope,
        name: &str,
        expected: u64,
        content: Option<&str>,
        cause: Cause,
        source: Option<&str>,
    ) -> Result<Document> {
        let _l = lock(&self.root)?;
        reconcile::recover(&self.root, &self.conn)?;
        let (bot, directory, path, _guards) = self.target(ctx, &scope, name)?;
        let before = self.observe(bot.as_deref(), name, &path)?;
        if before.version != expected {
            return Err(MemoryError::Conflict);
        }
        let history = files::versions(&self.conn, bot.as_deref(), name, usize::MAX).map_err(err)?;
        let protected = history
            .iter()
            .find(|v| v.author.is_users())
            .and_then(|v| v.content.as_deref());
        policy::check(ctx.actor, protected, content)?;
        if ctx.actor != Actor::User {
            for fact in content
                .unwrap_or_default()
                .lines()
                .chain(std::iter::once(content.unwrap_or_default()))
            {
                let blocked:bool=self.conn.query_row("SELECT EXISTS(SELECT 1 FROM dock_forgetting WHERE bot=?1 AND isvalid=1 AND (fingerprint=?2 OR (source<>'' AND source=?3)))",params![bot.as_deref().unwrap_or(""),fingerprint(fact),source.unwrap_or("")],|r|r.get(0)).map_err(err)?;
                if blocked {
                    return Err(MemoryError::Forbidden);
                }
            }
        }
        let j = Journal {
            directory,
            bot: bot.clone(),
            name: name.into(),
            old_hash: files::get(&self.conn, bot.as_deref(), name)
                .map_err(err)?
                .map(|f| f.hash)
                .unwrap_or_default(),
            old_version: before.version,
            content: content.map(str::to_owned),
            author: match ctx.actor {
                Actor::User => "user",
                Actor::Agent => "bot",
                Actor::Organizer => "dream",
            }
            .into(),
            cause: match cause {
                Cause::Delete => "delete",
                Cause::Restore => "restore",
                _ => "edit",
            }
            .into(),
            source: source.map(str::to_owned),
        };
        reconcile::commit(&self.root, &self.conn, &j, &path)?;
        self.observe(j.bot.as_deref(), name, &path)
    }
}
pub(crate) fn fingerprint(content: &str) -> String {
    files::hash(
        &content
            .split_whitespace()
            .collect::<Vec<_>>()
            .join(" ")
            .to_lowercase(),
    )
}
/// 获取磁盘修改时间，保留上游观察时间语义。
/// Args: path: 已固定父目录内路径。
/// Returns: UTC 毫秒；已删除文件为零。
/// Raises: 无法读取元数据时返回 Unavailable。
pub(crate) fn observed_time(path: &Path) -> Result<i64> {
    match fs::metadata(path) {
        Ok(m) => Ok(m
            .modified()
            .map_err(err)?
            .duration_since(UNIX_EPOCH)
            .map_err(err)?
            .as_millis() as i64),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(0),
        Err(e) => Err(err(e)),
    }
}
/// 原子提交版本、来源和遗忘元数据，不以数据库正文覆盖磁盘。
/// Args: conn: 连接；j: 已授权日志；observed: 实际磁盘修改时间（删除为零）。
/// Returns: 空值。
/// Raises: 失败时回滚所有元数据并返回 Unavailable。
pub(crate) fn record(conn: &Connection, j: &Journal, observed: i64) -> Result<()> {
    let tx = conn.unchecked_transaction().map_err(err)?;
    let t = now();
    if j.content.is_none() {
        if let Some(old) = files::current(&tx, j.bot.as_deref(), &j.name).map_err(err)? {
            let versions =
                files::versions(&tx, j.bot.as_deref(), &j.name, usize::MAX).map_err(err)?;
            let mut sources: Vec<String> = Vec::new();
            for v in versions {
                let source: Option<String> = tx
                    .query_row(
                        "SELECT source FROM dock_sources WHERE version=?1",
                        [v.id],
                        |r| r.get(0),
                    )
                    .optional()
                    .map_err(err)?;
                if let Some(s) = source {
                    sources.push(s);
                }
            }
            sources.push(String::new());
            for s in sources {
                for fact in old
                    .lines()
                    .filter(|s| !s.trim().is_empty())
                    .chain(std::iter::once(old.as_str()))
                {
                    tx.execute("INSERT INTO dock_forgetting(bot,name,fingerprint,source,isvalid,ctime,mtime) VALUES(?1,?2,?3,?4,1,?5,?5) ON CONFLICT(bot,name,fingerprint,source) DO UPDATE SET isvalid=1,mtime=excluded.mtime",params![j.bot.as_deref().unwrap_or(""),j.name,fingerprint(fact),s,t]).map_err(err)?;
                }
            }
        }
    } else if j.author == "user" {
        for fact in j
            .content
            .as_deref()
            .unwrap_or_default()
            .lines()
            .chain(std::iter::once(j.content.as_deref().unwrap_or_default()))
        {
            tx.execute(
            "UPDATE dock_forgetting SET isvalid=0,mtime=?3 WHERE bot=?1 AND name=?2 AND fingerprint=?4",
            params![j.bot.as_deref().unwrap_or(""), j.name, t,fingerprint(fact)],
        )
        .map_err(err)?;
        }
    }
    let v = files::record(
        &tx,
        &Change {
            bot: j.bot.as_deref(),
            name: &j.name,
            content: j.content.as_deref(),
            author: match j.author.as_str() {
                "user" => Author::User,
                "bot" => Author::Bot,
                "dream" => Author::Dream,
                _ => Author::Computer,
            },
            author_bot: j.bot.as_deref(),
            cause: match j.cause.as_str() {
                "delete" => Cause::Delete,
                "restore" => Cause::Restore,
                _ => Cause::Edit,
            },
            message: j.source.as_deref(),
            mtime: observed,
            size: j.content.as_ref().map_or(0, |s| s.len() as u64),
        },
        t,
        0,
    )
    .map_err(err)?;
    if let Some(s) = &j.source {
        tx.execute(
            "INSERT INTO dock_sources(version,source,isvalid,ctime,mtime) VALUES(?1,?2,1,?3,?3)",
            params![v.id, s, t],
        )
        .map_err(err)?;
    }
    tx.commit().map_err(err)
}
fn disk_regular(path: &Path) -> Result<()> {
    let m = fs::symlink_metadata(path).map_err(err)?;
    if m.file_type().is_symlink() || !m.is_file() {
        return Err(MemoryError::InvalidPath);
    }
    #[cfg(windows)]
    {
        use std::os::windows::fs::MetadataExt;
        if m.file_attributes() & 0x400 != 0 {
            return Err(MemoryError::InvalidPath);
        }
    }
    Ok(())
}
/// 获取根目录级 Windows 排他写入协调句柄。
/// Args: root: 宿主提供的根目录。
/// Returns: 释放即解锁的文件句柄。
/// Raises: Busy 或 InvalidPath。
fn lock(root: &Path) -> Result<File> {
    let p = root.join("writer.lock");
    if p.exists() {
        disk_regular(&p)?;
    }
    let mut o = OpenOptions::new();
    o.write(true).create(true).truncate(false);
    #[cfg(windows)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        o.share_mode(0).custom_flags(0x00200000);
    }
    let f = o.open(p).map_err(|_| MemoryError::Busy)?;
    check_regular(&f)?;
    Ok(f)
}
/// 新建并同步持久文件，拒绝覆盖已有恢复材料。
/// Args: path: 受控内部路径；bytes: 完整内容。
/// Returns: 空值。
/// Raises: Unavailable；不删除未完成的材料。
pub(crate) fn durable(path: &Path, bytes: &[u8]) -> Result<()> {
    let mut f = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(path)
        .map_err(err)?;
    check_regular(&f)?;
    f.write_all(bytes).map_err(err)?;
    f.sync_all().map_err(err)
}
/// 验证实际打开句柄为普通、无重解析且单链接的文件。
/// Args: file: 已打开句柄，不依据先前路径元数据作授权。
/// Returns: 空值。
/// Raises: InvalidPath 或 Unavailable。
fn check_regular(file: &File) -> Result<()> {
    let m = file.metadata().map_err(err)?;
    if !m.is_file() {
        return Err(MemoryError::InvalidPath);
    }
    #[cfg(windows)]
    {
        use std::os::windows::{fs::MetadataExt, io::AsRawHandle};
        if m.file_attributes() & 0x400 != 0 {
            return Err(MemoryError::InvalidPath);
        }
        use windows_sys::Win32::Storage::FileSystem::{
            BY_HANDLE_FILE_INFORMATION, GetFileInformationByHandle,
        };
        let mut information: BY_HANDLE_FILE_INFORMATION = unsafe { std::mem::zeroed() };
        if unsafe { GetFileInformationByHandle(file.as_raw_handle(), &mut information) } == 0 {
            return Err(MemoryError::Unavailable);
        }
        if information.nNumberOfLinks != 1 {
            return Err(MemoryError::InvalidPath);
        }
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        if m.nlink() != 1 {
            return Err(MemoryError::InvalidPath);
        }
    }
    Ok(())
}
/// 无重解析打开后核对真实文件句柄，并保持删除共享策略。
/// Args: path: 受控路径；write/create: 打开权限；share_delete: 内部重命名是否需要共享删除。
/// Returns: 已验证的单链接普通文件句柄。
/// Raises: InvalidPath 或 Unavailable，绝不截断既有文件。
pub(crate) fn open_regular(
    path: &Path,
    write: bool,
    create: bool,
    share_delete: bool,
) -> Result<File> {
    let mut options = OpenOptions::new();
    options
        .read(true)
        .write(write)
        .create(create)
        .truncate(false);
    #[cfg(windows)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        options
            .custom_flags(0x00200000)
            .share_mode(if share_delete { 7 } else { 3 });
    }
    #[cfg(not(windows))]
    let _ = share_delete;
    let file = options.open(path).map_err(err)?;
    check_regular(&file)?;
    Ok(file)
}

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

/// 判断单行文本是否为需要受遗忘表保护的真实事实行（跳过空行、分隔线与纯 Markdown 标题行）。
/// Args: line 为候选文本行。Returns: 是否纳入遗忘保护。
pub(crate) fn is_forgetting_fact(line: &str) -> bool {
    let trimmed = line.trim();
    if trimmed.is_empty() || trimmed == "---" {
        return false;
    }
    let hashes = trimmed.bytes().take_while(|b| *b == b'#').count();
    if (1..=6).contains(&hashes) {
        let rest = &trimmed[hashes..];
        if rest.is_empty() || rest.starts_with(' ') || rest.starts_with('\t') {
            return false;
        }
    }
    true
}
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Document {
    pub content: String,
    pub version: u64,
    pub exists: bool,
}
#[derive(Serialize)]
pub struct InventoryDocument {
    pub name: String,
    pub version: u64,
    pub description: Option<String>,
    pub invalid_reason: Option<&'static str>,
}
pub struct Store {
    root: PathBuf,
    conn: Connection,
    budget_failure: Option<crate::opening::BudgetFailure>,
    #[cfg(test)]
    migration_fault_after: Option<usize>,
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
    #[serde(default)]
    pub inherited_sources: Vec<String>,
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
            if f.metadata().map_err(err)?.len() > 1048576 {
                return Err(MemoryError::InvalidDocument);
            }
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
    /// 读取来源去重标记；关闭开关清理正文后仍仅表示历史接纳。
    /// Args: workspace/message: 已绑定项目及稳定消息 ID。
    /// Returns: 存在有效历史接纳证据。Raises: 数据库错误。
    pub(crate) fn organizer_source_admitted(&self, workspace: &str, message: &str) -> Result<bool> {
        self.conn.query_row("SELECT EXISTS(SELECT 1 FROM dock_organizer_seen WHERE workspace=?1 AND message=?2 AND isvalid=1)", params![workspace,message], |r| r.get(0)).map_err(err)
    }
    /// 在单写者快照中核对磁盘，仅返回用户管理所需的元数据。
    /// Args: ctx: 可信用户身份；scope: 绑定的个人或项目作用域。
    /// Returns: 包含无效旧文档的完整管理目录，不包含正文。
    /// Raises: Forbidden、InvalidPath、Busy 或存储错误。
    pub fn management_inventory(
        &mut self,
        ctx: &Context,
        scope: Scope,
    ) -> Result<Vec<InventoryDocument>> {
        if ctx.actor != Actor::User {
            return Err(MemoryError::Forbidden);
        }
        let _l = lock(&self.root)?;
        reconcile::recover(&self.root, &self.conn)?;
        let (_, dir) = scope.resolve(ctx)?;
        let _g = guard(&self.root, &dir)?;
        let mut names = Vec::new();
        inventory(&self.root.join(&dir), "", &mut names)?;
        names.sort();
        let mut result = Vec::new();
        for name in names {
            let (bot, _, path, _guards) = self.target(ctx, &scope, &name)?;
            let doc = self.observe(bot.as_deref(), &name, &path)?;
            let description = crate::opening::description(&name, &doc.content).ok();
            let invalid_reason = if crate::opening::measure(&scope, &name, &doc.content).is_some() {
                Some("OverBudget")
            } else if description.is_none() {
                Some("InvalidDocument")
            } else {
                None
            };
            result.push(InventoryDocument {
                name,
                version: doc.version,
                description,
                invalid_reason,
            });
        }
        Ok(result)
    }
    /// 获取只用于截止时间取消的 SQLite 句柄。
    /// Args: 无。Returns: 可跨线程调用的中断句柄。Raises: 无。
    pub(crate) fn interrupt_handle(&self) -> rusqlite::InterruptHandle {
        self.conn.get_interrupt_handle()
    }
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
        reconcile::install_clock(&conn, now())?;
        conn.execute_batch("CREATE TABLE IF NOT EXISTS dock_forgetting (bot TEXT NOT NULL,name TEXT NOT NULL,fingerprint TEXT NOT NULL,source TEXT NOT NULL,isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1)),ctime INTEGER NOT NULL DEFAULT 0,mtime INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(bot,name,fingerprint,source));").map_err(err)?;
        conn.execute_batch("CREATE TABLE IF NOT EXISTS dock_organizer_seen (workspace TEXT NOT NULL,message TEXT NOT NULL,isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1)),ctime INTEGER NOT NULL DEFAULT 0,mtime INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(workspace,message));").map_err(err)?;
        conn.execute_batch("CREATE TABLE IF NOT EXISTS dock_organizer_pending (workspace TEXT NOT NULL,message TEXT NOT NULL,generation INTEGER NOT NULL,payload TEXT NOT NULL,received INTEGER NOT NULL,isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1)),ctime INTEGER NOT NULL DEFAULT 0,mtime INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(workspace,message));").map_err(err)?;
        conn.execute_batch("CREATE TABLE IF NOT EXISTS dock_organizer_outcomes(workspace TEXT NOT NULL,message TEXT NOT NULL,reason TEXT NOT NULL,isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1)),ctime INTEGER NOT NULL DEFAULT 0,mtime INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(workspace,message));").map_err(err)?;
        reconcile::recover(&root, &conn)?;
        Ok(Self {
            root,
            conn,
            budget_failure: None,
            #[cfg(test)]
            migration_fault_after: None,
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
                inherited_sources: Vec::new(),
            };
            record(&self.conn, &j, observed_time(path)?)?;
        }
        let version = files::get(&self.conn, bot, name)
            .map_err(err)?
            .map(|v| v.version as u64)
            .unwrap_or(0);
        Ok(Document {
            exists: content.is_some(),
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
        self.restore_impl(ctx, scope, name, expected, version, false)
    }
    /// 正式恢复入口，恢复正文必须满足主题描述约束。
    /// Args: ctx/scope/name: 目标；expected/version: 当前及历史版本。
    /// Returns: 新版本。Raises: 无效描述、权限、预算或存储错误。
    pub fn restore_note(
        &mut self,
        ctx: &Context,
        scope: Scope,
        name: &str,
        expected: u64,
        version: u64,
    ) -> Result<Document> {
        self.restore_impl(ctx, scope, name, expected, version, true)
    }
    #[allow(clippy::too_many_arguments)]
    fn restore_impl(
        &mut self,
        ctx: &Context,
        scope: Scope,
        name: &str,
        expected: u64,
        version: u64,
        strict: bool,
    ) -> Result<Document> {
        let (bot, _) = scope.resolve(ctx)?;
        let v = files::version(&self.conn, version as i64)
            .map_err(err)?
            .ok_or(MemoryError::InvalidDocument)?;
        if v.bot != bot || v.name != name {
            return Err(MemoryError::Forbidden);
        }
        if strict && let Some(content) = &v.content {
            crate::opening::description(name, content)?;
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
        self.change_locked(ctx, scope, name, expected, content, cause, source)
    }
    /// 在已持有写锁时提交，避免 ADR 分配后重复获取锁。
    /// Args: 参数同 change。
    /// Returns: 已提交文档。
    /// Raises: 校验、权限或持久化错误。
    #[allow(clippy::too_many_arguments)]
    fn change_locked(
        &mut self,
        ctx: &Context,
        scope: Scope,
        name: &str,
        expected: u64,
        content: Option<&str>,
        cause: Cause,
        source: Option<&str>,
    ) -> Result<Document> {
        self.change_planned(
            ctx,
            scope,
            name,
            expected,
            content,
            cause,
            source,
            false,
            None,
            &[],
        )
    }
    /// 统一执行迁移预检与正式提交；预检不生成文件版本。
    /// Args: dry: 仅检查；relocated: 已逐字保留的关联自动正文；其余同 change。
    /// Returns: 原版本或提交版本。Raises: 权限、CAS、遗忘或预算错误。
    #[allow(clippy::too_many_arguments)]
    fn change_planned(
        &mut self,
        ctx: &Context,
        scope: Scope,
        name: &str,
        expected: u64,
        content: Option<&str>,
        cause: Cause,
        source: Option<&str>,
        dry: bool,
        relocated: Option<&str>,
        inherited: &[String],
    ) -> Result<Document> {
        reconcile::recover(&self.root, &self.conn)?;
        let (bot, directory, path, _guards) = self.target(ctx, &scope, name)?;
        if name.starts_with("adr/") {
            let number = adr_number(name)?;
            let (_, base) = scope.resolve(ctx)?;
            let _g = guard(&self.root, &format!("{base}/adr"))?;
            let mut names = Vec::new();
            inventory(&self.root.join(base).join("adr"), "adr/", &mut names)?;
            // 历史编号与名称绑定，即使正文已删除，也不能换 slug 重新使用。
            let mut statement = self.conn.prepare(
                "SELECT DISTINCT name FROM memory_file_versions WHERE bot = ?1 AND name LIKE 'adr/%'"
            ).map_err(err)?;
            let historical = statement
                .query_map([bot.as_deref().unwrap_or("")], |r| r.get::<_, String>(0))
                .map_err(err)?;
            for other in historical {
                names.push(other.map_err(err)?);
            }
            for other in names {
                if other != name && adr_number(&other)? == number {
                    return Err(MemoryError::Conflict);
                }
            }
        }
        let before = self.observe(bot.as_deref(), name, &path)?;
        if before.version != expected {
            return Err(MemoryError::Conflict);
        }
        let history = files::versions(&self.conn, bot.as_deref(), name, usize::MAX).map_err(err)?;
        let protected = if before.exists {
            history
                .iter()
                .find(|v| v.author.is_users())
                .and_then(|v| v.content.as_deref())
        } else {
            None
        };
        // 仅允许格式损坏人工文件的保正文修复，不开放事实删除或权限提升。
        let format_repair = ctx.actor == Actor::Agent
            && protected.is_some_and(|old| {
                crate::contract::problem(&scope, name, old, before.version).is_some()
            })
            && content.is_some_and(|new| {
                crate::contract::problem(&scope, name, new, before.version).is_none()
                    && preserves_body(protected.unwrap(), new)
            });
        policy::check(
            ctx.actor,
            if format_repair { None } else { protected },
            content,
        )?;
        if ctx.actor == Actor::Organizer
            && name == "MEMORY.md"
            && !relocated.is_some_and(|text| {
                text.contains(
                    protected
                        .and_then(|p| before.content.strip_prefix(p))
                        .unwrap_or(&before.content),
                )
            })
        {
            policy::check_summary_quota(&before.content, protected, content.unwrap_or_default())?;
        }
        if ctx.actor != Actor::User {
            for fact in content
                .unwrap_or_default()
                .lines()
                .chain(std::iter::once(content.unwrap_or_default()))
                .filter(|fact| is_forgetting_fact(fact))
            {
                let blocked:bool=self.conn.query_row("SELECT EXISTS(SELECT 1 FROM dock_forgetting WHERE bot=?1 AND isvalid=1 AND (fingerprint=?2 OR (source<>'' AND source=?3)))",params![bot.as_deref().unwrap_or(""),fingerprint(fact),source.unwrap_or("")],|r|r.get(0)).map_err(err)?;
                if blocked {
                    return Err(MemoryError::Forbidden);
                }
            }
        }
        self.budget_failure = None;
        if let Some(text) = content {
            if let Some(failure) = crate::opening::measure(&scope, name, text) {
                self.budget_failure = Some(failure);
                return Err(MemoryError::OverBudget);
            }
            let metadata = crate::opening::metadata(text)?;
            if name.starts_with("adr/") {
                let state = metadata
                    .get("status")
                    .map(String::as_str)
                    .unwrap_or("proposed");
                if !["proposed", "accepted", "deprecated", "superseded"].contains(&state) {
                    return Err(MemoryError::InvalidDocument);
                }
                if ctx.actor != Actor::User && state != "proposed" {
                    return Err(MemoryError::Forbidden);
                }
                if state == "superseded" && !metadata.contains_key("replacement") {
                    return Err(MemoryError::InvalidDocument);
                }
            }
        }
        if dry || content == before.exists.then_some(before.content.as_str()) {
            return Ok(before);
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
            inherited_sources: inherited.to_vec(),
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
/// 原子提交作用域变更序号、版本、来源和遗忘元数据。
/// Args: conn: 连接；j: 已授权日志；observed: 实际磁盘修改时间（删除为零）。
/// Returns: 空值。
/// Raises: 失败时回滚所有元数据并返回 Unavailable。
pub(crate) fn record(conn: &Connection, j: &Journal, observed: i64) -> Result<()> {
    let tx = conn.unchecked_transaction().map_err(err)?;
    let scope = j.bot.as_deref().unwrap_or("");
    let current = files::get(&tx, j.bot.as_deref(), &j.name).map_err(err)?;
    let (version, hash) = current
        .as_ref()
        .map_or((0, ""), |file| (file.version as u64, file.hash.as_str()));
    // 同一文件的基准版本只允许提交一次，有效内容相同也无需生成版本。
    if version != j.old_version || hash == digest(j.content.as_deref()) {
        return Ok(());
    }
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
            let mut stmt = tx.prepare("SELECT DISTINCT source FROM dock_relocation_sources WHERE version IN (SELECT id FROM memory_file_versions WHERE bot = ?1 AND name=?2) AND isvalid=1").map_err(err)?;
            let rows = stmt
                .query_map(params![j.bot.as_deref().unwrap_or(""), j.name], |r| {
                    r.get::<_, String>(0)
                })
                .map_err(err)?;
            for row in rows {
                sources.push(row.map_err(err)?);
            }
            sources.push(String::new());
            for s in sources {
                for fact in old
                    .lines()
                    .chain(std::iter::once(old.as_str()))
                    .filter(|fact| is_forgetting_fact(fact))
                {
                    tx.execute("INSERT INTO dock_forgetting(bot,name,fingerprint,source,isvalid,ctime,mtime) VALUES(?1,?2,?3,?4,1,?5,?5) ON CONFLICT(bot,name,fingerprint,source) DO UPDATE SET isvalid=1,mtime=excluded.mtime",params![j.bot.as_deref().unwrap_or(""),j.name,fingerprint(fact),s,t]).map_err(err)?;
                }
            }
        }
    } else if j.author == "user" || j.author == "computer" {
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
    let rev = crate::revisions::next(&tx, scope, t).map_err(err)?;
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
        rev,
    )
    .map_err(err)?;
    if let Some(s) = &j.source {
        tx.execute(
            "INSERT INTO dock_sources(version,source,isvalid,ctime,mtime) VALUES(?1,?2,1,?3,?3)",
            params![v.id, s, t],
        )
        .map_err(err)?;
    }
    for source in &j.inherited_sources {
        tx.execute("INSERT OR IGNORE INTO dock_relocation_sources(version,source,isvalid,ctime,mtime) VALUES(?1,?2,1,?3,?3)",params![v.id,source,t]).map_err(err)?;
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
impl Store {
    /// 释放已返回调用者的失败草稿缓存，不修改磁盘正文或历史。
    /// Args: 无。Returns: 空。Raises: 无。
    pub(crate) fn clear_budget_failure(&mut self) {
        self.budget_failure = None;
    }
    /// 读取最近一次超预算测量及完整未提交草稿。
    /// Args: 无。
    /// Returns: 最近失败信息。
    /// Raises: 无。
    pub fn budget_failure(&self) -> Option<&crate::opening::BudgetFailure> {
        self.budget_failure.as_ref()
    }
    /// 正式主题写入入口，强制 description；write 仅供旧文件迁移兼容。
    /// Args: ctx/scope/name/expected/content: 同 write。
    /// Returns: 新版本。
    /// Raises: InvalidDocument、OverBudget 或事务错误。
    pub fn write_note(
        &mut self,
        ctx: &Context,
        scope: Scope,
        name: &str,
        expected: u64,
        content: &str,
    ) -> Result<Document> {
        crate::opening::description(name, content)?;
        self.write(ctx, scope, name, expected, content)
    }
    /// 在单写者锁内核对磁盘并生成完整索引，无上游二十条限制。
    /// Args: ctx: 连接身份。
    /// Returns: 只含摘要和主题描述的开场信息。
    /// Raises: 缺 description 或超限时暂停开场，不修改正文。
    pub(crate) fn opening_snapshot(&mut self, ctx: &Context) -> Result<crate::opening::Opening> {
        let _l = lock(&self.root)?;
        reconcile::recover(&self.root, &self.conn)?;
        self.opening_locked(ctx)
    }

    pub(crate) fn notice_db(&self) -> &Connection {
        &self.conn
    }

    /// 固定记忆目录并完成待恢复写入，供通知读取一致的内容与序号。
    /// Returns: 文件锁。Raises: 存储错误。
    pub(crate) fn notice_guard(&self) -> Result<File> {
        let guard = lock(&self.root)?;
        reconcile::recover(&self.root, &self.conn)?;
        Ok(guard)
    }

    pub(crate) fn opening_locked(&self, ctx: &Context) -> Result<crate::opening::Opening> {
        let mut result = crate::opening::Opening {
            personal_summary: String::new(),
            project_summary: String::new(),
            notes: Vec::new(),
            problems: Vec::new(),
        };
        for scope in [Scope::Personal, Scope::Project(ctx.workspace_id.clone())] {
            let (_, dir) = scope.resolve(ctx)?;
            let _g = guard(&self.root, &dir)?;
            let mut names = Vec::new();
            inventory(&self.root.join(&dir), "", &mut names)?;
            names.sort();
            for name in names {
                let doc = match self
                    .target(ctx, &scope, &name)
                    .and_then(|(bot, _, path, _guards)| self.observe(bot.as_deref(), &name, &path))
                {
                    Ok(doc) => doc,
                    Err(_) => {
                        result.problems.push(serde_json::json!({"scope":if scope==Scope::Personal{"personal"}else{"project"},"name":name,"version":0,"code":"UnreadableFile","issues":[{"rule":"PhysicalFile","message":"文件超出物理限制、非UTF-8或不可安全读取，请用户手动修复。","suggestion":"请检查文件编码、大小和权限。"}],"retryable":false}));
                        continue;
                    }
                };
                if let Some(mut problem) =
                    crate::contract::problem(&scope, &name, &doc.content, doc.version)
                {
                    if problem["code"] == "OverBudget" {
                        let (bot, _) = scope.resolve(ctx)?;
                        let protected =
                            files::versions(&self.conn, bot.as_deref(), &name, usize::MAX)
                                .map_err(err)?
                                .into_iter()
                                .any(|v| v.author.is_users());
                        if protected {
                            problem["retryable"] = serde_json::json!(false);
                            problem["issues"][0]["suggestion"] =
                                serde_json::json!("人工正文受保护，请用户手动精简后重试。");
                        }
                    }
                    result.problems.push(problem);
                    continue;
                }
                if name == "MEMORY.md" {
                    if scope == Scope::Personal {
                        result.personal_summary = doc.content
                    } else {
                        result.project_summary = doc.content
                    }
                } else {
                    let description = crate::opening::description(&name, &doc.content)?;
                    result.notes.push(crate::opening::NoteIndex {
                        scope: scope.clone(),
                        name,
                        description,
                    });
                }
            }
        }
        Ok(result)
    }
}
/// 递归枚举合法 Markdown 文件；拒绝重解析目录，忽略非 Markdown 管理文件。
/// Args: path: 已固定目录；prefix: 相对前缀；names: 输出集合。
/// Returns: 完整名称集合。
/// Raises: 路径或存储错误。
fn inventory(path: &Path, prefix: &str, names: &mut Vec<String>) -> Result<()> {
    let _g = open_dir(path)?;
    for entry in fs::read_dir(path).map_err(err)? {
        let entry = entry.map_err(err)?;
        let part = entry.file_name().into_string().map_err(err)?;
        let name = format!("{prefix}{part}");
        let m = fs::symlink_metadata(entry.path()).map_err(err)?;
        if m.is_dir() {
            if prefix.matches('/').count() > 32 {
                return Err(MemoryError::InvalidPath);
            }
            inventory(&entry.path(), &format!("{name}/"), names)?;
        } else if name.ends_with(".md") {
            if !valid_name(&name) {
                return Err(MemoryError::InvalidPath);
            }
            names.push(name);
        }
    }
    Ok(())
}
/// 校验 ADR ASCII 编号及 slug。
/// Args: name: ADR 文件名。
/// Returns: 正整数编号。
/// Raises: InvalidPath。
fn adr_number(name: &str) -> Result<u32> {
    let file = name
        .strip_prefix("adr/")
        .and_then(|s| s.strip_suffix(".md"))
        .ok_or(MemoryError::InvalidPath)?;
    let (number, slug) = file.split_once('-').ok_or(MemoryError::InvalidPath)?;
    if slug.is_empty()
        || !slug.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-')
        || !number.bytes().all(|b| b.is_ascii_digit())
    {
        return Err(MemoryError::InvalidPath);
    }
    number
        .parse::<u32>()
        .ok()
        .filter(|n| *n > 0)
        .ok_or(MemoryError::InvalidPath)
}
impl Store {
    /// 在同一写锁内分配未使用编号并创建提议 ADR，不复用历史删除编号。
    /// Args: ctx: 绑定身份；scope: 作用域；slug: ASCII 名称；title: 中文标题。
    /// Returns: 分配的文件名和新文档。
    /// Raises: InvalidPath、Conflict、OverBudget 或存储错误。
    pub fn create_adr(
        &mut self,
        ctx: &Context,
        scope: Scope,
        slug: &str,
        title: &str,
    ) -> Result<(String, Document)> {
        if slug.is_empty() || !slug.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-') {
            return Err(MemoryError::InvalidPath);
        }
        let _l = lock(&self.root)?;
        reconcile::recover(&self.root, &self.conn)?;
        let (bot, base) = scope.resolve(ctx)?;
        let _g = guard(&self.root, &format!("{base}/adr"))?;
        let mut names = Vec::new();
        inventory(&self.root.join(base).join("adr"), "adr/", &mut names)?;
        let mut statement=self.conn.prepare("SELECT DISTINCT name FROM memory_file_versions WHERE bot = ?1 AND name LIKE 'adr/%'").map_err(err)?;
        let historical = statement
            .query_map([bot.as_deref().unwrap_or("")], |r| r.get::<_, String>(0))
            .map_err(err)?;
        for name in historical {
            names.push(name.map_err(err)?)
        }
        drop(statement);
        let number = names
            .iter()
            .map(|n| adr_number(n))
            .collect::<Result<Vec<_>>>()?
            .into_iter()
            .max()
            .unwrap_or(0)
            .checked_add(1)
            .ok_or(MemoryError::Conflict)?;
        let name = format!("adr/{number:04}-{slug}.md");
        let content = crate::templates::adr(number, title);
        let document =
            self.change_locked(ctx, scope, &name, 0, Some(&content), Cause::Edit, None)?;
        Ok((name, document))
    }
}

impl Store {
    /// 持久标记已采集来源，重启后不重放同一消息。
    /// Args: workspace/message: 可信宿主来源标识。
    /// Returns: 首次采集为 true。Raises: 数据库错误。
    pub(crate) fn mark_organizer_seen(
        &self,
        workspace: &str,
        message: &str,
        generation: u64,
        payload: &str,
        received: u64,
    ) -> Result<bool> {
        let t = now();
        let tx = self.conn.unchecked_transaction().map_err(err)?;
        let fresh=tx.execute("INSERT OR IGNORE INTO dock_organizer_seen(workspace,message,isvalid,ctime,mtime) VALUES(?1,?2,1,?3,?3)",params![workspace,message,t]).map_err(err)?==1;
        if fresh {
            tx.execute("UPDATE dock_organizer_outcomes SET isvalid=0,mtime=?2 WHERE workspace=?1 AND isvalid=1",params![workspace,t]).map_err(err)?;
            tx.execute("INSERT INTO dock_organizer_pending(workspace,message,generation,payload,received,isvalid,ctime,mtime) VALUES(?1,?2,?3,?4,?5,1,?6,?6)",params![workspace,message,i64::try_from(generation).map_err(err)?,payload,i64::try_from(received).map_err(err)?,t]).map_err(err)?;
        }
        tx.commit().map_err(err)?;
        Ok(fresh)
    }
    /// 读取持久待处理来源；只返回当前有效采集代数。
    /// Args: generation: 开关代数。Returns: 项目、消息、正文、时间。Raises: 数据库错误。
    pub(crate) fn organizer_pending(
        &self,
        generation: u64,
    ) -> Result<Vec<(String, String, String, u64)>> {
        let mut stmt=self.conn.prepare("SELECT workspace,message,payload,received FROM dock_organizer_pending WHERE isvalid=1 AND generation=?1 ORDER BY received,message").map_err(err)?;
        stmt.query_map([i64::try_from(generation).map_err(err)?], |r| {
            Ok((
                r.get(0)?,
                r.get(1)?,
                r.get(2)?,
                u64::try_from(r.get::<_, i64>(3)?).map_err(|_| rusqlite::Error::InvalidQuery)?,
            ))
        })
        .map_err(err)?
        .collect::<std::result::Result<Vec<_>, _>>()
        .map_err(err)
    }
    /// 清除已处理或已撤销授权的待处理原文，保留去重标识。
    /// Args: workspace: 单项目或所有项目。Returns: 空。Raises: 数据库错误。
    pub(crate) fn clear_organizer_pending(&self, workspace: Option<&str>) -> Result<()> {
        self.conn
            .execute(
                "DELETE FROM dock_organizer_pending WHERE (?1 IS NULL OR workspace=?1)",
                [workspace],
            )
            .map_err(err)?;
        Ok(())
    }
}

impl Store {
    /// 完成指定来源，不清除其他实例新采集的消息。
    /// Args: workspace/messages: 批次来源。Returns: 空。Raises: 数据库错误。
    pub(crate) fn finish_organizer_messages(
        &self,
        workspace: &str,
        messages: &[String],
    ) -> Result<()> {
        let tx = self.conn.unchecked_transaction().map_err(err)?;
        for message in messages {
            tx.execute(
                "DELETE FROM dock_organizer_pending WHERE workspace=?1 AND message=?2",
                params![workspace, message],
            )
            .map_err(err)?;
        }
        tx.commit().map_err(err)
    }
    /// 将失败次数及下次截止时间持久化，防重启重置重试预算。
    /// Args: workspace/messages: 来源；retries/due: 重试状态。Returns: 空。Raises: 数据库错误。
    pub(crate) fn retry_organizer_messages(
        &self,
        workspace: &str,
        messages: &[String],
        retries: usize,
        due: u64,
    ) -> Result<()> {
        let tx = self.conn.unchecked_transaction().map_err(err)?;
        let t = now();
        for message in messages {
            tx.execute("UPDATE dock_organizer_pending SET payload=json_set(payload,'$.retries',?3,'$.due',?4,'$.state','pending'),mtime=?5 WHERE workspace=?1 AND message=?2",params![workspace,message,retries as i64,i64::try_from(due).map_err(err)?,t]).map_err(err)?;
        }
        tx.commit().map_err(err)
    }
}

impl Store {
    /// 获取当前授权范围的模型上下文，保留版本及手动作者保护标记。
    /// Args: ctx: 可信项目绑定。Returns: 双层文档快照。Raises: 路径、锁或存储错误。
    pub(crate) fn organizer_context(
        &mut self,
        ctx: &Context,
    ) -> Result<Vec<crate::model::ModelContext>> {
        let _l = lock(&self.root)?;
        reconcile::recover(&self.root, &self.conn)?;
        let mut result = Vec::new();
        for scope in [Scope::Personal, Scope::Project(ctx.workspace_id.clone())] {
            let (_, directory) = scope.resolve(ctx)?;
            let _guards = guard(&self.root, &directory)?;
            let mut names = Vec::new();
            inventory(&self.root.join(directory), "", &mut names)?;
            for name in names {
                let (bot, _, path, _guards) = self.target(ctx, &scope, &name)?;
                let document = self.observe(bot.as_deref(), &name, &path)?;
                let versions =
                    files::versions(&self.conn, bot.as_deref(), &name, usize::MAX).map_err(err)?;
                result.push(crate::model::ModelContext {
                    scope: scope.clone(),
                    name,
                    content: document.content,
                    version: document.version,
                    manual: versions.iter().any(|v| v.author.is_users()),
                });
            }
        }
        Ok(result)
    }
}

impl Store {
    /// 识别崩溃恢复时同一来源已成功提交的完全相同候选。
    /// Args: ctx/scope/name: 目标；content/source: 稳定候选及可信来源。
    /// Returns: 当前版本及来源均匹配时 true。Raises: 读取或数据库错误。
    pub(crate) fn organizer_already_committed(
        &mut self,
        ctx: &Context,
        scope: Scope,
        name: &str,
        content: &str,
        source: &str,
    ) -> Result<bool> {
        let document = self.read(ctx, scope, name)?;
        if document.content != content || document.version == 0 {
            return Ok(false);
        }
        self.conn.query_row("SELECT EXISTS(SELECT 1 FROM dock_sources WHERE version=?1 AND source=?2 AND isvalid=1)",params![i64::try_from(document.version).map_err(err)?,source],|r|r.get(0)).map_err(err)
    }
}

impl Store {
    /// 在模型槽内原子预留持久尝试，旧快照和已预留来源不能再次调用模型。
    /// Args: workspace/messages: 来源；now_ms: UTC 时钟。Returns: ready、stale、waiting、budget 或 done。Raises: 数据库错误。
    pub(crate) fn claim_organizer(
        &self,
        workspace: &str,
        messages: &[String],
        now_ms: u64,
    ) -> Result<String> {
        let tx = self.conn.unchecked_transaction().map_err(err)?;
        let mut values = Vec::new();
        for message in messages {
            let payload:Option<String>=tx.query_row("SELECT payload FROM dock_organizer_pending WHERE workspace=?1 AND message=?2 AND isvalid=1",params![workspace,message],|r|r.get(0)).optional().map_err(err)?;
            let Some(payload) = payload else {
                return Ok("stale".into());
            };
            let v: serde_json::Value = serde_json::from_str(&payload).map_err(err)?;
            let state = v["state"].as_str().unwrap_or("pending");
            if state == "budget" {
                return Ok("budget".into());
            }
            if state == "running" || state == "done" || v["attempts"].as_u64().unwrap_or(0) >= 3 {
                return Ok("done".into());
            }
            if v["due"].as_u64().unwrap_or(0) > now_ms {
                return Ok("waiting".into());
            }
            values.push((message, v["attempts"].as_u64().unwrap_or(0) + 1));
        }
        let t = now();
        for (message, attempts) in values {
            tx.execute("UPDATE dock_organizer_pending SET payload=json_set(payload,'$.state','running','$.attempts',?3),mtime=?4 WHERE workspace=?1 AND message=?2",params![workspace,message,attempts as i64,t]).map_err(err)?;
        }
        tx.commit().map_err(err)?;
        Ok("ready".into())
    }
    /// 持久保存预算暂停与完整原候选草稿。
    /// Args: workspace/messages: 来源；draft: 原候选正文。Returns: 空。Raises: 数据库错误。
    pub(crate) fn pause_organizer_budget(
        &self,
        workspace: &str,
        messages: &[String],
        draft: &str,
    ) -> Result<()> {
        let tx = self.conn.unchecked_transaction().map_err(err)?;
        let t = now();
        for message in messages {
            tx.execute("UPDATE dock_organizer_pending SET payload=json_set(payload,'$.state','budget','$.draft',?3),mtime=?4 WHERE workspace=?1 AND message=?2",params![workspace,message,draft,t]).map_err(err)?;
        }
        tx.commit().map_err(err)
    }
}

impl Store {
    /// 只保留仍待处理的来源；中断来源记录无正文原因，不混同新消息。
    /// Args: workspace/messages: 当前快照。Returns: 真正待处理消息 ID。Raises: 数据库错误。
    pub(crate) fn reconcile_organizer_sources(
        &self,
        workspace: &str,
        messages: &[String],
    ) -> Result<Vec<String>> {
        let tx = self.conn.unchecked_transaction().map_err(err)?;
        let t = now();
        let mut active = Vec::new();
        for message in messages {
            let payload: Option<String> = tx
                .query_row(
                    "SELECT payload FROM dock_organizer_pending WHERE workspace=?1 AND message=?2",
                    params![workspace, message],
                    |r| r.get(0),
                )
                .optional()
                .map_err(err)?;
            let Some(payload) = payload else { continue };
            let v: serde_json::Value = serde_json::from_str(&payload).map_err(err)?;
            let state = v["state"].as_str().unwrap_or("pending");
            if state == "running" {
                tx.execute("INSERT INTO dock_organizer_outcomes(workspace,message,reason,isvalid,ctime,mtime) VALUES(?1,?2,'interrupted',1,?3,?3) ON CONFLICT(workspace,message) DO UPDATE SET reason='interrupted',isvalid=1,mtime=excluded.mtime",params![workspace,message,t]).map_err(err)?;
            }
            if state == "running" || state == "done" {
                tx.execute(
                    "DELETE FROM dock_organizer_pending WHERE workspace=?1 AND message=?2",
                    params![workspace, message],
                )
                .map_err(err)?;
            } else {
                active.push(message.clone());
            }
        }
        tx.commit().map_err(err)?;
        Ok(active)
    }
    /// 查询尚未由新输入确认的中断原因。
    /// Args: 无。Returns: 是否存在中断。Raises: 数据库错误。
    pub(crate) fn organizer_interrupted(&self) -> Result<bool> {
        if self.root.join("migration.json").exists() {
            disk_regular(&self.root.join("migration.json"))?;
            return Ok(true);
        }
        self.conn.query_row("SELECT EXISTS(SELECT 1 FROM dock_organizer_outcomes WHERE reason='interrupted' AND isvalid=1)",[],|r|r.get(0)).map_err(err)
    }
    /// 持久确认模型终态；删除原文失败不再重发模型。
    /// Args: workspace/messages: 完成来源。Returns: 空。Raises: 数据库错误。
    pub(crate) fn mark_organizer_done(&self, workspace: &str, messages: &[String]) -> Result<()> {
        let tx = self.conn.unchecked_transaction().map_err(err)?;
        let t = now();
        for message in messages {
            tx.execute("UPDATE dock_organizer_pending SET payload=json_set(payload,'$.state','done'),mtime=?3 WHERE workspace=?1 AND message=?2",params![workspace,message,t]).map_err(err)?;
        }
        tx.commit().map_err(err)
    }
}

impl Store {
    /// 将超预算自动正文无损搬入主题；入口最后提交，中断意图留待人工恢复。
    /// Args: ctx/scope/name/expected/content/source: 原候选；cancelled: 原始票据取消信号。
    /// Returns: 空值。Raises: CAS、手动保护、遗忘、预算或存储错误。
    #[allow(clippy::too_many_arguments)]
    pub(crate) fn organize_write(
        &mut self,
        ctx: &Context,
        scope: Scope,
        name: &str,
        expected: u64,
        content: &str,
        source: &str,
        cancelled: &std::sync::atomic::AtomicBool,
    ) -> Result<()> {
        if cancelled.load(std::sync::atomic::Ordering::Acquire) {
            return Err(MemoryError::Disabled);
        }
        if crate::opening::measure(&scope, name, content).is_none() {
            return self
                .write_with_source(ctx, scope, name, expected, content, source)
                .map(|_| ());
        }
        let _lock = lock(&self.root)?;
        reconcile::recover(&self.root, &self.conn)?;
        let intent = self.root.join("migration.json");
        if intent.exists() {
            disk_regular(&intent)?;
            return Err(MemoryError::Unavailable);
        }
        let (bot, _, path, _guards) = self.target(ctx, &scope, name)?;
        let before = self.observe(bot.as_deref(), name, &path)?;
        if before.version != expected {
            return Err(MemoryError::Conflict);
        }
        let versions =
            files::versions(&self.conn, bot.as_deref(), name, usize::MAX).map_err(err)?;
        let protected = versions
            .iter()
            .find(|v| v.author.is_users())
            .and_then(|v| v.content.as_deref())
            .unwrap_or("");
        policy::check(
            ctx.actor,
            (!protected.is_empty()).then_some(protected),
            Some(content),
        )?;
        // 对拆分前的原始行也检查遗忘，避免切段改变指纹。
        for fact in content
            .lines()
            .chain(std::iter::once(content))
            .filter(|fact| is_forgetting_fact(fact))
        {
            let blocked: bool = self.conn.query_row("SELECT EXISTS(SELECT 1 FROM dock_forgetting WHERE bot=?1 AND isvalid=1 AND (fingerprint=?2 OR (source<>'' AND source=?3)))", params![bot.as_deref().unwrap_or(""),fingerprint(fact),source], |r| r.get(0)).map_err(err)?;
            if blocked {
                return Err(MemoryError::Forbidden);
            }
        }
        if name.starts_with("adr/")
            && crate::opening::metadata(content)?
                .get("status")
                .is_some_and(|s| s != "proposed")
        {
            return Err(MemoryError::Forbidden);
        }
        let mut inherited = Vec::new();
        for version in &versions {
            let mut stmt = self.conn.prepare("SELECT source FROM dock_sources WHERE version=?1 UNION SELECT source FROM dock_relocation_sources WHERE version=?1").map_err(err)?;
            let rows = stmt
                .query_map([version.id], |r| r.get::<_, String>(0))
                .map_err(err)?;
            for row in rows {
                let old_source = row.map_err(err)?;
                let blocked: bool = self.conn.query_row("SELECT EXISTS(SELECT 1 FROM dock_forgetting WHERE bot=?1 AND source=?2 AND source<>'' AND isvalid=1)",params![bot.as_deref().unwrap_or(""),old_source],|r|r.get(0)).map_err(err)?;
                if blocked {
                    return Err(MemoryError::Forbidden);
                }
                if !inherited.contains(&old_source) {
                    inherited.push(old_source);
                }
            }
        }
        let writes = crate::migration::plan(&scope, name, content, protected)?;
        // 只有所有旧自动字节出现在搬移集合中，才属于 relocation。
        let automatic = before
            .content
            .strip_prefix(protected)
            .ok_or(MemoryError::Forbidden)?;
        let relocated = content
            .strip_prefix(protected)
            .ok_or(MemoryError::Forbidden)?;
        if !relocated.contains(automatic) {
            return Err(MemoryError::Forbidden);
        }
        for (target, text) in &writes {
            crate::opening::description(target, text)?;
            self.change_planned(
                ctx,
                scope.clone(),
                target,
                if target == name { expected } else { 0 },
                Some(text),
                Cause::Edit,
                Some(source),
                true,
                Some(relocated),
                &inherited,
            )?;
        }
        if cancelled.load(std::sync::atomic::Ordering::Acquire) {
            return Err(MemoryError::Disabled);
        }
        let plan = serde_json::json!({"state":"interrupted_until_complete","scope":bot,"source":source,"name":name,"expected":expected,"draft":content,"inherited_sources":inherited,"targets":writes});
        durable(&intent, &serde_json::to_vec(&plan).map_err(err)?)?;
        for (position, (target, text)) in writes.iter().enumerate() {
            #[cfg(not(test))]
            let _ = position;
            #[cfg(test)]
            if self.migration_fault_after == Some(position) {
                return Err(MemoryError::Unavailable);
            }
            if cancelled.load(std::sync::atomic::Ordering::Acquire) {
                return Err(MemoryError::Unavailable);
            }
            self.change_planned(
                ctx,
                scope.clone(),
                target,
                if target == name { expected } else { 0 },
                Some(text),
                Cause::Edit,
                Some(source),
                false,
                Some(relocated),
                &inherited,
            )
            .map_err(|_| MemoryError::Unavailable)?;
        }
        fs::remove_file(intent).map_err(err)?;
        Ok(())
    }
}

/// 比较人工正文的有序非空行，格式修复不得删除或改变任何正文行。
/// Args: before/after: 修改前后全文。Returns: 原正文是否有序保留。Raises: 无。
fn preserves_body(before: &str, after: &str) -> bool {
    fn body(text: &str) -> &str {
        if !text.starts_with("---\n") && !text.starts_with("---\r\n") {
            return text;
        }
        let mut offset = text.find('\n').unwrap() + 1;
        for line in text[offset..].split_inclusive('\n') {
            if line.trim_end_matches(['\n', '\r']) == "---" {
                return &text[offset + line.len()..];
            }
            offset += line.len();
        }
        // 未闭合 frontmatter 无法确定正文边界，保守保留全部原文。
        text
    }
    let mut next = body(after).lines().filter(|l| !l.trim().is_empty());
    body(before)
        .lines()
        .filter(|l| !l.trim().is_empty())
        .all(|line| next.by_ref().any(|candidate| candidate == line))
}

#[cfg(test)]
mod migration_tests {
    use super::*;
    use std::sync::atomic::AtomicBool;
    fn context(actor: Actor) -> Context {
        Context {
            workspace_id: "a".into(),
            actor,
        }
    }
    fn scope() -> Scope {
        Scope::Project("a".into())
    }
    fn body() -> String {
        (0..24)
            .map(|n| format!("## 问题{n}\n{}\n\n", "详细证据".repeat(40)))
            .collect()
    }
    #[test]
    fn migration_keeps_manual_prefix_versions_and_opening_body_private() {
        let root = tempfile::tempdir().unwrap();
        let mut store = Store::new(root.path().into()).unwrap();
        let manual = "手动约定必须保留\n";
        let first = store
            .write(&context(Actor::User), scope(), "MEMORY.md", 0, manual)
            .unwrap();
        let text = format!("{manual}{}", body());
        store
            .organize_write(
                &context(Actor::Organizer),
                scope(),
                "MEMORY.md",
                first.version,
                &text,
                "new",
                &AtomicBool::new(false),
            )
            .unwrap();
        let opening = store.opening_snapshot(&context(Actor::Agent)).unwrap();
        assert!(opening.project_summary.starts_with(manual));
        assert!(!opening.notes.is_empty());
        assert!(!opening.project_summary.contains("详细证据详细证据"));
        assert_eq!(
            store
                .versions(&context(Actor::User), scope(), "MEMORY.md")
                .unwrap()
                .len(),
            2
        );
        assert!(!root.path().join("migration.json").exists());
    }
    #[test]
    fn migration_preflight_refuses_manual_target_and_stale_version() {
        let root = tempfile::tempdir().unwrap();
        let mut store = Store::new(root.path().into()).unwrap();
        let text = body();
        let plan = crate::migration::plan(&scope(), "MEMORY.md", &text, "").unwrap();
        store
            .write(
                &context(Actor::User),
                scope(),
                &plan[1].0,
                0,
                "---\ndescription: manual\n---\nprotected",
            )
            .unwrap();
        assert!(matches!(
            store.organize_write(
                &context(Actor::Organizer),
                scope(),
                "MEMORY.md",
                0,
                &text,
                "new",
                &AtomicBool::new(false)
            ),
            Err(MemoryError::Conflict)
        ));
        assert!(!root.path().join("migration.json").exists());
        assert!(
            !root
                .path()
                .join("workspaces/a/memory")
                .join(&plan[0].0)
                .exists()
        );
        assert!(matches!(
            store.organize_write(
                &context(Actor::Organizer),
                scope(),
                "MEMORY.md",
                99,
                &text,
                "new",
                &AtomicBool::new(false)
            ),
            Err(MemoryError::Conflict)
        ));
    }
    #[test]
    fn migration_interruption_preserves_full_plan_and_never_claims_complete() {
        let root = tempfile::tempdir().unwrap();
        let text = body();
        {
            let mut store = Store::new(root.path().into()).unwrap();
            store.migration_fault_after = Some(1);
            assert!(matches!(
                store.organize_write(
                    &context(Actor::Organizer),
                    scope(),
                    "MEMORY.md",
                    0,
                    &text,
                    "new",
                    &AtomicBool::new(false)
                ),
                Err(MemoryError::Unavailable)
            ));
            assert!(store.organizer_interrupted().unwrap());
        }
        let store = Store::new(root.path().into()).unwrap();
        assert!(store.organizer_interrupted().unwrap());
        let plan: serde_json::Value =
            serde_json::from_str(&fs::read_to_string(root.path().join("migration.json")).unwrap())
                .unwrap();
        assert_eq!(plan["draft"], text);
        assert!(plan["targets"].as_array().unwrap().len() > 2);
        assert!(!root.path().join("workspaces/a/memory/MEMORY.md").exists());
    }
    #[test]
    fn migration_inherits_old_source_when_new_evidence_updates_summary() {
        let root = tempfile::tempdir().unwrap();
        let mut store = Store::new(root.path().into()).unwrap();
        let first = store
            .write_with_source(
                &context(Actor::Organizer),
                scope(),
                "MEMORY.md",
                0,
                "old fact\n",
                "old-source",
            )
            .unwrap();
        let text = format!("old fact\n{}", body());
        store
            .organize_write(
                &context(Actor::Organizer),
                scope(),
                "MEMORY.md",
                first.version,
                &text,
                "new-source",
                &AtomicBool::new(false),
            )
            .unwrap();
        let plan = crate::migration::plan(&scope(), "MEMORY.md", &text, "").unwrap();
        let detail = store
            .read(&context(Actor::User), scope(), &plan[0].0)
            .unwrap();
        store
            .delete(&context(Actor::User), scope(), &plan[0].0, detail.version)
            .unwrap();
        assert!(matches!(
            store.write_with_source(
                &context(Actor::Organizer),
                scope(),
                "topics/rephrased.md",
                0,
                "new phrasing",
                "old-source"
            ),
            Err(MemoryError::Forbidden)
        ));
        assert_eq!(
            store
                .versions(&context(Actor::User), scope(), "MEMORY.md")
                .unwrap()
                .len(),
            2
        );
    }
    #[test]
    fn personal_migration_delete_blocks_old_source_paraphrase() {
        let root = tempfile::tempdir().unwrap();
        let mut store = Store::new(root.path().into()).unwrap();
        let first = store
            .write_with_source(
                &context(Actor::Organizer),
                Scope::Personal,
                "MEMORY.md",
                0,
                "old fact\n",
                "old-source",
            )
            .unwrap();
        let text = format!("old fact\n{}", "个人细节".repeat(180));
        store
            .organize_write(
                &context(Actor::Organizer),
                Scope::Personal,
                "MEMORY.md",
                first.version,
                &text,
                "new-source",
                &AtomicBool::new(false),
            )
            .unwrap();
        let plan = crate::migration::plan(&Scope::Personal, "MEMORY.md", &text, "").unwrap();
        let detail = store
            .read(&context(Actor::User), Scope::Personal, &plan[0].0)
            .unwrap();
        store
            .delete(
                &context(Actor::User),
                Scope::Personal,
                &plan[0].0,
                detail.version,
            )
            .unwrap();
        assert!(matches!(
            store.write_with_source(
                &context(Actor::Organizer),
                Scope::Personal,
                "topics/rephrased.md",
                0,
                "new phrasing",
                "old-source"
            ),
            Err(MemoryError::Forbidden)
        ));
        assert_eq!(
            store
                .versions(&context(Actor::User), Scope::Personal, "MEMORY.md")
                .unwrap()
                .len(),
            2
        );
    }
    #[test]
    fn migration_does_not_reanimate_forgotten_line_or_cancelled_ticket() {
        let root = tempfile::tempdir().unwrap();
        let mut store = Store::new(root.path().into()).unwrap();
        let old = store
            .write_with_source(
                &context(Actor::Agent),
                scope(),
                "topics/old.md",
                0,
                "---\ndescription: old\n---\nforgotten fact\n",
                "old-source",
            )
            .unwrap();
        store
            .delete(&context(Actor::User), scope(), "topics/old.md", old.version)
            .unwrap();
        let text = format!("forgotten fact\n{}", body());
        assert!(matches!(
            store.organize_write(
                &context(Actor::Organizer),
                scope(),
                "MEMORY.md",
                0,
                &text,
                "fresh-source",
                &AtomicBool::new(false)
            ),
            Err(MemoryError::Forbidden)
        ));
        assert!(matches!(
            store.organize_write(
                &context(Actor::Organizer),
                scope(),
                "MEMORY.md",
                0,
                &body(),
                "fresh-source",
                &AtomicBool::new(true)
            ),
            Err(MemoryError::Disabled)
        ));
        assert!(!root.path().join("migration.json").exists());
    }
}

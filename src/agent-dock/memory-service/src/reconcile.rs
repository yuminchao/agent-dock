use crate::{
    protocol::MemoryError,
    store::{Journal, digest, disk, durable, guard, record},
};
use codync_mem::{files, rusqlite::Connection};
use std::{
    fs,
    path::{Path, PathBuf},
};
type Result<T> = std::result::Result<T, MemoryError>;
/// 建立计数表并导入旧数据库中已知的作用域最高序号。
/// Args: conn: 已完成记忆表迁移的连接；t: UTC 毫秒。
/// Returns: 计数表初始化结果。
/// Raises: 数据库操作失败时返回 Unavailable。
pub(crate) fn install_clock(conn: &Connection, t: i64) -> Result<()> {
    let tx = conn.unchecked_transaction().map_err(err)?;
    crate::revisions::install(&tx).map_err(err)?;
    crate::notice::install(&tx).map_err(err)?;
    tx.execute(
        "INSERT OR IGNORE INTO dock_memory_clock(scope,rev,ctime,mtime)
         SELECT bot,MAX(rev),?1,?1 FROM (
             SELECT bot,rev FROM memory_files
             UNION ALL
             SELECT bot,rev FROM memory_file_versions
         ) GROUP BY bot",
        [t],
    )
    .map_err(err)?;
    tx.commit().map_err(err)
}

fn err<T>(_: T) -> MemoryError {
    MemoryError::Unavailable
}
fn path(root: &Path, j: &Journal) -> Result<(PathBuf, Vec<std::fs::File>)> {
    if crate::scope::document_directory(j.bot.as_deref(), &j.name)? != j.directory {
        return Err(MemoryError::InvalidPath);
    }
    let guards = guard(root, &j.directory)?;
    Ok((
        root.join(&j.directory)
            .join(j.name.rsplit('/').next().unwrap()),
        guards,
    ))
}
/// 归档日志与备份；异常双方正文始终保留供用户恢复。
/// Args: root: 受控根目录。
/// Returns: 空值。
/// Raises: 无法保留恢复材料时返回 Unavailable。
fn archive(root: &Path) -> Result<()> {
    let _g = guard(root, "recovery")?;
    let id = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_err(err)?
        .as_nanos();
    for name in [
        "transaction.stage",
        "transaction.json",
        "transaction.backup",
        "transaction.target",
    ] {
        let p = root.join(name);
        if p.exists() {
            let _file = crate::store::open_regular(&p, false, false, true)?;
            fs::rename(p, root.join("recovery").join(format!("{id}-{name}"))).map_err(err)?;
        }
    }
    Ok(())
}
/// 根据磁盘与持久意图恢复，不把旧内容盲写到外部修改之上。
/// Args: root: 受控根；conn: 元数据连接。
/// Returns: 已恢复或归档的空值。
/// Raises: 存储错误；无法验证的日志保持原样。
pub(crate) fn recover(root: &Path, conn: &Connection) -> Result<()> {
    conn.execute_batch("CREATE TABLE IF NOT EXISTS dock_sources(version INTEGER PRIMARY KEY,source TEXT NOT NULL,isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1)),ctime INTEGER NOT NULL DEFAULT 0,mtime INTEGER NOT NULL DEFAULT 0);").map_err(err)?;
    conn.execute_batch("CREATE TABLE IF NOT EXISTS dock_relocation_sources(version INTEGER NOT NULL,source TEXT NOT NULL,isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1)),ctime INTEGER NOT NULL DEFAULT 0,mtime INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(version,source));").map_err(err)?;
    let Some(raw) = disk(&root.join("transaction.json"))? else {
        if [
            "transaction.stage",
            "transaction.backup",
            "transaction.target",
        ]
        .iter()
        .any(|n| root.join(n).exists())
        {
            archive(root)?;
        }
        return Ok(());
    };
    let j: Journal = serde_json::from_str(&raw).map_err(err)?;
    let (target, _g) = path(root, &j)?;
    let current = disk(&target)?;
    let hash = digest(current.as_deref());
    let desired = digest(j.content.as_deref());
    let old = files::get(conn, j.bot.as_deref(), &j.name).map_err(err)?;
    let version = old.as_ref().map_or(0, |v| v.version as u64);
    if hash == desired && version == j.old_version {
        // 仅确认已落盘的目标，未替换的草稿从不自动覆盖磁盘。
        let backup = disk(&root.join("transaction.backup"))?;
        if j.old_hash.is_empty() || digest(backup.as_deref()) == j.old_hash {
            record(conn, &j, crate::store::observed_time(&target)?)?;
        } else if backup.is_some() {
            let saved = root.join("transaction.backup");
            let draft = root.join("transaction.target");
            if target.exists() {
                replace(&target, &saved, &draft)?;
            } else {
                move_new(&saved, &target)?;
            }
        }
    }
    archive(root)
}
/// 执行持久意图、同卷临时文件、带备份原子替换和数据库提交。
/// Args: root/conn: 受控存储；j: 已授权意图；target: 已锁定父目录内目标。
/// Returns: 空值。
/// Raises: Conflict 保留并恢复用户在核对后的编辑；其他错误保留日志。
pub(crate) fn commit(root: &Path, conn: &Connection, j: &Journal, target: &Path) -> Result<()> {
    commit_at(root, conn, j, target, None)
}
fn commit_at(
    root: &Path,
    conn: &Connection,
    j: &Journal,
    target: &Path,
    fault: Option<u8>,
) -> Result<()> {
    let intent = root.join("transaction.json");
    let temp = root.join("transaction.target");
    let backup = root.join("transaction.backup");
    let staged = root.join("transaction.stage");
    durable(&staged, &serde_json::to_vec(j).map_err(err)?)?;
    move_new(&staged, &intent)?;
    stop(fault, 1)?;
    if let Some(c) = &j.content {
        durable(&temp, c.as_bytes())?;
    }
    stop(fault, 2)?;
    if j.old_hash.is_empty() {
        if j.content.is_some() {
            move_new(&temp, target)?;
        }
    } else if j.content.is_some() {
        replace(target, &temp, &backup)?;
    } else {
        move_new(target, &backup)?;
    }
    stop(fault, 3)?;
    if !j.old_hash.is_empty() && digest(disk(&backup)?.as_deref()) != j.old_hash {
        if target.exists() {
            replace(target, &backup, &temp)?;
        } else {
            move_new(&backup, target)?;
        }
        archive(root)?;
        return Err(MemoryError::Conflict);
    }
    record(conn, j, crate::store::observed_time(target)?)?;
    stop(fault, 4)?;
    archive(root)?;
    stop(fault, 5)
}
fn stop(fault: Option<u8>, phase: u8) -> Result<()> {
    if fault == Some(phase) {
        Err(MemoryError::Unavailable)
    } else {
        Ok(())
    }
}
#[cfg(windows)]
fn wide(p: &Path) -> Vec<u16> {
    use std::os::windows::ffi::OsStrExt;
    p.as_os_str().encode_wide().chain(Some(0)).collect()
}
#[cfg(windows)]
#[link(name = "kernel32")]
unsafe extern "system" {
    fn ReplaceFileW(
        replaced: *const u16,
        replacement: *const u16,
        backup: *const u16,
        flags: u32,
        exclude: *mut std::ffi::c_void,
        reserved: *mut std::ffi::c_void,
    ) -> i32;
    fn MoveFileExW(existing: *const u16, new: *const u16, flags: u32) -> i32;
}
fn move_new(from: &Path, to: &Path) -> Result<()> {
    #[cfg(windows)]
    {
        let a = wide(from);
        let b = wide(to);
        if unsafe { MoveFileExW(a.as_ptr(), b.as_ptr(), 8) } == 0 {
            return Err(MemoryError::Conflict);
        }
        Ok(())
    }
    #[cfg(not(windows))]
    {
        if to.exists() {
            return Err(MemoryError::Conflict);
        }
        fs::rename(from, to).map_err(err)
    }
}
fn replace(target: &Path, new: &Path, backup: &Path) -> Result<()> {
    #[cfg(windows)]
    {
        let a = wide(target);
        let b = wide(new);
        let c = wide(backup);
        if unsafe {
            ReplaceFileW(
                a.as_ptr(),
                b.as_ptr(),
                c.as_ptr(),
                0,
                std::ptr::null_mut(),
                std::ptr::null_mut(),
            )
        } == 0
        {
            return Err(MemoryError::Conflict);
        }
        Ok(())
    }
    #[cfg(not(windows))]
    {
        fs::hard_link(target, backup).map_err(err)?;
        fs::rename(new, target).map_err(err)
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    use crate::{
        scope::{Actor, Context, Scope},
        store::Store,
    };
    #[test]
    fn recovery_rejects_mismatched_scope_directory_and_device_names() {
        for (directory, bot, name) in [
            ("shared-memory", Some("workspace:a"), "lesson.md"),
            ("workspaces/a/memory", None, "lesson.md"),
            ("shared-memory", None, "adr/0001-test.md"),
            ("shared-memory", None, "con.md"),
        ] {
            let d = tempfile::tempdir().unwrap();
            drop(Store::new(d.path().into()).unwrap());
            let j = Journal {
                directory: directory.into(),
                bot: bot.map(str::to_owned),
                name: name.into(),
                old_hash: String::new(),
                old_version: 0,
                content: Some("injected".into()),
                author: "user".into(),
                cause: "edit".into(),
                source: None,
                inherited_sources: Vec::new(),
            };
            fs::create_dir_all(d.path().join(directory)).unwrap();
            fs::write(
                d.path()
                    .join(directory)
                    .join(name.rsplit('/').next().unwrap()),
                "injected",
            )
            .unwrap();
            fs::write(
                d.path().join("transaction.json"),
                serde_json::to_vec(&j).unwrap(),
            )
            .unwrap();
            assert!(
                Store::new(d.path().into()).is_err(),
                "accepted scope mismatch: {directory}/{name}"
            );
        }
    }
    #[test]
    fn external_edit_between_observation_and_replace_is_restored_with_draft() {
        for content in [Some("candidate".to_owned()), None] {
            for fault in [None, Some(3)] {
                let d = tempfile::tempdir().unwrap();
                let mut store = Store::new(d.path().into()).unwrap();
                let ctx = Context {
                    workspace_id: "a".into(),
                    actor: Actor::User,
                };
                let scope = Scope::Project("a".into());
                let old = store
                    .write(&ctx, scope.clone(), "lesson.md", 0, "old")
                    .unwrap();
                drop(store);
                let conn = Connection::open(d.path().join("memory.sqlite")).unwrap();
                let target = d.path().join("workspaces/a/memory/lesson.md");
                let j = Journal {
                    directory: "workspaces/a/memory".into(),
                    bot: Some("workspace:a".into()),
                    name: "lesson.md".into(),
                    old_hash: files::hash("old"),
                    old_version: old.version,
                    content: content.clone(),
                    author: "user".into(),
                    cause: if content.is_some() { "edit" } else { "delete" }.into(),
                    source: None,
                    inherited_sources: Vec::new(),
                };
                // 模拟读取核对完成后、原子替换前，非协作编辑器的落盘。
                fs::write(&target, "external newer user text").unwrap();
                assert!(commit_at(d.path(), &conn, &j, &target, fault).is_err());
                drop(conn);
                let mut store = Store::new(d.path().into()).unwrap();
                assert_eq!(
                    store
                        .read(&ctx, scope.clone(), "lesson.md")
                        .unwrap()
                        .content,
                    "external newer user text"
                );
                assert!(
                    store
                        .versions(&ctx, scope, "lesson.md")
                        .unwrap()
                        .iter()
                        .all(|v| v.content.as_deref() != Some("candidate"))
                );
                if content.is_some() {
                    assert!(fs::read_dir(d.path().join("recovery")).unwrap().any(|p| {
                        p.unwrap()
                            .file_name()
                            .to_string_lossy()
                            .ends_with("transaction.target")
                    }));
                }
            }
        }
    }
    #[test]
    fn every_durable_fault_recovers_without_duplicate_versions() {
        for phase in 1..=5 {
            let d = tempfile::tempdir().unwrap();
            let mut store = Store::new(d.path().into()).unwrap();
            let ctx = Context {
                workspace_id: "a".into(),
                actor: Actor::User,
            };
            let scope = Scope::Project("a".into());
            let old = store
                .write(&ctx, scope.clone(), "lesson.md", 0, "old")
                .unwrap();
            drop(store);
            let conn = Connection::open(d.path().join("memory.sqlite")).unwrap();
            let j = Journal {
                directory: "workspaces/a/memory".into(),
                bot: Some("workspace:a".into()),
                name: "lesson.md".into(),
                old_hash: files::hash("old"),
                old_version: old.version,
                content: Some("new".into()),
                author: "user".into(),
                cause: "edit".into(),
                source: None,
                inherited_sources: Vec::new(),
            };
            let target = d.path().join("workspaces/a/memory/lesson.md");
            assert!(commit_at(d.path(), &conn, &j, &target, Some(phase)).is_err());
            drop(conn);
            let mut store = Store::new(d.path().into()).unwrap();
            let doc = store.read(&ctx, scope.clone(), "lesson.md").unwrap();
            assert_eq!(doc.content, if phase < 3 { "old" } else { "new" });
            let conn = Connection::open(d.path().join("memory.sqlite")).unwrap();
            let revs: Vec<_> = files::versions(&conn, Some("workspace:a"), "lesson.md", 10)
                .unwrap()
                .iter()
                .map(|v| v.rev)
                .collect();
            assert_eq!(revs, if phase < 3 { vec![1] } else { vec![2, 1] });
            drop(conn);
            let count = store
                .versions(&ctx, scope.clone(), "lesson.md")
                .unwrap()
                .len();
            drop(store);
            let mut store = Store::new(d.path().into()).unwrap();
            assert_eq!(
                store.versions(&ctx, scope, "lesson.md").unwrap().len(),
                count
            );
        }
    }
    #[test]
    fn orphaned_staging_and_cleanup_artifacts_preserve_drafts_without_blocking() {
        for name in [
            "transaction.stage",
            "transaction.target",
            "transaction.backup",
        ] {
            let d = tempfile::tempdir().unwrap();
            drop(Store::new(d.path().into()).unwrap());
            fs::write(d.path().join(name), "uncommitted draft").unwrap();
            let mut store = Store::new(d.path().into()).unwrap();
            let ctx = Context {
                workspace_id: "a".into(),
                actor: Actor::User,
            };
            store
                .write(&ctx, Scope::Personal, "MEMORY.md", 0, "new request")
                .unwrap();
            assert!(fs::read_dir(d.path().join("recovery")).unwrap().any(|p| {
                fs::read_to_string(p.unwrap().path()).unwrap_or_default() == "uncommitted draft"
            }));
        }
    }
}

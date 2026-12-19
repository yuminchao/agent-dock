use codync_mem::rusqlite::{self, Connection, params};

/// 确保作用域计数表存在。
/// Args: db: SQLite 连接。
/// Returns: 建表结果。
/// Raises: 建表失败时返回 SQLite 错误。
pub(crate) fn install(db: &Connection) -> rusqlite::Result<()> {
    db.execute_batch(
        "CREATE TABLE IF NOT EXISTS dock_memory_clock(
            scope TEXT PRIMARY KEY, rev INTEGER NOT NULL, floor INTEGER NOT NULL DEFAULT 0,
            isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN(0,1)),
            ctime INTEGER NOT NULL, mtime INTEGER NOT NULL
        );",
    )
}

/// 在调用方的事务中分配下一个作用域变更序号。
/// Args: db: 写事务连接；scope: 宿主绑定作用域；t: UTC 毫秒。
/// Returns: 该作用域的新序号。
/// Raises: 分配失败时返回 SQLite 错误。
pub(crate) fn next(db: &Connection, scope: &str, t: i64) -> rusqlite::Result<i64> {
    db.query_row(
        "INSERT INTO dock_memory_clock(scope,rev,ctime,mtime) VALUES(?1,1,?2,?2)
         ON CONFLICT(scope) DO UPDATE SET rev=rev+1,mtime=excluded.mtime RETURNING rev",
        params![scope, t],
        |row| row.get(0),
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{
        protocol::MemoryError,
        scope::{Actor, Context, Scope},
        store::Store,
    };

    #[test]
    fn rollback_rev() -> codync_mem::rusqlite::Result<()> {
        let mut db = codync_mem::rusqlite::Connection::open_in_memory()?;
        install(&db)?;
        {
            let tx = db.transaction()?;
            assert_eq!(next(&tx, "A", 1)?, 1);
        }
        assert_eq!(next(&db, "A", 2)?, 1);
        assert_eq!(next(&db, "A", 3)?, 2);
        install(&db)?;
        assert_eq!(next(&db, "A", 4)?, 3);
        assert_eq!(next(&db, "B", 4)?, 1);
        Ok(())
    }

    #[test]
    fn store_revisions_track_effective_changes_per_scope() {
        let root = tempfile::tempdir().unwrap();
        let mut store = Store::new(root.path().into()).unwrap();
        let ctx = Context {
            workspace_id: "a".into(),
            actor: Actor::User,
        };
        let scope = Scope::Project("a".into());
        let name = "lesson.md";
        let first = store.write(&ctx, scope.clone(), name, 0, "first").unwrap();
        let same = store
            .write(&ctx, scope.clone(), name, first.version, "first")
            .unwrap();
        assert_eq!(same.version, first.version);
        assert!(matches!(
            store.write(&ctx, scope.clone(), name, 0, "stale"),
            Err(MemoryError::Conflict)
        ));
        std::fs::write(root.path().join("workspaces/a/memory/lesson.md"), "manual").unwrap();
        let manual = store.read(&ctx, scope.clone(), name).unwrap();
        store
            .delete(&ctx, scope.clone(), name, manual.version)
            .unwrap();
        let deleted = store.read(&ctx, scope.clone(), name).unwrap();
        store
            .restore(&ctx, scope.clone(), name, deleted.version, first.version)
            .unwrap();
        let versions = store.versions(&ctx, scope, name).unwrap();
        assert_eq!(
            versions
                .iter()
                .map(|v| (v.rev, v.content.as_deref()))
                .collect::<Vec<_>>(),
            vec![
                (4, Some("first")),
                (3, None),
                (2, Some("manual")),
                (1, Some("first"))
            ]
        );
        store
            .write(&ctx, Scope::Personal, "MEMORY.md", 0, "personal")
            .unwrap();
        assert_eq!(
            store.versions(&ctx, Scope::Personal, "MEMORY.md").unwrap()[0].rev,
            1
        );
    }

    #[test]
    fn upgrade_keeps_history_and_preserves_existing_clock() {
        let root = tempfile::tempdir().unwrap();
        let mut store = Store::new(root.path().into()).unwrap();
        let ctx = Context {
            workspace_id: "a".into(),
            actor: Actor::User,
        };
        let scope = Scope::Project("a".into());
        let first = store
            .write(&ctx, scope.clone(), "lesson.md", 0, "old")
            .unwrap();
        drop(store);
        let db = Connection::open(root.path().join("memory.sqlite")).unwrap();
        db.execute_batch(
            "DROP TABLE dock_memory_clock;
             UPDATE memory_file_versions SET rev=0;
             UPDATE memory_files SET rev=1;",
        )
        .unwrap();
        let mut store = Store::new(root.path().into()).unwrap();
        store
            .write(&ctx, scope.clone(), "lesson.md", first.version, "new")
            .unwrap();
        drop(store);
        drop(Store::new(root.path().into()).unwrap());
        let rev: i64 = db
            .query_row(
                "SELECT rev FROM dock_memory_clock WHERE scope='workspace:a'",
                [],
                |row| row.get(0),
            )
            .unwrap();
        assert_eq!(rev, 2);
        let old = codync_mem::files::version(&db, first.version as i64)
            .unwrap()
            .unwrap();
        assert_eq!(old.rev, 0);
    }
}

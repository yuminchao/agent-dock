use crate::protocol::MemoryError;

const TABLES: &[&str] = &[
    "memory_meta",
    "memory_entries",
    "memory_tombstones",
    "memory_dreams",
    "memory_dream_changes",
    "memory_files",
    "memory_file_versions",
    "memory_dream_files",
    "memory_facts",
    "memory_dream_lines",
];

/// 在隔离连接上完成上游迁移，再原子补齐管理元数据；不开放生产写入。
///
/// Args: conn: 调用方提供的连接。
/// Returns: 兼容准备成功结果。
/// Raises: Unavailable 表示数据库操作或系统时钟失败。
pub fn migrate(conn: &codync_mem::rusqlite::Connection) -> Result<(), MemoryError> {
    codync_mem::schema::migrate(conn).map_err(|_| MemoryError::Unavailable)?;
    let now = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_err(|_| MemoryError::Unavailable)?
        .as_millis();
    let now = i64::try_from(now).map_err(|_| MemoryError::Unavailable)?;
    prepare_metadata(conn, now).map_err(|_| MemoryError::Unavailable)
}

/// 原子补齐十张兼容表的字段并回填零时间；文件观察时间保持原语义。
///
/// Args: conn: 已完成上游迁移的连接；now: 实际迁移 UTC 毫秒。
/// Returns: 事务提交结果。
/// Raises: SQLite 错误导致本轮字段修改和回填全部回滚。
fn prepare_metadata(
    conn: &codync_mem::rusqlite::Connection,
    now: i64,
) -> codync_mem::rusqlite::Result<()> {
    let tx = conn.unchecked_transaction()?;
    for table in TABLES {
        let mut stmt = tx.prepare(&format!("PRAGMA table_info({table})"))?;
        let columns = stmt
            .query_map([], |row| row.get::<_, String>(1))?
            .collect::<codync_mem::rusqlite::Result<Vec<_>>>()?;
        drop(stmt);
        for (name, definition) in [
            (
                "isvalid",
                "INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1))",
            ),
            ("ctime", "INTEGER NOT NULL DEFAULT 0"),
            ("mtime", "INTEGER NOT NULL DEFAULT 0"),
        ] {
            if !columns.iter().any(|column| column == name) {
                tx.execute_batch(&format!(
                    "ALTER TABLE {table} ADD COLUMN {name} {definition}"
                ))?;
            }
        }
        tx.execute(
            &format!("UPDATE {table} SET ctime = ?1 WHERE ctime = 0"),
            [now],
        )?;
        // memory_files.mtime 是文件观察时间，不可伪装为管理修改时间。
        if *table != "memory_files" {
            tx.execute(
                &format!("UPDATE {table} SET mtime = ?1 WHERE mtime = 0"),
                [now],
            )?;
        }
    }
    tx.commit()
}

#[cfg(test)]
mod tests {
    use super::*;
    use codync_mem::rusqlite::Connection;

    #[test]
    fn fresh_metadata_contract() {
        let conn = Connection::open_in_memory().unwrap();
        migrate(&conn).unwrap();
        for table in TABLES {
            for field in ["isvalid", "ctime", "mtime"] {
                if *table == "memory_files" && field == "mtime" {
                    continue;
                }
                let (kind, required, default): (String, i64, String) = conn.query_row(
                    &format!("SELECT type, [notnull], dflt_value FROM pragma_table_info('{table}') WHERE name=?1"),
                    [field], |row| Ok((row.get(0)?, row.get(1)?, row.get(2)?))).unwrap();
                assert_eq!(
                    (kind.as_str(), required, default.as_str()),
                    ("INTEGER", 1, if field == "isvalid" { "1" } else { "0" })
                );
            }
        }
    }

    #[test]
    fn backfill_preserves_existing_values_and_repeat() {
        let conn = Connection::open_in_memory().unwrap();
        codync_mem::schema::migrate(&conn).unwrap();
        conn.execute("INSERT INTO memory_dreams(bot,at) VALUES('bot',42)", [])
            .unwrap();
        prepare_metadata(&conn, 1234).unwrap();
        conn.execute("UPDATE memory_dreams SET ctime=99", [])
            .unwrap();
        prepare_metadata(&conn, 5678).unwrap();
        let values: (i64, i64, i64) = conn
            .query_row("SELECT ctime,mtime,at FROM memory_dreams", [], |r| {
                Ok((r.get(0)?, r.get(1)?, r.get(2)?))
            })
            .unwrap();
        assert_eq!(values, (99, 1234, 42));
    }

    #[test]
    fn failed_metadata_transaction_rolls_back() {
        let conn = Connection::open_in_memory().unwrap();
        codync_mem::schema::migrate(&conn).unwrap();
        conn.execute_batch("DROP TABLE memory_dream_lines").unwrap();
        assert!(prepare_metadata(&conn, 1234).is_err());
        let count: i64 = conn
            .query_row(
                "SELECT count(*) FROM pragma_table_info('memory_meta') WHERE name='ctime'",
                [],
                |r| r.get(0),
            )
            .unwrap();
        assert_eq!(count, 0);
    }
}

//! The crate's own tables and their migrations, versioned apart from the caller's schema.

use rusqlite::{Connection, OptionalExtension};

const MIGRATIONS: &[&str] = &[
    // 1: entries, tombstones and the dream log.
    "CREATE TABLE memory_entries (
        isvalid INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1)),
        ctime INTEGER NOT NULL DEFAULT 0,
        mtime INTEGER NOT NULL DEFAULT 0,
        id INTEGER PRIMARY KEY,
        bot TEXT,
        state TEXT NOT NULL,
        text TEXT NOT NULL,
        author TEXT NOT NULL,
        author_bot TEXT,
        pinned INTEGER NOT NULL DEFAULT 0,
        superseded_by INTEGER,
        room TEXT,
        evidence TEXT NOT NULL DEFAULT '',
        created_at INTEGER NOT NULL,
        updated_at INTEGER NOT NULL,
        rev INTEGER NOT NULL
    );
    CREATE INDEX memory_entries_bot ON memory_entries (bot, state);
    CREATE TABLE memory_tombstones (
        isvalid INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1)),
        ctime INTEGER NOT NULL DEFAULT 0,
        mtime INTEGER NOT NULL DEFAULT 0,
        scope TEXT NOT NULL,
        hash TEXT NOT NULL,
        PRIMARY KEY (scope, hash)
    ) WITHOUT ROWID;
    CREATE TABLE memory_dreams (
        isvalid INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1)),
        ctime INTEGER NOT NULL DEFAULT 0,
        mtime INTEGER NOT NULL DEFAULT 0,
        id INTEGER PRIMARY KEY,
        bot TEXT NOT NULL,
        at INTEGER NOT NULL,
        undone INTEGER NOT NULL DEFAULT 0
    );
    CREATE INDEX memory_dreams_bot ON memory_dreams (bot, at);
    CREATE TABLE memory_dream_changes (
        isvalid INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1)),
        ctime INTEGER NOT NULL DEFAULT 0,
        mtime INTEGER NOT NULL DEFAULT 0,
        dream INTEGER NOT NULL,
        entry INTEGER NOT NULL,
        change TEXT NOT NULL
    );
    CREATE INDEX memory_dream_changes_dream ON memory_dream_changes (dream);",
    // 2: long-form files (the layer's key is '' for the shared one), their versions, and the ones dreaming wrote.
    "CREATE TABLE memory_files (
        isvalid INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1)),
        ctime INTEGER NOT NULL DEFAULT 0,
        mtime INTEGER NOT NULL DEFAULT 0,
        bot TEXT NOT NULL,
        name TEXT NOT NULL,
        hash TEXT NOT NULL,
        size INTEGER NOT NULL,
        observed_mtime INTEGER NOT NULL,
        description TEXT,
        tokens INTEGER NOT NULL,
        version INTEGER NOT NULL,
        updated_at INTEGER NOT NULL,
        rev INTEGER NOT NULL,
        PRIMARY KEY (bot, name)
    ) WITHOUT ROWID;
    CREATE TABLE memory_file_versions (
        isvalid INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1)),
        ctime INTEGER NOT NULL DEFAULT 0,
        mtime INTEGER NOT NULL DEFAULT 0,
        id INTEGER PRIMARY KEY,
        bot TEXT NOT NULL,
        name TEXT NOT NULL,
        content TEXT,
        author TEXT NOT NULL,
        author_bot TEXT,
        cause TEXT NOT NULL,
        at INTEGER NOT NULL,
        rev INTEGER NOT NULL
    );
    CREATE INDEX memory_file_versions_file ON memory_file_versions (bot, name, id);
    CREATE TABLE memory_dream_files (
        isvalid INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1)),
        ctime INTEGER NOT NULL DEFAULT 0,
        mtime INTEGER NOT NULL DEFAULT 0,
        dream INTEGER NOT NULL,
        version INTEGER NOT NULL
    );
    CREATE INDEX memory_dream_files_dream ON memory_dream_files (dream);",
    // 3: entry ids are never reused, so an old undo line, a dream's undo or a bot's stale id can't reach a newer
    // entry. Ids the dream log still names count as used.
    "CREATE TABLE memory_entries_new (
        isvalid INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1)),
        ctime INTEGER NOT NULL DEFAULT 0,
        mtime INTEGER NOT NULL DEFAULT 0,
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        bot TEXT,
        state TEXT NOT NULL,
        text TEXT NOT NULL,
        author TEXT NOT NULL,
        author_bot TEXT,
        pinned INTEGER NOT NULL DEFAULT 0,
        superseded_by INTEGER,
        room TEXT,
        evidence TEXT NOT NULL DEFAULT '',
        created_at INTEGER NOT NULL,
        updated_at INTEGER NOT NULL,
        rev INTEGER NOT NULL
    );
    INSERT INTO memory_entries_new (isvalid, ctime, mtime, id, bot, state, text, author, author_bot, pinned, superseded_by, room, evidence, created_at, updated_at, rev) SELECT isvalid, ctime, mtime, id, bot, state, text, author, author_bot, pinned, superseded_by, room, evidence, created_at, updated_at, rev FROM memory_entries;
    DROP TABLE memory_entries;
    ALTER TABLE memory_entries_new RENAME TO memory_entries;
    CREATE INDEX memory_entries_bot ON memory_entries (bot, state);
    DELETE FROM sqlite_sequence WHERE name = 'memory_entries';
    INSERT INTO sqlite_sequence (name, seq) SELECT 'memory_entries', max(
        coalesce((SELECT max(id) FROM memory_entries), 0),
        coalesce((SELECT max(entry) FROM memory_dream_changes), 0));",
    // 4: memory is files. Who wrote each fact of a layer's MEMORY.md and what it was learned from, and the lines a
    // dream added and removed. The entries move into the files once (`legacy`), which drops their tables.
    "CREATE TABLE memory_facts (
        isvalid INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1)),
        ctime INTEGER NOT NULL DEFAULT 0,
        mtime INTEGER NOT NULL DEFAULT 0,
        bot TEXT NOT NULL,
        fingerprint TEXT NOT NULL,
        author TEXT NOT NULL,
        author_bot TEXT,
        message TEXT,
        at INTEGER NOT NULL,
        PRIMARY KEY (bot, fingerprint)
    ) WITHOUT ROWID;
    CREATE TABLE memory_dream_lines (
        isvalid INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1)),
        ctime INTEGER NOT NULL DEFAULT 0,
        mtime INTEGER NOT NULL DEFAULT 0,
        id INTEGER PRIMARY KEY,
        dream INTEGER NOT NULL,
        change TEXT NOT NULL,
        text TEXT NOT NULL
    );
    CREATE INDEX memory_dream_lines_dream ON memory_dream_lines (dream);",
];

/// 原子升级所有业务表，保留历史时间和文件观察时间，可重复调用。
///
/// Args: conn: 调用方连接，调用时不得已有活动事务。
/// Returns: 完成全部升级的结果。
/// Raises: SQLite 错误；失败时本次所有 DDL 和数据修改回滚。
pub fn migrate(conn: &Connection) -> rusqlite::Result<()> {
    let savepoint = conn.unchecked_transaction()?;
    migrate_inner(&savepoint)?;
    savepoint.commit()
}

/// 在同一事务内创建并升级表。
///
/// Args: conn: 迁移事务连接。
/// Returns: 全部迁移执行结果。
/// Raises: SQLite 错误。
fn migrate_inner(conn: &Connection) -> rusqlite::Result<()> {
    conn.execute_batch("CREATE TABLE IF NOT EXISTS memory_meta (key TEXT PRIMARY KEY, value INTEGER NOT NULL, isvalid INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1)), ctime INTEGER NOT NULL DEFAULT 0, mtime INTEGER NOT NULL DEFAULT 0)")?;
    metadata(conn)?;
    let done: i64 =
        conn.query_row("SELECT value FROM memory_meta WHERE key = 'schema'", [], |r| r.get(0)).optional()?.unwrap_or(0);
    if done < 0 || done > i64::try_from(MIGRATIONS.len()).map_err(|_| rusqlite::Error::InvalidQuery)? {
        return Err(rusqlite::Error::InvalidQuery);
    }
    for (version, sql) in (1_i64..).zip(MIGRATIONS).filter(|(v, _)| *v > done) {
        conn.execute_batch(sql)?;
        metadata(conn)?;
        conn.execute("INSERT INTO memory_meta (key, value, isvalid, ctime, mtime) VALUES ('schema', ?1, 1, CAST(strftime('%s','now') AS INTEGER)*1000 + CAST(substr(strftime('%f','now'),4,3) AS INTEGER), CAST(strftime('%s','now') AS INTEGER)*1000 + CAST(substr(strftime('%f','now'),4,3) AS INTEGER)) ON CONFLICT(key) DO UPDATE SET value=excluded.value, mtime=excluded.mtime", [version])?;
    }
    validate_contract(conn)?;
    Ok(())
}

/// 校验支持的最终表集合和管理字段约束，拒绝未知或弱化的结构。
///
/// Args: conn: 尚未提交的迁移连接。
/// Returns: 完整结构符合本地兼容契约时成功。
/// Raises: 缺表、旧条目表仅部分存在或字段约束不符时返回 `InvalidQuery`。
fn validate_contract(conn: &Connection) -> rusqlite::Result<()> {
    const REQUIRED: &[&str] = &[
        "memory_meta",
        "memory_tombstones",
        "memory_dreams",
        "memory_files",
        "memory_file_versions",
        "memory_dream_files",
        "memory_facts",
        "memory_dream_lines",
    ];
    let tables = {
        let mut stmt = conn.prepare("SELECT name FROM sqlite_master WHERE type='table' AND name LIKE 'memory_%'")?;
        stmt.query_map([], |r| r.get::<_, String>(0))?.collect::<rusqlite::Result<Vec<_>>>()?
    };
    let has = |name: &str| tables.iter().any(|t| t == name);
    if REQUIRED.iter().any(|t| !has(t))
        || has("memory_entries") != has("memory_dream_changes")
        || tables
            .iter()
            .any(|t| !REQUIRED.contains(&t.as_str()) && t != "memory_entries" && t != "memory_dream_changes")
    {
        return Err(rusqlite::Error::InvalidQuery);
    }
    for table in tables {
        for (field, default) in [("isvalid", "1"), ("ctime", "0"), ("mtime", "0")] {
            let actual: (String, i64, Option<String>) = conn.query_row(
                &format!("SELECT type,[notnull],dflt_value FROM pragma_table_info('{table}') WHERE name=?1"),
                [field],
                |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)),
            )?;
            if !actual.0.eq_ignore_ascii_case("INTEGER") || actual.1 != 1 || actual.2.as_deref() != Some(default) {
                return Err(rusqlite::Error::InvalidQuery);
            }
        }
        let sql: String =
            conn.query_row("SELECT sql FROM sqlite_master WHERE type='table' AND name=?1", [&table], |r| r.get(0))?;
        let normalized: String =
            sql.chars().filter(|c| !c.is_ascii_whitespace()).flat_map(char::to_lowercase).collect();
        if !normalized.contains("check(isvalidin(0,1))") {
            return Err(rusqlite::Error::InvalidQuery);
        }
    }
    Ok(())
}

/// 为已存在的表补齐管理元数据，历史零值使用实际迁移时间。
///
/// Args: conn: 迁移事务连接。
/// Returns: 元数据补齐结果。
/// Raises: SQLite 错误。
fn metadata(conn: &Connection) -> rusqlite::Result<()> {
    let tables = {
        let mut s = conn.prepare("SELECT name FROM sqlite_master WHERE type='table' AND name LIKE 'memory_%'")?;
        s.query_map([], |r| r.get::<_, String>(0))?.collect::<rusqlite::Result<Vec<_>>>()?
    };
    for table in tables {
        if !table.chars().all(|c| c.is_ascii_alphanumeric() || c == '_') {
            return Err(rusqlite::Error::InvalidQuery);
        }
        let mut columns = {
            let mut s = conn.prepare(&format!("PRAGMA table_info({table})"))?;
            s.query_map([], |r| r.get::<_, String>(1))?.collect::<rusqlite::Result<Vec<_>>>()?
        };
        if table == "memory_files" && !columns.iter().any(|c| c == "observed_mtime") {
            conn.execute_batch("ALTER TABLE memory_files RENAME COLUMN mtime TO observed_mtime")?;
            columns.retain(|c| c != "mtime");
        }
        for (field, definition) in [
            ("isvalid", "INTEGER NOT NULL DEFAULT 1 CHECK (isvalid IN (0, 1))"),
            ("ctime", "INTEGER NOT NULL DEFAULT 0"),
            ("mtime", "INTEGER NOT NULL DEFAULT 0"),
        ] {
            if !columns.iter().any(|c| c == field) {
                conn.execute_batch(&format!("ALTER TABLE {table} ADD COLUMN {field} {definition}"))?;
            }
        }
        conn.execute_batch(&format!("UPDATE {table} SET ctime=CASE WHEN ctime=0 THEN CAST(strftime('%s','now') AS INTEGER)*1000 + CAST(substr(strftime('%f','now'),4,3) AS INTEGER) ELSE ctime END, mtime=CASE WHEN mtime=0 THEN CAST(strftime('%s','now') AS INTEGER)*1000 + CAST(substr(strftime('%f','now'),4,3) AS INTEGER) ELSE mtime END WHERE ctime=0 OR mtime=0"))?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn migrates_once() {
        let conn = Connection::open_in_memory().unwrap();
        migrate(&conn).unwrap();
        migrate(&conn).unwrap();
        let version: i64 =
            conn.query_row("SELECT value FROM memory_meta WHERE key = 'schema'", [], |row| row.get(0)).unwrap();
        assert_eq!(version, i64::try_from(MIGRATIONS.len()).unwrap());
    }
}

use rusqlite::Connection;

/// 迁移独立历史表、身份约束与版本四会话启动快照。
///
/// Args:
///     connection: 已开启外键的连接。
/// Returns:
///     迁移结果。
/// Raises:
///     rusqlite::Error: 版本不支持或事务失败。
pub fn migrate(connection: &mut Connection) -> rusqlite::Result<()> {
    let version: i64 = connection.pragma_query_value(None, "user_version", |r| r.get(0))?;
    if version > 4 {
        return Err(rusqlite::Error::InvalidQuery);
    }
    if version == 4 {
        return validate_version_snapshot(connection);
    }
    if version == 3 {
        return migrate_version_snapshot(connection);
    }
    // SQLite 重建父表时必须在事务外关闭外键，事务内完成重建并核对全部外键。
    connection.pragma_update(None, "foreign_keys", "OFF")?;
    let result = migrate_transaction(connection, version);
    let restore = connection.pragma_update(None, "foreign_keys", "ON");
    result?;
    restore
}

/// 事务内重建旧消息约束并创建缺失结构。
/// Args:
///     connection: 暂停外键即时检查的连接。
///     version: 原数据库版本。
/// Returns:
///     完整迁移结果。
/// Raises:
///     rusqlite::Error: 重建、外键核验或提交失败，事务自动回滚。
fn migrate_transaction(connection: &mut Connection, version: i64) -> rusqlite::Result<()> {
    let transaction = connection.transaction()?;
    if version == 1 {
        let old: String = transaction.query_row(
            "SELECT sql FROM sqlite_master WHERE type='table' AND name='history_messages'",
            [],
            |r| r.get(0),
        )?;
        let updated = old
            .replacen("history_messages", "history_messages_v2", 1)
            .replace(
                "'user','assistant','tool'",
                "'user','assistant','tool','system'",
            )
            .replace(
                "CHECK(length(text)>0)",
                "CHECK(length(text)>0 OR json_array_length(content_blocks)>0)",
            );
        transaction.execute_batch(&updated)?;
        transaction.execute_batch("INSERT INTO history_messages_v2 SELECT * FROM history_messages; DROP TABLE history_messages; ALTER TABLE history_messages_v2 RENAME TO history_messages;")?;
    }
    transaction.execute_batch(r#"
CREATE TABLE IF NOT EXISTS history_workspaces (
 id TEXT PRIMARY KEY NOT NULL CHECK(length(trim(id))>0), name TEXT NOT NULL CHECK(length(trim(name))>0),
 isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1)), ctime INTEGER NOT NULL DEFAULT 0, mtime INTEGER NOT NULL DEFAULT 0);
CREATE TABLE IF NOT EXISTS history_clients (
 id TEXT PRIMARY KEY NOT NULL CHECK(length(trim(id))>0), workspace_id TEXT NOT NULL CHECK(length(trim(workspace_id))>0), agent_kind TEXT NOT NULL CHECK(length(trim(agent_kind))>0),
 isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1)), ctime INTEGER NOT NULL DEFAULT 0, mtime INTEGER NOT NULL DEFAULT 0,
 UNIQUE(id,workspace_id), FOREIGN KEY(workspace_id) REFERENCES history_workspaces(id));
CREATE TABLE IF NOT EXISTS history_sessions (
 id TEXT PRIMARY KEY NOT NULL CHECK(length(trim(id))>0), client_id TEXT NOT NULL CHECK(length(trim(client_id))>0), workspace_id TEXT NOT NULL CHECK(length(trim(workspace_id))>0), name TEXT NOT NULL CHECK(length(trim(name))>0), native_session_id TEXT CHECK(native_session_id IS NULL OR length(trim(native_session_id))>0),
 isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1)), ctime INTEGER NOT NULL DEFAULT 0, mtime INTEGER NOT NULL DEFAULT 0,
 UNIQUE(id,client_id,workspace_id), FOREIGN KEY(client_id,workspace_id) REFERENCES history_clients(id,workspace_id));
CREATE TABLE IF NOT EXISTS history_messages (
 id INTEGER PRIMARY KEY, workspace_id TEXT NOT NULL CHECK(length(trim(workspace_id))>0), client_id TEXT NOT NULL CHECK(length(trim(client_id))>0), session_id TEXT NOT NULL CHECK(length(trim(session_id))>0), pane_id TEXT NOT NULL CHECK(length(trim(pane_id))>0), native_session_id TEXT NOT NULL CHECK(length(trim(native_session_id))>0), message_id TEXT NOT NULL CHECK(length(trim(message_id))>0), role TEXT NOT NULL CHECK(role IN ('user','assistant','tool','system')), text TEXT NOT NULL CHECK(length(text)>0 OR json_array_length(content_blocks)>0),
 content_blocks TEXT NOT NULL DEFAULT '[]' CHECK(json_valid(content_blocks) AND json_type(content_blocks)='array'), revision INTEGER NOT NULL DEFAULT 0 CHECK(typeof(revision)='integer' AND revision>=0), is_final INTEGER NOT NULL DEFAULT 0 CHECK(is_final IN (0,1)), occurred_at_ms INTEGER NOT NULL,
 isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1)), ctime INTEGER NOT NULL DEFAULT 0, mtime INTEGER NOT NULL DEFAULT 0,
 UNIQUE(session_id,pane_id,native_session_id,message_id), FOREIGN KEY(session_id,client_id,workspace_id) REFERENCES history_sessions(id,client_id,workspace_id));
CREATE TABLE IF NOT EXISTS history_events (
 id INTEGER PRIMARY KEY, session_id TEXT NOT NULL CHECK(length(trim(session_id))>0), pane_id TEXT NOT NULL CHECK(length(trim(pane_id))>0), native_session_id TEXT NOT NULL CHECK(length(trim(native_session_id))>0), event_id TEXT NOT NULL CHECK(length(trim(event_id))>0), message_id TEXT NOT NULL CHECK(length(trim(message_id))>0), revision INTEGER NOT NULL DEFAULT 0 CHECK(typeof(revision)='integer' AND revision>=0), operation TEXT NOT NULL CHECK(operation IN ('delta','snapshot')), payload_hash TEXT NOT NULL CHECK(length(payload_hash)=64 AND payload_hash NOT GLOB '*[^0-9a-f]*'),
 isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1)), ctime INTEGER NOT NULL DEFAULT 0, mtime INTEGER NOT NULL DEFAULT 0,
 UNIQUE(session_id,pane_id,native_session_id,event_id), FOREIGN KEY(session_id,pane_id,native_session_id,message_id) REFERENCES history_messages(session_id,pane_id,native_session_id,message_id) ON DELETE CASCADE);
CREATE INDEX IF NOT EXISTS history_messages_order ON history_messages(workspace_id,session_id,occurred_at_ms,id);
CREATE INDEX IF NOT EXISTS history_messages_role ON history_messages(workspace_id,role,occurred_at_ms,id);
CREATE INDEX IF NOT EXISTS history_messages_client ON history_messages(workspace_id,client_id,session_id,occurred_at_ms,id);
PRAGMA user_version=2;
"#)?;
    let old: String = transaction.query_row(
        "SELECT sql FROM sqlite_master WHERE name='history_messages'",
        [],
        |r| r.get(0),
    )?;
    let rebuilt = old
        .replacen("history_messages", "history_messages_v3", 1)
        .replace(
            "id INTEGER PRIMARY KEY,",
            "id INTEGER PRIMARY KEY AUTOINCREMENT,",
        );
    let has_generation:bool=transaction.query_row("SELECT EXISTS(SELECT 1 FROM pragma_table_info('history_sessions') WHERE name='capture_generation')",[],|r|r.get(0))?;
    transaction.execute_batch(&rebuilt)?;
    transaction.execute_batch("INSERT INTO history_messages_v3 SELECT * FROM history_messages; DROP TABLE history_messages; ALTER TABLE history_messages_v3 RENAME TO history_messages;
CREATE INDEX history_messages_order ON history_messages(workspace_id,session_id,occurred_at_ms,id);
CREATE INDEX history_messages_role ON history_messages(workspace_id,role,occurred_at_ms,id);
CREATE INDEX history_messages_client ON history_messages(workspace_id,client_id,session_id,occurred_at_ms,id);

CREATE TABLE IF NOT EXISTS history_tombstones(session_id TEXT NOT NULL,pane_id TEXT NOT NULL,native_session_id TEXT NOT NULL,message_id TEXT NOT NULL,isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN(0,1)),ctime INTEGER NOT NULL DEFAULT 0,mtime INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(session_id,pane_id,native_session_id,message_id),FOREIGN KEY(session_id) REFERENCES history_sessions(id));
PRAGMA user_version=3;")?;
    if !has_generation {
        transaction.execute_batch("ALTER TABLE history_sessions ADD COLUMN capture_generation INTEGER NOT NULL DEFAULT 0 CHECK(typeof(capture_generation)='integer' AND capture_generation>=0);")?;
    }
    let violations: i64 =
        transaction.query_row("SELECT count(*) FROM pragma_foreign_key_check", [], |r| {
            r.get(0)
        })?;
    if violations != 0 {
        return Err(rusqlite::Error::InvalidQuery);
    }
    add_version_snapshot(&transaction)?;
    transaction.commit()
}

/// 验证版本字段的存储契约，拒绝仅伪造版本号的弱结构。
/// Args: connection: 待验证连接。Returns: 结构验证结果。Raises: SQLite结构不符合契约。
fn validate_version_snapshot(connection: &Connection) -> rusqlite::Result<()> {
    let valid: bool = connection.query_row("SELECT EXISTS(SELECT 1 FROM pragma_table_info('history_sessions') WHERE name='client_version' AND type='TEXT' AND \"notnull\"=1 AND dflt_value=char(39)||char(39))", [], |r|r.get(0))?;
    if !valid {
        return Err(rusqlite::Error::InvalidQuery);
    }
    let sql: String = connection.query_row(
        "SELECT sql FROM sqlite_master WHERE type='table' AND name='history_sessions'",
        [],
        |r| r.get(0),
    )?;
    let compact: String = sql
        .chars()
        .filter(|c| !c.is_whitespace())
        .collect::<String>()
        .to_lowercase();
    for constraint in [
        "typeof(client_version)='text'",
        "length(cast(client_versionasblob))<=256",
        "instr(client_version,char(0))=0",
    ] {
        if !compact.contains(constraint) {
            return Err(rusqlite::Error::InvalidQuery);
        }
    }
    connection.prepare("SELECT capture_generation,client_version FROM history_sessions LIMIT 0")?;
    Ok(())
}
/// 在同一事务内增加会话快照并推进版本，任何失败均回滚。
/// Args: connection: 现有版本三数据库。Returns: 迁移结果。Raises: 结构或事务错误。
fn migrate_version_snapshot(connection: &mut Connection) -> rusqlite::Result<()> {
    let tx = connection.transaction()?;
    tx.prepare("SELECT id,client_id,workspace_id,name,native_session_id,isvalid,ctime,mtime,capture_generation FROM history_sessions LIMIT 0")?;
    add_version_snapshot(&tx)?;
    let violations: i64 =
        tx.query_row("SELECT count(*) FROM pragma_foreign_key_check", [], |r| {
            r.get(0)
        })?;
    if violations != 0 {
        return Err(rusqlite::Error::InvalidQuery);
    }
    tx.commit()
}
fn add_version_snapshot(connection: &Connection) -> rusqlite::Result<()> {
    connection.execute_batch("ALTER TABLE history_sessions ADD COLUMN client_version TEXT NOT NULL DEFAULT '' CHECK(typeof(client_version)='text' AND length(CAST(client_version AS BLOB))<=256 AND instr(client_version,char(0))=0); PRAGMA user_version=4;")?;
    validate_version_snapshot(connection)
}

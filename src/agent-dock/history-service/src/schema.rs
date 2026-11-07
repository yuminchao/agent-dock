use rusqlite::Connection;

/// 创建版本一的独立历史表和身份约束。
///
/// Args:
///     connection: 已开启外键的连接。
/// Returns:
///     迁移结果。
/// Raises:
///     rusqlite::Error: 版本不支持或事务失败。
pub fn migrate(connection: &mut Connection) -> rusqlite::Result<()> {
    let version: i64 = connection.pragma_query_value(None, "user_version", |r| r.get(0))?;
    if version > 1 {
        return Err(rusqlite::Error::InvalidQuery);
    }
    let transaction = connection.transaction()?;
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
 id INTEGER PRIMARY KEY, workspace_id TEXT NOT NULL CHECK(length(trim(workspace_id))>0), client_id TEXT NOT NULL CHECK(length(trim(client_id))>0), session_id TEXT NOT NULL CHECK(length(trim(session_id))>0), pane_id TEXT NOT NULL CHECK(length(trim(pane_id))>0), native_session_id TEXT NOT NULL CHECK(length(trim(native_session_id))>0), message_id TEXT NOT NULL CHECK(length(trim(message_id))>0), role TEXT NOT NULL CHECK(role IN ('user','assistant','tool')), text TEXT NOT NULL CHECK(length(text)>0),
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
PRAGMA user_version=1;
"#)?;
    transaction.commit()
}

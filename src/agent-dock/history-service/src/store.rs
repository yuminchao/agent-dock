use crate::{HistoryError, HistoryEvent, IngestResult, Message};
use rusqlite::{Connection, OptionalExtension, params};
use sha2::{Digest, Sha256};
use std::path::Path;
pub struct History {
    pub(crate) connection: Connection,
}

pub(crate) fn now() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .expect("系统时间早于纪元")
        .as_millis() as i64
}
fn nonempty(value: &str) -> bool {
    !value.trim().is_empty()
}
pub(crate) fn valid_client_version(value: &str) -> bool {
    value.len() <= 256 && !value.contains('\0')
}
impl History {
    /// 来源只确保登记存在，不以过期 source 名称覆盖用户已保存的名称。
    /// Args: p: 宿主实际身份及新记录默认名称。Returns: 已验证绑定。Raises: 身份或存储错误。
    pub fn ensure_registered(
        &mut self,
        p: &crate::protocol::RegisterParams,
    ) -> Result<(), HistoryError> {
        let workspace_name: Option<String> = self
            .connection
            .query_row(
                "SELECT name FROM history_workspaces WHERE id=?1",
                [&p.workspace_id],
                |row| row.get(0),
            )
            .optional()?;
        let session_name: Option<String> = self
            .connection
            .query_row(
                "SELECT name FROM history_sessions WHERE id=?1",
                [&p.session_id],
                |row| row.get(0),
            )
            .optional()?;
        self.register_with_version(
            &p.workspace_id,
            workspace_name.as_deref().unwrap_or(&p.workspace_name),
            &p.client_id,
            &p.agent_kind,
            &p.session_id,
            session_name.as_deref().unwrap_or(&p.session_name),
            &p.native_session_id,
            &p.client_version,
        )
    }
    /// 打开并迁移历史数据库。
    /// Args:
    ///     path: 独立数据库路径。
    /// Returns:
    ///     历史句柄。
    /// Raises:
    ///     HistoryError: 打开或迁移失败。
    pub fn open(path: &Path) -> Result<Self, HistoryError> {
        let mut connection = Connection::open(path)?;
        connection.set_limit(rusqlite::limits::Limit::SQLITE_LIMIT_LENGTH, 1_048_576)?;
        connection.pragma_update(None, "foreign_keys", "ON")?;
        connection.busy_timeout(std::time::Duration::from_millis(3000))?;
        connection.pragma_update(None, "journal_mode", "WAL")?;
        connection.pragma_update(None, "synchronous", "FULL")?;
        crate::schema::migrate(&mut connection)?;
        Ok(Self { connection })
    }
    /// 登记项目、客户端和会话，禁止重新绑定已存在身份。
    /// Args:
    ///     workspace_id, workspace_name: 项目身份与名称快照。
    ///     client_id, agent_kind: 客户端身份与类型。
    ///     session_id, session_name, native_session_id: 会话身份、名称与来源身份；来源未就绪可为空。
    /// Returns:
    ///     原子登记结果。
    /// Raises:
    ///     HistoryError: 身份冲突、非法输入或存储错误。
    #[allow(clippy::too_many_arguments)]
    pub fn register(
        &mut self,
        workspace_id: &str,
        workspace_name: &str,
        client_id: &str,
        agent_kind: &str,
        session_id: &str,
        session_name: &str,
        native_session_id: &str,
    ) -> Result<(), HistoryError> {
        self.register_with_version(
            workspace_id,
            workspace_name,
            client_id,
            agent_kind,
            session_id,
            session_name,
            native_session_id,
            "",
        )
    }
    /// 原子登记会话最近一次启动时探测到的真实客户端版本快照。
    /// Args:
    ///     workspace_id, workspace_name, client_id, agent_kind: 宿主验证的作用域与默认名称。
    ///     session_id, session_name, native_session_id: 应用会话与真实来源身份。
    ///     client_version: 最多256个UTF-8字节且不含NUL；空值保留已有快照。
    /// Returns:
    ///     登记结果；已有消息不补写版本或重算事件摘要。
    /// Raises:
    ///     HistoryError: 输入无效、身份冲突或存储失败。
    #[allow(clippy::too_many_arguments)]
    pub fn register_with_version(
        &mut self,
        workspace_id: &str,
        workspace_name: &str,
        client_id: &str,
        agent_kind: &str,
        session_id: &str,
        session_name: &str,
        native_session_id: &str,
        client_version: &str,
    ) -> Result<(), HistoryError> {
        if !valid_client_version(client_version) {
            return Err(HistoryError::InvalidEvent);
        }
        if ![
            workspace_id,
            workspace_name,
            client_id,
            agent_kind,
            session_id,
            session_name,
        ]
        .into_iter()
        .all(nonempty)
        {
            return Err(HistoryError::InvalidEvent);
        }
        let tx = self.connection.transaction()?;
        let client: Option<(String, String, i64)> = tx
            .query_row(
                "SELECT workspace_id,agent_kind,isvalid FROM history_clients WHERE id=?1",
                [client_id],
                |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)),
            )
            .optional()?;
        if client.is_some_and(|c| c != (workspace_id.into(), agent_kind.into(), 1)) {
            return Err(HistoryError::IdentityMismatch);
        }
        let session: Option<(String,String,Option<String>,i64)> = tx.query_row("SELECT workspace_id,client_id,native_session_id,isvalid FROM history_sessions WHERE id=?1", [session_id], |r| Ok((r.get(0)?,r.get(1)?,r.get(2)?,r.get(3)?))).optional()?;
        if session.as_ref().is_some_and(|s| {
            s.0 != workspace_id
                || s.1 != client_id
                || s.3 != 1
                || s.2.as_ref().is_some_and(|n| n != native_session_id)
        }) {
            return Err(HistoryError::IdentityMismatch);
        }
        let timestamp = now();
        let valid_workspace: Option<i64> = tx
            .query_row(
                "SELECT isvalid FROM history_workspaces WHERE id=?1",
                [workspace_id],
                |r| r.get(0),
            )
            .optional()?;
        if valid_workspace == Some(0) {
            return Err(HistoryError::IdentityMismatch);
        }
        tx.execute("INSERT INTO history_workspaces(id,name,ctime,mtime) VALUES(?1,?2,?3,?3) ON CONFLICT(id) DO UPDATE SET name=excluded.name,mtime=max(history_workspaces.mtime+1,excluded.mtime)", params![workspace_id,workspace_name,timestamp])?;
        tx.execute("INSERT INTO history_clients(id,workspace_id,agent_kind,ctime,mtime) VALUES(?1,?2,?3,?4,?4) ON CONFLICT(id) DO NOTHING", params![client_id,workspace_id,agent_kind,timestamp])?;
        tx.execute("INSERT INTO history_sessions(id,workspace_id,client_id,name,native_session_id,ctime,mtime,client_version) VALUES(?1,?2,?3,?4,?5,?6,?6,?7) ON CONFLICT(id) DO UPDATE SET name=excluded.name,client_version=CASE WHEN excluded.client_version='' THEN history_sessions.client_version ELSE excluded.client_version END,native_session_id=coalesce(history_sessions.native_session_id,excluded.native_session_id),mtime=max(history_sessions.mtime+1,excluded.mtime)", params![session_id,workspace_id,client_id,session_name,if native_session_id.is_empty(){None}else{Some(native_session_id)},timestamp,client_version])?;
        tx.commit()?;
        Ok(())
    }
    /// 查询已提交消息的稳定主键，不以来源字符串冒充数据库引用。
    /// Args:
    ///     event: 已完成写入收据的完整来源身份。
    /// Returns:
    ///     当前有效消息主键；已删除或身份不匹配时为空。
    /// Raises:
    ///     HistoryError: SQLite 查询错误。
    pub fn saved_message_id(&self, event: &HistoryEvent) -> Result<Option<i64>, HistoryError> {
        self.connection.query_row(
            "SELECT id FROM history_messages WHERE workspace_id=?1 AND client_id=?2 AND session_id=?3 AND pane_id=?4 AND native_session_id=?5 AND message_id=?6 AND isvalid=1",
            params![event.workspace_id,event.client_id,event.session_id,event.pane_id,event.native_session_id,event.message_id],
            |row| row.get(0),
        ).optional().map_err(Into::into)
    }
    /// 事务内精确去重并按修订号归并可信结构化消息。
    /// Args:
    ///     event: 已由适配器识别的结构化事件，不能传入终端屏幕推断结果。
    /// Returns:
    ///     应用、重复、旧版本或缺口状态；失败不声明已保存。
    /// Raises:
    ///     HistoryError: 身份冲突、非法事件或数据库错误。
    pub fn ingest(&mut self, event: &HistoryEvent) -> Result<IngestResult, HistoryError> {
        self.ingest_inner(event, None)
    }
    /// 使用捕获代数原子核验并写入事件。
    /// Args:
    ///     event: 结构化事件；expected_generation: 排队时取得的非负代数。
    /// Returns:
    ///     旧代数返回 Stale，不持久化正文。
    /// Raises:
    ///     HistoryError: 输入或存储错误。
    pub fn ingest_captured(
        &mut self,
        event: &HistoryEvent,
        expected_generation: i64,
    ) -> Result<IngestResult, HistoryError> {
        self.ingest_inner(event, Some(expected_generation))
    }
    fn ingest_inner(
        &mut self,
        event: &HistoryEvent,
        generation: Option<i64>,
    ) -> Result<IngestResult, HistoryError> {
        let e = event;
        if ![
            &e.event_id,
            &e.workspace_id,
            &e.client_id,
            &e.session_id,
            &e.pane_id,
            &e.native_session_id,
            &e.message_id,
            &e.role,
        ]
        .into_iter()
        .all(|s| nonempty(s))
            || e.revision < 0
            || !e.content_blocks.is_array()
            || !matches!(e.role.as_str(), "user" | "assistant" | "tool" | "system")
            || !matches!(e.operation.as_str(), "delta" | "snapshot")
        {
            return Err(HistoryError::InvalidEvent);
        }
        let payload = serde_json::to_vec(e).map_err(|_| HistoryError::InvalidEvent)?;
        let payload_hash = format!("{:x}", Sha256::digest(payload));
        let tx = self.connection.transaction()?;
        let identity: bool = tx.query_row("SELECT EXISTS(SELECT 1 FROM history_sessions s JOIN history_clients c ON c.id=s.client_id AND c.workspace_id=s.workspace_id JOIN history_workspaces w ON w.id=s.workspace_id WHERE s.id=?1 AND s.client_id=?2 AND s.workspace_id=?3 AND s.native_session_id=?4 AND s.isvalid=1 AND c.isvalid=1 AND w.isvalid=1)",params![e.session_id,e.client_id,e.workspace_id,e.native_session_id],|r|r.get(0))?;
        if !identity {
            return Err(HistoryError::IdentityMismatch);
        }
        let current: i64 = tx.query_row(
            "SELECT capture_generation FROM history_sessions WHERE id=?1",
            [&e.session_id],
            |r| r.get(0),
        )?;
        if generation.is_some_and(|g| g < 0 || g != current) {
            return Ok(IngestResult::Stale);
        }
        let deleted:bool=tx.query_row("SELECT EXISTS(SELECT 1 FROM history_tombstones WHERE session_id=?1 AND pane_id=?2 AND native_session_id=?3 AND message_id=?4)",params![e.session_id,e.pane_id,e.native_session_id,e.message_id],|r|r.get(0))?;
        if deleted {
            return Ok(IngestResult::Stale);
        }
        let previous: Option<String> = tx.query_row("SELECT payload_hash FROM history_events WHERE session_id=?1 AND pane_id=?2 AND native_session_id=?3 AND event_id=?4 AND isvalid=1",params![e.session_id,e.pane_id,e.native_session_id,e.event_id],|r|r.get(0)).optional()?;
        if let Some(previous) = previous {
            return if previous == payload_hash {
                Ok(IngestResult::Duplicate)
            } else {
                Err(HistoryError::InvalidEvent)
            };
        }
        let existing: Option<(i64,String,bool,String,String,bool)> = tx.query_row("SELECT revision,text,is_final,role,content_blocks,isvalid FROM history_messages WHERE session_id=?1 AND pane_id=?2 AND native_session_id=?3 AND message_id=?4",params![e.session_id,e.pane_id,e.native_session_id,e.message_id],|r|Ok((r.get(0)?,r.get(1)?,r.get(2)?,r.get(3)?,r.get(4)?,r.get(5)?))).optional()?;
        let empty = e.text.is_empty() && e.content_blocks.as_array().unwrap().is_empty();
        if empty && (existing.is_none() || e.operation == "snapshot" || !e.is_final) {
            return Err(HistoryError::InvalidEvent);
        }
        let mut text = e.text.clone();
        let mut blocks = e.content_blocks.clone();
        if let Some((revision, old_text, final_message, role, old_blocks, valid)) = existing {
            if !valid {
                return Err(HistoryError::InvalidEvent);
            }
            if role != e.role {
                return Err(HistoryError::InvalidEvent);
            }
            if e.revision <= revision {
                return Ok(IngestResult::Stale);
            }
            if final_message && (e.operation == "delta" || !e.is_final) {
                return Err(HistoryError::InvalidEvent);
            }
            if e.operation == "delta" {
                if revision.checked_add(1) != Some(e.revision) {
                    return Ok(IngestResult::Gap);
                }
                text = old_text + &e.text;
                let mut old: Vec<serde_json::Value> =
                    serde_json::from_str(&old_blocks).map_err(|_| HistoryError::InvalidEvent)?;
                old.extend(e.content_blocks.as_array().unwrap().iter().cloned());
                blocks = serde_json::Value::Array(old);
            }
        } else if e.operation == "delta" && e.revision != 1 {
            return Ok(IngestResult::Gap);
        }
        let timestamp = now();
        tx.execute("INSERT INTO history_messages(workspace_id,client_id,session_id,pane_id,native_session_id,message_id,role,text,content_blocks,revision,is_final,occurred_at_ms,ctime,mtime) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?13) ON CONFLICT(session_id,pane_id,native_session_id,message_id) DO UPDATE SET text=excluded.text,content_blocks=excluded.content_blocks,revision=excluded.revision,is_final=excluded.is_final,mtime=max(history_messages.mtime+1,excluded.mtime)",params![e.workspace_id,e.client_id,e.session_id,e.pane_id,e.native_session_id,e.message_id,e.role,text,blocks.to_string(),e.revision,e.is_final,e.occurred_at_ms,timestamp])?;
        tx.execute("INSERT INTO history_events(session_id,pane_id,native_session_id,event_id,message_id,revision,operation,payload_hash,ctime,mtime) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?9)",params![e.session_id,e.pane_id,e.native_session_id,e.event_id,e.message_id,e.revision,e.operation,payload_hash,timestamp])?;
        tx.commit()?;
        Ok(IngestResult::Applied)
    }
    /// 按来源时间与稳定行号读取会话有效消息。
    /// Args:
    ///     session_id: 应用会话身份。
    /// Returns:
    ///     有效消息列表。
    /// Raises:
    ///     HistoryError: 读取或反序列化失败。
    pub fn messages(&self, session_id: &str) -> Result<Vec<Message>, HistoryError> {
        let mut stmt = self.connection.prepare("SELECT m.id,m.workspace_id,m.client_id,m.session_id,m.pane_id,m.native_session_id,m.message_id,m.role,m.text,m.content_blocks,m.revision,m.occurred_at_ms,m.is_final FROM history_messages m JOIN history_sessions s ON s.id=m.session_id JOIN history_clients c ON c.id=m.client_id JOIN history_workspaces w ON w.id=m.workspace_id WHERE m.session_id=?1 AND m.isvalid=1 AND s.isvalid=1 AND c.isvalid=1 AND w.isvalid=1 ORDER BY m.occurred_at_ms,m.id")?;
        let rows = stmt.query_map([session_id], |r| {
            let blocks: String = r.get(9)?;
            let blocks = serde_json::from_str(&blocks).map_err(|error| {
                rusqlite::Error::FromSqlConversionFailure(
                    9,
                    rusqlite::types::Type::Text,
                    Box::new(error),
                )
            })?;
            Ok(Message {
                id: r.get(0)?,
                workspace_id: r.get(1)?,
                client_id: r.get(2)?,
                session_id: r.get(3)?,
                pane_id: r.get(4)?,
                native_session_id: r.get(5)?,
                message_id: r.get(6)?,
                role: r.get(7)?,
                text: r.get(8)?,
                content_blocks: blocks,
                revision: r.get(10)?,
                occurred_at_ms: r.get(11)?,
                is_final: r.get(12)?,
            })
        })?;
        crate::bounded_rows(rows)
    }
}

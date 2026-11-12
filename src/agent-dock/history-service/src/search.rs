use crate::{History, HistoryError, Message, SearchHit, SearchRequest};
use rusqlite::params;
impl History {
    /// 分页列出有效项目及客户端下的登记会话，包括没有消息的会话。
    /// Args:
    ///     request: 可选项目、客户端范围；limit 为1至100，offset 从零开始。
    /// Returns:
    ///     一致快照中的名称、消息数量和最近时间，按时间及会话ID倒序。
    /// Raises:
    ///     HistoryError: 参数非法、结果超限、查询取消、锁冲突或存储失败。
    pub fn list_sessions(
        &self,
        request: &crate::ListSessionsRequest,
    ) -> Result<Vec<crate::SessionSummary>, HistoryError> {
        if !(1..=100).contains(&request.limit) {
            return Err(HistoryError::InvalidSearch);
        }
        let tx = self.connection.unchecked_transaction()?;
        let mut stmt = tx.prepare("SELECT s.id,s.workspace_id,w.name,s.client_id,c.agent_kind,s.name,s.native_session_id,COUNT(m.id),MAX(m.occurred_at_ms),s.client_version FROM history_sessions s JOIN history_workspaces w ON w.id=s.workspace_id JOIN history_clients c ON c.id=s.client_id AND c.workspace_id=s.workspace_id LEFT JOIN history_messages m ON m.session_id=s.id AND m.isvalid=1 WHERE s.isvalid=1 AND w.isvalid=1 AND c.isvalid=1 AND (?1 IS NULL OR s.workspace_id=?1) AND (?2 IS NULL OR s.client_id=?2) GROUP BY s.id ORDER BY MAX(m.occurred_at_ms) DESC,s.id DESC LIMIT ?3 OFFSET ?4")?;
        let rows = stmt.query_map(
            params![
                request.workspace_id,
                request.client_id,
                request.limit,
                request.offset
            ],
            |r| {
                Ok(crate::SessionSummary {
                    id: r.get(0)?,
                    workspace_id: r.get(1)?,
                    workspace_name: r.get(2)?,
                    client_id: r.get(3)?,
                    agent_kind: r.get(4)?,
                    session_name: r.get(5)?,
                    native_session_id: r.get(6)?,
                    message_count: r.get::<_, i64>(7)? as u64,
                    last_message_at: r.get(8)?,
                    client_version: r.get(9)?,
                })
            },
        )?;
        let result = crate::bounded_rows(rows)?;
        drop(stmt);
        tx.commit()?;
        Ok(result)
    }
    /// 读取会话当前捕获代数。
    /// Args:
    ///     session_id: 已登记会话。
    /// Returns:
    ///     非负持久化代数。
    /// Raises:
    ///     HistoryError: 会话不存在或读取失败。
    pub fn capture_generation(&self, session_id: &str) -> Result<i64, HistoryError> {
        Ok(self.connection.query_row(
            "SELECT capture_generation FROM history_sessions WHERE id=?1",
            [session_id],
            |r| r.get(0),
        )?)
    }
    /// 获取可从其他线程触发的读取取消句柄。
    /// Returns:
    ///     SQLite 中断句柄。
    pub fn interrupt_handle(&self) -> rusqlite::InterruptHandle {
        self.connection.get_interrupt_handle()
    }
    /// 原子清除正文、去重事件，保留身份墓碑并推进捕获代数。
    /// Args:
    ///     session_id: 待清除会话。
    /// Returns:
    ///     删除结果；注册信息保留。
    /// Raises:
    ///     HistoryError: 事务失败。
    pub fn delete_session_history(&mut self, session_id: &str) -> Result<(), HistoryError> {
        let tx = self
            .connection
            .transaction_with_behavior(rusqlite::TransactionBehavior::Immediate)?;
        tx.execute("INSERT OR IGNORE INTO history_tombstones(session_id,pane_id,native_session_id,message_id,ctime,mtime) SELECT session_id,pane_id,native_session_id,message_id,?2,?2 FROM history_messages WHERE session_id=?1",params![session_id, std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).expect("系统时间早于纪元").as_millis() as i64])?;
        tx.execute(
            "DELETE FROM history_events WHERE session_id=?1",
            [session_id],
        )?;
        tx.execute(
            "DELETE FROM history_messages WHERE session_id=?1",
            [session_id],
        )?;
        tx.execute("UPDATE history_sessions SET capture_generation=capture_generation+1,mtime=max(mtime+1,CAST(unixepoch('subsec')*1000 AS INTEGER)) WHERE id=?1",[session_id])?;
        tx.commit()?;
        Ok(())
    }
    /// 在一致快照中按范围和字面子串搜索有效消息。
    /// Args:
    ///     request: 本地用户范围、过滤和分页，limit 为1至100，查询最多256字符。
    /// Returns:
    ///     按来源时间和稳定行号倒序的命中；片段必须作为纯文本显示。
    /// Raises:
    ///     HistoryError: 参数非法、取消或存储失败。
    pub fn search(&self, request: &SearchRequest) -> Result<Vec<SearchHit>, HistoryError> {
        let q = request;
        if !(1..=100).contains(&q.limit)
            || q.query.chars().count() > 256
            || matches!((q.from_ms,q.to_ms),(Some(a),Some(b)) if a>b)
        {
            return Err(HistoryError::InvalidSearch);
        }
        let pattern = format!(
            "%{}%",
            q.query
                .replace('\\', "\\\\")
                .replace('%', "\\%")
                .replace('_', "\\_")
        );
        let tx = self.connection.unchecked_transaction()?;
        let mut stmt=tx.prepare("SELECT m.id,m.workspace_id,w.name,m.client_id,c.agent_kind,m.session_id,s.name,CASE WHEN m.text LIKE ?7 ESCAPE '\\' THEN m.text ELSE m.content_blocks END,m.occurred_at_ms FROM history_messages m JOIN history_sessions s ON s.id=m.session_id JOIN history_clients c ON c.id=m.client_id JOIN history_workspaces w ON w.id=m.workspace_id WHERE m.isvalid=1 AND s.isvalid=1 AND c.isvalid=1 AND w.isvalid=1 AND (?1 IS NULL OR m.workspace_id=?1) AND (?2 IS NULL OR m.client_id=?2) AND (?3 IS NULL OR m.session_id=?3) AND (?4 IS NULL OR m.role=?4) AND (?5 IS NULL OR m.occurred_at_ms>=?5) AND (?6 IS NULL OR m.occurred_at_ms<=?6) AND (m.text LIKE ?7 ESCAPE '\\' OR m.content_blocks LIKE ?7 ESCAPE '\\') ORDER BY m.occurred_at_ms DESC,m.id DESC LIMIT ?8 OFFSET ?9")?;
        let rows = stmt.query_map(
            params![
                q.workspace_id,
                q.client_id,
                q.session_id,
                q.role,
                q.from_ms,
                q.to_ms,
                pattern,
                q.limit,
                q.offset
            ],
            |r| {
                Ok(SearchHit {
                    message_row_id: r.get(0)?,
                    workspace_id: r.get(1)?,
                    workspace_name: r.get(2)?,
                    client_id: r.get(3)?,
                    agent_kind: r.get(4)?,
                    session_id: r.get(5)?,
                    session_name: r.get(6)?,
                    snippet: bounded_snippet(&r.get::<_, String>(7)?, &q.query),
                    occurred_at_ms: r.get(8)?,
                })
            },
        )?;
        let result = crate::bounded_rows(rows)?;
        drop(stmt);
        tx.commit()?;
        Ok(result)
    }
    /// 定位同一会话、窗格及原生会话的相邻消息。
    /// Args:
    ///     message_row_id: 稳定数据库行号；before、after 各至多50。
    /// Returns:
    ///     升序上下文，已删除目标返回空。
    /// Raises:
    ///     HistoryError: 参数非法、取消或存储失败。
    pub fn context(
        &self,
        message_row_id: i64,
        before: u32,
        after: u32,
    ) -> Result<Vec<Message>, HistoryError> {
        if before > 50 || after > 50 {
            return Err(HistoryError::InvalidSearch);
        }
        let tx = self.connection.unchecked_transaction()?;
        let mut stmt=tx.prepare("WITH target AS (SELECT * FROM history_messages WHERE id=?1 AND isvalid=1), eligible AS (SELECT m.* FROM history_messages m JOIN target t ON m.session_id=t.session_id AND m.pane_id=t.pane_id AND m.native_session_id=t.native_session_id JOIN history_sessions s ON s.id=m.session_id JOIN history_clients c ON c.id=m.client_id JOIN history_workspaces w ON w.id=m.workspace_id WHERE m.isvalid=1 AND s.isvalid=1 AND c.isvalid=1 AND w.isvalid=1), prior AS (SELECT m.* FROM eligible m,target t WHERE (m.occurred_at_ms,m.id)<(t.occurred_at_ms,t.id) ORDER BY m.occurred_at_ms DESC,m.id DESC LIMIT ?2), following AS (SELECT m.* FROM eligible m,target t WHERE (m.occurred_at_ms,m.id)>=(t.occurred_at_ms,t.id) ORDER BY m.occurred_at_ms,m.id LIMIT ?3) SELECT id,workspace_id,client_id,session_id,pane_id,native_session_id,message_id,role,text,content_blocks,revision,occurred_at_ms,is_final FROM (SELECT * FROM prior UNION ALL SELECT * FROM following) ORDER BY occurred_at_ms,id")?;
        let rows = stmt.query_map(params![message_row_id, before, after + 1], |r| {
            let blocks: String = r.get(9)?;
            let content_blocks = serde_json::from_str(&blocks).map_err(|e| {
                rusqlite::Error::FromSqlConversionFailure(
                    9,
                    rusqlite::types::Type::Text,
                    Box::new(e),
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
                content_blocks,
                revision: r.get(10)?,
                occurred_at_ms: r.get(11)?,
                is_final: r.get(12)?,
            })
        })?;
        let result = crate::bounded_rows(rows)?;
        drop(stmt);
        tx.commit()?;
        Ok(result)
    }
}

/// 截取实际命中附近至多256个Unicode字符，保持ASCII大小写语义。
/// Args:
///     source: SQL选定字段；query: 字面查询。
/// Returns:
///     包含完整命中的片段，空查询返回开头。
fn bounded_snippet(source: &str, query: &str) -> String {
    let folded = source.to_ascii_lowercase();
    let byte = folded.find(&query.to_ascii_lowercase()).unwrap_or(0);
    let position = source[..byte].chars().count();
    let length = query.chars().count();
    let start = position.saturating_sub((256usize.saturating_sub(length)) / 2);
    source.chars().skip(start).take(256).collect()
}

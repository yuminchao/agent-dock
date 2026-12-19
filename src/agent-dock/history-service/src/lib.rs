//! Agent Dock 独立聊天历史存储。
mod bot;
mod model;
mod schema;
mod store;
pub use model::{HistoryError, HistoryEvent, IngestResult, Message};
pub use store::History;

mod search;
pub use model::{ListSessionsRequest, SearchHit, SearchRequest, SessionSummary};
pub mod dispatcher;
pub mod protocol;
pub mod queue;
pub mod server;

/// 限制查询结果累计序列化大小，避免整会话查询无限分配。
/// Args:
///     rows: 每次最多分配一条记录的 SQLite 迭代器。
/// Returns:
///     总计不超过 1 MiB 的记录。
/// Raises:
///     HistoryError: 查询失败或超过传输预算；调用者可改用分页搜索。
fn bounded_rows<T: serde::Serialize>(
    rows: impl Iterator<Item = rusqlite::Result<T>>,
) -> Result<Vec<T>, HistoryError> {
    let mut total = 0;
    let mut result = Vec::new();
    for row in rows {
        let row = row?;
        total += serde_json::to_vec(&row)
            .map_err(|_| HistoryError::InvalidEvent)?
            .len();
        if total > 1_048_000 {
            return Err(HistoryError::ResultTooLarge);
        }
        result.push(row);
    }
    Ok(result)
}

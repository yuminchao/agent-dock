use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
#[serde(deny_unknown_fields)]
pub struct HistoryEvent {
    pub event_id: String,
    pub workspace_id: String,
    pub client_id: String,
    pub session_id: String,
    pub pane_id: String,
    pub native_session_id: String,
    pub message_id: String,
    pub role: String,
    pub revision: i64,
    pub operation: String,
    pub text: String,
    pub content_blocks: serde_json::Value,
    pub occurred_at_ms: i64,
    pub is_final: bool,
    pub quoted_or_pasted: bool,
}
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct Message {
    pub id: i64,
    pub workspace_id: String,
    pub client_id: String,
    pub session_id: String,
    pub pane_id: String,
    pub native_session_id: String,
    pub message_id: String,
    pub role: String,
    pub text: String,
    pub content_blocks: serde_json::Value,
    pub revision: i64,
    pub occurred_at_ms: i64,
    pub is_final: bool,
}
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum IngestResult {
    Applied,
    Duplicate,
    Stale,
    Gap,
    Disabled,
}
#[derive(Debug)]
pub enum HistoryError {
    ResultTooLarge,
    InvalidEvent,
    InvalidSearch,
    Cancelled,
    IdentityMismatch,
    Storage(rusqlite::Error),
    Busy,
}
impl std::fmt::Display for HistoryError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{self:?}")
    }
}
impl std::error::Error for HistoryError {}
impl From<rusqlite::Error> for HistoryError {
    fn from(error: rusqlite::Error) -> Self {
        match &error {
            rusqlite::Error::SqliteFailure(code, _)
                if matches!(
                    code.code,
                    rusqlite::ErrorCode::DatabaseBusy | rusqlite::ErrorCode::DatabaseLocked
                ) =>
            {
                Self::Busy
            }
            rusqlite::Error::SqliteFailure(code, _)
                if code.code == rusqlite::ErrorCode::OperationInterrupted =>
            {
                Self::Cancelled
            }
            _ => Self::Storage(error),
        }
    }
}
#[derive(Debug, Clone, Default)]
pub struct SearchRequest {
    pub workspace_id: Option<String>,
    pub client_id: Option<String>,
    pub session_id: Option<String>,
    pub role: Option<String>,
    pub from_ms: Option<i64>,
    pub to_ms: Option<i64>,
    pub query: String,
    pub offset: u32,
    pub limit: u32,
}
#[derive(Debug, Clone, Serialize)]
pub struct SearchHit {
    pub message_row_id: i64,
    pub workspace_id: String,
    pub workspace_name: String,
    pub client_id: String,
    pub agent_kind: String,
    pub session_id: String,
    pub session_name: String,
    pub snippet: String,
    pub occurred_at_ms: i64,
}

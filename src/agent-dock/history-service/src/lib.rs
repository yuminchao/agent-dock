//! Agent Dock 独立聊天历史存储。
mod model;
mod schema;
mod store;
pub use model::{HistoryError, HistoryEvent, IngestResult, Message};
pub use store::History;

mod search;
pub use model::{SearchHit, SearchRequest};
pub mod dispatcher;
pub mod protocol;
pub mod queue;
pub mod server;

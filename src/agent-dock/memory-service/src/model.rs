//! 模型边界：只有宿主结构化来源进入请求，模型不能选择作者身份。
use crate::{organizer::VerifiedTranscriptEvent, scope::Scope};
use std::sync::{
    Arc,
    atomic::{AtomicBool, Ordering},
};
#[derive(Clone, Default)]
pub struct Cancellation(pub(crate) Arc<AtomicBool>);
impl Cancellation {
    /// 查询开关变更取消信号。
    /// Args: 无。Returns: 是否取消。Raises: 无。
    pub fn is_cancelled(&self) -> bool {
        self.0.load(Ordering::Acquire)
    }
}
#[derive(Clone, Debug)]
pub enum Candidate {
    Write {
        scope: Scope,
        name: String,
        content: String,
        expected_version: u64,
        evidence: Vec<String>,
    },
}
#[derive(Debug)]
pub enum ModelError {
    Retryable,
    Permanent,
    Cancelled,
}
pub struct ModelContext {
    pub scope: Scope,
    pub name: String,
    pub content: String,
    pub version: u64,
    pub manual: bool,
}
pub struct ModelRequest {
    pub workspace: String,
    pub context: Vec<ModelContext>,
    pub sources: Vec<VerifiedTranscriptEvent>,
}
pub trait ModelClient: Send + Sync {
    /// 从可信用户消息提炼结构化候选；网络实现必须监听取消信号。
    /// Args: request: 绑定项目与证据；cancel: 在飞取消信号。
    /// Returns: 候选集合。Raises: 可重试、永久错误或取消。
    fn extract(
        &self,
        request: &ModelRequest,
        cancel: &Cancellation,
    ) -> Result<Vec<Candidate>, ModelError>;
}

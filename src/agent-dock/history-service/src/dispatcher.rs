//! 可信宿主的真实存储分派；不是鉴权边界，不监听传输，也不接受 JSON 权限声明。
use crate::protocol::{ErrorCode, ErrorResponse, Method, ProtocolError, decode_request};
use crate::queue::{QueueError, WriteQueue};
use crate::server::{Service, ServiceError};
use crate::{History, HistoryError, IngestResult, SearchRequest};
use serde_json::{Value, json};
use std::{path::Path, sync::Arc, time::Duration};

/// 一个数据库对应唯一 Service 和写队列；管理连接负责查询、登记及删除。
pub struct Dispatcher {
    service: Arc<Service>,
    queue: WriteQueue,
    history: History,
    timeout: Duration,
}
impl Dispatcher {
    /// 打开独立历史目录，仅供已绑定可信身份的宿主调用。
    /// Args:
    ///     directory: 已存在的独占服务目录；timeout: 收据等待上限。
    /// Returns:
    ///     单实例分派器；同目录不得另开协调实例。
    /// Raises:
    ///     QueueError: 设置、数据库或工作线程打开失败。
    pub fn open(directory: &Path, timeout: Duration) -> Result<Self, QueueError> {
        Self::open_with_test_gate(directory, timeout, || {})
    }
    /// 使用同一生产队列提供提交屏障，供测试控制提交时序。
    /// Args:
    ///     directory: 服务目录；timeout: 等待上限；gate: 最终必须返回的测试屏障。
    /// Returns:
    ///     与生产一致的分派器。
    /// Raises:
    ///     QueueError: 初始化失败。
    #[doc(hidden)]
    pub fn open_with_test_gate(
        directory: &Path,
        timeout: Duration,
        gate: impl FnMut() + Send + 'static,
    ) -> Result<Self, QueueError> {
        let path = directory.join("history.db");
        let service = Arc::new(Service::open(directory).map_err(QueueError::Io)?);
        let history = History::open(&path).map_err(QueueError::History)?;
        let queue = WriteQueue::open_with_test_gate(&path, service.clone(), gate)?;
        Ok(Self {
            service,
            queue,
            history,
            timeout,
        })
    }
    /// 提供管理连接的既有 SQLite 中断入口，供宿主取消正在执行的查询。
    /// Returns:
    ///     可跨线程触发的中断句柄；宿主负责请求生命周期和查询超时。
    pub fn interrupt_handle(&self) -> rusqlite::InterruptHandle {
        self.history.interrupt_handle()
    }
    /// 解码并执行真实请求；每次响应独立关联原始请求 ID。
    /// Args:
    ///     bytes: 无换行 JSON；只能来自可信宿主，传输层负责 ACL 和作用域绑定。
    /// Returns:
    ///     稳定 JSON 响应；超时表示结果未知，可用相同事件幂等重试。
    pub fn dispatch_bytes(&mut self, bytes: &[u8]) -> Value {
        let request = match decode_request(bytes) {
            Ok(request) => request,
            Err(error) => return json!(error),
        };
        match self.execute(request.method) {
            Ok(result) => json!({"request_id":request.request_id,"result":result}),
            Err(code) => json!(ErrorResponse {
                request_id: Some(request.request_id),
                error: ProtocolError {
                    message: message(&code),
                    code
                }
            }),
        }
    }
    /// 将已校验方法交给唯一协调实例及真实存储。
    /// Args:
    ///     method: 解码后方法。
    /// Returns:
    ///     实际操作结果。
    /// Raises:
    ///     ErrorCode: 脱敏的服务、队列或数据库失败。
    fn execute(&mut self, method: Method) -> Result<Value, ErrorCode> {
        Ok(match method {
            Method::Register(p) => {
                self.history
                    .register(
                        &p.workspace_id,
                        &p.workspace_name,
                        &p.client_id,
                        &p.agent_kind,
                        &p.session_id,
                        &p.session_name,
                        &p.native_session_id,
                    )
                    .map_err(history_error)?;
                json!({"registered":true})
            }
            Method::Ingest(p) => {
                let result = self
                    .queue
                    .try_submit(p.event)
                    .and_then(|receipt| receipt.wait_timeout(self.timeout))
                    .map_err(queue_error)?;
                let outcome = match result {
                    IngestResult::Applied => "Saved",
                    IngestResult::Duplicate => "Duplicate",
                    IngestResult::Stale => return Err(ErrorCode::Stale),
                    IngestResult::Disabled => return Err(ErrorCode::Disabled),
                    IngestResult::Gap => return Err(ErrorCode::InvalidParams),
                };
                json!({"outcome":outcome})
            }
            Method::Messages(p) => {
                json!({"messages":self.history.messages(&p.session_id).map_err(history_error)?})
            }
            Method::Search(p) => {
                json!({"hits":self.history.search(&SearchRequest {workspace_id:p.workspace_id,client_id:p.client_id,session_id:p.session_id,role:p.role,from_ms:p.from_ms,to_ms:p.to_ms,query:p.query,offset:p.offset,limit:p.limit}).map_err(history_error)?})
            }
            Method::Context(p) => {
                json!({"messages":self.history.context(p.message_row_id,p.before,p.after).map_err(history_error)?})
            }
            Method::DeleteSession(p) => {
                self.service
                    .delete_history(&mut self.history, &p.session_id)
                    .map_err(service_error)?;
                json!({"deleted":true})
            }
            Method::Status(_) => self.status()?,
            Method::SetRecording(p) => {
                self.service
                    .set_recording(p.enabled)
                    .map_err(|_| ErrorCode::Unavailable)?;
                self.status()?
            }
            Method::ListSessions(p) => {
                json!({"sessions":self.history.list_sessions(&crate::ListSessionsRequest {workspace_id:p.workspace_id,client_id:p.client_id,offset:p.offset,limit:p.limit}).map_err(history_error)?})
            }
        })
    }
    /// 从协调实例读取真实录制状态。
    /// Returns:
    ///     enabled 与 generation 的响应对象。
    /// Raises:
    ///     ErrorCode: 状态锁不可用时返回 Unavailable。
    fn status(&self) -> Result<Value, ErrorCode> {
        let (enabled, generation) = self.service.status().map_err(|_| ErrorCode::Unavailable)?;
        Ok(json!({"enabled":enabled,"generation":generation}))
    }
}
fn history_error(error: HistoryError) -> ErrorCode {
    match error {
        HistoryError::InvalidEvent
        | HistoryError::InvalidSearch
        | HistoryError::IdentityMismatch => ErrorCode::InvalidParams,
        HistoryError::ResultTooLarge => ErrorCode::ResultTooLarge,
        HistoryError::Cancelled => ErrorCode::Cancelled,
        HistoryError::Busy => ErrorCode::Busy,
        HistoryError::Storage(_) => ErrorCode::Unavailable,
    }
}
fn service_error(error: ServiceError) -> ErrorCode {
    match error {
        ServiceError::History(e) => history_error(e),
        ServiceError::Disabled => ErrorCode::Disabled,
        _ => ErrorCode::Unavailable,
    }
}
fn queue_error(error: QueueError) -> ErrorCode {
    match error {
        QueueError::Busy => ErrorCode::Busy,
        QueueError::Timeout => ErrorCode::Timeout,
        QueueError::Service(e) => service_error(e),
        QueueError::History(e) => history_error(e),
        _ => ErrorCode::Unavailable,
    }
}
fn message(code: &ErrorCode) -> &'static str {
    match code {
        ErrorCode::ResultTooLarge => "响应超限，请分页或缩小查询范围",
        ErrorCode::Timeout => "等待超时，结果未知；可用相同事件幂等重试",
        ErrorCode::Disabled => "历史录制已关闭",
        ErrorCode::Stale => "事件已过期",
        ErrorCode::Busy => "历史服务繁忙",
        ErrorCode::Cancelled => "历史查询已取消",
        ErrorCode::Unavailable => "历史服务不可用",
        ErrorCode::Unsupported => "尚不支持此方法",
        ErrorCode::InvalidParams => "请求参数或事件无效",
    }
}

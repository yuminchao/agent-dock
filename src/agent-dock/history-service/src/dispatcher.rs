//! 可信宿主的真实存储分派；不是鉴权边界，不监听传输，也不接受 JSON 权限声明。
use crate::protocol::{ErrorCode, ErrorResponse, Method, ProtocolError, decode_request};
use crate::queue::{QueueError, WriteQueue};
use crate::server::{CaptureTicket, Service, ServiceError};
use crate::{History, HistoryError, IngestResult, SearchRequest};
use serde_json::{Value, json};
use std::{
    collections::HashMap,
    path::Path,
    sync::Arc,
    time::{Duration, Instant},
};

struct CaptureLease {
    ticket: CaptureTicket,
    created: Instant,
}

/// 一个数据库对应唯一 Service 和写队列；管理连接负责查询、登记及删除。
pub struct Dispatcher {
    service: Arc<Service>,
    queue: WriteQueue,
    history: History,
    timeout: Duration,
    captures: HashMap<String, CaptureLease>,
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
            captures: HashMap::new(),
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
            Method::EnsureRegistered(p) => {
                self.history.ensure_registered(&p).map_err(history_error)?;
                json!({"registered":true})
            }
            Method::CaptureSession(p) => {
                self.captures
                    .retain(|_, lease| lease.created.elapsed() < Duration::from_secs(120));
                if self.captures.len() >= 256 {
                    return Err(ErrorCode::Busy);
                }
                if [
                    &p.workspace_id,
                    &p.client_id,
                    &p.session_id,
                    &p.pane_id,
                    &p.native_session_id,
                ]
                .iter()
                .any(|s| s.trim().is_empty() || s.len() > 512)
                {
                    return Err(ErrorCode::InvalidParams);
                }
                let matches: bool = self.history.connection.query_row(
                    "SELECT EXISTS(SELECT 1 FROM history_sessions s JOIN history_clients c ON c.id=s.client_id AND c.workspace_id=s.workspace_id JOIN history_workspaces w ON w.id=s.workspace_id WHERE s.id=?1 AND s.workspace_id=?2 AND s.client_id=?3 AND s.native_session_id=?4 AND s.isvalid=1 AND c.isvalid=1 AND w.isvalid=1)",
                    rusqlite::params![p.session_id,p.workspace_id,p.client_id,p.native_session_id],|row|row.get(0)
                ).map_err(|_|ErrorCode::Unavailable)?;
                if !matches {
                    return Err(ErrorCode::InvalidParams);
                }
                let placeholder = crate::HistoryEvent {
                    event_id: "capture-placeholder".into(),
                    workspace_id: p.workspace_id,
                    client_id: p.client_id,
                    session_id: p.session_id,
                    pane_id: p.pane_id,
                    native_session_id: p.native_session_id,
                    message_id: "capture-placeholder".into(),
                    role: "system".into(),
                    revision: 0,
                    operation: "snapshot".into(),
                    text: String::new(),
                    content_blocks: json!([]),
                    occurred_at_ms: 0,
                    is_final: true,
                    quoted_or_pasted: true,
                };
                let ticket = self
                    .service
                    .capture(&self.history, placeholder)
                    .map_err(service_error)?;
                let mut random = [0u8; 32];
                getrandom::fill(&mut random).map_err(|_| ErrorCode::Unavailable)?;
                let name = random
                    .iter()
                    .map(|byte| format!("{byte:02x}"))
                    .collect::<String>();
                self.captures.insert(
                    name.clone(),
                    CaptureLease {
                        ticket,
                        created: Instant::now(),
                    },
                );
                json!({"ticket":name})
            }
            Method::ReleaseCapture(p) => {
                if self.captures.remove(&p.ticket).is_none() {
                    return Err(ErrorCode::Stale);
                }
                json!({"released":true})
            }
            Method::IngestCaptured(p) => {
                let Some(lease) = self.captures.get(&p.ticket) else {
                    return Err(ErrorCode::Stale);
                };
                if lease.created.elapsed() >= Duration::from_secs(120) {
                    self.captures.remove(&p.ticket);
                    return Err(ErrorCode::Stale);
                }
                let identity = p.event.clone();
                let ticket = lease.ticket.bind_event(p.event).map_err(service_error)?;
                let result = self
                    .queue
                    .try_submit_ticket(ticket)
                    .and_then(|receipt| receipt.wait_timeout(self.timeout))
                    .map_err(queue_error)?;
                self.saved_result(result, &identity)?
            }
            Method::Register(p) => {
                self.history
                    .register_with_version(
                        &p.workspace_id,
                        &p.workspace_name,
                        &p.client_id,
                        &p.agent_kind,
                        &p.session_id,
                        &p.session_name,
                        &p.native_session_id,
                        &p.client_version,
                    )
                    .map_err(history_error)?;
                json!({"registered":true})
            }
            Method::Ingest(p) => {
                let identity = p.event.clone();
                let result = self
                    .queue
                    .try_submit(p.event)
                    .and_then(|receipt| receipt.wait_timeout(self.timeout))
                    .map_err(queue_error)?;
                self.saved_result(result, &identity)?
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
    /// 成功提交后查询精确来源主键；未知提交或已删除消息不伪造 Saved 引用。
    /// Args: result: 实际写收据；identity: 完整消息身份。Returns: 稳定 SourceRef。Raises: 存储或世代错误。
    fn saved_result(
        &self,
        result: IngestResult,
        identity: &crate::HistoryEvent,
    ) -> Result<Value, ErrorCode> {
        let outcome = match result {
            IngestResult::Applied => "Saved",
            IngestResult::Duplicate => "Duplicate",
            IngestResult::Stale => return Err(ErrorCode::Stale),
            IngestResult::Disabled => return Err(ErrorCode::Disabled),
            IngestResult::Gap => return Err(ErrorCode::InvalidParams),
        };
        let message_row_id = self
            .history
            .saved_message_id(identity)
            .map_err(history_error)?
            .ok_or(ErrorCode::Unavailable)?;
        Ok(
            json!({"outcome":outcome,"source_ref":{"message_row_id":message_row_id,
            "workspace_id":identity.workspace_id,"client_id":identity.client_id,"session_id":identity.session_id,
            "pane_id":identity.pane_id,"native_session_id":identity.native_session_id,"message_id":identity.message_id}}),
        )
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

#[cfg(test)]
mod capture_expiry_tests {
    use super::*;
    /// 人为推进私有 lease 年龄，验证过期原票拒绝且槽位回收，无长时间 sleep。
    /// Args: 无。Returns: 实际管理协议断言。Raises: 测试断言失败。
    #[test]
    fn expired_capture_is_rejected_and_removed() {
        let dir = tempfile::tempdir().unwrap();
        let mut dispatcher = Dispatcher::open(dir.path(), Duration::from_secs(2)).unwrap();
        let mut call = |method: &str, params: Value| {
            dispatcher.dispatch_bytes(
                &serde_json::to_vec(&json!({"request_id":"req","method":method,"params":params}))
                    .unwrap(),
            )
        };
        call(
            "register",
            json!({"workspace_id":"w","workspace_name":"w","client_id":"c","agent_kind":"test","session_id":"s","session_name":"s","native_session_id":"n"}),
        );
        let token=call("capture_session",json!({"workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n"}))["result"]["ticket"].as_str().unwrap().to_owned();
        dispatcher.captures.get_mut(&token).unwrap().created =
            Instant::now() - Duration::from_secs(121);
        let response=dispatcher.dispatch_bytes(&serde_json::to_vec(&json!({"request_id":"expired","method":"ingest_captured","params":{"ticket":token,"event":{"event_id":"e","workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n","message_id":"m","role":"user","revision":1,"operation":"snapshot","text":"fixture","content_blocks":[],"occurred_at_ms":1,"is_final":true,"quoted_or_pasted":true}}})).unwrap());
        assert_eq!(response["error"]["code"], "Stale");
        assert!(dispatcher.captures.is_empty());
    }
}

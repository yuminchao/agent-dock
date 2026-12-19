//! 已授权管理宿主使用的纯协议编解码；不提供鉴权、分派或传输。
use serde::{Deserialize, Serialize};
use std::io::{self, BufRead};

pub const MAX_REQUEST_BYTES: usize = 1024 * 1024;

/// 请求标识必须是非空字符串；方法及参数在解码后均已检查。
#[derive(Debug)]
pub struct Request {
    pub request_id: String,
    pub method: Method,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
struct Envelope {
    request_id: String,
    method: String,
    params: serde_json::Value,
}

/// 可信宿主可使用的方法白名单。
#[derive(Debug, Deserialize)]
#[serde(tag = "method", content = "params", rename_all = "snake_case")]
pub enum Method {
    #[serde(rename = "bot.record")]
    BotRecord(crate::bot::BotRecord),
    #[serde(rename = "bot.context")]
    BotContext(crate::bot::BotContext),
    #[serde(rename = "bot.history_read")]
    BotRead(crate::bot::BotRead),
    Register(RegisterParams),
    Ingest(IngestParams),
    EnsureRegistered(RegisterParams),
    CaptureSession(CaptureSessionParams),
    IngestCaptured(IngestCapturedParams),
    ReleaseCapture(ReleaseCaptureParams),
    Messages(SessionParams),
    Search(SearchParams),
    Context(ContextParams),
    DeleteSession(SessionParams),
    Status(EmptyParams),
    SetRecording(RecordingParams),
    ListSessions(ListSessionsParams),
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct EmptyParams {}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct ListSessionsParams {
    pub workspace_id: Option<String>,
    pub client_id: Option<String>,
    #[serde(default)]
    pub offset: u32,
    #[serde(default = "default_session_limit")]
    pub limit: u32,
}
fn default_session_limit() -> u32 {
    20
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct RegisterParams {
    #[serde(default)]
    pub client_version: String,
    pub workspace_id: String,
    pub workspace_name: String,
    pub client_id: String,
    pub agent_kind: String,
    pub session_id: String,
    pub session_name: String,
    pub native_session_id: String,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct IngestParams {
    pub event: crate::HistoryEvent,
}

/// 只能由父宿主管理连接提供的完整 source 绑定。
#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct CaptureSessionParams {
    pub workspace_id: String,
    pub client_id: String,
    pub session_id: String,
    pub pane_id: String,
    pub native_session_id: String,
}
#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct IngestCapturedParams {
    pub ticket: String,
    pub event: crate::HistoryEvent,
}
#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct ReleaseCaptureParams {
    pub ticket: String,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct SessionParams {
    pub session_id: String,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct RecordingParams {
    pub enabled: bool,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct SearchParams {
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

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct ContextParams {
    pub message_row_id: i64,
    pub before: u32,
    pub after: u32,
}

/// 对外错误码；不携带 SQL、文件路径或底层异常。
#[derive(Debug, Serialize, PartialEq, Eq)]
pub enum ErrorCode {
    ResultTooLarge,
    InvalidParams,
    Disabled,
    Stale,
    Busy,
    Unavailable,
    Cancelled,
    Timeout,
    Unsupported,
}

#[derive(Debug, Serialize)]
pub struct ProtocolError {
    pub code: ErrorCode,
    pub message: &'static str,
}

#[derive(Debug, Serialize)]
pub struct ErrorResponse {
    pub request_id: Option<String>,
    pub error: ProtocolError,
}

/// 成功响应仅在调用方获得真实操作结果后构造，codec 本身不承诺持久化。
#[derive(Debug, Serialize)]
pub struct SuccessResponse<T: Serialize> {
    pub request_id: String,
    pub result: T,
}

fn invalid(request_id: Option<String>) -> ErrorResponse {
    ErrorResponse {
        request_id,
        error: ProtocolError {
            code: ErrorCode::InvalidParams,
            message: "请求格式或参数无效",
        },
    }
}

/// 校验单个请求的大小、JSON、白名单与参数类型，不执行请求。
/// Args:
///     bytes: 不含行结束符的 UTF-8 JSON，最多 1 MiB。
/// Returns:
///     经过结构及搜索/上下文范围校验的请求。
/// Raises:
///     ErrorResponse: InvalidParams；可解析的字符串 request_id 原样返回。
pub fn decode_request(bytes: &[u8]) -> Result<Request, ErrorResponse> {
    if bytes.len() > MAX_REQUEST_BYTES {
        return Err(invalid(None));
    }
    let value: serde_json::Value = serde_json::from_slice(bytes).map_err(|_| invalid(None))?;
    let id = value
        .get("request_id")
        .and_then(|id| id.as_str())
        .map(String::from);
    let envelope: Envelope = serde_json::from_value(value).map_err(|_| invalid(id.clone()))?;
    if envelope.request_id.is_empty() {
        return Err(invalid(id));
    }
    let method: Method = serde_json::from_value(serde_json::json!({
        "method": envelope.method, "params": envelope.params,
    }))
    .map_err(|_| invalid(id.clone()))?;
    let valid = match &method {
        Method::Register(p) | Method::EnsureRegistered(p) => {
            crate::store::valid_client_version(&p.client_version)
        }
        Method::ListSessions(p) => (1..=100).contains(&p.limit),
        Method::Search(p) => {
            (1..=100).contains(&p.limit)
                && p.query.chars().count() <= 256
                && !matches!((p.from_ms, p.to_ms), (Some(from), Some(to)) if from > to)
        }
        Method::Context(p) => p.message_row_id > 0 && p.before <= 50 && p.after <= 50,
        _ => true,
    };
    if !valid {
        return Err(invalid(id));
    }
    Ok(Request {
        request_id: envelope.request_id,
        method,
    })
}

/// 有界读取一行；超过上限时排空到 LF 或 EOF，方便继续读取下一请求。
/// Args:
///     reader: 调用方提供的缓冲读取器；其内部缓冲大小由调用方负责。
/// Returns:
///     EOF 无数据返回 None；行返回有界字节或 InvalidParams。LF/CRLF 不计大小。
/// Raises:
///     io::Error: 读取失败；此时不保证流已对齐，调用方应关闭流。
pub fn read_request_line(
    reader: &mut impl BufRead,
) -> io::Result<Option<Result<Vec<u8>, ErrorResponse>>> {
    let mut bytes = Vec::new();
    let mut oversized = false;
    let mut saw_data = false;
    loop {
        let buffer = reader.fill_buf()?;
        if buffer.is_empty() {
            if !saw_data {
                return Ok(None);
            }
            // 未遇 LF 时，尾部 CR 是请求内容而不是行结束符。
            return Ok(Some(if oversized || bytes.len() > MAX_REQUEST_BYTES {
                Err(invalid(None))
            } else {
                Ok(bytes)
            }));
        }
        saw_data = true;
        let end = buffer.iter().position(|b| *b == b'\n');
        let take = end.unwrap_or(buffer.len());
        if !oversized {
            // 多保留一个字节，仅供识别边界上的 CRLF；之后只排空不分配。
            if take > MAX_REQUEST_BYTES + 1 - bytes.len() {
                oversized = true;
            } else {
                bytes.extend_from_slice(&buffer[..take]);
            }
        }
        reader.consume(take + usize::from(end.is_some()));
        if end.is_some() {
            if bytes.last() == Some(&b'\r') {
                bytes.pop();
            }
            return Ok(Some(if oversized || bytes.len() > MAX_REQUEST_BYTES {
                Err(invalid(None))
            } else {
                Ok(bytes)
            }));
        }
    }
}

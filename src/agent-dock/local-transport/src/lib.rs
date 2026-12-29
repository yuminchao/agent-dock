#![cfg(windows)]
//! Windows 本机可信宿主传输。所有 I/O 均有截止时间，单连接顺序执行。
#[path = "../../shared/logging.rs"]
pub mod logging;
pub trait Handler {
    /// 声明是否显式接受已认证的查询取消信封，旧处理器默认关闭。
    /// Returns: 是否支持请求级只读取消。
    fn supports_query_cancellation(&self) -> bool {
        false
    }
    /// 分派显式取消请求；仅支持该能力的处理器覆盖此入口。
    /// Args: request: 原业务帧；cancel: 本请求锁存。Returns: JSON响应。Raises: 错误编码在响应中。
    fn dispatch_cancellable_bytes(
        &mut self,
        request: &[u8],
        _cancel: std::sync::Arc<QueryCancellation>,
    ) -> serde_json::Value {
        self.dispatch_bytes(request)
    }
    /// 在完成管道认证后分发一次请求。
    /// Args: request: 有界原始帧。Returns: JSON 响应。Raises: 错误由响应编码。
    fn dispatch_bytes(&mut self, request: &[u8]) -> serde_json::Value;
    /// 获取本次请求的取消回调，处理循环回收监控线程后才允许下一请求。
    /// Args: 无。Returns: 可跨线程移动的取消回调。Raises: 无。
    fn cancellation(&self) -> Box<dyn FnOnce() + Send>;
    /// 为超限响应构建有限错误，并保留可用的相关标识。
    /// Args: response: 原响应。Returns: 有限错误对象。Raises: 无。
    fn result_too_large(&self, response: &serde_json::Value) -> serde_json::Value {
        serde_json::json!({"request_id":bounded_id(&response["request_id"]),"error":{"code":"ResultTooLarge","message":"响应超限，请分页或缩小查询范围"}})
    }
}
use std::{
    io,
    path::Path,
    ptr::{null, null_mut},
    time::{Duration, Instant},
};
use windows_sys::Win32::{
    Foundation::*,
    Security::{Authorization::*, *},
    Storage::FileSystem::*,
    System::{Console::*, Diagnostics::ToolHelp::*, IO::*, Pipes::*, Threading::*},
};
const MAX: usize = 1_048_576;
/// 保留有限相关标识，避免错误响应再次超过帧上限。
/// Args: value: 已解析响应的 ID。Returns: 有限字符串或整数，其余返回 null。Raises: 无。
pub fn bounded_id(value: &serde_json::Value) -> serde_json::Value {
    match value {
        serde_json::Value::String(text) if text.len() <= 4096 => value.clone(),
        serde_json::Value::Number(number) if number.is_i64() || number.is_u64() => value.clone(),
        _ => serde_json::Value::Null,
    }
}
const IO_TIMEOUT: Duration = Duration::from_secs(10);
/// 请求完成与取消共用的线性化状态；完成后旧事件不能再次触发中断。
#[derive(Default)]
pub struct QueryCancellation(std::sync::atomic::AtomicU8);
impl QueryCancellation {
    pub fn cancel(&self) -> bool {
        self.0
            .compare_exchange(
                0,
                1,
                std::sync::atomic::Ordering::SeqCst,
                std::sync::atomic::Ordering::SeqCst,
            )
            .is_ok()
    }
    pub fn is_cancelled(&self) -> bool {
        self.0.load(std::sync::atomic::Ordering::SeqCst) == 1
    }
    pub fn complete(&self) -> bool {
        self.0
            .compare_exchange(
                0,
                2,
                std::sync::atomic::Ordering::SeqCst,
                std::sync::atomic::Ordering::SeqCst,
            )
            .is_ok()
    }
}
pub const QUERY_CANCEL_PREFIX: &str = "Local\\AgentDockHistoryQueryCancel-";
/// 仅在认证之后解包显式只读信封；事件仅申请监听权限。
/// Args: handler: 协议处理器；request: 原始帧。Returns: 完整响应。Raises: 错误编码为固定响应。
#[doc(hidden)]
pub fn dispatch_authenticated_request(
    handler: &mut impl Handler,
    request: &[u8],
) -> serde_json::Value {
    use std::sync::Arc;
    let parsed: serde_json::Value = serde_json::from_slice(request).unwrap_or_default();
    let request_meta = if parsed.get("body").is_some() {
        &parsed["body"]
    } else {
        &parsed
    };
    let method = match request_meta["method"].as_str() {
        Some("search") => "search",
        Some("list_sessions") => "list_sessions",
        Some("context") => "context",
        Some("append") => "append",
        Some("initialize") => "initialize",
        Some(
            method @ ("host.bind"
            | "host.dispatch"
            | "host.capture"
            | "host.dispatch_captured"
            | "host.ingest_verified"
            | "host.ingest_verified_captured"
            | "host.ingest_verified_batch_captured"
            | "host.organizer.status"
            | "host.source_receipts"
            | "host.model.settings.get"
            | "host.model.settings.configure"
            | "host.release_capture"
            | "host.release"),
        ) => method,
        _ => "other",
    };
    let id = request_meta
        .get("request_id")
        .or_else(|| request_meta.get("id"))
        .unwrap_or(&serde_json::Value::Null);
    let id_kind = match id {
        serde_json::Value::String(_) => "string_id",
        serde_json::Value::Number(_) => "number_id",
        _ => "no_id",
    };
    let silent_tick = method == "host.dispatch"
        && request_meta
            .get("request")
            .and_then(|r| r.get("method"))
            .and_then(|m| m.as_str())
            == Some("schedule.tick");
    if !silent_tick {
        logging::event(
            logging::Level::Debug,
            "request_received",
            &format!("method={method} id={id_kind}"),
        );
    }
    let envelope = parsed.get("transport_version").is_some()
        || parsed.get("cancel_event").is_some()
        || parsed.get("body").is_some();
    let error = |code: &str| {
        logging::event(logging::Level::Warn, "request_rejected", code);
        serde_json::json!({"request_id":bounded_id(&parsed["body"]["request_id"]),"error":{"code":code,"message":"查询取消请求无效"}})
    };
    let mut body = Vec::new();
    let mut event = None;
    if envelope {
        if !handler.supports_query_cancellation()
            || parsed.as_object().is_none_or(|o| o.len() != 3)
            || parsed["transport_version"] != 1
            || !parsed["body"].is_object()
            || !matches!(
                parsed["body"]["method"].as_str(),
                Some("search" | "list_sessions" | "context")
            )
        {
            return error("InvalidParams");
        }
        let Some(name) = parsed["cancel_event"].as_str() else {
            return error("InvalidParams");
        };
        let Some(suffix) = name.strip_prefix(QUERY_CANCEL_PREFIX) else {
            return error("InvalidParams");
        };
        if suffix.len() != 64
            || !suffix
                .bytes()
                .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
        {
            return error("InvalidParams");
        }
        event = match owned(unsafe { OpenEventW(SYNCHRONIZE, 0, wide(name).as_ptr()) }) {
            Ok(e) => Some(e),
            Err(_) => return error("Unavailable"),
        };
        body = serde_json::to_vec(&parsed["body"]).expect("JSON value serialization");
    }
    let state = Arc::new(QueryCancellation::default());
    if event
        .as_ref()
        .is_some_and(|e| unsafe { WaitForSingleObject(e.0, 0) } == WAIT_OBJECT_0)
    {
        state.cancel();
    }
    let interrupt = handler.cancellation();
    let monitor_state = state.clone();
    let raw = event.as_ref().map(|e| e.0 as usize);
    let (done_tx, done_rx) = std::sync::mpsc::channel();
    let timer = std::thread::spawn(move || {
        let deadline = Instant::now() + IO_TIMEOUT;
        let mut interrupt = Some(interrupt);
        loop {
            match done_rx.recv_timeout(Duration::from_millis(5)) {
                Ok(()) | Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => return,
                Err(std::sync::mpsc::RecvTimeoutError::Timeout) => {}
            }
            if raw.is_some_and(|e| unsafe { WaitForSingleObject(e as HANDLE, 0) } == WAIT_OBJECT_0)
                && monitor_state.cancel()
                && let Some(callback) = interrupt.take()
            {
                callback();
            }
            if Instant::now() >= deadline {
                if let Some(callback) = interrupt.take() {
                    callback();
                }
                if done_rx.recv_timeout(Duration::from_secs(2)).is_err() {
                    logging::event(
                        logging::Level::Error,
                        "request_timeout",
                        "deadline_exceeded",
                    );
                    eprintln!("历史请求执行超时");
                    std::process::exit(1);
                }
                return;
            }
        }
    });
    let response = if envelope {
        handler.dispatch_cancellable_bytes(&body, state.clone())
    } else {
        handler.dispatch_bytes(request)
    };
    let result_label = if let Some(err) = response.get("error") {
        let code = err
            .get("code")
            .and_then(|v| v.as_str())
            .filter(|s| !s.is_empty() && s.len() <= 64 && s.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-'))
            .unwrap_or("unknown");
        format!("service_error code={code}")
    } else {
        "ok".to_string()
    };
    if !silent_tick || response.get("error").is_some() {
        logging::event(
            if response.get("error").is_some() {
                logging::Level::Warn
            } else {
                logging::Level::Debug
            },
            "request_completed",
            &result_label,
        );
    }
    state.complete();
    let _ = done_tx.send(());
    let _ = timer.join();
    response
}
#[doc(hidden)]
pub struct Handle(HANDLE);
impl Drop for Handle {
    fn drop(&mut self) {
        unsafe {
            CloseHandle(self.0);
        }
    }
}
fn fail<T>() -> io::Result<T> {
    Err(io::Error::other("历史服务不可用"))
}
fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(Some(0)).collect()
}
/// 校验或探测 Windows 内核句柄。
/// Args:
///     h 或 parent: 调用方持有的句柄。
/// Returns:
///     有效句柄或进程存活状态。
/// Raises:
///     io::Error: owned 收到无效句柄时返回固定失败。
#[doc(hidden)]
pub fn owned(h: HANDLE) -> io::Result<Handle> {
    if h.is_null() || h == INVALID_HANDLE_VALUE {
        fail()
    } else {
        Ok(Handle(h))
    }
}
/// 校验或探测 Windows 内核句柄。
/// Args:
///     h 或 parent: 调用方持有的句柄。
/// Returns:
///     有效句柄或进程存活状态。
/// Raises:
///     io::Error: owned 收到无效句柄时返回固定失败。
fn alive(parent: &Handle) -> bool {
    unsafe { WaitForSingleObject(parent.0, 0) == WAIT_TIMEOUT }
}

/// 生命周期最终退出保障，覆盖初始化、管理请求及队列析构。
#[doc(hidden)]
pub struct Lifetime {
    sender: std::sync::mpsc::Sender<Option<Duration>>,
    worker: Option<std::thread::JoinHandle<()>>,
}
impl Lifetime {
    /// 监控固定父进程句柄及各非空闲阶段截止时间。
    /// Args:
    ///     parent: 在监控线程结束前保持有效的父进程句柄。
    /// Returns:
    ///     初始化阶段上限十二秒的生命周期监控器。
    /// Raises:
    ///     io::Error: 线程无法创建。
    pub fn start(parent: &Handle) -> io::Result<Self> {
        let raw = parent.0 as usize;
        let (sender, receiver) = std::sync::mpsc::channel::<Option<Duration>>();
        let worker = std::thread::Builder::new()
            .name("history-lifetime".into())
            .spawn(move || {
                let mut deadline = Some(Instant::now() + Duration::from_secs(12));
                let mut parent_deadline = None;
                loop {
                    match receiver.recv_timeout(Duration::from_millis(25)) {
                        Ok(duration) => deadline = duration.map(|value| Instant::now() + value),
                        Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => return,
                        Err(std::sync::mpsc::RecvTimeoutError::Timeout) => {}
                    }
                    if unsafe { WaitForSingleObject(raw as HANDLE, 0) } != WAIT_TIMEOUT
                        && parent_deadline.is_none()
                    {
                        parent_deadline = Some(Instant::now() + Duration::from_secs(3));
                    }
                    if deadline.is_some_and(|end| Instant::now() >= end)
                        || parent_deadline.is_some_and(|end| Instant::now() >= end)
                    {
                        eprintln!("历史服务生命周期超时");
                        std::process::exit(1);
                    }
                }
            })?;
        Ok(Self {
            sender,
            worker: Some(worker),
        })
    }
    pub fn arm(&self, duration: Option<Duration>) {
        let _ = self.sender.send(duration);
    }
}
impl Drop for Lifetime {
    fn drop(&mut self) {
        // 先断开唯一发送端，再回收监控；此时 Dispatcher 已完成析构。
        let (replacement, _) = std::sync::mpsc::channel();
        drop(std::mem::replace(&mut self.sender, replacement));
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}
/// 声明于 Dispatcher 之后，确保其 Drop 之前启动五秒排空截止时间。
#[doc(hidden)]
pub struct ExitDeadline<'a>(pub &'a Lifetime);
impl Drop for ExitDeadline<'_> {
    fn drop(&mut self) {
        self.0.arm(Some(Duration::from_secs(5)));
    }
}
/// 读取进程创建时间以拒绝父 PID 被新进程复用。
/// Args:
///     process: 已打开并保持有效的进程句柄。
/// Returns:
///     Windows FILETIME 创建时间整数。
/// Raises:
///     io::Error: 进程时间不可查询。
/// # Safety
/// process 必须为在调用期间保持打开的有效进程句柄。
#[doc(hidden)]
pub unsafe fn created(process: HANDLE) -> io::Result<u64> {
    unsafe {
        let mut birth: FILETIME = std::mem::zeroed();
        let mut exit = birth;
        let mut kernel = birth;
        let mut user = birth;
        if GetProcessTimes(process, &mut birth, &mut exit, &mut kernel, &mut user) == 0 {
            return fail();
        }
        Ok((u64::from(birth.dwHighDateTime) << 32) | u64::from(birth.dwLowDateTime))
    }
}
/// 启动唯一服务实例并依次处理可信宿主请求。
/// Args:
///     args: 目录、简单管道名称和可信父进程 PID。
/// Returns:
///     宿主断开或 shutdown 时成功退出。
/// Raises:
///     io::Error: 启动、身份、凭据或传输校验失败。
pub fn run<H: Handler>(
    args: &[String],
    lock_name: &str,
    open: impl FnOnce(&Path) -> io::Result<H>,
) -> io::Result<()> {
    if args.len() != 6 || args[0] != "--directory" || args[2] != "--pipe" || args[4] != "--host-pid"
    {
        return fail();
    }
    let pid: u32 = args[5].parse().map_err(|_| io::Error::other("宿主无效"))?;
    if args[3].is_empty()
        || args[3].len() > 128
        || !args[3]
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-')
    {
        return fail();
    }
    unsafe {
        let snapshot = owned(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0))?;
        let mut entry: PROCESSENTRY32W = std::mem::zeroed();
        entry.dwSize = std::mem::size_of_val(&entry) as u32;
        let mut next = Process32FirstW(snapshot.0, &mut entry);
        let mut verified = false;
        while next != 0 {
            if entry.th32ProcessID == GetCurrentProcessId() {
                verified = entry.th32ParentProcessID == pid;
                break;
            }
            next = Process32NextW(snapshot.0, &mut entry);
        }
        if !verified {
            return fail();
        }
        let parent = owned(OpenProcess(
            PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
            0,
            pid,
        ))?;
        if created(parent.0)? > created(GetCurrentProcess())? {
            return fail();
        }
        let lifetime = Lifetime::start(&parent)?;
        let sid = process_sid(GetCurrentProcess())?;
        if process_sid(parent.0)? != sid {
            return fail();
        }
        let input = GetStdHandle(STD_INPUT_HANDLE);
        if GetFileType(input) != FILE_TYPE_PIPE {
            return fail();
        }
        let token = bootstrap(input, &parent)?;
        // 目录锁在打开任何设置或数据库之前获取；不截断已有文件。
        let lock_path = Path::new(&args[1]).join(lock_name);
        let _lock = owned(CreateFileW(
            wide(&lock_path.to_string_lossy()).as_ptr(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            null(),
            OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            null_mut(),
        ))?;
        let sddl = wide(&format!("D:P(A;;GA;;;SY)(A;;GA;;;{sid})"));
        let mut descriptor = null_mut();
        if ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.as_ptr(),
            1,
            &mut descriptor,
            null_mut(),
        ) == 0
        {
            return fail();
        }
        let sa = SECURITY_ATTRIBUTES {
            nLength: std::mem::size_of::<SECURITY_ATTRIBUTES>() as u32,
            lpSecurityDescriptor: descriptor,
            bInheritHandle: 0,
        };
        let pipe_result = owned(CreateNamedPipeW(
            wide(&format!(r"\\.\pipe\{}", args[3])).as_ptr(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            1,
            65536,
            65536,
            0,
            &sa,
        ));
        LocalFree(descriptor);
        let pipe = pipe_result?;
        let mut dispatcher = open(Path::new(&args[1]))?;
        let _exit_deadline = ExitDeadline(&lifetime);
        connect(&pipe, &parent)?;
        let mut client_pid = 0;
        if GetNamedPipeClientProcessId(pipe.0, &mut client_pid) == 0 || client_pid != pid {
            return fail();
        }
        let mut buffer = Vec::new();
        let auth = line(&pipe, &parent, &mut buffer, false)?;
        let expected = token.iter().map(|b| format!("{b:02x}")).collect::<String>();
        let parsed: serde_json::Value =
            serde_json::from_slice(&auth).map_err(|_| io::Error::other("授权失败"))?;
        if parsed != serde_json::json!({"bootstrap":expected}) {
            return fail();
        }
        send(&pipe, &parent, b"{\"authenticated\":true}\n")?;
        loop {
            lifetime.arm(None);
            if !alive(&parent) {
                return Ok(());
            }
            let request = match line(&pipe, &parent, &mut buffer, true) {
                Ok(v) => v,
                Err(_) => return Ok(()),
            };
            lifetime.arm(Some(Duration::from_secs(12)));
            if request == b"{\"shutdown\":true}" {
                send(&pipe, &parent, b"{\"shutdown\":true}\n")?;
                return Ok(());
            }
            let response = dispatch_authenticated_request(&mut dispatcher, &request);
            let mut output = serialize_response(&dispatcher, &response)?;
            output.push(b'\n');
            send(&pipe, &parent, &output)?;
        }
    }
}
struct LimitedWriter<'a>(&'a mut Vec<u8>);
/// 序列化单帧，失败时用同一容量限制序列化错误。
/// Args: handler: 服务协议回调；response: 原响应。Returns: 有界帧正文。Raises: 错误响应也超限。
fn serialize_response(handler: &impl Handler, response: &serde_json::Value) -> io::Result<Vec<u8>> {
    let mut output = Vec::new();
    let mut writer = LimitedWriter(&mut output);
    if serde_json::to_writer(&mut writer, response).is_err() {
        output.clear();
        serde_json::to_writer(
            &mut LimitedWriter(&mut output),
            &handler.result_too_large(response),
        )?;
    }
    Ok(output)
}
impl io::Write for LimitedWriter<'_> {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        if self.0.len() + bytes.len() > MAX {
            return fail();
        }
        self.0.extend_from_slice(bytes);
        Ok(bytes.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}
/// 获取进程主令牌 SID；不读取用户凭据文件。
/// Args:
///     process: 已验证的进程句柄。
/// Returns:
///     当前用户 SID 文本。
/// Raises:
///     io::Error: Windows 令牌 API 失败。
unsafe fn process_sid(process: HANDLE) -> io::Result<String> {
    unsafe {
        let mut token = null_mut();
        if OpenProcessToken(process, TOKEN_QUERY, &mut token) == 0 {
            return fail();
        }
        let token = owned(token)?;
        let mut length = 0;
        GetTokenInformation(token.0, TokenUser, null_mut(), 0, &mut length);
        let mut data = vec![0usize; (length as usize).div_ceil(std::mem::size_of::<usize>())];
        if GetTokenInformation(
            token.0,
            TokenUser,
            data.as_mut_ptr().cast(),
            length,
            &mut length,
        ) == 0
        {
            return fail();
        }
        let user = &*(data.as_ptr().cast::<TOKEN_USER>());
        let mut text = null_mut();
        if ConvertSidToStringSidW(user.User.Sid, &mut text) == 0 {
            return fail();
        }
        let mut len = 0;
        while *text.add(len) != 0 {
            len += 1;
        }
        let sid = String::from_utf16_lossy(std::slice::from_raw_parts(text, len));
        LocalFree(text.cast());
        Ok(sid)
    }
}
/// 有限等待继承匿名管道中的一次性 32 字节随机凭据。
/// Args:
///     input: 唯一读端；parent: 宿主句柄。
/// Returns:
///     bootstrap 原始字节。
/// Raises:
///     io::Error: 宿主退出、超时或管道失败。
unsafe fn bootstrap(input: HANDLE, parent: &Handle) -> io::Result<[u8; 32]> {
    unsafe {
        let end = Instant::now() + IO_TIMEOUT;
        let mut token = [0; 32];
        let mut offset = 0;
        while offset < token.len() {
            if Instant::now() >= end || !alive(parent) {
                return fail();
            }
            let mut available = 0;
            if PeekNamedPipe(input, null_mut(), 0, null_mut(), &mut available, null_mut()) == 0 {
                return fail();
            }
            if available == 0 {
                std::thread::sleep(Duration::from_millis(10));
                continue;
            }
            let count = available.min((32 - offset) as u32);
            let mut read = 0;
            if ReadFile(
                input,
                token[offset..].as_mut_ptr(),
                count,
                &mut read,
                null_mut(),
            ) == 0
                || read == 0
            {
                return fail();
            }
            offset += read as usize;
        }
        Ok(token)
    }
}
/// 等待 overlapped 操作并在超时或宿主退出时取消，回收内核引用后返回。
/// Args:
///     pipe、parent: 通道与宿主；op: 尚在作用域内的操作；started: API 返回值。
/// Returns:
///     实际传输字节数。
/// Raises:
///     io::Error: 超时、断开或操作失败。
unsafe fn finish(
    pipe: &Handle,
    parent: &Handle,
    op: &mut OVERLAPPED,
    started: i32,
    end: Option<Instant>,
) -> io::Result<u32> {
    unsafe {
        if started == 0 && GetLastError() != ERROR_IO_PENDING {
            return fail();
        }
        loop {
            let wait = WaitForSingleObject(op.hEvent, 25);
            if wait == WAIT_OBJECT_0 {
                let mut count = 0;
                if GetOverlappedResult(pipe.0, op, &mut count, 0) == 0 {
                    return fail();
                }
                return Ok(count);
            }
            if end.is_some_and(|end| Instant::now() >= end)
                || !alive(parent)
                || wait != WAIT_TIMEOUT
            {
                CancelIoEx(pipe.0, op);
                let mut count = 0;
                GetOverlappedResult(pipe.0, op, &mut count, 1);
                return fail();
            }
        }
    }
}
/// 执行有限 Windows 通道操作并保持关联句柄存活。
/// Args:
///     关联句柄、缓冲或传输数据：均由当前服务独占。
/// Returns:
///     完成后的操作结果。
/// Raises:
///     io::Error: 内核操作失败、超时或宿主退出。
unsafe fn operation() -> io::Result<(Handle, OVERLAPPED)> {
    unsafe {
        let event = owned(CreateEventW(null(), 1, 0, null()))?;
        let mut op: OVERLAPPED = std::mem::zeroed();
        op.hEvent = event.0;
        Ok((event, op))
    }
}
/// 执行有限 Windows 通道操作并保持关联句柄存活。
/// Args:
///     关联句柄、缓冲或传输数据：均由当前服务独占。
/// Returns:
///     完成后的操作结果。
/// Raises:
///     io::Error: 内核操作失败、超时或宿主退出。
unsafe fn connect(pipe: &Handle, parent: &Handle) -> io::Result<()> {
    unsafe {
        let (_event, mut op) = operation()?;
        let started = ConnectNamedPipe(pipe.0, &mut op);
        if started == 0 && GetLastError() == ERROR_PIPE_CONNECTED {
            return Ok(());
        }
        finish(
            pipe,
            parent,
            &mut op,
            started,
            Some(Instant::now() + IO_TIMEOUT),
        )
        .map(|_| ())
    }
}
/// 执行有限 Windows 通道操作并保持关联句柄存活。
/// Args:
///     关联句柄、缓冲或传输数据：均由当前服务独占。
/// Returns:
///     完成后的操作结果。
/// Raises:
///     io::Error: 内核操作失败、超时或宿主退出。
unsafe fn line(
    pipe: &Handle,
    parent: &Handle,
    buffer: &mut Vec<u8>,
    allow_idle: bool,
) -> io::Result<Vec<u8>> {
    unsafe {
        let mut deadline = Instant::now() + IO_TIMEOUT;
        loop {
            if let Some(index) = buffer.iter().position(|b| *b == b'\n') {
                if index > MAX && !(index == MAX + 1 && buffer[index - 1] == b'\r') {
                    return fail();
                }
                let mut rest = buffer.split_off(index + 1);
                std::mem::swap(buffer, &mut rest);
                rest.pop();
                if rest.last() == Some(&b'\r') {
                    rest.pop();
                }
                return Ok(rest);
            }
            if (buffer.len() > MAX && !(buffer.len() == MAX + 1 && buffer.last() == Some(&b'\r')))
                || Instant::now() >= deadline
            {
                return fail();
            }
            let mut chunk = [0u8; 8192];
            let (_event, mut op) = operation()?;
            let started = ReadFile(
                pipe.0,
                chunk.as_mut_ptr(),
                chunk.len() as u32,
                null_mut(),
                &mut op,
            );
            let first = buffer.is_empty();
            let wait_deadline = if allow_idle && first {
                None
            } else {
                Some(deadline)
            };
            let count = finish(pipe, parent, &mut op, started, wait_deadline)? as usize;
            if first {
                deadline = Instant::now() + IO_TIMEOUT;
            }
            if count == 0 {
                return fail();
            }
            buffer.extend_from_slice(&chunk[..count]);
        }
    }
}
/// 执行有限 Windows 通道操作并保持关联句柄存活。
/// Args:
///     关联句柄、缓冲或传输数据：均由当前服务独占。
/// Returns:
///     完成后的操作结果。
/// Raises:
///     io::Error: 内核操作失败、超时或宿主退出。
unsafe fn send(pipe: &Handle, parent: &Handle, bytes: &[u8]) -> io::Result<()> {
    unsafe {
        let mut offset = 0;
        let deadline = Instant::now() + IO_TIMEOUT;
        while offset < bytes.len() {
            let (_event, mut op) = operation()?;
            let started = WriteFile(
                pipe.0,
                bytes[offset..].as_ptr(),
                (bytes.len() - offset) as u32,
                null_mut(),
                &mut op,
            );
            let count = finish(pipe, parent, &mut op, started, Some(deadline))? as usize;
            if count == 0 {
                return fail();
            }
            offset += count;
        }
        Ok(())
    }
}

#[cfg(test)]
mod serialization_tests {
    use super::*;
    struct TestHandler;
    impl Handler for TestHandler {
        fn dispatch_bytes(&mut self, _: &[u8]) -> serde_json::Value {
            unreachable!()
        }
        fn cancellation(&self) -> Box<dyn FnOnce() + Send> {
            Box::new(|| {})
        }
    }
    #[test]
    fn legacy_handler_rejects_optin_envelope_without_dispatch() {
        let bytes = serde_json::to_vec(&serde_json::json!({"transport_version":1,"body":{"request_id":"legacy","method":"list_sessions","params":{}},"cancel_event":format!("{QUERY_CANCEL_PREFIX}{}","0".repeat(64))})).unwrap();
        let response = dispatch_authenticated_request(&mut TestHandler, &bytes);
        assert_eq!(response["request_id"], "legacy");
        assert_eq!(response["error"]["code"], "InvalidParams");
    }
    #[test]
    fn final_writer_overflow_preserves_bounded_correlation() {
        let response = serde_json::json!({"request_id":"original","result":"x".repeat(MAX)});
        let bytes = serialize_response(&TestHandler, &response).unwrap();
        assert!(bytes.len() < MAX);
        let error: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        assert_eq!(error["request_id"], "original");
        assert_eq!(error["error"]["code"], "ResultTooLarge");
    }
    #[test]
    fn correlation_rejects_oversize_and_nonscalar_ids() {
        for id in [
            serde_json::json!("x".repeat(4097)),
            serde_json::json!({"bad":true}),
            serde_json::json!(1.5),
        ] {
            assert!(bounded_id(&id).is_null());
        }
        assert_eq!(bounded_id(&serde_json::json!(42)), 42);
    }
}

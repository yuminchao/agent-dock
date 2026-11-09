//! Windows 本机可信宿主传输。所有 I/O 均有截止时间，单连接顺序执行。
use agent_dock_history::dispatcher::Dispatcher;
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
const IO_TIMEOUT: Duration = Duration::from_secs(10);
struct Handle(HANDLE);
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
fn owned(h: HANDLE) -> io::Result<Handle> {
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
struct Lifetime {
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
    fn start(parent: &Handle) -> io::Result<Self> {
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
    fn arm(&self, duration: Option<Duration>) {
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
struct ExitDeadline<'a>(&'a Lifetime);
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
unsafe fn created(process: HANDLE) -> io::Result<u64> {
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
pub fn run(args: &[String]) -> io::Result<()> {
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
        let lock_path = Path::new(&args[1]).join("history-service.lock");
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
        let mut dispatcher = Dispatcher::open(Path::new(&args[1]), Duration::from_secs(5))
            .map_err(|_| io::Error::other("历史初始化失败"))?;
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
            let interrupt = dispatcher.interrupt_handle();
            let (done_tx, done_rx) = std::sync::mpsc::channel();
            let timer = std::thread::spawn(move || {
                if done_rx.recv_timeout(Duration::from_secs(10)).is_err() {
                    interrupt.interrupt();
                    if done_rx.recv_timeout(Duration::from_secs(2)).is_err() {
                        eprintln!("历史请求执行超时");
                        std::process::exit(1);
                    }
                }
            });
            let response = dispatcher.dispatch_bytes(&request);
            let _ = done_tx.send(());
            let _ = timer.join();
            let mut output = Vec::new();
            let mut writer = LimitedWriter(&mut output);
            if serde_json::to_writer(&mut writer, &response).is_err() {
                output = "{\"request_id\":null,\"error\":{\"code\":\"ResultTooLarge\",\"message\":\"响应超限，请分页或缩小查询范围\"}}".as_bytes().to_vec();
            }
            output.push(b'\n');
            send(&pipe, &parent, &output)?;
        }
    }
}
struct LimitedWriter<'a>(&'a mut Vec<u8>);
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
mod lifecycle_tests {
    use super::*;
    #[test]
    fn blocked_lifecycle_helper() {
        let Ok(mode) = std::env::var("HISTORY_LIFECYCLE_TEST") else {
            return;
        };
        let parent = unsafe {
            owned(OpenProcess(
                PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                0,
                std::process::id(),
            ))
            .unwrap()
        };
        let lifetime = Lifetime::start(&parent).unwrap();
        if mode == "initialization" {
            loop {
                std::thread::park();
            }
        }
        let directory = tempfile::tempdir().unwrap();
        let mut dispatcher =
            Dispatcher::open_with_test_gate(directory.path(), Duration::from_millis(30), || {
                loop {
                    std::thread::park();
                }
            })
            .unwrap();
        let _exit = ExitDeadline(&lifetime);
        lifetime.arm(None);
        let register = serde_json::json!({"request_id":"r","method":"register","params":{"workspace_id":"w","workspace_name":"w","client_id":"c","agent_kind":"test","session_id":"s","session_name":"s","native_session_id":"n"}});
        dispatcher.dispatch_bytes(&serde_json::to_vec(&register).unwrap());
        let ingest = serde_json::json!({"request_id":"i","method":"ingest","params":{"event":{"event_id":"e","workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n","message_id":"m","role":"assistant","revision":1,"operation":"snapshot","text":"synthetic","content_blocks":[],"occurred_at_ms":100,"is_final":true,"quoted_or_pasted":false}}});
        assert_eq!(
            dispatcher.dispatch_bytes(&serde_json::to_vec(&ingest).unwrap())["error"]["code"],
            "Timeout"
        );
        // 返回触发 ExitDeadline，再触发真实队列 join；监控必须仍存活。
    }
    #[test]
    fn initialization_and_timed_out_writer_teardown_are_bounded() {
        for mode in ["initialization", "teardown"] {
            let mut child = std::process::Command::new(std::env::current_exe().unwrap())
                .args([
                    "--exact",
                    "windows_transport::lifecycle_tests::blocked_lifecycle_helper",
                ])
                .env("HISTORY_LIFECYCLE_TEST", mode)
                .stdout(std::process::Stdio::null())
                .stderr(std::process::Stdio::null())
                .spawn()
                .unwrap();
            let end =
                Instant::now() + Duration::from_secs(if mode == "initialization" { 15 } else { 8 });
            loop {
                if let Some(status) = child.try_wait().unwrap() {
                    assert!(!status.success());
                    break;
                }
                if Instant::now() >= end {
                    let _ = child.kill();
                    panic!("lifecycle did not bound {mode}");
                }
                std::thread::sleep(Duration::from_millis(20));
            }
        }
    }
    #[test]
    fn newer_process_cannot_be_used_as_parent_identity() {
        use std::os::windows::io::AsRawHandle;
        let mut child = std::process::Command::new(std::env::current_exe().unwrap())
            .args([
                "--exact",
                "windows_transport::lifecycle_tests::blocked_lifecycle_helper",
            ])
            .stdout(std::process::Stdio::null())
            .spawn()
            .unwrap();
        unsafe {
            assert!(
                created(child.as_raw_handle()).unwrap() > created(GetCurrentProcess()).unwrap()
            );
        }
        assert!(child.wait().unwrap().success());
    }
    #[test]
    fn current_process_creation_time_is_stable() {
        unsafe {
            let process = GetCurrentProcess();
            assert_eq!(created(process).unwrap(), created(process).unwrap());
        }
    }
}

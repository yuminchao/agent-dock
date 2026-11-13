use std::{
    io,
    ptr::{null, null_mut},
    time::{Duration, Instant},
};
use windows_sys::Win32::{
    Foundation::*,
    Security::{Authorization::*, *},
    Storage::FileSystem::*,
    System::{IO::*, Pipes::*, Threading::*},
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
    Err(io::Error::other("Unavailable"))
}
fn owned(h: HANDLE) -> io::Result<Handle> {
    if h.is_null() || h == INVALID_HANDLE_VALUE {
        fail()
    } else {
        Ok(Handle(h))
    }
}
fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(Some(0)).collect()
}
fn alive(parent: &Handle) -> bool {
    unsafe { WaitForSingleObject(parent.0, 0) == WAIT_TIMEOUT }
}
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
                if WaitForSingleObject(op.hEvent, 1000) != WAIT_OBJECT_0 {
                    std::process::exit(1);
                }
                GetOverlappedResult(pipe.0, op, &mut count, 0);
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
unsafe fn line(
    pipe: &Handle,
    parent: &Handle,
    buffer: &mut Vec<u8>,
    deadline: Instant,
) -> io::Result<Vec<u8>> {
    unsafe {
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
            let wait_deadline = Some(deadline);
            let count = finish(pipe, parent, &mut op, started, wait_deadline)? as usize;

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
unsafe fn send(pipe: &Handle, parent: &Handle, bytes: &[u8], deadline: Instant) -> io::Result<()> {
    unsafe {
        let mut offset = 0;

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

/// 验证服务 PID、同用户 SID 和稳定进程创建时间后交换一次 JSONL。
/// Args: name: 公共管道名；pid: 预期宿主；bytes: 请求。Returns: 响应帧。Raises: 固定 I/O 错误。
pub fn exchange(name: &str, host: &Host, bytes: &[u8]) -> io::Result<Vec<u8>> {
    // 仅剥离一次规范本机前缀，其余输入仍须满足原短名称白名单。
    let name = name.strip_prefix(r"\\.\pipe\").unwrap_or(name);
    if name.is_empty()
        || name.len() > 200
        || !name
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
    {
        return fail();
    }
    unsafe {
        let pid = host.pid;
        let parent = &host.handle;
        if !alive(parent) || process_sid(parent.0)? != process_sid(GetCurrentProcess())? {
            return fail();
        }
        let creation = creation_time(parent)?;
        let pipe = owned(CreateFileW(
            wide(&format!(r"\\.\pipe\{}", name)).as_ptr(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            null(),
            OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED,
            null_mut(),
        ))?;
        let mut actual = 0;
        if GetNamedPipeServerProcessId(pipe.0, &mut actual) == 0
            || actual != pid
            || !alive(parent)
            || creation_time(parent)? != creation
        {
            return fail();
        }
        let deadline = Instant::now() + IO_TIMEOUT;
        send(&pipe, parent, bytes, deadline)?;
        line(&pipe, parent, &mut Vec::new(), deadline)
    }
}
/// 获取固定进程对象的创建时间。
/// Args: process: 持有的句柄。Returns: 时间。Raises: API 失败。
fn creation_time(process: &Handle) -> io::Result<u64> {
    unsafe {
        let mut c: FILETIME = std::mem::zeroed();
        let mut e = c;
        let mut k = c;
        let mut u = c;
        if GetProcessTimes(process.0, &mut c, &mut e, &mut k, &mut u) == 0 {
            return fail();
        }
        Ok(((c.dwHighDateTime as u64) << 32) | c.dwLowDateTime as u64)
    }
}

pub struct Host {
    handle: Handle,
    pid: u32,
}
impl Host {
    /// 启动时固定宿主进程对象，防止后续 PID 重用。
    /// Args: pid: 预期宿主。Returns: 固定句柄。Raises: API 或 SID 校验失败。
    pub fn open(pid: u32) -> io::Result<Self> {
        unsafe {
            let handle = owned(OpenProcess(
                PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                0,
                pid,
            ))?;
            if !alive(&handle) || process_sid(handle.0)? != process_sid(GetCurrentProcess())? {
                return fail();
            }
            Ok(Self { handle, pid })
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{Backend, client::Client};
    use serde_json::json;
    /// 建立真实测试管道；仅测试服务器不承担生产认证。
    /// Args: reply: 返回帧；delay: 返回延迟。Returns: 名称及线程。Raises: 测试断言。
    fn fixture(reply: &'static [u8], delay: Duration) -> (String, std::thread::JoinHandle<()>) {
        static NEXT: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
        let name = format!(
            "mcp-fixture-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
        );
        let full = wide(&format!(r"\\.\pipe\{}", name));
        let (tx, rx) = std::sync::mpsc::channel();
        let worker = std::thread::spawn(move || unsafe {
            let pipe = owned(CreateNamedPipeW(
                full.as_ptr(),
                PIPE_ACCESS_DUPLEX,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                1,
                65536,
                65536,
                0,
                null(),
            ))
            .unwrap();
            tx.send(()).unwrap();
            let connected = ConnectNamedPipe(pipe.0, null_mut());
            assert!(connected != 0 || GetLastError() == ERROR_PIPE_CONNECTED);
            let mut buf = [0u8; 8192];
            let mut n = 0;
            let _ = ReadFile(
                pipe.0,
                buf.as_mut_ptr(),
                buf.len() as u32,
                &mut n,
                null_mut(),
            );
            std::thread::sleep(delay);
            let _ = WriteFile(
                pipe.0,
                reply.as_ptr(),
                reply.len() as u32,
                &mut n,
                null_mut(),
            );
        });
        rx.recv_timeout(Duration::from_secs(2)).unwrap();
        (name, worker)
    }
    #[test]
    fn actual_pipe_disabled_and_correlation() {
        for (reply, ok) in [
            (
                b"{\"id\":1,\"error\":{\"code\":\"Disabled\",\"details\":null}}\n".as_slice(),
                true,
            ),
            (b"{\"id\":2,\"result\":{}}\n".as_slice(), false),
        ] {
            let (name, t) = fixture(reply, Duration::ZERO);
            let mut c = Client::new(name, std::process::id());
            let r = c.call("memory.list", json!({}));
            assert_eq!(r.is_ok(), ok);
            if ok {
                assert_eq!(r.unwrap()["error"]["code"], "Disabled");
            }
            t.join().unwrap();
        }
    }
    #[test]
    fn actual_canonical_local_pipe_path_reaches_server() {
        let (name, worker) = fixture(
            b"{\"id\":1,\"result\":{\"content\":\"full-path-fixture\"}}\n",
            Duration::ZERO,
        );
        let mut client = Client::new(format!(r"\\.\pipe\{name}"), std::process::id());
        let result = client.call("memory.read", json!({"scope":"project","name":"lesson.md"}));
        // 红测试也正常结束自有服务器；补救调用不替代完整路径的原断言。
        if result.is_err() {
            let mut cleanup = Client::new(name, std::process::id());
            let _ = cleanup.call("memory.list", json!({}));
        }
        worker.join().unwrap();
        assert_eq!(result.unwrap()["result"]["content"], "full-path-fixture");
    }
    #[test]
    fn noncanonical_pipe_paths_are_rejected() {
        let host = Host::open(std::process::id()).unwrap();
        for name in [
            "",
            r"\\.\pipe\",
            r"\\remote\pipe\fixture",
            r"\\localhost\pipe\fixture",
            r"\\?\pipe\fixture",
            r"\\.\PIPE\fixture",
            r"//./pipe/fixture",
            r"\\.\pipe\..\fixture",
            r"\\.\pipe\nested\fixture",
            r"\\.\pipe\a/b",
            r"\\.\pipe\\\.\pipe\fixture",
            "fixture\0suffix",
            "fixture.md",
        ] {
            assert!(exchange(name, &host, b"{}\n").is_err(), "{name:?}");
        }
        for name in ["a".repeat(201), format!(r"\\.\pipe\{}", "a".repeat(201))] {
            assert!(exchange(&name, &host, b"{}\n").is_err());
        }
    }
    #[test]
    fn wrong_server_pid_rejected() {
        let (name, t) = fixture(b"{}\n", Duration::ZERO);
        unsafe {
            let host = Host {
                handle: owned(OpenProcess(
                    PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                    0,
                    std::process::id(),
                ))
                .unwrap(),
                pid: std::process::id() + 1,
            };
            assert!(exchange(&name, &host, b"{}\n").is_err());
        }
        t.join().unwrap();
    }
    #[test]
    fn timeout_is_bounded_without_retry() {
        let (name, t) = fixture(b"{}\n", Duration::from_secs(11));
        let mut c = Client::new(name, std::process::id());
        let start = Instant::now();
        assert!(c.call("memory.list", json!({})).is_err());
        assert!(start.elapsed() < Duration::from_secs(12));
        t.join().unwrap();
    }
}

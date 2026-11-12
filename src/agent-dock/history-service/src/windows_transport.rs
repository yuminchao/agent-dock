use agent_dock_history::dispatcher::Dispatcher;
use std::{io, time::Duration};
struct History(Dispatcher);
impl agent_dock_local_transport::Handler for History {
    fn supports_query_cancellation(&self) -> bool {
        true
    }
    fn dispatch_cancellable_bytes(
        &mut self,
        request: &[u8],
        cancel: std::sync::Arc<agent_dock_local_transport::QueryCancellation>,
    ) -> serde_json::Value {
        self.0.dispatch_cancellable_bytes(request, cancel)
    }
    fn dispatch_bytes(&mut self, request: &[u8]) -> serde_json::Value {
        self.0.dispatch_bytes(request)
    }
    fn cancellation(&self) -> Box<dyn FnOnce() + Send> {
        let interrupt = self.0.interrupt_handle();
        Box::new(move || interrupt.interrupt())
    }
}
/// 启动历史服务共享传输。
/// Args: args: 宿主参数。Returns: 退出结果。Raises: 初始化或传输错误。
pub fn run(args: &[String]) -> io::Result<()> {
    agent_dock_local_transport::run(args, "history-service.lock", |root| {
        Dispatcher::open(root, Duration::from_secs(5))
            .map(History)
            .map_err(|_| io::Error::other("历史初始化失败"))
    })
}

#[cfg(test)]
mod lifecycle_tests {
    use super::*;
    use agent_dock_local_transport::{ExitDeadline, Lifetime, created, owned};
    use std::time::Instant;
    use windows_sys::Win32::{Storage::FileSystem::SYNCHRONIZE, System::Threading::*};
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

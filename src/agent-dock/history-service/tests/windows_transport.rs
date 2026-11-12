#[test]
fn executable_exposes_help() {
    let output = std::process::Command::new(env!("CARGO_BIN_EXE_history-service"))
        .arg("--help")
        .output()
        .unwrap();
    assert!(output.status.success());
    assert!(
        String::from_utf8(output.stdout)
            .unwrap()
            .contains("--host-pid")
    );
}

#[cfg(windows)]
mod windows {
    #[test]
    fn query_envelope_precancel_and_followup() {
        use windows_sys::Win32::{
            Foundation::CloseHandle,
            System::Threading::{CreateEventW, SetEvent},
        };
        let name = format!(
            "Local\\AgentDockHistoryQueryCancel-{:064x}",
            std::process::id()
        );
        let wide: Vec<u16> = name.encode_utf16().chain(Some(0)).collect();
        let event = unsafe { CreateEventW(std::ptr::null(), 1, 1, wide.as_ptr()) };
        assert!(!event.is_null());
        let mut host = Host::start(None, None, std::process::id());
        let mut stream = host.connect();
        host.auth(&mut stream);
        for (method, event_name, version, code) in [
            ("set_recording", name.clone(), 1, "InvalidParams"),
            ("list_sessions", "Global\\bad".into(), 1, "InvalidParams"),
            ("list_sessions", format!("{name}x"), 1, "InvalidParams"),
            ("list_sessions", name.clone(), 2, "InvalidParams"),
            (
                "list_sessions",
                format!("Local\\AgentDockHistoryQueryCancel-{}", "f".repeat(64)),
                1,
                "Unavailable",
            ),
        ] {
            let request = serde_json::json!({"transport_version":version,"body":{"request_id":"bad","method":method,"params":{}},"cancel_event":event_name});
            let response = exchange(&mut stream, &request.to_string());
            assert_eq!(response["request_id"], "bad");
            assert_eq!(response["error"]["code"], code);
        }
        let request = serde_json::json!({"transport_version":1,"body":{"request_id":"q","method":"list_sessions","params":{}},"cancel_event":name});
        let response = exchange(&mut stream, &request.to_string());
        assert_eq!(response["request_id"], "q");
        assert_eq!(response["error"]["code"], "Cancelled");
        assert!(
            exchange(
                &mut stream,
                r#"{"request_id":"next","method":"list_sessions","params":{}}"#
            )["result"]["sessions"]
                .is_array()
        );
        unsafe {
            CloseHandle(event);
        }
        // 新事件先完成，再迟到 SetEvent；下一帧仍在原连接成功。
        let fresh = format!(
            "Local\\AgentDockHistoryQueryCancel-{:064x}",
            u64::from(std::process::id()) + 1
        );
        let wide: Vec<u16> = fresh.encode_utf16().chain(Some(0)).collect();
        let event = unsafe { CreateEventW(std::ptr::null(), 1, 0, wide.as_ptr()) };
        assert!(!event.is_null());
        let request = serde_json::json!({"transport_version":1,"body":{"request_id":"success","method":"list_sessions","params":{}},"cancel_event":fresh});
        assert!(exchange(&mut stream, &request.to_string())["result"]["sessions"].is_array());
        unsafe {
            assert_ne!(SetEvent(event), 0);
        }
        assert!(
            exchange(
                &mut stream,
                r#"{"request_id":"late","method":"list_sessions","params":{}}"#
            )["result"]["sessions"]
                .is_array()
        );
        unsafe {
            CloseHandle(event);
        }
    }
    use std::{
        fs::OpenOptions,
        io::{BufRead, BufReader, Write},
        process::{Child, Command, Stdio},
        time::{Duration, Instant},
    };
    use windows_sys::Win32::Security::Cryptography::{
        BCRYPT_USE_SYSTEM_PREFERRED_RNG, BCryptGenRandom,
    };
    struct Host {
        child: Child,
        directory: tempfile::TempDir,
        name: String,
        token: [u8; 32],
    }
    impl Drop for Host {
        fn drop(&mut self) {
            let _ = self.child.kill();
            let _ = self.child.wait();
        }
    }
    impl Host {
        fn start(name: Option<String>, directory: Option<tempfile::TempDir>, pid: u32) -> Self {
            let directory = directory.unwrap_or_else(|| tempfile::tempdir().unwrap());
            let mut token = [0u8; 32];
            assert_eq!(
                unsafe {
                    BCryptGenRandom(
                        std::ptr::null_mut(),
                        token.as_mut_ptr(),
                        32,
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG,
                    )
                },
                0
            );
            let mut public_nonce = [0u8; 32];
            assert_eq!(
                unsafe {
                    BCryptGenRandom(
                        std::ptr::null_mut(),
                        public_nonce.as_mut_ptr(),
                        32,
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG,
                    )
                },
                0
            );
            let suffix = public_nonce
                .iter()
                .map(|b| format!("{b:02x}"))
                .collect::<String>();
            let name = name.unwrap_or_else(|| format!("history-test-{suffix}"));
            assert!(!name.contains(&token.iter().map(|b| format!("{b:02x}")).collect::<String>()));
            let mut child = Command::new(env!("CARGO_BIN_EXE_history-service"))
                .args([
                    "--directory",
                    directory.path().to_str().unwrap(),
                    "--pipe",
                    &name,
                    "--host-pid",
                    &pid.to_string(),
                ])
                .stdin(Stdio::piped())
                .stdout(Stdio::null())
                .stderr(Stdio::null())
                .spawn()
                .unwrap();
            child.stdin.take().unwrap().write_all(&token).unwrap();
            Self {
                child,
                directory,
                name,
                token,
            }
        }
        fn connect(&mut self) -> BufReader<std::fs::File> {
            let end = Instant::now() + Duration::from_secs(8);
            loop {
                if let Ok(file) = OpenOptions::new()
                    .read(true)
                    .write(true)
                    .open(format!(r"\\.\pipe\{}", self.name))
                {
                    return BufReader::new(file);
                }
                assert!(Instant::now() < end, "pipe not available");
                assert!(self.child.try_wait().unwrap().is_none(), "service exited");
                std::thread::sleep(Duration::from_millis(20));
            }
        }
        fn auth(&self, stream: &mut BufReader<std::fs::File>) {
            let token = self
                .token
                .iter()
                .map(|b| format!("{b:02x}"))
                .collect::<String>();
            let response = exchange(stream, &format!("{{\"bootstrap\":\"{token}\"}}"));
            assert_eq!(response["authenticated"], true);
        }
        fn wait(&mut self) {
            let end = Instant::now() + Duration::from_secs(12);
            while self.child.try_wait().unwrap().is_none() {
                assert!(Instant::now() < end, "orphan service");
                std::thread::sleep(Duration::from_millis(20));
            }
        }
    }
    fn exchange(stream: &mut BufReader<std::fs::File>, request: &str) -> serde_json::Value {
        writeln!(stream.get_mut(), "{request}").unwrap();
        let mut response = String::new();
        stream.read_line(&mut response).unwrap();
        serde_json::from_str(&response).unwrap()
    }
    #[test]
    fn real_process_register_search_shutdown() {
        let mut host = Host::start(None, None, std::process::id());
        let mut stream = host.connect();
        host.auth(&mut stream);
        let response = exchange(
            &mut stream,
            r#"{"request_id":"r","method":"register","params":{"workspace_id":"w","workspace_name":"synthetic","client_id":"c","agent_kind":"test","session_id":"s","session_name":"test","native_session_id":"n"}}"#,
        );
        assert_eq!(response["result"]["registered"], true);
        assert_eq!(
            exchange(
                &mut stream,
                r#"{"request_id":"i","method":"ingest","params":{"event":{"event_id":"e","workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n","message_id":"m","role":"assistant","revision":1,"operation":"snapshot","text":"synthetic transport","content_blocks":[],"occurred_at_ms":100,"is_final":true,"quoted_or_pasted":false}}}"#
            )["result"]["outcome"],
            "Saved"
        );
        assert_eq!(exchange(&mut stream,r#"{"request_id":"q","method":"search","params":{"query":"synthetic","offset":0,"limit":10}}"#)["result"]["hits"].as_array().unwrap().len(),1);
        assert_eq!(
            exchange(&mut stream, "malformed")["error"]["code"],
            "InvalidParams"
        );
        assert_eq!(
            exchange(&mut stream, r#"{"shutdown":true}"#)["shutdown"],
            true
        );
        host.wait();
    }
    #[test]
    fn wrong_parent_rejected_before_database_open() {
        let mut host = Host::start(None, None, 0);
        host.wait();
        assert!(!host.directory.path().join("history.db").exists());
    }
    #[test]
    fn wrong_token_closes_service() {
        let mut host = Host::start(None, None, std::process::id());
        let mut stream = host.connect();
        stream
            .get_mut()
            .write_all(b"{\"bootstrap\":\"wrong\"}\n")
            .unwrap();
        host.wait();
    }
    #[test]
    fn partial_frame_expires_and_lock_is_released() {
        let mut host = Host::start(None, None, std::process::id());
        let mut stream = host.connect();
        host.auth(&mut stream);
        stream.get_mut().write_all(b"{").unwrap();
        host.wait();
        assert!(
            OpenOptions::new()
                .write(true)
                .open(host.directory.path().join("history-service.lock"))
                .is_ok()
        );
    }
    #[test]
    fn second_database_coordinator_is_rejected() {
        let mut host = Host::start(None, None, std::process::id());
        let mut stream = host.connect();
        host.auth(&mut stream);

        let mut child = Command::new(env!("CARGO_BIN_EXE_history-service"))
            .args([
                "--directory",
                host.directory.path().to_str().unwrap(),
                "--pipe",
                "history-test-second-db",
                "--host-pid",
                &std::process::id().to_string(),
            ])
            .stdin(Stdio::piped())
            .stderr(Stdio::null())
            .spawn()
            .unwrap();
        child.stdin.take().unwrap().write_all(&host.token).unwrap();
        assert!(!child.wait().unwrap().success());
        exchange(&mut stream, r#"{"shutdown":true}"#);
        host.wait();
    }
    #[test]
    fn pipe_name_collision_is_rejected() {
        let mut host = Host::start(None, None, std::process::id());
        let mut stream = host.connect();
        host.auth(&mut stream);
        let mut other = Host::start(Some(host.name.clone()), None, std::process::id());
        other.wait();
        assert!(!other.child.try_wait().unwrap().unwrap().success());
        exchange(&mut stream, r#"{"shutdown":true}"#);
        host.wait();
    }
    #[test]
    fn foreign_client_helper() {
        if let Ok(name) = std::env::var("HISTORY_SYNTHETIC_PIPE") {
            let _file = OpenOptions::new()
                .read(true)
                .write(true)
                .open(format!(r"\\.\pipe\{name}"))
                .unwrap();
            std::thread::sleep(Duration::from_millis(300));
        }
    }
    #[test]
    fn foreign_pid_cannot_authenticate() {
        let mut host = Host::start(None, None, std::process::id());
        // 等待管道创建，但不连接，交给不同 PID 的测试辅助进程。
        std::thread::sleep(Duration::from_millis(500));
        let status = Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "windows::foreign_client_helper"])
            .env("HISTORY_SYNTHETIC_PIPE", &host.name)
            .stdout(Stdio::null())
            .status()
            .unwrap();
        assert!(status.success());
        host.wait();
        assert!(!host.child.try_wait().unwrap().unwrap().success());
    }
    #[test]
    fn oversize_frame_disconnects_without_waiting_for_lf() {
        let mut host = Host::start(None, None, std::process::id());
        let mut stream = host.connect();
        host.auth(&mut stream);
        let _ = stream.get_mut().write_all(&vec![b'x'; 1_048_577]);
        host.wait();
    }
    #[test]
    fn orphan_host_helper() {
        if let Ok(path) = std::env::var("HISTORY_SYNTHETIC_PID_FILE") {
            let mut host = Host::start(None, None, std::process::id());
            let mut stream = host.connect();
            host.auth(&mut stream);
            std::fs::write(path, host.child.id().to_string()).unwrap();
            std::mem::forget(host);
            std::process::exit(0);
        }
    }
    #[test]
    fn parent_exit_leaves_no_background_service() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("pid");
        assert!(
            Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "windows::orphan_host_helper"])
                .env("HISTORY_SYNTHETIC_PID_FILE", &path)
                .stdout(Stdio::null())
                .status()
                .unwrap()
                .success()
        );
        let pid = std::fs::read_to_string(path)
            .unwrap()
            .parse::<u32>()
            .unwrap();
        unsafe {
            use windows_sys::Win32::{Foundation::*, System::Threading::*};
            let process = OpenProcess(windows_sys::Win32::Storage::FileSystem::SYNCHRONIZE, 0, pid);
            if !process.is_null() {
                assert_eq!(WaitForSingleObject(process, 12000), WAIT_OBJECT_0);
                CloseHandle(process);
            }
        }
    }
    #[test]
    fn corrupt_settings_fail_without_overwrite() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("history-settings.json");
        std::fs::write(&path, b"synthetic invalid settings").unwrap();
        let mut host = Host::start(None, Some(directory), std::process::id());
        host.wait();
        assert!(!host.child.try_wait().unwrap().unwrap().success());
        assert_eq!(std::fs::read(path).unwrap(), b"synthetic invalid settings");
    }
    #[test]
    fn bootstrap_cannot_be_replayed_as_management_request() {
        let mut host = Host::start(None, None, std::process::id());
        let mut stream = host.connect();
        host.auth(&mut stream);
        let token = host
            .token
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect::<String>();
        assert_eq!(
            exchange(&mut stream, &format!("{{\"bootstrap\":\"{token}\"}}"))["error"]["code"],
            "InvalidParams"
        );
        exchange(&mut stream, r#"{"shutdown":true}"#);
        host.wait();
    }
    #[test]
    fn authenticated_idle_does_not_require_heartbeat() {
        let mut host = Host::start(None, None, std::process::id());
        let mut stream = host.connect();
        host.auth(&mut stream);
        std::thread::sleep(Duration::from_secs(11));
        assert_eq!(
            exchange(
                &mut stream,
                r#"{"request_id":"idle","method":"status","params":{}}"#
            )["result"]["enabled"],
            true
        );
        exchange(&mut stream, r#"{"shutdown":true}"#);
        host.wait();
    }
}

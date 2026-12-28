#[test]
fn executable_exposes_help() {
    let output = std::process::Command::new(env!("CARGO_BIN_EXE_memory-service"))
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
            let name = name.unwrap_or_else(|| format!("memory-test-{suffix}"));
            assert!(!name.contains(&token.iter().map(|b| format!("{b:02x}")).collect::<String>()));
            let mut child = Command::new(env!("CARGO_BIN_EXE_memory-service"))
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
    fn bind(
        stream: &mut BufReader<std::fs::File>,
        connection: &str,
        workspace: &str,
        actor: &str,
    ) -> String {
        exchange(stream,&serde_json::json!({"method":"host.bind","connection_id":connection,"workspace_id":workspace,"actor":actor}).to_string())["channel"].as_str().unwrap().into()
    }
    fn rpc(
        stream: &mut BufReader<std::fs::File>,
        channel: &str,
        method: &str,
        params: serde_json::Value,
    ) -> serde_json::Value {
        exchange(stream,&serde_json::json!({"method":"host.dispatch","channel":channel,"request":{"id":1,"method":method,"params":params}}).to_string())
    }
    #[test]
    fn authenticated_parent_uses_agent_managed_memory_without_independent_model() {
        use serde_json::json;
        let mut host = Host::start(None, None, std::process::id());
        let mut stream = host.connect();
        host.auth(&mut stream);
        let user = bind(&mut stream, "settings", "a", "User");
        let organizer = bind(&mut stream, "capture", "a", "Organizer");
        let source_time_ms = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_millis() as u64;
        let ticket = exchange(
            &mut stream,
            &json!({"method":"host.capture","channel":organizer}).to_string(),
        )["ticket"]
            .as_str()
            .unwrap()
            .to_owned();
        let mut ingest = json!({"method":"host.ingest_verified_captured","channel":organizer,"ticket":ticket,"source_time_ms":source_time_ms,"event":{"message_id":"synthetic-native-source","role":"User","text":"synthetic fact","quoted_or_pasted":false,"verified_personal_preference":false}});
        let refused = exchange(&mut stream, &ingest.to_string());
        assert_eq!(refused["accepted"], false);
        assert_eq!(refused["reason"], "agent_managed");
        // 拒绝后台整理也必须消费原票据，不能用同一票重复提交。
        assert_eq!(
            exchange(&mut stream, &ingest.to_string())["error"]["code"],
            "Forbidden"
        );
        ingest["ticket"] = exchange(
            &mut stream,
            &json!({"method":"host.capture","channel":organizer}).to_string(),
        )["ticket"]
            .clone();
        assert_eq!(
            exchange(
                &mut stream,
                &json!({"method":"host.organizer.status","channel":user}).to_string()
            )["paused_reason"],
            "agent_managed"
        );
        assert_eq!(exchange(&mut stream,&json!({"method":"host.model.settings.configure","channel":organizer,"endpoint":"http://127.0.0.1:1/v1","model":"test","key":null,"explicit_ack":false}).to_string())["error"]["code"],"Forbidden");
        assert_eq!(exchange(&mut stream,&json!({"method":"host.model.settings.configure","channel":user,"endpoint":"https://example.com/v1","model":"test","key":null,"explicit_ack":false}).to_string())["error"]["code"],"IndependentModelRemoved");
        assert_eq!(
            rpc(
                &mut stream,
                &user,
                "memory.set_enabled",
                json!({"enabled":false})
            )["result"]["enabled"],
            false
        );
        assert_eq!(
            exchange(&mut stream, &ingest.to_string())["accepted"],
            false
        );
        assert_eq!(
            rpc(
                &mut stream,
                &user,
                "memory.set_enabled",
                json!({"enabled":true})
            )["result"]["enabled"],
            true
        );
        assert_eq!(
            exchange(
                &mut stream,
                &json!({"method":"host.model.settings.get","channel":user}).to_string()
            )["error"]["code"],
            "IndependentModelRemoved"
        );
        let agent = bind(&mut stream, "editor", "a", "Agent");
        let contract = rpc(&mut stream, &agent, "memory.contract", json!({}));
        assert_eq!(contract["result"]["version"], agent_dock_memory::contract::VERSION);
        assert!(
            contract["result"]["instructions"]
                .as_str()
                .is_some_and(|s| !s.is_empty())
        );
        assert_eq!(
            rpc(
                &mut stream,
                &agent,
                "memory.instructions.set",
                json!({"content":"forbidden"})
            )["error"]["code"],
            "Forbidden"
        );
        assert_eq!(
            rpc(
                &mut stream,
                &user,
                "memory.instructions.set",
                json!({"content":"管道测试说明"})
            )["result"]["content"],
            "管道测试说明"
        );
        assert_eq!(
            rpc(&mut stream, &user, "memory.instructions.get", json!({}))["result"]["content"],
            "管道测试说明"
        );
        assert_eq!(
            rpc(&mut stream, &agent, "memory.contract", json!({}))["result"]["instructions"],
            "管道测试说明"
        );
        let bad = rpc(
            &mut stream,
            &agent,
            "memory.edit",
            json!({"scope":"project","name":"topic.md","action":"write","expected_version":0,"content":"missing description"}),
        );
        assert_eq!(bad["error"]["code"], "MissingDescription");
        assert!(bad["error"]["operation_id"].is_string());
        assert_eq!(
            rpc(
                &mut stream,
                &agent,
                "memory.read_raw",
                json!({"scope":"project","name":"topic.md"})
            )["result"]["version"],
            0
        );
        let good = rpc(
            &mut stream,
            &agent,
            "memory.edit",
            json!({"scope":"project","name":"topic.md","action":"write","expected_version":0,"content":"---\ndescription: fixed\n---\nfact"}),
        );
        assert!(good.get("error").is_none(), "{good}");
        let version = good["result"]["version"].clone();
        let bad = rpc(
            &mut stream,
            &agent,
            "memory.edit",
            json!({"scope":"project","name":"topic.md","action":"write","expected_version":version,"content":"bad again"}),
        );
        assert_eq!(bad["error"]["code"], "MissingDescription");
        assert_eq!(
            rpc(
                &mut stream,
                &agent,
                "memory.read_raw",
                json!({"scope":"project","name":"topic.md"})
            )["result"]["version"],
            version
        );
        assert!(
            rpc(&mut stream, &agent, "memory.opening", json!({}))["result"]["problems"]
                .as_array()
                .unwrap()
                .is_empty()
        );
        exchange(&mut stream, r#"{"shutdown":true}"#);
        drop(stream);
        host.wait();
    }
    #[test]
    fn real_process_binding_switch_ticket_isolation() {
        use serde_json::json;
        let mut host = Host::start(None, None, std::process::id());
        let mut stream = host.connect();
        host.auth(&mut stream);
        let user = bind(&mut stream, "u", "w", "User");
        let agent = bind(&mut stream, "a", "w", "Agent");
        let organizer = bind(&mut stream, "o", "w", "Organizer");
        let other = bind(&mut stream, "other", "other", "Organizer");
        assert_eq!(
            rpc(&mut stream, &user, "memory.status", json!({}))["result"]["enabled"],
            true
        );
        let content = "---\ndescription: synthetic\n---\ntransport fixture";
        let params =
            json!({"scope":"project","name":"notes/topic.md","expected":0,"content":content});
        assert_eq!(
            rpc(&mut stream, &user, "memory.write", params)["result"]["version"],
            1
        );
        assert_eq!(
            rpc(
                &mut stream,
                &agent,
                "memory.read",
                json!({"scope":"project","name":"notes/topic.md"})
            )["result"]["content"],
            content
        );
        assert!(rpc(&mut stream, &agent, "memory.opening", json!({}))["result"].is_object());
        let prepare = json!({
            "method":"memory.notice.prepare","channel":agent,"user":"local",
            "agent":"codex","native_session":"session-a","turn":"opening-a","force_snapshot":true
        });
        let prepared = exchange(&mut stream, &prepare.to_string());
        assert_eq!(prepared["result"]["mode"], "snapshot");
        assert!(prepared["result"]["opening"]["contract"]["version"].is_string());
        let forged = json!({
            "batch_id":prepared["result"]["batch_id"], "upper":prepared["result"]["upper"],
            "user":"local","agent":"codex","native_session":"session-a","turn":"opening-a"
        });
        assert!(rpc(&mut stream, &agent, "memory.notice.ack", forged)["error"].is_object());
        assert_eq!(exchange(&mut stream, &prepare.to_string()), prepared);
        assert_ne!(
            rpc(
                &mut stream,
                &other,
                "memory.read",
                json!({"scope":"project","name":"notes/topic.md"})
            )["result"]["content"],
            content
        );
        let duplicate = format!(
            r#"{{"method":"host.dispatch","channel":"{user}","request":{{"id":1,"method":"memory.list","method":"memory.status"}}}}"#
        );
        assert_eq!(
            exchange(&mut stream, &duplicate)["error"]["code"],
            "InvalidRequest"
        );
        assert_eq!(
            exchange(
                &mut stream,
                &json!({"method":"host.dispatch","channel":user,"request":null}).to_string()
            )["error"]["code"],
            "InvalidRequest"
        );
        let ticket = exchange(
            &mut stream,
            &json!({"method":"host.capture","channel":organizer}).to_string(),
        )["ticket"]
            .as_str()
            .unwrap()
            .to_owned();
        let captured = json!({"method":"host.dispatch_captured","channel":other,"ticket":ticket,"request":{"id":2,"method":"memory.list"}});
        assert_eq!(
            exchange(&mut stream, &captured.to_string())["error"]["code"],
            "Forbidden"
        );
        assert_eq!(
            rpc(
                &mut stream,
                &user,
                "memory.set_enabled",
                json!({"enabled":false})
            )["result"]["enabled"],
            false
        );
        assert_eq!(
            rpc(&mut stream, &agent, "memory.list", json!({}))["error"]["code"],
            "Disabled"
        );
        assert_eq!(
            rpc(&mut stream, &user, "memory.status", json!({}))["result"]["enabled"],
            false
        );
        rpc(
            &mut stream,
            &user,
            "memory.set_enabled",
            json!({"enabled":true}),
        );
        let mut captured = captured;
        captured["channel"] = json!(organizer);
        assert_eq!(
            exchange(&mut stream, &captured.to_string())["error"]["code"],
            "Disabled"
        );
        assert_eq!(
            rpc(&mut stream, &agent, "memory.list", json!({"actor":"User"}))["error"]["code"],
            "InvalidRequest"
        );
        exchange(&mut stream, r#"{"shutdown":true}"#);
        host.wait();
    }
    #[test]
    fn wrong_parent_rejected_before_database_open() {
        let mut host = Host::start(None, None, 0);
        host.wait();
        assert!(!host.directory.path().join("memory.db").exists());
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
                .open(host.directory.path().join("memory-service.lock"))
                .is_ok()
        );
    }
    #[test]
    fn second_database_coordinator_is_rejected() {
        let mut host = Host::start(None, None, std::process::id());
        let mut stream = host.connect();
        host.auth(&mut stream);

        let mut child = Command::new(env!("CARGO_BIN_EXE_memory-service"))
            .args([
                "--directory",
                host.directory.path().to_str().unwrap(),
                "--pipe",
                "memory-test-second-db",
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
        if let Ok(name) = std::env::var("MEMORY_SYNTHETIC_PIPE") {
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
            .env("MEMORY_SYNTHETIC_PIPE", &host.name)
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
        if let Ok(path) = std::env::var("MEMORY_SYNTHETIC_PID_FILE") {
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
                .env("MEMORY_SYNTHETIC_PID_FILE", &path)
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
        let path = directory.path().join("settings.json");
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
            "InvalidRequest"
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
        assert!(
            exchange(
                &mut stream,
                r#"{"method":"host.bind","connection_id":"idle","workspace_id":"w","actor":"User"}"#
            )["channel"]
                .is_string()
        );
        exchange(&mut stream, r#"{"shutdown":true}"#);
        host.wait();
    }
}

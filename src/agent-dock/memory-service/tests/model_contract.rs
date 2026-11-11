use agent_dock_memory::model_settings::validate_endpoint;
#[test]
fn endpoint_security() {
    for bad in [
        "http://example.com/v1",
        "https://u:p@example.com/v1",
        "https://example.com/v1?key=secret",
        "https://example.com/v1#secret",
    ] {
        assert!(validate_endpoint(bad, true).is_err());
    }
    assert!(validate_endpoint("https://example.com/v1", false).is_err());
    assert!(validate_endpoint("http://127.0.0.1:1234/v1", false).is_ok());
}
use agent_dock_memory::{
    http_model::HttpModelClient,
    model::{ModelClient, ModelError, ModelRequest},
    model_settings::{CredentialStore, ModelSettings, SettingsError, SettingsRepository},
    organizer::{TranscriptRole, VerifiedTranscriptEvent},
};
use std::{
    collections::BTreeMap,
    io::{Read, Write},
    sync::Mutex,
};
fn settings(endpoint: String) -> ModelSettings {
    ModelSettings {
        endpoint,
        model: "mock".into(),
        allow_cloud: false,
        credential_target: None,
    }
}
fn request() -> ModelRequest {
    ModelRequest {
        workspace: "project".into(),
        context: vec![],
        sources: vec![VerifiedTranscriptEvent {
            message_id: "m1".into(),
            role: TranscriptRole::User,
            text: "Prefer Rust".into(),
            quoted_or_pasted: false,
            verified_personal_preference: false,
        }],
    }
}
// 使用服务捕获票据提供取消信号；不触碰用户存储。
fn cancellation() -> agent_dock_memory::model::Cancellation {
    agent_dock_memory::model::Cancellation::default()
}
fn mock(status: u16, body: String) -> String {
    let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let endpoint = format!("http://{}/v1", listener.local_addr().unwrap());
    std::thread::spawn(move || {
        let (mut stream, _) = listener.accept().unwrap();
        let mut b = [0; 16384];
        let _ = stream.read(&mut b);
        write!(
            stream,
            "HTTP/1.1 {} mock\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
            status,
            body.len(),
            body
        )
        .unwrap();
    });
    endpoint
}
#[test]
fn status_and_strict_response() {
    for (status, body, retry) in [
        (429, "secret", true),
        (500, "secret", true),
        (401, "secret", false),
        (200, "{}", false),
    ] {
        let c = HttpModelClient::new(settings(mock(status, body.into())), None).unwrap();
        let e = c.extract(&request(), &cancellation()).unwrap_err();
        assert!(if retry {
            matches!(e, ModelError::Retryable)
        } else {
            matches!(e, ModelError::Permanent)
        });
    }
}
#[test]
fn bounded_body() {
    let c = HttpModelClient::new(settings(mock(200, "a".repeat(1024 * 1024 + 1))), None).unwrap();
    assert!(matches!(
        c.extract(&request(), &cancellation()),
        Err(ModelError::Permanent)
    ));
}
#[test]
fn valid_candidate_and_forged_actor() {
    for extra in ["", ",\"actor\":\"User\""] {
        let dto = format!(
            "[{{\"personal\":false,\"name\":\"notes/rust.md\",\"content\":\"Rust\",\"expected_version\":0,\"evidence\":[\"m1\"]{extra}}}]"
        );
        let body = serde_json::json!({"choices":[{"message":{"content":dto}}]}).to_string();
        let c = HttpModelClient::new(settings(mock(200, body)), None).unwrap();
        assert_eq!(
            c.extract(&request(), &cancellation()).is_ok(),
            extra.is_empty()
        );
    }
}
#[derive(Default)]
struct Store(Mutex<BTreeMap<String, String>>);
impl CredentialStore for Store {
    fn read(&self, t: &str) -> Result<Option<String>, SettingsError> {
        Ok(self.0.lock().unwrap().get(t).cloned())
    }
    fn write(&self, t: &str, k: &str) -> Result<(), SettingsError> {
        if k == "fail" {
            return Err(SettingsError);
        }
        self.0.lock().unwrap().insert(t.into(), k.into());
        Ok(())
    }
    fn delete(&self, t: &str) -> Result<(), SettingsError> {
        self.0.lock().unwrap().remove(t);
        Ok(())
    }
}
#[test]
fn credential_failure_preserves_settings() {
    let d = tempfile::tempdir().unwrap();
    let path = d.path().join("model.json");
    let mut r = SettingsRepository::new(path.clone(), Store::default()).unwrap();
    r.update(
        settings("http://127.0.0.1/v1".into()),
        Some("original-secret"),
    )
    .unwrap();
    let before = std::fs::read(&path).unwrap();
    assert!(
        r.update(settings("http://127.0.0.1/v2".into()), Some("fail"))
            .is_err()
    );
    assert_eq!(before, std::fs::read(&path).unwrap());
    assert!(r.state().unwrap().unwrap().has_key);
    assert!(
        !String::from_utf8(before)
            .unwrap()
            .contains("original-secret")
    );
}
#[cfg(windows)]
#[test]
fn windows_credential_owned_roundtrip() {
    use agent_dock_memory::model_settings::WindowsCredentials;
    let d = tempfile::tempdir().unwrap();
    let target = format!(
        "AgentDock.Memory.Test/{}",
        d.path().file_name().unwrap().to_string_lossy()
    );
    let store = WindowsCredentials;
    struct Cleanup(String);
    impl Drop for Cleanup {
        fn drop(&mut self) {
            let _ = WindowsCredentials.delete(&self.0);
        }
    }
    let _cleanup = Cleanup(target.clone());
    store.write(&target, "test-only-not-user-key").unwrap();
    assert_eq!(
        store.read(&target).unwrap().as_deref(),
        Some("test-only-not-user-key")
    );
    store.delete(&target).unwrap();
    assert!(store.read(&target).unwrap().is_none());
}
#[test]
fn json_failure_removes_only_new_credential() {
    use std::sync::Arc;
    struct Sabotage {
        keys: Arc<Mutex<BTreeMap<String, String>>>,
        path: std::path::PathBuf,
    }
    impl CredentialStore for Sabotage {
        fn read(&self, t: &str) -> Result<Option<String>, SettingsError> {
            Ok(self.keys.lock().unwrap().get(t).cloned())
        }
        fn write(&self, t: &str, k: &str) -> Result<(), SettingsError> {
            self.keys.lock().unwrap().insert(t.into(), k.into());
            std::fs::create_dir(&self.path).unwrap();
            Ok(())
        }
        fn delete(&self, t: &str) -> Result<(), SettingsError> {
            self.keys.lock().unwrap().remove(t);
            Ok(())
        }
    }
    let d = tempfile::tempdir().unwrap();
    let path = d.path().join("model.json");
    let keys = Arc::new(Mutex::new(BTreeMap::new()));
    keys.lock()
        .unwrap()
        .insert("unrelated-owned-test-key".into(), "keep".into());
    let mut r = SettingsRepository::new(
        path.clone(),
        Sabotage {
            keys: keys.clone(),
            path,
        },
    )
    .unwrap();
    assert!(
        r.update(
            settings("http://127.0.0.1/v1".into()),
            Some("new-test-secret")
        )
        .is_err()
    );
    assert_eq!(keys.lock().unwrap().len(), 1);
    assert_eq!(keys.lock().unwrap()["unrelated-owned-test-key"], "keep");
}
#[test]
fn oversized_input_never_connects() {
    use agent_dock_memory::{model::ModelContext, scope::Scope};
    let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    listener.set_nonblocking(true).unwrap();
    let c = HttpModelClient::new(
        settings(format!("http://{}/v1", listener.local_addr().unwrap())),
        None,
    )
    .unwrap();
    let mut large_source = request();
    large_source.sources[0].text = "x".repeat(20000);
    let mut large_context = request();
    large_context.context = vec![ModelContext {
        scope: Scope::Project("project".into()),
        name: "notes/large.md".into(),
        content: "x".repeat(20000),
        version: 1,
        manual: true,
    }];
    let mut many_context = request();
    many_context.context = (0..200)
        .map(|i| ModelContext {
            scope: Scope::Project("project".into()),
            name: format!("notes/{i}.md"),
            content: "small".into(),
            version: 1,
            manual: false,
        })
        .collect();
    for input in [large_source, large_context, many_context] {
        assert!(matches!(
            c.extract(&input, &cancellation()),
            Err(ModelError::Permanent)
        ));
    }
    assert!(matches!(listener.accept(),Err(e) if e.kind()==std::io::ErrorKind::WouldBlock));
}
#[test]
fn legitimate_request_has_expected_path_auth_and_schema() {
    use agent_dock_memory::{model::ModelContext, scope::Scope};
    let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let endpoint = format!("http://{}/v1", listener.local_addr().unwrap());
    let server = std::thread::spawn(move || {
        let (mut stream, _) = listener.accept().unwrap();
        stream
            .set_read_timeout(Some(std::time::Duration::from_secs(2)))
            .unwrap();
        let mut bytes = Vec::new();
        let mut b = [0; 4096];
        let boundary = loop {
            let n = stream.read(&mut b).unwrap();
            assert!(n > 0);
            bytes.extend_from_slice(&b[..n]);
            if let Some(pos) = bytes.windows(4).position(|w| w == b"\r\n\r\n") {
                break pos + 4;
            }
        };
        let header = String::from_utf8(bytes[..boundary].to_vec())
            .unwrap()
            .to_lowercase();
        assert!(header.starts_with("post /v1/chat/completions http/1.1"));
        assert!(header.contains("authorization: bearer fake-test-key"));
        assert!(header.contains("content-type: application/json"));
        let length: usize = header
            .lines()
            .find_map(|line| line.strip_prefix("content-length: "))
            .unwrap()
            .trim()
            .parse()
            .unwrap();
        while bytes.len() - boundary < length {
            let n = stream.read(&mut b).unwrap();
            assert!(n > 0);
            bytes.extend_from_slice(&b[..n]);
        }
        let payload: serde_json::Value = serde_json::from_slice(&bytes[boundary..]).unwrap();
        assert_eq!(payload["model"], "mock");
        assert_eq!(payload["max_completion_tokens"], 2048);
        assert_eq!(payload["messages"][0]["role"], "system");
        assert_eq!(payload["messages"][1]["role"], "user");
        let input: serde_json::Value =
            serde_json::from_str(payload["messages"][1]["content"].as_str().unwrap()).unwrap();
        assert_eq!(input["sources"].as_array().unwrap().len(), 1);
        assert_eq!(input["sources"][0]["id"], "m1");
        assert_eq!(input["context"][0]["version"], 3);
        assert_eq!(input["context"][0]["manual"], true);
        assert_eq!(input["context"][0]["content"], "protected note");
        let body = serde_json::json!({"choices":[{"message":{"content":"[]"}}]}).to_string();
        write!(
            stream,
            "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
            body.len(),
            body
        )
        .unwrap();
    });
    let mut input = request();
    input.context = vec![ModelContext {
        scope: Scope::Project("project".into()),
        name: "notes/existing.md".into(),
        content: "protected note".into(),
        version: 3,
        manual: true,
    }];
    let mut excluded = input.sources[0].clone();
    excluded.message_id = "quoted".into();
    excluded.quoted_or_pasted = true;
    input.sources.push(excluded);
    let c = HttpModelClient::new(settings(endpoint), Some("fake-test-key".into())).unwrap();
    assert!(c.extract(&input, &cancellation()).unwrap().is_empty());
    server.join().unwrap();
}

#[test]
fn observed_cleanup_failure_survives_later_success_and_state_reads() {
    struct FailOnce {
        keys: Mutex<BTreeMap<String, String>>,
        failed: std::sync::atomic::AtomicBool,
    }
    impl CredentialStore for FailOnce {
        fn read(&self, t: &str) -> Result<Option<String>, SettingsError> {
            Ok(self.keys.lock().unwrap().get(t).cloned())
        }
        fn write(&self, t: &str, k: &str) -> Result<(), SettingsError> {
            self.keys.lock().unwrap().insert(t.into(), k.into());
            Ok(())
        }
        fn delete(&self, t: &str) -> Result<(), SettingsError> {
            if !self.failed.swap(true, std::sync::atomic::Ordering::SeqCst) {
                return Err(SettingsError);
            }
            self.keys.lock().unwrap().remove(t);
            Ok(())
        }
    }
    let root = tempfile::tempdir().unwrap();
    let mut repo = SettingsRepository::new(
        root.path().join("model.json"),
        FailOnce {
            keys: Mutex::default(),
            failed: std::sync::atomic::AtomicBool::new(false),
        },
    )
    .unwrap();
    let local = || settings("http://127.0.0.1:1/v1".into());
    repo.update(local(), Some("a")).unwrap();
    assert!(repo.update(local(), Some("b")).unwrap().cleanup_pending);
    assert!(repo.update(local(), Some("c")).unwrap().cleanup_pending);
    assert!(repo.state().unwrap().unwrap().cleanup_pending);
}

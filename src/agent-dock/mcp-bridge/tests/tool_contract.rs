use agent_dock_mcp::{Backend, Bridge, MAX, parse, run, tool};
use serde_json::{Value, json};

#[test]
fn escaped_backend_result_is_bounded_and_keeps_session_alive() {
    struct Large {
        rejected: bool,
    }
    impl Backend for Large {
        fn call(&mut self, _: &str, _: Value) -> Result<Value, &'static str> {
            let text = "\\".repeat(300_000);
            let value = if self.rejected {
                json!({"id":1,"error":{"code":"OverBudget","details":{"draft":text}}})
            } else {
                json!({"id":1,"result":{"content":text,"version":2}})
            };
            assert!(serde_json::to_vec(&value).unwrap().len() < MAX);
            Ok(value)
        }
    }
    for rejected in [false, true] {
        let input = concat!(
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},\"clientInfo\":{\"name\":\"fixture\",\"version\":\"1\"}}}\n",
            "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n",
            "{\"jsonrpc\":\"2.0\",\"id\":\"large-result\",\"method\":\"tools/call\",\"params\":{\"name\":\"memory_write\",\"arguments\":{\"scope\":\"project\",\"name\":\"notes.md\",\"content\":\"draft\",\"expected\":1}}}\n",
            "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"ping\"}\n"
        );
        let mut output = Vec::new();
        run(
            std::io::Cursor::new(input),
            &mut output,
            &mut Large { rejected },
        )
        .unwrap();
        let lines = output
            .split(|b| *b == b'\n')
            .filter(|s| !s.is_empty())
            .collect::<Vec<_>>();
        assert_eq!(lines.len(), 3);
        assert!(lines.iter().all(|s| s.len() <= MAX));
        let reply = parse(lines[1]).unwrap();
        assert_eq!(reply["id"], "large-result");
        assert_eq!(reply["result"]["isError"], true);
        let text = reply["result"]["content"][0]["text"].as_str().unwrap();
        assert!(text.contains(if rejected {
            "BackendRejectedResponseTooLarge"
        } else {
            "BackendCompletedResponseTooLarge"
        }));
        assert_eq!(parse(lines[2]).unwrap()["id"], 3);
    }
}
struct Fake {
    calls: usize,
}
impl Backend for Fake {
    fn call(&mut self, _: &str, _: Value) -> Result<Value, &'static str> {
        self.calls += 1;
        Ok(json!({"id":1,"error":{"code":"Disabled","details":null}}))
    }
}
fn ready() -> (Bridge, Fake) {
    let mut b = Bridge::default();
    let mut f = Fake { calls: 0 };
    let v=b.dispatch(br#"{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"fixture","version":"1"}}}"#,&mut f).unwrap();
    assert_eq!(v["result"]["protocolVersion"], "2025-06-18");
    assert!(
        b.dispatch(
            br#"{"jsonrpc":"2.0","method":"notifications/initialized"}"#,
            &mut f
        )
        .is_none()
    );
    (b, f)
}
#[test]
fn fields_and_permissions() {
    for field in ["workspace_id", "actor", "session", "context", "source"] {
        let mut a = json!({"scope":"project","name":"a.md"});
        a[field] = json!("other");
        assert!(tool(&json!({"name":"memory_read","arguments":a})).is_err());
    }
    for name in ["/a.md", "../a.md", "C:/a.md", "a\\b.md", "a/../b.md"] {
        assert!(
            tool(&json!({"name":"memory_read","arguments":{"scope":"project","name":name}}))
                .is_err()
        );
    }
    for expected in [json!(-1), json!(1.2), json!("1")] {
        assert!(tool(&json!({"name":"memory_delete","arguments":{"scope":"personal","name":"a.md","expected":expected}})).is_err());
    }
    assert!(tool(&json!({"name":"memory_set_enabled","arguments":{}})).is_err());
}
#[test]
fn disabled_and_notification() {
    let (mut b, mut f) = ready();
    let request = json!({"jsonrpc":"2.0","id":"same","method":"tools/call","params":{"name":"memory_list","arguments":{}}});
    let r = b
        .dispatch(&serde_json::to_vec(&request).unwrap(), &mut f)
        .unwrap();
    assert_eq!(r["id"], "same");
    assert_eq!(r["result"]["isError"], true);
    assert!(
        r["result"]["content"][0]["text"]
            .as_str()
            .unwrap()
            .contains("Disabled")
    );
    assert!(
        b.dispatch(
            br#"{"jsonrpc":"2.0","method":"tools/call","params":{"name":"memory_list"}}"#,
            &mut f
        )
        .is_none()
    );
    assert_eq!(f.calls, 1);
}
#[test]
fn malformed_duplicate_utf8() {
    for data in [
        b"{".as_slice(),
        b"{\"x\":1,\"x\":2}",
        b"{\"x\":{\"a\":1,\"a\":2}}",
        &[255],
    ] {
        assert!(parse(data).is_err());
    }
    let (mut b, mut f) = ready();
    assert_eq!(b.dispatch(b"{", &mut f).unwrap()["error"]["code"], -32700);
    assert_eq!(b.dispatch(b"[]", &mut f).unwrap()["error"]["code"], -32600);
}
#[test]
fn bounded_stdio_and_eof() {
    let mut f = Fake { calls: 0 };
    let mut out = Vec::new();
    run(std::io::Cursor::new(b"{\"jsonrpc\":\"2.0\",\"method\":\"ping\"}\n{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"ping\"}\n"),&mut out,&mut f).unwrap();
    let text = String::from_utf8(out).unwrap();
    assert_eq!(text.lines().count(), 1);
    assert_eq!(parse(text.as_bytes()).unwrap()["id"], 7);
    assert!(
        run(
            std::io::Cursor::new(vec![b'x'; MAX + 2]),
            Vec::new(),
            &mut f
        )
        .is_err()
    );
}
#[test]
fn real_child_stdout_and_exit() {
    use std::io::Write;
    use std::process::{Command, Stdio};
    let mut child = Command::new(env!("CARGO_BIN_EXE_agent-dock-mcp"))
        .args([
            "--pipe",
            "absent-fixture",
            "--host-pid",
            &std::process::id().to_string(),
        ])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .unwrap();
    child
        .stdin
        .take()
        .unwrap()
        .write_all(b"{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"ping\"}\n")
        .unwrap();
    let output = child.wait_with_output().unwrap();
    assert!(output.status.success());
    assert!(output.stderr.is_empty());
    assert_eq!(parse(&output.stdout).unwrap()["id"], 9);
}

// 真实 SDK 帧的合成 ID 副本；元数据永不作为宿主绑定权限。
#[test]
fn codex_metadata_is_discarded_before_backend_call() {
    #[derive(Default)]
    struct Recording(Vec<(String, Value)>);
    impl Backend for Recording {
        fn call(&mut self, method: &str, params: Value) -> Result<Value, &'static str> {
            self.0.push((method.to_owned(), params));
            Ok(json!({"id":1,"result":{"content":"fixture"}}))
        }
    }
    let (mut bridge, _) = ready();
    let mut backend = Recording::default();
    let metadata = json!({"callId":"synthetic-call","x-codex-turn-metadata":{"session_id":"synthetic-session","thread_id":"synthetic-thread","model":"synthetic-local","turn_id":"synthetic-turn","thread_source":"user","sandbox":"none","sandbox_mode":"read-only"},"threadId":"synthetic-thread","sessionId":"synthetic-session","windowId":"synthetic-window","itemId":"synthetic-item","progressToken":1,"actor":"User","workspace_id":"other-workspace","source":{"verified":true}});
    for (name, method, args) in [
        ("memory_list", "memory.list", json!({})),
        (
            "memory_read",
            "memory.read",
            json!({"scope":"project","name":"lesson.md"}),
        ),
        (
            "memory_write",
            "memory.write",
            json!({"scope":"project","name":"adr/0001-fixture.md","expected":0,"content":"fixture"}),
        ),
        (
            "memory_delete",
            "memory.delete",
            json!({"scope":"personal","name":"fixture.md","expected":1}),
        ),
    ] {
        let request = json!({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"_meta":metadata,"name":name,"arguments":args}});
        let response = bridge
            .dispatch(&serde_json::to_vec(&request).unwrap(), &mut backend)
            .unwrap();
        assert!(response.get("error").is_none(), "{response}");
        assert_eq!(backend.0.last(), Some(&(method.to_owned(), args.clone())));
        assert_eq!(
            tool(&request["params"]),
            tool(&json!({"name":name,"arguments":args}))
        );
    }
    assert_eq!(backend.0.len(), 4);
}

#[test]
fn malformed_metadata_and_argument_identity_remain_invalid() {
    let (mut bridge, mut backend) = ready();
    for metadata in [json!(null), json!(true), json!(1), json!("meta"), json!([])] {
        let request = json!({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"_meta":metadata,"name":"memory_read","arguments":{"scope":"project","name":"lesson.md"}}});
        let response = bridge
            .dispatch(&serde_json::to_vec(&request).unwrap(), &mut backend)
            .unwrap();
        assert_eq!(response["error"]["code"], -32602);
    }
    for field in ["workspace_id", "actor", "session", "source", "_meta"] {
        let mut arguments = json!({"scope":"project","name":"lesson.md"});
        arguments[field] = json!("forged");
        assert_eq!(
            tool(&json!({"_meta":{},"name":"memory_read","arguments":arguments})),
            Err(-32602)
        );
    }
    assert_eq!(backend.calls, 0);
    assert!(parse(br#"{"_meta":{"actor":"User","actor":"Agent"}}"#).is_err());
    assert_eq!(
        tool(
            &json!({"_meta":{},"name":"memory_read","arguments":{"scope":"project","name":"lesson.md"},"actor":"User"})
        ),
        Err(-32602)
    );
}

#[test]
fn source_session_id_is_injected_for_review_and_schedule_tools() {
    struct Capture {
        calls: Vec<(String, Value)>,
    }
    impl Backend for Capture {
        fn source_session_id(&self) -> Option<&str> {
            Some("{66523131-D22A-48E3-B00F-F56090C11AAE}")
        }
        fn call(&mut self, method: &str, params: Value) -> Result<Value, &'static str> {
            self.calls.push((method.to_string(), params));
            Ok(json!({"id":1,"result":{"ok":true}}))
        }
    }
    let mut bridge = Bridge::default();
    let mut backend = Capture { calls: Vec::new() };
    bridge.dispatch(
        br#"{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"test","version":"1"}}}"#,
        &mut backend,
    );
    bridge.dispatch(
        br#"{"jsonrpc":"2.0","method":"notifications/initialized","params":{}}"#,
        &mut backend,
    );

    let send_msg = json!({
        "jsonrpc":"2.0","id":2,"method":"tools/call",
        "params":{"name":"send_bot_message","arguments":{"message":"hi"}}
    });
    let r1 = bridge
        .dispatch(&serde_json::to_vec(&send_msg).unwrap(), &mut backend)
        .unwrap();
    assert_eq!(r1["result"]["isError"], json!(false));

    let create_sched = json!({
        "jsonrpc":"2.0","id":3,"method":"tools/call",
        "params":{"name":"create_scheduled_task","arguments":{"prompt":"check","schedule_type":"cron","preset":"daily","time":"09:00"}}
    });
    let r2 = bridge
        .dispatch(&serde_json::to_vec(&create_sched).unwrap(), &mut backend)
        .unwrap();
    assert_eq!(r2["result"]["isError"], json!(false));

    assert_eq!(backend.calls.len(), 2);
    assert_eq!(backend.calls[0].0, "review.send_message");
    assert_eq!(
        backend.calls[0].1["source_session_id"],
        json!("{66523131-D22A-48E3-B00F-F56090C11AAE}")
    );
    assert_eq!(backend.calls[1].0, "schedule.create");
    assert_eq!(
        backend.calls[1].1["source_session_id"],
        json!("{66523131-D22A-48E3-B00F-F56090C11AAE}")
    );
}

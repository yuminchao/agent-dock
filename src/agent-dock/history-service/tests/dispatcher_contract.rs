use agent_dock_history::dispatcher::Dispatcher;
use serde_json::{Value, json};
use std::time::Duration;

fn call(d: &mut Dispatcher, method: &str, params: Value) -> Value {
    d.dispatch_bytes(
        &serde_json::to_vec(&json!({"request_id":"req", "method":method,"params":params})).unwrap(),
    )
}
fn register(d: &mut Dispatcher) {
    assert_eq!(
        call(
            d,
            "register",
            json!({"workspace_id":"w","workspace_name":"项目","client_id":"c","agent_kind":"codex","session_id":"s","session_name":"会话","native_session_id":"n"})
        )["result"]["registered"],
        true
    );
}
fn event() -> Value {
    json!({"event_id":"e","workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n","message_id":"m","role":"assistant","revision":1,"operation":"snapshot","text":"连接超时","content_blocks":[],"occurred_at_ms":100,"is_final":false,"quoted_or_pasted":false})
}
#[test]
fn serialized_requests_use_real_store_and_receipts() {
    let dir = tempfile::tempdir().unwrap();
    let mut d = Dispatcher::open(dir.path(), Duration::from_secs(5)).unwrap();
    register(&mut d);
    let mut saved_ref = Value::Null;
    for outcome in ["Saved", "Duplicate"] {
        let response = call(&mut d, "ingest", json!({"event":event()}));
        assert_eq!(response["request_id"], "req");
        assert_eq!(response["result"]["outcome"], outcome);
        let reference = response["result"]["source_ref"].clone();
        assert!(reference["message_row_id"].as_i64().unwrap() > 0);
        assert_eq!(reference["session_id"], "s");
        assert_eq!(reference["pane_id"], "p");
        if saved_ref.is_null() {
            saved_ref = reference;
        } else {
            assert_eq!(saved_ref, reference);
        }
    }
    let hits = call(
        &mut d,
        "search",
        json!({"query":"超时","offset":0,"limit":10}),
    );
    assert_eq!(hits["result"]["hits"].as_array().unwrap().len(), 1);
    let id = hits["result"]["hits"][0]["message_row_id"].clone();
    assert_eq!(id, saved_ref["message_row_id"]);
    assert_eq!(
        call(
            &mut d,
            "context",
            json!({"message_row_id":id,"before":1,"after":1})
        )["result"]["messages"][0]["text"],
        "连接超时"
    );
    assert_eq!(
        call(&mut d, "set_recording", json!({"enabled":false}))["result"]["enabled"],
        false
    );
    assert_eq!(
        call(&mut d, "status", json!({}))["result"]["enabled"],
        false
    );
    assert_eq!(
        call(&mut d, "ingest", json!({"event":event()}))["error"]["code"],
        "Disabled"
    );
    assert_eq!(
        call(&mut d, "messages", json!({"session_id":"s"}))["result"]["messages"]
            .as_array()
            .unwrap()
            .len(),
        1
    );
    assert_eq!(
        call(&mut d, "delete_session", json!({"session_id":"s"}))["result"]["deleted"],
        true
    );
    call(&mut d, "set_recording", json!({"enabled":true}));
    assert_eq!(
        call(&mut d, "ingest", json!({"event":event()}))["error"]["code"],
        "Stale"
    );
    assert_eq!(
        call(&mut d, "messages", json!({"session_id":"s"}))["result"]["messages"],
        json!([])
    );
}
#[test]
fn session_listing_and_bad_codec_preserve_id_without_echoing_input() {
    let dir = tempfile::tempdir().unwrap();
    let mut d = Dispatcher::open(dir.path(), Duration::from_secs(5)).unwrap();
    assert_eq!(
        call(&mut d, "list_sessions", json!({}))["result"]["sessions"],
        json!([])
    );
    register(&mut d);
    let listed = call(
        &mut d,
        "list_sessions",
        json!({"workspace_id":"w","client_id":"c","offset":0,"limit":1}),
    );
    assert_eq!(listed["result"]["sessions"][0]["id"], "s");
    assert_eq!(listed["result"]["sessions"][0]["message_count"], 0);
    assert_eq!(
        call(&mut d, "list_sessions", json!({"limit":0}))["error"]["code"],
        "InvalidParams"
    );
    assert_eq!(
        call(&mut d, "list_sessions", json!({"limit":101}))["error"]["code"],
        "InvalidParams"
    );
    assert_eq!(
        call(&mut d, "list_sessions", json!({"limit":null}))["error"]["code"],
        "InvalidParams"
    );
    let bad = call(&mut d, "secret-body", json!({"sql":"private-path"}));
    assert_eq!(bad["request_id"], "req");
    assert_eq!(bad["error"]["code"], "InvalidParams");
    assert!(!bad.to_string().contains("secret-body"));
    assert_eq!(d.dispatch_bytes(b"invalid")["request_id"], Value::Null);
}

#[test]
fn timed_out_commit_is_unknown_and_delete_fences_queued_capture() {
    use std::sync::mpsc;
    let dir = tempfile::tempdir().unwrap();
    let (release_tx, release_rx) = mpsc::channel();
    let mut first = true;
    let mut d =
        Dispatcher::open_with_test_gate(dir.path(), Duration::from_millis(200), move || {
            if first {
                first = false;
                release_rx.recv().unwrap();
            }
        })
        .unwrap();
    register(&mut d);
    let response = call(&mut d, "ingest", json!({"event":event()}));
    assert_eq!(response["error"]["code"], "Timeout");
    assert!(
        response["error"]["message"]
            .as_str()
            .unwrap()
            .contains("结果未知")
    );
    call(&mut d, "delete_session", json!({"session_id":"s"}));
    release_tx.send(()).unwrap();
    // 后续收据保证先前排队请求已处理；旧代数事件不会恢复正文。
    let mut fresh = event();
    fresh["event_id"] = json!("e2");
    fresh["message_id"] = json!("m2");
    let result = call(&mut d, "ingest", json!({"event":fresh}));
    assert_eq!(result["result"]["outcome"], "Saved");
    assert_eq!(
        call(&mut d, "messages", json!({"session_id":"s"}))["result"]["messages"]
            .as_array()
            .unwrap()
            .len(),
        1
    );
}

#[test]
fn unknown_commit_can_save_and_retry_is_duplicate() {
    use std::sync::mpsc;
    let dir = tempfile::tempdir().unwrap();
    let (release_tx, release_rx) = mpsc::channel();
    let mut first = true;
    let mut d =
        Dispatcher::open_with_test_gate(dir.path(), Duration::from_millis(200), move || {
            if first {
                first = false;
                release_rx.recv().unwrap();
            }
        })
        .unwrap();
    register(&mut d);
    assert_eq!(
        call(&mut d, "ingest", json!({"event":event()}))["error"]["code"],
        "Timeout"
    );
    release_tx.send(()).unwrap();
    assert_eq!(
        call(&mut d, "ingest", json!({"event":event()}))["result"]["outcome"],
        "Duplicate"
    );
    let changed = call(
        &mut d,
        "register",
        json!({"workspace_id":"other","workspace_name":"其他","client_id":"c","agent_kind":"codex","session_id":"s","session_name":"会话","native_session_id":"n"}),
    );
    assert_eq!(changed["error"]["code"], "InvalidParams");
}

#[test]
fn oversized_valid_query_has_actionable_error_and_preserves_history() {
    let dir = tempfile::tempdir().unwrap();
    let mut d = Dispatcher::open(dir.path(), Duration::from_secs(5)).unwrap();
    register(&mut d);
    for index in 0..20 {
        let mut e = event();
        e["event_id"] = json!(format!("e{index}"));
        e["message_id"] = json!(format!("m{index}"));
        e["text"] = json!("x".repeat(60_000));
        assert_eq!(
            call(&mut d, "ingest", json!({"event":e}))["result"]["outcome"],
            "Saved"
        );
    }
    let response = call(&mut d, "messages", json!({"session_id":"s"}));
    assert_eq!(
        response["error"]["message"],
        "响应超限，请分页或缩小查询范围"
    );
    assert_eq!(
        call(&mut d, "search", json!({"query":"","offset":0,"limit":100}))["result"]["hits"]
            .as_array()
            .unwrap()
            .len(),
        20
    );
}

#[test]
fn saved_source_ref_keeps_same_native_message_separate_per_pane_and_blocks_deleted_replay() {
    let dir = tempfile::tempdir().unwrap();
    let mut d = Dispatcher::open(dir.path(), Duration::from_secs(5)).unwrap();
    register(&mut d);
    let first = event();
    let mut second = first.clone();
    second["pane_id"] = json!("other-pane");
    // 原生事件及消息 ID 相同，必须按真实 schema 的完整来源键区分。
    let one = call(&mut d, "ingest", json!({"event":first}));
    let two = call(&mut d, "ingest", json!({"event":second}));
    let a = &one["result"]["source_ref"];
    let b = &two["result"]["source_ref"];
    assert!(a["message_row_id"].as_i64().unwrap() > 0);
    assert!(b["message_row_id"].as_i64().unwrap() > 0);
    assert_ne!(a["message_row_id"], b["message_row_id"]);
    assert_eq!(a["message_id"], b["message_id"]);
    for reference in [a, b] {
        let located = call(
            &mut d,
            "context",
            json!({"message_row_id":reference["message_row_id"],"before":0,"after":0}),
        );
        assert_eq!(
            located["result"]["messages"][0]["pane_id"],
            reference["pane_id"]
        );
    }
    assert_eq!(
        call(&mut d, "delete_session", json!({"session_id":"s"}))["result"]["deleted"],
        true
    );
    for replay in [first, second] {
        let rejected = call(&mut d, "ingest", json!({"event":replay}));
        assert_eq!(rejected["error"]["code"], "Stale");
        assert!(rejected.get("result").is_none());
    }
    let mut new_message = event();
    new_message["message_id"] = json!("new-message");
    new_message["event_id"] = json!("new-event");
    let next = call(&mut d, "ingest", json!({"event":new_message}));
    assert_eq!(next["result"]["outcome"], "Saved");
    assert_ne!(
        next["result"]["source_ref"]["message_row_id"],
        a["message_row_id"]
    );
    assert_ne!(
        next["result"]["source_ref"]["message_row_id"],
        b["message_row_id"]
    );
}

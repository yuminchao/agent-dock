use agent_dock_history::dispatcher::Dispatcher;
use serde_json::{Value, json};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

fn now() -> i64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_millis() as i64
}
fn call(d: &mut Dispatcher, method: &str, params: Value) -> Value {
    d.dispatch_bytes(
        &serde_json::to_vec(&json!({"request_id":"req","method":method,"params":params})).unwrap(),
    )
}
fn registration() -> Value {
    json!({"workspace_id":"w","workspace_name":"Human workspace","client_id":"c","agent_kind":"claude-code","session_id":"s","session_name":"Human session","native_session_id":"n"})
}
fn event(id: &str, time: i64) -> Value {
    json!({"event_id":id,"workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n","message_id":id,"role":"user","revision":1,"operation":"snapshot","text":"synthetic","content_blocks":[],"occurred_at_ms":time,"is_final":true,"quoted_or_pasted":true})
}
fn ticket(d: &mut Dispatcher) -> String {
    call(d,"capture_session",json!({"workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n"}))["result"]["ticket"].as_str().unwrap().to_owned()
}

/// 来源确保登记不能覆盖 UI 名称，真正 register 仍能显式改名。
/// Args: 无。Returns: 实际数据库断言。Raises: 测试断言失败。
#[test]
fn source_ensure_keeps_human_names() {
    let dir = tempfile::tempdir().unwrap();
    let mut d = Dispatcher::open(dir.path(), Duration::from_secs(2)).unwrap();
    call(&mut d, "register", registration());
    let mut source = registration();
    source["workspace_name"] = json!("w");
    source["session_name"] = json!("s");
    assert_eq!(
        call(&mut d, "ensure_registered", source)["result"]["registered"],
        true
    );
    let listed = call(&mut d, "list_sessions", json!({}));
    assert_eq!(
        listed["result"]["sessions"][0]["workspace_name"],
        "Human workspace"
    );
    assert_eq!(
        listed["result"]["sessions"][0]["session_name"],
        "Human session"
    );
    let mut renamed = registration();
    renamed["session_name"] = json!("New human name");
    call(&mut d, "register", renamed);
    assert_eq!(
        call(&mut d, "list_sessions", json!({}))["result"]["sessions"][0]["session_name"],
        "New human name"
    );
}

/// 同一读取批次在删除前取得票据，后一条不能取得新世代而复活。
/// Args: 无。Returns: 真队列及 SQLite 断言。Raises: 测试断言失败。
#[test]
fn batch_ticket_cannot_refresh_after_delete_or_cross_scope() {
    let dir = tempfile::tempdir().unwrap();
    let mut d = Dispatcher::open(dir.path(), Duration::from_secs(2)).unwrap();
    call(&mut d, "register", registration());
    let token = ticket(&mut d);
    let time = now();
    let saved = call(
        &mut d,
        "ingest_captured",
        json!({"ticket":token,"event":event("one",time)}),
    );
    assert_eq!(saved["result"]["outcome"], "Saved");
    assert!(
        saved["result"]["source_ref"]["message_row_id"]
            .as_i64()
            .unwrap()
            > 0
    );
    let mut other = event("other", time);
    other["pane_id"] = json!("other-pane");
    assert_eq!(
        call(
            &mut d,
            "ingest_captured",
            json!({"ticket":token,"event":other})
        )["error"]["code"],
        "InvalidParams"
    );
    call(&mut d, "delete_session", json!({"session_id":"s"}));
    let stale = call(
        &mut d,
        "ingest_captured",
        json!({"ticket":token,"event":event("two",time)}),
    );
    assert_eq!(stale["error"]["code"], "Stale");
    assert!(stale.get("result").is_none());
    assert_eq!(
        call(&mut d, "messages", json!({"session_id":"s"}))["result"]["messages"],
        json!([])
    );
    assert_eq!(
        call(&mut d, "release_capture", json!({"ticket":token}))["result"]["released"],
        true
    );
    assert_eq!(
        call(
            &mut d,
            "ingest_captured",
            json!({"ticket":token,"event":event("two",time)})
        )["error"]["code"],
        "Stale"
    );
}

/// 关闭及重新开启使旧票据失效，新票也不能补录关闭期间迟到的原生时间。
/// Args: 无。Returns: 固定时钟边界断言。Raises: 测试断言失败。
#[test]
fn recording_epoch_and_native_time_cutoff_are_both_checked() {
    let dir = tempfile::tempdir().unwrap();
    let mut d = Dispatcher::open(dir.path(), Duration::from_secs(2)).unwrap();
    call(&mut d, "register", registration());
    let old = ticket(&mut d);
    let old_time = now();
    call(&mut d, "set_recording", json!({"enabled":false}));
    assert_eq!(
        call(
            &mut d,
            "capture_session",
            json!({"workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n"})
        )["error"]["code"],
        "Disabled"
    );
    call(&mut d, "set_recording", json!({"enabled":true}));
    assert_eq!(
        call(
            &mut d,
            "ingest_captured",
            json!({"ticket":old,"event":event("old-ticket",old_time)})
        )["error"]["code"],
        "Stale"
    );
    let fresh = ticket(&mut d);
    assert_eq!(
        call(
            &mut d,
            "ingest_captured",
            json!({"ticket":fresh,"event":event("delayed-native",old_time)})
        )["error"]["code"],
        "Stale"
    );
    assert_eq!(
        call(
            &mut d,
            "ingest_captured",
            json!({"ticket":fresh,"event":event("future",now()+60000)})
        )["error"]["code"],
        "Stale"
    );
    std::thread::sleep(Duration::from_millis(2));
    assert_eq!(
        call(
            &mut d,
            "ingest_captured",
            json!({"ticket":fresh,"event":event("new",now())})
        )["result"]["outcome"],
        "Saved"
    );
    drop(d);
    let mut restarted = Dispatcher::open(dir.path(), Duration::from_secs(2)).unwrap();
    assert_eq!(
        call(
            &mut restarted,
            "ingest_captured",
            json!({"ticket":fresh,"event":event("restart",now())})
        )["error"]["code"],
        "Stale"
    );
}

/// 队列在 capture 与提交之间被挡住时，删除仍在最终事务处拒绝旧批次。
/// Args: 无。Returns: 真实超时/删除/重试断言。Raises: 测试断言失败。
#[test]
fn unknown_commit_retry_keeps_original_ticket() {
    let dir = tempfile::tempdir().unwrap();
    let (release_tx, release_rx) = std::sync::mpsc::channel();
    let mut first = true;
    let mut d = Dispatcher::open_with_test_gate(dir.path(), Duration::from_millis(40), move || {
        if first {
            first = false;
            release_rx.recv().unwrap();
        }
    })
    .unwrap();
    call(&mut d, "register", registration());
    let token = ticket(&mut d);
    let body = event("pending", now());
    assert_eq!(
        call(
            &mut d,
            "ingest_captured",
            json!({"ticket":token,"event":body})
        )["error"]["code"],
        "Timeout"
    );
    call(&mut d, "delete_session", json!({"session_id":"s"}));
    release_tx.send(()).unwrap();
    assert_eq!(
        call(
            &mut d,
            "ingest_captured",
            json!({"ticket":token,"event":body})
        )["error"]["code"],
        "Stale"
    );
    assert_eq!(
        call(&mut d, "messages", json!({"session_id":"s"}))["result"]["messages"],
        json!([])
    );
}

/// 持久化高水位比当前系统时钟更高时，重新开启不能降低旧来源屏障。
/// Args: 无。Returns: 确定性的时钟回拨语义断言。Raises: 测试断言失败。
#[test]
fn reenable_does_not_lower_persisted_cutoff_after_clock_rollback() {
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(
        dir.path().join("history-settings.json"),
        serde_json::to_vec(
            &json!({"enabled":false,"generation":7,"last_enable_cutoff_ms":now()+60000}),
        )
        .unwrap(),
    )
    .unwrap();
    let mut d = Dispatcher::open(dir.path(), Duration::from_secs(2)).unwrap();
    call(&mut d, "register", registration());
    call(&mut d, "set_recording", json!({"enabled":true}));
    let token = ticket(&mut d);
    std::thread::sleep(Duration::from_millis(2));
    assert_eq!(
        call(
            &mut d,
            "ingest_captured",
            json!({"ticket":token,"event":event("rollback",now())})
        )["error"]["code"],
        "Stale"
    );
}

/// 票据容量有界，释放一个槽位即可恢复，不改变旧票据的失效状态。
/// Args: 无。Returns: 真管理入口资源边界断言。Raises: 测试断言失败。
#[test]
fn capture_capacity_is_bounded_and_release_restores_one_slot() {
    let dir = tempfile::tempdir().unwrap();
    let mut d = Dispatcher::open(dir.path(), Duration::from_secs(2)).unwrap();
    call(&mut d, "register", registration());
    let tokens = (0..256)
        .map(|_| ticket(&mut d))
        .collect::<std::collections::HashSet<_>>();
    assert_eq!(tokens.len(), 256);
    assert_eq!(
        call(
            &mut d,
            "capture_session",
            json!({"workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n"})
        )["error"]["code"],
        "Busy"
    );
    let removed = tokens.iter().next().unwrap();
    assert_eq!(
        call(&mut d, "release_capture", json!({"ticket":removed}))["result"]["released"],
        true
    );
    assert!(!tokens.contains(&ticket(&mut d)));
    assert_eq!(
        call(
            &mut d,
            "ingest_captured",
            json!({"ticket":removed,"event":event("released",now())})
        )["error"]["code"],
        "Stale"
    );
}

/// 未知提交确实落库后，原票原消息重试得到 Duplicate 及同一真实主键。
/// Args: 无。Returns: 真实队列/数据库幂等断言。Raises: 测试断言失败。
#[test]
fn captured_unknown_commit_retries_original_ticket_as_duplicate() {
    let dir = tempfile::tempdir().unwrap();
    let (tx, rx) = std::sync::mpsc::channel();
    let mut first = true;
    let mut d = Dispatcher::open_with_test_gate(dir.path(), Duration::from_millis(40), move || {
        if first {
            first = false;
            rx.recv().unwrap();
        }
    })
    .unwrap();
    call(&mut d, "register", registration());
    let token = ticket(&mut d);
    let body = event("same-source", now());
    assert_eq!(
        call(
            &mut d,
            "ingest_captured",
            json!({"ticket":token,"event":body})
        )["error"]["code"],
        "Timeout"
    );
    tx.send(()).unwrap();
    let retried = call(
        &mut d,
        "ingest_captured",
        json!({"ticket":token,"event":body}),
    );
    assert_eq!(retried["result"]["outcome"], "Duplicate");
    let messages = call(&mut d, "messages", json!({"session_id":"s"}));
    assert_eq!(messages["result"]["messages"].as_array().unwrap().len(), 1);
    assert_eq!(
        messages["result"]["messages"][0]["id"],
        retried["result"]["source_ref"]["message_row_id"]
    );
}

/// 即使数据库和世代数相同，旧 Service 实例的 Rust 票据也不能提交到新实例。
/// Args: 无。Returns: 实际 Service 身份断言。Raises: 测试断言失败。
#[test]
fn capture_ticket_is_bound_to_service_instance_not_only_generation_numbers() {
    use agent_dock_history::{History, IngestResult, server::Service};
    let dir = tempfile::tempdir().unwrap();
    let mut history = History::open(&dir.path().join("history.db")).unwrap();
    history
        .register("w", "workspace", "c", "claude-code", "s", "session", "n")
        .unwrap();
    let old = Service::open(dir.path()).unwrap();
    let captured = old
        .capture(
            &history,
            serde_json::from_value(event("old-instance", now())).unwrap(),
        )
        .unwrap();
    drop(old);
    let restarted = Service::open(dir.path()).unwrap();
    assert_eq!(
        restarted.commit(&mut history, captured).unwrap(),
        IngestResult::Stale
    );
    assert!(history.messages("s").unwrap().is_empty());
}

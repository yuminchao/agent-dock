use agent_dock_history::dispatcher::Dispatcher;
use serde_json::{Value, json};
use std::time::Duration;
fn call(d: &mut Dispatcher, method: &str, p: Value) -> Value {
    d.dispatch_bytes(
        &serde_json::to_vec(&json!({"request_id":"r","method":method,"params":p})).unwrap(),
    )
}
fn params() -> Value {
    json!({"workspace_id":"w","workspace_name":"项目","client_id":"c","agent_kind":"codex","session_id":"s","session_name":"友好名称","native_session_id":"n"})
}
#[test]
fn version_snapshot_persists_and_empty_legacy_does_not_erase_or_rebind() {
    let dir = tempfile::tempdir().unwrap();
    let mut d = Dispatcher::open(dir.path(), Duration::from_secs(5)).unwrap();
    let mut p = params();
    p["client_version"] = json!("0.69.0");
    assert_eq!(
        call(&mut d, "register", p.clone())["result"]["registered"],
        true
    );
    let event = json!({"event_id":"e","workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n","message_id":"m","role":"assistant","revision":1,"operation":"snapshot","text":"真实消息","content_blocks":[],"occurred_at_ms":100,"is_final":true,"quoted_or_pasted":false});
    let receipt = call(&mut d, "ingest", json!({"event":event.clone()}));
    assert_eq!(receipt["result"]["outcome"], "Saved");
    p["session_name"] = json!("过期名称");
    p["client_version"] = json!("");
    assert_eq!(
        call(&mut d, "ensure_registered", p.clone())["result"]["registered"],
        true
    );
    p["client_version"] = json!("0.70.0");
    p["workspace_id"] = json!("other");
    assert!(
        call(&mut d, "ensure_registered", p.clone())
            .get("error")
            .is_some()
    );
    let old = call(&mut d, "list_sessions", json!({}))["result"]["sessions"][0].clone();
    assert_eq!(old["client_version"], "0.69.0");
    p["workspace_id"] = json!("w");
    p["native_session_id"] = json!("other-native");
    assert!(
        call(&mut d, "ensure_registered", p.clone())
            .get("error")
            .is_some()
    );
    p["native_session_id"] = json!("n");
    assert_eq!(
        call(&mut d, "ensure_registered", p.clone())["result"]["registered"],
        true
    );
    p.as_object_mut().unwrap().remove("client_version");
    assert_eq!(
        call(&mut d, "ensure_registered", p)["result"]["registered"],
        true
    );
    drop(d);
    let mut d = Dispatcher::open(dir.path(), Duration::from_secs(5)).unwrap();
    let s = call(&mut d, "list_sessions", json!({}))["result"]["sessions"][0].clone();
    assert_eq!(s["client_version"], "0.70.0");
    assert_eq!(s["session_name"], "友好名称");
    assert_eq!(s["native_session_id"], "n");
    let replay = call(&mut d, "ingest", json!({"event":event}));
    assert_eq!(replay["result"]["outcome"], "Duplicate");
    assert_eq!(
        replay["result"]["source_ref"],
        receipt["result"]["source_ref"]
    );
}
#[test]
fn version_validation_is_invalid_params() {
    let dir = tempfile::tempdir().unwrap();
    let mut d = Dispatcher::open(dir.path(), Duration::from_secs(5)).unwrap();
    for v in ["a".repeat(257), "bad\0version".into()] {
        let mut p = params();
        p["client_version"] = json!(v);
        assert_eq!(
            call(&mut d, "register", p)["error"]["code"],
            "InvalidParams"
        );
    }
}
#[test]
fn v3_migrates_without_touching_messages_digests_or_lifecycle() {
    use agent_dock_history::History;
    use rusqlite::Connection;
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let mut h = History::open(&path).unwrap();
    h.register("w", "项目", "c", "codex", "s", "友好名称", "n")
        .unwrap();
    drop(h);
    let c = Connection::open(&path).unwrap();
    c.execute_batch("INSERT INTO history_messages(id,workspace_id,client_id,session_id,pane_id,native_session_id,message_id,role,text,occurred_at_ms,ctime,mtime) VALUES(7,'w','c','s','p','n','m','assistant','旧消息',100,101,102); INSERT INTO history_events(session_id,pane_id,native_session_id,event_id,message_id,operation,payload_hash,ctime,mtime) VALUES('s','p','n','e','m','snapshot','aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa',101,102); ALTER TABLE history_sessions DROP COLUMN client_version; PRAGMA user_version=3;").unwrap();
    let lifecycle: (i64, i64) = c
        .query_row("SELECT ctime,mtime FROM history_sessions", [], |r| {
            Ok((r.get(0)?, r.get(1)?))
        })
        .unwrap();
    drop(c);
    let h = History::open(&path).unwrap();
    assert_eq!(h.messages("s").unwrap()[0].id, 7);
    drop(h);
    let c = Connection::open(&path).unwrap();
    assert_eq!(
        c.query_row("SELECT client_version FROM history_sessions", [], |r| {
            r.get::<_, String>(0)
        })
        .unwrap(),
        ""
    );
    assert_eq!(
        c.query_row("SELECT ctime,mtime FROM history_sessions", [], |r| Ok((
            r.get::<_, i64>(0)?,
            r.get::<_, i64>(1)?
        )))
        .unwrap(),
        lifecycle
    );
    assert_eq!(
        c.query_row("SELECT payload_hash FROM history_events", [], |r| r
            .get::<_, String>(0))
            .unwrap(),
        "a".repeat(64)
    );
    assert_eq!(
        c.query_row("SELECT text,ctime,mtime FROM history_messages", [], |r| Ok(
            (
                r.get::<_, String>(0)?,
                r.get::<_, i64>(1)?,
                r.get::<_, i64>(2)?
            )
        ))
        .unwrap(),
        ("旧消息".into(), 101, 102)
    );
    assert_eq!(
        c.pragma_query_value(None, "user_version", |r| r.get::<_, i64>(0))
            .unwrap(),
        4
    );
}
#[test]
fn future_and_weak_versions_rejected_and_failed_migration_rolls_back() {
    use agent_dock_history::History;
    use rusqlite::Connection;
    for sql in [
        "PRAGMA user_version=5;",
        "CREATE TABLE history_sessions(client_version TEXT); PRAGMA user_version=4;",
        "CREATE TABLE history_sessions(client_version TEXT NOT NULL DEFAULT '',capture_generation INTEGER); PRAGMA user_version=4;",
        "CREATE TABLE history_sessions(id TEXT); INSERT INTO history_sessions VALUES('retained'); PRAGMA user_version=3;",
    ] {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("history.db");
        let c = Connection::open(&path).unwrap();
        c.execute_batch(sql).unwrap();
        let before: i64 = c
            .pragma_query_value(None, "user_version", |r| r.get(0))
            .unwrap();
        drop(c);
        assert!(History::open(&path).is_err());
        let c = Connection::open(path).unwrap();
        assert_eq!(
            c.pragma_query_value(None, "user_version", |r| r.get::<_, i64>(0))
                .unwrap(),
            before
        );
        if before == 3 {
            assert_eq!(
                c.query_row("SELECT id FROM history_sessions", [], |r| r
                    .get::<_, String>(0))
                    .unwrap(),
                "retained"
            );
        }
    }
}

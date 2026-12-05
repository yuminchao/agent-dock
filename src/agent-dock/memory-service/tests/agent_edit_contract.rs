use agent_dock_memory::{
    scope::{Actor, Context},
    server::Service,
};
use serde_json::{Value, json};
fn call(s: &Service, m: &str, p: Value) -> Value {
    s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::Agent,
    })
    .dispatch(&json!({"id":1,"method":m,"params":p}).to_string())
}
#[test]
fn edit_reports_and_repairs_without_overwriting_valid_memory() {
    let d = tempfile::tempdir().unwrap();
    let s = Service::new(d.path().into()).unwrap();
    assert_eq!(
        call(&s, "memory.contract", json!({}))["result"]["version"],
        "20261125.1"
    );
    let bad = call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"topic.md","action":"write","expected_version":0,"content":"bad"}),
    );
    assert_eq!(bad["error"]["code"], "MissingDescription");
    assert!(bad["error"]["operation_id"].is_string());
    let ok = call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"topic.md","action":"write","expected_version":0,"content":"---\ndescription: test\n---\nhello"}),
    );
    assert!(ok.get("error").is_none(), "{ok}");
    let version = ok["result"]["version"].clone();
    let bad = call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"topic.md","action":"write","expected_version":version,"content":"bad"}),
    );
    assert_eq!(bad["error"]["code"], "MissingDescription");
    assert_eq!(
        call(
            &s,
            "memory.read_raw",
            json!({"scope":"project","name":"topic.md"})
        )["result"]["version"],
        version
    );
}
#[test]
fn external_invalid_file_is_excluded_and_repairable() {
    let d = tempfile::tempdir().unwrap();
    let s = Service::new(d.path().into()).unwrap();
    call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"topic.md","action":"write","expected_version":0,"content":"---\ndescription: test\n---\nhello"}),
    );
    std::fs::write(d.path().join("workspaces/a/memory/topic.md"), "bad").unwrap();
    let opening = call(&s, "memory.opening", json!({}));
    assert_eq!(
        opening["result"]["problems"][0]["code"], "MissingDescription",
        "{opening}"
    );
    assert_eq!(opening["result"]["notes"], json!([]));
    let raw = call(
        &s,
        "memory.read_raw",
        json!({"scope":"project","name":"topic.md"}),
    );
    assert_eq!(raw["result"]["content"], "bad");
    let ok = call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"topic.md","action":"write","expected_version":raw["result"]["version"],"content":"---\ndescription: fixed\n---\nbad"}),
    );
    assert!(ok.get("error").is_none(), "{ok}");
    assert_eq!(
        call(&s, "memory.opening", json!({}))["result"]["problems"],
        json!([])
    );
}
#[test]
fn unsafe_and_unreadable_files_do_not_block_safe_memory() {
    let d = tempfile::tempdir().unwrap();
    let s = Service::new(d.path().into()).unwrap();
    let base = d.path().join("workspaces/a/memory");
    call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"safe.md","action":"write","expected_version":0,"content":"---\ndescription: safe\n---\nsafe fact"}),
    );
    std::fs::write(
        base.join("secret.md"),
        "---\ndescription: unsafe\n---\n-----BEGIN PRIVATE KEY-----",
    )
    .unwrap();
    std::fs::write(base.join("bytes.md"), [255, 254]).unwrap();
    std::fs::write(base.join("huge.md"), vec![b'a'; 1048577]).unwrap();
    let o = call(&s, "memory.opening", json!({}));
    assert_eq!(o["result"]["notes"].as_array().unwrap().len(), 1, "{o}");
    assert_eq!(o["result"]["problems"].as_array().unwrap().len(), 3, "{o}");
    assert!(!o.to_string().contains("PRIVATE KEY"));
    let raw = call(
        &s,
        "memory.read_raw",
        json!({"scope":"project","name":"secret.md"}),
    );
    assert_eq!(raw["error"]["code"], "Forbidden");
    assert!(
        call(
            &s,
            "memory.read_raw",
            json!({"scope":"project","name":"huge.md"})
        )
        .get("error")
        .is_some()
    );
}
#[test]
fn repair_cannot_delete_manual_body_and_read_has_specific_error() {
    let d = tempfile::tempdir().unwrap();
    let s = Service::new(d.path().into()).unwrap();
    call(
        &s,
        "memory.read_raw",
        json!({"scope":"project","name":"manual.md"}),
    );
    std::fs::write(
        d.path().join("workspaces/a/memory/manual.md"),
        "manual fact",
    )
    .unwrap();
    let read = call(
        &s,
        "memory.read",
        json!({"scope":"project","name":"manual.md"}),
    );
    assert_eq!(read["error"]["code"], "MissingDescription", "{read}");
    assert_eq!(read["error"]["issues"][0]["line"], 1);
    let raw = call(
        &s,
        "memory.read_raw",
        json!({"scope":"project","name":"manual.md"}),
    );
    let no = call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"manual.md","action":"write","expected_version":raw["result"]["version"],"content":"---\ndescription: fixed\n---\nchanged fact"}),
    );
    assert_eq!(no["error"]["code"], "Forbidden");
    assert_eq!(
        call(
            &s,
            "memory.read_raw",
            json!({"scope":"project","name":"manual.md"})
        )["result"]["content"],
        "manual fact"
    );
}
#[test]
fn agent_can_edit_and_delete_own_file_and_stale_version_conflicts() {
    let d = tempfile::tempdir().unwrap();
    let s = Service::new(d.path().into()).unwrap();
    let a = call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"own.md","action":"write","expected_version":0,"content":"---\ndescription: own\n---\none"}),
    );
    let b = call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"own.md","action":"write","expected_version":a["result"]["version"],"content":"---\ndescription: own\n---\ntwo"}),
    );
    assert!(b.get("error").is_none(), "{b}");
    let stale = call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"own.md","action":"delete","expected_version":a["result"]["version"]}),
    );
    assert_eq!(stale["error"]["code"], "Conflict");
    let deleted = call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"own.md","action":"delete","expected_version":b["result"]["version"]}),
    );
    assert_eq!(deleted["result"]["deleted"], true, "{deleted}");
    let fresh = call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"fresh.md","action":"write","expected_version":0,"content":"---\ndescription: fresh\n---\nnew fact"}),
    );
    assert!(
        fresh.get("error").is_none(),
        "unrelated Markdown must remain writable: {fresh}"
    );
    let resurrected = call(
        &s,
        "memory.edit",
        json!({"scope":"project","name":"resurrected.md","action":"write","expected_version":0,"content":"---\ndescription: different\n---\ntwo"}),
    );
    assert_eq!(
        resurrected["error"]["code"], "Forbidden",
        "forgotten body must stay protected: {resurrected}"
    );
}
#[test]
fn new_store_sends_proactive_memory_instructions_at_opening() {
    let d = tempfile::tempdir().unwrap();
    let s = Service::new(d.path().into()).unwrap();
    let opening = call(&s, "memory.opening", json!({}));
    let instructions = opening["result"]["contract"]["instructions"].as_str().unwrap();
    assert!(instructions.contains("主动调用 `edit_memory`"));
    assert!(instructions.contains("无需等用户说「记住」"));
    assert!(instructions.contains("新增项目主题的调用参数"));
}

#[test]
fn instructions_are_user_only_and_disabled_blocks_agent_tools() {
    let d = tempfile::tempdir().unwrap();
    let s = Service::new(d.path().into()).unwrap();
    assert_eq!(
        call(&s, "memory.instructions.set", json!({"content":"changed"}))["error"]["code"],
        "Forbidden"
    );
    let user = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    });
    let updated=user.dispatch(&json!({"id":1,"method":"memory.instructions.set","params":{"content":"custom instructions"}}).to_string());
    assert_eq!(updated["result"]["content"], "custom instructions");
    assert_eq!(
        call(&s, "memory.contract", json!({}))["result"]["instructions"],
        "custom instructions"
    );
    user.dispatch(
        &json!({"id":1,"method":"memory.set_enabled","params":{"enabled":false}}).to_string(),
    );
    for (method, params) in [
        ("memory.contract", json!({})),
        ("memory.opening", json!({})),
        ("memory.read_raw", json!({"scope":"project","name":"a.md"})),
        (
            "memory.edit",
            json!({"scope":"project","name":"a.md","action":"delete","expected_version":0}),
        ),
    ] {
        assert_eq!(call(&s, method, params)["error"]["code"], "Disabled");
    }
}

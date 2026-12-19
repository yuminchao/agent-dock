use agent_dock_memory::{host::Host, server::Service};
use serde_json::{Value, json};

fn call(host: &mut Host, message: Value) -> Value {
    host.dispatch(message.to_string().as_bytes())
}

fn bind(host: &mut Host, connection: &str) -> String {
    call(
        host,
        json!({"method":"host.bind","workspace_id":"A","actor":"User","connection_id":connection}),
    )["channel"]
        .as_str()
        .unwrap()
        .to_owned()
}

fn turn(method: &str, channel: &str, id: &str) -> Value {
    json!({"method":method,"channel":channel,"user":"u","agent":"codex","native_session":"s","turn":id})
}

fn prepare(host: &mut Host, channel: &str, id: &str) -> Value {
    let response = call(host, turn("memory.notice.prepare", channel, id));
    assert!(response.get("result").is_some(), "{response}");
    response["result"].clone()
}

fn ack(host: &mut Host, channel: &str, id: &str, batch: &Value) -> Value {
    let mut request = turn("memory.notice.ack", channel, id);
    request["upper"] = batch["upper"].clone();
    request["batch_id"] = batch["batch_id"].clone();
    call(host, request)
}

fn write(host: &mut Host, channel: &str, scope: &str, name: &str) -> u64 {
    let req = json!({"id":1,"method":"memory.write","params":{"scope":scope,"name":name,"expected":0,
        "content":"---\ndescription: Example\n---\n# Example\n\nContent."}});
    let response = call(
        host,
        json!({"method":"host.dispatch","channel":channel,"request":req}),
    );
    response["result"]["version"]
        .as_u64()
        .unwrap_or_else(|| panic!("{response}"))
}

#[test]
fn parallel_snapshots_keep_the_original_baseline_until_ack() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let channel = bind(&mut host, "one");
    let first = prepare(&mut host, &channel, "first");
    write(&mut host, &channel, "project", "later.md");
    let second = prepare(&mut host, &channel, "second");
    assert_eq!(first["from"], second["from"]);
    assert_eq!(ack(&mut host, &channel, "first", &first)["result"]["acknowledged"], true);
    assert!(ack(&mut host, &channel, "second", &second)["error"].is_object());
    assert_eq!(prepare(&mut host, &channel, "after")["mode"], "delta");
}

#[test]
fn host_acknowledges_only_the_prepared_upper_and_persists_it() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let channel = bind(&mut host, "one");
    let baseline = prepare(&mut host, &channel, "start");
    assert_eq!(baseline["mode"], "snapshot");
    assert_eq!(baseline["from"]["project"], Value::Null);
    assert_eq!(baseline["upper"]["project"], 0);
    assert_eq!(
        ack(&mut host, &channel, "start", &baseline)["result"]["acknowledged"],
        true
    );

    write(&mut host, &channel, "project", "one.md");
    let old = prepare(&mut host, &channel, "1");
    assert_eq!(old, prepare(&mut host, &channel, "1"));
    write(&mut host, &channel, "project", "two.md");
    let newer = prepare(&mut host, &channel, "2");
    let mut future = old.clone();
    future["upper"]["project"] = json!(2);
    assert_eq!(
        ack(&mut host, &channel, "1", &future)["error"]["code"],
        "Forbidden"
    );
    assert_eq!(
        ack(&mut host, &channel, "wrong", &old)["error"]["code"],
        "Forbidden"
    );
    let other = bind(&mut host, "two");
    assert_eq!(
        ack(&mut host, &other, "1", &old)["error"]["code"],
        "Forbidden"
    );
    assert_eq!(
        ack(&mut host, &channel, "1", &old)["result"]["acknowledged"],
        true
    );
    assert_eq!(
        ack(&mut host, &channel, "1", &old)["error"]["code"],
        "Forbidden"
    );
    let next = prepare(&mut host, &channel, "3");
    assert_eq!(next["from"]["project"], 1);
    assert_eq!(next["changes"][0]["name"], "two.md");
    assert_eq!(next["changes"].as_array().unwrap().len(), 1);
    write(&mut host, &channel, "project", "three.md");
    let latest = prepare(&mut host, &channel, "4");
    assert_eq!(
        ack(&mut host, &channel, "4", &latest)["result"]["acknowledged"],
        true
    );
    assert_eq!(
        ack(&mut host, &channel, "2", &newer)["result"]["acknowledged"],
        true
    );
    drop(host);

    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let channel = bind(&mut host, "restart");
    assert_eq!(
        ack(&mut host, &channel, "3", &next)["error"]["code"],
        "Forbidden"
    );
    let resumed = prepare(&mut host, &channel, "5");
    assert_eq!(resumed["mode"], "none");
    assert!(resumed["rules_version"].is_string());
    assert_eq!(resumed["from"]["project"], 3);
}

#[test]
fn cleanup_changes_epoch_and_delta_is_bounded_across_scopes() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let channel = bind(&mut host, "one");
    let baseline = prepare(&mut host, &channel, "start");
    assert_eq!(
        ack(&mut host, &channel, "start", &baseline)["result"]["acknowledged"],
        true
    );
    write(&mut host, &channel, "personal", "a.md");
    let version = write(&mut host, &channel, "project", "a.md");
    let deleted = call(
        &mut host,
        json!({"method":"host.dispatch","channel":channel,"request":{
        "id":1,"method":"memory.delete","params":{"scope":"project","name":"a.md","expected":version}}}),
    );
    assert!(deleted["error"].is_null(), "{deleted}");
    for n in 0..5 {
        write(&mut host, &channel, "project", &format!("z{n}.md"));
    }
    let delta = prepare(&mut host, &channel, "delta");
    assert!(delta["rules_version"].is_string());
    assert_eq!(delta["changes"].as_array().unwrap().len(), 5);
    assert_eq!(delta["remaining"], 2);
    assert_eq!(delta["changes"][0]["scope"], "personal");
    assert_eq!(delta["changes"][1]["scope"], "project");
    assert_eq!(delta["changes"][1]["invalid"], true);
    assert!(
        delta["notice"]
            .as_str()
            .unwrap()
            .starts_with("<memory_update>")
    );
    let db = rusqlite::Connection::open(root.path().join("memory.sqlite")).unwrap();
    db.execute(
        "DELETE FROM memory_file_versions WHERE bot='workspace:A' AND rev=1",
        [],
    )
    .unwrap();
    assert_eq!(
        ack(&mut host, &channel, "delta", &delta)["error"]["code"],
        "Forbidden"
    );
    let replacement = prepare(&mut host, &channel, "refresh");
    assert_eq!(replacement["mode"], "snapshot");
    assert_eq!(
        ack(&mut host, &channel, "refresh", &replacement)["result"]["acknowledged"],
        true
    );
    assert_eq!(prepare(&mut host, &channel, "next")["mode"], "none");
}

#[test]
fn unacknowledged_refresh_keeps_confirmed_cursor_on_restart() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let channel = bind(&mut host, "one");
    write(&mut host, &channel, "project", "one.md");
    let baseline = prepare(&mut host, &channel, "start");
    assert_eq!(
        ack(&mut host, &channel, "start", &baseline)["result"]["acknowledged"],
        true
    );
    write(&mut host, &channel, "project", "two.md");
    let mut request = turn("memory.notice.prepare", &channel, "force");
    request["force_snapshot"] = json!(true);
    assert_eq!(call(&mut host, request)["result"]["mode"], "snapshot");
    drop(host);

    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let channel = bind(&mut host, "restart");
    let delta = prepare(&mut host, &channel, "next");
    assert_eq!(delta["mode"], "delta");
    assert_eq!(delta["from"]["project"], 1);
    assert_eq!(delta["changes"][0]["name"], "two.md");
}

#[test]
fn delivered_batches_free_pending_slots_and_empty_turns_bypass_capacity() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let channel = bind(&mut host, "one");
    for i in 0..257 {
        let id = i.to_string();
        let mut request = turn("memory.notice.prepare", &channel, &id);
        request["force_snapshot"] = json!(true);
        let repeat = request.clone();
        let batch = call(&mut host, request)["result"].clone();
        assert_eq!(batch["mode"], "snapshot");
        assert_eq!(
            ack(&mut host, &channel, &id, &batch)["result"]["acknowledged"],
            true
        );
        assert_eq!(call(&mut host, repeat)["result"]["mode"], "none");
    }
    let mut first = turn("memory.notice.prepare", &channel, "0");
    first["force_snapshot"] = json!(true);
    assert_eq!(call(&mut host, first)["result"]["mode"], "none");
    for i in 0..256 {
        let mut request = turn("memory.notice.prepare", &channel, "unconfirmed");
        request["native_session"] = json!(format!("other-{i}"));
        assert_eq!(call(&mut host, request)["result"]["mode"], "snapshot");
    }
    assert_eq!(prepare(&mut host, &channel, "empty")["mode"], "none");
}

#[test]
fn changed_instructions_refresh_snapshot_with_unchanged_file_revisions() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let channel = bind(&mut host, "initial");
    let original = prepare(&mut host, &channel, "start");
    assert_eq!(
        ack(&mut host, &channel, "start", &original)["result"]["acknowledged"],
        true
    );
    agent_dock_memory::instructions::save(root.path(), "custom maintenance text").unwrap();

    let updated = prepare(&mut host, &channel, "next");
    assert_eq!(updated["mode"], "snapshot");
    assert_eq!(updated["upper"], original["upper"]);
    let contract = &updated["opening"]["contract"];
    assert_eq!(contract["instructions"], "custom maintenance text");
    assert_ne!(
        contract["instructions_digest"],
        original["opening"]["contract"]["instructions_digest"]
    );
    assert_eq!(updated, prepare(&mut host, &channel, "next"));
    assert_eq!(
        ack(&mut host, &channel, "next", &updated)["result"]["acknowledged"],
        true
    );
    drop(host);

    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let channel = bind(&mut host, "restarted");
    assert_eq!(
        prepare(&mut host, &channel, "after restart")["mode"],
        "none"
    );
}

#[test]
fn invalid_instructions_leave_file_notices_available_and_refresh_after_repair() {
    let root = tempfile::tempdir().unwrap();
    let mut host = Host::new(Service::new(root.path().into()).unwrap());
    let channel = bind(&mut host, "initial");
    let original = prepare(&mut host, &channel, "start");
    assert_eq!(
        ack(&mut host, &channel, "start", &original)["result"]["acknowledged"],
        true
    );
    std::fs::write(root.path().join("memory-instructions.md"), [0xff]).unwrap();
    assert_eq!(prepare(&mut host, &channel, "no changes")["mode"], "none");

    write(&mut host, &channel, "project", "one.md");
    let delta = prepare(&mut host, &channel, "delta");
    assert_eq!(delta["mode"], "delta");
    assert_eq!(delta["changes"][0]["name"], "one.md");
    assert_eq!(
        ack(&mut host, &channel, "delta", &delta)["result"]["acknowledged"],
        true
    );
    assert_eq!(prepare(&mut host, &channel, "after delta")["mode"], "none");

    agent_dock_memory::instructions::save(root.path(), "repaired maintenance text").unwrap();
    let updated = prepare(&mut host, &channel, "repaired");
    assert_eq!(updated["mode"], "snapshot");
    assert_eq!(updated["from"], delta["upper"]);
    assert_eq!(updated["upper"], delta["upper"]);
    assert_eq!(
        updated["opening"]["contract"]["instructions"],
        "repaired maintenance text"
    );
}

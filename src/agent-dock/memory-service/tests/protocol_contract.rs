use agent_dock_memory::{
    scope::{Actor, Context},
    server::Service,
};
#[test]
fn protocol_switch_contract() {
    let dir = tempfile::tempdir().unwrap();
    let service = Service::new(dir.path().into()).unwrap();
    let user = service.bind(Context {
        workspace_id: "project-a".into(),
        actor: Actor::User,
    });
    let agent = service.bind(Context {
        workspace_id: "project-a".into(),
        actor: Actor::Agent,
    });
    assert_eq!(
        user.dispatch(r#"{"id":1,"method":"memory.set_enabled","params":{"enabled":false}}"#)["result"]
            ["enabled"],
        false
    );
    assert_eq!(
        agent.dispatch(r#"{"id":2,"method":"memory.opening"}"#)["error"]["code"],
        "Disabled"
    );
    assert!(user.dispatch(r#"{"id":3,"method":"memory.opening"}"#)["result"].is_object());
}
use serde_json::{Value, json};
fn call(c: &agent_dock_memory::server::Connection<'_>, method: &str, params: Value) -> Value {
    c.dispatch(&json!({"id":"request-a","method":method,"params":params}).to_string())
}
#[test]
fn crud_strict_and_forgery_contract() {
    let dir = tempfile::tempdir().unwrap();
    let s = Service::new(dir.path().into()).unwrap();
    let user = s.bind(Context {
        workspace_id: "project-a".into(),
        actor: Actor::User,
    });
    let base = json!({"scope":"project","name":"notes/topic.md","expected":0,"content":"---\ndescription: topic\n---\nbody"});
    let created = call(&user, "memory.write", base.clone());
    assert_eq!(created["id"], "request-a");
    let v = created["result"]["version"].as_u64().unwrap();
    assert_eq!(
        call(
            &user,
            "memory.read",
            json!({"scope":"project","name":"notes/topic.md"})
        )["result"]["version"],
        v
    );
    assert_eq!(
        call(&user, "memory.list", json!({}))["result"]["notes"]
            .as_array()
            .unwrap()
            .len(),
        1
    );
    assert!(
        call(
            &user,
            "memory.export",
            json!({"scope":"project","name":"notes/topic.md"})
        )["result"]["content"]
            .as_str()
            .unwrap()
            .contains("body")
    );
    assert_eq!(
        call(
            &user,
            "memory.versions",
            json!({"scope":"project","name":"notes/topic.md"})
        )["result"]["versions"]
            .as_array()
            .unwrap()
            .len(),
        1
    );
    let deleted = call(
        &user,
        "memory.delete",
        json!({"scope":"project","name":"notes/topic.md","expected":v}),
    );
    assert_eq!(deleted["result"]["deleted"], true);
    let current = call(
        &user,
        "memory.read",
        json!({"scope":"project","name":"notes/topic.md"}),
    )["result"]["version"]
        .as_u64()
        .unwrap();
    assert!(
        call(
            &user,
            "memory.restore",
            json!({"scope":"project","name":"notes/topic.md","expected":current,"version":v})
        )["result"]
            .is_object()
    );
    assert_eq!(
        call(
            &user,
            "memory.write",
            json!({"scope":"personal","name":"bad.md","expected":0,"content":"no description"})
        )["error"]["code"],
        "InvalidDocument"
    );
    for extra in ["actor", "workspace_id", "source", "context"] {
        let mut forged = base.clone();
        forged[extra] = json!("User");
        assert_eq!(
            call(&user, "memory.write", forged)["error"]["code"],
            "InvalidRequest"
        );
    }
    assert_eq!(
        call(
            &user,
            "memory.read",
            json!({"scope":"project:other","name":"notes/topic.md"})
        )["error"]["code"],
        "InvalidRequest"
    );
    assert_eq!(
        user.dispatch(r#"{"id":1,"method":"memory.status","method":"memory.opening"}"#)["error"]["code"],
        "InvalidRequest"
    );
    assert_eq!(
        user.dispatch(
            r#"{"id":1,"method":"memory.status","params":{"enabled":true,"enabled":false}}"#
        )["error"]["code"],
        "InvalidRequest"
    );
}
#[test]
fn stale_capture_and_failed_settings() {
    let dir = tempfile::tempdir().unwrap();
    let s = Service::new(dir.path().into()).unwrap();
    let u = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    });
    let o = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::Organizer,
    });
    let ticket = s.capture().unwrap();
    call(&u, "memory.set_enabled", json!({"enabled":false}));
    assert!(s.capture().is_err());
    call(&u, "memory.set_enabled", json!({"enabled":true}));
    assert_eq!(o.dispatch_captured(r#"{"id":42,"method":"memory.write","params":{"scope":"personal","name":"MEMORY.md","expected":0,"content":"stale"}}"#,&ticket)["error"]["code"],"Disabled");
    assert_eq!(
        call(
            &u,
            "memory.read",
            json!({"scope":"personal","name":"MEMORY.md"})
        )["result"]["content"],
        ""
    );
    std::fs::rename(
        dir.path().join("settings.json"),
        dir.path().join("settings.saved"),
    )
    .unwrap();
    std::fs::create_dir(dir.path().join("settings.json")).unwrap();
    assert_eq!(
        call(&u, "memory.set_enabled", json!({"enabled":false}))["error"]["code"],
        "Unavailable"
    );
    assert_eq!(
        call(&u, "memory.status", json!({}))["result"]["enabled"],
        true
    );
    std::fs::remove_dir(dir.path().join("settings.json")).unwrap();
    std::fs::rename(
        dir.path().join("settings.saved"),
        dir.path().join("settings.json"),
    )
    .unwrap();
    drop(o);
    drop(u);
    drop(s);
    let s = Service::new(dir.path().into()).unwrap();
    assert!(s.capture().is_ok());
}
#[test]
fn corrupt_settings_and_budget() {
    let d = tempfile::tempdir().unwrap();
    std::fs::write(d.path().join("settings.json"), "bad").unwrap();
    assert!(Service::new(d.path().into()).is_err());
    assert_eq!(
        std::fs::read_to_string(d.path().join("settings.json")).unwrap(),
        "bad"
    );
    let d = tempfile::tempdir().unwrap();
    let s = Service::new(d.path().into()).unwrap();
    let u = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    });
    let draft = "字".repeat(10000);
    let r = call(
        &u,
        "memory.write",
        json!({"scope":"personal","name":"MEMORY.md","expected":0,"content":draft}),
    );
    assert_eq!(r["error"]["code"], "OverBudget");
    assert_eq!(r["error"]["details"]["draft"], draft);
    assert!(
        r["error"]["details"]["measured"].as_u64().unwrap()
            > r["error"]["details"]["budget"].as_u64().unwrap()
    );
    assert_eq!(
        call(
            &u,
            "memory.read",
            json!({"scope":"personal","name":"MEMORY.md"})
        )["result"]["content"],
        ""
    );
    assert_eq!(
        u.dispatch(&"x".repeat(1024 * 1024 + 1))["error"]["code"],
        "InvalidRequest"
    );
}
#[test]
fn disabled_management_and_counter_overflow() {
    let d = tempfile::tempdir().unwrap();
    let s = Service::new(d.path().into()).unwrap();
    let u = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    });
    let a = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::Agent,
    });
    call(&u, "memory.set_enabled", json!({"enabled":false}));
    let w = call(
        &u,
        "memory.write",
        json!({"scope":"personal","name":"MEMORY.md","expected":0,"content":"manual while off"}),
    );
    assert!(w["result"]["version"].is_u64());
    for method in [
        "memory.opening",
        "memory.list",
        "memory.read",
        "memory.write",
        "memory.delete",
        "memory.versions",
        "memory.restore",
    ] {
        assert_eq!(call(&a, method, json!({}))["error"]["code"], "Disabled");
    }
    assert_eq!(
        call(
            &u,
            "memory.export",
            json!({"scope":"personal","name":"MEMORY.md"})
        )["result"]["content"],
        "manual while off"
    );
    let d = tempfile::tempdir().unwrap();
    std::fs::write(
        d.path().join("settings.json"),
        format!("{{\"enabled\":true,\"generation\":{}}}", u64::MAX),
    )
    .unwrap();
    let s = Service::new(d.path().into()).unwrap();
    let u = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    });
    assert_eq!(
        call(&u, "memory.set_enabled", json!({"enabled":false}))["error"]["code"],
        "Unavailable"
    );
    assert_eq!(
        call(&u, "memory.status", json!({}))["result"]["generation"],
        u64::MAX
    );
}
#[test]
fn organizer_all_entry_ids_and_stale_bypass() {
    let d = tempfile::tempdir().unwrap();
    let s = Service::new(d.path().into()).unwrap();
    let o = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::Organizer,
    });
    let u = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    });
    let ticket = s.capture().unwrap();
    for id in [
        Value::Null,
        json!({"bad":"id"}),
        json!(1.25),
        json!(true),
        json!([]),
    ] {
        let input = json!({"id":id,"method":"memory.list"}).to_string();
        for response in [o.dispatch(&input), o.dispatch_captured(&input, &ticket)] {
            assert_eq!(response["error"]["code"], "InvalidRequest");
            assert!(response["id"].is_null());
        }
    }
    call(&u, "memory.set_enabled", json!({"enabled":false}));
    call(&u, "memory.set_enabled", json!({"enabled":true}));
    let input = r#"{"id":42,"method":"memory.write","params":{"scope":"personal","name":"MEMORY.md","expected":0,"content":"stale input"}}"#;
    assert_eq!(o.dispatch(input)["error"]["code"], "Forbidden");
    assert_eq!(
        o.dispatch_captured(input, &ticket)["error"]["code"],
        "Disabled"
    );
    let fresh = s.capture().unwrap();
    assert!(o.dispatch_captured(input, &fresh)["result"].is_object());
}
#[test]
fn stale_temp_does_not_block_and_failed_replace_recovers() {
    let d = tempfile::tempdir().unwrap();
    let s = Service::new(d.path().into()).unwrap();
    let u = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    });
    std::fs::write(d.path().join("settings.json.tmp"), "unknown crash residue").unwrap();
    assert_eq!(
        call(&u, "memory.set_enabled", json!({"enabled":false}))["result"]["enabled"],
        false
    );
    assert_eq!(
        std::fs::read_to_string(d.path().join("settings.json.tmp")).unwrap(),
        "unknown crash residue"
    );
    std::fs::remove_file(d.path().join("settings.json")).unwrap();
    std::fs::create_dir(d.path().join("settings.json")).unwrap();
    assert_eq!(
        call(&u, "memory.set_enabled", json!({"enabled":true}))["error"]["code"],
        "Unavailable"
    );
    assert_eq!(
        call(&u, "memory.status", json!({}))["result"]["enabled"],
        false
    );
    std::fs::remove_dir(d.path().join("settings.json")).unwrap();
    assert_eq!(
        call(&u, "memory.set_enabled", json!({"enabled":true}))["result"]["enabled"],
        true
    );
    assert_eq!(
        std::fs::read_dir(d.path())
            .unwrap()
            .filter_map(Result::ok)
            .filter(|e| e.file_name().to_string_lossy().starts_with(".settings-"))
            .count(),
        0
    );
}
#[test]
fn ticket_instance_and_organizer_off_contract() {
    let d = tempfile::tempdir().unwrap();
    let s = Service::new(d.path().into()).unwrap();
    let ticket = s.capture().unwrap();
    let other = tempfile::tempdir().unwrap();
    let s2 = Service::new(other.path().into()).unwrap();
    let o = s2.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::Organizer,
    });
    assert_eq!(
        o.dispatch_captured(r#"{"id":"instance","method":"memory.list"}"#, &ticket)["error"]["code"],
        "Disabled"
    );
    let ticket2 = s2.capture().unwrap();
    let u = s2.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    });
    call(&u, "memory.set_enabled", json!({"enabled":false}));
    for method in [
        "memory.opening",
        "memory.list",
        "memory.read",
        "memory.write",
        "memory.delete",
        "memory.versions",
        "memory.restore",
    ] {
        let input = json!({"id":"off","method":method}).to_string();
        for response in [o.dispatch(&input), o.dispatch_captured(&input, &ticket2)] {
            assert_eq!(response["error"]["code"], "Disabled");
            assert_eq!(response["id"], "off");
        }
    }
}

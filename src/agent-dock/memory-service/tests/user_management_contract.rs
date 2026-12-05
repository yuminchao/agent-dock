use agent_dock_memory::{
    scope::{Actor, Context},
    server::Service,
};
use serde_json::{Value, json};
fn call(c: &agent_dock_memory::server::Connection<'_>, method: &str, params: Value) -> Value {
    c.dispatch(&json!({"id":1,"method":method,"params":params}).to_string())
}
#[test]
fn user_management_contract() {
    let root = tempfile::tempdir().unwrap();
    let s = Service::new(root.path().into()).unwrap();
    let u = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    });
    let a = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::Agent,
    });
    for method in ["memory.inventory", "memory.templates", "memory.create_adr"] {
        assert_eq!(
            call(&a, method, json!({"scope":"project"}))["error"]["code"],
            "Forbidden"
        );
    }
    call(&u, "memory.set_enabled", json!({"enabled":false}));
    assert_eq!(
        call(&a, "memory.inventory", json!({"scope":"project"}))["error"]["code"],
        "Disabled"
    );
    let lesson = call(&u, "memory.templates", json!({"kind":"lesson"}));
    assert_eq!(
        lesson["result"]["content"],
        agent_dock_memory::templates::lesson()
    );
    let created = call(
        &u,
        "memory.create_adr",
        json!({"scope":"project","title":"选择","slug":"choice"}),
    );
    assert_eq!(created["result"]["name"], "adr/0001-choice.md");
    let inv = call(&u, "memory.inventory", json!({"scope":"project"}));
    assert_eq!(
        inv["result"]["documents"][0]["name"],
        created["result"]["name"]
    );
    assert!(inv["result"]["documents"][0].get("content").is_none());
    call(
        &u,
        "memory.delete",
        json!({"scope":"project","name":created["result"]["name"],"expected":created["result"]["version"]}),
    );
    assert_eq!(
        call(
            &u,
            "memory.create_adr",
            json!({"scope":"project","title":"next","slug":"next"})
        )["result"]["name"],
        "adr/0002-next.md"
    );
    let other = s.bind(Context {
        workspace_id: "b".into(),
        actor: Actor::User,
    });
    assert_eq!(
        call(&other, "memory.inventory", json!({"scope":"project"}))["result"]["documents"],
        json!([])
    );
    assert_eq!(
        u.dispatch(
            r#"{"id":1,"method":"memory.inventory","params":{"scope":"project","workspace":"b"}}"#
        )["error"]["code"],
        "InvalidRequest"
    );
}
#[test]
fn inventory_keeps_invalid_disk_documents_and_reconciles_versions() {
    let root = tempfile::tempdir().unwrap();
    let s = Service::new(root.path().into()).unwrap();
    let u = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    });
    call(&u, "memory.set_enabled", json!({"enabled":false}));
    let base = root.path().join("shared-memory");
    std::fs::create_dir_all(&base).unwrap();
    std::fs::write(base.join("legacy.md"), "legacy body").unwrap();
    std::fs::write(
        base.join("oversized.md"),
        format!("---\ndescription: large\n---\n{}", "字".repeat(3000)),
    )
    .unwrap();
    std::fs::write(
        base.join("invalid.md"),
        "---\ndescription: [invalid]\n---\nbody",
    )
    .unwrap();
    let first = call(&u, "memory.inventory", json!({"scope":"personal"}));
    let documents = first["result"]["documents"].as_array().unwrap();
    assert_eq!(documents.len(), 3);
    assert_eq!(documents[0]["invalid_reason"], "InvalidDocument");
    assert_eq!(documents[1]["invalid_reason"], "InvalidDocument");
    assert_eq!(documents[2]["invalid_reason"], "OverBudget");
    assert!(documents[1]["description"].is_null());
    let listing = call(&u, "memory.list", json!({}));
    assert_eq!(listing["result"]["notes"], json!([]));
    assert_eq!(listing["result"]["problems"].as_array().unwrap().len(), 3);
    let old = documents[1]["version"].as_u64().unwrap();
    std::fs::write(
        base.join("legacy.md"),
        "---\ndescription: fixed\n---\nnew body",
    )
    .unwrap();
    let second = call(&u, "memory.inventory", json!({"scope":"personal"}));
    assert!(
        second["result"]["documents"][1]["version"]
            .as_u64()
            .unwrap()
            > old
    );
    assert_eq!(second["result"]["documents"][1]["description"], "fixed");
    assert_eq!(
        call(
            &u,
            "memory.write",
            json!({"scope":"personal","name":"new.md","content":"missing description","expected":0})
        )["error"]["code"],
        "InvalidDocument"
    );
    let draft = "字".repeat(3000);
    let failure = call(
        &u,
        "memory.write",
        json!({"scope":"personal","name":"MEMORY.md","content":draft,"expected":0}),
    );
    assert_eq!(failure["error"]["details"]["draft"], draft);
    assert!(
        failure["error"]["details"]["measured"].as_u64().unwrap()
            > failure["error"]["details"]["budget"].as_u64().unwrap()
    );
    for actor in [Actor::Agent, Actor::Organizer] {
        call(&u, "memory.set_enabled", json!({"enabled":true}));
        let c = s.bind(Context {
            workspace_id: "a".into(),
            actor,
        });
        for method in ["memory.inventory", "memory.templates", "memory.create_adr"] {
            assert_eq!(
                call(&c, method, json!({"scope":"personal"}))["error"]["code"],
                "Forbidden"
            );
        }
    }
}
#[test]
fn inventory_rejects_hardlinks() {
    let root = tempfile::tempdir().unwrap();
    let s = Service::new(root.path().into()).unwrap();
    let u = s.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    });
    let base = root.path().join("shared-memory");
    std::fs::create_dir_all(&base).unwrap();
    std::fs::write(base.join("original.md"), "body").unwrap();
    std::fs::hard_link(base.join("original.md"), base.join("linked.md")).unwrap();
    assert_eq!(
        call(&u, "memory.inventory", json!({"scope":"personal"}))["error"]["code"],
        "InvalidPath"
    );
}

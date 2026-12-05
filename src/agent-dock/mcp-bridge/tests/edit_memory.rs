use agent_dock_mcp::{tool, tools};
use serde_json::json;

#[test]
fn edit_maps_without_changing_the_version_or_action() {
    for action in ["write", "delete"] {
        let mut args =
            json!({"scope":"project","name":"notes/topic.md","action":action,"expected_version":7});
        if action == "write" {
            args["content"] = json!("candidate");
        }
        assert_eq!(
            tool(&json!({"name":"edit_memory","arguments":args})).unwrap(),
            ("memory.edit", args)
        );
    }
    assert_eq!(
        tool(&json!({"name":"memory_contract"})).unwrap(),
        ("memory.contract", json!({}))
    );
    let args = json!({"scope":"personal","name":"notes/topic.md"});
    assert_eq!(
        tool(&json!({"name":"memory_read_raw","arguments":args})).unwrap(),
        ("memory.read_raw", args)
    );
}

#[test]
fn edit_rejects_invalid_actions_content_versions_and_identity() {
    let valid = json!({"scope":"project","name":"topic.md","action":"write","expected_version":0,"content":"candidate"});
    for (key, value) in [
        ("action", json!("restore")),
        ("expected_version", json!(-1)),
        ("expected_version", json!("1")),
        ("content", json!(null)),
        ("name", json!("../a.md")),
        ("scope", json!("other")),
        ("workspace_id", json!("other")),
    ] {
        let mut args = valid.clone();
        args[key] = value;
        assert!(tool(&json!({"name":"edit_memory","arguments":args})).is_err());
    }
    let mut args = valid.clone();
    args.as_object_mut().unwrap().remove("content");
    assert!(tool(&json!({"name":"edit_memory","arguments":args})).is_err());
    let mut args = valid;
    args["action"] = json!("delete");
    assert!(tool(&json!({"name":"edit_memory","arguments":args})).is_err());
}

#[test]
fn advertised_edit_schema_describes_the_repair_contract() {
    let listing = tools();
    let items = listing["tools"].as_array().unwrap();
    for name in [
        "memory_list",
        "memory_read",
        "memory_write",
        "memory_delete",
        "memory_contract",
        "memory_read_raw",
        "edit_memory",
    ] {
        assert!(items.iter().any(|t| t["name"] == name));
    }
    let edit = items.iter().find(|t| t["name"] == "edit_memory").unwrap();
    assert_eq!(edit["inputSchema"]["oneOf"].as_array().unwrap().len(), 2);
    let text = edit["description"].as_str().unwrap();
    assert!(text.contains("memory_contract") && text.contains("3") && text.contains("version"));
}

#[test]
fn validation_failure_reaches_the_agent_with_operation_and_repair_details() {
    struct Reject;
    impl agent_dock_mcp::Backend for Reject {
        fn call(
            &mut self,
            method: &str,
            args: serde_json::Value,
        ) -> Result<serde_json::Value, &'static str> {
            assert_eq!(method, "memory.edit");
            assert_eq!(args["expected_version"], 2);
            Ok(
                json!({"error":{"code":"MissingDescription","operation_id":"operation-7","issues":[{"rule":"description","line":1,"suggestion":"Add description"}]}}),
            )
        }
    }
    let input = concat!(
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},\"clientInfo\":{\"name\":\"fixture\",\"version\":\"1\"}}}\n",
        "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n",
        "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"edit_memory\",\"arguments\":{\"scope\":\"project\",\"name\":\"topic.md\",\"action\":\"write\",\"expected_version\":2,\"content\":\"candidate\"}}}\n"
    );
    let mut output = Vec::new();
    let mut records = Vec::new();
    agent_dock_mcp::run_with_observer(
        std::io::Cursor::new(input),
        &mut output,
        &mut Reject,
        |request, response| {
            records.push((request.clone(), response.clone()));
        },
    )
    .unwrap();
    let response: serde_json::Value =
        serde_json::from_slice(output.split(|b| *b == b'\n').nth(1).unwrap()).unwrap();
    assert_eq!(response["result"]["isError"], true);
    let detail: serde_json::Value =
        serde_json::from_str(response["result"]["content"][0]["text"].as_str().unwrap()).unwrap();
    assert_eq!(detail["operation_id"], "operation-7");
    assert_eq!(detail["issues"][0]["suggestion"], "Add description");
    assert_eq!(records.len(), 1);
    assert_eq!(records[0].0["params"]["arguments"]["content"], "candidate");
    assert_eq!(records[0].1, response);
}

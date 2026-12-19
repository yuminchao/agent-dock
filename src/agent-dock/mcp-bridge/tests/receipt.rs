use agent_dock_mcp::{tool, tools};
use serde_json::json;

#[test]
fn receipt_is_opaque_and_cannot_override_the_binding() {
    let call = |args| tool(&json!({"name":"acknowledge_memory","arguments":args}));
    let payload = json!({"receipt":"v1_7-a"});
    assert_eq!(call(payload.clone()), Ok(("memory.receipt", payload)));
    for args in [
        json!({}),
        json!({"receipt":2}),
        json!({"receipt":""}),
        json!({"receipt":"bad value"}),
        json!({"receipt":"a".repeat(257)}),
        json!({"receipt":"id","scope":"personal"}),
        json!({"receipt":"id","upper":7}),
        json!({"receipt":"id","channel":"other"}),
    ] {
        assert_eq!(call(args), Err(-32602));
    }
    let list = tools();
    let entry = list["tools"]
        .as_array()
        .unwrap()
        .iter()
        .find(|t| t["name"] == "acknowledge_memory")
        .unwrap();
    assert_eq!(entry["inputSchema"]["required"], json!(["receipt"]));
    assert_eq!(entry["inputSchema"]["additionalProperties"], false);
}

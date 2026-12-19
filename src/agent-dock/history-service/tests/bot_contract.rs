use agent_dock_history::dispatcher::Dispatcher;
use serde_json::{Value, json};
use std::time::Duration;

#[test]
fn bot_turns_are_committed_deduplicated_and_scope_bound() {
    let directory = tempfile::tempdir().unwrap();
    let mut dispatcher = Dispatcher::open(directory.path(), Duration::from_secs(1)).unwrap();
    let mut call = |method, params: Value| {
        dispatcher.dispatch_bytes(
            json!({"request_id":"test","method":method,"params":params})
                .to_string()
                .as_bytes(),
        )
    };
    let turn = |agent| {
        json!({"agent":agent,"nativeId":"shared","messages":[
        {"messageId":"u","role":"user","text":"remember the latest correction"},
        {"messageId":"a","role":"assistant","text":"confirmed"}]})
    };
    assert_eq!(call("bot.record", turn("codex"))["result"]["through"], 1);
    assert_eq!(call("bot.record", turn("codex"))["result"]["through"], 1);
    assert_eq!(call("bot.record", turn("claude"))["result"]["through"], 2);
    let mut draft = turn("opencode");
    draft["messages"].as_array_mut().unwrap().pop();
    assert_eq!(call("bot.record", draft)["error"]["code"], "InvalidParams");

    let context = |after, budget| json!({"targetAgent":"codex","targetNativeId":"shared","after":after,"budget":budget});
    let missing = call("bot.context", context(1, 1));
    assert_eq!(missing["result"]["missing"], true);
    assert_eq!(missing["result"]["through"], 1);
    let complete = call("bot.context", context(0, 4096));
    assert_eq!(complete["result"]["missing"], false);
    assert_eq!(complete["result"]["through"], 2);
    let messages = complete["result"]["messages"].as_array().unwrap();
    assert_eq!(messages.len(), 2);
    assert_eq!(messages[0]["agent"], "claude");
    assert_eq!(messages[0]["role"], "user");
    assert_eq!(messages[1]["role"], "assistant");

    let mut invalid = context(0, 4096);
    invalid["project"] = json!("ordinary");
    assert_eq!(
        call("bot.context", invalid)["error"]["code"],
        "InvalidParams"
    );
    let read = call(
        "bot.history_read",
        json!({"targetAgent":"codex","targetNativeId":"shared","after":0,"limit":1}),
    );
    assert_eq!(read["result"]["messages"], complete["result"]["messages"]);
    assert_eq!(
        call("list_sessions", json!({"limit":10}))["result"]["sessions"],
        json!([])
    );
}

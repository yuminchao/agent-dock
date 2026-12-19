use agent_dock_history::dispatcher::Dispatcher;
use serde_json::{Value, json};
use std::time::Duration;

#[test]
fn overflow_preserves_recent_turn_and_pages_older_text_without_acknowledging_it() {
    let directory = tempfile::tempdir().unwrap();
    let mut dispatcher = Dispatcher::open(directory.path(), Duration::from_secs(1)).unwrap();
    let mut call = |method, params: Value| {
        dispatcher.dispatch_bytes(
            json!({"request_id":"test","method":method,"params":params})
                .to_string()
                .as_bytes(),
        )
    };
    for id in ["old", "recent"] {
        let result = call("bot.record", json!({"agent":"codex","nativeId":"source","messages":[
            {"messageId":format!("user-{id}"),"role":"user","text":"x".repeat(70000)},
            {"messageId":format!("reply-{id}"),"role":"assistant","text":id}
        ]}));
        assert!(result["result"]["through"].is_number());
    }
    let batch = call("bot.context", json!({"targetAgent":"claude-code","targetNativeId":"target",
                                           "after":0,"budget":131072}));
    let result = &batch["result"];
    assert_eq!(result["through"], 0);
    assert_eq!(result["offeredThrough"], 2);
    assert_eq!(result["missing"], true);
    assert_eq!(result["messages"][1]["text"], "recent");
    assert!(serde_json::to_vec(result).unwrap().len() <= 131072);
    let page = call("bot.history_read", json!({"targetAgent":"claude-code","targetNativeId":"target",
                                               "after":0,"limit":1}));
    assert_eq!(page["result"]["messages"][1]["text"], "old");
    assert_eq!(page["result"]["through"], 1);
    assert_eq!(page["result"]["more"], true);
}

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
    let missing = call("bot.context", context(1, 60));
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

#[test]
fn context_budget_counts_the_whole_result_and_allows_summary_only() {
    let directory = tempfile::tempdir().unwrap();
    let mut dispatcher = Dispatcher::open(directory.path(), Duration::from_secs(1)).unwrap();
    let mut call = |method, params: Value| {
        dispatcher.dispatch_bytes(
            json!({"request_id":"test","method":method,"params":params})
                .to_string()
                .as_bytes(),
        )
    };
    assert!(
        call(
            "bot.record",
            json!({"agent":"codex","nativeId":"source","messages":[
                {"messageId":"u","role":"user","text":"\"\n".repeat(128)},
                {"messageId":"a","role":"assistant","text":"answer"}
            ]})
        )
        .get("result")
        .is_some()
    );
    let context = |budget| json!({"targetAgent":"claude","targetNativeId":"target","after":0,"budget":budget});
    let full = call("bot.context", context(4096));
    let boundary = serde_json::to_vec(&full["result"]).unwrap().len();
    assert_eq!(call("bot.context", context(boundary)), full);
    let smaller = call("bot.context", context(boundary - 1));
    assert_eq!(smaller["result"]["missing"], true);
    assert_eq!(smaller["result"]["offeredThrough"], 1);
    assert_eq!(smaller["result"]["through"], 0);
    assert!(serde_json::to_vec(&smaller["result"]).unwrap().len() < boundary);
    let mut summary = context(128);
    summary["summary"] = json!({"from":1,"through":1,"text":"covered"});
    let result = call("bot.context", summary);
    assert_eq!(result["result"]["through"], 1);
    assert_eq!(result["result"]["missing"], false);
    assert_eq!(result["result"]["messages"], json!([]));
    assert_eq!(result["result"]["summary"]["text"], "covered");
    assert!(serde_json::to_vec(&result["result"]).unwrap().len() <= 128);
    assert_eq!(
        call("bot.context", context(1))["error"]["code"],
        "ResultTooLarge"
    );
}

#[test]
fn locked_bot_store_fails_promptly_and_project_history_remains_available() {
    let directory = tempfile::tempdir().unwrap();
    let mut dispatcher = Dispatcher::open(directory.path(), Duration::from_secs(1)).unwrap();
    let mut call = |method, params: Value| {
        dispatcher.dispatch_bytes(
            json!({"request_id":"test","method":method,"params":params})
                .to_string()
                .as_bytes(),
        )
    };
    let params = json!({"targetAgent":"claude","targetNativeId":"bound","after":0,"budget":1000});
    assert_eq!(
        call("bot.context", params.clone())["result"]["missing"],
        false
    );
    let db = rusqlite::Connection::open(directory.path().join("bot-default.db")).unwrap();
    db.execute_batch("BEGIN EXCLUSIVE").unwrap();
    let started = std::time::Instant::now();
    assert_eq!(call("bot.context", params.clone())["error"]["code"], "Busy");
    assert_eq!(
        call("list_sessions", json!({"limit":10}))["result"]["sessions"],
        json!([])
    );
    assert!(started.elapsed() < Duration::from_secs(1));
    db.execute_batch("ROLLBACK").unwrap();
    assert_eq!(call("bot.context", params)["result"]["missing"], false);
}

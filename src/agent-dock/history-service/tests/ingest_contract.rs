use agent_dock_history::{History, HistoryEvent, IngestResult};

fn event() -> HistoryEvent {
    HistoryEvent {
        event_id: "e1".into(),
        workspace_id: "w1".into(),
        client_id: "c1".into(),
        session_id: "s1".into(),
        pane_id: "p1".into(),
        native_session_id: "native1".into(),
        message_id: "m1".into(),
        role: "assistant".into(),
        revision: 1,
        operation: "delta".into(),
        text: "你好".into(),
        content_blocks: serde_json::json!([]),
        occurred_at_ms: 1000,
        is_final: false,
        quoted_or_pasted: false,
    }
}

#[test]
fn duplicate_stream_event_does_not_append_twice() {
    let dir = tempfile::tempdir().unwrap();
    let mut history = History::open(&dir.path().join("history.db")).unwrap();
    history
        .register("w1", "项目一", "c1", "codex", "s1", "会话一", "native1")
        .unwrap();
    let event = event();
    assert_eq!(history.ingest(&event).unwrap(), IngestResult::Applied);
    assert_eq!(history.ingest(&event).unwrap(), IngestResult::Duplicate);
    let messages = history.messages("s1").unwrap();
    assert_eq!(messages.len(), 1);
    assert_eq!(messages[0].text, "你好");
}

#[test]
fn revisions_replay_final_and_identity_are_enforced() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let mut h = History::open(&path).unwrap();
    h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
        .unwrap();
    let mut e = event();
    e.operation = "snapshot".into();
    e.revision = 0;
    assert_eq!(h.ingest(&e).unwrap(), IngestResult::Applied);
    e.event_id = "gap".into();
    e.operation = "delta".into();
    e.revision = 2;
    assert_eq!(h.ingest(&e).unwrap(), IngestResult::Gap);
    e.event_id = "next".into();
    e.revision = 1;
    e.text = "世界".into();
    e.is_final = true;
    assert_eq!(h.ingest(&e).unwrap(), IngestResult::Applied);
    assert_eq!(h.messages("s1").unwrap()[0].text, "你好世界");
    drop(h);
    let mut h = History::open(&path).unwrap();
    assert_eq!(h.ingest(&e).unwrap(), IngestResult::Duplicate);
    e.text = "冲突".into();
    assert!(h.ingest(&e).is_err());
    e.event_id = "after".into();
    e.revision = 2;
    assert!(h.ingest(&e).is_err());
    e.operation = "snapshot".into();
    e.text = "更正".into();
    assert_eq!(h.ingest(&e).unwrap(), IngestResult::Applied);
    e.event_id = "old".into();
    e.revision = 1;
    assert_eq!(h.ingest(&e).unwrap(), IngestResult::Stale);
    e.event_id = "forged".into();
    e.workspace_id = "w2".into();
    assert!(h.ingest(&e).is_err());
    assert!(
        h.register("w2", "其他", "c1", "codex", "s1", "会话", "native1")
            .is_err()
    );
}

#[test]
fn panes_are_distinct_and_bad_payloads_are_not_saved() {
    let dir = tempfile::tempdir().unwrap();
    let mut h = History::open(&dir.path().join("history.db")).unwrap();
    h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
        .unwrap();
    let mut e = event();
    h.ingest(&e).unwrap();
    e.pane_id = "p2".into();
    h.ingest(&e).unwrap();
    assert_eq!(h.messages("s1").unwrap().len(), 2);
    e.event_id = "bad".into();
    e.content_blocks = serde_json::json!({"bad":true});
    assert!(h.ingest(&e).is_err());
    assert_eq!(h.messages("s1").unwrap().len(), 2);
}

#[test]
fn directory_cannot_be_opened_as_database() {
    let dir = tempfile::tempdir().unwrap();
    assert!(History::open(dir.path()).is_err());
}

#[test]
fn event_failure_rolls_back_message_and_busy_is_explicit() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let mut h = History::open(&path).unwrap();
    h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
        .unwrap();
    let c = rusqlite::Connection::open(&path).unwrap();
    c.execute_batch("CREATE TRIGGER reject_event BEFORE INSERT ON history_events BEGIN SELECT RAISE(ABORT,'故障注入'); END;").unwrap();
    assert!(h.ingest(&event()).is_err());
    assert!(h.messages("s1").unwrap().is_empty());
    c.execute_batch("DROP TRIGGER reject_event; BEGIN IMMEDIATE;")
        .unwrap();
    assert!(matches!(
        h.ingest(&event()),
        Err(agent_dock_history::HistoryError::Busy)
    ));
    c.execute_batch("ROLLBACK;").unwrap();
    assert_eq!(h.ingest(&event()).unwrap(), IngestResult::Applied);
}

#[test]
fn updates_preserve_creation_time_and_hidden_ancestors_are_excluded() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let mut h = History::open(&path).unwrap();
    h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
        .unwrap();
    h.ingest(&event()).unwrap();
    let c = rusqlite::Connection::open(path).unwrap();
    let before: (i64, i64) = c
        .query_row("SELECT ctime,mtime FROM history_messages", [], |r| {
            Ok((r.get(0)?, r.get(1)?))
        })
        .unwrap();
    assert!(before.0 > 1000);
    let mut e = event();
    e.event_id = "e2".into();
    e.revision = 2;
    h.ingest(&e).unwrap();
    let after: (i64, i64) = c
        .query_row("SELECT ctime,mtime FROM history_messages", [], |r| {
            Ok((r.get(0)?, r.get(1)?))
        })
        .unwrap();
    assert_eq!(before.0, after.0);
    assert!(after.1 > before.1);
    c.execute("UPDATE history_workspaces SET isvalid=0", [])
        .unwrap();
    assert!(h.messages("s1").unwrap().is_empty());
    assert!(h.ingest(&e).is_err());
}

#[test]
fn invalidated_final_message_rejects_new_events_without_mutation() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let mut h = History::open(&path).unwrap();
    h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
        .unwrap();
    let mut e = event();
    e.operation = "snapshot".into();
    e.revision = 10;
    e.is_final = true;
    h.ingest(&e).unwrap();
    let c = rusqlite::Connection::open(path).unwrap();
    c.execute("UPDATE history_messages SET isvalid=0", [])
        .unwrap();
    let read = || {
        c.query_row("SELECT text,revision,is_final,mtime,(SELECT count(*) FROM history_events) FROM history_messages",[],|r|Ok((r.get::<_,String>(0)?,r.get::<_,i64>(1)?,r.get::<_,bool>(2)?,r.get::<_,i64>(3)?,r.get::<_,i64>(4)?))).unwrap()
    };
    let before = read();
    assert_eq!(h.ingest(&e).unwrap(), IngestResult::Duplicate);
    e.event_id = "low".into();
    e.operation = "delta".into();
    e.revision = 1;
    assert!(matches!(
        h.ingest(&e),
        Err(agent_dock_history::HistoryError::InvalidEvent)
    ));
    assert_eq!(read(), before);
    e.event_id = "higher".into();
    e.operation = "snapshot".into();
    e.revision = 11;
    assert!(matches!(
        h.ingest(&e),
        Err(agent_dock_history::HistoryError::InvalidEvent)
    ));
    assert_eq!(read(), before);
    assert!(h.messages("s1").unwrap().is_empty());
}

#[test]
fn structured_blocks_system_and_empty_final_are_supported() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let mut h = History::open(&path).unwrap();
    h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
        .unwrap();
    let mut tool = event();
    tool.role = "tool".into();
    tool.text = String::new();
    tool.content_blocks = serde_json::json!([{"type":"image","uri":"local:asset"}]);
    assert_eq!(h.ingest(&tool).unwrap(), IngestResult::Applied);
    assert_eq!(
        h.messages("s1").unwrap()[0].content_blocks,
        tool.content_blocks
    );
    let mut system = event();
    system.message_id = "system".into();
    system.event_id = "system-event".into();
    system.role = "system".into();
    assert_eq!(h.ingest(&system).unwrap(), IngestResult::Applied);
    let mut assistant = event();
    assistant.message_id = "assistant".into();
    assistant.event_id = "assistant-event".into();
    h.ingest(&assistant).unwrap();
    assistant.event_id = "final".into();
    assistant.revision = 2;
    assistant.text.clear();
    assistant.is_final = true;
    assert_eq!(h.ingest(&assistant).unwrap(), IngestResult::Applied);
    let messages = h.messages("s1").unwrap();
    let message = messages
        .iter()
        .find(|m| m.message_id == "assistant")
        .unwrap();
    assert_eq!(message.text, "你好");
    assert!(message.is_final);
    assert_eq!(message.revision, 2);
    let mut empty = event();
    empty.message_id = "empty".into();
    empty.event_id = "empty".into();
    empty.text.clear();
    empty.is_final = true;
    assert!(h.ingest(&empty).is_err());
    empty.operation = "snapshot".into();
    assert!(h.ingest(&empty).is_err());
    let mut bad = event();
    bad.role = "shell".into();
    assert!(h.ingest(&bad).is_err());
}

#[test]
fn version_one_upgrade_preserves_messages_events_and_foreign_keys() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let mut h = History::open(&path).unwrap();
    h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
        .unwrap();
    let mut e = event();
    e.is_final = true;
    h.ingest(&e).unwrap();
    drop(h);
    let c = rusqlite::Connection::open(&path).unwrap();
    let schema: String = c
        .query_row(
            "SELECT sql FROM sqlite_master WHERE name='history_messages'",
            [],
            |r| r.get(0),
        )
        .unwrap();
    let legacy = schema
        .replace("\"history_messages\"", "history_messages_legacy")
        .replace("history_messages (", "history_messages_legacy (")
        .replace(
            "'user','assistant','tool','system'",
            "'user','assistant','tool'",
        )
        .replace(
            "CHECK(length(text)>0 OR json_array_length(content_blocks)>0)",
            "CHECK(length(text)>0)",
        );
    c.execute_batch(&format!("ALTER TABLE history_sessions DROP COLUMN client_version; PRAGMA foreign_keys=OFF; BEGIN; {legacy}; INSERT INTO history_messages_legacy SELECT * FROM history_messages; DROP TABLE history_messages; ALTER TABLE history_messages_legacy RENAME TO history_messages; PRAGMA user_version=1; COMMIT;")).unwrap();
    let before: (i64, i64) = c
        .query_row("SELECT ctime,mtime FROM history_messages", [], |r| {
            Ok((r.get(0)?, r.get(1)?))
        })
        .unwrap();
    drop(c);
    let mut h = History::open(&path).unwrap();
    assert_eq!(h.ingest(&e).unwrap(), IngestResult::Duplicate);
    assert_eq!(h.messages("s1").unwrap()[0].text, "你好");
    let mut system = event();
    system.event_id = "system".into();
    system.message_id = "system".into();
    system.role = "system".into();
    h.ingest(&system).unwrap();
    let c = rusqlite::Connection::open(path).unwrap();
    assert_eq!(
        c.pragma_query_value(None, "user_version", |r| r.get::<_, i64>(0))
            .unwrap(),
        4
    );
    assert_eq!(
        c.query_row(
            "SELECT ctime,mtime FROM history_messages WHERE message_id='m1'",
            [],
            |r| Ok((r.get::<_, i64>(0)?, r.get::<_, i64>(1)?))
        )
        .unwrap(),
        before
    );
    assert_eq!(
        c.query_row("SELECT count(*) FROM pragma_foreign_key_check", [], |r| r
            .get::<_, i64>(
            0
        ))
        .unwrap(),
        0
    );
}

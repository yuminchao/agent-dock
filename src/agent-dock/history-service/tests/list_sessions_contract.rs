use agent_dock_history::{History, HistoryEvent, ListSessionsRequest};
use serde_json::json;

#[test]
fn real_sessions_filter_page_count_and_survive_history_delete() {
    let dir = tempfile::tempdir().unwrap();
    let mut h = History::open(&dir.path().join("history.db")).unwrap();
    for (w, c, s) in [
        ("w1", "c1", "s1"),
        ("w1", "c2", "s2"),
        ("w2", "c3", "s3"),
        ("w2", "c3", "empty"),
    ] {
        h.register(w, "项目快照", c, "codex", s, "会话快照", "native")
            .unwrap();
        if s != "empty" {
            h.ingest(&HistoryEvent {
                event_id: "e".into(),
                workspace_id: w.into(),
                client_id: c.into(),
                session_id: s.into(),
                pane_id: "p".into(),
                native_session_id: "native".into(),
                message_id: "m".into(),
                role: "assistant".into(),
                revision: 1,
                operation: "snapshot".into(),
                text: "正文".into(),
                content_blocks: json!([]),
                occurred_at_ms: 100,
                is_final: false,
                quoted_or_pasted: false,
            })
            .unwrap();
        }
    }
    let all = h.list_sessions(&ListSessionsRequest::default()).unwrap();
    assert_eq!(
        all.iter().map(|s| s.id.as_str()).collect::<Vec<_>>(),
        vec!["s3", "s2", "s1", "empty"]
    );
    assert_eq!(all[0].message_count, 1);
    assert_eq!(all[0].last_message_at, Some(100));
    assert_eq!(all[3].message_count, 0);
    assert_eq!(all[3].last_message_at, None);
    let page = h
        .list_sessions(&ListSessionsRequest {
            workspace_id: Some("w1".into()),
            offset: 1,
            limit: 1,
            ..Default::default()
        })
        .unwrap();
    assert_eq!(page[0].id, "s1");
    assert_eq!(
        h.list_sessions(&ListSessionsRequest {
            client_id: Some("c2".into()),
            ..Default::default()
        })
        .unwrap()[0]
            .id,
        "s2"
    );
    h.delete_session_history("s2").unwrap();
    let retained = h
        .list_sessions(&ListSessionsRequest {
            client_id: Some("c2".into()),
            ..Default::default()
        })
        .unwrap();
    assert_eq!(retained[0].session_name, "会话快照");
    assert_eq!(retained[0].workspace_name, "项目快照");
    assert_eq!(retained[0].message_count, 0);
    assert!(
        h.list_sessions(&ListSessionsRequest {
            limit: 0,
            ..Default::default()
        })
        .is_err()
    );
    assert!(
        h.list_sessions(&ListSessionsRequest {
            limit: 101,
            ..Default::default()
        })
        .is_err()
    );
}

#[test]
fn hidden_ancestors_are_filtered_and_large_snapshots_are_bounded() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let mut h = History::open(&path).unwrap();
    h.register("w", "项目", "c", "codex", "s", "会话", "n")
        .unwrap();
    let connection = rusqlite::Connection::open(&path).unwrap();
    for table in ["history_workspaces", "history_clients", "history_sessions"] {
        connection
            .execute(&format!("UPDATE {table} SET isvalid=0"), [])
            .unwrap();
        assert!(
            h.list_sessions(&ListSessionsRequest::default())
                .unwrap()
                .is_empty()
        );
        connection
            .execute(&format!("UPDATE {table} SET isvalid=1"), [])
            .unwrap();
    }
    h.register("w", "项目", "c", "codex", "s2", "会话", "n")
        .unwrap();
    connection
        .execute(
            "UPDATE history_sessions SET name=?1",
            ["长".repeat(200_000)],
        )
        .unwrap();
    let result = h.list_sessions(&ListSessionsRequest::default());
    assert!(
        matches!(
            result,
            Err(agent_dock_history::HistoryError::ResultTooLarge)
        ),
        "{result:?}"
    );
}

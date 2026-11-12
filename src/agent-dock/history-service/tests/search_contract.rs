use agent_dock_history::{History, HistoryEvent, IngestResult, SearchRequest};
fn event(w: &str, s: &str, n: i64, text: &str) -> HistoryEvent {
    HistoryEvent {
        event_id: format!("e{n}"),
        workspace_id: w.into(),
        client_id: format!("c{w}"),
        session_id: s.into(),
        pane_id: "p".into(),
        native_session_id: s.into(),
        message_id: format!("m{n}"),
        role: "assistant".into(),
        revision: 0,
        operation: "snapshot".into(),
        text: text.into(),
        content_blocks: serde_json::json!([]),
        occurred_at_ms: n,
        is_final: true,
        quoted_or_pasted: false,
    }
}
#[test]
fn scope_literals_context_and_fenced_delete() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("h.db");
    let mut h = History::open(&path).unwrap();
    for (w, s) in [("w1", "s1"), ("w1", "s2"), ("w2", "s3"), ("w2", "s4")] {
        h.register(w, w, &format!("c{w}"), "codex", s, s, s)
            .unwrap();
        h.ingest(&event(w, s, 1, "连接超时 %_\\")).unwrap();
    }
    let mut q = SearchRequest {
        query: "连接超时".into(),
        limit: 100,
        ..Default::default()
    };
    assert_eq!(h.search(&q).unwrap().len(), 4);
    q.workspace_id = Some("w1".into());
    assert_eq!(h.search(&q).unwrap().len(), 2);
    for query in ["%", "_", "\\"] {
        q.query = query.into();
        assert_eq!(h.search(&q).unwrap().len(), 2);
    }
    q.query = "' OR 1=1 --".into();
    assert!(h.search(&q).unwrap().is_empty());
    q.query = "连接".into();
    q.role = Some("user".into());
    assert!(h.search(&q).unwrap().is_empty());
    q.role = None;
    q.from_ms = Some(2);
    assert!(h.search(&q).unwrap().is_empty());
    q.from_ms = None;
    let id = h
        .search(&q)
        .unwrap()
        .iter()
        .find(|m| m.session_id == "s1")
        .unwrap()
        .message_row_id;
    assert_eq!(h.context(id, 50, 50).unwrap().len(), 1);
    let generation = h.capture_generation("s1").unwrap();
    h.delete_session_history("s1").unwrap();
    assert!(h.context(id, 1, 1).unwrap().is_empty());
    assert_eq!(
        h.ingest_captured(&event("w1", "s1", 2, "新消息"), generation)
            .unwrap(),
        IngestResult::Stale
    );
    let generation = h.capture_generation("s1").unwrap();
    assert_eq!(
        h.ingest_captured(&event("w1", "s1", 1, "旧消息"), generation)
            .unwrap(),
        IngestResult::Stale
    );
    assert_eq!(
        h.ingest_captured(&event("w1", "s1", 2, "新消息"), generation)
            .unwrap(),
        IngestResult::Applied
    );
    assert!(h.messages("s1").unwrap()[0].id > id);
    drop(h);
    let h = History::open(&path).unwrap();
    assert!(h.context(id, 1, 1).unwrap().is_empty());
    assert_eq!(h.search(&q).unwrap().len(), 1);
}
#[test]
fn hundred_thousand_pagination_and_cancel() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("large.db");
    let mut h = History::open(&path).unwrap();
    h.register("w", "项目", "cw", "codex", "s", "会话", "s")
        .unwrap();
    let mut c = rusqlite::Connection::open(&path).unwrap();
    let start = std::time::Instant::now();
    let tx = c.transaction().unwrap();
    tx.execute_batch("WITH RECURSIVE n(x) AS(VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<100000) INSERT INTO history_messages(workspace_id,client_id,session_id,pane_id,native_session_id,message_id,role,text,occurred_at_ms,ctime,mtime) SELECT 'w','cw','s','p','s',CAST(x AS TEXT),'assistant','中文连接超时 English',x,1,1 FROM n;").unwrap();
    tx.commit().unwrap();
    eprintln!("fixture 100000: {:?}", start.elapsed());
    let q = SearchRequest {
        query: "连接超时".into(),
        offset: 50000,
        limit: 100,
        ..Default::default()
    };
    let start = std::time::Instant::now();
    let page = h.search(&q).unwrap();
    assert_eq!(page.len(), 100);
    assert_eq!(page[0].occurred_at_ms, 50000);
    eprintln!("page offset50000: {:?}", start.elapsed());
    let handle = h.interrupt_handle();
    let (send, receive) = std::sync::mpsc::channel();
    let thread = std::thread::spawn(move || {
        send.send(()).unwrap();
        h.search(&SearchRequest {
            query: "不存在".repeat(80),
            limit: 100,
            ..Default::default()
        })
    });
    receive.recv().unwrap();
    let mut attempts = 0;
    while !thread.is_finished() {
        handle.interrupt();
        attempts += 1;
        std::thread::yield_now();
    }
    assert!(matches!(
        thread.join().unwrap(),
        Err(agent_dock_history::HistoryError::Cancelled)
    ));
    eprintln!("cancel attempts: {attempts}");
}
#[test]
fn blocks_limits_hidden_ancestors_and_v2_migration() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("v2.db");
    let mut h = History::open(&path).unwrap();
    h.register("w", "项目", "cw", "codex", "s", "会话", "s")
        .unwrap();
    let mut e = event("w", "s", 1, "");
    e.content_blocks = serde_json::json!([{"text":"块内命中"}]);
    h.ingest(&e).unwrap();
    let q = SearchRequest {
        query: "块内".into(),
        limit: 1,
        ..Default::default()
    };
    assert!(h.search(&q).unwrap()[0].snippet.contains("块内"));
    assert!(
        h.search(&SearchRequest {
            limit: 101,
            ..q.clone()
        })
        .is_err()
    );
    assert!(
        h.search(&SearchRequest {
            query: "中".repeat(257),
            ..q.clone()
        })
        .is_err()
    );
    assert!(h.context(1, 51, 0).is_err());
    drop(h);
    let c = rusqlite::Connection::open(&path).unwrap();
    c.execute_batch("ALTER TABLE history_sessions DROP COLUMN client_version; DROP TABLE history_tombstones; ALTER TABLE history_sessions DROP COLUMN capture_generation; PRAGMA user_version=2;").unwrap();
    drop(c);
    let h = History::open(&path).unwrap();
    assert_eq!(h.capture_generation("s").unwrap(), 0);
    assert_eq!(h.search(&q).unwrap().len(), 1);
    let c = rusqlite::Connection::open(&path).unwrap();
    c.execute("UPDATE history_clients SET isvalid=0", [])
        .unwrap();
    assert!(h.search(&q).unwrap().is_empty());
    assert!(h.context(1, 1, 1).unwrap().is_empty());
}
#[test]
fn snippets_keep_tail_matches_bounded() {
    let dir = tempfile::tempdir().unwrap();
    let mut h = History::open(&dir.path().join("h.db")).unwrap();
    h.register("w", "w", "cw", "codex", "s", "s", "s").unwrap();
    for (n, query) in [(1, "尾部😀"), (2, "needle")] {
        let text = format!(
            "{}{}",
            "前😀".repeat(300),
            if n == 1 { "尾部😀" } else { "NEEDLE" }
        );
        h.ingest(&event("w", "s", n, &text)).unwrap();
        let hits = h
            .search(&SearchRequest {
                query: query.into(),
                limit: 10,
                ..Default::default()
            })
            .unwrap();
        assert_eq!(hits.len(), 1);
        assert!(hits[0].snippet.chars().count() <= 256);
        assert!(hits[0].snippet.to_ascii_lowercase().contains(query));
    }
}
#[test]
fn literal_controls_context_ties_and_blocks_tail() {
    let dir = tempfile::tempdir().unwrap();
    let mut h = History::open(&dir.path().join("h.db")).unwrap();
    h.register("w", "w", "cw", "codex", "s", "s", "s").unwrap();
    for n in 1..=5 {
        let mut e = event("w", "s", n, if n == 1 { "%_\\" } else { "plain control" });
        e.occurred_at_ms = 7;
        if n == 5 {
            e.pane_id = "other".into();
        }
        h.ingest(&e).unwrap();
    }
    for query in ["%", "_", "\\"] {
        assert_eq!(
            h.search(&SearchRequest {
                query: query.into(),
                limit: 100,
                ..Default::default()
            })
            .unwrap()
            .len(),
            1
        );
    }
    let page = h
        .search(&SearchRequest {
            limit: 100,
            ..Default::default()
        })
        .unwrap();
    let target = page
        .iter()
        .find(|hit| hit.message_row_id == page[2].message_row_id)
        .unwrap();
    let context = h.context(target.message_row_id, 1, 1).unwrap();
    assert_eq!(context.len(), 3);
    assert!(context.iter().all(|m| m.pane_id == "p"));
    assert!(context.windows(2).all(|w| w[0].id < w[1].id));
    assert_eq!(h.context(target.message_row_id, 0, 0).unwrap().len(), 1);
    let mut e = event("w", "s", 6, "unmatched text");
    e.content_blocks = serde_json::json!([{"text":format!("{}尾部😀", "中".repeat(600))}]);
    h.ingest(&e).unwrap();
    let hit = h
        .search(&SearchRequest {
            query: "尾部😀".into(),
            limit: 1,
            ..Default::default()
        })
        .unwrap()
        .remove(0);
    assert!(hit.snippet.contains("尾部😀"));
    assert!(hit.snippet.chars().count() <= 256);
}

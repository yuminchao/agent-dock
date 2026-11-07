use agent_dock_history::History;
use rusqlite::Connection;

#[test]
fn schema_requires_five_history_tables_with_lifecycle_columns() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let _history = History::open(&path).unwrap();
    let connection = Connection::open(path).unwrap();
    let tables: Vec<String> = connection
        .prepare("SELECT name FROM sqlite_master WHERE type='table' AND name LIKE 'history_%'")
        .unwrap()
        .query_map([], |row| row.get(0))
        .unwrap()
        .collect::<Result<_, _>>()
        .unwrap();
    assert_eq!(tables.len(), 5, "迁移必须创建五张历史表");
    for table in tables {
        let columns: Vec<(String, i64)> = connection
            .prepare(&format!("PRAGMA table_info({table})"))
            .unwrap()
            .query_map([], |row| Ok((row.get(1)?, row.get(3)?)))
            .unwrap()
            .collect::<Result<_, _>>()
            .unwrap();
        for name in ["isvalid", "ctime", "mtime"] {
            assert!(
                columns
                    .iter()
                    .any(|(column, required)| column == name && *required == 1)
            );
        }
    }
}

#[test]
fn constraints_reject_invalid_json_roles_and_cross_project_identity() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let mut h = History::open(&path).unwrap();
    h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
        .unwrap();
    let c = Connection::open(path).unwrap();
    c.pragma_update(None, "foreign_keys", "ON").unwrap();
    assert_eq!(
        c.pragma_query_value(None, "user_version", |r| r.get::<_, i64>(0))
            .unwrap(),
        1
    );
    for table in [
        "history_clients",
        "history_sessions",
        "history_messages",
        "history_events",
    ] {
        let count: i64 = c
            .query_row(
                &format!("SELECT count(*) FROM pragma_foreign_key_list('{table}')"),
                [],
                |r| r.get(0),
            )
            .unwrap();
        assert!(count > 0, "{table} 缺少外键");
    }
    let insert = "INSERT INTO history_messages(workspace_id,client_id,session_id,pane_id,native_session_id,message_id,role,text,content_blocks,ctime,mtime,occurred_at_ms) VALUES(?1,'c1','s1','p1','native1','m1',?2,'文本',?3,1,1,1)";
    assert!(
        c.execute(insert, rusqlite::params!["w2", "assistant", "[]"])
            .is_err()
    );
    assert!(
        c.execute(insert, rusqlite::params!["w1", "shell", "[]"])
            .is_err()
    );
    assert!(
        c.execute(insert, rusqlite::params!["w1", "assistant", "bad json"])
            .is_err()
    );
    c.execute(insert, rusqlite::params!["w1", "assistant", "[]"])
        .unwrap();
    assert!(
        c.execute(insert, rusqlite::params!["w1", "assistant", "[]"])
            .is_err()
    );
    for table in [
        "history_workspaces",
        "history_clients",
        "history_sessions",
        "history_messages",
    ] {
        assert!(
            c.execute(&format!("UPDATE {table} SET isvalid=2"), [])
                .is_err()
        );
    }
}

#[test]
fn event_storage_retains_digest_without_duplicate_full_text() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let _h = History::open(&path).unwrap();
    let c = Connection::open(path).unwrap();
    let columns: Vec<String> = c
        .prepare("PRAGMA table_info(history_events)")
        .unwrap()
        .query_map([], |r| r.get(1))
        .unwrap()
        .collect::<Result<_, _>>()
        .unwrap();
    assert!(columns.iter().any(|name| name == "payload_hash"));
    assert!(!columns.iter().any(|name| name == "payload"));
}

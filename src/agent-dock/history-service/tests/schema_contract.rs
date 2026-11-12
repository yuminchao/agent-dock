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
    assert_eq!(tables.len(), 6, "迁移必须创建六张历史表");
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
        4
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

#[test]
fn lifecycle_defaults_and_composite_foreign_keys_are_enforced() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let mut h = History::open(&path).unwrap();
    h.register("w1", "项目一", "c1", "codex", "s1", "会话一", "n1")
        .unwrap();
    h.register("w2", "项目二", "c2", "codex", "s2", "会话二", "n2")
        .unwrap();
    let c = Connection::open(path).unwrap();
    c.pragma_update(None, "foreign_keys", "ON").unwrap();
    for table in [
        "history_workspaces",
        "history_clients",
        "history_sessions",
        "history_messages",
        "history_events",
    ] {
        for (column, default) in [("isvalid", "1"), ("ctime", "0"), ("mtime", "0")] {
            let metadata:(String,i64,String)=c.query_row(&format!("SELECT type,\"notnull\",dflt_value FROM pragma_table_info('{table}') WHERE name=?1"),[column],|r|Ok((r.get(0)?,r.get(1)?,r.get(2)?))).unwrap();
            assert_eq!(metadata, ("INTEGER".into(), 1, default.into()));
        }
    }
    assert!(c.execute("INSERT INTO history_sessions(id,client_id,workspace_id,name,ctime,mtime) VALUES('forged','c1','w2','伪造',1,1)",[]).is_err());
    assert!(c.execute("INSERT INTO history_messages(workspace_id,client_id,session_id,pane_id,native_session_id,message_id,role,text,occurred_at_ms,ctime,mtime) VALUES('w2','c2','s1','p','n1','m','assistant','文本',1,1,1)",[]).is_err());
    let event = "INSERT INTO history_events(session_id,pane_id,native_session_id,event_id,message_id,revision,operation,payload_hash,isvalid,ctime,mtime) VALUES('s1',?1,'n1','e','m',1,'delta',?2,?3,1,1)";
    c.execute("INSERT INTO history_messages(workspace_id,client_id,session_id,pane_id,native_session_id,message_id,role,text,occurred_at_ms,ctime,mtime) VALUES('w1','c1','s1','p','n1','m','assistant','文本',1,1,1)",[]).unwrap();
    let digest = "a".repeat(64);
    assert!(
        c.execute(event, rusqlite::params!["other-pane", digest, 1])
            .is_err()
    );
    assert!(c.execute(event, rusqlite::params!["p", digest, 2]).is_err());
    c.execute(event, rusqlite::params!["p", digest, 1]).unwrap();
    assert!(
        c.execute("UPDATE history_events SET isvalid=2", [])
            .is_err()
    );
}

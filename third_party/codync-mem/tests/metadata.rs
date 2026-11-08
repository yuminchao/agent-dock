use codync_mem::{rusqlite::Connection, schema};
#[test]
fn fresh_repeat_and_constraints() {
    let c = Connection::open_in_memory().unwrap();
    schema::migrate(&c).unwrap();
    schema::migrate(&c).unwrap();
    let mut s = c.prepare("SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'").unwrap();
    for t in s.query_map([], |r| r.get::<_, String>(0)).unwrap() {
        let t = t.unwrap();
        for f in ["isvalid", "ctime", "mtime"] {
            let n: i64 = c
                .query_row(
                    &format!(
                        "SELECT count(*) FROM pragma_table_info('{t}') WHERE name=?1 AND type='INTEGER' AND [notnull]=1"
                    ),
                    [f],
                    |r| r.get(0),
                )
                .unwrap();
            assert_eq!(n, 1, "{t}.{f}");
        }
    }
    assert!(c.execute("INSERT INTO memory_dreams(bot,at,isvalid) VALUES('b',1,2)", []).is_err());
    let (ct, mt): (i64, i64) =
        c.query_row("SELECT ctime,mtime FROM memory_meta", [], |r| Ok((r.get(0)?, r.get(1)?))).unwrap();
    assert!(ct > 1_700_000_000_000 && mt >= ct);
}
#[test]
fn migration_failure_is_atomic() {
    let c = Connection::open_in_memory().unwrap();
    c.execute_batch("CREATE TABLE memory_dream_lines(broken TEXT)").unwrap();
    assert!(schema::migrate(&c).is_err());
    let n: i64 = c.query_row("SELECT count(*) FROM sqlite_master WHERE name='memory_meta'", [], |r| r.get(0)).unwrap();
    assert_eq!(n, 0);
}
#[test]
fn legacy_preserves_observation_and_historical_times() {
    let c = Connection::open_in_memory().unwrap();
    schema::migrate(&c).unwrap();
    let tables = {
        let mut s = c.prepare("SELECT name FROM sqlite_master WHERE type='table' AND name LIKE 'memory_%'").unwrap();
        s.query_map([], |r| r.get::<_, String>(0)).unwrap().collect::<Result<Vec<_>, _>>().unwrap()
    };
    for t in tables {
        for f in ["isvalid", "ctime", "mtime"] {
            c.execute_batch(&format!("ALTER TABLE {t} DROP COLUMN {f}")).unwrap();
        }
    }
    c.execute_batch("UPDATE memory_meta SET value=2 WHERE key='schema'; DROP TABLE memory_facts; DROP TABLE memory_dream_lines; ALTER TABLE memory_files RENAME COLUMN observed_mtime TO mtime; INSERT INTO memory_files(bot,name,hash,size,mtime,tokens,version,updated_at,rev) VALUES('a','x.md','h',3,123,1,1,42,7); INSERT INTO memory_dreams(bot,at) VALUES('a',19)").unwrap();
    schema::migrate(&c).unwrap();
    schema::migrate(&c).unwrap();
    let v: (i64, i64, i64, i64) = c
        .query_row("SELECT observed_mtime,updated_at,rev,ctime FROM memory_files", [], |r| {
            Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?))
        })
        .unwrap();
    assert_eq!((v.0, v.1, v.2), (123, 42, 7));
    assert!(v.3 > 1_700_000_000_000);
    let at: i64 = c.query_row("SELECT at FROM memory_dreams", [], |r| r.get(0)).unwrap();
    assert_eq!(at, 19);
}
#[test]
fn runtime_writes_use_real_management_time_and_preserve_creation() {
    use codync_mem::files::{self, Author, Cause, Change, Fact};
    let c = Connection::open_in_memory().unwrap();
    schema::migrate(&c).unwrap();
    let change = Change {
        bot: Some("a"),
        name: "MEMORY.md",
        content: Some("hello"),
        author: Author::Computer,
        author_bot: None,
        cause: Cause::Edit,
        message: None,
        mtime: 123,
        size: 5,
    };
    files::record(&c, &change, 7, 9).unwrap();
    files::set_origin(
        &c,
        Some("a"),
        &Fact { text: "hello".into(), author: Author::Computer, author_bot: None, message: None, at: 3 },
    )
    .unwrap();
    c.execute_batch("UPDATE memory_files SET ctime=111,mtime=1; UPDATE memory_facts SET ctime=222,mtime=1").unwrap();
    files::record(&c, &change, 8, 10).unwrap();
    files::observed(&c, Some("a"), "MEMORY.md", 456, 5).unwrap();
    files::set_origin(
        &c,
        Some("a"),
        &Fact { text: "hello".into(), author: Author::Computer, author_bot: None, message: None, at: 4 },
    )
    .unwrap();
    for (t, ct) in [("memory_files", 111), ("memory_facts", 222)] {
        let v: (i64, i64) =
            c.query_row(&format!("SELECT ctime,mtime FROM {t}"), [], |r| Ok((r.get(0)?, r.get(1)?))).unwrap();
        assert_eq!(v.0, ct);
        assert!(v.1 > 1_700_000_000_000);
    }
    let ct: i64 = c.query_row("SELECT min(ctime) FROM memory_file_versions", [], |r| r.get(0)).unwrap();
    assert!(ct > 1_700_000_000_000);
    assert_eq!(files::get(&c, Some("a"), "MEMORY.md").unwrap().unwrap().mtime, 456);
}

#[test]
fn logs_tombstones_and_legacy_copy_have_management_metadata() {
    use codync_mem::{dream, legacy, store};
    let c = Connection::open_in_memory().unwrap();
    schema::migrate(&c).unwrap();
    let d = dream::begin(&c, "a", 7).unwrap();
    dream::record_line(&c, d, true, "hello").unwrap();
    dream::record_file(&c, d, 1).unwrap();
    store::bury(&c, Some("a"), ["hello"], ["msg"]).unwrap();
    c.execute_batch("INSERT INTO memory_entries(id,bot,state,text,author,created_at,updated_at,rev) VALUES(1,'a','active','legacy','computer',3,4,5); INSERT INTO memory_dream_changes(dream,entry,change) VALUES(1,1,'added')").unwrap();
    legacy::finish(&c).unwrap();
    for t in ["memory_dreams", "memory_dream_lines", "memory_dream_files", "memory_tombstones"] {
        let n: i64 = c
            .query_row(
                &format!("SELECT count(*) FROM {t} WHERE isvalid=1 AND ctime>1700000000000 AND mtime>=ctime"),
                [],
                |r| r.get(0),
            )
            .unwrap();
        let total: i64 = c.query_row(&format!("SELECT count(*) FROM {t}"), [], |r| r.get(0)).unwrap();
        assert_eq!(n, total, "{t}");
        assert!(n > 0);
    }
}
#[test]
fn malformed_schemas_are_rejected_without_changing_existing_data() {
    for damage in [
        "DROP TABLE memory_facts",
        "ALTER TABLE memory_dreams DROP COLUMN ctime; ALTER TABLE memory_dreams ADD COLUMN ctime TEXT DEFAULT '0'",
        "ALTER TABLE memory_dreams DROP COLUMN ctime; ALTER TABLE memory_dreams ADD COLUMN ctime INTEGER DEFAULT 0",
        "ALTER TABLE memory_dreams DROP COLUMN ctime; ALTER TABLE memory_dreams ADD COLUMN ctime TEXT NOT NULL DEFAULT 0",
        "ALTER TABLE memory_dreams DROP COLUMN mtime; ALTER TABLE memory_dreams ADD COLUMN mtime INTEGER NOT NULL DEFAULT 5",
        "ALTER TABLE memory_dreams DROP COLUMN isvalid; ALTER TABLE memory_dreams ADD COLUMN isvalid INTEGER NOT NULL DEFAULT 1",
        "UPDATE memory_meta SET value=-1 WHERE key='schema'",
        "UPDATE memory_meta SET value=5 WHERE key='schema'",
    ] {
        let c = Connection::open_in_memory().unwrap();
        schema::migrate(&c).unwrap();
        c.execute_batch("INSERT INTO memory_tombstones(scope,hash,ctime,mtime) VALUES('a','kept',0,0); INSERT INTO memory_dreams(bot,at,ctime,mtime) VALUES('a',42,111,222)").unwrap();
        c.execute_batch(damage).unwrap();
        let before: String = c
            .query_row("SELECT group_concat(sql,';') FROM (SELECT sql FROM sqlite_master ORDER BY name)", [], |r| {
                r.get(0)
            })
            .unwrap();
        assert!(schema::migrate(&c).is_err(), "accepted {damage}");
        let after: String = c
            .query_row("SELECT group_concat(sql,';') FROM (SELECT sql FROM sqlite_master ORDER BY name)", [], |r| {
                r.get(0)
            })
            .unwrap();
        assert_eq!(before, after, "{damage}");
        let values: (String, i64, i64) = c
            .query_row("SELECT hash,ctime,mtime FROM memory_tombstones", [], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)))
            .unwrap();
        assert_eq!(values, ("kept".into(), 0, 0));
    }
}
#[test]
fn finished_legacy_schema_is_supported() {
    let c = Connection::open_in_memory().unwrap();
    schema::migrate(&c).unwrap();
    codync_mem::legacy::finish(&c).unwrap();
    schema::migrate(&c).unwrap();
    let n: i64 = c
        .query_row("SELECT count(*) FROM sqlite_master WHERE type='table' AND name LIKE 'memory_%'", [], |r| r.get(0))
        .unwrap();
    assert_eq!(n, 8);
}
#[test]
fn upserts_do_not_reactivate_invalid_rows() {
    use codync_mem::files::{self, Author, Cause, Change, Fact};
    let c = Connection::open_in_memory().unwrap();
    schema::migrate(&c).unwrap();
    let change = Change {
        bot: Some("a"),
        name: "MEMORY.md",
        content: Some("hello"),
        author: Author::Computer,
        author_bot: None,
        cause: Cause::Edit,
        message: None,
        mtime: 123,
        size: 5,
    };
    files::record(&c, &change, 7, 9).unwrap();
    c.execute_batch("UPDATE memory_files SET isvalid=0,ctime=111;UPDATE memory_facts SET isvalid=0,ctime=222").unwrap();
    files::record(&c, &change, 8, 10).unwrap();
    files::set_origin(
        &c,
        Some("a"),
        &Fact { text: "hello".into(), author: Author::Computer, author_bot: None, message: None, at: 3 },
    )
    .unwrap();
    for (table, created) in [("memory_files", 111), ("memory_facts", 222)] {
        let v: (i64, i64) =
            c.query_row(&format!("SELECT isvalid,ctime FROM {table}"), [], |r| Ok((r.get(0)?, r.get(1)?))).unwrap();
        assert_eq!(v, (0, created));
    }
}

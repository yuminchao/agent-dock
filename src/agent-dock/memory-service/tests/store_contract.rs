use agent_dock_memory::{
    scope::{Actor, Context, Scope},
    store::Store,
};
fn ctx(actor: Actor) -> Context {
    Context {
        workspace_id: "{abc-123}".into(),
        actor,
    }
}
fn scope() -> Scope {
    Scope::Project("{abc-123}".into())
}
#[test]
fn stale_writer_and_scope_escape_are_rejected() {
    let d = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let c = ctx(Actor::User);
    let v = s.write(&c, scope(), "lesson.md", 0, "manual").unwrap();
    assert!(s.write(&c, scope(), "lesson.md", 0, "stale").is_err());
    assert_eq!(s.read(&c, scope(), "lesson.md").unwrap(), v);
    for n in [
        "../escape.md",
        "C:/escape.md",
        "x.md:secret",
        "adr/../../x.md",
        "CON.md",
    ] {
        assert!(s.write(&c, scope(), n, 0, "x").is_err());
    }
    assert!(
        s.read(&c, Scope::Project("other".into()), "lesson.md")
            .is_err()
    );
}
#[test]
fn external_changes_and_protected_append_survive_reopen() {
    let d = tempfile::tempdir().unwrap();
    let c = ctx(Actor::User);
    let a = ctx(Actor::Agent);
    let mut s = Store::new(d.path().into()).unwrap();
    s.write(&c, scope(), "lesson.md", 0, "manual\n").unwrap();
    let v = s.read(&a, scope(), "lesson.md").unwrap();
    let v = s
        .write(&a, scope(), "lesson.md", v.version, "manual\nadded\n")
        .unwrap();
    assert!(
        s.write(&a, scope(), "lesson.md", v.version, "added\n")
            .is_err()
    );
    assert!(s.delete(&a, scope(), "lesson.md", v.version).is_err());
    drop(s);
    std::fs::write(
        d.path().join("workspaces/{abc-123}/memory/lesson.md"),
        "external\n",
    )
    .unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let v = s.read(&a, scope(), "lesson.md").unwrap();
    assert_eq!(v.content, "external\n");
    assert!(
        s.write(&a, scope(), "lesson.md", v.version, "replace")
            .is_err()
    );
    s.delete(&c, scope(), "lesson.md", v.version).unwrap();
    let gone = s.read(&c, scope(), "lesson.md").unwrap();
    assert!(
        s.write(&a, scope(), "lesson.md", gone.version, "external\n")
            .is_err()
    );
    s.restore(&c, scope(), "lesson.md", gone.version, v.version)
        .unwrap();
}
#[test]
fn independent_instances_serialize_expected_versions() {
    let d = tempfile::tempdir().unwrap();
    let mut x = Store::new(d.path().into()).unwrap();
    let mut y = Store::new(d.path().into()).unwrap();
    let barrier = std::sync::Arc::new(std::sync::Barrier::new(2));
    let b = barrier.clone();
    let t = std::thread::spawn(move || {
        b.wait();
        x.write(&ctx(Actor::User), scope(), "lesson.md", 0, "x")
    });
    barrier.wait();
    let other = y.write(&ctx(Actor::User), scope(), "lesson.md", 0, "y");
    let first = t.join().unwrap();
    assert_ne!(first.is_ok(), other.is_ok());
}

#[test]
fn forgetting_blocks_sources_and_individual_facts_across_files() {
    let d = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let a = ctx(Actor::Agent);
    let u = ctx(Actor::User);
    let v = s
        .write_with_source(
            &a,
            scope(),
            "lesson.md",
            0,
            "first fact\nsecond fact",
            "message-1",
        )
        .unwrap();
    s.delete(&u, scope(), "lesson.md", v.version).unwrap();
    assert!(
        s.write_with_source(&a, scope(), "other.md", 0, "changed wording", "message-1")
            .is_err()
    );
    assert!(
        s.write(&a, scope(), "other.md", 0, "  SECOND  fact  ")
            .is_err()
    );
    let deleted = s.read(&u, scope(), "lesson.md").unwrap().version;
    s.write(&u, scope(), "lesson.md", deleted, "first fact\nsecond fact")
        .unwrap();
}
#[test]
fn personal_is_shared_but_project_is_bound_and_manual_restore_is_protected() {
    let d = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let u = ctx(Actor::User);
    let a = ctx(Actor::Organizer);
    let v = s
        .write(&a, Scope::Personal, "MEMORY.md", 0, "automatic")
        .unwrap();
    let manual = s
        .write(&u, Scope::Personal, "MEMORY.md", v.version, "manual")
        .unwrap();
    assert!(
        s.restore(&a, Scope::Personal, "MEMORY.md", manual.version, v.version)
            .is_err()
    );
    let b = Context {
        workspace_id: "b".into(),
        actor: Actor::User,
    };
    assert_eq!(s.read(&b, Scope::Personal, "MEMORY.md").unwrap(), manual);
    assert!(
        s.write(
            &u,
            Scope::Project("../outside".into()),
            "lesson.md",
            0,
            "bad"
        )
        .is_err()
    );
    s.write(
        &u,
        scope(),
        "lesson.md",
        0,
        "system prompt 配置错误；api_key 从环境读取",
    )
    .unwrap();
}
#[cfg(windows)]
#[test]
fn junction_escape_is_rejected_without_developer_mode() {
    let d = tempfile::tempdir().unwrap();
    let outside = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    std::fs::create_dir_all(d.path().join("workspaces/{abc-123}/memory")).unwrap();
    let junction = d.path().join("workspaces/{abc-123}/memory/adr");
    let output = std::process::Command::new("cmd")
        .arg("/C")
        .arg("mklink")
        .arg("/J")
        .arg(junction.to_string_lossy().replace('/', "\\"))
        .arg(outside.path().to_string_lossy().replace('/', "\\"))
        .output()
        .unwrap();
    assert!(
        output.status.success(),
        "junction creation failed: {:?}",
        output
    );
    assert!(
        s.write(&ctx(Actor::User), scope(), "adr/0001-test.md", 0, "escape")
            .is_err()
    );
    assert!(!outside.path().join("0001-test.md").exists());
    std::fs::remove_dir(junction).unwrap();
}

#[test]
fn new_metadata_tables_have_real_times_and_busy_database_fails_bounded() {
    let d = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let a = ctx(Actor::Agent);
    let u = ctx(Actor::User);
    let v = s
        .write_with_source(&a, scope(), "lesson.md", 0, "remember", "message")
        .unwrap();
    s.delete(&u, scope(), "lesson.md", v.version).unwrap();
    let db = codync_mem::rusqlite::Connection::open(d.path().join("memory.sqlite")).unwrap();
    for table in ["dock_sources", "dock_forgetting"] {
        let mut stmt = db.prepare(&format!("PRAGMA table_info({table})")).unwrap();
        let columns: Vec<String> = stmt
            .query_map([], |r| r.get(1))
            .unwrap()
            .map(Result::unwrap)
            .collect();
        for col in ["isvalid", "ctime", "mtime"] {
            assert!(columns.iter().any(|v| v == col));
        }
        let count:i64=db.query_row(&format!("SELECT COUNT(*) FROM {table} WHERE ctime>0 AND mtime>=ctime AND isvalid IN(0,1)"),[],|r|r.get(0)).unwrap();
        assert!(count > 0);
    }
    db.execute_batch("BEGIN EXCLUSIVE").unwrap();
    let start = std::time::Instant::now();
    assert!(s.write(&u, scope(), "other.md", 0, "blocked").is_err());
    assert!(start.elapsed() < std::time::Duration::from_secs(3));
    db.execute_batch("ROLLBACK").unwrap();
}

#[test]
fn restore_cannot_drop_the_original_forgotten_source() {
    let d = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let a = ctx(Actor::Agent);
    let u = ctx(Actor::User);
    let first = s
        .write_with_source(&a, scope(), "lesson.md", 0, "old A", "source-X")
        .unwrap();
    let second = s
        .write_with_source(&a, scope(), "lesson.md", first.version, "new B", "source-Y")
        .unwrap();
    s.delete(&u, scope(), "lesson.md", second.version).unwrap();
    let gone = s.read(&u, scope(), "lesson.md").unwrap();
    assert!(
        s.restore(&a, scope(), "lesson.md", gone.version, first.version)
            .is_err()
    );
    let restored = s
        .restore(&u, scope(), "lesson.md", gone.version, first.version)
        .unwrap();
    assert_eq!(restored.content, "old A");
}
#[test]
fn unrelated_user_write_does_not_cancel_other_forgotten_facts() {
    let d = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let a = ctx(Actor::Agent);
    let u = ctx(Actor::User);
    let b = s
        .write_with_source(&a, scope(), "lesson.md", 0, "forgotten B", "source-B")
        .unwrap();
    s.delete(&u, scope(), "lesson.md", b.version).unwrap();
    let gone = s.read(&u, scope(), "lesson.md").unwrap();
    let c = s
        .write(&u, scope(), "lesson.md", gone.version, "unrelated C\n")
        .unwrap();
    assert!(
        s.write(
            &a,
            scope(),
            "lesson.md",
            c.version,
            "unrelated C\nforgotten B"
        )
        .is_err()
    );
    s.write(&a, scope(), "lesson.md", c.version, "unrelated C\nfresh D")
        .unwrap();
}
#[cfg(windows)]
#[test]
fn hardlinked_markdown_and_internal_files_are_rejected_without_modifying_fixture() {
    for name in [
        "shared-memory/link.md",
        "memory.sqlite",
        "memory.sqlite-wal",
        "memory.sqlite-shm",
        "memory.sqlite-journal",
        "writer.lock",
        "transaction.json",
        "transaction.stage",
        "transaction.target",
        "transaction.backup",
    ] {
        let d = tempfile::tempdir().unwrap();
        let outside = tempfile::tempdir().unwrap();
        let fixture = outside.path().join("fixture");
        if name == "memory.sqlite" {
            let db = codync_mem::rusqlite::Connection::open(&fixture).unwrap();
            db.execute_batch(
                "CREATE TABLE sentinel(value TEXT);INSERT INTO sentinel VALUES('outside')",
            )
            .unwrap();
        } else {
            std::fs::write(&fixture, "external fixture").unwrap();
        }
        let before = std::fs::read(&fixture).unwrap();
        let target = d.path().join(name);
        std::fs::create_dir_all(target.parent().unwrap()).unwrap();
        std::fs::hard_link(&fixture, &target).unwrap();
        let opened = Store::new(d.path().into());
        if name.ends_with(".md") {
            let mut s = opened.unwrap();
            assert!(
                s.read(&ctx(Actor::Agent), Scope::Personal, "link.md")
                    .is_err()
            );
        } else {
            assert!(opened.is_err(), "internal hardlink accepted: {name}");
        }
        assert_eq!(std::fs::read(&fixture).unwrap(), before);
    }
}

#[test]
fn live_store_versions_recovers_pending_write_without_losing_actor_or_source() {
    use codync_mem::files::Author;
    let d = tempfile::tempdir().unwrap();
    let mut store = Store::new(d.path().into()).unwrap();
    let agent = ctx(Actor::Agent);
    let first = store
        .write_with_source(
            &agent,
            scope(),
            "lesson.md",
            0,
            "before transaction",
            "source-before",
        )
        .unwrap();
    let db = codync_mem::rusqlite::Connection::open(d.path().join("memory.sqlite")).unwrap();
    // 真实 SQLite 写错误发生在正文替换之后；不替换 Store，也不重开服务。
    db.execute_batch("CREATE TRIGGER fail_pending_metadata BEFORE INSERT ON memory_file_versions WHEN NEW.content='pending transaction' BEGIN SELECT RAISE(ABORT,'fixture metadata failure'); END;").unwrap();
    let started = std::time::Instant::now();
    let result = store.write_with_source(
        &agent,
        scope(),
        "lesson.md",
        first.version,
        "pending transaction",
        "source-pending",
    );
    assert!(result.is_err());
    assert!(started.elapsed() < std::time::Duration::from_secs(3));
    assert_eq!(
        std::fs::read_to_string(d.path().join("workspaces/{abc-123}/memory/lesson.md")).unwrap(),
        "pending transaction"
    );
    assert!(d.path().join("transaction.json").exists());
    db.execute_batch("DROP TRIGGER fail_pending_metadata")
        .unwrap();
    let versions = store.versions(&agent, scope(), "lesson.md").unwrap();
    assert_eq!(versions.len(), 2);
    assert_eq!(versions[0].author, Author::Bot);
    let source: String = db
        .query_row(
            "SELECT source FROM dock_sources WHERE version=?1",
            [versions[0].id],
            |r| r.get(0),
        )
        .unwrap();
    assert_eq!(source, "source-pending");
    assert_eq!(
        store.read(&agent, scope(), "lesson.md").unwrap().version,
        versions[0].id as u64
    );
    assert_eq!(
        store.versions(&agent, scope(), "lesson.md").unwrap().len(),
        2
    );
    let appended = store
        .write(
            &agent,
            scope(),
            "lesson.md",
            versions[0].id as u64,
            "automatic replacement remains allowed",
        )
        .unwrap();
    store
        .delete(&ctx(Actor::User), scope(), "lesson.md", appended.version)
        .unwrap();
    assert!(
        store
            .write_with_source(
                &agent,
                scope(),
                "other.md",
                0,
                "new wording",
                "source-pending"
            )
            .is_err()
    );
}

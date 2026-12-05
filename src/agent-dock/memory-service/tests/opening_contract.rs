use agent_dock_memory::{
    opening::build_opening,
    scope::{Actor, Context, Scope},
    store::Store,
    templates,
};
#[test]
fn opening_uses_disk_descriptions_and_all_notes() {
    let d = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let c = Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    };
    s.write(&c, Scope::Personal, "MEMORY.md", 0, "个人摘要")
        .unwrap();
    s.write(&c, Scope::Project("a".into()), "MEMORY.md", 0, "项目摘要")
        .unwrap();
    for n in 0..25 {
        s.write(
            &c,
            Scope::Project("a".into()),
            &format!("topics/n{n}.md"),
            0,
            "---\ndescription: 构建时阅读\n---\nSECRET_BODY",
        )
        .unwrap();
    }
    let o = build_opening(&mut s, &c).unwrap();
    assert_eq!(o.personal_summary, "个人摘要");
    assert_eq!(o.project_summary, "项目摘要");
    assert_eq!(o.notes.len(), 25);
    assert!(!format!("{o:?}").contains("SECRET_BODY"));
    assert!(templates::lesson().contains("根因及证实状态"));
    assert!(templates::adr(1, "测试").contains("status: proposed"));
}
#[test]
fn oversize_edit_preserves_original_and_draft() {
    let d = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let c = Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    };
    let v = s
        .write(&c, Scope::Personal, "MEMORY.md", 0, "旧文")
        .unwrap();
    let draft = "中".repeat(401);
    assert!(
        s.write(&c, Scope::Personal, "MEMORY.md", v.version, &draft)
            .is_err()
    );
    assert_eq!(
        s.read(&c, Scope::Personal, "MEMORY.md").unwrap().content,
        "旧文"
    );
    assert_eq!(
        s.budget_failure().unwrap().draft.as_deref(),
        Some(draft.as_str())
    );
}
#[test]
fn external_edit_is_source_and_invalid_notes_pause_opening() {
    let d = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let c = Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    };
    s.write_note(
        &c,
        Scope::Personal,
        "rules/a.md",
        0,
        "---\ndescription: 原描述\n---\n原文",
    )
    .unwrap();
    std::fs::write(
        d.path().join("shared-memory/rules/a.md"),
        "---\ndescription: 新描述\n---\n新正文",
    )
    .unwrap();
    assert_eq!(
        build_opening(&mut s, &c).unwrap().notes[0].description,
        "新描述"
    );
    std::fs::write(d.path().join("shared-memory/rules/a.md"), "没有描述").unwrap();
    assert!(!build_opening(&mut s, &c).unwrap().problems.is_empty());
    assert_eq!(
        s.read(&c, Scope::Personal, "rules/a.md").unwrap().content,
        "没有描述"
    );
    assert!(
        s.write_note(
            &c,
            Scope::Personal,
            "x.md",
            0,
            "---\ndescription: [错误类型]\n---\n正文"
        )
        .is_err()
    );
}
#[test]
fn adr_permissions_and_duplicate_numbers() {
    let d = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let c = Context {
        workspace_id: "a".into(),
        actor: Actor::Agent,
    };
    let sc = Scope::Project("a".into());
    assert!(
        s.write(
            &c,
            sc.clone(),
            "adr/0001-a.md",
            0,
            "---\ndescription: desc\nstatus: accepted\n---\n正文"
        )
        .is_err()
    );
    s.write_note(&c, sc.clone(), "adr/0001-a.md", 0, &templates::adr(1, "一"))
        .unwrap();
    assert!(
        s.write_note(&c, sc, "adr/0001-b.md", 0, &templates::adr(1, "二"))
            .is_err()
    );
}
#[test]
fn allocator_reserves_history_numbers() {
    let d = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let c = Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    };
    let sc = Scope::Project("a".into());
    let (name, v) = s.create_adr(&c, sc.clone(), "alpha", "一").unwrap();
    assert_eq!(name, "adr/0001-alpha.md");
    s.delete(&c, sc.clone(), &name, v.version).unwrap();
    assert_eq!(
        s.create_adr(&c, sc, "beta", "二").unwrap().0,
        "adr/0002-beta.md"
    );
}
#[test]
fn unsafe_frontmatter_and_external_overbudget_are_preserved() {
    let d = tempfile::tempdir().unwrap();
    let mut s = Store::new(d.path().into()).unwrap();
    let c = Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    };
    for text in [
        "---\ndescription: [list]\n---\nbody",
        "---\ndescription: &x value\nother: *x\n---\nbody",
        "---\ndescription: !tag value\n---\nbody",
        "---\ndescription: ok\nunknown: surprise\n---\nbody",
        "---\ndescription: first\ndescription: duplicate\n---\nbody",
    ] {
        assert!(
            s.write_note(&c, Scope::Personal, "n.md", 0, text).is_err(),
            "{text}"
        );
    }
    s.write(&c, Scope::Personal, "MEMORY.md", 0, "ok").unwrap();
    let huge = "中".repeat(401);
    std::fs::write(d.path().join("shared-memory/MEMORY.md"), &huge).unwrap();
    assert!(!build_opening(&mut s, &c).unwrap().problems.is_empty());
    assert_eq!(
        s.read(&c, Scope::Personal, "MEMORY.md").unwrap().content,
        huge
    );
}
#[test]
fn every_writer_reserves_deleted_adr_numbers_but_allows_original_restore() {
    use agent_dock_memory::protocol::MemoryError;
    let mut failures = Vec::new();
    for entry in ["strict", "legacy", "source"] {
        let d = tempfile::tempdir().unwrap();
        let mut s = Store::new(d.path().into()).unwrap();
        let c = Context {
            workspace_id: "a".into(),
            actor: Actor::User,
        };
        let scope = Scope::Project("a".into());
        let (name, first) = s.create_adr(&c, scope.clone(), "alpha", "旧决策").unwrap();
        s.delete(&c, scope.clone(), &name, first.version).unwrap();
        let content = templates::adr(1, "新决策");
        let result = match entry {
            "strict" => s.write_note(&c, scope.clone(), "adr/0001-beta.md", 0, &content),
            "legacy" => s.write(&c, scope.clone(), "adr/0001-beta.md", 0, &content),
            _ => s.write_with_source(
                &c,
                scope.clone(),
                "adr/0001-beta.md",
                0,
                &content,
                "host:message",
            ),
        };
        if !matches!(result, Err(MemoryError::Conflict)) {
            failures.push(format!("{entry}: {result:?}"));
            continue;
        }
        assert!(
            !d.path()
                .join("workspaces/a/memory/adr/0001-beta.md")
                .exists()
        );
        let deleted = s.read(&c, scope.clone(), &name).unwrap();
        let restored = s
            .restore(&c, scope.clone(), &name, deleted.version, first.version)
            .unwrap();
        assert_eq!(restored.content, first.content);
    }
    assert!(failures.is_empty(), "{failures:?}");
}

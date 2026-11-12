use agent_dock_memory::{
    organizer::{Organizer, RunOutcome, TranscriptRole, VerifiedTranscriptEvent},
    scope::{Actor, Context},
    server::Service,
};
#[test]
fn idle_dedupe_and_no_model_are_explicit() {
    let dir = tempfile::tempdir().unwrap();
    let service = Service::new(dir.path().into()).unwrap();
    let ctx = Context {
        workspace_id: "a".into(),
        actor: Actor::Organizer,
    };
    let mut o = Organizer::new(&service, None);
    let e = VerifiedTranscriptEvent {
        message_id: "1".into(),
        role: TranscriptRole::User,
        text: "hello".into(),
        quoted_or_pasted: false,
        verified_personal_preference: false,
    };
    assert!(o.ingest(&ctx, e.clone(), 100).unwrap());
    assert!(!o.ingest(&ctx, e, 101).unwrap());
    assert_eq!(o.run_due(5099), RunOutcome::Idle);
    assert_eq!(
        o.run_due(300100),
        RunOutcome::Paused("model_not_configured")
    );
}
use agent_dock_memory::{
    model::{Cancellation, Candidate, ModelClient, ModelError, ModelRequest},
    scope::Scope,
};
use std::sync::{
    Arc,
    atomic::{AtomicUsize, Ordering},
};
struct Fake {
    calls: Arc<AtomicUsize>,
    candidates: Vec<Candidate>,
    retry: bool,
}
impl ModelClient for Fake {
    fn extract(&self, _: &ModelRequest, c: &Cancellation) -> Result<Vec<Candidate>, ModelError> {
        assert!(!c.is_cancelled());
        self.calls.fetch_add(1, Ordering::SeqCst);
        if self.retry {
            Err(ModelError::Retryable)
        } else {
            Ok(self.candidates.clone())
        }
    }
}
fn event(id: &str) -> VerifiedTranscriptEvent {
    VerifiedTranscriptEvent {
        message_id: id.into(),
        role: TranscriptRole::User,
        text: "verified user fact".into(),
        quoted_or_pasted: false,
        verified_personal_preference: false,
    }
}
fn context() -> Context {
    Context {
        workspace_id: "a".into(),
        actor: Actor::Organizer,
    }
}
fn candidate(evidence: &str, scope: Scope) -> Candidate {
    Candidate::Write {
        scope,
        name: "MEMORY.md".into(),
        content: "- verified fact\n".into(),
        expected_version: 0,
        evidence: vec![evidence.into()],
    }
}
#[test]
fn sources_debounce_and_restart_cursor() {
    let dir = tempfile::tempdir().unwrap();
    let service = Service::new(dir.path().into()).unwrap();
    let calls = Arc::new(AtomicUsize::new(0));
    let mut o = Organizer::new(
        &service,
        Some(Box::new(Fake {
            calls: calls.clone(),
            candidates: vec![candidate("1", Scope::Project("a".into()))],
            retry: false,
        })),
    );
    let mut quoted = event("q");
    quoted.quoted_or_pasted = true;
    assert!(!o.ingest(&context(), quoted, 0).unwrap());
    for role in [TranscriptRole::Assistant, TranscriptRole::Tool] {
        let mut e = event("t");
        e.role = role;
        assert!(!o.ingest(&context(), e, 0).unwrap());
    }
    o.ingest(&context(), event("1"), 0).unwrap();
    o.ingest(&context(), event("2"), 100).unwrap();
    assert_eq!(o.run_due(300000), RunOutcome::Idle);
    assert_eq!(calls.load(Ordering::SeqCst), 0);
    assert_eq!(o.run_due(300100), RunOutcome::Committed(1));
    assert_eq!(calls.load(Ordering::SeqCst), 1);
    drop(o);
    drop(service);
    let service = Service::new(dir.path().into()).unwrap();
    let mut o = Organizer::new(&service, None);
    assert!(!o.ingest(&context(), event("1"), 0).unwrap());
}
#[test]
fn retry_is_bounded_and_clock_driven() {
    let dir = tempfile::tempdir().unwrap();
    let service = Service::new(dir.path().into()).unwrap();
    let calls = Arc::new(AtomicUsize::new(0));
    let mut o = Organizer::new(
        &service,
        Some(Box::new(Fake {
            calls: calls.clone(),
            candidates: vec![],
            retry: true,
        })),
    );
    o.ingest(&context(), event("1"), 0).unwrap();
    assert_eq!(o.run_due(300000), RunOutcome::RetryScheduled(301000));
    assert_eq!(o.run_due(300999), RunOutcome::Idle);
    assert_eq!(o.run_due(301000), RunOutcome::RetryScheduled(306000));
    assert_eq!(o.run_due(306000), RunOutcome::Paused("model_failed"));
    assert_eq!(o.run_due(400000), RunOutcome::Idle);
    assert_eq!(calls.load(Ordering::SeqCst), 3);
}
#[test]
fn scope_evidence_and_personal_authority_are_checked() {
    for c in [
        candidate("wrong", Scope::Project("a".into())),
        candidate("1", Scope::Project("b".into())),
        candidate("1", Scope::Personal),
    ] {
        let dir = tempfile::tempdir().unwrap();
        let service = Service::new(dir.path().into()).unwrap();
        let mut o = Organizer::new(
            &service,
            Some(Box::new(Fake {
                calls: Arc::new(AtomicUsize::new(0)),
                candidates: vec![c],
                retry: false,
            })),
        );
        o.ingest(&context(), event("1"), 0).unwrap();
        assert_eq!(o.run_due(300000), RunOutcome::Rejected);
    }
}
#[test]
fn disable_drops_queue_and_closed_period_inputs() {
    let dir = tempfile::tempdir().unwrap();
    let service = Service::new(dir.path().into()).unwrap();
    let mut o = Organizer::new(&service, None);
    o.ingest(&context(), event("1"), 0).unwrap();
    let user = service.bind(Context {
        workspace_id: "a".into(),
        actor: Actor::User,
    });
    user.dispatch(r#"{"id":1,"method":"memory.set_enabled","params":{"enabled":false}}"#);
    assert!(o.ingest(&context(), event("closed"), 0).is_err());
    user.dispatch(r#"{"id":2,"method":"memory.set_enabled","params":{"enabled":true}}"#);
    assert_eq!(o.run_due(300000), RunOutcome::Idle);
}
#[test]
fn summary_deletion_quota_is_one_quarter() {
    use agent_dock_memory::store::Store;
    let dir = tempfile::tempdir().unwrap();
    let mut s = Store::new(dir.path().into()).unwrap();
    let agent = Context {
        workspace_id: "a".into(),
        actor: Actor::Agent,
    };
    let first = s
        .write(
            &agent,
            Scope::Personal,
            "MEMORY.md",
            0,
            "- a\n- b\n- c\n- d\n",
        )
        .unwrap();
    assert!(
        s.write(
            &context(),
            Scope::Personal,
            "MEMORY.md",
            first.version,
            "- c\n- d\n"
        )
        .is_err()
    );
    assert!(
        s.write(
            &context(),
            Scope::Personal,
            "MEMORY.md",
            first.version,
            "- b\n- c\n- d\n"
        )
        .is_ok()
    );
}
struct DisableInFlight {
    service: Arc<Service>,
    observed: Arc<AtomicUsize>,
}
impl ModelClient for DisableInFlight {
    fn extract(&self, _: &ModelRequest, c: &Cancellation) -> Result<Vec<Candidate>, ModelError> {
        let user = self.service.bind(Context {
            workspace_id: "a".into(),
            actor: Actor::User,
        });
        user.dispatch(r#"{"id":1,"method":"memory.set_enabled","params":{"enabled":false}}"#);
        assert!(c.is_cancelled());
        self.observed.fetch_add(1, Ordering::SeqCst);
        user.dispatch(r#"{"id":2,"method":"memory.set_enabled","params":{"enabled":true}}"#);
        Ok(vec![candidate("1", Scope::Project("a".into()))])
    }
}
#[test]
fn disable_during_model_cancels_and_reenable_does_not_revive_ticket() {
    let dir = tempfile::tempdir().unwrap();
    let service = Arc::new(Service::new(dir.path().into()).unwrap());
    let observed = Arc::new(AtomicUsize::new(0));
    let mut o = Organizer::new(
        &service,
        Some(Box::new(DisableInFlight {
            service: service.clone(),
            observed: observed.clone(),
        })),
    );
    o.ingest(&context(), event("1"), 0).unwrap();
    assert_eq!(o.run_due(300000), RunOutcome::Rejected);
    assert_eq!(observed.load(Ordering::SeqCst), 1);
    assert!(!dir.path().join("workspaces/a/memory/MEMORY.md").exists());
}
#[test]
fn manual_content_and_forgotten_fact_cannot_be_replaced() {
    for manual in [true, false] {
        let dir = tempfile::tempdir().unwrap();
        let service = Service::new(dir.path().into()).unwrap();
        let user = service.bind(Context {
            workspace_id: "a".into(),
            actor: Actor::User,
        });
        let initial=user.dispatch(r#"{"id":1,"method":"memory.write","params":{"scope":"project","name":"MEMORY.md","expected":0,"content":"- manual fact\n"}}"#);
        let version = initial["result"]["version"].as_u64().unwrap();
        let content = if manual {
            "- changed fact\n"
        } else {
            "- manual fact\n"
        };
        let expected = if manual {
            version
        } else {
            user.dispatch(&serde_json::json!({"id":2,"method":"memory.delete","params":{"scope":"project","name":"MEMORY.md","expected":version}}).to_string());
            user.dispatch(r#"{"id":3,"method":"memory.read","params":{"scope":"project","name":"MEMORY.md"}}"#)["result"]["version"].as_u64().unwrap()
        };
        let c = Candidate::Write {
            scope: Scope::Project("a".into()),
            name: "MEMORY.md".into(),
            content: content.into(),
            expected_version: expected,
            evidence: vec!["1".into()],
        };
        let mut o = Organizer::new(
            &service,
            Some(Box::new(Fake {
                calls: Arc::new(AtomicUsize::new(0)),
                candidates: vec![c],
                retry: false,
            })),
        );
        o.ingest(&context(), event("1"), 0).unwrap();
        assert_eq!(o.run_due(300000), RunOutcome::Rejected);
    }
}

struct BusyProbe {
    service: Arc<Service>,
}
impl ModelClient for BusyProbe {
    fn extract(&self, _: &ModelRequest, _: &Cancellation) -> Result<Vec<Candidate>, ModelError> {
        let mut second = Organizer::new(
            &self.service,
            Some(Box::new(Fake {
                calls: Arc::new(AtomicUsize::new(0)),
                candidates: vec![],
                retry: false,
            })),
        );
        second.ingest(&context(), event("second"), 0).unwrap();
        assert_eq!(second.run_due(300000), RunOutcome::Paused("model_busy"));
        Ok(vec![])
    }
}
#[test]
fn service_model_slot_is_shared_and_missing_sources_are_visible() {
    let dir = tempfile::tempdir().unwrap();
    let service = Arc::new(Service::new(dir.path().into()).unwrap());
    let mut o = Organizer::new(
        &service,
        Some(Box::new(BusyProbe {
            service: service.clone(),
        })),
    );
    assert_eq!(o.paused_reason(), Some("trusted_source_unavailable"));
    o.ingest(&context(), event("1"), 0).unwrap();
    assert_eq!(o.paused_reason(), None);
    assert_eq!(o.run_due(300000), RunOutcome::Committed(0));
}

#[test]
fn durable_pending_and_retry_budget_survive_restart() {
    let dir = tempfile::tempdir().unwrap();
    let calls = Arc::new(AtomicUsize::new(0));
    {
        let service = Service::new(dir.path().into()).unwrap();
        let mut o = Organizer::new(
            &service,
            Some(Box::new(Fake {
                calls: calls.clone(),
                candidates: vec![],
                retry: true,
            })),
        );
        o.ingest(&context(), event("persisted"), 0).unwrap();
        assert_eq!(o.run_due(300000), RunOutcome::RetryScheduled(301000));
    }
    {
        let service = Service::new(dir.path().into()).unwrap();
        let mut o = Organizer::new(
            &service,
            Some(Box::new(Fake {
                calls: calls.clone(),
                candidates: vec![],
                retry: true,
            })),
        );
        assert_eq!(o.run_due(300999), RunOutcome::Idle);
        assert_eq!(o.run_due(301000), RunOutcome::RetryScheduled(306000));
    }
    {
        let service = Service::new(dir.path().into()).unwrap();
        let mut o = Organizer::new(
            &service,
            Some(Box::new(Fake {
                calls: calls.clone(),
                candidates: vec![],
                retry: true,
            })),
        );
        assert_eq!(o.run_due(306000), RunOutcome::Paused("model_failed"));
    }
    {
        let service = Service::new(dir.path().into()).unwrap();
        let mut o = Organizer::new(
            &service,
            Some(Box::new(Fake {
                calls: calls.clone(),
                candidates: vec![],
                retry: true,
            })),
        );
        assert_eq!(o.run_due(400000), RunOutcome::Idle);
    }
    assert_eq!(calls.load(Ordering::SeqCst), 3);
}

#[test]
fn pending_input_commits_after_restart_and_off_erases_original_text() {
    let dir = tempfile::tempdir().unwrap();
    {
        let service = Service::new(dir.path().into()).unwrap();
        let mut o = Organizer::new(&service, None);
        o.ingest(&context(), event("saved"), 0).unwrap();
    }
    {
        let service = Service::new(dir.path().into()).unwrap();
        let mut o = Organizer::new(
            &service,
            Some(Box::new(Fake {
                calls: Arc::new(AtomicUsize::new(0)),
                candidates: vec![candidate("saved", Scope::Project("a".into()))],
                retry: false,
            })),
        );
        assert_eq!(o.run_due(300000), RunOutcome::Committed(1));
        o.ingest(&context(), event("erase"), 300001).unwrap();
        service
            .bind(Context {
                workspace_id: "a".into(),
                actor: Actor::User,
            })
            .dispatch(r#"{"id":1,"method":"memory.set_enabled","params":{"enabled":false}}"#);
    }
    let db = rusqlite::Connection::open(dir.path().join("memory.sqlite")).unwrap();
    assert_eq!(
        db.query_row("SELECT count(*) FROM dock_organizer_pending", [], |r| r
            .get::<_, i64>(0))
            .unwrap(),
        0
    );
    assert_eq!(
        db.query_row("SELECT count(*) FROM dock_organizer_seen", [], |r| r
            .get::<_, i64>(0))
            .unwrap(),
        2
    );
    for table in ["dock_organizer_seen", "dock_organizer_pending"] {
        let mut stmt = db.prepare(&format!("PRAGMA table_info({table})")).unwrap();
        let names = stmt
            .query_map([], |r| r.get::<_, String>(1))
            .unwrap()
            .collect::<Result<Vec<_>, _>>()
            .unwrap();
        for name in ["isvalid", "ctime", "mtime"] {
            assert!(names.iter().any(|n| n == name));
        }
    }
}

#[test]
fn partial_commit_replay_keeps_first_version_and_finishes_remaining_candidate() {
    use agent_dock_memory::store::Store;
    let dir = tempfile::tempdir().unwrap();
    let text = "---\ndescription: stable\n---\n- fact\n";
    {
        let service = Service::new(dir.path().into()).unwrap();
        let mut o = Organizer::new(&service, None);
        o.ingest(&context(), event("1"), 0).unwrap();
    }
    let version = {
        let mut s = Store::new(dir.path().into()).unwrap();
        s.write_with_source(&context(), Scope::Project("a".into()), "a.md", 0, text, "1")
            .unwrap()
            .version
    };
    {
        let service = Service::new(dir.path().into()).unwrap();
        let candidates = ["a.md", "b.md"]
            .into_iter()
            .map(|name| Candidate::Write {
                scope: Scope::Project("a".into()),
                name: name.into(),
                content: text.into(),
                expected_version: 0,
                evidence: vec!["1".into()],
            })
            .collect();
        let mut o = Organizer::new(
            &service,
            Some(Box::new(Fake {
                calls: Arc::new(AtomicUsize::new(0)),
                candidates,
                retry: false,
            })),
        );
        assert_eq!(o.run_due(300000), RunOutcome::Committed(2));
    }
    let mut s = Store::new(dir.path().into()).unwrap();
    assert_eq!(
        s.read(&context(), Scope::Project("a".into()), "a.md")
            .unwrap()
            .version,
        version
    );
    assert!(
        s.read(&context(), Scope::Project("a".into()), "b.md")
            .unwrap()
            .version
            > version
    );
}

#[test]
fn stale_restored_organizer_never_calls_model_again() {
    let dir = tempfile::tempdir().unwrap();
    let service = Service::new(dir.path().into()).unwrap();
    let calls = Arc::new(AtomicUsize::new(0));
    let make = || {
        Some(Box::new(Fake {
            calls: calls.clone(),
            candidates: vec![],
            retry: false,
        }) as Box<dyn ModelClient>)
    };
    let mut a = Organizer::new(&service, make());
    a.ingest(&context(), event("1"), 0).unwrap();
    let mut b = Organizer::new(&service, make());
    a.run_due(300000);
    b.run_due(300000);
    assert_eq!(calls.load(Ordering::SeqCst), 1);
}
#[test]
fn overbudget_pause_survives_restart_without_extract() {
    let dir = tempfile::tempdir().unwrap();
    let calls = Arc::new(AtomicUsize::new(0));
    for run in 0..2 {
        let service = Service::new(dir.path().into()).unwrap();
        let c = Candidate::Write {
            scope: Scope::Project("a".into()),
            name: "MEMORY.md".into(),
            content: "字".repeat(100000),
            expected_version: 0,
            evidence: vec!["1".into()],
        };
        let mut o = Organizer::new(
            &service,
            Some(Box::new(Fake {
                calls: calls.clone(),
                candidates: vec![c],
                retry: false,
            })),
        );
        if run == 0 {
            o.ingest(&context(), event("1"), 0).unwrap();
        }
        assert_eq!(
            o.run_due(300000),
            RunOutcome::Paused("over_budget_draft_retained")
        );
        assert_eq!(o.paused_reason(), Some("over_budget_draft_retained"));
    }
    assert_eq!(calls.load(Ordering::SeqCst), 1);
}
#[test]
fn failed_terminal_cleanup_is_only_cleanup_after_restart() {
    let dir = tempfile::tempdir().unwrap();
    let calls = Arc::new(AtomicUsize::new(0));
    {
        let service = Service::new(dir.path().into()).unwrap();
        let mut o = Organizer::new(
            &service,
            Some(Box::new(Fake {
                calls: calls.clone(),
                candidates: vec![],
                retry: false,
            })),
        );
        o.ingest(&context(), event("1"), 0).unwrap();
        let db = rusqlite::Connection::open(dir.path().join("memory.sqlite")).unwrap();
        db.execute_batch("CREATE TRIGGER reject_cleanup BEFORE DELETE ON dock_organizer_pending BEGIN SELECT RAISE(ABORT,'busy'); END;").unwrap();
        assert_eq!(
            o.run_due(300000),
            RunOutcome::Paused("pending_cleanup_failed")
        );
        assert_eq!(
            o.run_due(300000),
            RunOutcome::Paused("pending_cleanup_failed")
        );
        db.execute_batch("DROP TRIGGER reject_cleanup").unwrap();
    }
    {
        let service = Service::new(dir.path().into()).unwrap();
        let mut o = Organizer::new(
            &service,
            Some(Box::new(Fake {
                calls: calls.clone(),
                candidates: vec![],
                retry: false,
            })),
        );
        o.run_due(300000);
    }
    assert_eq!(calls.load(Ordering::SeqCst), 1);
}

#[test]
fn restored_old_message_cannot_discard_new_pending_input() {
    let dir = tempfile::tempdir().unwrap();
    let service = Service::new(dir.path().into()).unwrap();
    let calls = Arc::new(AtomicUsize::new(0));
    struct Sources(Arc<AtomicUsize>);
    impl ModelClient for Sources {
        fn extract(
            &self,
            request: &ModelRequest,
            _: &Cancellation,
        ) -> Result<Vec<Candidate>, ModelError> {
            let attempt = self.0.fetch_add(1, Ordering::SeqCst);
            assert_eq!(
                request
                    .sources
                    .iter()
                    .map(|e| e.message_id.as_str())
                    .collect::<Vec<_>>(),
                if attempt == 0 { vec!["m1"] } else { vec!["m2"] }
            );
            Ok(vec![])
        }
    }
    let make = || Some(Box::new(Sources(calls.clone())) as Box<dyn ModelClient>);
    let mut a = Organizer::new(&service, make());
    a.ingest(&context(), event("m1"), 0).unwrap();
    let mut b = Organizer::new(&service, make());
    assert_eq!(a.run_due(300000), RunOutcome::Committed(0));
    b.ingest(&context(), event("m2"), 300001).unwrap();
    assert_eq!(b.run_due(600001), RunOutcome::Committed(0));
    assert_eq!(calls.load(Ordering::SeqCst), 2);
}
#[test]
fn reserved_unfinished_attempt_is_reported_as_interrupted_across_restart() {
    let dir = tempfile::tempdir().unwrap();
    {
        let service = Service::new(dir.path().into()).unwrap();
        let mut o = Organizer::new(&service, None);
        o.ingest(&context(), event("crash"), 0).unwrap();
    }
    let db = rusqlite::Connection::open(dir.path().join("memory.sqlite")).unwrap();
    db.execute("UPDATE dock_organizer_pending SET payload=json_set(payload,'$.state','running','$.attempts',1)",[]).unwrap();
    let calls = Arc::new(AtomicUsize::new(0));
    for _ in 0..2 {
        let service = Service::new(dir.path().into()).unwrap();
        let mut o = Organizer::new(
            &service,
            Some(Box::new(Fake {
                calls: calls.clone(),
                candidates: vec![],
                retry: false,
            })),
        );
        assert_eq!(
            o.run_due(300000),
            RunOutcome::Paused("previous_organization_interrupted")
        );
        assert_eq!(o.paused_reason(), Some("previous_organization_interrupted"));
    }
    assert_eq!(calls.load(Ordering::SeqCst), 0);
}

#[test]
fn oversized_valid_candidate_becomes_linked_notes_without_losing_body() {
    let dir = tempfile::tempdir().unwrap();
    let service = Service::new(dir.path().into()).unwrap();
    let body = (0..35)
        .map(|n| format!("## Section {n}\n\n{} unique-{n}\n\n", "事实".repeat(70)))
        .collect::<String>();
    let mut organizer = Organizer::new(
        &service,
        Some(Box::new(Fake {
            calls: Arc::new(AtomicUsize::new(0)),
            retry: false,
            candidates: vec![Candidate::Write {
                scope: Scope::Project("a".into()),
                name: "MEMORY.md".into(),
                content: body.clone(),
                expected_version: 0,
                evidence: vec!["split".into()],
            }],
        })),
    );
    organizer.ingest(&context(), event("split"), 0).unwrap();
    assert_eq!(organizer.run_due(300000), RunOutcome::Committed(1));
    let base = dir.path().join("workspaces/a/memory");
    let index = std::fs::read_to_string(base.join("MEMORY.md")).unwrap();
    assert!(index.contains("["));
    assert!(index.len() < body.len() / 4);
    let mut recovered = String::new();
    for entry in std::fs::read_dir(base.join("topics")).unwrap() {
        let text = std::fs::read_to_string(entry.unwrap().path()).unwrap();
        assert!(text.contains("description:"));
        assert!(text.contains("../MEMORY.md"));
        recovered.push_str(&text);
    }
    for line in body.lines().filter(|s| !s.is_empty()) {
        assert!(recovered.contains(line), "missing {line}");
    }
}

#[test]
fn oversized_lesson_keeps_fixed_entry_and_problem_links() {
    let dir = tempfile::tempdir().unwrap();
    let service = Service::new(dir.path().into()).unwrap();
    let body = format!(
        "---\ndescription: 相似问题时阅读\nverification: unverified\n---\n{}",
        (0..18)
            .map(|n| format!(
                "## 问题{n}\n- 根因：推测\n- 验证：待验证\n{}\n\n",
                "证据".repeat(100)
            ))
            .collect::<String>()
    );
    let mut organizer = Organizer::new(
        &service,
        Some(Box::new(Fake {
            calls: Arc::new(AtomicUsize::new(0)),
            retry: false,
            candidates: vec![Candidate::Write {
                scope: Scope::Project("a".into()),
                name: "lesson.md".into(),
                content: body,
                expected_version: 0,
                evidence: vec!["lesson".into()],
            }],
        })),
    );
    organizer.ingest(&context(), event("lesson"), 0).unwrap();
    assert_eq!(organizer.run_due(300000), RunOutcome::Committed(1));
    let entry = std::fs::read_to_string(dir.path().join("workspaces/a/memory/lesson.md")).unwrap();
    assert!(entry.contains("verification: unverified"));
    assert!(entry.contains("[问题"));
    assert!(entry.contains("topics/lesson-"));
}
#[test]
fn production_lesson_keeps_separate_verification_and_complete_code_block() {
    let dir = tempfile::tempdir().unwrap();
    let service = Service::new(dir.path().into()).unwrap();
    let block = "```md\n[example](relative.md)\n```\n";
    let text = format!(
        "---\ndescription: lesson\nverification: unverified\n---\n## issue\n- conclusion: fix\n- verification: not verified\n{block}{}",
        "details\n".repeat(1500)
    );
    let mut organizer = Organizer::new(
        &service,
        Some(Box::new(Fake {
            calls: Arc::new(AtomicUsize::new(0)),
            retry: false,
            candidates: vec![Candidate::Write {
                scope: Scope::Project("a".into()),
                name: "lesson.md".into(),
                content: text,
                expected_version: 0,
                evidence: vec!["code-lesson".into()],
            }],
        })),
    );
    organizer
        .ingest(&context(), event("code-lesson"), 0)
        .unwrap();
    assert_eq!(organizer.run_due(300000), RunOutcome::Committed(1));
    let base = dir.path().join("workspaces/a/memory");
    let index = std::fs::read_to_string(base.join("lesson.md")).unwrap();
    assert!(index.contains("verification: not verified"));
    let details = std::fs::read_dir(base.join("topics"))
        .unwrap()
        .map(|p| std::fs::read_to_string(p.unwrap().path()).unwrap())
        .collect::<Vec<_>>();
    assert_eq!(
        details.iter().filter(|body| body.contains(block)).count(),
        1
    );
}

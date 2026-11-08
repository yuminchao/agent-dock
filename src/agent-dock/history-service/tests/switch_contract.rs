use agent_dock_history::server::Service;
#[test]
fn recording_defaults_and_persists() {
    let dir = tempfile::tempdir().unwrap();
    let service = Service::open(dir.path()).unwrap();
    assert_eq!(service.status().unwrap(), (true, 0));
    service.set_recording(false).unwrap();
    drop(service);
    let service = Service::open(dir.path()).unwrap();
    assert_eq!(service.status().unwrap(), (false, 1));
    service.set_recording(true).unwrap();
    assert_eq!(service.status().unwrap(), (true, 2));
}
#[cfg(windows)]
#[test]
fn locked_settings_failure_preserves_state_and_bytes() {
    use std::os::windows::fs::OpenOptionsExt;
    let dir = tempfile::tempdir().unwrap();
    let service = Service::open(dir.path()).unwrap();
    service.set_recording(false).unwrap();
    let path = dir.path().join("history-settings.json");
    let before = std::fs::read(&path).unwrap();
    let lock = std::fs::OpenOptions::new()
        .read(true)
        .share_mode(1)
        .open(&path)
        .unwrap();
    assert!(service.set_recording(true).is_err());
    assert_eq!(service.status().unwrap(), (false, 1));
    assert_eq!(std::fs::read(&path).unwrap(), before);
    drop(lock);
    assert_eq!(
        Service::open(dir.path()).unwrap().status().unwrap(),
        (false, 1)
    );
}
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
fn tickets_obey_recording_and_session_fences() {
    let dir = tempfile::tempdir().unwrap();
    let service = Service::open(dir.path()).unwrap();
    let mut h = History::open(&dir.path().join("history.db")).unwrap();
    h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
        .unwrap();
    let ticket = service.capture(&h, event()).unwrap();
    service.set_recording(false).unwrap();
    assert!(matches!(
        service.capture(&h, event()),
        Err(agent_dock_history::server::ServiceError::Disabled)
    ));
    service.set_recording(true).unwrap();
    assert_eq!(service.commit(&mut h, ticket).unwrap(), IngestResult::Stale);
    let ticket = service.capture(&h, event()).unwrap();
    service.delete_history(&mut h, "s1").unwrap();
    assert_eq!(service.commit(&mut h, ticket).unwrap(), IngestResult::Stale);
    let ticket = service.capture(&h, event()).unwrap();
    assert_eq!(
        service.commit(&mut h, ticket).unwrap(),
        IngestResult::Applied
    );
    service.delete_history(&mut h, "s1").unwrap();
    let ticket = service.capture(&h, event()).unwrap();
    assert_eq!(service.commit(&mut h, ticket).unwrap(), IngestResult::Stale);
    let mut fresh = event();
    fresh.event_id = "fresh".into();
    fresh.message_id = "m2".into();
    let ticket = service.capture(&h, fresh).unwrap();
    assert_eq!(
        service.commit(&mut h, ticket).unwrap(),
        IngestResult::Applied
    );
    assert_eq!(h.messages("s1").unwrap().len(), 1);
}
#[test]
fn repeated_settings_and_reenabled_state_persist() {
    let dir = tempfile::tempdir().unwrap();
    let s = Service::open(dir.path()).unwrap();
    s.set_recording(true).unwrap();
    assert_eq!(s.status().unwrap(), (true, 0));
    s.set_recording(false).unwrap();
    s.set_recording(false).unwrap();
    assert_eq!(s.status().unwrap(), (false, 1));
    s.set_recording(true).unwrap();
    drop(s);
    assert_eq!(
        Service::open(dir.path()).unwrap().status().unwrap(),
        (true, 2)
    );
}

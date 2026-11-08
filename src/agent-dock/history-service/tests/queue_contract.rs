use agent_dock_history::server::{Service, ServiceError};
use agent_dock_history::{
    History, HistoryEvent, IngestResult,
    queue::{QueueError, WriteQueue},
};
use std::sync::{Arc, mpsc};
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

fn run_fence(reopen: bool, delete: bool) {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let service = Arc::new(Service::open(dir.path()).unwrap());
    let mut h = History::open(&path).unwrap();
    h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
        .unwrap();
    let (entered_tx, entered_rx) = mpsc::channel();
    let (release_tx, release_rx) = mpsc::channel();
    let mut first = true;
    let queue = WriteQueue::open_with_test_gate(&path, service.clone(), move || {
        if first {
            first = false;
            entered_tx.send(()).unwrap();
            release_rx.recv().unwrap();
        }
    })
    .unwrap();
    let mut receipts = vec![queue.try_submit(event()).unwrap()];
    entered_rx
        .recv_timeout(std::time::Duration::from_secs(5))
        .unwrap();
    for _ in 0..256 {
        receipts.push(queue.try_submit(event()).unwrap());
    }
    assert!(matches!(queue.try_submit(event()), Err(QueueError::Busy)));
    if delete {
        service.delete_history(&mut h, "s1").unwrap();
    } else {
        service.set_recording(false).unwrap();
        if reopen {
            service.set_recording(true).unwrap();
        }
    }
    release_tx.send(()).unwrap();
    for receipt in receipts {
        let result = receipt.wait();
        if delete || reopen {
            assert_eq!(result.unwrap(), IngestResult::Stale);
        } else {
            assert!(matches!(
                result,
                Err(QueueError::Service(ServiceError::Disabled))
            ));
        }
    }
    service.set_recording(true).unwrap();
    let mut fresh = event();
    fresh.message_id = "m2".into();
    fresh.event_id = "e2".into();
    assert_eq!(
        queue.try_submit(fresh).unwrap().wait().unwrap(),
        IngestResult::Applied
    );
    drop(queue);
    assert_eq!(h.messages("s1").unwrap().len(), 1);
}
#[test]
fn full_queue_disable() {
    run_fence(false, false);
}
#[test]
fn full_queue_reopen() {
    run_fence(true, false);
}
#[test]
fn full_queue_delete() {
    run_fence(false, true);
}
#[test]
fn worker_panic_finishes_all_receipts() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let service = Arc::new(Service::open(dir.path()).unwrap());
    let mut h = History::open(&path).unwrap();
    h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
        .unwrap();
    let queue = WriteQueue::open_with_test_gate(&path, service, || panic!("gate failure")).unwrap();
    let receipt = queue.try_submit(event()).unwrap();
    assert!(matches!(receipt.wait(), Err(QueueError::WorkerStopped)));
    drop(queue);
}
#[test]
fn drop_drains_and_storage_errors_reach_receipts() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("history.db");
    let service = Arc::new(Service::open(dir.path()).unwrap());
    let mut h = History::open(&path).unwrap();
    h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
        .unwrap();
    let queue = WriteQueue::open(&path, service).unwrap();
    let mut invalid = event();
    invalid.role = "invalid".into();
    let failed = queue.try_submit(invalid).unwrap();
    let saved = queue.try_submit(event()).unwrap();
    drop(queue);
    assert!(matches!(
        failed.wait(),
        Err(QueueError::Service(ServiceError::History(
            agent_dock_history::HistoryError::InvalidEvent
        )))
    ));
    assert_eq!(saved.wait().unwrap(), IngestResult::Applied);
    assert_eq!(h.messages("s1").unwrap().len(), 1);
}
#[test]
fn timeout_leaves_commit_unknown_and_retry_idempotent() {
    use std::time::Duration;
    for timeout in [Duration::ZERO, Duration::from_millis(1)] {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("history.db");
        let service = Arc::new(Service::open(dir.path()).unwrap());
        let mut h = History::open(&path).unwrap();
        h.register("w1", "项目", "c1", "codex", "s1", "会话", "native1")
            .unwrap();
        let (entered_tx, entered_rx) = mpsc::channel();
        let (release_tx, release_rx) = mpsc::channel();
        let mut first = true;
        let queue = WriteQueue::open_with_test_gate(&path, service, move || {
            if first {
                first = false;
                entered_tx.send(()).unwrap();
                release_rx.recv().unwrap();
            }
        })
        .unwrap();
        let receipt = queue.try_submit(event()).unwrap();
        entered_rx.recv_timeout(Duration::from_secs(5)).unwrap();
        assert!(matches!(
            receipt.wait_timeout(timeout),
            Err(QueueError::Timeout)
        ));
        release_tx.send(()).unwrap();
        let retry = queue.try_submit(event()).unwrap();
        drop(queue);
        assert_ne!(
            retry.wait_timeout(Duration::ZERO).unwrap(),
            IngestResult::Applied
        );
        assert_eq!(h.messages("s1").unwrap().len(), 1);
    }
}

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

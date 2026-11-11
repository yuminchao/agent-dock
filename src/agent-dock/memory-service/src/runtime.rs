//! 单线程真实时钟调度；来源先持久化，网络不占用管理通道锁。
#[cfg(not(windows))]
use crate::model_settings::{CredentialStore, SettingsError};
use crate::{
    model::{Cancellation, Candidate, ModelClient, ModelError, ModelRequest},
    model_settings::{ModelSettings, SettingsRepository},
    organizer::{Organizer, VerifiedTranscriptEvent},
    scope::Context,
    server::Service,
};
use serde_json::{Value, json};
use std::sync::{
    Arc, Condvar, Mutex,
    atomic::{AtomicBool, AtomicU64, Ordering},
};

#[cfg(windows)]
type Credentials = crate::model_settings::WindowsCredentials;
#[cfg(not(windows))]
struct Credentials;
#[cfg(not(windows))]
impl CredentialStore for Credentials {
    fn read(&self, _: &str) -> Result<Option<String>, SettingsError> {
        Err(SettingsError)
    }
    fn write(&self, _: &str, _: &str) -> Result<(), SettingsError> {
        Err(SettingsError)
    }
    fn delete(&self, _: &str) -> Result<(), SettingsError> {
        Err(SettingsError)
    }
}
struct Shared {
    stop: AtomicBool,
    epoch: AtomicU64,
    clock: Arc<dyn Fn() -> u64 + Send + Sync>,
    wake: (Mutex<()>, Condvar),
    model: Mutex<Option<Arc<dyn ModelClient>>>,
    active: Mutex<Option<Cancellation>>,
    reason: Mutex<String>,
}
struct SharedModel {
    epoch: u64,
    inner: Arc<dyn ModelClient>,
    shared: Arc<Shared>,
}
impl ModelClient for SharedModel {
    fn extract(
        &self,
        request: &ModelRequest,
        cancel: &Cancellation,
    ) -> Result<Vec<Candidate>, ModelError> {
        {
            let mut active = self.shared.active.lock().unwrap();
            if self.epoch != self.shared.epoch.load(Ordering::Acquire) {
                return Err(ModelError::Cancelled);
            }
            *active = Some(cancel.clone());
        }
        if self.shared.stop.load(Ordering::Acquire) {
            cancel.0.store(true, Ordering::Release);
        }
        self.inner.extract(request, cancel)
    }
}
pub(crate) struct Runtime {
    service: Arc<Service>,
    repository: Mutex<Option<SettingsRepository<Credentials>>>,
    shared: Arc<Shared>,
    worker: Option<std::thread::JoinHandle<()>>,
    cleanup_pending: bool,
}
pub(crate) fn now() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis()
        .try_into()
        .unwrap_or(u64::MAX)
}
impl Runtime {
    /// 创建共享服务的唯一工作线程和配置仓库。
    /// Args: service: 单根服务。Returns: 调度器。Raises: 配置错误作为暂停状态。
    pub(crate) fn new(service: Arc<Service>) -> Self {
        Self::with_clock(service, Arc::new(now))
    }
    fn with_clock(service: Arc<Service>, clock: Arc<dyn Fn() -> u64 + Send + Sync>) -> Self {
        #[cfg(windows)]
        let credentials = crate::model_settings::WindowsCredentials;
        #[cfg(not(windows))]
        let credentials = Credentials;
        let repository = SettingsRepository::new(service.model_settings_path(), credentials).ok();
        let model = repository
            .as_ref()
            .and_then(|r| r.client().ok().flatten())
            .map(|m| Arc::new(m) as Arc<dyn ModelClient>);
        let shared = Arc::new(Shared {
            stop: AtomicBool::new(false),
            epoch: AtomicU64::new(0),
            clock,
            wake: (Mutex::new(()), Condvar::new()),
            reason: Mutex::new(
                if model.is_some() {
                    "trusted_source_unavailable"
                } else {
                    "model_not_configured"
                }
                .into(),
            ),
            model: Mutex::new(model),
            active: Mutex::new(None),
        });
        let (work_service, work_shared) = (service.clone(), shared.clone());
        let worker = std::thread::spawn(move || {
            loop {
                if work_shared.stop.load(Ordering::Acquire) {
                    break;
                }
                let model = work_shared.model.lock().unwrap().clone().map(|inner| {
                    Box::new(SharedModel {
                        epoch: work_shared.epoch.load(Ordering::Acquire),
                        inner,
                        shared: work_shared.clone(),
                    }) as Box<dyn ModelClient>
                });
                if model.is_some() {
                    let mut organizer = Organizer::new(&work_service, model);
                    *work_shared.reason.lock().unwrap() = "checking_due_sources".into();
                    let outcome = organizer.run_due((work_shared.clock)());
                    work_shared.active.lock().unwrap().take();
                    *work_shared.reason.lock().unwrap() = match outcome {
                        crate::organizer::RunOutcome::Paused(reason) => reason.into(),
                        crate::organizer::RunOutcome::Idle => organizer
                            .paused_reason()
                            .unwrap_or("waiting_for_idle")
                            .into(),
                        crate::organizer::RunOutcome::Committed(_) => "completed".into(),
                        crate::organizer::RunOutcome::CleanupComplete => "cleanup_complete".into(),
                        crate::organizer::RunOutcome::RetryScheduled(_) => "retry_scheduled".into(),
                        crate::organizer::RunOutcome::Rejected => "source_rejected".into(),
                    };
                }
                let guard = work_shared.wake.0.lock().unwrap();
                if work_shared.stop.load(Ordering::Acquire) {
                    break;
                }
                drop(
                    work_shared
                        .wake
                        .1
                        .wait_timeout(guard, std::time::Duration::from_millis(200))
                        .unwrap(),
                );
            }
        });
        Self {
            service,
            repository: Mutex::new(repository),
            shared,
            worker: Some(worker),
            cleanup_pending: false,
        }
    }
    /// 使用采集前票据持久化可信来源，不重新捕获代数。
    /// Args: context/event: 可信输入；ticket: 原票据；source_time_ms: 已验证 UTC 毫秒。
    /// Returns: 接受或错误。Raises: 错误编码在响应中。
    pub(crate) fn ingest_captured(
        &self,
        context: &Context,
        event: VerifiedTranscriptEvent,
        ticket: crate::server::CaptureTicket,
        source_time_ms: u64,
    ) -> Value {
        let ticket = ticket.with_source_time(source_time_ms);
        match self.service.organizer_restore() {
            Ok(pending) if pending.len() < 256 => {}
            Ok(_) => return json!({"error":{"code":"Busy","details":null}}),
            Err(_) => return json!({"error":{"code":"Busy","details":null}}),
        }
        match Organizer::persist(
            &self.service,
            context,
            &event,
            (self.shared.clock)(),
            &ticket,
        ) {
            Ok(accepted) => json!({"accepted":accepted}),
            Err(e) => json!({"error":{"code":format!("{e:?}"),"details":null}}),
        }
    }
    #[cfg(test)]
    fn ingest(&self, context: &Context, event: VerifiedTranscriptEvent) -> Value {
        let ticket = match self.service.capture() {
            Ok(ticket) => ticket,
            Err(e) => return json!({"error":{"code":format!("{e:?}"),"details":null}}),
        };
        self.ingest_captured(context, event, ticket, 1)
    }
    pub(crate) fn status(&self) -> Value {
        json!({"paused_reason":*self.shared.reason.lock().unwrap(),"idle_ms":300000})
    }
    pub(crate) fn settings(&self) -> Value {
        let repo = self.repository.lock().unwrap();
        match repo.as_ref().map(|r| r.state()) {
            Some(Ok(Some(s))) => {
                json!({"endpoint":s.settings.endpoint,"model":s.settings.model,"allow_cloud":s.settings.allow_cloud,"has_key":s.has_key,"cleanupPending":self.cleanup_pending})
            }
            Some(Ok(None)) => {
                json!({"endpoint":null,"model":null,"allow_cloud":false,"has_key":false,"cleanupPending":self.cleanup_pending})
            }
            _ => json!({"error":{"code":"Unavailable","details":null}}),
        }
    }
    /// 串行发布配置并更换客户端；明确确认后才能启用云传输。
    /// Args: endpoint/model/key/ack: User 输入。Returns: 无密钥状态。Raises: 错误编码。
    pub(crate) fn configure(
        &mut self,
        endpoint: String,
        model: String,
        key: Option<String>,
        ack: bool,
    ) -> Value {
        if crate::model_settings::validate_endpoint(&endpoint, false).is_err()
            && crate::model_settings::validate_endpoint(&endpoint, true).is_ok()
            && !ack
        {
            return json!({"error":{"code":"ConsentRequired","details":crate::model_settings::CLOUD_DISCLOSURE}});
        }
        let mut repo = self.repository.lock().unwrap();
        let Some(repo) = repo.as_mut() else {
            return json!({"error":{"code":"Unavailable","details":null}});
        };
        let settings = ModelSettings {
            endpoint,
            model,
            allow_cloud: ack,
            credential_target: None,
        };
        let state = match repo.update(settings, key.as_deref()) {
            Ok(s) => s,
            Err(_) => return json!({"error":{"code":"InvalidSettings","details":null}}),
        };
        let client = match repo.client() {
            Ok(c) => c,
            Err(_) => return json!({"error":{"code":"Unavailable","details":null}}),
        };
        {
            let active = self.shared.active.lock().unwrap();
            if let Some(active) = active.as_ref() {
                self.service.cancel_model(active);
            }
            let mut model = self.shared.model.lock().unwrap();
            self.shared.epoch.fetch_add(1, Ordering::AcqRel);
            *model = client.map(|m| Arc::new(m) as Arc<dyn ModelClient>);
        }
        self.cleanup_pending |= state.cleanup_pending;
        self.shared.wake.1.notify_one();
        json!({"endpoint":state.settings.endpoint,"model":state.settings.model,"allow_cloud":state.settings.allow_cloud,"has_key":state.has_key,"cleanupPending":self.cleanup_pending})
    }
}
impl Drop for Runtime {
    fn drop(&mut self) {
        self.shared.stop.store(true, Ordering::Release);
        if let Some(active) = self.shared.active.lock().unwrap().as_ref() {
            self.service.cancel_model(active);
        }
        self.shared.wake.1.notify_one();
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{organizer::TranscriptRole, scope::Actor};
    struct Recording(Arc<AtomicU64>);
    impl ModelClient for Recording {
        fn extract(
            &self,
            request: &ModelRequest,
            _: &Cancellation,
        ) -> Result<Vec<Candidate>, ModelError> {
            assert_eq!(request.workspace, "a");
            assert!(request.sources.iter().all(|s| s.message_id == "a-native"));
            self.0.fetch_add(1, Ordering::SeqCst);
            Ok(vec![])
        }
    }
    #[test]
    fn real_worker_timer_uses_durable_sources_and_immutable_context() {
        let root = tempfile::tempdir().unwrap();
        let service = Arc::new(Service::new(root.path().into()).unwrap());
        let clock = Arc::new(AtomicU64::new(1000));
        let clock_copy = clock.clone();
        let runtime = Runtime::with_clock(
            service.clone(),
            Arc::new(move || clock_copy.load(Ordering::SeqCst)),
        );
        let context = Context {
            workspace_id: "a".into(),
            actor: Actor::Organizer,
        };
        let event = VerifiedTranscriptEvent {
            message_id: "a-native".into(),
            role: TranscriptRole::User,
            text: "fact".into(),
            quoted_or_pasted: false,
            verified_personal_preference: false,
        };
        assert_eq!(runtime.ingest(&context, event)["accepted"], true);
        let calls = Arc::new(AtomicU64::new(0));
        *runtime.shared.model.lock().unwrap() = Some(Arc::new(Recording(calls.clone())));
        std::thread::sleep(std::time::Duration::from_millis(250));
        assert_eq!(calls.load(Ordering::SeqCst), 0);
        clock.store(301000, Ordering::SeqCst);
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(3);
        while calls.load(Ordering::SeqCst) == 0 && std::time::Instant::now() < deadline {
            std::thread::sleep(std::time::Duration::from_millis(20));
        }
        assert_eq!(calls.load(Ordering::SeqCst), 1);
        drop(runtime);
        assert!(service.organizer_restore().unwrap().is_empty());
    }
    #[test]
    fn configured_http_worker_retries_durably_and_stops_promptly() {
        use std::io::{Read, Write};
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        listener.set_nonblocking(true).unwrap();
        let endpoint = format!("http://{}/v1", listener.local_addr().unwrap());
        let requests = Arc::new(AtomicU64::new(0));
        let seen = requests.clone();
        let stop = Arc::new(AtomicBool::new(false));
        let stop_server = stop.clone();
        let server = std::thread::spawn(move || {
            while !stop_server.load(Ordering::Acquire) {
                if let Ok((mut stream, _)) = listener.accept() {
                    stream
                        .set_read_timeout(Some(std::time::Duration::from_secs(1)))
                        .unwrap();
                    let mut bytes = [0; 32768];
                    let size = stream.read(&mut bytes).unwrap();
                    assert!(
                        String::from_utf8_lossy(&bytes[..size])
                            .contains("POST /v1/chat/completions")
                    );
                    seen.fetch_add(1, Ordering::SeqCst);
                    write!(
                        stream,
                        "HTTP/1.1 429 Busy\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
                    )
                    .unwrap();
                } else {
                    std::thread::sleep(std::time::Duration::from_millis(10));
                }
            }
        });
        let root = tempfile::tempdir().unwrap();
        let service = Arc::new(Service::new(root.path().into()).unwrap());
        let clock = Arc::new(AtomicU64::new(1000));
        let copy = clock.clone();
        let mut runtime = Runtime::with_clock(
            service.clone(),
            Arc::new(move || copy.load(Ordering::SeqCst)),
        );
        assert_eq!(
            runtime.configure(endpoint, "mock".into(), None, false)["has_key"],
            false
        );
        let context = Context {
            workspace_id: "a".into(),
            actor: Actor::Organizer,
        };
        // Host 入口在短事务冲突时明确 Busy，调用者可以重试同一来源。
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(3);
        loop {
            let response = runtime.ingest(
                &context,
                VerifiedTranscriptEvent {
                    message_id: "http-source".into(),
                    role: TranscriptRole::User,
                    text: "fixture".into(),
                    quoted_or_pasted: false,
                    verified_personal_preference: false,
                },
            );
            if response["accepted"] == true {
                break;
            }
            assert!(std::time::Instant::now() < deadline);
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        clock.store(301000, Ordering::SeqCst);
        while requests.load(Ordering::SeqCst) == 0 && std::time::Instant::now() < deadline {
            std::thread::sleep(std::time::Duration::from_millis(20));
        }
        assert_eq!(requests.load(Ordering::SeqCst), 1);
        let started = std::time::Instant::now();
        drop(runtime);
        assert!(started.elapsed() < std::time::Duration::from_secs(2));
        let pending = service.organizer_restore().unwrap();
        assert_eq!(pending.len(), 1);
        let payload: Value = serde_json::from_str(&pending[0].2).unwrap();
        assert_eq!(payload["retries"], 1);
        assert_eq!(payload["due"], 302000);
        stop.store(true, Ordering::Release);
        server.join().unwrap();
    }
}

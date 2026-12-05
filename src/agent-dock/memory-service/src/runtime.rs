//! 无模型后台检查线程；不加载模型配置，也不重放整理候选。
use crate::{
    organizer::VerifiedTranscriptEvent,
    scope::Context,
    server::{CaptureTicket, Service},
};
use serde_json::{Value, json};
use std::sync::{
    Arc, Condvar, Mutex,
    atomic::{AtomicBool, Ordering},
};
struct Shared {
    stop: AtomicBool,
    contexts: Mutex<Vec<(Context, usize)>>,
    observations: Mutex<Value>,
    wake: (Mutex<()>, Condvar),
}
pub(crate) struct Runtime {
    shared: Arc<Shared>,
    worker: Option<std::thread::JoinHandle<()>>,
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
    /// 启动确定性扫描，不创建模型客户端。
    /// Args: service: 共享服务。Returns: 后台生命周期。Raises: 线程创建失败。
    pub(crate) fn new(service: Arc<Service>) -> Self {
        let shared = Arc::new(Shared {
            stop: AtomicBool::new(false),
            contexts: Mutex::new(Vec::new()),
            observations: Mutex::new(json!({})),
            wake: (Mutex::new(()), Condvar::new()),
        });
        let state = shared.clone();
        let worker = std::thread::spawn(move || {
            while !state.stop.load(Ordering::Acquire) {
                // 绑定后的交互请求优先；通知只检查停止条件，不抢占首次两秒稳定窗口。
                let guard = state.wake.0.lock().unwrap();
                let (guard, _) = state
                    .wake
                    .1
                    .wait_timeout_while(guard, std::time::Duration::from_secs(2), |_| {
                        !state.stop.load(Ordering::Acquire)
                    })
                    .unwrap();
                if state.stop.load(Ordering::Acquire) {
                    break;
                }
                drop(guard);
                let contexts = state.contexts.lock().unwrap().clone();
                for (context, _) in contexts {
                    if state.stop.load(Ordering::Acquire) {
                        break;
                    }
                    if let Ok(result) = service.scan_memory(&context) {
                        let active = state.contexts.lock().unwrap();
                        if active
                            .iter()
                            .any(|(c, _)| c.workspace_id == context.workspace_id)
                        {
                            state.observations.lock().unwrap()[&context.workspace_id] = result;
                        }
                    }
                }
            }
        });
        Self {
            shared,
            worker: Some(worker),
        }
    }
    /// 登记当前绑定项目，重复登记合并。
    /// Args: context: 可信作用域。Returns: 无。Raises: 无。
    pub(crate) fn register(&self, context: &Context) {
        let mut contexts = self.shared.contexts.lock().unwrap();
        if let Some((_, count)) = contexts
            .iter_mut()
            .find(|(c, _)| c.workspace_id == context.workspace_id)
        {
            *count += 1;
        } else {
            contexts.push((context.clone(), 1));
        }
        drop(contexts);
        let _guard = self.shared.wake.0.lock().unwrap();
        self.shared.wake.1.notify_one();
    }
    /// 释放绑定引用，最后一个绑定释放后停止该项目扫描。
    /// Args: context: 原绑定作用域。Returns: 无。Raises: 无。
    pub(crate) fn unregister(&self, context: &Context) {
        let mut contexts = self.shared.contexts.lock().unwrap();
        if let Some(i) = contexts
            .iter()
            .position(|(c, _)| c.workspace_id == context.workspace_id)
        {
            contexts[i].1 -= 1;
            if contexts[i].1 == 0 {
                contexts.remove(i);
                self.shared
                    .observations
                    .lock()
                    .unwrap()
                    .as_object_mut()
                    .unwrap()
                    .remove(&context.workspace_id);
            }
        }
    }
    pub(crate) fn status(&self) -> Value {
        json!({"paused_reason":"agent_managed","independent_model":false})
    }
    pub(crate) fn settings(&self) -> Value {
        json!({"error":{"code":"IndependentModelRemoved","details":null}})
    }
    pub(crate) fn configure(&mut self, _: String, _: String, _: Option<String>, _: bool) -> Value {
        self.settings()
    }
    pub(crate) fn ingest_captured(
        &self,
        _: &Context,
        _: VerifiedTranscriptEvent,
        _: CaptureTicket,
        _: u64,
    ) -> Value {
        json!({"accepted":false,"reason":"agent_managed"})
    }
}
impl Drop for Runtime {
    fn drop(&mut self) {
        {
            let _guard = self.shared.wake.0.lock().unwrap();
            self.shared.stop.store(true, Ordering::Release);
            self.shared.wake.1.notify_one();
        }
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn registered_project_scan_detects_and_clears_errors_and_releases() {
        let root = tempfile::tempdir().unwrap();
        let directory = root.path().join("workspaces/w/memory");
        std::fs::create_dir_all(&directory).unwrap();
        let path = directory.join("topic.md");
        std::fs::write(&path, "broken topic").unwrap();
        let runtime = Runtime::new(Arc::new(Service::new(root.path().into()).unwrap()));
        let context = Context {
            workspace_id: "w".into(),
            actor: crate::scope::Actor::Agent,
        };
        runtime.register(&context);
        runtime.register(&context);
        let wait_for = |bad: bool| {
            let deadline = std::time::Instant::now() + std::time::Duration::from_secs(8);
            loop {
                let matches = runtime.shared.observations.lock().unwrap()["w"]["problems"]
                    .as_array()
                    .is_some_and(|p| p.is_empty() != bad);
                if matches {
                    break;
                }
                assert!(
                    std::time::Instant::now() < deadline,
                    "background scan did not observe expected state"
                );
                std::thread::sleep(std::time::Duration::from_millis(25));
            }
        };
        wait_for(true);
        std::fs::write(&path, "---\ndescription: test topic\n---\nfixed").unwrap();
        wait_for(false);
        runtime.unregister(&context);
        assert_eq!(runtime.shared.contexts.lock().unwrap().len(), 1);
        runtime.unregister(&context);
        assert!(runtime.shared.contexts.lock().unwrap().is_empty());
        assert!(
            runtime
                .shared
                .observations
                .lock()
                .unwrap()
                .get("w")
                .is_none()
        );
    }
    #[test]
    fn independent_model_is_disabled() {
        let root = tempfile::tempdir().unwrap();
        let mut runtime = Runtime::new(Arc::new(Service::new(root.path().into()).unwrap()));
        assert_eq!(runtime.status()["independent_model"], false);
        assert_eq!(
            runtime.configure("http://localhost:1".into(), "model".into(), None, true)["error"]["code"],
            "IndependentModelRemoved"
        );
    }
}

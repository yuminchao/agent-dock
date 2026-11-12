//! 每项目空闲合并整理；计时由宿主显式注入，不执行阻塞睡眠。
use crate::{
    model::{Cancellation, Candidate, ModelClient, ModelError, ModelRequest},
    protocol::MemoryError,
    scope::{Context, Scope},
    server::{CaptureTicket, Service},
};
use std::collections::BTreeMap;
#[derive(Clone, Debug, PartialEq, Eq, serde::Deserialize)]
pub enum TranscriptRole {
    User,
    Assistant,
    Tool,
}
/// 只能由验证过传输来源的宿主构造；不得从模型 JSON 反序列化。
#[derive(Clone, Debug, serde::Deserialize)]
#[serde(deny_unknown_fields)]
pub struct VerifiedTranscriptEvent {
    pub message_id: String,
    pub role: TranscriptRole,
    pub text: String,
    pub quoted_or_pasted: bool,
    pub verified_personal_preference: bool,
}
#[derive(Debug, PartialEq, Eq)]
pub enum RunOutcome {
    Idle,
    Committed(usize),
    CleanupComplete,
    Paused(&'static str),
    RetryScheduled(u64),
    Rejected,
}
#[derive(Clone)]
struct Batch {
    state: String,
    context: Context,
    ticket: CaptureTicket,
    events: Vec<VerifiedTranscriptEvent>,
    due: u64,
    retries: usize,
}
pub struct Organizer<'a> {
    service: &'a Service,
    model: Option<Box<dyn ModelClient>>,
    batches: BTreeMap<String, Batch>,
    recovery_failed: bool,
    #[cfg(test)]
    after_inner: Option<Box<dyn FnOnce() + Send>>,
}
impl<'a> Organizer<'a> {
    /// 创建单并发整理器；未配置模型时明确暂停。
    /// Args: service: 共享内核；model: 可取消模型客户端。
    /// Returns: 整理器。Raises: 无。
    pub fn new(service: &'a Service, model: Option<Box<dyn ModelClient>>) -> Self {
        let mut result = Self {
            service,
            model,
            batches: BTreeMap::new(),
            recovery_failed: false,
            #[cfg(test)]
            after_inner: None,
        };
        match service.organizer_restore() {
            Ok(pending) => {
                for (workspace, message, payload, received, ticket) in pending {
                    let Ok(saved) = serde_json::from_str::<SavedEvent>(&payload) else {
                        result.recovery_failed = true;
                        continue;
                    };
                    let batch = result
                        .batches
                        .entry(workspace.clone())
                        .or_insert_with(|| Batch {
                            context: Context {
                                workspace_id: workspace,
                                actor: crate::scope::Actor::Organizer,
                            },
                            ticket,
                            events: Vec::new(),
                            due: received.saturating_add(300_000),
                            retries: 0,
                            state: saved.state.clone(),
                        });
                    batch.due = batch
                        .due
                        .max(received.saturating_add(300_000))
                        .max(saved.due);
                    batch.retries = batch.retries.max(saved.retries);
                    batch.events.push(VerifiedTranscriptEvent {
                        message_id: message,
                        role: TranscriptRole::User,
                        text: saved.text,
                        quoted_or_pasted: false,
                        verified_personal_preference: saved.personal,
                    });
                }
            }
            Err(_) => result.recovery_failed = true,
        }
        if let Some(_slot) = service.organizer_model_slot() {
            for (workspace, batch) in &mut result.batches {
                let ids = batch
                    .events
                    .iter()
                    .map(|e| e.message_id.clone())
                    .collect::<Vec<_>>();
                if let Ok(active) = service.organizer_reconcile(workspace, &ids) {
                    batch.events.retain(|e| active.contains(&e.message_id));
                }
            }
            result.batches.retain(|_, b| !b.events.is_empty());
        }
        result
    }
    /// 返回缺少配置或可信待处理来源的暂停原因。
    /// Args: 无。Returns: 暂停原因；可运行时为 None。Raises: 无。
    pub fn paused_reason(&self) -> Option<&'static str> {
        if self.service.organizer_interrupted().unwrap_or(false) {
            return Some("previous_organization_interrupted");
        }
        if self.recovery_failed {
            return Some("pending_recovery_failed");
        }
        if self.batches.values().any(|b| b.state == "budget") {
            return Some("over_budget_draft_retained");
        }
        if self.batches.values().any(|b| b.state == "cleanup") {
            return Some("pending_cleanup_failed");
        }
        if self.model.is_none() {
            Some("model_not_configured")
        } else if self.batches.values().all(|b| {
            b.ticket
                .cancellation
                .load(std::sync::atomic::Ordering::Acquire)
        }) {
            Some("trusted_source_unavailable")
        } else {
            None
        }
    }
    /// 输入进入时捕获票据，只收集未引用的结构化用户消息。
    /// Args: context: 宿主绑定项目；event: 已验证事件；now: UTC 毫秒。
    /// Returns: 是否进入队列。Raises: Disabled、Busy 或持久化错误。
    pub fn ingest(
        &mut self,
        context: &Context,
        event: VerifiedTranscriptEvent,
        now: u64,
    ) -> Result<bool, MemoryError> {
        self.batches.retain(|_, b| {
            !b.ticket
                .cancellation
                .load(std::sync::atomic::Ordering::Acquire)
        });
        let ticket = self.service.capture()?;
        if !Self::persist(self.service, context, &event, now, &ticket)? {
            return Ok(false);
        }
        let batch = self
            .batches
            .entry(context.workspace_id.clone())
            .or_insert_with(|| Batch {
                context: context.clone(),
                ticket,
                events: Vec::new(),
                due: now.saturating_add(300_000),
                retries: 0,
                state: "pending".into(),
            });
        batch.events.push(event);
        batch.due = now.saturating_add(300_000);
        batch.retries = 0;
        batch.state = "pending".into();
        Ok(true)
    }
    /// 保存原始宿主票据对应的可信来源，成功后才可报告接受。
    /// Args: service/context/event/now/ticket: 原始绑定输入。Returns: 是否新增。Raises: 存储或代数错误。
    pub(crate) fn persist(
        service: &Service,
        context: &Context,
        event: &VerifiedTranscriptEvent,
        now: u64,
        ticket: &CaptureTicket,
    ) -> Result<bool, MemoryError> {
        if event.role != TranscriptRole::User
            || event.quoted_or_pasted
            || event.message_id.is_empty()
        {
            return Ok(false);
        }
        if !service.organizer_seen(
            context,
            &event.message_id,
            ticket,
            &serde_json::to_string(&SavedEvent {
                text: event.text.clone(),
                personal: event.verified_personal_preference,
                retries: 0,
                due: 0,
                state: "pending".into(),
                attempts: 0,
                draft: None,
            })
            .map_err(|_| MemoryError::Unavailable)?,
            now,
        )? {
            return Ok(false);
        }
        Ok(true)
    }
    /// 执行一个到期项目，保留原输入票据并以时钟安排有限重试。
    /// Args: now: UTC 毫秒；不得传入倒退时钟。
    /// Returns: 状态、提交数或下一重试时间。Raises: 错误以状态返回。
    pub fn run_due(&mut self, now: u64) -> RunOutcome {
        if self.recovery_failed {
            return RunOutcome::Paused("pending_recovery_failed");
        }
        self.batches.retain(|_, b| {
            !b.ticket
                .cancellation
                .load(std::sync::atomic::Ordering::Acquire)
        });
        if self.batches.is_empty() && self.service.organizer_interrupted().unwrap_or(false) {
            return RunOutcome::Paused("previous_organization_interrupted");
        }
        let key = self
            .batches
            .iter()
            .find(|(_, b)| b.due <= now)
            .map(|(k, b)| {
                (
                    k.clone(),
                    b.clone(),
                    b.events
                        .iter()
                        .map(|e| e.message_id.clone())
                        .collect::<Vec<_>>(),
                )
            });
        if key.is_none() {
            return RunOutcome::Idle;
        }
        let service = self.service;
        let Some(slot) = service.organizer_model_slot() else {
            return RunOutcome::Paused("model_busy");
        };
        let outcome = self.run_due_inner(now);
        #[cfg(test)]
        if let Some(hook) = self.after_inner.take() {
            hook();
        }
        if matches!(
            outcome,
            RunOutcome::Committed(_)
                | RunOutcome::CleanupComplete
                | RunOutcome::Rejected
                | RunOutcome::Paused("model_failed")
        ) && let Some((key, mut snapshot, messages)) = key
        {
            let terminal = service.organizer_terminal(&key, &messages);
            drop(slot);
            if terminal.is_err() || service.organizer_finish(&key, &messages).is_err() {
                snapshot.state = "cleanup".into();
                self.batches.insert(key, snapshot);
                return RunOutcome::Paused("pending_cleanup_failed");
            }
        } else {
            drop(slot);
        }
        outcome
    }
    /// 执行已选择的内存批次；持久终态由外层确认。
    /// Args: now: UTC 毫秒。Returns: 执行结果。Raises: 错误转换为状态。
    fn run_due_inner(&mut self, now: u64) -> RunOutcome {
        self.batches.retain(|_, b| {
            !b.ticket
                .cancellation
                .load(std::sync::atomic::Ordering::Acquire)
        });
        let Some(key) = self
            .batches
            .iter()
            .find(|(_, b)| b.due <= now)
            .map(|(k, _)| k.clone())
        else {
            return RunOutcome::Idle;
        };
        let Some(model) = self.model.as_ref() else {
            return RunOutcome::Paused("model_not_configured");
        };
        let mut batch = self.batches.remove(&key).expect("selected existing batch");
        if batch.state == "budget" {
            self.batches.insert(key, batch);
            return RunOutcome::Paused("over_budget_draft_retained");
        }
        if batch.state == "cleanup" {
            return RunOutcome::CleanupComplete;
        }
        let ids = batch
            .events
            .iter()
            .map(|e| e.message_id.clone())
            .collect::<Vec<_>>();
        let active = match self.service.organizer_reconcile(&key, &ids) {
            Ok(active) => active,
            Err(_) => {
                self.batches.insert(key, batch);
                return RunOutcome::Paused("source_reconcile_failed");
            }
        };
        batch.events.retain(|e| active.contains(&e.message_id));
        if batch.events.is_empty() {
            return if self.service.organizer_interrupted().unwrap_or(false) {
                RunOutcome::Paused("previous_organization_interrupted")
            } else {
                RunOutcome::Idle
            };
        }
        let cancel = Cancellation(batch.ticket.cancellation.clone());
        let context = match self
            .service
            .organizer_context(&batch.context, &batch.ticket)
        {
            Ok(context) => context,
            Err(_) => {
                self.batches.insert(key, batch);
                return RunOutcome::Paused("context_unavailable");
            }
        };
        let request = ModelRequest {
            context,
            workspace: key.clone(),
            sources: batch.events.clone(),
        };
        let messages = batch
            .events
            .iter()
            .map(|e| e.message_id.clone())
            .collect::<Vec<_>>();
        match self.service.organizer_claim(&key, &messages, now) {
            Ok(state) if state == "ready" => {}
            Ok(state) if state == "done" || state == "stale" => return RunOutcome::Committed(0),
            Ok(state) if state == "budget" => {
                batch.state = "budget".into();
                self.batches.insert(key, batch);
                return RunOutcome::Paused("over_budget_draft_retained");
            }
            _ => {
                self.batches.insert(key, batch);
                return RunOutcome::Paused("claim_unavailable");
            }
        }
        let candidates = match model.extract(&request, &cancel) {
            Ok(c) => c,
            Err(ModelError::Retryable) if batch.retries < 2 && !cancel.is_cancelled() => {
                batch.due = now.saturating_add([1000, 5000][batch.retries]);
                batch.retries += 1;
                let due = batch.due;
                let messages = batch
                    .events
                    .iter()
                    .map(|e| e.message_id.clone())
                    .collect::<Vec<_>>();
                if self
                    .service
                    .organizer_retry(&key, &messages, batch.retries, due)
                    .is_err()
                {
                    self.batches.insert(key, batch);
                    return RunOutcome::Paused("retry_persist_failed");
                }
                self.batches.insert(key, batch);
                return RunOutcome::RetryScheduled(due);
            }
            Err(_) => return RunOutcome::Paused("model_failed"),
        };
        if cancel.is_cancelled() {
            return RunOutcome::Rejected;
        }
        let mut targets = std::collections::HashSet::new();
        for Candidate::Write { scope, name, .. } in &candidates {
            if !targets.insert(format!("{scope:?}/{name}")) {
                return RunOutcome::Rejected;
            }
        }
        let mut count = 0;
        for candidate in candidates {
            let Candidate::Write {
                scope,
                name,
                content,
                evidence,
                ..
            } = &candidate;
            if evidence.is_empty()
                || evidence
                    .iter()
                    .any(|id| !batch.events.iter().any(|e| &e.message_id == id))
            {
                return RunOutcome::Rejected;
            }
            if matches!(scope,Scope::Project(id) if id!=&key)
                || (*scope == Scope::Personal
                    && evidence.iter().any(|id| {
                        !batch
                            .events
                            .iter()
                            .any(|e| &e.message_id == id && e.verified_personal_preference)
                    }))
            {
                return RunOutcome::Rejected;
            }
            // lesson 必须携带验证状态；ADR 的 proposed 约束由存储层验证。
            if (name == "lesson.md" || name.starts_with("lessons/"))
                && crate::opening::metadata(content)
                    .ok()
                    .and_then(|m| m.get("verification").cloned())
                    .as_deref()
                    != Some("unverified")
            {
                return RunOutcome::Rejected;
            }
            // 每候选只接受一条来源，避免合并 ID 破坏遗忘来源匹配。
            if evidence.len() != 1 {
                return RunOutcome::Rejected;
            }
            match self.service.organizer_commit(
                &batch.context,
                &batch.ticket,
                &candidate,
                &evidence[0],
            ) {
                Ok(()) => count += 1,
                Err(MemoryError::Busy) => {
                    if batch.retries >= 2 {
                        return RunOutcome::Paused("model_failed");
                    }
                    batch.due = now.saturating_add([1000, 5000][batch.retries]);
                    batch.retries += 1;
                    let due = batch.due;
                    let messages = batch
                        .events
                        .iter()
                        .map(|e| e.message_id.clone())
                        .collect::<Vec<_>>();
                    let persisted =
                        self.service
                            .organizer_retry(&key, &messages, batch.retries, due);
                    self.batches.insert(key, batch);
                    return if persisted.is_ok() {
                        RunOutcome::RetryScheduled(due)
                    } else {
                        RunOutcome::Paused("retry_persist_failed")
                    };
                }
                Err(MemoryError::OverBudget) => {
                    let paused = self
                        .service
                        .organizer_pause_budget(&key, &messages, content);
                    batch.state = "budget".into();
                    self.batches.insert(key, batch);
                    if paused.is_err() {
                        return RunOutcome::Paused("budget_pause_persist_failed");
                    }
                    return RunOutcome::Paused("over_budget_draft_retained");
                }
                Err(MemoryError::Unavailable) => {
                    let _ = self.service.organizer_reconcile(&key, &messages);
                    return RunOutcome::Paused("previous_organization_interrupted");
                }
                Err(_) => return RunOutcome::Rejected,
            }
        }
        RunOutcome::Committed(count)
    }
}

#[derive(serde::Serialize, serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct SavedEvent {
    text: String,
    personal: bool,
    #[serde(default)]
    retries: usize,
    #[serde(default)]
    due: u64,
    #[serde(default = "pending_state")]
    state: String,
    #[serde(default)]
    attempts: u64,
    #[serde(default)]
    draft: Option<String>,
}

fn pending_state() -> String {
    "pending".into()
}

#[cfg(test)]
mod terminal_lease_tests {
    use super::*;
    use std::sync::{Arc, Barrier};
    struct Empty;
    impl ModelClient for Empty {
        fn extract(
            &self,
            _: &ModelRequest,
            _: &Cancellation,
        ) -> Result<Vec<Candidate>, ModelError> {
            Ok(Vec::new())
        }
    }
    #[test]
    fn live_success_keeps_model_lease_until_durable_terminal() {
        let root = tempfile::tempdir().unwrap();
        let service = Service::new(root.path().into()).unwrap();
        let ctx = Context {
            workspace_id: "a".into(),
            actor: crate::scope::Actor::Organizer,
        };
        let mut a = Organizer::new(&service, Some(Box::new(Empty)));
        a.ingest(
            &ctx,
            VerifiedTranscriptEvent {
                message_id: "m1".into(),
                role: TranscriptRole::User,
                text: "fact".into(),
                quoted_or_pasted: false,
                verified_personal_preference: false,
            },
            0,
        )
        .unwrap();
        let mut b = Organizer::new(&service, Some(Box::new(Empty)));
        let ready = Arc::new(Barrier::new(2));
        let release = Arc::new(Barrier::new(2));
        let (hook_ready, hook_release) = (ready.clone(), release.clone());
        a.after_inner = Some(Box::new(move || {
            hook_ready.wait();
            hook_release.wait();
        }));
        let (first, second) = std::thread::scope(|scope| {
            let contender = scope.spawn(move || {
                ready.wait();
                let outcome = b.run_due(300000);
                release.wait();
                outcome
            });
            let first = a.run_due(300000);
            (first, contender.join().unwrap())
        });
        assert_eq!(first, RunOutcome::Committed(0));
        assert_eq!(second, RunOutcome::Paused("model_busy"));
        assert!(!service.organizer_interrupted().unwrap());
        let mut recovered = Organizer::new(&service, Some(Box::new(Empty)));
        assert_eq!(recovered.run_due(300000), RunOutcome::Idle);
    }
}

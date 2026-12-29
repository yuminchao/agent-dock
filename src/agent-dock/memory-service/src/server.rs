//! 可信宿主绑定的同步协议层；此模块本身不是操作系统认证边界。
use crate::{
    opening,
    protocol::MemoryError,
    scope::{Actor, Context, Scope},
    store::Store,
};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::{
    io::Read,
    path::PathBuf,
    sync::{Arc, Mutex, TryLockError},
};
type RestoredOrganizerEvent = (String, String, String, u64, CaptureTicket);
const MAX_MESSAGE: usize = 1024 * 1024;
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Settings {
    enabled: bool,
    generation: u64,
    #[serde(default)]
    last_enable_cutoff_ms: u64,
}
struct State {
    store: Store,
    settings: Settings,
    cancellations: Vec<std::sync::Weak<std::sync::atomic::AtomicBool>>,
    scan_problems: std::collections::HashMap<String, Vec<Value>>,
}
pub struct Service {
    identity: Arc<()>,
    state: Mutex<State>,
    settings_path: PathBuf,
    organizer_model_gate: Mutex<()>,
    schedule_gate: Mutex<()>,
}
pub struct Connection<'a> {
    service: &'a Service,
    context: Context,
}
/// 不可从 JSON 或调用者字段构造；代数仅由可信宿主捕获。
#[derive(Clone)]
pub struct CaptureTicket {
    service_identity: Arc<()>,
    pub(crate) cancellation: Arc<std::sync::atomic::AtomicBool>,
    generation: u64,
    source_time_ms: Option<u64>,
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Request {
    id: Value,
    method: String,
    #[serde(default)]
    params: Params,
}
#[derive(Default, Deserialize)]
#[serde(deny_unknown_fields)]
struct Params {
    scope: Option<WireScope>,
    name: Option<String>,
    content: Option<String>,
    expected: Option<u64>,
    version: Option<u64>,
    enabled: Option<bool>,
    kind: Option<String>,
    title: Option<String>,
    slug: Option<String>,
    action: Option<String>,
    expected_version: Option<u64>,
    doc_path: Option<String>,
    doc_type: Option<String>,
    summary: Option<String>,
    focus: Option<String>,
    request_id: Option<String>,
    status: Option<String>,
    limit: Option<u64>,
    verdict: Option<String>,
    comments: Option<String>,
    message: Option<String>,
    reply: Option<String>,
    workspace_path: Option<String>,
    source_session_id: Option<String>,
    source_agent: Option<String>,
    // 定时任务参数
    task_id: Option<String>,
    schedule_id: Option<String>,
    prompt: Option<String>,
    schedule_type: Option<String>,
    preset: Option<String>,
    time: Option<String>,
    weekday: Option<u64>,
    cron_expr: Option<String>,
    run_at: Option<Value>,
    missed_run_grace_minutes: Option<u64>,
    creation_key: Option<String>,
    enabled_only: Option<bool>,
    completed_at_ms: Option<u64>,
}
#[derive(Deserialize)]
#[serde(rename_all = "lowercase")]
enum WireScope {
    Personal,
    Project,
}
impl Service {
    /// 有界等待获取服务状态锁，避免前台交互请求撞上后台扫描线程立即返回 Busy。
    /// Args: timeout 为最大等待时长。Returns: 状态锁守卫。Raises: Busy 或 Unavailable。
    fn lock_state_bounded(
        &self,
        timeout: std::time::Duration,
    ) -> Result<std::sync::MutexGuard<'_, State>, MemoryError> {
        let deadline = std::time::Instant::now() + timeout;
        loop {
            match self.state.try_lock() {
                Ok(guard) => return Ok(guard),
                Err(TryLockError::WouldBlock) => {
                    let now = std::time::Instant::now();
                    if now >= deadline {
                        return Err(MemoryError::Busy);
                    }
                    let remain = deadline.saturating_duration_since(now);
                    std::thread::sleep(remain.min(std::time::Duration::from_millis(5)));
                }
                Err(_) => return Err(MemoryError::Unavailable),
            }
        }
    }

    /// 在服务状态锁和当前启用代数下执行可信宿主通知操作。
    /// Args: operation 接收记忆存储、开关代数和配置根目录。
    /// Returns: 宿主调用结果。Raises: Busy、Forbidden 或存储错误。
    pub(crate) fn with_notice<T>(
        &self,
        operation: impl FnOnce(&mut Store, u64, &std::path::Path) -> Result<T, MemoryError>,
    ) -> Result<T, MemoryError> {
        let mut state = self.lock_state_bounded(std::time::Duration::from_millis(300))?;
        if !state.settings.enabled {
            return Err(MemoryError::Forbidden);
        }
        let generation = state.settings.generation;
        let root = self
            .settings_path
            .parent()
            .ok_or(MemoryError::Unavailable)?;
        operation(&mut state.store, generation, root)
    }

    /// 只读核实宿主稳定来源曾被接纳，不恢复授权或读取笔记正文。
    /// Args: context: 固定宿主项目；message: 原始稳定消息 ID。
    /// Returns: 是否有持久接纳证据；不代表笔记仍存在。Raises: Forbidden、Busy 或存储错误。
    pub(crate) fn organizer_source_admitted(
        &self,
        context: &Context,
        message: &str,
    ) -> Result<bool, MemoryError> {
        if context.actor != Actor::Organizer {
            return Err(MemoryError::Forbidden);
        }
        Scope::Project(context.workspace_id.clone()).resolve(context)?;
        let state = self.state.try_lock().map_err(|_| MemoryError::Busy)?;
        state
            .store
            .organizer_source_admitted(&context.workspace_id, message)
    }
    /// 获取执行截止时间取消句柄，不暴露存储或管理能力。
    /// Args: 无。Returns: 当前 SQLite 中断句柄。Raises: 锁不可用时返回 None。
    pub(crate) fn interrupt_handle(&self) -> Option<rusqlite::InterruptHandle> {
        self.state
            .try_lock()
            .ok()
            .map(|state| state.store.interrupt_handle())
    }
    /// 初始化独立记忆目录与开关；损坏设置不覆盖。
    /// Args: root: 宿主提供的专用目录。Returns: 服务。Raises: 设置或存储错误。
    pub fn new(root: PathBuf) -> Result<Self, MemoryError> {
        let store = Store::new(root.clone())?;
        let settings_path = root.join("settings.json");
        let settings = match std::fs::symlink_metadata(&settings_path) {
            Ok(_) => {
                let mut bytes = Vec::new();
                crate::store::open_regular(&settings_path, false, false, false)?
                    .take(4097)
                    .read_to_end(&mut bytes)
                    .map_err(|_| MemoryError::Unavailable)?;
                if bytes.len() > 4096 {
                    return Err(MemoryError::Unavailable);
                }
                serde_json::from_slice(&bytes).map_err(|_| MemoryError::Unavailable)?
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Settings {
                enabled: true,
                generation: 0,
                last_enable_cutoff_ms: 0,
            },
            Err(_) => return Err(MemoryError::Unavailable),
        };
        Ok(Self {
            identity: Arc::new(()),
            state: Mutex::new(State {
                store,
                settings,
                cancellations: Vec::new(),
                scan_problems: std::collections::HashMap::new(),
            }),
            settings_path,
            organizer_model_gate: Mutex::new(()),
            schedule_gate: Mutex::new(()),
        })
    }
    /// 将身份绑定到连接；只能由可信宿主启动代码调用，禁止直接映射模型输入。
    /// Args: context: 宿主身份与项目。Returns: 连接。Raises: 无。
    pub fn bind(&self, context: Context) -> Connection<'_> {
        Connection {
            service: self,
            context,
        }
    }
    /// 捕获允许提炼的输入代数；关闭期间不能获取票据，也不缓存输入。
    /// Args: 无。Returns: 不透明票据。Raises: Disabled 或 Busy。
    pub fn capture(&self) -> Result<CaptureTicket, MemoryError> {
        let mut state = self.lock_state_bounded(std::time::Duration::from_millis(300))?;
        if !state.settings.enabled {
            return Err(MemoryError::Disabled);
        }
        let cancellation = Arc::new(std::sync::atomic::AtomicBool::new(false));
        state.cancellations.retain(|c| c.strong_count() > 0);
        state.cancellations.push(Arc::downgrade(&cancellation));
        Ok(CaptureTicket {
            cancellation,
            service_identity: self.identity.clone(),
            generation: state.settings.generation,
            source_time_ms: None,
        })
    }
}
impl Connection<'_> {
    /// 分发受限 JSON；正文始终作为纯文本数据返回，不解释其中指令。
    /// Args: input: 单个 JSON 请求。Returns: 带原请求 ID 的响应。Raises: 错误编码在响应中。
    pub fn dispatch(&self, input: &str) -> Value {
        let request = match parse_request(input) {
            Ok(request) => request,
            Err(()) => return error(Value::Null, "InvalidRequest", None),
        };
        // Review 与跨会话消息队列仅读写本地原子 JSON 文件，不访问 SQLite 状态锁，避免被后台扫描阻塞。
        if matches!(
            request.method.as_str(),
            "review.create"
                | "review.list"
                | "review.get"
                | "review.submit_result"
                | "review.send_message"
                | "review.reply_message"
        ) {
            return self.execute_review(&request);
        }
        if matches!(
            request.method.as_str(),
            "schedule.list"
                | "schedule.create"
                | "schedule.update"
                | "schedule.delete"
                | "schedule.run_now"
                | "schedule.tick"
                | "schedule.record_result"
        ) {
            return self.execute_schedule(&request);
        }
        // 捕获先于提交锁；未来整理器通过 dispatch_captured 持有原输入代数。
        let ticket = if self.context.actor == Actor::User {
            None
        } else {
            match self.service.capture() {
                Ok(t) => Some(t),
                Err(e) => return error(request.id, code(&e), None),
            }
        };
        if self.context.actor == Actor::Organizer
            && matches!(
                request.method.as_str(),
                "memory.write"
                    | "memory.delete"
                    | "memory.edit"
                    | "memory.restore"
                    | "memory.set_enabled"
            )
        {
            return error(request.id, "Forbidden", None);
        }
        self.execute(request, ticket.as_ref())
    }
    /// 整理器提交必须携带原输入票据，重开后也不能复用旧代数。
    /// Args: input: 请求；ticket: 输入采集票据。Returns: 协议响应。Raises: 响应错误。
    pub fn dispatch_captured(&self, input: &str, ticket: &CaptureTicket) -> Value {
        if self.context.actor != Actor::Organizer {
            return error(Value::Null, "Forbidden", None);
        }
        match parse_request(input) {
            Ok(request) => self.execute(request, Some(ticket)),
            Err(()) => error(Value::Null, "InvalidRequest", None),
        }
    }

    fn execute_review(&self, request: &Request) -> Value {
        let operation_id = crate::diagnostics::operation_id();
        let started = std::time::Instant::now();
        let p = &request.params;
        let result = (|| -> Result<Value, MemoryError> {
            let root = self
                .service
                .settings_path
                .parent()
                .ok_or(MemoryError::Unavailable)?;
            match request.method.as_str() {
                "review.create" => crate::review::create(
                    root,
                    &self.context.workspace_id,
                    p.workspace_path.as_deref(),
                    p.source_session_id.as_deref(),
                    p.source_agent.as_deref(),
                    p.doc_path.as_deref().ok_or(MemoryError::InvalidPath)?,
                    p.title.as_deref(),
                    p.doc_type.as_deref(),
                    p.summary.as_deref(),
                    p.focus.as_deref(),
                ),
                "review.list" => crate::review::list(root, p.status.as_deref(), p.limit),
                "review.get" => crate::review::get(
                    root,
                    p.request_id.as_deref().ok_or(MemoryError::InvalidPath)?,
                ),
                "review.submit_result" => crate::review::submit_result(
                    root,
                    p.request_id.as_deref().ok_or(MemoryError::InvalidPath)?,
                    p.verdict.as_deref().ok_or(MemoryError::InvalidDocument)?,
                    p.comments.as_deref().ok_or(MemoryError::InvalidDocument)?,
                ),
                "review.send_message" => crate::review::create_message(
                    root,
                    &self.context.workspace_id,
                    p.workspace_path.as_deref(),
                    p.source_session_id.as_deref(),
                    p.source_agent.as_deref(),
                    p.message.as_deref().ok_or(MemoryError::InvalidDocument)?,
                    p.title.as_deref(),
                ),
                "review.reply_message" => crate::review::reply_message(
                    root,
                    p.request_id.as_deref().ok_or(MemoryError::InvalidPath)?,
                    p.reply.as_deref().ok_or(MemoryError::InvalidDocument)?,
                    p.status.as_deref(),
                ),
                _ => Err(MemoryError::InvalidDocument),
            }
        })();
        let silent_idle_tick = request.method == "schedule.tick"
            && result.as_ref().is_ok_and(|v| {
                v["enqueued"].as_array().is_some_and(|a| a.is_empty())
                    && v["missed"].as_array().is_some_and(|a| a.is_empty())
                    && v["skippedInflight"].as_array().is_some_and(|a| a.is_empty())
            });
        if !silent_idle_tick {
            crate::diagnostics::event(
                "memory_request",
                json!({"operation_id":operation_id,"request_id":request.id,"method":request.method,"workspace_id":self.context.workspace_id,"scope":"","name":request.params.name,"action":"","elapsed_ms":started.elapsed().as_millis() as u64,"code":result.as_ref().err().map(code).unwrap_or("ok")}),
                result.is_err(),
            );
        }
        match result {
            Ok(value) => json!({"id":request.id,"result":value}),
            Err(e) => error(request.id.clone(), code(&e), None),
        }
    }

    fn execute_schedule(&self, request: &Request) -> Value {
        let operation_id = crate::diagnostics::operation_id();
        let started = std::time::Instant::now();
        let p = &request.params;
        let result = (|| -> Result<Value, MemoryError> {
            let _guard = self
                .service
                .schedule_gate
                .lock()
                .map_err(|_| MemoryError::Unavailable)?;
            let root = self
                .service
                .settings_path
                .parent()
                .ok_or(MemoryError::Unavailable)?;
            match request.method.as_str() {
                "schedule.list" => crate::schedule::list(root, p.enabled_only.unwrap_or(false)),
                "schedule.create" => crate::schedule::create(
                    root,
                    &self.context.workspace_id,
                    p.source_session_id.as_deref(),
                    crate::schedule::CreateArgs {
                        title: p.title.as_deref(),
                        prompt: p.prompt.as_deref().ok_or(MemoryError::InvalidDocument)?,
                        schedule_type: p
                            .schedule_type
                            .as_deref()
                            .ok_or(MemoryError::InvalidDocument)?,
                        preset: p.preset.as_deref(),
                        time: p.time.as_deref(),
                        weekday: p.weekday,
                        cron_expr: p.cron_expr.as_deref(),
                        run_at: p.run_at.as_ref(),
                        missed_run_grace_minutes: p.missed_run_grace_minutes,
                        creation_key: p.creation_key.as_deref(),
                        enabled: p.enabled,
                    },
                ),
                "schedule.update" => crate::schedule::update(
                    root,
                    crate::schedule::UpdateArgs {
                        task_id: p.task_id.as_deref().ok_or(MemoryError::InvalidPath)?,
                        title: p.title.as_deref(),
                        prompt: p.prompt.as_deref(),
                        schedule_type: p.schedule_type.as_deref(),
                        preset: p.preset.as_deref(),
                        time: p.time.as_deref(),
                        weekday: p.weekday,
                        cron_expr: p.cron_expr.as_deref(),
                        run_at: p.run_at.as_ref(),
                        missed_run_grace_minutes: p.missed_run_grace_minutes,
                        enabled: p.enabled,
                    },
                ),
                "schedule.delete" => crate::schedule::delete(
                    root,
                    p.task_id.as_deref().ok_or(MemoryError::InvalidPath)?,
                ),
                "schedule.run_now" => crate::schedule::run_now(
                    root,
                    p.task_id.as_deref().ok_or(MemoryError::InvalidPath)?,
                ),
                "schedule.tick" => crate::schedule::tick(root),
                "schedule.record_result" => crate::schedule::record_result(
                    root,
                    p.schedule_id.as_deref().ok_or(MemoryError::InvalidPath)?,
                    p.request_id.as_deref().ok_or(MemoryError::InvalidPath)?,
                    p.verdict.as_deref(),
                    p.summary.as_deref(),
                    p.completed_at_ms,
                ),
                _ => Err(MemoryError::InvalidDocument),
            }
        })();
        let silent_idle_tick = request.method == "schedule.tick"
            && result.as_ref().is_ok_and(|v| {
                v["enqueued"].as_array().is_some_and(|a| a.is_empty())
                    && v["missed"].as_array().is_some_and(|a| a.is_empty())
                    && v["skippedInflight"].as_array().is_some_and(|a| a.is_empty())
            });
        if !silent_idle_tick {
            crate::diagnostics::event(
                "memory_request",
                json!({"operation_id":operation_id,"request_id":request.id,"method":request.method,"workspace_id":self.context.workspace_id,"scope":"","name":request.params.name,"action":"","elapsed_ms":started.elapsed().as_millis() as u64,"code":result.as_ref().err().map(code).unwrap_or("ok")}),
                result.is_err(),
            );
        }
        match result {
            Ok(value) => json!({"id":request.id,"result":value}),
            Err(e) => error(request.id.clone(), code(&e), None),
        }
    }

    fn execute(&self, request: Request, ticket: Option<&CaptureTicket>) -> Value {
        let mut state = match self
            .service
            .lock_state_bounded(std::time::Duration::from_millis(300))
        {
            Ok(s) => s,
            Err(MemoryError::Busy) => return error(request.id, "Busy", None),
            Err(_) => return error(request.id, "Unavailable", None),
        };
        if self.context.actor != Actor::User
            && (!state.settings.enabled
                || ticket.is_none_or(|t| {
                    t.generation != state.settings.generation
                        || !Arc::ptr_eq(&t.service_identity, &self.service.identity)
                }))
        {
            return error(request.id, "Disabled", None);
        }
        let operation_id = crate::diagnostics::operation_id();
        let started = std::time::Instant::now();
        let result = self.route(&mut state, &request);
        let method = match request.method.as_str() {
            m @ ("memory.edit"
            | "memory.read"
            | "memory.read_raw"
            | "memory.opening"
            | "memory.list"
            | "memory.contract"
            | "memory.instructions.get"
            | "memory.instructions.set"
            | "memory.instructions.reset"
            | "review.create"
            | "review.list"
            | "review.get"
            | "review.submit_result"
            | "review.send_message"
            | "review.reply_message"
            | "memory.write"
            | "memory.delete"
            | "memory.restore"
            | "memory.inventory"
            | "memory.templates"
            | "memory.create_adr"
            | "memory.status"
            | "memory.set_enabled"
            | "memory.export"
            | "memory.versions") => m,
            _ => "unknown",
        };
        crate::diagnostics::event(
            "memory_request",
            json!({"operation_id":operation_id,"request_id":request.id,"method":method,"workspace_id":self.context.workspace_id,"scope":match request.params.scope {Some(WireScope::Personal)=>"personal",Some(WireScope::Project)=>"project",None=>""},"name":request.params.name,"action":match request.params.action.as_deref(){Some("write")=>"write",Some("delete")=>"delete",_=>""},"elapsed_ms":started.elapsed().as_millis() as u64,"code":result.as_ref().err().map(code).unwrap_or("ok")}),
            result.is_err(),
        );
        match result {
            Ok(mut value) => {
                if request.method == "memory.edit" {
                    value["operation_id"] = json!(operation_id);
                }
                json!({"id":request.id,"result":value})
            }
            Err(e) => {
                if matches!(
                    request.method.as_str(),
                    "memory.edit" | "memory.read" | "memory.read_raw"
                ) {
                    let p = &request.params;
                    let scope = if matches!(p.scope, Some(WireScope::Personal)) {
                        Scope::Personal
                    } else {
                        Scope::Project(self.context.workspace_id.clone())
                    };
                    let read_document = if request.method == "memory.read" {
                        p.name.as_deref().and_then(|name| {
                            state.store.read(&self.context, scope.clone(), name).ok()
                        })
                    } else {
                        None
                    };
                    let mut details = p.content.as_deref().or_else(||read_document.as_ref().map(|d|d.content.as_str())).and_then(|text| crate::contract::problem(&scope,p.name.as_deref().unwrap_or(""),text,read_document.as_ref().map_or(p.expected_version.unwrap_or(0),|d|d.version)))
                        .unwrap_or_else(|| json!({"scope":if scope==Scope::Personal{"personal"}else{"project"},"name":p.name,"code":code(&e),"issues":[{"rule":code(&e),"message":repair_message(&e),"suggestion":repair_message(&e)}]}));
                    if !matches!(e, MemoryError::InvalidDocument | MemoryError::OverBudget) {
                        details["code"] = json!(code(&e));
                    }
                    details["operation_id"] = json!(operation_id);
                    if details.get("retryable").is_none() {
                        details["retryable"] = json!(matches!(
                            e,
                            MemoryError::InvalidDocument
                                | MemoryError::OverBudget
                                | MemoryError::Conflict
                                | MemoryError::Busy
                        ));
                    }
                    let mut diagnostic = details.clone();
                    diagnostic["workspace_id"] = json!(self.context.workspace_id);
                    if let Some(issue) = details["issues"]
                        .as_array()
                        .and_then(|issues| issues.first())
                    {
                        for key in ["rule", "line", "column", "measured", "limit"] {
                            diagnostic[key] = issue[key].clone();
                        }
                    }
                    crate::diagnostics::event("memory_validation_failed", diagnostic, true);
                    return json!({"id":request.id,"error":details});
                }
                let details = if matches!(e, MemoryError::OverBudget) {
                    state
                        .store
                        .budget_failure()
                        .map(|b| json!({"measured":b.measured,"budget":b.limit,"draft":b.draft}))
                } else {
                    None
                };
                error(request.id, code(&e), details)
            }
        }
    }
    fn route(&self, state: &mut State, request: &Request) -> Result<Value, MemoryError> {
        let p = &request.params;
        if matches!(
            request.method.as_str(),
            "memory.status"
                | "memory.set_enabled"
                | "memory.export"
                | "memory.inventory"
                | "memory.templates"
                | "memory.create_adr"
        ) && self.context.actor != Actor::User
        {
            return Err(MemoryError::Forbidden);
        }
        if request.method == "memory.instructions.get"
            || request.method == "memory.instructions.set"
            || request.method == "memory.instructions.reset"
        {
            if self.context.actor != Actor::User {
                return Err(MemoryError::Forbidden);
            }
            let root = self
                .service
                .settings_path
                .parent()
                .ok_or(MemoryError::Unavailable)?;
            if request.method == "memory.instructions.reset" {
                let (content, backup_path) = crate::instructions::reset(root)?;
                return Ok(json!({"content": content, "backup_path": backup_path}));
            }
            if request.method == "memory.instructions.set" {
                crate::instructions::save(
                    root,
                    p.content.as_deref().ok_or(MemoryError::InvalidDocument)?,
                )?;
            }
            return Ok(json!({"content":crate::instructions::load(root)?}));
        }
        if matches!(
            request.method.as_str(),
            "review.create" | "review.list" | "review.get" | "review.submit_result"
        ) {
            let root = self
                .service
                .settings_path
                .parent()
                .ok_or(MemoryError::Unavailable)?;
            return match request.method.as_str() {
                "review.create" => crate::review::create(
                    root,
                    &self.context.workspace_id,
                    p.workspace_path.as_deref(),
                    p.source_session_id.as_deref(),
                    p.source_agent.as_deref(),
                    p.doc_path.as_deref().ok_or(MemoryError::InvalidPath)?,
                    p.title.as_deref(),
                    p.doc_type.as_deref(),
                    p.summary.as_deref(),
                    p.focus.as_deref(),
                ),
                "review.list" => crate::review::list(root, p.status.as_deref(), p.limit),
                "review.get" => crate::review::get(
                    root,
                    p.request_id.as_deref().ok_or(MemoryError::InvalidPath)?,
                ),
                "review.submit_result" => crate::review::submit_result(
                    root,
                    p.request_id.as_deref().ok_or(MemoryError::InvalidPath)?,
                    p.verdict.as_deref().ok_or(MemoryError::InvalidDocument)?,
                    p.comments.as_deref().ok_or(MemoryError::InvalidDocument)?,
                ),
                "review.send_message" => crate::review::create_message(
                    root,
                    &self.context.workspace_id,
                    p.workspace_path.as_deref(),
                    p.source_session_id.as_deref(),
                    p.source_agent.as_deref(),
                    p.message.as_deref().ok_or(MemoryError::InvalidDocument)?,
                    p.title.as_deref(),
                ),
                "review.reply_message" => crate::review::reply_message(
                    root,
                    p.request_id.as_deref().ok_or(MemoryError::InvalidPath)?,
                    p.reply.as_deref().ok_or(MemoryError::InvalidDocument)?,
                    p.status.as_deref(),
                ),
                _ => Err(MemoryError::InvalidDocument),
            };
        }
        if request.method == "memory.contract" {
            return Ok(crate::contract::contract(crate::instructions::load(
                self.service
                    .settings_path
                    .parent()
                    .ok_or(MemoryError::Unavailable)?,
            )?));
        }
        if request.method == "memory.status" {
            return Ok(
                json!({"enabled":state.settings.enabled,"generation":state.settings.generation}),
            );
        }
        if request.method == "memory.templates" {
            let content = match p.kind.as_deref() {
                Some("lesson") => crate::templates::lesson(),
                Some("adr") => crate::templates::adr(0, p.title.as_deref().unwrap_or("决策标题"))
                    .replace("# ADR-0000 ", "# ADR（创建时分配编号） "),
                _ => return Err(MemoryError::InvalidDocument),
            };
            return Ok(json!({"content":content}));
        }
        if request.method == "memory.set_enabled" {
            let enabled = p.enabled.ok_or(MemoryError::InvalidDocument)?;
            let generation = state
                .settings
                .generation
                .checked_add(1)
                .ok_or(MemoryError::Unavailable)?;
            let settings = Settings {
                enabled,
                generation,
                last_enable_cutoff_ms: if enabled {
                    crate::runtime::now().max(state.settings.last_enable_cutoff_ms)
                } else {
                    state.settings.last_enable_cutoff_ms
                },
            };
            save_settings(&self.service.settings_path, &settings)?;
            for cancellation in state.cancellations.drain(..).filter_map(|c| c.upgrade()) {
                cancellation.store(true, std::sync::atomic::Ordering::Release);
            }
            state.settings = settings;
            state.store.clear_organizer_pending(None)?;
            if !enabled {
                state.store.clear_budget_failure();
            }
            return Ok(json!({"enabled":enabled,"generation":generation}));
        }
        if matches!(request.method.as_str(), "memory.opening" | "memory.list") {
            let opening = opening::build_opening(&mut state.store, &self.context)?;
            let notes:Vec<Value>=opening.notes.into_iter().map(|n|json!({"scope":match n.scope{Scope::Personal=>"personal",Scope::Project(_)=>"project"},"name":n.name,"description":n.description})).collect();
            return Ok(if request.method == "memory.list" {
                json!({"notes":notes,"problems":opening.problems,"contract":crate::contract::contract(crate::instructions::load(self.service.settings_path.parent().ok_or(MemoryError::Unavailable)?)?)})
            } else {
                json!({"personal_summary":opening.personal_summary,"project_summary":opening.project_summary,"notes":notes,"problems":opening.problems,"contract":crate::contract::contract(crate::instructions::load(self.service.settings_path.parent().ok_or(MemoryError::Unavailable)?)?)})
            });
        }
        let scope = match p.scope.as_ref().ok_or(MemoryError::InvalidDocument)? {
            WireScope::Personal => Scope::Personal,
            WireScope::Project => Scope::Project(self.context.workspace_id.clone()),
        };
        if request.method == "memory.inventory" {
            return Ok(
                json!({"documents":state.store.management_inventory(&self.context, scope)?}),
            );
        }
        if request.method == "memory.create_adr" {
            let (name, document) = state.store.create_adr(
                &self.context,
                scope,
                p.slug.as_deref().ok_or(MemoryError::InvalidDocument)?,
                p.title.as_deref().ok_or(MemoryError::InvalidDocument)?,
            )?;
            return Ok(json!({"name":name,"content":document.content,"version":document.version}));
        }
        let name = p.name.as_deref().ok_or(MemoryError::InvalidDocument)?;
        let store = &mut state.store;
        if request.method == "memory.edit" {
            let expected = p.expected_version.ok_or(MemoryError::InvalidDocument)?;
            if p.expected.is_some() {
                return Err(MemoryError::InvalidDocument);
            }
            match p.action.as_deref() {
                Some("write") => {
                    let content = p.content.as_deref().ok_or(MemoryError::InvalidDocument)?;
                    if let Some(problem) = crate::contract::problem(&scope, name, content, expected)
                    {
                        return Err(if problem["code"] == "OverBudget" {
                            MemoryError::OverBudget
                        } else {
                            MemoryError::InvalidDocument
                        });
                    }
                    let document =
                        store.write_note(&self.context, scope, name, expected, content)?;
                    return Ok(
                        json!({"action":"write","scope":if matches!(p.scope,Some(WireScope::Personal)){"personal"}else{"project"},"name":name,"version":document.version,"content":document.content,"problems":related_problems(store,&self.context)}),
                    );
                }
                Some("delete") if p.content.is_none() => {
                    store.delete(&self.context, scope.clone(), name, expected)?;
                    let doc = store.read(&self.context, scope, name)?;
                    return Ok(
                        json!({"action":"delete","deleted":true,"name":name,"version":doc.version,"problems":related_problems(store,&self.context)}),
                    );
                }
                _ => return Err(MemoryError::InvalidDocument),
            }
        }
        let document = match request.method.as_str() {
            "memory.read" => {
                let doc = store.read(&self.context, scope.clone(), name)?;
                if doc.exists
                    && let Some(problem) =
                        crate::contract::problem(&scope, name, &doc.content, doc.version)
                {
                    return Err(if problem["code"] == "OverBudget" {
                        MemoryError::OverBudget
                    } else {
                        MemoryError::InvalidDocument
                    });
                }
                doc
            }
            "memory.read_raw" => {
                let doc = store.read(&self.context, scope, name)?;
                if self.context.actor != Actor::User {
                    crate::policy::check(Actor::User, None, Some(&doc.content))?;
                }
                doc
            }
            "memory.write" => store.write_note(
                &self.context,
                scope,
                name,
                p.expected.ok_or(MemoryError::InvalidDocument)?,
                p.content.as_deref().ok_or(MemoryError::InvalidDocument)?,
            )?,
            "memory.restore" => store.restore_note(
                &self.context,
                scope,
                name,
                p.expected.ok_or(MemoryError::InvalidDocument)?,
                p.version.ok_or(MemoryError::InvalidDocument)?,
            )?,
            "memory.delete" => {
                store.delete(
                    &self.context,
                    scope,
                    name,
                    p.expected.ok_or(MemoryError::InvalidDocument)?,
                )?;
                return Ok(json!({"deleted":true}));
            }
            "memory.export" => {
                let bytes = store.export(&self.context, scope, name)?;
                return Ok(
                    json!({"content":String::from_utf8(bytes).map_err(|_|MemoryError::Unavailable)?}),
                );
            }
            "memory.versions" => {
                let versions:Vec<Value>=store.versions(&self.context,scope,name)?.into_iter().map(|v|json!({"version":v.id,"revision":v.rev,"content":v.content,"timestamp":v.at})).collect();
                return Ok(json!({"versions":versions}));
            }
            _ => return Err(MemoryError::InvalidDocument),
        };
        Ok(
            json!({"content":document.content,"version":document.version,"exists":document.exists,"problems":related_problems(store,&self.context)}),
        )
    }
}
/// 读取关联问题；编辑成功后的扫描故障作为问题反馈，不能伪装成编辑失败或静默忽略。
/// Args: store: 当前存储；context: 固定项目身份。Returns: 当前问题或扫描故障。Raises: 无。
fn related_problems(store: &mut Store, context: &Context) -> Vec<Value> {
    match store.opening_snapshot(context) {
        Ok(opening) => opening.problems,
        Err(error) => {
            let problem = json!({"scope":"project","name":"","code":code(&error),"retryable":false,"issues":[{"rule":"ScanUnavailable","message":"关联记忆检查未完成，请查看日志并重试读取；本次编辑结果以成功响应为准。","suggestion":"重新读取记忆清单，检查服务日志。"}]});
            crate::diagnostics::event(
                "memory_related_scan_failed",
                json!({"operation_id":crate::diagnostics::operation_id(),"workspace_id":context.workspace_id,"code":code(&error)}),
                true,
            );
            vec![problem]
        }
    }
}
pub(crate) fn code(error: &MemoryError) -> &'static str {
    match error {
        MemoryError::Disabled => "Disabled",
        MemoryError::Conflict => "Conflict",
        MemoryError::Forbidden => "Forbidden",
        MemoryError::InvalidPath => "InvalidPath",
        MemoryError::OverBudget => "OverBudget",
        MemoryError::Unavailable => "Unavailable",
        MemoryError::InvalidDocument => "InvalidDocument",
        MemoryError::Busy => "Busy",
    }
}
fn error(id: Value, code: &str, details: Option<Value>) -> Value {
    json!({"id":id,"error":{"code":code,"details":details}})
}
/// 同卷临时文件同步后原子替换；失败时不发布内存状态。
/// Args: path: 专用设置文件；settings: 新状态。Returns: 空。Raises: Unavailable。
fn save_settings(path: &std::path::Path, settings: &Settings) -> Result<(), MemoryError> {
    use std::io::Write;
    let mut temporary = tempfile::Builder::new()
        .prefix(".settings-")
        .suffix(".tmp")
        .tempfile_in(path.parent().ok_or(MemoryError::Unavailable)?)
        .map_err(|_| MemoryError::Unavailable)?;
    let bytes = serde_json::to_vec(settings).map_err(|_| MemoryError::Unavailable)?;
    temporary
        .write_all(&bytes)
        .map_err(|_| MemoryError::Unavailable)?;
    temporary
        .as_file()
        .sync_all()
        .map_err(|_| MemoryError::Unavailable)?;
    replace_settings(temporary.path(), path)
}

#[cfg(windows)]
fn replace_settings(from: &std::path::Path, to: &std::path::Path) -> Result<(), MemoryError> {
    use std::os::windows::ffi::OsStrExt;
    use windows_sys::Win32::Storage::FileSystem::{
        MOVEFILE_REPLACE_EXISTING, MOVEFILE_WRITE_THROUGH, MoveFileExW,
    };
    let from: Vec<u16> = from.as_os_str().encode_wide().chain(Some(0)).collect();
    let to: Vec<u16> = to.as_os_str().encode_wide().chain(Some(0)).collect();
    if unsafe {
        MoveFileExW(
            from.as_ptr(),
            to.as_ptr(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH,
        )
    } == 0
    {
        Err(MemoryError::Unavailable)
    } else {
        Ok(())
    }
}
#[cfg(not(windows))]
fn replace_settings(from: &std::path::Path, to: &std::path::Path) -> Result<(), MemoryError> {
    std::fs::rename(from, to).map_err(|_| MemoryError::Unavailable)
}

/// 两种提交入口共用有界解析及 ID 契约。
/// Args: input: JSON。Returns: 校验请求。Raises: 格式、大小或 ID 类型不合法。
fn parse_request(input: &str) -> Result<Request, ()> {
    if input.len() > MAX_MESSAGE {
        return Err(());
    }
    let request: Request = serde_json::from_str(input).map_err(|_| ())?;
    if !(request.id.is_string() || request.id.is_u64() || request.id.is_i64()) {
        return Err(());
    }
    Ok(request)
}
impl Service {
    /// 获取服务级模型并发槽。
    /// Args: 无。Returns: 排他槽。Raises: 并发时返回 None。
    pub(crate) fn organizer_model_slot(&self) -> Option<std::sync::MutexGuard<'_, ()>> {
        self.organizer_model_gate.try_lock().ok()
    }
    /// 核对原始采集票据并持久去重，不接受协议来源字段。
    /// Args: context: 宿主项目；message: 来源；ticket: 原始票据。
    /// Returns: 是否首次采集。Raises: Disabled、Busy 或存储错误。
    pub(crate) fn organizer_seen(
        &self,
        context: &Context,
        message: &str,
        ticket: &CaptureTicket,
        payload: &str,
        received: u64,
    ) -> Result<bool, MemoryError> {
        let state = self.state.try_lock().map_err(|_| MemoryError::Busy)?;
        if !state.settings.enabled
            || ticket.generation != state.settings.generation
            || !Arc::ptr_eq(&ticket.service_identity, &self.identity)
        {
            return Err(MemoryError::Disabled);
        }
        if ticket.source_time_ms.is_some_and(|source| {
            source <= state.settings.last_enable_cutoff_ms || source > crate::runtime::now()
        }) {
            return Err(MemoryError::Disabled);
        }
        Scope::Project(context.workspace_id.clone()).resolve(context)?;
        state.store.mark_organizer_seen(
            &context.workspace_id,
            message,
            ticket.generation,
            payload,
            received,
        )
    }
    /// 从当前开关代数的持久来源重建私有票据。
    /// Args: 无。Returns: 授权待处理事件与票据。Raises: Busy、Unavailable。
    pub(crate) fn organizer_restore(&self) -> Result<Vec<RestoredOrganizerEvent>, MemoryError> {
        let mut state = self.state.try_lock().map_err(|_| MemoryError::Busy)?;
        if !state.settings.enabled {
            state.store.clear_organizer_pending(None)?;
            return Ok(Vec::new());
        }
        state.cancellations.retain(|c| c.strong_count() > 0);
        let generation = state.settings.generation;
        let pending = state.store.organizer_pending(generation)?;
        let mut result = Vec::new();
        for (workspace, message, payload, received) in pending {
            let cancellation = Arc::new(std::sync::atomic::AtomicBool::new(false));
            state.cancellations.push(Arc::downgrade(&cancellation));
            result.push((
                workspace,
                message,
                payload,
                received,
                CaptureTicket {
                    service_identity: self.identity.clone(),
                    generation,
                    cancellation,
                    source_time_ms: None,
                },
            ));
        }
        Ok(result)
    }
    /// 确认批次终态后清理原文；去重游标保留。
    /// Args: workspace: 已结束项目。Returns: 空。Raises: Busy 或存储错误。
    pub(crate) fn organizer_finish(
        &self,
        workspace: &str,
        messages: &[String],
    ) -> Result<(), MemoryError> {
        self.state
            .try_lock()
            .map_err(|_| MemoryError::Busy)?
            .store
            .finish_organizer_messages(workspace, messages)
    }
    /// 保存批次重试预算与截止时间。
    /// Args: workspace/messages: 来源；retries/due: 状态。Returns: 空。Raises: Busy 或存储错误。
    pub(crate) fn organizer_retry(
        &self,
        workspace: &str,
        messages: &[String],
        retries: usize,
        due: u64,
    ) -> Result<(), MemoryError> {
        self.state
            .try_lock()
            .map_err(|_| MemoryError::Busy)?
            .store
            .retry_organizer_messages(workspace, messages, retries, due)
    }
    /// 读取模型当前范围文档，不使用 User 身份绕过授权。
    /// Args: context: 项目绑定；ticket: 原输入票据。Returns: 文档快照。Raises: Disabled、Busy 或存储错误。
    pub(crate) fn organizer_context(
        &self,
        context: &Context,
        ticket: &CaptureTicket,
    ) -> Result<Vec<crate::model::ModelContext>, MemoryError> {
        let mut state = self.state.try_lock().map_err(|_| MemoryError::Busy)?;
        if !state.settings.enabled
            || ticket.generation != state.settings.generation
            || !Arc::ptr_eq(&ticket.service_identity, &self.identity)
        {
            return Err(MemoryError::Disabled);
        }
        state.store.organizer_context(context)
    }
    /// 在开关代数锁内提交整理器正文和可信来源。
    /// Args: context: 绑定项目；ticket: 原票据；candidate: 结构化候选；source: 可信消息 ID。
    /// Returns: 空值。Raises: 权限、版本、预算或存储错误。
    pub(crate) fn organizer_commit(
        &self,
        context: &Context,
        ticket: &CaptureTicket,
        candidate: &crate::model::Candidate,
        source: &str,
    ) -> Result<(), MemoryError> {
        let mut state = self.state.try_lock().map_err(|_| MemoryError::Busy)?;
        if ticket
            .cancellation
            .load(std::sync::atomic::Ordering::Acquire)
            || !state.settings.enabled
            || ticket.generation != state.settings.generation
            || !Arc::ptr_eq(&ticket.service_identity, &self.identity)
        {
            return Err(MemoryError::Disabled);
        }
        let crate::model::Candidate::Write {
            scope,
            name,
            content,
            expected_version,
            ..
        } = candidate;
        let context = Context {
            workspace_id: context.workspace_id.clone(),
            actor: Actor::Organizer,
        };
        crate::opening::description(name, content)?;
        if state.store.organizer_already_committed(
            &context,
            scope.clone(),
            name,
            content,
            source,
        )? {
            return Ok(());
        }
        state.store.organize_write(
            &context,
            scope.clone(),
            name,
            *expected_version,
            content,
            source,
            &ticket.cancellation,
        )?;
        Ok(())
    }
}

impl Service {
    /// 原子预留模型调用，阻止过期整理器快照重放。
    /// Args: workspace/messages: 来源；now: UTC 毫秒。Returns: 持久状态。Raises: Busy 或数据库错误。
    pub(crate) fn organizer_claim(
        &self,
        workspace: &str,
        messages: &[String],
        now: u64,
    ) -> Result<String, MemoryError> {
        self.state
            .try_lock()
            .map_err(|_| MemoryError::Busy)?
            .store
            .claim_organizer(workspace, messages, now)
    }
    /// 持久保存预算暂停候选。
    /// Args: workspace/messages: 来源；draft: 原候选正文。Returns: 空。Raises: Busy 或数据库错误。
    pub(crate) fn organizer_pause_budget(
        &self,
        workspace: &str,
        messages: &[String],
        draft: &str,
    ) -> Result<(), MemoryError> {
        self.state
            .try_lock()
            .map_err(|_| MemoryError::Busy)?
            .store
            .pause_organizer_budget(workspace, messages, draft)
    }
}
impl Service {
    /// 在模型槽内核对来源子集并保存中断原因。
    /// Args: workspace/messages: 快照。Returns: 有效来源。Raises: Busy 或存储错误。
    pub(crate) fn organizer_reconcile(
        &self,
        workspace: &str,
        messages: &[String],
    ) -> Result<Vec<String>, MemoryError> {
        self.state
            .try_lock()
            .map_err(|_| MemoryError::Busy)?
            .store
            .reconcile_organizer_sources(workspace, messages)
    }
    /// 查询持久中断提示。
    /// Args: 无。Returns: 是否存在未确认中断。Raises: Busy 或存储错误。
    pub(crate) fn organizer_interrupted(&self) -> Result<bool, MemoryError> {
        self.state
            .try_lock()
            .map_err(|_| MemoryError::Busy)?
            .store
            .organizer_interrupted()
    }
    /// 持久确认终态后清理原文。
    /// Args: workspace/messages: 终态来源。Returns: 空。Raises: Busy 或存储错误。
    pub(crate) fn organizer_terminal(
        &self,
        workspace: &str,
        messages: &[String],
    ) -> Result<(), MemoryError> {
        self.state
            .lock()
            .map_err(|_| MemoryError::Busy)?
            .store
            .mark_organizer_done(workspace, messages)
    }
}
fn repair_message(e: &MemoryError) -> &'static str {
    match e {
        MemoryError::Conflict => "版本冲突，请重新读取后合并修改。",
        MemoryError::InvalidDocument => {
            "请按 memory_contract 检查 frontmatter、description 和编辑参数。"
        }
        MemoryError::OverBudget => "请缩短文件或拆分主题。",
        MemoryError::Forbidden => "权限或遗忘规则拒绝，不得绕过限制。",
        _ => "操作未完成，请检查服务状态和日志。",
    }
}
impl Service {
    /// 同步扫描当前绑定项目及个人记忆，不启动模型或改写文件。
    /// Args: context: 可信宿主身份。Returns: 当前问题快照。Raises: Disabled、Busy 或存储错误。
    pub fn scan_memory(&self, context: &Context) -> Result<Value, MemoryError> {
        let mut state = self.state.try_lock().map_err(|_| MemoryError::Busy)?;
        if !state.settings.enabled {
            return Err(MemoryError::Disabled);
        }
        let snapshot = state.store.opening_snapshot(context);
        let current = match &snapshot {
            Ok(opening) => opening.problems.clone(),
            Err(error) => {
                vec![json!({"scope":"project","name":"","code":code(error),"retryable":false})]
            }
        };
        let previous = state
            .scan_problems
            .get(&context.workspace_id)
            .map(Vec::as_slice)
            .unwrap_or(&[]);
        let operation_id = crate::diagnostics::operation_id();
        for (event, mut problem) in crate::diagnostics::transitions(previous, &current) {
            if let Some(issue) = problem["issues"]
                .as_array()
                .and_then(|issues| issues.first())
                .cloned()
            {
                for key in ["rule", "line", "column", "measured", "limit"] {
                    if !issue[key].is_null() {
                        problem[key] = issue[key].clone();
                    }
                }
            }
            problem["operation_id"] = json!(operation_id);
            problem["workspace_id"] = json!(context.workspace_id);
            crate::diagnostics::event(event, problem, event == "memory_problem_detected");
        }
        // 与宿主最多256个绑定保持同量级，避免切换历史项目造成无界缓存。
        if state.scan_problems.len() >= 256
            && !state.scan_problems.contains_key(&context.workspace_id)
            && let Some(key) = state.scan_problems.keys().next().cloned()
        {
            state.scan_problems.remove(&key);
        }
        state
            .scan_problems
            .insert(context.workspace_id.clone(), current);
        snapshot.map(|opening| json!({"problems":opening.problems}))
    }
}

#[cfg(test)]
mod switch_tests {
    use super::*;
    #[test]
    fn disable_releases_failure_draft_only_after_persist() {
        let root = tempfile::tempdir().unwrap();
        let s = Service::new(root.path().into()).unwrap();
        let u = s.bind(Context {
            workspace_id: "a".into(),
            actor: Actor::User,
        });
        let request=json!({"id":1,"method":"memory.write","params":{"scope":"personal","name":"MEMORY.md","expected":0,"content":"字".repeat(10000)}}).to_string();
        let response = u.dispatch(&request);
        assert_eq!(response["error"]["code"], "OverBudget");
        assert!(
            s.state
                .lock()
                .unwrap()
                .store
                .budget_failure()
                .unwrap()
                .draft
                .is_some()
        );
        std::fs::create_dir(root.path().join("settings.json")).unwrap();
        assert_eq!(
            u.dispatch(r#"{"id":2,"method":"memory.set_enabled","params":{"enabled":false}}"#)["error"]
                ["code"],
            "Unavailable"
        );
        assert!(s.state.lock().unwrap().store.budget_failure().is_some());
        std::fs::remove_dir(root.path().join("settings.json")).unwrap();
        assert_eq!(
            u.dispatch(r#"{"id":3,"method":"memory.set_enabled","params":{"enabled":false}}"#)["result"]
                ["enabled"],
            false
        );
        assert!(s.state.lock().unwrap().store.budget_failure().is_none());
        assert!(
            response["error"]["details"]["draft"]
                .as_str()
                .unwrap()
                .len()
                > 10000
        );
    }

    #[test]
    fn review_create_bypasses_state_lock_and_foreground_waits_bounded() {
        let root = tempfile::tempdir().unwrap();
        let doc = root.path().join("design.md");
        std::fs::write(&doc, "# design").unwrap();
        let s = Arc::new(Service::new(root.path().into()).unwrap());

        // 模拟后台 scan_memory 持有 state 锁 80ms：review.create 免锁直达，memory.opening 有界等待后成功。
        let holder_service = s.clone();
        let holder = std::thread::spawn(move || {
            let _guard = holder_service.state.lock().unwrap();
            std::thread::sleep(std::time::Duration::from_millis(80));
        });
        std::thread::sleep(std::time::Duration::from_millis(15));

        let agent = s.bind(Context {
            workspace_id: "ws-1".into(),
            actor: Actor::Agent,
        });
        let review_req = json!({
            "id": 10,
            "method": "review.create",
            "params": { "doc_path": doc.to_string_lossy() }
        })
        .to_string();
        let started = std::time::Instant::now();
        let review_resp = agent.dispatch(&review_req);
        assert!(review_resp["result"]["requestId"].is_string());
        assert!(started.elapsed() < std::time::Duration::from_millis(60));

        let opening_resp = agent.dispatch(r#"{"id":11,"method":"memory.opening","params":{}}"#);
        assert!(opening_resp.get("error").is_none());
        holder.join().unwrap();
    }

    #[test]
    fn foreground_returns_busy_when_lock_exceeds_bound() {
        let root = tempfile::tempdir().unwrap();
        let s = Arc::new(Service::new(root.path().into()).unwrap());
        let _guard = s.state.lock().unwrap();
        let agent = s.bind(Context {
            workspace_id: "ws-2".into(),
            actor: Actor::Agent,
        });
        let resp = agent.dispatch(r#"{"id":12,"method":"memory.opening","params":{}}"#);
        assert_eq!(resp["error"]["code"], "Busy");
    }
}

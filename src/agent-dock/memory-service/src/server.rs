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
const MAX_MESSAGE: usize = 1024 * 1024;
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Settings {
    enabled: bool,
    generation: u64,
}
struct State {
    store: Store,
    settings: Settings,
}
pub struct Service {
    identity: Arc<()>,
    state: Mutex<State>,
    settings_path: PathBuf,
}
pub struct Connection<'a> {
    service: &'a Service,
    context: Context,
}
/// 不可从 JSON 或调用者字段构造；代数仅由可信宿主捕获。
pub struct CaptureTicket {
    service_identity: Arc<()>,
    generation: u64,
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
}
#[derive(Deserialize)]
#[serde(rename_all = "lowercase")]
enum WireScope {
    Personal,
    Project,
}
impl Service {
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
            },
            Err(_) => return Err(MemoryError::Unavailable),
        };
        Ok(Self {
            identity: Arc::new(()),
            state: Mutex::new(State { store, settings }),
            settings_path,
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
        let state = self.state.try_lock().map_err(|_| MemoryError::Busy)?;
        if !state.settings.enabled {
            return Err(MemoryError::Disabled);
        }
        Ok(CaptureTicket {
            service_identity: self.identity.clone(),
            generation: state.settings.generation,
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
                "memory.write" | "memory.delete" | "memory.restore" | "memory.set_enabled"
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

    fn execute(&self, request: Request, ticket: Option<&CaptureTicket>) -> Value {
        let mut state = match self.service.state.try_lock() {
            Ok(s) => s,
            Err(TryLockError::WouldBlock) => return error(request.id, "Busy", None),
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
        let result = self.route(&mut state, &request);
        match result {
            Ok(value) => json!({"id":request.id,"result":value}),
            Err(e) => {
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
            };
            save_settings(&self.service.settings_path, &settings)?;
            state.settings = settings;
            if !enabled {
                state.store.clear_budget_failure();
            }
            return Ok(json!({"enabled":enabled,"generation":generation}));
        }
        if matches!(request.method.as_str(), "memory.opening" | "memory.list") {
            let opening = opening::build_opening(&mut state.store, &self.context)?;
            let notes:Vec<Value>=opening.notes.into_iter().map(|n|json!({"scope":match n.scope{Scope::Personal=>"personal",Scope::Project(_)=>"project"},"name":n.name,"description":n.description})).collect();
            return Ok(if request.method == "memory.list" {
                json!({"notes":notes})
            } else {
                json!({"personal_summary":opening.personal_summary,"project_summary":opening.project_summary,"notes":notes})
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
        let document = match request.method.as_str() {
            "memory.read" => store.read(&self.context, scope, name)?,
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
        Ok(json!({"content":document.content,"version":document.version}))
    }
}
fn code(error: &MemoryError) -> &'static str {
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
}

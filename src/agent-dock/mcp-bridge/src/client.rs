use crate::{Backend, MAX, parse};
use serde_json::{Value, json};
use std::time::Duration;
#[cfg(windows)]
#[path = "windows.rs"]
mod windows;
pub struct Client {
    name: String,
    #[cfg(not(windows))]
    pid: u32,
    #[cfg(windows)]
    host: Option<windows::Host>,
    next: u64,
    bot_history_only: bool,
    source_session_id: Option<String>,
}
impl Client {
    pub fn new(name: String, pid: u32) -> Self {
        Self {
            name,
            #[cfg(not(windows))]
            pid,
            #[cfg(windows)]
            host: windows::Host::open(pid)
                .inspect_err(|error| windows::report("open_host", error))
                .ok(),
            next: 0,
            bot_history_only: false,
            source_session_id: None,
        }
    }

    pub fn with_source_session_id(mut self, sid: Option<String>) -> Self {
        self.source_session_id = sid
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty());
        self
    }

    /// 创建 Bot 历史专用桥接客户端。
    /// Args: name 为本机代理管道名，pid 为宿主进程 ID。
    /// Returns: 只暴露 Bot 历史查询的客户端。
    /// Raises: 无，宿主不可用由首次调用报告。
    pub fn for_bot_history(name: String, pid: u32) -> Self {
        Self {
            bot_history_only: true,
            ..Self::new(name, pid)
        }
    }

    /// 调用已绑定会话管道，不重试任何请求。
    /// Args: method 和 params 为白名单内层调用，timeout 为传输期限。
    /// Returns: 相关响应。
    /// Raises: 固定不可用错误。
    fn exchange(
        &mut self,
        method: &str,
        params: Value,
        timeout: Duration,
    ) -> Result<Value, &'static str> {
        self.next = self.next.checked_add(1).ok_or("Unavailable")?;
        let id = self.next;
        let request =
            json!({"id":id,"method":"memory","request":{"id":id,"method":method,"params":params}});
        let mut bytes = serde_json::to_vec(&request).map_err(|_| "Unavailable")?;
        if bytes.len() > MAX {
            return Err("InvalidParams");
        }
        bytes.push(b'\n');
        #[cfg(windows)]
        let response = windows::exchange(
            &self.name,
            self.host.as_ref().ok_or("Unavailable")?,
            &bytes,
            timeout,
        )
        .map_err(|_| "Unavailable")?;
        #[cfg(not(windows))]
        let response: Vec<u8> = {
            let _ = (&self.name, self.pid, bytes, timeout);
            return Err("Unavailable");
        };
        let value = parse(&response).map_err(|_| "Unavailable")?;
        if value["id"] != id || value.get("result").is_some() == value.get("error").is_some() {
            return Err("Unavailable");
        }
        Ok(value)
    }
}

impl Backend for Client {
    fn bot_handoff(&self) -> bool {
        !self.bot_history_only && self.name.ends_with("-bot")
    }

    fn bot_history_only(&self) -> bool {
        self.bot_history_only
    }
    fn source_session_id(&self) -> Option<&str> {
        self.source_session_id.as_deref()
    }
    fn call(&mut self, method: &str, params: Value) -> Result<Value, &'static str> {
        self.exchange(method, params, Duration::from_secs(10))
    }

    /// 在初始化时通过绑定宿主限时读取记忆规范。
    /// Args: 无。Returns: 规范响应，传输失败时返回空值。Raises: 无。
    fn initialize_contract(&mut self) -> Option<Value> {
        if self.bot_history_only {
            return None;
        }
        self.exchange("memory.contract", json!({}), Duration::from_secs(1))
            .ok()
    }
}

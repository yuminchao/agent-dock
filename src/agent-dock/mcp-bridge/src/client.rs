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
        }
    }

    /// 调用已绑定会话管道，不重试任何请求。
    /// Args: method/params 为白名单内层调用，timeout 为传输期限。Returns: 相关响应。Raises: 固定不可用错误。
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
    fn call(&mut self, method: &str, params: Value) -> Result<Value, &'static str> {
        self.exchange(method, params, Duration::from_secs(10))
    }

    /// 在初始化时通过绑定宿主限时读取记忆规范。
    /// Args: 无。Returns: 规范响应，传输失败时返回空值。Raises: 无。
    fn initialize_contract(&mut self) -> Option<Value> {
        self.exchange("memory.contract", json!({}), Duration::from_secs(1))
            .ok()
    }
}

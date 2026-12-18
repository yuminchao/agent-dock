use crate::{Backend, MAX, parse};
use serde_json::{Value, json};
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
}
impl Backend for Client {
    /// 调用已绑定会话管道，不重试任何请求。
    /// Args: method/params: 白名单内层调用。Returns: 相关响应。Raises: 固定不可用错误。
    fn call(&mut self, method: &str, params: Value) -> Result<Value, &'static str> {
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
        let response =
            windows::exchange(&self.name, self.host.as_ref().ok_or("Unavailable")?, &bytes)
                .map_err(|_| "Unavailable")?;
        #[cfg(not(windows))]
        let response: Vec<u8> = {
            let _ = (&self.name, self.pid, bytes);
            return Err("Unavailable");
        };
        let value = parse(&response).map_err(|_| "Unavailable")?;
        if value["id"] != id || value.get("result").is_some() == value.get("error").is_some() {
            return Err("Unavailable");
        }
        Ok(value)
    }
}

//! 仅已认证父宿主可使用的管理信封；模型只接收内层 Memory RPC。
use crate::{
    scope::{Actor, Context},
    server::{CaptureTicket, Service},
};
use serde::Deserialize;
use serde_json::{Value, json};
use std::collections::HashMap;
const LIMIT: usize = 256;
#[derive(Deserialize)]
#[serde(tag = "method", deny_unknown_fields)]
enum Envelope {
    #[serde(rename = "host.bind")]
    Bind {
        connection_id: String,
        workspace_id: String,
        actor: WireActor,
    },
    #[serde(rename = "host.dispatch")]
    Dispatch {
        channel: String,
        #[serde(rename = "request")]
        _request: serde::de::IgnoredAny,
    },
    #[serde(rename = "host.capture")]
    Capture { channel: String },
    #[serde(rename = "host.dispatch_captured")]
    Captured {
        channel: String,
        ticket: String,
        #[serde(rename = "request")]
        _request: serde::de::IgnoredAny,
    },
    #[serde(rename = "host.ingest_verified")]
    Ingest {
        channel: String,
        event: crate::organizer::VerifiedTranscriptEvent,
    },
    #[serde(rename = "host.organizer.status")]
    Status { channel: String },
    #[serde(rename = "host.model.settings.get")]
    ModelGet { channel: String },
    #[serde(rename = "host.model.settings.configure")]
    ModelConfigure {
        channel: String,
        endpoint: String,
        model: String,
        key: Option<String>,
        explicit_ack: bool,
    },
    #[serde(rename = "host.release")]
    Release { channel: String },
}
#[derive(Deserialize)]
enum WireActor {
    User,
    Agent,
    Organizer,
}
struct Binding {
    context: Context,
    connection_id: String,
}
pub struct Host {
    service: std::sync::Arc<Service>,
    runtime: crate::runtime::Runtime,
    channels: HashMap<String, Binding>,
    tickets: HashMap<String, (String, CaptureTicket)>,
    next: u64,
}
fn error(code: &str) -> Value {
    json!({"id":null,"error":{"code":code,"details":null}})
}
impl Host {
    pub fn new(service: Service) -> Self {
        let service = std::sync::Arc::new(service);
        let runtime = crate::runtime::Runtime::new(service.clone());
        Self {
            service,
            runtime,
            channels: HashMap::new(),
            tickets: HashMap::new(),
            next: 0,
        }
    }
    fn id(&mut self) -> String {
        self.next += 1;
        format!("binding-{}", self.next)
    }
    /// 在经过操作系统认证的父宿主通道内建立不可重绑定身份的逻辑连接。
    /// Args: bytes: 管理信封。Returns: 纯 JSON 响应。Raises: 错误编码在响应中。
    pub fn dispatch(&mut self, bytes: &[u8]) -> Value {
        #[derive(Deserialize)]
        struct RawRequest {
            request: Option<Box<serde_json::value::RawValue>>,
        }
        let raw_request = match serde_json::from_slice::<RawRequest>(bytes) {
            Ok(v) => v.request,
            Err(_) => return error("InvalidRequest"),
        };
        let envelope = match serde_json::from_slice::<Envelope>(bytes) {
            Ok(v) if bytes.len() <= 1_048_576 => v,
            _ => return error("InvalidRequest"),
        };
        if matches!(
            &envelope,
            Envelope::Dispatch { .. } | Envelope::Captured { .. }
        ) && raw_request.is_none()
        {
            return error("InvalidRequest");
        }
        match envelope {
            Envelope::Bind {
                connection_id,
                workspace_id,
                actor,
            } => {
                if self.channels.len() >= LIMIT
                    || connection_id.is_empty()
                    || connection_id.len() > 128
                    || self
                        .channels
                        .values()
                        .any(|b| b.connection_id == connection_id)
                {
                    return error("InvalidRequest");
                }
                if workspace_id.is_empty()
                    || workspace_id.len() > 128
                    || !workspace_id
                        .bytes()
                        .all(|b| b.is_ascii_alphanumeric() || b"{}-_".contains(&b))
                {
                    return error("InvalidPath");
                }
                let context = Context {
                    workspace_id,
                    actor: match actor {
                        WireActor::User => Actor::User,
                        WireActor::Agent => Actor::Agent,
                        WireActor::Organizer => Actor::Organizer,
                    },
                };
                let channel = self.id();
                self.channels.insert(
                    channel.clone(),
                    Binding {
                        context,
                        connection_id,
                    },
                );
                json!({"channel":channel})
            }
            Envelope::Ingest { channel, event } => match self.channels.get(&channel) {
                Some(b) if b.context.actor == Actor::Organizer => {
                    self.runtime.ingest(&b.context, event)
                }
                _ => error("Forbidden"),
            },
            Envelope::Status { channel } => match self.channels.get(&channel) {
                Some(b) if b.context.actor == Actor::User => self.runtime.status(),
                Some(b) => self
                    .service
                    .bind(b.context.clone())
                    .dispatch(r#"{"id":1,"method":"memory.status","params":{}}"#),
                _ => error("Forbidden"),
            },
            Envelope::ModelGet { channel } => match self.channels.get(&channel) {
                Some(b) if b.context.actor == Actor::User => self.runtime.settings(),
                _ => error("Forbidden"),
            },
            Envelope::ModelConfigure {
                channel,
                endpoint,
                model,
                key,
                explicit_ack,
            } => match self.channels.get(&channel) {
                Some(b) if b.context.actor == Actor::User => {
                    self.runtime.configure(endpoint, model, key, explicit_ack)
                }
                _ => error("Forbidden"),
            },
            Envelope::Release { channel } => {
                self.channels.remove(&channel);
                self.tickets.retain(|_, (owner, _)| owner != &channel);
                json!({"released":true})
            }
            Envelope::Dispatch {
                channel,
                _request: _,
            } => match self.channels.get(&channel) {
                Some(b) => self
                    .service
                    .bind(b.context.clone())
                    .dispatch(raw_request.as_ref().unwrap().get()),
                None => error("Forbidden"),
            },
            Envelope::Capture { channel } => {
                if self
                    .channels
                    .get(&channel)
                    .is_none_or(|b| b.context.actor != Actor::Organizer)
                {
                    return error("Forbidden");
                }
                if self.tickets.len() >= LIMIT {
                    return error("Busy");
                }
                match self.service.capture() {
                    Ok(ticket) => {
                        let id = self.id();
                        self.tickets.insert(id.clone(), (channel, ticket));
                        json!({"ticket":id})
                    }
                    Err(crate::protocol::MemoryError::Disabled) => error("Disabled"),
                    Err(_) => error("Busy"),
                }
            }
            Envelope::Captured {
                channel,
                ticket,
                _request: _,
            } => {
                let Some((owner, _)) = self.tickets.get(&ticket) else {
                    return error("Forbidden");
                };
                if owner != &channel {
                    return error("Forbidden");
                }
                let (_, ticket) = self.tickets.remove(&ticket).unwrap();
                match self.channels.get(&channel) {
                    Some(b) => self
                        .service
                        .bind(b.context.clone())
                        .dispatch_captured(raw_request.as_ref().unwrap().get(), &ticket),
                    None => error("Forbidden"),
                }
            }
        }
    }
}

#[cfg(windows)]
impl agent_dock_local_transport::Handler for Host {
    fn dispatch_bytes(&mut self, request: &[u8]) -> Value {
        self.dispatch(request)
    }
    fn result_too_large(&self, response: &Value) -> Value {
        json!({"id":agent_dock_local_transport::bounded_id(&response["id"]),"error":{"code":"ResultTooLarge","details":null}})
    }
    fn cancellation(&self) -> Box<dyn FnOnce() + Send> {
        let interrupt = self.service.interrupt_handle();
        Box::new(move || {
            if let Some(handle) = interrupt {
                handle.interrupt();
            }
        })
    }
}

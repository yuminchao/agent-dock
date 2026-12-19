//! 仅已认证父宿主可使用的管理信封；模型只接收内层 Memory RPC。
use crate::{
    scope::{Actor, Context},
    server::{CaptureTicket, Service},
};
use serde::Deserialize;
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::collections::HashMap;
const LIMIT: usize = 256;
#[derive(Deserialize)]
#[serde(tag = "method", deny_unknown_fields)]
enum Envelope {
    #[serde(rename = "memory.notice.prepare")]
    NoticePrepare {
        channel: String,
        user: String,
        agent: String,
        native_session: String,
        turn: String,
        #[serde(default)]
        force_snapshot: bool,
    },
    #[serde(rename = "memory.notice.ack")]
    NoticeAck {
        channel: String,
        user: String,
        agent: String,
        native_session: String,
        turn: String,
        batch_id: String,
        upper: Value,
    },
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
    #[serde(rename = "host.ingest_verified_captured")]
    IngestCaptured {
        channel: String,
        ticket: String,
        source_time_ms: u64,
        event: crate::organizer::VerifiedTranscriptEvent,
    },
    #[serde(rename = "host.ingest_verified_batch_captured")]
    IngestBatchCaptured {
        channel: String,
        ticket: String,
        events: Vec<CapturedEvent>,
    },
    #[serde(rename = "host.organizer.status")]
    Status { channel: String },
    #[serde(rename = "host.source_receipts")]
    SourceReceipts {
        channel: String,
        events: Vec<crate::organizer::VerifiedTranscriptEvent>,
    },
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
    #[serde(rename = "host.release_capture")]
    ReleaseCapture { channel: String, ticket: String },
    #[serde(rename = "host.release")]
    Release { channel: String },
}
#[derive(Deserialize)]
enum WireActor {
    User,
    Agent,
    Organizer,
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct CapturedEvent {
    event: crate::organizer::VerifiedTranscriptEvent,
    source_time_ms: u64,
}
struct Binding {
    context: Context,
    connection_id: String,
}
pub struct Host {
    service: std::sync::Arc<Service>,
    runtime: crate::runtime::Runtime,
    channels: HashMap<String, Binding>,
    notices: crate::notice::Notices,
    tickets: HashMap<String, (String, CaptureTicket)>,
    retry_fingerprints: HashMap<String, [u8; 32]>,
    next: u64,
    instance: String,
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
            notices: crate::notice::Notices::default(),
            tickets: HashMap::new(),
            retry_fingerprints: HashMap::new(),
            next: 0,
            instance: {
                static NEXT: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
                format!(
                    "{}-{}-{}",
                    std::process::id(),
                    std::time::SystemTime::now()
                        .duration_since(std::time::UNIX_EPOCH)
                        .unwrap_or_default()
                        .as_nanos(),
                    NEXT.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
                )
            },
        }
    }
    fn id(&mut self) -> String {
        self.next += 1;
        format!("binding-{}-{}", self.instance, self.next)
    }
    /// 校验原票据并冻结 Busy 批次，重试保持原代数及原始请求。
    /// Args: channel/ticket: 宿主身份；events: 原始批次；bytes: 不可变信封；single: 单条响应。
    /// Returns: 逐条采集结果。Raises: 以错误码返回；Busy 仅允许相同字节重试。
    fn ingest_batch(
        &mut self,
        channel: String,
        id: String,
        events: Vec<CapturedEvent>,
        bytes: &[u8],
        single: bool,
    ) -> Value {
        let fingerprint: [u8; 32] = Sha256::digest(bytes).into();
        if self
            .retry_fingerprints
            .get(&id)
            .is_some_and(|old| old != &fingerprint)
            || self
                .tickets
                .get(&id)
                .is_none_or(|(owner, _)| owner != &channel)
        {
            return error("Forbidden");
        }
        let (_, ticket) = self.tickets.remove(&id).unwrap();
        self.retry_fingerprints.remove(&id);
        if events.is_empty() || events.len() > LIMIT {
            return error("InvalidRequest");
        }
        let Some(binding) = self
            .channels
            .get(&channel)
            .filter(|b| b.context.actor == Actor::Organizer)
        else {
            return error("Forbidden");
        };
        let results: Vec<Value> = events
            .into_iter()
            .map(|item| {
                self.runtime.ingest_captured(
                    &binding.context,
                    item.event,
                    ticket.clone(),
                    item.source_time_ms,
                )
            })
            .collect();
        if results.iter().any(|r| r["error"]["code"] == "Busy") {
            self.retry_fingerprints.insert(id.clone(), fingerprint);
            self.tickets.insert(id, (channel, ticket));
        }
        if single {
            results.into_iter().next().unwrap()
        } else {
            json!({"results":results})
        }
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
            Envelope::NoticePrepare {
                channel,
                user,
                agent,
                native_session,
                turn,
                force_snapshot,
            } => {
                let Some(binding) = self
                    .channels
                    .get(&channel)
                    .filter(|b| b.context.actor != Actor::Organizer)
                else {
                    return error("Forbidden");
                };
                let turn = crate::notice::Turn {
                    user,
                    agent,
                    native_session,
                    turn,
                };
                match self.service.with_notice(|store, generation, root| {
                    self.notices.prepare(
                        store,
                        &channel,
                        &binding.context,
                        turn,
                        generation,
                        force_snapshot,
                        root,
                    )
                }) {
                    Ok(result) => json!({"result":result}),
                    Err(e) => error(crate::server::code(&e)),
                }
            }
            Envelope::NoticeAck {
                channel,
                user,
                agent,
                native_session,
                turn,
                batch_id,
                upper,
            } => {
                let Some(binding) = self
                    .channels
                    .get(&channel)
                    .filter(|b| b.context.actor != Actor::Organizer)
                else {
                    return error("Forbidden");
                };
                let turn = crate::notice::Turn {
                    user,
                    agent,
                    native_session,
                    turn,
                };
                match self.service.with_notice(|store, generation, _| {
                    self.notices.ack(
                        store,
                        &channel,
                        &binding.context,
                        turn,
                        generation,
                        &batch_id,
                        &upper,
                    )
                }) {
                    Ok(()) => json!({"result":{"acknowledged":true}}),
                    Err(e) => error(crate::server::code(&e)),
                }
            }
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
                if context.actor != Actor::Organizer {
                    self.runtime.register(&context);
                }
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
            Envelope::Ingest { channel, event } => {
                let _ = (channel, event);
                error("Forbidden")
            }
            Envelope::IngestCaptured {
                channel,
                ticket,
                source_time_ms,
                event,
            } => self.ingest_batch(
                channel,
                ticket,
                vec![CapturedEvent {
                    event,
                    source_time_ms,
                }],
                bytes,
                true,
            ),
            Envelope::IngestBatchCaptured {
                channel,
                ticket,
                events,
            } => self.ingest_batch(channel, ticket, events, bytes, false),
            Envelope::SourceReceipts { channel, events } => {
                let Some(binding) = self
                    .channels
                    .get(&channel)
                    .filter(|b| b.context.actor == Actor::Organizer)
                else {
                    return error("Forbidden");
                };
                if events.is_empty() || events.len() > LIMIT {
                    return error("InvalidRequest");
                }
                let mut results = Vec::with_capacity(events.len());
                for event in events {
                    let status = if event.role != crate::organizer::TranscriptRole::User
                        || event.quoted_or_pasted
                        || event.message_id.is_empty()
                    {
                        "Excluded"
                    } else {
                        match self
                            .service
                            .organizer_source_admitted(&binding.context, &event.message_id)
                        {
                            Ok(true) => "KnownAdmitted",
                            Ok(false) => "Unknown",
                            Err(crate::protocol::MemoryError::Busy) => return error("Busy"),
                            Err(_) => return error("Unavailable"),
                        }
                    };
                    results.push(json!({"message_id":event.message_id,"status":status}));
                }
                json!({"results":results})
            }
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
            Envelope::ReleaseCapture { channel, ticket } => {
                if self
                    .channels
                    .get(&channel)
                    .is_none_or(|b| b.context.actor != Actor::Organizer)
                    || self
                        .tickets
                        .get(&ticket)
                        .is_none_or(|(owner, _)| owner != &channel)
                {
                    return error("Forbidden");
                }
                self.tickets.remove(&ticket);
                self.retry_fingerprints.remove(&ticket);
                json!({"released":true})
            }
            Envelope::Release { channel } => {
                self.notices.release(&channel);
                if let Some(binding) = self.channels.remove(&channel)
                    && binding.context.actor != Actor::Organizer
                {
                    self.runtime.unregister(&binding.context);
                }
                self.tickets.retain(|_, (owner, _)| owner != &channel);
                self.retry_fingerprints
                    .retain(|id, _| self.tickets.contains_key(id));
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
                if self.retry_fingerprints.contains_key(&ticket) {
                    return error("Forbidden");
                }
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

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn default_bot_workspace_binds_without_relaxing_scope_validation() {
        let root = tempfile::tempdir().unwrap();
        let mut host = Host::new(Service::new(root.path().into()).unwrap());
        for workspace in ["bot:default", "agent-dock-bot-default"] {
            let reply = host.dispatch(
                json!({"method":"host.bind","connection_id":"bot","workspace_id":workspace,"actor":"Agent"})
                    .to_string().as_bytes(),
            );
            assert_eq!(reply["channel"].is_string(), workspace == "agent-dock-bot-default");
        }
    }

    #[test]
    fn legacy_ingest_is_rejected_without_persisting_candidates() {
        let root = tempfile::tempdir().unwrap();
        let mut host = Host::new(Service::new(root.path().into()).unwrap());
        let channel = host.dispatch(
            br#"{"method":"host.bind","connection_id":"o","workspace_id":"w","actor":"Organizer"}"#,
        )["channel"]
            .clone();
        let ticket = host.dispatch(
            json!({"method":"host.capture","channel":channel})
                .to_string()
                .as_bytes(),
        )["ticket"]
            .clone();
        let response = host.dispatch(json!({"method":"host.ingest_verified_captured","channel":channel,"ticket":ticket,"source_time_ms":crate::runtime::now(),"event":{"message_id":"old","role":"User","text":"fact","quoted_or_pasted":false,"verified_personal_preference":false}}).to_string().as_bytes());
        assert_eq!(response["accepted"], false);
        assert_eq!(response["reason"], "agent_managed");
        assert!(host.service.organizer_restore().unwrap().is_empty());
    }
}

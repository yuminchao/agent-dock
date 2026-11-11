//! 服务录制状态；生产传输与宿主授权尚未接入。
use serde::{Deserialize, Serialize};
use std::{
    path::{Path, PathBuf},
    sync::{Arc, Mutex},
};

#[derive(Clone, Copy, Serialize, Deserialize)]
struct Recording {
    enabled: bool,
    generation: u64,
    #[serde(default)]
    last_enable_cutoff_ms: i64,
}

/// 独立持久化录制状态。所有更改先落盘，成功后才对调用者可见。
pub struct Service {
    path: PathBuf,
    recording: Mutex<Recording>,
    identity: Arc<()>,
}
/// 应用内排队版本票据；不是 IPC 安全凭据，字段不可由调用方构造。
#[derive(Clone)]
pub struct CaptureTicket {
    event: crate::HistoryEvent,
    history_generation: u64,
    session_generation: i64,
    service_identity: Arc<()>,
    check_source_time: bool,
}
impl CaptureTicket {
    /// 冻结现有接入世代，替换为同一作用域内的原生消息，不重新取得权限。
    /// Args: event: 当前 batch 的消息。Returns: 原世代票据。Raises: 身份不匹配。
    pub fn bind_event(&self, event: crate::HistoryEvent) -> Result<Self, ServiceError> {
        let original = &self.event;
        if event.workspace_id != original.workspace_id
            || event.client_id != original.client_id
            || event.session_id != original.session_id
            || event.pane_id != original.pane_id
            || event.native_session_id != original.native_session_id
        {
            return Err(ServiceError::History(crate::HistoryError::IdentityMismatch));
        }
        Ok(Self {
            event,
            check_source_time: true,
            ..self.clone()
        })
    }
}
/// 服务错误区分存储、设置、禁用与锁损坏。
#[derive(Debug)]
pub enum ServiceError {
    Io(std::io::Error),
    History(crate::HistoryError),
    Disabled,
    LockPoisoned,
}
impl std::fmt::Display for ServiceError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{self:?}")
    }
}
impl std::error::Error for ServiceError {}
impl Service {
    /// 在录制锁内捕获事件版本。每个历史库只允许一个 Service 实例协调所有写入。
    /// Args:
    ///     history: 同一实例协调的历史库；event: 待排队事件。
    /// Returns:
    ///     只能交还本实例的不透明票据。
    /// Raises:
    ///     ServiceError: 禁用、锁损坏或读取会话失败。
    pub fn capture(
        &self,
        history: &crate::History,
        event: crate::HistoryEvent,
    ) -> Result<CaptureTicket, ServiceError> {
        let state = self
            .recording
            .lock()
            .map_err(|_| ServiceError::LockPoisoned)?;
        if !state.enabled {
            return Err(ServiceError::Disabled);
        }
        let session_generation = history
            .capture_generation(&event.session_id)
            .map_err(ServiceError::History)?;
        Ok(CaptureTicket {
            event,
            history_generation: state.generation,
            session_generation,
            service_identity: self.identity.clone(),
            check_source_time: false,
        })
    }
    /// 持录制锁直到存储事务结束，使关闭和提交严格串行。
    /// Args:
    ///     history: 捕获时的历史库；ticket: 本实例生成的票据。
    /// Returns:
    ///     当前代数的入库结果；旧录制代数返回 Stale。
    /// Raises:
    ///     ServiceError: 禁用、锁损坏或存储失败。
    pub fn commit(
        &self,
        history: &mut crate::History,
        ticket: CaptureTicket,
    ) -> Result<crate::IngestResult, ServiceError> {
        let state = self
            .recording
            .lock()
            .map_err(|_| ServiceError::LockPoisoned)?;
        if !state.enabled {
            return Err(ServiceError::Disabled);
        }
        if !Arc::ptr_eq(&self.identity, &ticket.service_identity)
            || state.generation != ticket.history_generation
        {
            return Ok(crate::IngestResult::Stale);
        }
        if ticket.check_source_time
            && (ticket.event.occurred_at_ms <= state.last_enable_cutoff_ms
                || ticket.event.occurred_at_ms > now_ms())
        {
            return Ok(crate::IngestResult::Stale);
        }
        let result = history
            .ingest_captured(&ticket.event, ticket.session_generation)
            .map_err(ServiceError::History);
        drop(state);
        result
    }
    /// 在同一录制锁内删除会话历史并推进会话代数。
    /// Args:
    ///     history: 同一实例协调的历史库；session_id: 待删除会话。
    /// Returns:
    ///     删除成功。
    /// Raises:
    ///     ServiceError: 锁损坏或存储失败。
    pub fn delete_history(
        &self,
        history: &mut crate::History,
        session_id: &str,
    ) -> Result<(), ServiceError> {
        let state = self
            .recording
            .lock()
            .map_err(|_| ServiceError::LockPoisoned)?;
        let result = history
            .delete_session_history(session_id)
            .map_err(ServiceError::History);
        drop(state);
        result
    }
    /// 打开独立设置；缺失时默认开启，损坏时拒绝打开。
    /// Args:
    ///     directory: 已存在的服务数据目录。
    /// Returns:
    ///     服务状态句柄。
    /// Raises:
    ///     io::Error: 设置无法读取或格式损坏。
    pub fn open(directory: &Path) -> std::io::Result<Self> {
        let path = directory.join("history-settings.json");
        let recording = match std::fs::read(&path) {
            Ok(bytes) => serde_json::from_slice(&bytes).map_err(std::io::Error::other)?,
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => Recording {
                enabled: true,
                generation: 0,
                last_enable_cutoff_ms: 0,
            },
            Err(error) => return Err(error),
        };
        Ok(Self {
            path,
            recording: Mutex::new(recording),
            identity: Arc::new(()),
        })
    }
    /// 返回当前录制开关与代数。
    /// Returns:
    ///     enabled 与 generation。
    /// Raises:
    ///     io::Error: 状态锁损坏。
    pub fn status(&self) -> std::io::Result<(bool, u64)> {
        let state = self
            .recording
            .lock()
            .map_err(|_| std::io::Error::other("录制状态不可用"))?;
        Ok((state.enabled, state.generation))
    }
    /// 持久化新的录制开关；重复设置不递增代数。
    /// Args:
    ///     enabled: 期望开关。
    /// Returns:
    ///     成功时新状态已写入文件。
    /// Raises:
    ///     io::Error: 设置写入失败、锁损坏或代数溢出。
    pub fn set_recording(&self, enabled: bool) -> std::io::Result<()> {
        let mut state = self
            .recording
            .lock()
            .map_err(|_| std::io::Error::other("录制状态不可用"))?;
        if state.enabled == enabled {
            return Ok(());
        }
        let next = Recording {
            enabled,
            generation: state
                .generation
                .checked_add(1)
                .ok_or_else(|| std::io::Error::other("录制代数耗尽"))?,
            last_enable_cutoff_ms: if enabled {
                state.last_enable_cutoff_ms.max(now_ms())
            } else {
                state.last_enable_cutoff_ms
            },
        };

        let bytes = serde_json::to_vec(&next).map_err(std::io::Error::other)?;
        persist_atomic(&self.path, &bytes)?;
        *state = next;
        Ok(())
    }
}

fn now_ms() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|time| i64::try_from(time.as_millis()).unwrap_or(i64::MAX))
        .unwrap_or(0)
}

/// 写入同目录临时文件并原子替换设置。
/// Args:
///     path: 目标设置文件；bytes: 完整的新设置。
/// Returns:
///     替换成功后返回。
/// Raises:
///     io::Error: 写入、同步或原子替换失败。
fn persist_atomic(path: &Path, bytes: &[u8]) -> std::io::Result<()> {
    use std::io::Write;
    let mut temporary = tempfile::NamedTempFile::new_in(
        path.parent()
            .ok_or_else(|| std::io::Error::other("缺少设置目录"))?,
    )?;
    temporary.write_all(bytes)?;
    temporary.as_file().sync_all()?;
    temporary.persist(path).map_err(|error| error.error)?;
    Ok(())
}

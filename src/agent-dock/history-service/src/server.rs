//! 服务录制状态；生产传输与宿主授权尚未接入。
use serde::{Deserialize, Serialize};
use std::{
    path::{Path, PathBuf},
    sync::Mutex,
};

#[derive(Clone, Copy, Serialize, Deserialize)]
struct Recording {
    enabled: bool,
    generation: u64,
}

/// 独立持久化录制状态。所有更改先落盘，成功后才对调用者可见。
pub struct Service {
    path: PathBuf,
    recording: Mutex<Recording>,
}
impl Service {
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
            },
            Err(error) => return Err(error),
        };
        Ok(Self {
            path,
            recording: Mutex::new(recording),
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
        };

        let bytes = serde_json::to_vec(&next).map_err(std::io::Error::other)?;
        persist_atomic(&self.path, &bytes)?;
        *state = next;
        Ok(())
    }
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

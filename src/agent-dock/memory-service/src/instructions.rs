//! 用户可编辑的记忆说明，独立于记忆正文和旧模型配置。
use crate::protocol::MemoryError;
use std::{
    io::{Read, Write},
    path::Path,
};
const LIMIT: u64 = 32768;

/// 读取说明，缺失时初始化默认文案，不覆盖已有用户设置。
/// Args: root: 服务专用根目录。Returns: UTF-8 说明。Raises: 非法或不可读配置。
pub fn load(root: &Path) -> Result<String, MemoryError> {
    let path = root.join("memory-instructions.md");
    if !path.exists() {
        let text = crate::contract::default_instructions();
        let mut file =
            tempfile::NamedTempFile::new_in(root).map_err(|_| MemoryError::Unavailable)?;
        file.write_all(text.as_bytes())
            .and_then(|_| file.as_file().sync_all())
            .map_err(|_| MemoryError::Unavailable)?;
        match file.persist_noclobber(&path) {
            Ok(_) => {}
            Err(e) if e.error.kind() == std::io::ErrorKind::AlreadyExists => return load(root),
            Err(_) => return Err(MemoryError::Unavailable),
        }
        log("instructions_initialized");
        return Ok(text.to_string());
    }
    check_path(&path)?;
    let mut text = String::new();
    std::fs::File::open(&path)
        .map_err(|_| MemoryError::Unavailable)?
        .take(LIMIT + 1)
        .read_to_string(&mut text)
        .map_err(|_| MemoryError::InvalidDocument)?;
    validate(&text)?;
    Ok(text)
}

/// 原子保存用户说明，拒绝超长文本和非普通目标文件。
/// Args: root: 服务根目录；text: 完整说明。Returns: 成功。Raises: 校验或文件错误。
pub fn save(root: &Path, text: &str) -> Result<(), MemoryError> {
    validate(text)?;
    let path = root.join("memory-instructions.md");
    if path.exists() {
        check_path(&path)?;
    }
    let mut temporary =
        tempfile::NamedTempFile::new_in(root).map_err(|_| MemoryError::Unavailable)?;
    temporary
        .write_all(text.as_bytes())
        .and_then(|_| temporary.as_file().sync_all())
        .map_err(|_| MemoryError::Unavailable)?;
    temporary
        .persist(&path)
        .map_err(|_| MemoryError::Unavailable)?;
    log("instructions_saved");
    Ok(())
}

/// 备份现有记忆说明（若存在）并重置为当前版本内置的最新默认说明。
/// Args: root: 服务根目录。Returns: (最新说明正文, 可选备份路径)。Raises: 校验或文件错误。
pub fn reset(root: &Path) -> Result<(String, Option<String>), MemoryError> {
    let path = root.join("memory-instructions.md");
    let mut backup_path = None;
    if path.exists() {
        check_path(&path)?;
        let backups = root.join("backups");
        std::fs::create_dir_all(&backups).map_err(|_| MemoryError::Unavailable)?;
        let ts = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map(|d| d.as_millis())
            .unwrap_or(0);
        let target = backups.join(format!("memory-instructions-{ts}.md"));
        std::fs::copy(&path, &target).map_err(|_| MemoryError::Unavailable)?;
        backup_path = Some(target.to_string_lossy().into_owned());
    }
    let text = crate::contract::default_instructions();
    save(root, &text)?;
    log("instructions_reset");
    Ok((text, backup_path))
}
fn log(event: &str) {
    #[cfg(windows)]
    agent_dock_local_transport::logging::event(
        agent_dock_local_transport::logging::Level::Debug,
        event,
        "ok",
    );
    #[cfg(not(windows))]
    let _ = event;
}
fn validate(text: &str) -> Result<(), MemoryError> {
    if text.trim().is_empty() || text.len() as u64 > LIMIT || text.contains('\0') {
        return Err(MemoryError::InvalidDocument);
    }
    Ok(())
}
fn check_path(path: &Path) -> Result<(), MemoryError> {
    let metadata = std::fs::symlink_metadata(path).map_err(|_| MemoryError::Unavailable)?;
    if !metadata.is_file() || metadata.file_type().is_symlink() {
        return Err(MemoryError::InvalidPath);
    }
    #[cfg(windows)]
    {
        use std::os::windows::fs::MetadataExt;
        if metadata.file_attributes() & 0x400 != 0 {
            return Err(MemoryError::InvalidPath);
        }
        use std::os::windows::io::AsRawHandle;
        use windows_sys::Win32::Storage::FileSystem::{
            BY_HANDLE_FILE_INFORMATION, GetFileInformationByHandle,
        };
        let file = std::fs::File::open(path).map_err(|_| MemoryError::Unavailable)?;
        let mut info: BY_HANDLE_FILE_INFORMATION = unsafe { std::mem::zeroed() };
        if unsafe { GetFileInformationByHandle(file.as_raw_handle() as _, &mut info) } == 0
            || info.nNumberOfLinks != 1
        {
            return Err(MemoryError::InvalidPath);
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn initializes_and_preserves_user_text() {
        let root = tempfile::tempdir().unwrap();
        assert!(!load(root.path()).unwrap().is_empty());
        save(root.path(), "自定义记忆说明").unwrap();
        assert_eq!(load(root.path()).unwrap(), "自定义记忆说明");
        assert!(save(root.path(), "").is_err());
        assert_eq!(load(root.path()).unwrap(), "自定义记忆说明");
        let (reset_text, backup) = reset(root.path()).unwrap();
        assert_eq!(reset_text, crate::contract::default_instructions());
        assert_eq!(load(root.path()).unwrap(), reset_text);
        let backup_file = backup.expect("backup created");
        assert_eq!(std::fs::read_to_string(backup_file).unwrap(), "自定义记忆说明");
    }
}

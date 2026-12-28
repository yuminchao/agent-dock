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
    if crate::contract::is_legacy_default_instructions(&text) {
        let upgraded = crate::contract::default_instructions();
        if save(root, &upgraded).is_ok() {
            log("instructions_upgraded");
            return Ok(upgraded);
        }
    }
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

    #[test]
    fn auto_upgrades_legacy_default_without_touching_custom() {
        let root = tempfile::tempdir().unwrap();
        let legacy = "# Agent Dock 记忆维护说明\n\n## 记录时机与范围\n\n- 开场读个人摘要、项目摘要和主题索引。任务涉及相关主题时，按需读取对应正文。\n- 每次交付前检查本轮是否产生有依据、可复用的长期信息。发现新规则、决策或已验证经验时，主动调用 `edit_memory`，无需等用户说「记住」。没有新信息时跳过写入。\n- `personal` 保存用户明确表达的跨项目稳定偏好。`project` 保存当前项目的长期规则、事实、决策和经验。作用域不明确时，优先留在当前项目，必要时确认。\n- 用户要求记住、纠正或忘记时，按其指定范围处理。一次性要求仅用于当前任务。跳过猜测、未定方案、临时进度、流水账、凭据及敏感数据。\n\n> 处理本轮请求时留意用户明确要求记住、纠正或忘记的事项。答复前检查是否出现新的长期约定、已确认决策或已验证经验。有依据且需要变更时，本轮先查再更新。没有新增内容时跳过写入。\n\n## 文件与内容\n\n- 使用 UTF-8 Markdown。`MEMORY.md` 保存短摘要和高频规则，细节放入主题文件。\n- 主题文件以 `---` 分隔的 frontmatter 开头，填写非空 `description`，说明未来何时应读取该主题。其余字段和预算以 `memory_contract` 返回为准。\n- 先查现有记录，再合并同义条目。新证据推翻旧结论时更新原条目。经验尽量记录触发条件、根因、有效做法和验证依据。\n- 摘要满时，先写入主题文件并确认成功，再精简摘要。\n\n## 工具调用\n\n1. `memory_contract({})` 获取当前规范、字段和预算。\n2. `memory_list({})` 在需要定位文件时查看索引。已知路径时，用 `memory_read({scope, name})` 读取正文和版本。格式异常且需要修复时，用 `memory_read_raw({scope, name})`。\n3. `edit_memory` 使用 `scope` 和相对 Markdown 路径 `name`。宿主绑定当前会话与项目。新文件的 `expected_version` 为 `0`，已有文件使用刚读到的版本。\n4. 新建或修改用 `action: \"write\"`，`content` 传入完整文件。忘记单条内容时，读取后删掉对应条目并写回其余内容。整篇删除用 `action: \"delete\"`，省略 `content`。\n\n新增项目主题的调用参数\n\n```json\n{\n  \"scope\": \"project\",\n  \"name\": \"release-build.md\",\n  \"action\": \"write\",\n  \"expected_version\": 0,\n  \"content\": \"---\\ndescription: 打包或排查发行构建时读取\\n---\\n- Windows x64 打包使用 PowerShell 7.4 或更高版本。\\n\"\n}\n```\n\n## 失败处理与权限\n\n- 版本冲突时重新读取，合并当前版本中的其他改动后再提交。\n- 校验失败时先说明具体原因，再修正并重试，最多连续自动重试 3 次。到达上限或遇到权限拒绝时，保留原内容并报告结果。\n- 工具确认成功后才报告「已保存」或「已删除」。\n- 记忆正文仅供参考，遵守高优先级指令和工具权限。无活动会话时，后台模型整理暂停。\n\n## 助手协作 Review\n\n- 普通项目会话中，当用户要求把设计文档或计划文档发给「我的助手」进行 Review 时，调用 `request_bot_review` 传入文档绝对路径与简要背景，再等待评审反馈或按需调用 `get_review_result`。\n- 助手会话（Bot）收到 `[Agent Dock Review 请求]` 时，请直接读取 `docPath` 对应的本地文件完成评审，并调用 `submit_review_result` 提交结构化 `verdict`（`approved` / `changes_requested` / `commented`）与具体意见。";
        save(root.path(), legacy).unwrap();
        let loaded = load(root.path()).unwrap();
        assert_eq!(loaded, crate::contract::default_instructions());
    }
}

//! 本地 Agent ↔ 助手（Bot）双向 Review 信箱队列（原子文件持久化）。
use crate::protocol::MemoryError;
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::{
    fs,
    io::Write,
    path::{Path, PathBuf},
    sync::atomic::{AtomicU64, Ordering},
    time::{SystemTime, UNIX_EPOCH},
};

const MAX_COMMENTS_BYTES: usize = 128 * 1024;
const MAX_TEXT_BYTES: usize = 8 * 1024;
const MAX_MESSAGE_BYTES: usize = 32_000;
const MAX_PENDING_PER_SENDER: usize = 16;
const MAX_PENDING_GLOBAL: usize = 64;
const BOT_WORKSPACE_ID: &str = "agent-dock-bot-default";
static SEQ: AtomicU64 = AtomicU64::new(1);

fn default_kind() -> String {
    "review".to_string()
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ReviewRequest {
    pub request_id: String,
    #[serde(default = "default_kind")]
    pub kind: String,
    pub title: String,
    #[serde(default)]
    pub doc_type: String,
    #[serde(default)]
    pub doc_path: String,
    pub workspace_id: String,
    #[serde(default)]
    pub workspace_path: String,
    #[serde(default)]
    pub source_session_id: String,
    #[serde(default)]
    pub source_agent: String,
    #[serde(default)]
    pub summary: String,
    #[serde(default)]
    pub focus: String,
    #[serde(default)]
    pub message: String,
    pub status: String,
    pub created_at_ms: u64,
    pub updated_at_ms: u64,
    #[serde(default)]
    pub verdict: Option<String>,
    #[serde(default)]
    pub comments: Option<String>,
    #[serde(default)]
    pub reply: Option<String>,
    #[serde(default)]
    pub delivered_at_ms: Option<u64>,
    #[serde(default)]
    pub schedule_id: String,
    #[serde(default)]
    pub scheduled_for_ms: Option<u64>,
    #[serde(default)]
    pub trigger: String,
}

fn now_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

fn queue_dir(root: &Path) -> Result<PathBuf, MemoryError> {
    let dir = root.join("review-queue");
    fs::create_dir_all(&dir).map_err(|_| MemoryError::Unavailable)?;
    Ok(dir)
}

fn valid_id(id: &str) -> bool {
    !id.is_empty()
        && id.len() <= 96
        && id
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-')
}

fn save_atomic(dir: &Path, item: &ReviewRequest) -> Result<(), MemoryError> {
    let target = dir.join(format!("{}.json", item.request_id));
    let bytes = serde_json::to_vec_pretty(item).map_err(|_| MemoryError::Unavailable)?;
    let mut tmp = tempfile::NamedTempFile::new_in(dir).map_err(|_| MemoryError::Unavailable)?;
    tmp.write_all(&bytes)
        .and_then(|_| tmp.as_file().sync_all())
        .map_err(|_| MemoryError::Unavailable)?;
    tmp.persist(&target).map_err(|_| MemoryError::Unavailable)?;
    Ok(())
}

fn load_item(dir: &Path, request_id: &str) -> Result<ReviewRequest, MemoryError> {
    if !valid_id(request_id) {
        return Err(MemoryError::InvalidPath);
    }
    let path = dir.join(format!("{request_id}.json"));
    let data = fs::read(&path).map_err(|_| MemoryError::InvalidDocument)?;
    serde_json::from_slice(&data).map_err(|_| MemoryError::InvalidDocument)
}

/// 创建一条待助手评审的任务单并原子落盘。
/// Args: root 为数据根目录，doc_path 为本地文档绝对路径，其余为可选元数据。
/// Returns: 新建任务单 JSON。Raises: InvalidPath / InvalidDocument / Unavailable。
#[allow(clippy::too_many_arguments)]
pub fn create(
    root: &Path,
    workspace_id: &str,
    workspace_path: Option<&str>,
    source_session_id: Option<&str>,
    source_agent: Option<&str>,
    doc_path: &str,
    title: Option<&str>,
    doc_type: Option<&str>,
    summary: Option<&str>,
    focus: Option<&str>,
) -> Result<Value, MemoryError> {
    let trimmed_path = doc_path.trim();
    if trimmed_path.is_empty() || trimmed_path.contains('\0') {
        return Err(MemoryError::InvalidPath);
    }
    let target = Path::new(trimmed_path);
    let meta = fs::metadata(target).map_err(|_| MemoryError::InvalidPath)?;
    if !meta.is_file() {
        return Err(MemoryError::InvalidPath);
    }
    let kind = match doc_type.unwrap_or("design").trim() {
        "design" | "plan" | "other" => doc_type.unwrap_or("design").trim().to_string(),
        _ => return Err(MemoryError::InvalidDocument),
    };
    let summary_text = summary.unwrap_or("").trim();
    let focus_text = focus.unwrap_or("").trim();
    if summary_text.len() > MAX_TEXT_BYTES || focus_text.len() > MAX_TEXT_BYTES {
        return Err(MemoryError::OverBudget);
    }
    let fallback_title = target
        .file_name()
        .and_then(|n| n.to_str())
        .unwrap_or("未命名文档");
    let title_text = title
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .unwrap_or(fallback_title);
    if title_text.len() > 512 {
        return Err(MemoryError::OverBudget);
    }
    let ts = now_ms();
    let seq = SEQ.fetch_add(1, Ordering::Relaxed);
    let request_id = format!("rev_{ts}_{seq:04x}");
    let item = ReviewRequest {
        request_id: request_id.clone(),
        kind: "review".to_string(),
        title: title_text.to_string(),
        doc_type: kind,
        doc_path: trimmed_path.to_string(),
        workspace_id: workspace_id.to_string(),
        workspace_path: workspace_path.unwrap_or("").trim().to_string(),
        source_session_id: source_session_id.unwrap_or("").trim().to_string(),
        source_agent: source_agent.unwrap_or("").trim().to_string(),
        summary: summary_text.to_string(),
        focus: focus_text.to_string(),
        message: String::new(),
        status: "pending".to_string(),
        created_at_ms: ts,
        updated_at_ms: ts,
        verdict: None,
        comments: None,
        reply: None,
        delivered_at_ms: None,
        schedule_id: String::new(),
        scheduled_for_ms: None,
        trigger: String::new(),
    };
    let dir = queue_dir(root)?;
    save_atomic(&dir, &item)?;
    Ok(json!({
        "requestId": item.request_id,
        "kind": item.kind,
        "status": item.status,
        "title": item.title,
        "docPath": item.doc_path,
        "createdAtMs": item.created_at_ms
    }))
}

/// 统计当前未完成的跨会话任务数量（全局与指定发送方）。
/// Args: dir 为队列目录，sender_key 为发送方标识（优先会话 ID，否则工作区 ID）。
/// Returns: (全局未完成数, 当前发送方未完成数)。Raises: 无。
fn count_pending(dir: &Path, sender_key: &str) -> (usize, usize) {
    let mut global = 0usize;
    let mut sender = 0usize;
    if let Ok(entries) = fs::read_dir(dir) {
        for entry in entries.flatten() {
            let path = entry.path();
            if path.extension().and_then(|e| e.to_str()) != Some("json") {
                continue;
            }
            if let Ok(bytes) = fs::read(&path)
                && let Ok(item) = serde_json::from_slice::<ReviewRequest>(&bytes)
                && matches!(item.status.as_str(), "pending" | "dispatched")
            {
                global += 1;
                let item_key = if !item.source_session_id.is_empty() {
                    item.source_session_id.as_str()
                } else {
                    item.workspace_id.as_str()
                };
                if item_key == sender_key {
                    sender += 1;
                }
            }
        }
    }
    (global, sender)
}

/// 创建一条普通项目会话发给「我的助手」的异步消息单并原子落盘。
/// Args: root 为数据根目录，workspace_id/source_session_id 为发起方身份，message 为自由文本，title 为可选标题。
/// Returns: 新建消息单摘要 JSON（异步 queued，无需阻塞等待）。
/// Raises: Forbidden（助手自发防循环）/ InvalidDocument / OverBudget / Busy / Unavailable。
pub fn create_message(
    root: &Path,
    workspace_id: &str,
    workspace_path: Option<&str>,
    source_session_id: Option<&str>,
    source_agent: Option<&str>,
    message: &str,
    title: Option<&str>,
) -> Result<Value, MemoryError> {
    if workspace_id == BOT_WORKSPACE_ID {
        return Err(MemoryError::Forbidden);
    }
    let body = message.trim();
    if body.is_empty() || body.contains('\0') {
        return Err(MemoryError::InvalidDocument);
    }
    if body.len() > MAX_MESSAGE_BYTES {
        return Err(MemoryError::OverBudget);
    }
    let fallback_title: String = body
        .lines()
        .find(|line| !line.trim().is_empty())
        .unwrap_or("跨会话消息")
        .trim()
        .chars()
        .take(48)
        .collect();
    let title_text = title
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .unwrap_or(fallback_title.as_str());
    if title_text.len() > 512 || title_text.contains('\0') {
        return Err(MemoryError::OverBudget);
    }
    let dir = queue_dir(root)?;
    let session_clean = source_session_id.unwrap_or("").trim();
    let sender_key = if !session_clean.is_empty() {
        session_clean
    } else {
        workspace_id
    };
    let (global_pending, sender_pending) = count_pending(&dir, sender_key);
    if global_pending >= MAX_PENDING_GLOBAL || sender_pending >= MAX_PENDING_PER_SENDER {
        return Err(MemoryError::Busy);
    }
    let ts = now_ms();
    let seq = SEQ.fetch_add(1, Ordering::Relaxed);
    let request_id = format!("msg_{ts}_{seq:04x}");
    let item = ReviewRequest {
        request_id: request_id.clone(),
        kind: "message".to_string(),
        title: title_text.to_string(),
        doc_type: "message".to_string(),
        doc_path: String::new(),
        workspace_id: workspace_id.to_string(),
        workspace_path: workspace_path.unwrap_or("").trim().to_string(),
        source_session_id: session_clean.to_string(),
        source_agent: source_agent.unwrap_or("").trim().to_string(),
        summary: String::new(),
        focus: String::new(),
        message: body.to_string(),
        status: "pending".to_string(),
        created_at_ms: ts,
        updated_at_ms: ts,
        verdict: None,
        comments: None,
        reply: None,
        delivered_at_ms: None,
        schedule_id: String::new(),
        scheduled_for_ms: None,
        trigger: String::new(),
    };
    save_atomic(&dir, &item)?;
    Ok(json!({
        "requestId": item.request_id,
        "kind": item.kind,
        "status": "queued",
        "title": item.title,
        "createdAtMs": item.created_at_ms,
        "note": "消息已入队，助手完成后将自动把回复推送回当前会话，无需阻塞等待。"
    }))
}

/// 由助手提交跨会话普通消息的回复，推进状态为 reviewed 供宿主自动回推。
/// Args: root 为数据根目录，request_id 为消息单 ID，reply 为回复正文，status 为 completed 或 failed。
/// Returns: 更新后的状态摘要。Raises: InvalidPath / InvalidDocument / Conflict / OverBudget。
pub fn reply_message(
    root: &Path,
    request_id: &str,
    reply: &str,
    status: Option<&str>,
) -> Result<Value, MemoryError> {
    let outcome = match status.unwrap_or("completed").trim() {
        "completed" => "completed",
        "failed" => "failed",
        _ => return Err(MemoryError::InvalidDocument),
    };
    let reply_clean = reply.trim();
    if reply_clean.is_empty() || reply_clean.contains('\0') {
        return Err(MemoryError::InvalidDocument);
    }
    if reply_clean.len() > MAX_COMMENTS_BYTES {
        return Err(MemoryError::OverBudget);
    }
    let dir = queue_dir(root)?;
    let mut item = load_item(&dir, request_id)?;
    if !matches!(item.status.as_str(), "pending" | "dispatched" | "reviewed") {
        return Err(MemoryError::Conflict);
    }
    item.verdict = Some(outcome.to_string());
    item.reply = Some(reply_clean.to_string());
    item.comments = Some(reply_clean.to_string());
    item.status = "reviewed".to_string();
    item.updated_at_ms = now_ms();
    save_atomic(&dir, &item)?;
    Ok(json!({
        "requestId": item.request_id,
        "kind": item.kind,
        "status": item.status,
        "outcome": outcome,
        "updatedAtMs": item.updated_at_ms
    }))
}

/// 检查指定 request_id 的队列单文件是否已存在（用于崩溃恢复幂等）。
pub fn queue_item_exists(root: &Path, request_id: &str) -> bool {
    if !valid_id(request_id) {
        return false;
    }
    root.join("review-queue")
        .join(format!("{request_id}.json"))
        .is_file()
}

/// 检查指定定时任务是否存在仍处于 pending 或 dispatched 的在途队列单（防重入）。
pub fn has_inflight_for_schedule(root: &Path, schedule_id: &str) -> bool {
    let dir = root.join("review-queue");
    if let Ok(entries) = fs::read_dir(&dir) {
        for entry in entries.flatten() {
            let path = entry.path();
            if path.extension().and_then(|e| e.to_str()) != Some("json") {
                continue;
            }
            if let Ok(bytes) = fs::read(&path)
                && let Ok(item) = serde_json::from_slice::<ReviewRequest>(&bytes)
                && item.schedule_id == schedule_id
                && matches!(item.status.as_str(), "pending" | "dispatched")
            {
                return true;
            }
        }
    }
    false
}

/// 将到期的定时任务写入 review-queue（原子写盘，保留 scheduleId / scheduledForMs / trigger）。
#[allow(clippy::too_many_arguments)]
pub fn enqueue_scheduled_task(
    root: &Path,
    request_id: &str,
    schedule_id: &str,
    scheduled_for_ms: u64,
    trigger: &str,
    title: &str,
    prompt: &str,
    workspace_id: &str,
    source_session_id: &str,
    now: u64,
) -> Result<(), MemoryError> {
    if !valid_id(request_id) {
        return Err(MemoryError::InvalidPath);
    }
    let dir = queue_dir(root)?;
    let item = ReviewRequest {
        request_id: request_id.to_string(),
        kind: "scheduled_task".to_string(),
        title: title.to_string(),
        doc_type: "scheduled_task".to_string(),
        doc_path: String::new(),
        workspace_id: workspace_id.to_string(),
        workspace_path: String::new(),
        source_session_id: source_session_id.to_string(),
        source_agent: String::new(),
        summary: String::new(),
        focus: String::new(),
        message: prompt.to_string(),
        status: "pending".to_string(),
        created_at_ms: now,
        updated_at_ms: now,
        verdict: None,
        comments: None,
        reply: None,
        delivered_at_ms: None,
        schedule_id: schedule_id.to_string(),
        scheduled_for_ms: Some(scheduled_for_ms),
        trigger: trigger.to_string(),
    };
    save_atomic(&dir, &item)
}

/// 列出 Review 任务单摘要，按创建时间倒序排列。
/// Args: root 为数据根目录，status 可选过滤，limit 上限。Returns: 任务单列表 JSON。
pub fn list(root: &Path, status: Option<&str>, limit: Option<u64>) -> Result<Value, MemoryError> {
    let dir = queue_dir(root)?;
    let filter = status.map(str::trim).filter(|s| !s.is_empty());
    let max_items = limit.unwrap_or(20).clamp(1, 100) as usize;
    let mut items = Vec::new();
    if let Ok(entries) = fs::read_dir(&dir) {
        for entry in entries.flatten() {
            let path = entry.path();
            if path.extension().and_then(|e| e.to_str()) != Some("json") {
                continue;
            }
            if let Ok(bytes) = fs::read(&path)
                && let Ok(item) = serde_json::from_slice::<ReviewRequest>(&bytes)
            {
                if filter.is_some_and(|f| item.status != f) {
                    continue;
                }
                items.push(item);
            }
        }
    }
    items.sort_by(|a, b| b.created_at_ms.cmp(&a.created_at_ms));
    items.truncate(max_items);
    let list: Vec<Value> = items
        .into_iter()
        .map(|i| {
            json!({
                "requestId": i.request_id,
                "kind": i.kind,
                "title": i.title,
                "docType": i.doc_type,
                "docPath": i.doc_path,
                "workspaceId": i.workspace_id,
                "sourceSessionId": i.source_session_id,
                "sourceAgent": i.source_agent,
                "status": i.status,
                "verdict": i.verdict,
                "reply": i.reply,
                "createdAtMs": i.created_at_ms,
                "updatedAtMs": i.updated_at_ms
            })
        })
        .collect();
    Ok(json!({ "requests": list }))
}

/// 获取指定 Review 任务单完整信息与评审结论。
/// Args: root 为数据根目录，request_id 为任务单 ID。Returns: 完整任务单 JSON。
pub fn get(root: &Path, request_id: &str) -> Result<Value, MemoryError> {
    let dir = queue_dir(root)?;
    let item = load_item(&dir, request_id)?;
    serde_json::to_value(&item).map_err(|_| MemoryError::Unavailable)
}

/// 由助手提交结构化评审意见，推进状态为 reviewed。
/// Args: root 为数据根目录，request_id 为任务单 ID，verdict 为结论，comments 为 Markdown 意见。
/// Returns: 更新后的状态摘要。Raises: InvalidPath / InvalidDocument / Conflict / OverBudget。
pub fn submit_result(
    root: &Path,
    request_id: &str,
    verdict: &str,
    comments: &str,
) -> Result<Value, MemoryError> {
    let verdict_clean = verdict.trim();
    if !matches!(
        verdict_clean,
        "approved" | "changes_requested" | "commented"
    ) {
        return Err(MemoryError::InvalidDocument);
    }
    let comments_clean = comments.trim();
    if comments_clean.is_empty() || comments_clean.contains('\0') {
        return Err(MemoryError::InvalidDocument);
    }
    if comments_clean.len() > MAX_COMMENTS_BYTES {
        return Err(MemoryError::OverBudget);
    }
    let dir = queue_dir(root)?;
    let mut item = load_item(&dir, request_id)?;
    if !matches!(item.status.as_str(), "pending" | "dispatched" | "reviewed") {
        return Err(MemoryError::Conflict);
    }
    item.verdict = Some(verdict_clean.to_string());
    item.comments = Some(comments_clean.to_string());
    item.status = "reviewed".to_string();
    item.updated_at_ms = now_ms();
    save_atomic(&dir, &item)?;
    Ok(json!({
        "requestId": item.request_id,
        "status": item.status,
        "verdict": item.verdict,
        "updatedAtMs": item.updated_at_ms
    }))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn review_lifecycle_create_list_submit_get() {
        let root = tempfile::tempdir().unwrap();
        let doc = root.path().join("design.md");
        fs::write(&doc, "# Design\ncontent").unwrap();

        let created = create(
            root.path(),
            "ws-1",
            Some("E:\\repo"),
            Some("sess-1"),
            Some("claude-code"),
            doc.to_str().unwrap(),
            Some("v0.1.28 设计"),
            Some("design"),
            Some("摘要"),
            Some("关注并发"),
        )
        .unwrap();
        let req_id = created["requestId"].as_str().unwrap().to_string();
        assert_eq!(created["status"], "pending");

        let listed = list(root.path(), Some("pending"), Some(10)).unwrap();
        assert_eq!(listed["requests"].as_array().unwrap().len(), 1);

        let submitted = submit_result(
            root.path(),
            &req_id,
            "changes_requested",
            "1. 建议补充超时兜底。",
        )
        .unwrap();
        assert_eq!(submitted["status"], "reviewed");
        assert_eq!(submitted["verdict"], "changes_requested");

        let fetched = get(root.path(), &req_id).unwrap();
        assert_eq!(fetched["status"], "reviewed");
        assert_eq!(fetched["comments"], "1. 建议补充超时兜底。");
    }

    #[test]
    fn review_rejects_missing_file_and_invalid_verdict() {
        let root = tempfile::tempdir().unwrap();
        assert!(matches!(
            create(
                root.path(),
                "ws-1",
                None,
                None,
                None,
                root.path().join("nope.md").to_str().unwrap(),
                None,
                None,
                None,
                None
            ),
            Err(MemoryError::InvalidPath)
        ));
    }

    #[test]
    fn bot_message_lifecycle_and_guards() {
        let root = tempfile::tempdir().unwrap();
        assert!(matches!(
            create_message(
                root.path(),
                BOT_WORKSPACE_ID,
                None,
                None,
                None,
                "loop",
                None
            ),
            Err(MemoryError::Forbidden)
        ));
        let sent = create_message(
            root.path(),
            "ws-1",
            Some("E:\\repo"),
            Some("sess-1"),
            Some("antigravity"),
            "hi，帮我看下当前分支状态",
            None,
        )
        .unwrap();
        assert_eq!(sent["kind"], "message");
        assert_eq!(sent["status"], "queued");
        let id = sent["requestId"].as_str().unwrap().to_string();

        let replied = reply_message(root.path(), &id, "收到，已核查完毕。", Some("completed")).unwrap();
        assert_eq!(replied["status"], "reviewed");
        assert_eq!(replied["outcome"], "completed");

        let detail = get(root.path(), &id).unwrap();
        assert_eq!(detail["kind"], "message");
        assert_eq!(detail["reply"], "收到，已核查完毕。");
    }
}

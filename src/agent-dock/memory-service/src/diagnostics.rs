//! 记忆操作日志只接收元信息，问题变化去重，不记录正文。
use serde_json::{Value, json};
use std::sync::atomic::{AtomicU64, Ordering};

/// 分配本服务进程内唯一的操作标识。
/// Args: 无。Returns: 可关联日志和工具反馈的标识。Raises: 无。
pub(crate) fn operation_id() -> String {
    static NEXT: AtomicU64 = AtomicU64::new(1);
    format!(
        "memory-{}-{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::Relaxed)
    )
}

/// 限制日志可记录字段，清理控制符并限定长度。
/// Args: fields: 业务元信息。Returns: 不含正文的单行 JSON 数据。Raises: 无。
fn metadata(fields: &Value) -> Value {
    let mut safe = json!({});
    for key in [
        "operation_id",
        "request_id",
        "workspace",
        "workspace_id",
        "session",
        "agent",
        "method",
        "scope",
        "name",
        "action",
        "version",
        "code",
        "rule",
        "line",
        "column",
        "measured",
        "limit",
        "duration_ms",
        "elapsed_ms",
        "result",
    ] {
        let value = &fields[key];
        if let Some(text) = value.as_str() {
            safe[key] = json!(
                text.chars()
                    .take(256)
                    .map(|c| if c.is_control() { ' ' } else { c })
                    .collect::<String>()
            );
        } else if value.is_number() || value.is_boolean() {
            safe[key] = value.clone();
        }
    }
    safe
}

/// 向现有 EXE 同级日志写入有限的操作元信息。
/// Args: event: 固定事件；fields: 元信息；failed: 是否业务拒绝。Returns: 无。Raises: 日志失败不影响业务。
pub(crate) fn event(event: &str, fields: Value, failed: bool) {
    let safe = metadata(&fields);
    #[cfg(windows)]
    agent_dock_local_transport::logging::event(
        if failed
            && matches!(
                safe["code"].as_str(),
                Some("Unavailable" | "Io" | "RetryExhausted")
            )
        {
            agent_dock_local_transport::logging::Level::Error
        } else if failed {
            agent_dock_local_transport::logging::Level::Warn
        } else {
            agent_dock_local_transport::logging::Level::Debug
        },
        event,
        &safe.to_string(),
    );
    #[cfg(not(windows))]
    let _ = (event, safe, failed);
}

/// 计算确定性问题的登记与解除事件，同一文件版本不重复报错。
/// Args: previous/current: 前后问题快照。Returns: 固定事件名和对应问题。Raises: 无。
pub(crate) fn transitions(previous: &[Value], current: &[Value]) -> Vec<(&'static str, Value)> {
    previous
        .iter()
        .filter(|p| !current.contains(p))
        .map(|p| ("memory_problem_resolved", p.clone()))
        .chain(
            current
                .iter()
                .filter(|p| !previous.contains(p))
                .map(|p| ("memory_problem_detected", p.clone())),
        )
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn repeated_problems_are_deduplicated_and_repairs_resolve_them() {
        let problem =
            json!({"scope":"project","name":"topic.md","code":"MissingDescription","version":1});
        assert_eq!(
            transitions(&[], std::slice::from_ref(&problem))[0].0,
            "memory_problem_detected"
        );
        assert!(
            transitions(
                std::slice::from_ref(&problem),
                std::slice::from_ref(&problem)
            )
            .is_empty()
        );
        assert_eq!(transitions(&[problem], &[])[0].0, "memory_problem_resolved");
    }
    #[test]
    fn log_metadata_drops_content_and_bounds_control_characters() {
        let safe = metadata(
            &json!({"name":"topic\nforged.md","content":"SECRET_BODY","draft":"SECRET_DRAFT","instructions":"SECRET_INSTRUCTIONS","code":"x".repeat(1000)}),
        );
        let text = safe.to_string();
        assert!(!text.contains("SECRET"));
        assert!(!safe["name"].as_str().unwrap().contains('\n'));
        assert_eq!(safe["code"].as_str().unwrap().len(), 256);
    }
}

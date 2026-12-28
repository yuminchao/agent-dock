use agent_dock_mcp::{client::Client, logging, run_with_observer};
use serde_json::{Value, json};
use std::{
    fs::{self, OpenOptions},
    io::{self, Write},
    path::Path,
    time::{SystemTime, UNIX_EPOCH},
};

/// 保存一次 MCP 调用的完整协议内容，文件按桥接进程划分。
/// Args: path 为本地日志文件，identity 为启动计划绑定的身份，request/response 为已交付的协议值。
/// Returns: 追加结果。Raises: 文件或 JSON 写入错误。
fn append_call(path: &Path, identity: &Value, request: &Value, response: &Value) -> io::Result<()> {
    let timestamp_ms = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis() as u64;
    let mut line = serde_json::to_vec(&json!({
        "timestamp_ms": timestamp_ms,
        "workspace_id": identity["workspace_id"],
        "session_id": identity["session_id"],
        "generation": identity["generation"],
        "bridge_pid": std::process::id(),
        "tool": request["params"]["name"],
        "request_id": response["id"],
        "request": request,
        "response": response,
    }))?;
    line.push(b'\n');
    if let Some(directory) = path.parent() {
        fs::create_dir_all(directory)?;
    }
    OpenOptions::new()
        .create(true)
        .append(true)
        .open(path)?
        .write_all(&line)
}

fn resolve_args() -> Result<Vec<String>, &'static str> {
    let raw = std::env::args().skip(1).collect::<Vec<_>>();
    if raw.len() == 1 && raw[0] == "--from-env" {
        let env_val = std::env::var("AGENT_DOCK_AGY_MCP_ARGS").map_err(|_| "missing_env_args")?;
        let parsed: Vec<String> =
            serde_json::from_str(&env_val).map_err(|_| "invalid_env_args")?;
        return Ok(parsed);
    }
    Ok(raw)
}

fn main() {
    logging::init("mcp-bridge");
    logging::event(logging::Level::Debug, "service_start", "ok");
    let args = match resolve_args() {
        Ok(args) => args,
        Err(reason) => {
            eprintln!("Memory bridge unavailable");
            logging::event(logging::Level::Warn, "service_exit", reason);
            std::process::exit(2);
        }
    };
    if !matches!(args.len(), 4..=6)
        || args[0] != "--pipe"
        || args[2] != "--host-pid"
        || (args.len() == 5 && args[4] != "--bot-history")
        || (args.len() == 6 && args[4] != "--audit-context")
    {
        eprintln!("Memory bridge unavailable");
        logging::event(logging::Level::Error, "service_exit", "invalid_arguments");
        std::process::exit(2);
    }
    let Some(pid) = args[3].parse::<u32>().ok().filter(|p| *p != 0) else {
        eprintln!("Memory bridge unavailable");
        logging::event(logging::Level::Error, "service_exit", "invalid_arguments");
        std::process::exit(2);
    };
    let identity = args
        .get(5)
        .and_then(|value| serde_json::from_str(value).ok())
        .unwrap_or(Value::Null);
    let path = std::env::current_exe().ok().and_then(|exe| {
        let start = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .ok()?
            .as_nanos();
        Some(
            exe.parent()?
                .join("logs")
                .join("memory-mcp")
                .join(format!("{start}-{}.jsonl", std::process::id())),
        )
    });
    let mut audit_error_reported = false;
    let bot_history_only = args.len() == 5;
    let source_session_id = identity["session_id"].as_str().map(ToString::to_string);
    let mut backend = if bot_history_only {
        Client::for_bot_history(args[1].clone(), pid)
    } else {
        Client::new(args[1].clone(), pid).with_source_session_id(source_session_id)
    };
    if run_with_observer(
        std::io::stdin().lock(),
        std::io::stdout().lock(),
        &mut backend,
        |request, response| {
            if bot_history_only {
                return;
            }
            let saved = path
                .as_ref()
                .is_some_and(|path| append_call(path, &identity, request, response).is_ok());
            if !saved && !audit_error_reported {
                logging::event(
                    logging::Level::Error,
                    "memory_mcp_log_failed",
                    "write_error",
                );
                audit_error_reported = true;
            }
        },
    )
    .is_err()
    {
        logging::event(logging::Level::Error, "bridge_closed", "transport_error");
        eprintln!("Memory bridge closed");
        return;
    }
    logging::event(logging::Level::Debug, "service_exit", "ok");
}

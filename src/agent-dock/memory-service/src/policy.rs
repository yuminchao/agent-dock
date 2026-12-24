use crate::{protocol::MemoryError, scope::Actor};

fn normalize_newlines(text: &str) -> String {
    text.replace("\r\n", "\n")
}

/// 校验人工版本的每条非空事实行是否均保留在候选正文中（容忍换行归一化与新增条目，禁止静默删改人工行）。
/// Args: protected 为人工版本正文；candidate 为候选正文。Returns: 是否保留全部人工非空行。
fn preserves_manual_lines(protected: &str, candidate: &str) -> bool {
    let p_norm = normalize_newlines(protected);
    let c_norm = normalize_newlines(candidate);
    if c_norm.starts_with(&p_norm) {
        return true;
    }
    let mut remaining: Vec<&str> = c_norm
        .lines()
        .map(str::trim)
        .filter(|line| !line.is_empty() && *line != "---")
        .collect();
    for line in p_norm
        .lines()
        .map(str::trim)
        .filter(|line| !line.is_empty() && *line != "---")
    {
        if let Some(pos) = remaining.iter().position(|candidate_line| *candidate_line == line) {
            remaining.remove(pos);
        } else {
            return false;
        }
    }
    true
}

/// 检查受保护正文、隐藏控制符和确定性密钥特征。
/// Args: actor: 可信身份；protected: 手动版本；content: 候选正文。
/// Returns: 通过检查的空值。
/// Raises: Forbidden 或 InvalidDocument。
pub(crate) fn check(
    actor: Actor,
    protected: Option<&str>,
    content: Option<&str>,
) -> Result<(), MemoryError> {
    if actor != Actor::User
        && let Some(p) = protected
    {
        let ok = match content {
            Some(c) if actor == Actor::Agent => preserves_manual_lines(p, c),
            Some(c) => normalize_newlines(c).starts_with(&normalize_newlines(p)),
            None => false,
        };
        if !ok {
            return Err(MemoryError::Forbidden);
        }
    }
    if let Some(c) = content {
        if c.chars().any(|c| {
            (c.is_control() && !matches!(c, '\n' | '\r' | '\t'))
                || matches!(c, '\u{200b}' | '\u{202e}' | '\u{2066}'..='\u{2069}')
        }) {
            return Err(MemoryError::InvalidDocument);
        }
        if c.contains("-----BEGIN PRIVATE KEY-----")
            || c.split_whitespace().any(|w| {
                (w.starts_with("sk-") && w.len() > 25) || (w.starts_with("ghp_") && w.len() > 30)
            })
        {
            return Err(MemoryError::Forbidden);
        }
    }
    Ok(())
}

/// 限制摘要自动条目移除数量，手动前缀由独立保护校验。
/// Args: before: 当前摘要；protected: 最近手动前缀；after: 候选摘要。
/// Returns: 通过检查。Raises: 超过四分之一时 Forbidden。
pub(crate) fn check_summary_quota(
    before: &str,
    protected: Option<&str>,
    after: &str,
) -> Result<(), MemoryError> {
    let automatic = protected
        .and_then(|p| before.strip_prefix(p))
        .unwrap_or(before);
    let entries: Vec<&str> = automatic.lines().filter(|l| !l.trim().is_empty()).collect();
    let next_automatic = protected
        .and_then(|p| after.strip_prefix(p))
        .unwrap_or(after);
    let mut remaining: Vec<&str> = next_automatic.lines().collect();
    let mut missing = 0;
    for entry in &entries {
        if let Some(index) = remaining.iter().position(|line| line == entry) {
            remaining.remove(index);
        } else {
            missing += 1;
        }
    }
    if missing > entries.len() / 4 {
        return Err(MemoryError::Forbidden);
    }
    Ok(())
}

use crate::{protocol::MemoryError, scope::Actor};
/// 检查受保护正文、隐藏控制符和确定性密钥特征。
/// Args: actor: 可信身份；protected: 手动版本；content: 候选正文。
/// Returns: 通过检查的空值。
/// Raises: Forbidden 或 InvalidDocument。
pub(crate) fn check(
    actor: Actor,
    protected: Option<&str>,
    content: Option<&str>,
) -> Result<(), MemoryError> {
    if actor != Actor::User && protected.is_some_and(|p| !content.is_some_and(|c| c.starts_with(p)))
    {
        return Err(MemoryError::Forbidden);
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

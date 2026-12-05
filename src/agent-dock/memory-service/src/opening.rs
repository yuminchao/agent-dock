use crate::{
    protocol::MemoryError,
    scope::{Context, Scope},
    store::Store,
};
pub(crate) const FRONTMATTER_FIELDS: [&str; 7] = [
    "description",
    "verification",
    "status",
    "replacement",
    "date",
    "source",
    "title",
];
#[derive(Debug, Clone)]
pub struct NoteIndex {
    pub scope: Scope,
    pub name: String,
    pub description: String,
}
#[derive(Debug)]
pub struct Opening {
    pub personal_summary: String,
    pub project_summary: String,
    pub notes: Vec<NoteIndex>,
    pub problems: Vec<serde_json::Value>,
}
#[derive(Debug, Clone)]
pub struct BudgetFailure {
    pub name: String,
    pub measured: usize,
    pub limit: usize,
    pub draft: Option<String>,
}
/// 从单写者快照构造两层摘要及全部主题描述，不输出主题正文。
/// Args: store: 存储；ctx: 宿主身份。
/// Returns: 摘要及描述索引。
/// Raises: 超预算、非法文档、身份或存储错误。
pub fn build_opening(store: &mut Store, ctx: &Context) -> Result<Opening, MemoryError> {
    store.opening_snapshot(ctx)
}
/// 解析受限 YAML 映射；禁止标签、锚点及别名，不接受未知字段或非字符串。
/// Args: text: 完整 Markdown。
/// Returns: frontmatter 字符串字段；无 frontmatter 返回空映射。
/// Raises: InvalidDocument，包含边界不完整、重复键或复杂类型。
pub(crate) fn metadata(
    text: &str,
) -> Result<std::collections::BTreeMap<String, String>, MemoryError> {
    let mut lines = text.lines();
    if lines.next() != Some("---") {
        return Ok(Default::default());
    }
    let mut header = String::new();
    let mut closed = false;
    for line in lines {
        if line == "---" {
            closed = true;
            break;
        }
        header.push_str(line);
        header.push('\n');
        if header.len() > 65536 {
            return Err(MemoryError::InvalidDocument);
        }
    }
    if !closed || header.chars().any(|c| matches!(c, '&' | '*' | '!')) {
        return Err(MemoryError::InvalidDocument);
    }
    let value: serde_yaml::Value =
        serde_yaml::from_str(&header).map_err(|_| MemoryError::InvalidDocument)?;
    let mapping = value.as_mapping().ok_or(MemoryError::InvalidDocument)?;
    let mut map = std::collections::BTreeMap::new();
    for (key, value) in mapping {
        let key = key.as_str().ok_or(MemoryError::InvalidDocument)?;
        let value = value.as_str().ok_or(MemoryError::InvalidDocument)?;
        map.insert(key.to_owned(), value.to_owned());
    }
    for k in map.keys() {
        if !FRONTMATTER_FIELDS.contains(&k.as_str()) {
            return Err(MemoryError::InvalidDocument);
        }
    }
    Ok(map)
}
/// 检查主题必需描述，摘要允许无 frontmatter。
/// Args: name: 文件名；content: 正文。
/// Returns: 主题描述。
/// Raises: InvalidDocument。
pub(crate) fn description(name: &str, content: &str) -> Result<String, MemoryError> {
    let m = metadata(content)?;
    if name == "MEMORY.md" {
        return Ok(String::new());
    }
    m.get("description")
        .filter(|s| !s.trim().is_empty())
        .cloned()
        .ok_or(MemoryError::InvalidDocument)
}
/// 按上游 CJK 每字一 token，其余每四字符向上取整计算预算。
/// Args: scope/name/content: 文档。
/// Returns: 测量结果，超限时包含调用方草稿。
/// Raises: 无。
pub(crate) fn measure(scope: &Scope, name: &str, content: &str) -> Option<BudgetFailure> {
    let limit = if name == "MEMORY.md" {
        if *scope == Scope::Personal { 400 } else { 1200 }
    } else {
        2000
    };
    let measured = codync_mem::tokens::estimate(content);
    (measured > limit).then(|| BudgetFailure {
        name: name.into(),
        measured,
        limit,
        draft: Some(content.into()),
    })
}

//! 自动内容的无损预算规划；不执行磁盘写入。
use crate::{opening, protocol::MemoryError, scope::Scope};

/// 生成详细主题和最后提交的原入口，保留输入的全部字节。
/// Args: scope/name: 原入口；content: 可搬移自动正文；prefix: 原地手动前缀。
/// Returns: 详细主题优先、入口最后的写入计划。Raises: 无效正文或入口仍超预算。
pub(crate) fn plan(
    scope: &Scope,
    name: &str,
    content: &str,
    prefix: &str,
) -> Result<Vec<(String, String)>, MemoryError> {
    let movable = content.strip_prefix(prefix).ok_or(MemoryError::Forbidden)?;
    let id = codync_mem::files::hash(&format!("{name}\n{content}"));
    let stem = name
        .strip_suffix(".md")
        .unwrap_or(name)
        .replace('/', "-")
        .to_ascii_lowercase()
        .chars()
        .take(24)
        .collect::<String>();
    let chunks = atomic_chunks(movable)?;
    // 每个切片只取一次，拼接必须逐字等于可搬移正文。
    if chunks.concat() != movable {
        return Err(MemoryError::InvalidDocument);
    }
    let mut writes = Vec::new();
    let mut index = prefix.to_owned();
    if prefix.is_empty() && name != "MEMORY.md" {
        index.push_str("---\ndescription: 阅读本主题的结论与详细证据索引\n");
        if name.starts_with("adr/") {
            index.push_str("status: proposed\n");
        }
        if name == "lesson.md" || name.starts_with("lessons/") {
            index.push_str("verification: unverified\n");
        }
        index.push_str("---\n");
    }
    if !index.is_empty() && !index.ends_with('\n') {
        index.push('\n');
    }
    let mut fence = None;
    for (n, chunk) in chunks.iter().enumerate() {
        let target = format!("topics/{stem}-{id}-{:03}.md", n + 1);
        let backlink = format!("../{name}");
        let rendered = preserve_links(name, chunk, &mut fence)?;
        let text = format!(
            "---\ndescription: 阅读{stem}第{}部分的详细证据\n---\n[返回入口]({backlink})\n\n{rendered}",
            n + 1
        );
        if opening::measure(scope, &target, &text).is_some() {
            return Err(MemoryError::OverBudget);
        }
        let forward = if name.contains('/') {
            format!("../{target}")
        } else {
            target.clone()
        };
        let offset = chunks[..n].iter().map(|c| c.len()).sum::<usize>();
        let mut found = false;
        let lines = outline_lines(movable);
        for (i, (position, line)) in lines.iter().enumerate() {
            if *position >= offset
                && *position < offset + chunk.len()
                && let Some(title) = line.trim_end().strip_prefix("## ")
            {
                let section = lines[i + 1..]
                    .iter()
                    .take_while(|(_, l)| !l.starts_with("## "))
                    .map(|(_, line)| *line)
                    .collect::<Vec<_>>();
                let conclusion = ["有效方案", "结论", "验证结果", "根因", "conclusion"]
                    .iter()
                    .find_map(|key| section.iter().find(|l| l.contains(key)).copied())
                    .map(str::trim)
                    .unwrap_or("待验证；详见证据");
                if name != "lesson.md" && !name.starts_with("lessons/") && found {
                    continue;
                }
                let qualifications = section
                    .iter()
                    .filter(|line| {
                        line.trim() != conclusion
                            && ["verification", "validation", "验证", "证实状态"]
                                .iter()
                                .any(|key| line.contains(key))
                    })
                    .map(|line| line.trim())
                    .collect::<Vec<_>>()
                    .join("; ");
                let label = title.replace(['[', ']', '(', ')'], " ");
                index.push_str(&format!(
                    "- [{label}]({forward})：{conclusion}; {qualifications}\n"
                ));
                found = true;
            }
        }
        if !found {
            index.push_str(&format!("- [详细证据 {}]({forward})\n", n + 1));
        }
        writes.push((target, text));
    }
    if opening::measure(scope, name, &index).is_some() {
        return Err(MemoryError::OverBudget);
    }
    writes.push((name.into(), index));
    Ok(writes)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn long_unicode_paragraph_reconstructs_exactly_without_utf8_damage() {
        let original = format!(
            "## 证据\n{}\n\n尾部事实\n",
            "中文🙂 mixed words ".repeat(600)
        );
        let scope = Scope::Project("a".into());
        let writes = plan(&scope, "topics/original.md", &original, "").unwrap();
        let mut recovered = String::new();
        for (name, text) in &writes[..writes.len() - 1] {
            assert!(opening::measure(&scope, name, text).is_none());
            recovered.push_str(
                text.split_once("[返回入口](../topics/original.md)\n\n")
                    .unwrap()
                    .1,
            );
        }
        assert_eq!(recovered, original);
        assert!(writes.last().unwrap().1.contains("../topics/"));
    }
}

#[cfg(test)]
mod review_tests {
    use super::*;
    #[test]
    fn every_lesson_problem_keeps_conclusion_and_link() {
        let content = (0..8)
            .map(|n| {
                format!(
                    "## 问题{n}\n- 有效方案：修复{n}，待验证\n{}\n\n",
                    "细节".repeat(200)
                )
            })
            .collect::<String>();
        let writes = plan(&Scope::Project("a".into()), "lesson.md", &content, "").unwrap();
        let index = &writes.last().unwrap().1;
        for n in 0..8 {
            assert!(index.contains(&format!("[问题{n}]")));
            assert!(index.contains(&format!("修复{n}，待验证")));
        }
    }
    #[test]
    fn relative_links_keep_original_targets_and_visible_text() {
        for (name, link, expected) in [
            ("MEMORY.md", "topics/existing.md", "../topics/existing.md"),
            (
                "adr/0001-choice.md",
                "../topics/existing.md",
                "../adr/../topics/existing.md",
            ),
            (
                "lessons/example.md",
                "evidence.md",
                "../lessons/evidence.md",
            ),
        ] {
            let line = format!("说明 [证据]({link}) 及 ![图]({link})\n");
            let content = format!("{line}{}", "证据\n".repeat(2100));
            let writes = plan(&Scope::Project("a".into()), name, &content, "").unwrap();
            assert!(writes[0].1.contains(&line.replace(link, expected)));
            assert!(writes[0].1.contains("["));
            assert!(writes[0].1.contains("!["));
            assert!(!writes[0].1.contains("<!--"));
        }
    }
}

/// 保持普通内联链接目标语义，仅重定位目标，可见文字不变。
/// Args: name: 原文路径；chunk: 原文切片；fence: 围栏状态。
/// Returns: 安全搬移正文。Raises: 复杂引用、局部锚点或无法证明安全时 OverBudget，保留草稿。
fn preserve_links(
    name: &str,
    chunk: &str,
    fence: &mut Option<(char, usize)>,
) -> Result<String, MemoryError> {
    let mut output = String::new();
    let parent = name.rsplit_once('/').map(|(p, _)| p);
    for line in chunk.split_inclusive('\n') {
        let trimmed = line.trim_start();
        if let Some((symbol, count, tail)) = fence_marker(line) {
            if let Some((active, length)) = *fence {
                if symbol == active && count >= length && tail.trim().is_empty() {
                    *fence = None;
                }
            } else {
                *fence = Some((symbol, count));
            }
            output.push_str(line);
            continue;
        }
        if fence.is_some() {
            output.push_str(line);
            continue;
        }
        if (line.starts_with("    ") && line.contains("]("))
            || (line.contains('<') && (line.contains("href=") || line.contains("src=")))
        {
            return Err(MemoryError::OverBudget);
        }
        if line.contains("][") || trimmed.contains("]:") {
            return Err(MemoryError::OverBudget);
        }
        let mut rest = line;
        let mut rendered = String::new();

        while let Some(start) = rest.find("](") {
            rendered.push_str(&rest[..start + 2]);
            rest = &rest[start + 2..];
            let end = rest.find(')').ok_or(MemoryError::OverBudget)?;
            let destination = &rest[..end];
            if destination.starts_with('#')
                || destination.contains(['(', '<', '>', '\n', '\r'])
                || destination.chars().any(char::is_whitespace)
                || line.contains(['`', '\\'])
            {
                return Err(MemoryError::OverBudget);
            }
            if !destination.contains(':')
                && !destination.starts_with('/')
                && !destination.is_empty()
            {
                if let Some(parent) = parent {
                    rendered.push_str(&format!("../{parent}/{destination}"));
                } else {
                    rendered.push_str(&format!("../{destination}"));
                }
            } else {
                rendered.push_str(destination);
            }
            rest = &rest[end..];
        }
        rendered.push_str(rest);
        output.push_str(&rendered);
    }
    if fence.is_some() {
        return Err(MemoryError::OverBudget);
    }
    Ok(output)
}
#[cfg(test)]
mod link_boundary_tests {
    use super::*;
    #[test]
    fn unsupported_markdown_preserves_draft_by_rejecting_plan() {
        for syntax in [
            "[anchor](#heading)",
            "[ref][target]\n[target]: evidence.md",
            "[outer [inner]](evidence.md)",
            "[inline `code`](relative.md)",
        ] {
            assert!(
                matches!(
                    plan(&Scope::Project("a".into()), "MEMORY.md", syntax, ""),
                    Err(MemoryError::OverBudget)
                ),
                "{syntax}"
            );
        }
    }
    #[test]
    fn absolute_links_are_unchanged() {
        let mut fence = None;
        let text = "[web](https://example.invalid/page#anchor) ![image](/root/image.png)\n";
        assert_eq!(
            preserve_links("adr/0001-choice.md", text, &mut fence).unwrap(),
            text
        );
    }
}
#[cfg(test)]
mod atomic_review_tests {
    use super::*;
    #[test]
    fn normal_inline_label_never_crosses_files() {
        let title = "b".repeat(4000);
        let text = format!(
            "{}\n[{title}](evidence.md)\n{}",
            "a".repeat(2400),
            "c".repeat(2400)
        );
        let writes = plan(&Scope::Project("a".into()), "MEMORY.md", &text, "").unwrap();
        assert!(
            writes
                .iter()
                .any(|(_, body)| body.contains(&format!("[{title}](../evidence.md)")))
        );
    }
    #[test]
    fn bounded_fence_is_atomic_and_its_link_example_is_unchanged() {
        for mark in ["```", "~~~~"] {
            let block = format!(
                "{mark}md\n[example](relative.md)\n{}\n{mark}\n",
                "x".repeat(6500)
            );
            let text = format!("{}\n{block}{}", "a".repeat(6000), "b".repeat(6000));
            let writes = plan(&Scope::Project("a".into()), "MEMORY.md", &text, "").unwrap();
            assert_eq!(
                writes
                    .iter()
                    .filter(|(_, body)| body.contains(&block))
                    .count(),
                1
            );
        }
    }
    #[test]
    fn separate_verification_line_remains_in_lesson_index() {
        let text = "## issue\n- conclusion: fix\n- verification: not verified\n";
        let index = plan(&Scope::Project("a".into()), "lesson.md", text, "")
            .unwrap()
            .pop()
            .unwrap()
            .1;
        assert!(index.contains("verification: not verified"));
    }
}

/// 识别最多三空格缩进的标准反引号或波浪线围栏。
/// Args: line: 原始行。Returns: 符号、长度及余部；非围栏返回 None。Raises: 无。
fn fence_marker(line: &str) -> Option<(char, usize, &str)> {
    let text = line.trim_start_matches(' ');
    if line.len() - text.len() > 3 {
        return None;
    }
    let symbol = text.chars().next()?;
    if !matches!(symbol, '`' | '~') {
        return None;
    }
    let count = text.chars().take_while(|c| *c == symbol).count();
    (count >= 3).then_some((symbol, count, &text[count..]))
}
/// 以链接整行及完整代码围栏为原子单元规划连续切片。
/// Args: text: 原始自动正文。Returns: 无重叠、无遗漏切片。Raises: 不闭合或模糊语法返回 OverBudget。
fn atomic_chunks(text: &str) -> Result<Vec<&str>, MemoryError> {
    let mut units = Vec::new();
    let mut position = 0;
    let mut fence = None;
    let mut block_start = 0;
    for line in text.split_inclusive('\n') {
        let end = position + line.len();
        if let Some((active, length)) = fence {
            if let Some((symbol, count, tail)) = fence_marker(line)
                && symbol == active
                && count >= length
                && tail.trim().is_empty()
            {
                units.push((block_start, end));
                fence = None;
            }
        } else if let Some((symbol, count, tail)) = fence_marker(line) {
            if symbol == '`' && tail.contains('`') {
                return Err(MemoryError::OverBudget);
            }
            fence = Some((symbol, count));
            block_start = position;
        } else {
            if line.contains('[') {
                if line.matches('[').count() != line.matches("](").count() {
                    return Err(MemoryError::OverBudget);
                }
                units.push((position, end));
            } else {
                let mut start = position;
                while start < end {
                    let rest = &text[start..end];
                    let boundaries = rest
                        .char_indices()
                        .map(|(i, _)| i)
                        .chain(std::iter::once(rest.len()))
                        .collect::<Vec<_>>();
                    let (mut lo, mut hi) = (0, boundaries.len() - 1);
                    while lo < hi {
                        let mid = (lo + hi).div_ceil(2);
                        if codync_mem::tokens::estimate(&rest[..boundaries[mid]]) <= 1400 {
                            lo = mid;
                        } else {
                            hi = mid - 1;
                        }
                    }
                    let next = start + boundaries[lo];
                    if next == start {
                        return Err(MemoryError::OverBudget);
                    }
                    units.push((start, next));
                    start = next;
                }
            }
        }
        position = end;
    }
    if fence.is_some() {
        return Err(MemoryError::OverBudget);
    }
    let mut chunks = Vec::new();
    let (mut start, mut end) = (0, 0);
    for (unit_start, unit_end) in units {
        if end > start && codync_mem::tokens::estimate(&text[start..unit_end]) > 1400 {
            chunks.push(&text[start..end]);
            start = unit_start;
        }
        end = unit_end;
    }
    if end > start {
        chunks.push(&text[start..end]);
    }
    Ok(chunks)
}

/// 提取围栏外大纲行并保留原文偏移，避免把代码示例当作问题或验证结论。
/// Args: text: 已验证原文。Returns: 原始偏移与行引用。Raises: 无。
fn outline_lines(text: &str) -> Vec<(usize, &str)> {
    let mut result = Vec::new();
    let mut offset = 0;
    let mut fence = None;
    for line in text.split_inclusive('\n') {
        if let Some((symbol, count, tail)) = fence_marker(line) {
            if let Some((active, length)) = fence {
                if symbol == active && count >= length && tail.trim().is_empty() {
                    fence = None;
                }
            } else {
                fence = Some((symbol, count));
            }
        } else if fence.is_none() {
            result.push((offset, line));
        }
        offset += line.len();
    }
    result
}

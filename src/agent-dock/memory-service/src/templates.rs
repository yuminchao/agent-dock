/// 生成固定 lesson.md 中文正文模板。
/// Args: 无。
/// Returns: 尚未写入磁盘的 Markdown。
/// Raises: 无。
pub fn lesson() -> String {
    "---\ndescription: 遇到相似问题时阅读项目踩坑记录\n---\n# 项目踩坑记录\n## 问题标题\n- 环境与版本：\n- 现象与触发条件：\n- 根因及证实状态：推测\n- 失败尝试：\n- 有效方案及验证结果：待验证\n- 来源：\n".into()
}
/// 生成提议状态 ADR；编号的原子分配由 Store 完成。
/// Args: number: 编号；title: 标题，换行会转为空格。
/// Returns: 尚未写入磁盘的 Markdown。
/// Raises: 无。
pub fn adr(number: u32, title: &str) -> String {
    format!(
        "---\ndescription: 调整对应架构或技术选型前阅读\nstatus: proposed\n---\n# ADR-{number:04} {}\n## 日期与来源\n## 状态\n提议\n## 背景\n## 候选方案\n## 最终决策\n## 选择与理由\n## 影响与取舍\n## 验证方式\n## 取代关系\n",
        title.replace(['\r', '\n'], " ")
    )
}

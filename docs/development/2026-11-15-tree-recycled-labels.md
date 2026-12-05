# Agent 和会话行刷新后显示错误标签

## 现象

用户反馈添加 Claude Code 后根节点显示“终端”，点击加号后会话显示“其他终端”。检查本机登记文件，最新 Claude Code 类型仍为 1，新增会话保存正确的 Agent 身份和“新建会话”名称，没有证据表明保存层将其改成普通终端。

## 复现与根因

此前控件回归测试验证了首轮 Agent 名称和会话名称，但后续 500 轮只检查选择和崩溃，没有逐行检查文字。新增混合节点测试：交替插入“终端”根节点、Codex 或 Claude Code 根节点及其会话、再加入“其他终端”；每轮通过 `ContainerFromNode` 精确检查根和子节点的实际文字。

旧 `ContentPresenter Content="{Binding Content}"` 模板在第 1 次回收重建后失败：子节点容器存在，但对应会话文字未正确呈现。增加消息循环等待后仍失败。其内容会影响呈现器的数据上下文，回收时不能可靠保持节点绑定。

改为独立的 `ContentControl` 绑定节点 Content，设置横向拉伸并关闭额外键盘停靠点。其他命名、CLI 启动、登记与会话身份逻辑不变。

## 验证

```powershell
# 旧模板复现，预期退出码 12。
pwsh -NoProfile -File tools/agent-dock/Test-TreeSelection.ps1 -RuntimeDirectory 'E:\java\agent-dock-builds\agent-area-codexfix-20261115-233717' -LegacyContentPresenter

# 新版真实运行库，预期所有行文字及 500 轮刷新、选择检查通过。
pwsh -NoProfile -File tools/agent-dock/Test-TreeSelection.ps1 -RuntimeDirectory 'E:\java\agent-dock-builds\agent-area-treefix-20261115-235040'
```

日志为 `obj/claude-tree-label-red.log`、`obj/claude-tree-label-green.log` 和 `obj/claude-tree-label-build.log`。旧模板的失败为 `RecycledLabels=FAIL Iteration=1`。新模板验证每轮 Agent 与会话各自容器的文字，同时保留加号居右、来源身份回调、子节点缩进、取消和重复选中的检查。

修复版完整目录：`E:\java\agent-dock-builds\agent-area-treefix-20261115-235040`，包含匹配 PDB，运行 DLL 与构建产物哈希一致。独立代码审查未发现本次修改的重要问题。完整应用中的实际鼠标／键盘交互尚未人工验收，不将独立控件测试表述为四种 CLI 的端到端验证。

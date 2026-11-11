# Agent Dock

基于 Windows Terminal 的原生工作台二次开发。设计、开发进度与验证记录使用中文；本文件描述开发中的项目，不表示最终验收完成。

## 目标与范围

- 左侧上区选择项目，下区只展示用户已添加的 Agent 及其会话；右侧复用原生终端与多窗格。
- 首期客户端为 Codex、Claude Code、OpenCode、DeepSeek Harness。Pi 按用户确认暂缓支持。客户端须本地安装，版本和正式扩展能力分别验证。
- 个人与项目两层长期记忆使用 Markdown，包括 `MEMORY.md`、主题笔记、`lesson.md` 和 ADR；提供独立总开关。
- SQLite 聊天历史与长期记忆分开，支持结构化消息、跨会话搜索、录制开关及删除。
- 除已批准的导航替换外保留 Windows Terminal 功能，按固定上游提交验收 SSH、配置、分屏、多窗口及其他原有能力。

## 开发构建

需要 Windows、VS 2026 的 C++／WinUI 工具、Windows SDK、.NET Framework 4.7.2 Targeting Pack、Rust 和 PowerShell 7.4 或更高版本。详细组件与已验证环境见 [Windows 构建说明](docs/development/windows-build.md)。

```powershell
pwsh -NoProfile -File tools/agent-dock/Build-Portable.ps1 -Configuration Debug -Portable
```

脚本构建原生程序和 Rust 服务，准备 DLL、合并资源、MCP 桥及适配资源。运行输出目录中的 `WindowsTerminal.exe`；必须保留完整目录，不能只复制单个 EXE。Release 构建可将 `Configuration` 改为 `Release`，最终交付仍须从指定目录重新构建与验收。

## 当前证据与限制

已有原生侧栏、记忆管理、聊天历史界面、服务进程与宿主桥的实现和测试。四种 CLI 的正式消息源、开场注入及生产调度仍在集成和复审；库测试、合成事件、本地模型探针、真实 CLI 与完整应用交互是不同证据，不能互相替代。GUI 点击、完整兼容清单和最终交付尚未全部通过。

最终完整源码目录为 `E:\java\agent-dock`，已在其中建立独立的已提交源码快照并保存原有文档。开发中的未提交改动仍须审查、提交后同步，再从目标目录构建与验收。代码目标仓库为 `https://github.com/yuminchao/agent-dock.git`；源码快照不表示已经推送或完成最终交付。

- [设计规格](docs/superpowers/specs/2026-11-07-agent-dock-design.md)
- [开发与验证状态](docs/development/implementation-status.md)
- [固定上游兼容清单](docs/development/windows-terminal-compatibility.md)
- [客户端兼容证据](docs/development/cli-compatibility.md)

## 来源

保留 Windows Terminal 上游历史和 MIT 许可。固定上游为 `cbc857bdf7749981890c5b561ee44ea31948bfb1`。记忆内核 codync-mem 的原始归档身份和本地改动分别记录在 `third_party/codync-mem/upstream-lock.json` 与 `LOCAL-PATCHES.md`，其原许可证随源码保留。dsh 历史 TUI 与兼容补丁的来源、许可证和已验证边界见客户端说明；不将当前 Web 启动器冒充终端版。

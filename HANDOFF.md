# Agent Dock 会话交接

## 2026-12-04 交接

正式交接已归档到 Trilium「知识库 / agent-dock / 交接 / 20261204-Agent Dock 会话交接」，笔记 ID 为 `FhSQwfOBJnDK`。

### 当前工作区与可用发行包

- 工作区为 `E:/java/agent-dock`，分支为 `codex/agent-dock`，基线提交为 `265200a25`。本地开发包含已修改和未跟踪文件。续接前运行 `git status --short`，保留现有工作区改动。
- 最近核验的 Windows x64 Release 便携包为 `E:/java/agent-dock-builds/releases/v0.1.6/AgentDock-v0.1.6-win-x64.zip`。ZIP 的 SHA-256 为 `AC75B2D3479923B5B26FFA707A23C32183AD0D99FF62AD5E184A03B7AE31C072`。已核对清单 443 个文件，并从解压目录成功启动应用。打包和分发测试通过，文件符号链接项因权限跳过。更新按钮待实机验证。该包早于下文的右键菜单和 OSC 修复。
- Codex Agent 右键「新建 Codex 对话」使用独立的 `codex app-server`，已有 Chat 可从侧栏恢复。普通终端和已有 CLI 会话使用 ConPTY。原生 Chat 与记忆注入验收见 Trilium《20261204-Codex 原生 Chat 与记忆注入验收》，笔记 ID 为 `fWT6iclOJzTa`。下方 12 月 3 日的 App Server 比较仅供回顾。
- v0.1.6 已内置主动记忆维护说明，首次初始化时会在交付结果前检查可长期复用的事实和经验，再按需调用 `edit_memory`。源码默认文案在 `src/agent-dock/memory-service/src/contract.rs`。本机 `%USERPROFILE%/.agent-dock/memory-instructions.md` 已同步，已有用户配置由应用保留。开场说明注入已验证，实际模型主动写入仍待用真实对话验证。

### 右键菜单与 Codex CLI 输入乱码

- 已调整项目、Agent、会话、标签页、终端和文本编辑右键菜单。图标位于文字左侧，常用操作靠前，结束、关闭和删除操作靠后。相关入口为 `TerminalPage.Dock.cpp`、`Tab.cpp`、`TerminalPage.cpp`、`TermControl.xaml` 和 `TextMenuFlyout.cpp`。
- 外部浏览器扩展未连接，Iconfont 下载未完成。本次保留仓库已有的 Iconfont 图标，缺项采用 WinUI 自带图标。
- 新建或恢复托管 Codex CLI 会话时，输入框偶发出现 `]10;rgb:cccc/cccc/cccc\\`。这是终端前景色查询回包的可见片段。连接创建时只对 Agent Dock 托管的 Codex CLI 设置 `suppressDefaultColorReplies`，`ControlCore` 据此过滤自动生成的 OSC 10 和 11 回包。普通终端仍响应颜色查询。相关入口为 `TerminalPage.cpp`、`ConptyConnection.idl`、`ConptyConnection.cpp`、`ConptyConnection.h` 和 `ControlCore.cpp`。 [Orca 同类问题](https://github.com/stablyai/orca/issues/20820)
- 合并上述菜单和 OSC 修改后，Windows x64 Release 的 TerminalApp 构建通过。日志为 `%TEMP%/ad-context-menu-osc-build.log`。菜单显示、开新会话与恢复会话时的输入框、普通终端颜色查询均待实机复验。完成复验后再重新打包。

## 2026-12-03 交接

正式交接归档在 Trilium「知识库 / agent-dock / 交接 / 20261203-Agent Dock 会话交接」，笔记 ID 为 `GOn1N7Xrj8JZ`。

### 从哪个状态继续

- 工作区为 `E:/java/agent-dock`，分支为 `codex/agent-dock`，当前 HEAD 为 `265200a25`。本地还有大量已修改和未跟踪文件。继续前先看 `git status --short`，保留现有工作树和用户运行数据。
- 排查本轮 UI 改动使用 `E:/java/agent-dock/bin/x64/Release/WindowsTerminal/WindowsTerminal.exe`。该 Release 已构建并核验 43 项 XBF，包含最近会话排序和设置弹窗焦点改动。
- 最近生成的 ZIP 为 `E:/java/agent-dock-builds/releases/v0.1.4/AgentDock-v0.1.4-win-x64.zip`，包含更新代理和新版记忆 MCP 日志。ZIP 与包内 435 个文件已核验 SHA-256。该包早于本轮最后几次 UI 修改。
- GitHub `yuminchao/agent-dock` 的首发仍待完成。交接前查询 `ownrepo` 未返回分支或版本标签。发布按 `AGENTS.md` 执行，先确认用户审阅过的首发源码范围与实测结果，再推送对应提交，从干净工作树重新打包。发布后下载 ZIP 并复核 SHA-256。

### UI 行为与待复验项

- 「最近活跃会话」标题以「项目名 · 会话名」显示，项目按名称排序。组内按当前终端打开的先后顺序排列，切换焦点不重新编号。会话行按 WinUI 当前容器对应的树节点重新绑定内容，用于修复偶发显示成 Codex 分组的问题。入口在 `TerminalPage.Dock.cpp`、`DockSessionController.cpp` 和 `DockTreeView.h`。
- Agent 分组的聊天和编辑 SVG 跟随主题前景色。右侧依次为编辑图标和常驻折叠箭头。混合树重排、颜色绑定、位置断言通过，完整树回归停在既有选中样式断言，退出码 72。仍需桌面复测连续点击最近会话和长时间悬停。
- 新建和恢复会话会在右侧显示加载状态。可重试的错误显示「重试」。过期启动请求按当前操作判断是否交接焦点。真实客户端连续切换仍待验证。
- 设置文本框无法输入的排查已加入弹窗期间的终端焦点保护。61 项会话控制器测试通过。原生 `-Views` 探针在设置宽度检查后超时，真实键盘输入仍需验证。优先打开「设置与工具 → SSH」或「更新」，检查字母、数字及中文输入法。探针日志在 `obj/settings-keyboard-20261203-78aee7fc4135465bac8114e5caefaa37/views.log`。
- 更新页支持 HTTP 代理 IP 和端口。检测和下载共用代理，强制更新把经校验的新版解压到独立目录。代理连通性已测，真实 GitHub 匿名查询曾限流。

### 共享记忆与日志

- 主日志为程序目录的 `logs/agent-dock.log`，时间为 UTC。新版 MCP 桥另写 `logs/memory-mcp/*.jsonl`，记录 7 个工具的完整请求与实际响应，附项目 ID、会话 ID、实例代数、时间和请求 ID。按这几个字段关联，不向交接材料复制记忆正文。修改入口是 `src/agent-dock/mcp-bridge/src/main.rs` 和 `src/agent-dock/cli-runtime/common/resources.mjs`。
- 用户提供的 `C:/Users/NUC/Downloads/agent-dock.log` 覆盖 12 月 3 日 10:37–17:38 北京时间。5 次 Codex `SessionStart` 中 4 次读取成功，并通过 `additionalContext` 返回含 `edit_memory` 的维护规则。4 次均无个人摘要、项目摘要或主题，服务日志只有 `memory.opening`。主日志能确认钩子返回，最终模型请求尚无对应证据。
- 15:05 那次返回 `NativeBindingMismatch` 和 `no-context`。入口在 `src/cascadia/TerminalApp/DockStructuredCapture.h`。该错误码用于多项身份校验，现有日志未定位到具体条件。用同项目、同会话的 MCP JSONL 核实实际读写，关注 `memory.edit` 的请求和响应。聊天历史保存事件独立于记忆写入。
- MCP 桥 22 项测试和四客户端启动配置 23 项测试通过。实进程测试确认 7 个工具可记录完整输入及实际返回。真实客户端的「写入 → 恢复 → 读回」仍需一次闭环复验。

### Codex App Server 方案比较（历史）

- 当前讨论停在方案比较，默认生产入口仍走 Windows Terminal 托管的 Codex TUI。保留 Windows Terminal 承载其他 Agent、普通终端和 SSH。可先做独立 Codex 入口验证协议闭环。
- 仓库已有 `src/agent-dock/cli-runtime/clients/codex-app-server.mjs` 的 stdio JSONL 连接层。本机 Codex CLI `0.172.0` 生成的协议中，`thread/start` 和 `thread/resume` 均接受 `developerInstructions`。实现前对实际目标版本重新生成 schema，检查恢复时的字段生效和已有会话兼容性。
- 验证顺序为新建线程，记录返回的 `thread.id`，绑定项目和本地会话，提交规则与记忆，使用受控模型请求验证实际传递，再验证 MCP 写入、恢复和读回。要替换默认 TUI，还需处理输入、流式输出、审批和取消。[Codex App Server 官方文档](https://learn.chatgpt.com/docs/app-server)

## 2026-11-29 历史交接记录

交接日期：2026-11-29（北京时间）。工作区 `E:/java/agent-dock`，分支 `codex/agent-dock`，基线提交 `265200a25`。当前功能包含大量已修改和未跟踪文件。接手从这份工作树继续，基线提交本身不包含这些变更。

## 当前可运行版本

- 最新便携包在 `E:/java/agent-dock/obj/dock-periodic-sync-portable/WindowsTerminal.exe`。目录名沿用定时同步版，内部已更新终端行点击修复。Release 的 `TerminalApp.dll` 与便携包内文件 SHA-256 一致。
- 历史包已移到 `obj/archived-runtime-versions`，各包原有设置和日志随包保留。此次移动尚未释放磁盘空间。
- 主日志为 EXE 同级 `logs/agent-dock.log`，时间为 UTC。日志级别由 EXE 同级 `config.ini` 的 `[logging] level` 控制，修改后重启。排查时按 operation/request ID、项目、Agent、原生会话 ID 和中文会话标题关联。

## 当前工作台

- 首页展示居中 Logo、最近项目及最近会话。项目侧栏支持固定项目、搜索与项目切换。设置弹窗宽度为父窗口的 70%，左侧使用列表菜单。SSH 可保存命名连接并从新建菜单选择，支持密码或密钥。终端和 SSH 分别使用窗口级分组，切换项目时仍保留。
- 生产入口目前仅开放 Codex，见 `src/cascadia/TerminalApp/DockAgentPolicy.h`。Codex 以实际 CLI 能力探测代替固定版本门槛。首次添加自动同步并默认选中排序第一条会话。手动入口为 Agent 右键「同步会话」。应用内每 30 秒同步最近激活窗口的当前项目和 Agent，同源同步仍在进行时跳过本轮。
- Codex 目录兼容 `CODEX_HOME` 及指向其他盘符的 Home 符号链接。侧栏按最后更新时间降序排列，缺失时用创建时间。同步流程按原生身份关联草稿与导入项，Codex 未持久化的空草稿在退出时清理。任一 Agent 的会话超过 10 条时可展开和收起，选中态覆盖整行。
- 终端标题行已绑定点按到现有标签切换逻辑，标题和行内空白均可命中。原生探针通过空白区域命中、键盘切换和选中态检查。测试进程未取得前台窗口，真实鼠标点击仍需人工复验。先打开两个普通终端，点第一个的标题及行内空白，确认前台内容和左侧选中态同时切换，再切换项目重复验证。

## Codex Hook、历史与记忆

- 流程入口为 `src/agent-dock/cli-runtime/clients/codex-launch.mjs`，`SessionStart` 经 `adapters/codex/hook-mcp.mjs` 转发开场请求，`Stop` 用于会话元数据发现。宿主在 `DockStructuredCapture.h` 验证来源及 transcript，正文增量采集由 `DockTranscriptSinks.h` 负责。开场失败时按 hook 转发、宿主绑定、记忆读取三个阶段查日志。
- 个人共享和项目记忆使用本地 Markdown。路径分别为 `~/.agent-dock/shared-memory/` 和 `~/.agent-dock/workspaces/<项目 ID>/memory/`，聊天历史走独立服务。`memory_contract`、`memory_read_raw` 和带版本校验的 `edit_memory` 已接入 MCP。用户已确认手动调用 `edit_memory` 可以写入。排查真实会话开场时分别验证钩子触发、摘要返回与模型请求收到上下文。进一步设计见 Trilium《20261125-无独立模型依赖的三层记忆架构设计》，笔记 ID `dJ7NHPRV18QG`。
- 2026-11-25 的偶发 `prepare_exception` 缺底层异常证据。已修复可复现的一条冲突路径，每次启动使用 GUID 私有目录，避免重启后实例代次重用撞上遗留目录。新故障先查 `prepare-exception`、`wil-failure` 及对应 CLI 请求。旧故障日志见 `E:/java/agent-dock-builds/sidebar-project-chat-20261125/logs/agent-dock-2026-11-25-10012.log`。

## 接续方向：DeepSeek Harness

Trilium《20261129-Codex接入基线与DeepSeek Harness适配规范》，笔记 ID `amhhOx4NIZKO`。其中列有 10 项功能基线、6 个 CLI 操作、原生事件、历史和记忆接口，以及逐项适配器和验收矩阵。

1. 确定目标 DSH 发行版本、交互入口及 TUI 前端版本。仓库已有 `AgentKind::Dsh`、driver 路由、启动、目录、事件和记忆适配代码，现状锁定旧版 0.0.1 TUI。按选定发行版实测 `--help`、配置层和精确恢复，再决定如何更新适配器。
2. 验证 Windows x64 上的交互启动、项目隔离、目录时间字段、空会话、精确恢复及同步。复用 `DockCliRuntime`、`DockSessionController` 和 ConPTY。
3. 验证可信事件、开场摘要、历史采集及 MCP 记忆读写，最后跑 Codex 和 DSH 共存的便携包验收，再考虑开放生产入口。

## 验证记录

| 范围 | 结果与证据 |
| --- | --- |
| 定时同步 | 60 项会话控制器测试全部通过。真实 30 秒后台任务通过测试 CLI 导入新会话。工作台套件 11 项通过、2 项 CLI 引导测试失败，两项均在改动前版本复现。详见 `obj/dock-periodic-sync-{controller,workbench,baseline-bootstrap,baseline-path}.log`。 |
| 原生窗口 | Release 构建与 `--views` 探针通过。探针日志 `obj/archived-runtime-versions/dock-terminal-click-probe/click-final.log`。实际鼠标点击待复验。 |
| 适配器与协议 | 60 项 Codex、DSH 和共享 CLI 协议 Node.js 测试通过。目标 DSH 版本的 Windows 真机交互、历史及开场记忆待验收。 |

续接时保留用户项目、历史和运行数据。代码修改前读 `C:/Users/NUC/.codex/rules/coding.md`。交付文档按项目、分类及日期标题存入 Trilium。此文件是工作区的续接入口。

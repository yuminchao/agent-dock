# Agent Dock CLI 与记忆集成实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 将四种本地 CLI、原生终端和文件记忆服务连接起来，交付可编辑记忆页面与自动提炼功能。

**当前执行顺序（2026-11-13 用户修订）：** 先完成 Task 3 Codex 与 Task 4 Claude Code，连同工作台、记忆、历史和原生兼容基础推进首批交付。Task 5/6 的现有代码保留，未通过的后续客户端验收不冒充完成；Pi 暂缓。任务复选框只依据相应范围的实际证据更新。

**Architecture:** 每种工具通过独立适配器生成启动配置并声明能力，运行原生交互式 CLI。MCP stdio 桥及正式插件／钩子连接本地记忆服务，宿主绑定作用域和身份；不从 ANSI 输出反推聊天，不向终端输入区伪造用户消息。

**Tech Stack:** 工作台的 C++/WinRT 与 XAML、本地 Rust 服务、stdio MCP JSON-RPC、各 CLI 正式扩展、兼容模型 API、Cargo／上游原生测试。

**Spec:** `docs/superpowers/specs/2026-11-07-agent-dock-design.md`；依赖 `2026-11-07-agent-dock-workbench.md` 与 `2026-11-07-agent-dock-memory.md` 的接口。

## Global Constraints

- 所有设计文档必须使用中文编写。
- 除明确批准的导航界面替换外，保留 Windows Terminal 原有功能，并以固定上游版本建立兼容验收清单；SSH 配置与连接、完整 profiles、分屏、多窗口和布局恢复均须验收。
- 四种工具是支持添加的类型；本地安装且检测成功、用户添加后才展示。
- 一种工具“可启动”不代表“完整记忆支持”；能力以固定版本的真实验证结果为准。
- 普通终端默认不采集、不注入记忆，手动启动 agent 不自动改变归属。
- 个人记忆跨项目共享，项目知识仅当前 workspace；`lesson.md` 与 `adr/*.md` 纳入项目索引。
- 未配置模型时终端与手动记忆管理正常使用，自动提炼暂停。
- 结构化消息同时供独立聊天历史模块使用，按 `2026-11-07-agent-dock-history.md` 的事件契约分发；记忆和历史采集开关独立，普通终端／SSH 输出不伪装成聊天。
- 不覆盖用户已有 CLI 配置，不擅自关闭 CLI 原生记忆，不自动安装客户端。
- 不承诺撤回旧上下文，不以记忆开关代替操作系统隔离。
- 按工作台计划执行精确暂存与动态上海时间提交；代码、数据库修改分别遵循全局 coding.md、database-design.md。

---

## 总执行顺序与前置判定

先执行工作台任务 1—3；尽早执行本计划任务 1 的四种 CLI 可行性验证和记忆计划任务 1，避免 UI 完成后才发现基础接入不可行。两项通过后继续工作台任务 4、记忆计划任务 2—4，再执行本计划任务 2—9。仅发现缺少本地客户端时记录为缺失，可继续不依赖该工具的工作，但不能把该工具标记验收通过；若正式扩展无法实现要求，先向用户报告具体缺口并确认范围。

## 文件地图与稳定接口

C++ 新增文件位于 `src/cascadia/TerminalApp/`：`DockAdapter.h`、`DockAdapterRegistry.h/.cpp`、`DockMemoryClient.h/.cpp`、`DockMemoryPage.xaml/.idl/.h/.cpp`；修改 `TerminalPage.xaml/.h/.cpp` 与 `TerminalAppLib.vcxproj/.filters`。测试位于 `src/cascadia/LocalTests_TerminalApp/DockAdapterTests.cpp`、`DockMemoryClientTests.cpp`。

每种 CLI 的启动实现位于 `TerminalApp/DockAdapters/{Codex,ClaudeCode,OpenCode,Dsh}Adapter.h/.cpp`。支持文件位于 `src/agent-dock/adapters/{codex,claude-code,opencode,dsh}/`，每个包含 `capabilities.json`、`README.md`、`fixtures/` 和该工具实际要求的插件／配置资源。工具插件必须使用工具要求的语言及入口，不能仅靠同名伪插件宣称接入。

Rust 新建二进制 `src/agent-dock/mcp-bridge/`（Cargo.toml、Cargo.lock、src/main.rs、src/tools.rs、tests/tool_contract.rs）；记忆服务新增 `src/organizer.rs`、`src/model.rs`、`tests/organizer_contract.rs`；打包脚本为 `tools/agent-dock/Build-Distribution.ps1`，新增 `docs/development/acceptance.md`。

统一适配接口：

```cpp
struct Capabilities {
    bool resume, opening, read, write, structuredTranscript, liveRefresh;
};
struct ResumeRequest { std::wstring nativeId; };
struct TranscriptEvent {
    std::wstring eventId, workspaceId, clientId, sessionId, paneId;
    std::wstring nativeSessionId, messageId, role, text, operation;
    std::string contentBlocks; // UTF-8 JSON 数组，与 HistoryEvent.content_blocks 对应。
    uint64_t revision;
    int64_t occurredAtMs;
    bool quotedOrPasted, isFinal;
};
// 复用工作台计划中的 Client、Workspace、LaunchSpec、ProbeResult。
class DockAdapter {
public:
    virtual ~DockAdapter() = default;
    virtual Capabilities GetCapabilities() const = 0;
    virtual LaunchSpec BuildLaunch(const Client&, const Workspace&,
        const std::optional<ResumeRequest>&) const = 0;
    // 将可信插件事件解析为内部消息；未知事件返回空，不猜测文本。
    virtual std::optional<TranscriptEvent> ParseEvent(std::string_view json) const = 0;
};
```

能力文件包含固定 CLI 版本、发行版／包来源、支持的环境、启动／恢复／扩展机制、fixture 来源和实测日期。凭据、用户聊天不放入 fixture，合成测试数据必须注明。不在计划中编造尚未验证的 CLI 启动标志。

上述 TranscriptEvent 扩展为 history 计划定义的公共事件契约，新增 workspaceId、clientId、paneId、nativeSessionId、revision、operation、occurredAtMs、isFinal 和 contentBlocks。身份由宿主绑定；只有持久化成功才能生成历史消息引用。宿主事件路由分别检查历史与记忆开关并分发，两路故障互不传播。

## Task 1：固定四种 CLI 能力与可执行适配契约

**Files:** 创建 DockAdapter、Registry、DockAdapterTests 与四份 capabilities.json／README；创建 `docs/development/cli-capabilities.md`。

**Interfaces:** Registry 的 `Get(AgentKind)->const DockAdapter&`；能力缺口明确返回 false。structuredTranscript 为 false 时禁用该工具自动提炼，不自动读取其私有数据库。

- [ ] 用任务 3 的本地探测结果定位实际客户端，再读取其 `--help`／版本及官方插件文档。确认 Codex、Claude Code、OpenCode 的确切发行来源，以及 dsh 是 `deepseek-ai/deepseek-harness`。用户明确提供的客户端路径优先于同名包。
- [ ] 每种工具实际验证：在隔离配置目录及临时项目中启动交互模式、取得原生会话 ID、恢复、会话开始注入、记忆工具调用、结构化用户事件、运行中刷新。只读取 CLI 明确公开的扩展和数据接口。
- [ ] 对每种工具追加历史事件验证：用户／助手／工具角色、原生消息标识、流式顺序与完成标记、恢复后去重。不存在可靠数据时能力表标记历史不可采集；不得用终端画面补齐。
- [ ] 将版本、完整命令参数数组、扩展入口、证据路径写入能力文件；没有安装或没有正式入口时明确写原因并报告，不填“支持”。
- [ ] 增加注册测试，逐一检查四种首期 AgentKind 都有对应适配器，保留的 Pi 枚举不得作为已支持适配器；BuildLaunch 使用工作目录、不包含 shell 拼接的用户文本，普通终端不经过 Registry。执行工作台测试，先看到失败，再实现注册和基础启动。
- [ ] 若四种工具有能力缺口，生成可审阅的差异表后停止依赖该能力的实现；若满足要求，运行原生测试，提交标题“固定四种客户端版本与适配能力契约”。

## Task 2：stdio MCP 桥与作用域绑定

**Files:** 创建 mcp-bridge 工程与 tool_contract 测试；修改记忆服务 server.rs 接受宿主签发的短期会话能力。

**Interfaces:** 二进制 `agent-dock-mcp.exe` 以 stdio 提供 `memory_list`、`memory_read`、`memory_write`、`memory_delete`，将参数转为 memory-v1 协议。工具可选择 personal/project，不能指定 workspace ID 或 Actor。宿主通过受 ACL 保护的继承通道／单次句柄绑定身份，令牌不写入用户配置和命令行。

- [ ] 写协议测试，发送包含 `workspace_id:"other"` 的工具参数，断言 InvalidParams；memory.read 被关闭时断言返回工具错误 Disabled，无文件内容。
- [ ] 执行 `cargo test --manifest-path src/agent-dock/mcp-bridge/Cargo.toml --test tool_contract`，确认失败。
- [ ] 实现 MCP initialize、tools/list、tools/call 与 notifications 的正式协议，固定兼容版本；支持工具只暴露已实现方法。诊断写 stderr，stdout 仅 JSON-RPC；工具名称与四项签名记入 README。
- [ ] 实现宿主会话到命名管道连接的绑定和撤销；服务与桥断开时返回 Unavailable，不等待无限重试。作用域从宿主连接继承，不能由模型选择别的项目。
- [ ] 运行 bridge 的 fmt、clippy、test、release build，并验证 bridge 进程退出不杀死 CLI。提交标题“新增共享记忆工具桥与会话身份绑定”。

## Task 3：Codex 适配器

**Files:** 创建 CodexAdapter.h/.cpp 与 `adapters/codex/` 正式扩展资源；修改 DockAdapterTests。

**Interfaces:** 实现 DockAdapter；只使用任务 1 固定的 Codex 接口及参数，消息 eventId 用于去重，nativeId 用于恢复。

- [ ] 编写恢复、启动、注入、事件解析测试；输入 fixture 含用户消息、引用块及工具输出，只有真正用户事件生成 `role=user`，未知事件返回空。
- [ ] 运行工作台测试，确认启动与事件契约失败。
- [ ] 实现启动／恢复参数构造、正式记忆入口和 bridge 配置。会话开始读取两层摘要和索引；不能以所有笔记正文替代索引。对用户配置建立最小补丁及回滚副本，删除接入时只移除应用拥有的项。
- [ ] 在实际 Codex CLI 新会话查询个人记忆、项目 lesson、ADR，验证按需读取；同项目第二会话可见更新，另一项目不能看到项目条目。验证关闭记忆及恢复原会话；liveRefresh 不支持时显示新会话生效。
- [ ] 清理隔离测试配置、执行原生与服务测试，提交标题“接入 Codex 会话恢复与共享记忆”。

## Task 4：Claude Code 适配器

**Files:** 创建 ClaudeCodeAdapter.h/.cpp 与 `adapters/claude-code/` 扩展资源；修改 DockAdapterTests。

**Interfaces:** 实现 DockAdapter；使用任务 1 确认的会话钩子与 MCP 能力，不改变用户原生 auto-memory 设置。

- [ ] 写启动／恢复和可信用户事件测试，包含工具输出伪装为用户发言的反例；断言它不能作为 User 来源。
- [ ] 运行工作台测试确认失败。
- [ ] 实现正式钩子／MCP 接入与作用域配置，加载摘要和主题索引；用户原有 MCP 和 hooks 保留，新增配置可独立撤销。
- [ ] 在实际 CLI 验证创建与恢复、读取 lesson 与 ADR、同项目跨会话更新、跨项目隔离、关闭返回 Disabled；查看现有原生记忆设置未变化。
- [ ] 执行回归，提交标题“接入 Claude Code 会话与共享记忆”。

## Task 5：OpenCode 适配器

**Files:** 创建 OpenCodeAdapter.h/.cpp 与 `adapters/opencode/` 扩展资源；修改 DockAdapterTests。

**Interfaces:** 实现 DockAdapter；以固定发行版的正式插件事件解析为准，不假定所有 OpenCode 分支兼容。

- [ ] 写新建／恢复参数与插件事件 fixture 测试，覆盖结构化用户消息、助手消息、未知版本事件、重复 messageId。
- [ ] 运行工作台测试确认失败。
- [ ] 实现插件与 bridge 接入，确保插件在原生交互式终端运行时能获取事件；启动时摘要与索引注入，工具按需读写，重复事件只处理一次。
- [ ] 使用实际 OpenCode 验证个人／项目两层、lesson／ADR、跨会话更新、项目隔离及开关，退出后恢复原生会话 ID。
- [ ] 执行回归，提交标题“接入 OpenCode 会话与共享记忆”。

## Task 6：Pi 适配器（首期暂缓）

用户于 2026-11-08 明确确认 Pi 可以先不支持。本任务移出首期范围，不创建适配器或扩展资源，不运行 Pi 验收。任务编号保留供追溯；四种首期适配器为 Codex、Claude Code、OpenCode、dsh。持久枚举 Pi=3 保留，dsh=4 不变；已有 Pi 登记和历史可读取，新建会话入口禁用。

## Task 7：DeepSeek Harness 适配器

**Files:** 创建 DshAdapter.h/.cpp 与 `adapters/dsh/` 正式插件资源；修改 DockAdapterTests。

**Interfaces:** 实现 DockAdapter；任务 1 必须证明所选 dsh profile 存在可用终端交互方式，不能把浏览器页面替代右侧终端后宣称满足规格。

- [ ] 写 profile 启动、恢复及插件事件测试，覆盖 dsh 启动失败、配置缺失、原生用户事件和未知事件。
- [ ] 运行工作台测试确认失败。
- [ ] 按已核实 profile 实现启动与插件接入，读取摘要和索引，记忆工具经绑定通道访问服务，插件资源按会话／应用配置隔离。
- [ ] 在真实 dsh 终端会话验证恢复、个人与项目记忆、lesson／ADR、跨项目隔离和开关；如果没有符合要求的终端模式或正式扩展，记录证据并报告，不自造无头替代体验。
- [ ] 执行回归，提交标题“接入 DeepSeek Harness 会话与共享记忆”。

## Task 8：记忆管理页面与可控自动整理

**Files:** 创建 DockMemoryClient、DockMemoryPage、DockMemoryClientTests；新增 organizer.rs、model.rs、organizer_contract.rs；修改 TerminalPage 与工程登记。

**Interfaces:** DockMemoryClient 以 memory-v1 协议实现异步 `List/Read/Write/Delete/Versions/Restore/Export/SetEnabled`，写入携带 expected_version，超时十秒。服务 `Organizer::ingest(ctx,event)` 仅接收已验证的 TranscriptEvent；`run_due(now_ms)` 每个项目合并排队，空闲五分钟才提炼。`ModelClient::extract(input)->Result<Vec<Candidate>,ModelError>` 可替换为测试实现。

- [ ] 写客户端测试：服务不可用返回状态而非终止终端；版本冲突保留编辑草稿；关闭后 agent 被拒绝但管理页面可编辑。
- [ ] 写整理器失败测试，使用受控时钟及 fake ModelClient：4999 毫秒不调用、300000 毫秒调用；重复 messageId 不重复提炼；引用和工具输出不作为用户事实；开关关闭后在途候选不能提交。
- [ ] 运行原生测试与 `cargo test --manifest-path src/agent-dock/memory-service/Cargo.toml --test organizer_contract`，确认相应失败。
- [ ] 实现页面的个人／项目切换、摘要、主题笔记、lesson 与 ADR 分类、编辑、删除、版本恢复、导出、预算和状态。手动修改走 User 管理连接；切换项目时有草稿则先保存／放弃／取消。ADR 接受操作绑定用户动作，不信任模型的 accepted 字段。
- [ ] 实现兼容 API 与本地模型配置，凭据由 Windows Credential Manager 保存；云端首次启用前说明提炼输入内容。测试使用本地 mock endpoint，不向真实云端发送测试聊天。
- [ ] 整理器只读取开关开启期间已授权采集的消息片段，持久化处理游标。对候选检查来源、作用域、预算、手动保护及遗忘；自动生成 ADR 默认 proposed。摘要自动条目单次删除最多四分之一，超限细节移入主题笔记并保留入口链接，不能改写手动条目。
- [ ] 每个失败批次最多重试两次，间隔 1 秒、5 秒；并发模型请求限制为一。缺少模型／结构化来源显示暂停原因，关闭时取消队列并在提交前检查 generation。
- [ ] 运行全部相关测试，真实 UI 检查保存、冲突、删除、恢复、开关与服务崩溃后终端输入。提交标题“提供记忆管理与自动提炼”。

## Task 9：独立分发和整体验收

用户最终交付要求：编译成 EXE。分发成果必须含可启动 EXE 与必要 DLL／资源／内置服务目录，记录绝对路径和启动方式，并从该目录真实启动验收；不能只提供缺依赖的单文件或仅 MSIX。保留原生依赖和包身份要求时应明确随包启动步骤，不以原始上游基线产物代替已完成的 Agent Dock。

源码最终归集到 `E:\java\agent-dock`：先检查并保留该目录既有内容，复制完整 Git 源码树、文档、构建脚本和锁文件，排除用户凭据与开发缓存；保留版本历史或可核实的提交身份。不可把托管 worktree 的 `.git` 指针直接复制过去造成失效 checkout。最后从 E 盘目标目录执行构建并验证输出，不以仅在隔离开发目录构建成功替代交付验证。

最终代码提交目标为用户明确指定的 `https://github.com/yuminchao/agent-dock.git`。先只读检查远端 refs，使用独立目标 remote，不误推 microsoft/terminal。保留原有远端内容，不 force push；推送后核对远端提交 SHA 与 E 盘源码及构建产物一致。不得把凭据、执行缓存或真实聊天／记忆数据提交到仓库。

**Files:** 创建 Build-Distribution.ps1、docs/development/acceptance.md；修改上游 `src/cascadia/CascadiaPackage/` 中实际参与打包的项目与 manifest 配置，文件以固定 SHA 的构建链为准，禁止直接编辑生成产物。

**Interfaces:** 打包脚本输出可重复构建的开发测试包、Rust 服务与 bridge、插件资源、许可证及版本清单；应用标识与系统 Windows Terminal 区分，不能覆盖用户现有安装与数据。

- [ ] 构建前执行工作台、memory、bridge 的全部验证命令。Rust release exe 不依赖用户另装 Rust／Node 运行服务；各 CLI 仍由用户本地安装。插件自身运行时需求纳入对应客户端检测。
- [ ] 构建开发包，检查包内含服务、bridge、四种适配资源、开源声明；没有签名证书时只报告开发测试包，不宣称已发布正式安装包。部署不改用户默认终端设置。
- [ ] 以两个临时项目进行端到端验收，四种 CLI 分别执行以下用例，逐项记录版本、命令和结果：空列表添加、未安装拒绝、自动启动、新建与恢复、后台持续输出、普通终端、个人记忆共享、项目隔离、lesson 与 ADR、并发编辑、遗忘、开关、无模型、服务崩溃和应用重启。
- [ ] 对四种 CLI 运行完整状态表：启动、恢复、摘要、按需读、写、结构化事件、运行中刷新。未验证项保持未验证；需要范围变更时先报告，不能为通过验收修改证据。
- [ ] 执行独立 history 计划的数据库、搜索和四种开关组合测试，并在每个可采集的 CLI 中验证重连、流式消息、跨会话命中定位；历史失败时仍可操作终端和记忆页面。
- [ ] 完成 `docs/development/windows-terminal-compatibility.md` 的原版／改造版逐项对照，记录同一配置和操作下的结果。SSH 使用既有配置或专用测试主机验证，不改用户密钥／认证配置；未提供测试环境的项目保留未验证状态，不宣称全部兼容。
- [ ] 用带空格与中文的路径、Windows 原生客户端及 WSL 客户端分别检查路径和服务连通性。关闭应用有运行进程时取消／确认两条分支均验证。
- [ ] 输出测试包绝对路径、验证日志、已知限制与复现步骤，执行代码格式／静态检查后提交，标题“完成分发构建与工作台整体验收”。未经用户另行要求，不发布安装包到外部平台。

## 自查与规格覆盖

| 规格范围 | 负责计划与任务 |
| --- | --- |
| 原生终端、按项目动态添加及后台生命周期 | 工作台 1—4 |
| 四种 CLI 版本、真实能力与恢复 | 本计划 1、3—5、7 |
| 双层 Markdown、手动编辑、lesson／ADR、版本与遗忘 | 记忆 1—4；本计划 8 |
| 并发与崩溃恢复、正文优先、第三方数据库字段 | 记忆 1—2 |
| 作用域绑定、MCP、普通终端不注入 | 本计划 1—7；工作台 4 |
| 开关及在途提交、云端／本地模型、自动整理 | 记忆 4；本计划 8 |
| 原生 UI、包资源、Windows／WSL、端到端验收 | 本计划 8—9 |
| SQLite 聊天历史、消息去重、跨会话搜索、独立开关 | history 计划 1—3；本计划 1、9 |

执行者不得将计划中的测试代码或能力表当作已运行证据。实施进展与实际测试结果另记于 `docs/development/implementation-status.md`，未勾选项不能据此推定完成。

## 结构化来源接线的补充验收门槛

以下检查细化历史／记忆独立开关和在途撤销要求，不缩减四种 CLI 或最终工作台的验收范围。

- [ ] 宿主读取一个原生 transcript 批次前取得绑定服务实例、录制世代及会话删除世代的私有历史票据；批次中途删除或关闭后，剩余旧消息不能重新入库。关闭期间仍推进已观察位置，开启后不补采关闭期间的历史。
- [ ] 记忆在消息接收／读取前独立取得私有捕获票据；历史写入缓慢或失败不能推迟到重新开启后再取得新票。服务重启、不同通道、已消费票据及关闭／重开后的旧票均拒绝。
- [ ] 对插件延迟消息验证关闭／重开边界，结合受验证的来源时间与启用时间判断；不能仅用到达时的新世代把旧输入重新作为自动提炼来源。
- [ ] 临时 Busy／Unavailable 不能当成主动关闭而永久跳过 transcript；失败状态可见，重试保持原生消息身份并依靠幂等去重。不确定提交结果不能生成伪造的持久历史引用。
- [ ] 连续消息及来源重新登记不能将项目／会话显示名重置为内部 ID；覆盖用户重命名的回归用例必须失败后修复通过。
- [ ] 所有正式插件及 hook 的命名管道响应按完整字节帧严格解码 UTF-8，验证中文跨 chunk、截断和非法字节；不能用逐 chunk 字符串转换破坏记忆正文。

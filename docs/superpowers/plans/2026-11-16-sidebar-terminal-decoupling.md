# 侧栏与终端解耦、CLI 脚本及交互优化实施计划

> 执行说明：实施时使用 `superpowers:executing-plans` 或 `superpowers:subagent-driven-development`，逐任务验证；本文仅制定计划，不启动代码重构。

状态：执行中，实际证据见 `docs/development/sidebar-decoupling-progress.md`。日期：2026-11-16。

**目标：** 将侧栏改为只读投影和命令入口，通过统一会话协调模块管理一会话一个活动终端，并实现原生 CLI 脚本、六种状态图标、不可选 Agent 分组、上下拖动分隔线和首次安装引导。

**架构：** 侧栏、搜索和 `/resume` 提交同一套稳定身份命令；会话协调模块独占业务状态转换和登记提交；终端宿主独占原生标签／窗格和 ConPTY；分 CLI 脚本独占探测、目录、启动准备和安装策略。运行事件经身份和代次校验后更新投影，渲染不产生业务副作用。

**技术栈：** C++20、C++/WinRT、WinUI 2、Windows Terminal 原生 ConPTY、Node.js 24 ESM、PowerShell 7.4、TAEF。

**设计依据：** `docs/superpowers/specs/2026-11-15-sidebar-terminal-decoupling-design.md`，含 2026-11-16 的四项补充和六种图标确认。

## 一、全局约束和执行决定

- 文档、复杂方法及接口注释使用中文，遵循 `C:\Users\NUC\.codex\rules\coding.md`。
- 编码前重读仓库 AGENTS.md；公开提交和发布遵守 AI 政策。本计划不授权提交、推送、合并或安装第三方 CLI。
- 当前源码有多轮未提交改动；实施前记录原状和差异，不能用 reset、clean 或整文件替换丢弃已有功能。
- Agent 是虚拟分组，同项目同类型唯一；名称由类型产生。
- 新会话默认“新建会话”，原生 ID 不覆盖默认名称，实际 CLI 标题可更新。
- 一个会话同时最多有一个 opening、running、closing 或迁移中的有效实例。后台会话保留进程，非活跃会话按需恢复。
- 普通终端、Agent 会话终端、安装引导终端必须显式分类，不能因绑定稍晚而落入“其他终端”。
- 切项目和目录更新不启动 CLI、不关闭终端、不抢焦点；刷新 UI 不提交业务状态。
- 六种图标采用 24 DIP 固定区域、16 DIP 图标；进行中必须有可信 CLI 事件，不作输出文本推断。
- 首次安装必须经产品内明确确认；probe 只读，不自动安装、提权或登录。
- 保留旧登记读取兼容性；首期不修改 Rust 数据库表。若新增持久字段影响版本，先读数据库规则并独立评审迁移。

为避免执行时因非阻塞选择反复停顿，采用设计中的推荐方案：

1. 首期发行目标为当前已验证的 Windows x64；固定随包交付 Node.js 24.10.0，并记录来源、SHA256 和许可。不借 PATH 偶然命中运行时；更换版本需重新跑协议和四客户端测试。
2. 已运行会话在其他窗口时默认聚焦原窗口；移动到当前窗口是单独的原生操作。
3. `/resume` 首期保留已验证的精确命令输入和粘贴路径，不扩展历史回填、带参及未知编辑。文案明确范围。
4. 删除 Agent 沿用活动终端需先关闭的策略，不额外设计批量强制终止。
5. 单进程状态由一个串行调度队列持有；不得在 UI 线程等待脚本、磁盘扫描或 future。跨进程仍沿用既有登记持久化约束，不宣称新增分布式锁。

## 二、里程碑和依赖

| 里程碑 | 任务 | 交付和退出条件 |
|---|---|---|
| M0 基线与契约 | 1～2 | 旧版可回退；身份、状态、事件和脚本协议均有测试 |
| M1 可独立运行的 CLI 模块 | 3～7 | 四 CLI 具备分项能力、目录和新建／恢复准备；runner 有真实 TTY 验证 |
| M2 业务与宿主解耦 | 8～11 | 单一宿主、单一协调器和目录合并；三种导航入口无树节点依赖 |
| M3 新侧栏与安装引导 | 12～15 | 纯投影、不可选 Agent、图标、拖动及独立安装弹窗 |
| M4 整合交付 | 16 | 旧执行路径移除，发行目录与实际应用验收通过 |

依赖顺序：1 → 2 → 3 → 4／5／6／7；8 依赖 2、3；9 依赖 3～8；10 依赖 9；11 依赖 9、10；12～14 依赖 11；15 依赖 3～11；16 依赖全部。四 CLI 可分工，但改动共同协议时先串行完成契约调整，禁止多处各自定义协议。

每个任务均采用：先写必要的失败测试 → 确认失败原因 → 实现 → 运行针对性测试 → 更新记录。不是每个机械 UI 改动都添加源码字符串测试，真实控件问题必须通过实际渲染验证。

## 三、文件职责地图

下列新文件均在实施时创建，本次不创建生产代码。

| 文件／目录 | 责任 |
|---|---|
| `src/cascadia/TerminalApp/DockSessionContracts.h` | 无 XAML 的命令、身份、快照、事件及状态枚举 |
| `src/cascadia/TerminalApp/DockSessionState.h/.cpp` | 代次校验和纯状态转换、图标投影 |
| `src/cascadia/TerminalApp/DockCliRuntime.h/.cpp` | 调后台脚本、校验协议、管理启动计划和私有资源 |
| `src/cascadia/TerminalApp/DockTerminalHost.h/.cpp` | 原生标签、Pane、ConPTY、焦点和布局的唯一适配器 |
| `src/cascadia/TerminalApp/DockSessionController.h/.cpp` | 新建／激活／关闭／删除协调与实例预留 |
| `src/cascadia/TerminalApp/DockSessionCatalogCache.h/.cpp` | 分页目录、扫描代次、原生身份合并 |
| `src/cascadia/TerminalApp/DockSidebarPresenter.h/.cpp` | 快照转视图、行身份、展开与业务选中分离 |
| `src/cascadia/TerminalApp/DockSidebarLayout.h` | 侧栏高度比例和窗口限制的纯计算 |
| `src/cascadia/TerminalApp/DockAgentBootstrap.h/.cpp` | 检测／安装操作状态与添加等待者，不持有业务会话 |
| `src/cascadia/TerminalApp/DockBootstrapView.xaml/.h/.cpp/.idl` | 独立维护终端弹窗 |
| `src/agent-dock/cli-runtime/` | driver、runner、bootstrap、四类客户端与 Node 测试 |
| `src/cascadia/ut_app/Dock*Tests.cpp` | 模块接口、状态、并发交错及持久化测试 |
| `tools/agent-dock/TreeSelectionRegression.cpp` | 真实 WinUI 混合节点、文字、图标、布局、选择回归 |

所有新增 `.cpp` 与测试显式登记到 `TerminalAppLib.vcxproj` 和 `ut_app/TerminalApp.UnitTests.vcxproj`；新增 XAML／IDL 同时登记 Page、Midl 和过滤器条目，遵循现有 `DockSidebar` 模式。只 include 的纯头文件也登记项目，方便维护。

## 四、统一接口草案

接口由任务 2 固定，后续任务使用同一组名称，不在页面或脚本各写一套状态。

```cpp
// DockSessionContracts.h：以下声明均位于 agent_dock 命名空间。
enum class TerminalPurpose { AgentSession, NativeTerminal, AgentBootstrap };
enum class InstancePhase { Absent, Opening, Running, Closing, Exited, Failed };
enum class WorkPhase { Unknown, Idle, Busy };
enum class SessionIcon { Inactive, Starting, Active, Busy, Closing, Error };
enum class SessionAction { AddAgent, Create, Activate, Close, RemoveAgent, Refresh };
enum class HostEventKind { Opened, Focused, Exited, OpenFailed, Transferred, CloseCancelled };
enum class CliEventKind { NativeBound, TitleChanged, WorkStarted, WorkFinished };

struct SessionKey { std::wstring workspaceId, agentId, appSessionId; };
struct InstanceKey { std::wstring id; uint64_t generation; };
struct OperationContext { std::wstring operationId; SessionKey target; };
struct AgentRegistration { AgentKind kind; std::wstring configuredClientPath; };
struct SessionCommand {
    SessionAction action; OperationContext context;
    std::optional<AgentRegistration> registration;
};
struct SessionStatus {
    InstancePhase phase{InstancePhase::Absent};
    WorkPhase work{WorkPhase::Unknown};
    bool everOpened{}, pendingPersistence{}, nativeBound{};
};
struct OperationError { std::wstring code, stage, message; bool retryable{}; };
struct OperationResult {
    OperationContext context;
    bool ok{};
    std::optional<OperationError> error;
};
struct SessionView {
    SessionKey key; std::wstring name, nativeId;
    std::optional<InstanceKey> instance;
    SessionStatus status;
    uint64_t lastHostSequence{}, lastCliSequence{};
};
struct AgentView { std::wstring workspaceId, agentId, name; std::vector<SessionView> sessions; };
struct WorkspaceView { std::wstring id, name, path; std::vector<AgentView> agents; };
struct WorkbenchSnapshot {
    uint64_t revision{};
    std::vector<WorkspaceView> workspaces;
    std::optional<SessionKey> selectedSession;
};
struct HostEvent {
    HostEventKind kind; InstanceKey instance;
    uint64_t sequence{}; std::wstring operationId;
    std::optional<OperationError> error;
};
struct CliEvent {
    CliEventKind kind; InstanceKey instance;
    uint64_t sequence{}; bool sourceVerified{};
    std::wstring nativeId, title;
};
```

`agentId` 对应既有 `Client.id`；新契约明确名称，首期不改已有 JSON 的 `clientId` 字段。`SessionKey` 不允许以名称或标签索引替代。运行事件只凭完整实例代次和经登记的关联找到会话，不能由脚本自报 ID 直接授权。

模块接口：

```text
DockSessionState:
  ProjectIcon(SessionStatus) -> SessionIcon
  ApplyHostEvent(SessionView&, HostEvent) -> bool changed
  ApplyCliEvent(SessionView&, CliEvent) -> bool changed

DockCliRuntime:
  Probe(ClientRequest, CancelToken, callback<ProbeReply>)
  ListSessions(CatalogRequest, CancelToken, callback<CatalogPage>)
  Prepare(PrepareRequest, CancelToken, callback<PrepareReply>)
  DiscardPlan(launchPlanId)

DockTerminalHost:
  OpenManagedTerminal(OpenTerminalRequest, callback<OpenTerminalReply>)
  FocusTerminal(InstanceKey)
  RequestCloseTerminal(InstanceKey)
  FindTerminal(InstanceKey) -> InstancePhase
  OpenBootstrapTerminal(BootstrapTerminalRequest, callback<OpenTerminalReply>)
  Subscribe(callback<HostEvent>) -> subscription

DockSessionController:
  Submit(SessionCommand, callback<OperationResult>)
  Subscribe(callback<WorkbenchSnapshot>) -> subscription
  HandleHostEvent(HostEvent)
  HandleCliEvent(CliEvent)

DockSidebarPresenter:
  Render(WorkbenchSnapshot)
  ToggleAgent(workspaceId, agentId)
  ActivateSession(SessionKey)
  CreateSession(workspaceId, agentId)
```

`CancelToken` 封装共享原子取消标志；`subscription` 为 RAII 退订对象。callback 保证至多一次完成；跨线程结果由模块传回指定调度队列。`ClientRequest`、`CatalogRequest`、`PrepareRequest` 及对应 reply 是任务 3 的 JSON 契约在 C++ 中的显式结构，序列化只能在 `DockCliRuntime` 内完成。

命令校验按 action 区分：AddAgent 要求 workspaceId 和 registration；Create 要求 workspaceId／agentId；Activate／Close 要求完整 SessionKey；RemoveAgent／Refresh 不要求 appSessionId。不得为了省参数从 UI 当前项目推断缺失身份。新 Agent 的 agentId 由登记模块生成，取消的添加操作不能消耗为已登记对象。

脚本适配器结构的必需字段固定为：

```text
ClientRequest = {AgentKind kind, configuredPath}
ProbeReply = {ok, configuredPath, resolvedExecutable, version,
              capabilities{listSessions,newSession,resumeExact,identityEvents,titleEvents,gracefulExit}, error?}
CatalogRequest = {ClientRequest client, workspaceId, agentId, projectPath, cursor?, sourceRevision?}
CatalogEntry = {nativeId, title, projectPath, isSubagent}
CatalogPage = {ok, workspaceId, agentId, entries[], nextCursor?, complete, sourceRevision, errors[]}
PrepareRequest = {ClientRequest client, OperationContext operation, InstanceKey instance,
                  projectPath, mode:new|resume, nativeId?, privateResourceDirectory,
                  hostIntegration?:{hostPid,eventPipe,memoryPipe?}}
PrepareReply = {ok, launchPlanId?, configuredPath, resolvedExecutable, version,
                operationId, SessionKey, InstanceKey, error?}
```

返回值不含可以随意执行的脚本文本。plan 内容、消费登记和受控资源 manifest 在 `DockCliRuntime` 中管理；宿主只能消费已经登记的 plan ID。

实施补充契约：prepare 的宿主集成只包含本机公开管道与宿主 PID，固定 Node／bridge／hook 路径由发行根派生。installation-plan 返回确定性策略 ID 与类型化 InstallationStrategy（title、有效 HTTPS officialSource、scope=user、prerequisites、受限 manual/npm 步骤）；它不写资源、不使用业务 session/instance。cleanup-plan 保留原已登记 prepare 请求的 session、instance、scope、client 和 privateResourceDirectory，不需要 hostIntegration；具体删除必须再次核验 owned manifest。该前置补齐归入任务4A，已通过 Node15、TAEF12 和独立审查。

## 五、实施任务

### 任务 1：建立可回退基线和验证入口

**文件：** 新建 `docs/development/sidebar-decoupling-progress.md`、`tools/agent-dock/Test-SessionDecoupling.ps1`；读取既有构建脚本、项目文件及工作区差异。

- [x] 记录 `git status --short`、当前 HEAD、未提交文件清单和当前完整运行目录；只记录路径、哈希、时间及测试结果，不复制认证配置或对话正文。
- [x] 在文档内建立任务 1～16 的状态、决策和证据表。基线源自既有真实日志，同时重新执行当前必要测试确认可运行性，不把旧日志当本次结果。
- [x] 验证脚本支持 `-Stage Contracts|Runtime|Host|Controller|Sidebar|Bootstrap|All` 和 `-RuntimeDirectory`；每阶段检查对应产物存在，失败立即非零退出，零项测试视为失败。
- [x] 首版入口只聚合已有检查，后续任务增加对应阶段；不要提前运行不存在的测试类。

执行基线：

```powershell
git status --short
pwsh -NoProfile -File tools/agent-dock/Test-TreeSelection.ps1 -RuntimeDirectory 'E:\java\agent-dock-builds\agent-area-treefix-20261115-235040'
pwsh -NoProfile -File tools/agent-dock/Test-TerminalApp.ps1 -Selection "@Name='*DockStoreTests*'"
node --test src/agent-dock/adapters/dsh/session-catalog.test.mjs
```

**退出条件：** 有可运行的旧版本、明确保留的源码改动和独立日志目录；后续回归不能以“此前已通过”跳过。

### 任务 2：固定身份、状态和六种图标的纯逻辑

**文件：** 新建 `DockSessionContracts.h`、`DockSessionState.h/.cpp`、`ut_app/DockSessionStateTests.cpp`；登记生产和测试项目。

**消费／产出：** 按第四节声明建立契约；产出 `ProjectIcon`、`ApplyHostEvent`、`ApplyCliEvent`。现有磁盘枚举数值保持兼容，不直接扩展 `DockTypes.h::SessionState`。

- [x] 先写 `ExitedReturnsInactiveAndOldGenerationCannotChangeCurrent`、`BusyRequiresVerifiedCliEvent`、`SelectionDoesNotAffectStatusIcon` 三项测试。断言旧代次事件完全无效，正常退出映射 Inactive，不产生第七图标。

```cpp
SessionView row;
row.instance = InstanceKey{L"instance", 2};
row.status.phase = InstancePhase::Running;
CliEvent event{CliEventKind::WorkStarted, {L"instance", 1}, 1, true};
VERIFY_IS_FALSE(ApplyCliEvent(row, event));
event.instance.generation = 2;
event.sourceVerified = false;
VERIFY_IS_FALSE(ApplyCliEvent(row, event));
event.sourceVerified = true;
VERIFY_IS_TRUE(ApplyCliEvent(row, event));
VERIFY_IS_TRUE(ProjectIcon(row.status) == SessionIcon::Busy);
```

- [x] 运行新测试，确认缺少接口或状态转换导致失败，再实现完整代次、递增序号和可信来源判断。每会话保存最后接受的 host／CLI 序号；重复和逆序事件忽略。
- [x] 实现明确图标优先级：Failed → Error；Opening → Starting；Closing → Closing；Running 且可信 Busy → Busy；其余 Running → Active；Absent／Exited → Inactive。
- [x] 状态转换不读取 XAML、终端输出、CPU 或磁盘。运行状态与是否选中分别保存，加入静态无 XAML 头依赖检查。
- [x] 编译并运行 `DockSessionStateTests`，确认无失败且实际运行至少上述三项。

**退出条件：** 六图标含义唯一，假忙碌、旧实例退出和焦点变化均不能误改状态。

### 任务 3：建立统一脚本协议、运行时固定与 C++ 调用适配器

**文件：** 新建 `cli-runtime/protocol-v1.schema.json`、`protocol.mjs`、`driver.mjs`、`common/process.mjs`、`tests/protocol.test.mjs`、`tests/process.test.mjs`、`DockCliRuntime.h/.cpp`、`ut_app/DockCliRuntimeTests.cpp`；修改 `Build-Portable.ps1`、`Build-Distribution.ps1`、`Test-Distribution.ps1` 及许可导出规则。

**接口：** schema 完整定义 probe、list-sessions、prepare-new、prepare-resume、installation-plan、cleanup-plan 的请求和响应；C++ 对应 request/reply 结构在 `DockCliRuntime.h` 声明。

- [x] 协议测试先覆盖：错误版本、重复 JSON 键、超限输入、prepare-resume 缺 native ID、prepare-new 携带旧 native ID、bootstrap 请求混入 appSessionId。
- [x] 添加可直接执行的进程 fixture：使用当前 Node 启动 `tests/fixtures/echo-argv.mjs`，输出 `process.argv.slice(2)`。断言引号、中文、空格、百分号、反引号和 `$()` 仍是原参数，未执行任何命令替换。

```js
import test from 'node:test';
import assert from 'node:assert/strict';
import { validateRequest } from '../protocol.mjs';
test('resume rejects missing native identity', () => {
  const result = validateRequest({
    protocolVersion: 1, requestId: 'op-1', operation: 'prepare-resume',
    client: {kind: 'codex', configuredPath: 'C:/tools/codex.exe'},
    scope: {workspaceId: 'w', agentId: 'a', projectPath: 'E:/project'},
    session: {appSessionId: 's'}, instanceId: 'i',
    privateResourceDirectory: 'C:/temp/instance-i'
  });
  assert.equal(result.ok, false);
  assert.equal(result.error.code, 'MissingNativeSessionId');
});
```

- [x] 定义列表分页响应：`entries[]`、`nextCursor`、`complete`、`sourceRevision`、`errors[]`；只有末页完整成功才允许依据缺失项标记删除。目录条目含 nativeId、title、projectPath、isSubagent。
- [x] 进程模块用 `spawn(executable, argv, {shell:false})`，受控 cwd、环境增量、输出限制和取消。probe 5 秒、prepare 10 秒、目录每页 10 秒；响应 1 MiB 上限；CLI stdout 与 stderr 分离。
- [x] `DockCliRuntime` 只在后台运行 driver，严格解析单条响应，校验 requestId、scope、计划路径和代次；异常／超时回调至多一次，不泄漏任务。
- [x] 用注入的进程执行适配器测试超时、截断、迟到响应、错误 requestId 和取消，不通过 UI 测脚本解析。
- [x] 固定随包 Node 24.10.0 x64 的哈希与许可，缺失时返回 `RuntimeUnavailable`；打包脚本复制完整 `cli-runtime` 和运行时并核对清单，不执行全局安装。

验证：`node --test src/agent-dock/cli-runtime/tests/protocol.test.mjs src/agent-dock/cli-runtime/tests/process.test.mjs`，再运行 `DockCliRuntimeTests` 和发行目录检查。

**退出条件：** 不启动 UI 即可验证请求、取消和参数完整性；发行包不依赖开发机 PATH 的 Node。

### 任务 4：Codex 脚本适配器

**文件：** 新建 `cli-runtime/clients/codex.mjs`、`tests/codex.test.mjs`、`tests/fixtures/codex/`；复用现有 `adapters/codex` 钩子，迁移 `DockClientProbe` 和 `DockAgentLaunch` 中 Codex 分支。

**接口：** 每个 client adapter 导出 `probe(request, runtime)`、`listSessions(request, runtime)`、`prepare(request, runtime)`、`installationPlan(request, runtime)`。`runtime` 仅提供受控进程、文件、环境和时钟适配器，不提供 UI 对象。

- [x] 先写 fixture 测试：官方 npm shim 定位当前嵌套可选包和旧 vendor；真正原生 exe；缺文件；不把任意 `.cmd` 识别成官方 npm 入口。
- [x] 列表 fixture 覆盖同名跨项目、namespaced Windows 路径、子代理、坏行、标题索引、分页和取消；不把扫描中途失败当空目录。
- [x] 准备测试断言新建不带 resume，恢复只使用目标 native ID，argv 中引号不被改写；原登记路径和原生执行路径同时保留。

```js
// prepareResult 来自本任务 adapter 的受控 fixture 调用。
assert.equal(prepareResult.mode, 'resume');
assert.equal(prepareResult.expectedNativeSessionId, requestedNativeId);
assert.deepEqual(prepareResult.argv.slice(-2), ['resume', requestedNativeId]);
assert.notEqual(prepareResult.configuredClientPath, prepareResult.resolvedExecutable);
```

- [x] probe 只执行版本／能力检测；列表优先使用被检测版本支持的官方接口，否则复用受支持原生元数据读取，不静默扩大版本支持。
- [x] 钩子和 MCP 配置由固定资源生成到实例私有目录，保留原有用户配置与环境；脚本不允许模型提供历史写入身份。
- [x] 运行 `node --test src/agent-dock/cli-runtime/tests/codex.test.mjs` 和已有 Codex adapter 测试；记录本机版本、原生入口、真实只读列表及 Prepare 结果。

**退出条件：** npm shim 参数引号失败有真实回归覆盖，精确恢复不回退新建。

### 任务 5：Claude Code 脚本适配器

**文件：** 新建 `cli-runtime/clients/claude-code.mjs`、`tests/claude-code.test.mjs`、`tests/fixtures/claude-code/`；复用 `adapters/claude-code/hooks`，迁移 C++ Claude 特定准备。

**消费／产出：** 与任务 4 相同 adapter 接口；产出 Claude 分项能力和原生启动计划，不复用 Codex 的 ID 格式验证。

- [x] 先测试新建 `--session-id`、恢复 `--resume` 两种 argv；能力不支持预指定 ID 时，新建保持 pending-native，必须等待正式身份事件。
- [x] 枚举只接纳项目主会话；测试自定义标题、摘要标题、只存在 ID、跨项目、子代理和损坏 transcript。
- [x] 入口按实际已验证版本裁定：2.1.283 原生及官方 npm shim 均指向 `bin/claude.exe`，已覆盖；旧 `cli.js` 返回明确不支持，未用带参数字符串交给 cmd。后续支持旧 Node 版需另补解释器和版本验证。
- [x] 私有 hook 配置复用现有实现，并断言 UserPromptSubmit／SessionStart 的正文、原生身份及权限处理没有被协议替代或放宽。
- [x] 运行 `node --test src/agent-dock/cli-runtime/tests/claude-code.test.mjs src/agent-dock/adapters/claude-code/hooks/forward.test.cjs`；真实本机只做版本／准备验证，不用安装或登录来让测试通过。

**退出条件：** Claude 类型和默认名称不受进程标题影响；缺少可靠 busy 事件时明确报告不支持任务状态，投影维持 Active。

### 任务 6：OpenCode 脚本适配器

**文件：** 新建 `cli-runtime/clients/opencode.mjs`、`tests/opencode.test.mjs`、`tests/fixtures/opencode/`；复用 `adapters/opencode/plugin.mjs`、`prepare-config.mjs`。

- [x] 新建／恢复准备测试验证 `--session <exact-id>`、配置合并及插件路径；不得启动 SDK 服务进程就宣称交互终端可用。
- [x] 根据被探测版本选择正式会话接口或只读 SQLite 后备。SQLite 必须只读打开并只查询元数据，schema 不匹配返回 `UnsupportedMetadataSchema`。
- [x] 测试目录分页、归档、子会话、project directory、busy／idle 官方事件与消息 ID 所属，排除跨项目和跨会话事件。
- [x] 目录读取、Prepare 和后续插件事件分别取消与释放资源；插件失效不能使普通终端关闭或错误地写入旧会话。
- [x] 运行 `node --test src/agent-dock/cli-runtime/tests/opencode.test.mjs src/agent-dock/adapters/opencode/plugin.test.mjs src/agent-dock/adapters/opencode/opening.test.mjs`。

**退出条件：** 原生身份、标题和任务状态有分开的能力和证据；目录失败不影响已运行终端。

### 任务 7：dsh 脚本适配器

**文件：** 新建 `cli-runtime/clients/dsh.mjs`、`tests/dsh.test.mjs`；复用 `adapters/dsh/session-catalog.mjs`、`runtime-merge.mjs` 和 `source-plugin.mjs`，将重复目录实现合并。

- [x] 先测试 TUI 帮助契约，拒绝 Web 启动器或未包含受支持恢复能力的入口；profile 参数按实际版本探测产生。
- [x] 使用真实独立 zstd 首帧 fixture，后面附损坏正文，断言列表仅读元数据。覆盖项目隔离、原生 ID、子代理、缓存 identity witness 和旧缓存失效。
- [x] 准备恢复时保留完整 `session-...`／`main-session-...` ID，不截成 UUID；配置合并只影响本实例。
- [x] 原生目录缺失、Node 运行时不支持、解压超限、取消分别报告，不把错误解释为没有历史。
- [x] 运行 `node --test src/agent-dock/cli-runtime/tests/dsh.test.mjs src/agent-dock/adapters/dsh/session-catalog.test.mjs src/agent-dock/adapters/dsh/source.test.mjs`，记录真实目录只读发现证据。

**退出条件：** dsh 与其他三个客户端共享协议，不依赖 UI 或专用 C++ shell 分支。

### 任务 8：稳定 runner、启动计划和原生终端宿主

**文件：** 新建 `cli-runtime/runner.mjs`、`common/resources.mjs`、`tests/runner.test.mjs`、`DockTerminalHost.h/.cpp`、`ut_app/DockTerminalHostTests.cpp`；修改 `TerminalPage.cpp`、`TabManagement.cpp`、`TerminalPaneContent` 的宿主接线。

**接口细化：**

```text
OpenTerminalRequest = {purpose, SessionKey?, InstanceKey, operationId,
                       launchPlanId, ownerWindowId, placement}
OpenTerminalReply   = {ok, InstanceKey, terminalId?, error?}
BootstrapTerminalRequest = {bootstrapId, generation, scriptPlanId, ownerWindowId}
```

- [x] runner 测试先验证 planVersion、scope、instance、代次不一致、重复消费、链接资源目录和 argv 字符完整性。计划只从受控文件读取，交互 stdin 原样交给 CLI。
- [x] 实现 runner `spawn(...,{stdio:'inherit',shell:false})`，子进程退出／信号传播和私有资源清理。计划只准备、不自行后台启动第二份 CLI。
- [x] 宿主测试用受控连接工厂替代实际 CLI，覆盖 Opening 重复调用只建一次、Focus 不建进程、关闭取消、进程退出和跨窗口迁移不重启。
- [x] 将 `_OpenNewTab`、Pane 查找及焦点操作包装为宿主实现。Open 在发布成功前建立 purpose／instance 关联，临时标签不显示为“其他终端”。创建失败只清理本实例拥有的标签及进程。
- [x] terminal events 在宿主指定队列按序发布；记录真实根句柄与子进程关系，不接受脚本自报 PID 授权。
- [x] 用受控本地原生 CLI fixture 在真实 ConPTY 验证 TTY、交互输入、退出码、runner 无输出污染；测试创建的进程由测试自身清理。

验证：`node --test src/agent-dock/cli-runtime/tests/runner.test.mjs`、`DockTerminalHostTests`、既有 `DockLayoutRestoreTests`、ConPTY 输入收据和迁移回归。

**退出条件：** 同一实例的原生对象只有宿主可访问；控制脚本不吞用户 stdin，普通终端行为不变。

### 任务 9：统一会话协调器与实例预留

**文件：** 新建 `DockSessionController.h/.cpp`、`ut_app/DockSessionControllerTests.cpp`、`ut_app/DockSessionTestRig.h`；复用 `DockLifecycle`、`DockStore`，新增必要的只读快照／显式提交接口。

**测试适配器：** `DockSessionTestRig` 提供内存登记、可暂停完成回调的 CLI、记录 Open／Focus／Close 次数的终端宿主及可手动推进的串行队列。方法固定为 `AddWorkspace`、`AddAgent`、`AddHistoricalSession`、`Submit`、`Drain`、`CompletePrepare`、`CompleteOpen`、`EmitHostEvent`、`ReadSnapshot`；计数为 `prepareCount/openCount/focusCount`。

- [x] 先写 `RepeatedActivationSharesOpeningInstance`、`CreateKeepsSourceAfterWorkspaceChanges`、`PersistenceFailureDoesNotStartSecondProcess`、`StaleExitCannotStopNewGeneration`。

```cpp
DockSessionTestRig rig;
const auto workspace = rig.AddWorkspace(L"项目");
const auto agent = rig.AddAgent(workspace, AgentKind::ClaudeCode);
const auto session = rig.AddHistoricalSession(workspace, agent, L"native-id");
rig.Submit({SessionAction::Activate, {L"op-1", session}});
rig.Submit({SessionAction::Activate, {L"op-2", session}});
rig.Drain();
VERIFY_ARE_EQUAL(size_t{1}, rig.prepareCount);
rig.CompletePrepare();
rig.Drain();
VERIFY_ARE_EQUAL(size_t{1}, rig.openCount);
rig.CompleteOpen();
rig.Drain();
const auto focusBefore = rig.focusCount;
rig.Submit({SessionAction::Activate, {L"op-3", session}});
rig.Drain();
VERIFY_ARE_EQUAL(size_t{1}, rig.openCount);
VERIFY_ARE_EQUAL(focusBefore + 1, rig.focusCount);
```

- [x] Submit 在队列内检查稳定身份和 Agent 唯一性；创建记录和实例预留先于异步 Prepare，操作上下文在 await 后不重新取当前项目。
- [x] 相同 operationId 返回同一结果；不同 Create 操作可创建不同会话，同一 Activate 在 Opening 时合并。Closing／迁移中返回明确结果，不能开第二份。
- [x] Prepare、Open、绑定、持久化分别处理；运行后保存失败保留实例并显式重试提交，不在 render 时保存。不确定是否启动时先协调宿主，禁止盲目再次 new。
- [x] 删除 Agent 保留原生文件，拒绝活动／迁移中的实例，清理登记后发布快照。侧栏不直接调用 DockStore 保存。
- [x] 操作结果、快照与选择发布统一在队列中排序；callback 只完成一次，失败不能触发“完成后再次自动新建”。
- [x] 运行 `DockSessionControllerTests` 和旧 `DockStoreTests`，确认记录兼容、失败回滚与后台状态保留。

**退出条件：** 业务状态唯一持有者出现，核心测试走生产入口，新增代码不需要 XAML 才能测。

### 任务 10：目录缓存、身份合并和标题／任务事件

**文件：** 新建 `DockSessionCatalogCache.h/.cpp`、`ut_app/DockSessionCatalogCacheTests.cpp`；修改 `DockSessionCatalog.h` 的调用方，将文件格式读取逐步迁到四 CLI 脚本；接线既有 `DockStructuredCapture` 和来源适配器。

- [x] 先测试交错：Create 预留 → 原生目录先发现 ID → 官方身份事件到达，最终只保留一个 appSessionId；不能靠无限期暂停所有历史导入躲避竞争。
- [x] 测试项目切换后的旧扫描、分页失败、取消、完整扫描删除、标题只返回 ID、未知 busy 事件、旧 generation 标题事件。
- [x] 缓存按 workspaceId／agentId／sourceRevision／扫描代次合并；不完整结果只新增／更新已验证项，不删除未覆盖条目。
- [x] native ID 绑定采用事务唯一检查：同项目同 Agent 相同 native ID 合并历史记录，活动实例冲突返回错误，不创建第二个终端。
- [x] 默认“新建会话”在只有 native ID 时不变；真实标题更新不改变身份。CLI WorkStarted／Finished 只有通过原来源授权及实例代次核验才进入状态 reducer。
- [x] 复用原历史／记忆通道授权和关闭逻辑；业务任务图标订阅不能授予录制权限。缺少可信事件的 CLI 不显示 Busy。
- [x] 运行 `DockSessionCatalogCacheTests`、`DockAdapterTests`、既有来源身份／收据回归。每个 CLI 的真实目录读取与合成 fixture 结果分别记录。

**退出条件：** 目录与运行实例互不覆盖，图标来自可信状态，标题和进程焦点分离。

### 任务 11：页面接线与三个导航入口统一

**文件：** 修改 `TerminalPage.h/.cpp`、`TerminalPage.Dock.cpp`、`TabManagement.cpp`、`DockLayoutRestore.h`；新增 `ut_app/DockNavigationTests.cpp`。

- [x] 先用同一 test rig 参数化树、搜索、resume 三个入口，断言均只产生同一个 `SessionAction::Activate`，不要求 TreeViewNode 存在。
- [x] 页面初始化只构建模块、传入调度器并订阅快照／宿主事件；去除页面全局运行表作为业务真相的角色。
- [x] `_DockSessionInvoked` 只解析固定 SessionKey 后 Submit；搜索和 resume picker 直接 Submit，不调用节点点击函数。
- [x] `_RefreshDock` 替换为 presenter.Render：移除 `_DockRebindTabs`、Commit、磁盘查询、启动等副作用。保存重试由 controller 队列承担。
- [x] 终端焦点事件通过 host → controller → snapshot 回到侧栏，侧栏应用 selectedSession 时不触发第二次 Activate。后台目录快照不改焦点。
- [x] 布局持久化使用稳定会话和实例信息；启动时仅恢复缓冲占位，明确点击才由协调器激活；跨窗口继续附着原实例。
- [x] 三入口、后台刷新、迁移、关闭取消及重启占位测试通过后，停用旧新建／恢复路径；此时才删除重复事件订阅和旧映射。

**退出条件：** 新建和恢复不会因为视图节点被回收、刷新或未创建而失败；终端事件不引发导航循环。

### 任务 12：侧栏纯投影与不可选 Agent 分组

**文件：** 新建 `DockSidebarPresenter.h/.cpp`、`ut_app/DockSidebarPresenterTests.cpp`；修改 `DockTreeView.h`、`DockSidebar.xaml/.h/.cpp`、`TreeSelectionRegression.cpp`。

- [x] presenter 测试先固定：ToggleAgent 只改展开状态、业务选中仍是会话；点击加号只发 Create；右键菜单不发 Toggle 或 Activate。
- [x] 按身份增量更新行，保留 ContentControl 内容模板；移除节点前清选择，避免恢复已修复的 WinUI 崩溃和回收文字串位。
- [x] Agent 标签、箭头、空白共用一次展开动作；加号和右键独立命中并处理事件，禁止冒泡再折叠。Header 可以键盘聚焦，但不写 selectedSession、不绘制会话选中背景。
- [x] 左右键折叠／展开、Enter／Space 切换；上下导航经过标题不激活会话。收起当前会话的父组仍保留业务选中和右侧后台进程。
- [x] 程序显式激活会话时展开来源 Agent；纯标题／图标／目录更新尊重用户收起状态。
- [x] 扩展真实 WinUI 回归：混合普通终端、Claude／Codex、其他终端，逐行核对标题、层级、加号固定来源；验证点击标题不会增加宿主 Open／Focus 计数。

验证：`DockSidebarPresenterTests` 与 `pwsh -NoProfile -File tools/agent-dock/Test-TreeSelection.ps1 -RuntimeDirectory <本次完整运行目录>`。执行时替换为实际绝对路径并记录，不把尖括号示意值直接传入脚本。

**退出条件：** 不运行 CLI 可验证全部侧栏导航；只有会话承担业务选中状态。

### 任务 13：六种会话状态图标与选择样式

**文件：** 新建 `DockSessionIcon.h/.cpp`；修改 `DockSidebarPresenter`、`DockTreeView.h`、必要的 XAML 资源及真实控件回归。

- [x] 先写真实布局断言：Inactive、Starting、Active、Busy、Closing、Error 六行名称 TransformToVisual 后的 X 坐标相同；图标变化不改变身份和标题。
- [x] 使用固定 24 DIP 容器，图标 16 DIP，名称起点固定；状态不再拼接到名称后面。tooltip／无障碍名称包含人类可读状态和错误原因。
- [x] 样式落实用户确认：灰空心圆、蓝灰虚线旋转环、绿实心圆、蓝分段旋转环、灰停止轮廓、红三角感叹号。用形状区分并采用主题资源，颜色不是唯一信息。
- [x] 退出映射 Inactive，tooltip 为“已退出，点击恢复”；当前选中用整行背景和左侧细色条，与状态独立。
- [x] 动画只在可见行且动态效果开启时运行；停止／回收／窗口隐藏时释放动画。低动态效果用静态图标，高对比度使用系统资源。
- [x] 断言未核验任务事件不显示 Busy；仅终端输出、焦点或进程存在不能改变工作状态。

**退出条件：** 所有图标可理解、可访问且不产生额外进程查询或整树刷新。

### 任务 14：项目与 Agent 区上下拖动分隔线

**文件：** 新建 `DockSidebarLayout.h`、`ut_app/DockSidebarLayoutTests.cpp`；修改 `DockSidebar.xaml/.h/.cpp` 和真实控件回归。

**纯接口：** `SplitHeights CalculateSidebarSplit(double available, double preferredRatio, double projectMin, double agentMin)`，返回 `{projectHeight, agentHeight}`；输入 available 为扣除固定标题／底栏／手柄后的高度。

- [x] 测试先覆盖正常高度、总空间小于最小值之和、零空间、无效比例回默认；输出非负且总和不超过 available，窗口缩小不改 preferredRatio。

```cpp
const auto heights = CalculateSidebarSplit(100.0, 0.4, 96.0, 120.0);
VERIFY_IS_TRUE(heights.projectHeight >= 0.0);
VERIFY_IS_TRUE(heights.agentHeight >= 0.0);
VERIFY_IS_TRUE(heights.projectHeight + heights.agentHeight <= 100.0);
```

- [x] 移除项目列表固定 180 高度；以初次 180 DIP 为目标推导首选比例，手柄 6 DIP，项目／Agent 最小建议 96／120 DIP。小窗口等比例缩小并各自滚动。
- [x] 底部搜索、设置、新建终端保持固定区域；左右宽度手柄不与上下手柄共享偏好。
- [x] 拖动、上下键 10 DIP、Home／End 均只更新布局，结束时原子保存比例。非法配置回默认，不写会话登记。
- [x] 真实控件验证滚动位置、展开、选中保持不变；重启恢复比例、窗口缩小再放大回首选比例，底栏仍可见。

**退出条件：** 调整布局完全不触发目录扫描或终端操作。

### 任务 15：首次检测和安装引导维护终端

**文件：** 新建 `DockAgentBootstrap.h/.cpp`、`DockBootstrapView.xaml/.h/.cpp/.idl`、`cli-runtime/bootstrap.mjs`、`tests/bootstrap.test.mjs`、`ut_app/DockAgentBootstrapTests.cpp`；修改 AddAgent 接线和发行资源清单。

**接口：** `BeginAdd(OperationContext, AgentKind, configuredPath)`、`ConfirmInstall(bootstrapId, installationPlanId)`、`Reprobe(bootstrapId)`、`CompleteAdd(bootstrapId)`、`Cancel(bootstrapId)`；窗口仅消费状态并发这些意图。

- [x] 先测试已安装、未安装、用户取消、安装进程成功但 probe 失败、来源项目删除、两窗口重复添加、CLI 入口变化。维护终端的 purpose 必须为 AgentBootstrap，快照中不产生 session。
- [x] 首次按设备用户＋Agent 类型＋入口记录探测，后续轻量复检；首次弹窗自动只读检测，安装动作必须先展示策略并明确确认。
- [x] `installationPlan` 输出官方来源、所需依赖、安装范围、支持版本与固定 argv；实施时核验当时官方安装方式，记录文档来源及测试版本，不在计划里永久写死联网安装命令。
- [x] `bootstrap.mjs` 只执行本次确认的受支持策略，不接受任意脚本文本；独立维护终端显示原始安装输出，最终结果走控制通道，安装输出不进入历史或记忆。
- [x] 安装后重读有效安装位置和 PATH 来源并重新 Probe；不改应用全局环境，不以安装器零退出替代版本／能力检查。
- [x] 同类型维护操作互斥；重复请求聚焦同一任务但保留各自来源和取消状态。完成后 controller 再检查项目存在和 Agent 唯一性，成功登记后仅自动 Create 一次。
- [x] 取消／关闭确认只停止本次进程，不承诺撤销安装；缺应用自带 Node 时显示发行包修复说明，不能靠同一个缺失 Node 自举。
- [x] 安装记录原子保存入口、解析路径、版本、时间和结果，不存凭证。关闭维护终端不触发 AddAgent 或 Create。

验证：`node --test src/agent-dock/cli-runtime/tests/bootstrap.test.mjs`、`DockAgentBootstrapTests`、真实维护终端交互。自动测试用 fixture 安装器写入隔离目录；真实全局 CLI 安装需另获授权，不能为验收擅自安装。

**退出条件：** 检测和安装可见、可取消、可复检，与正式会话身份和进程生命周期完全隔离。

### 任务 16：删除旧执行路径、发行打包与完整验收

**文件：** 修改 `TerminalPage.Dock.cpp`、旧 `DockAgentLaunch`／`DockClientProbe`／`DockSessionCatalog` 调用方、构建与发行检查脚本、`README.agent-dock.md`、`docs/development/implementation-status.md` 和进度记录。

- [x] 搜索所有旧启动、树节点恢复、刷新提交和重复订阅入口；迁移完成后删除已替代分支，保留真实历史／记忆授权模块，不能只套一层转发后留下两套业务判断。
- [x] 用 Test-SessionDecoupling 全阶段检查：合同、四 CLI、runner、Host、Controller、目录、导航、Presenter、图标、分隔线、Bootstrap 及旧回归；每项记录实际用例数、失败和跳过原因。
- [x] 构建完整独立运行目录，不覆盖用户正在运行的版本；复制随包 Node、所有 scripts、Rust 服务、MCP 桥、资源、DLL 和匹配 PDB，并核对清单及哈希。
- [ ] 按四种真实 CLI 分别验收：添加 → 检测 → 新建 → 退出 → 树点击精确恢复 → 切后台保留 → 搜索／resume 同目标复用 → 同名跨项目隔离。任一未验证项如实标记，不能凭 fixture 宣称实机通过。
- [x] 验证普通终端、分屏、多窗口迁移、关闭确认、布局和原有记忆／历史流程；只清理本任务创建的测试进程和临时文件。
- [ ] SSH 配置的独立回归／实机连接：本轮未执行，不把保留代码或普通终端夹具推导为已验收。
- [x] 实际 XAML 验证标题不可选、加号、上下文菜单、六图标、主题、低动态效果、布局处理器及小窗口；回收容器混合列表 500 轮保持正确名称、状态和归属。键盘为自有 HWND Native2 消息，点击等价为 UIAutomation。
- [ ] 当前 r7 的完整物理键鼠／实机手工交互：本轮不冒称已完成；早期物理证据与本轮非物理验证分开记录。
- [x] 自审数据写入是否只由 controller 发起、侧栏刷新是否无副作用、活跃切换是否零启动脚本调用。独立代码审查发现的问题修复后重跑针对性测试。
- [x] 更新设计／进度／兼容证据，明确已完成、部分能力和限制。正式需求、设计、计划、测试及本地验收已通过 Trilium MCP 归档；本地文件仅保留过程证据，未进行公开提交。

**退出条件：** 新架构是唯一正式执行路径，核心用户行为及所有新增交互均有证据，旧运行目录可保留作为回退。

**2026-11-21 过程状态（本地计划不是最终文档）：** 本地实现与隔离验收完成：r7 同图 Release 构建、429 payload／43编译XBF、All24/24、TAEF198/198、Node164/164、ConPTY2/2。来源记录与正式文档引用在机器元数据中；机器引用明确不声明验收通过。主控独立复跑及Trilium最终归档仍在进行，文档项由主控完成后勾选。四真实CLI只做过只读version，真实安装／登录／模型和完整业务链保持未验收。

任务15“后续轻量复检”现有真实跨项目无维护弹窗、当前PATH变化、托管用户prefix回退、重启记录共享、篡改记录与第二probe取消/关闭拒绝证据。目录扫描不再堵塞活跃Focus（默认生产调度真实Node门闩红绿）。

正式文档：Trilium 测试 `HWLehMkU2Niz`、验收 `SR9IwMjfg7wM`；它们的正文与最终状态由主控更新。运行目录 `E:/java/agent-dock-builds/sidebar-terminal-20261121-release-r7`。原始过程证据 `obj/task16c-r7-all`、`obj/task16c-r7-summary.json`，不作为最终文档载体。
## 六、构建与验证约定

以下命令用于实施时运行，不在写计划阶段执行原生构建或安装。

```powershell
$env:VCPKG_ROOT='C:\Users\NUC\.codex\deps\agent-dock-vcpkg'
Import-Module ./tools/OpenConsole.psm1 -Force
Set-MsbuildDevEnvironment
msbuild.exe ./OpenConsole.slnx '/t:Terminal\Tests\TerminalApp_UnitTests' /p:Configuration=Debug /p:Platform=x64 /m /v:minimal
if($LASTEXITCODE -ne 0){throw 'TerminalApp 测试项目构建失败'}
pwsh -NoProfile -File tools/agent-dock/Test-TerminalApp.ps1 -Selection "@Name='*DockSessionControllerTests*'"
pwsh -NoProfile -File tools/agent-dock/Build-Portable.ps1 -Configuration Debug -VcpkgRoot $env:VCPKG_ROOT -Portable
```

不要在多个代理中同时构建共享 obj；Node 纯逻辑测试可独立并行。构建或复制遇到用户程序占用文件时，构建到新运行目录或生成独立布局，不杀用户终端。源码修改时间必须早于最终 DLL，运行 DLL 与编译输出哈希一致。

`Build-Portable.ps1` 写入固定开发输出；执行前确认该目录未被用户程序占用。最终独立发行布局使用既有 `Build-Distribution.ps1` 的 `-OutputDirectory` 参数指定新的绝对目录，不能通过覆盖正在加载的 DLL 解决文件锁问题。

UI 控件独立回归、模块测试、受控 ConPTY、实际 CLI 和人工界面验收分别记录，不相互替代。绝对不能用搜索源码包含某字符串来替代真实身份、状态、事件和渲染测试。

## 七、验收覆盖与计划自审

| 规格要求 | 对应任务 |
|---|---|
| 侧栏纯展示、创建／恢复解耦 | 8、9、11、12、16 |
| 四 CLI 原生脚本和参数安全 | 3～8 |
| 一会话一实例、后台保留、跨窗口聚焦 | 8～11 |
| 目录分页、代次、原生身份唯一及标题 | 4～7、9、10 |
| Agent 类型唯一、删除保留原生文件 | 9、11、15 |
| Agent 标题不可选、加号／右键独立 | 12 |
| 六图标、固定区域、可信忙碌来源 | 2、10、13 |
| 上下拖动分隔线、持久比例、小窗口 | 14 |
| 首次终端检测、安装引导、维护终端隔离 | 3、8、9、15 |
| 搜索／resume 统一激活、范围不夸大 | 9、11、16 |
| 历史／记忆授权及原生终端兼容 | 8、10、16 |
| 失败、取消、迟到事件、保存重试 | 2、3、8～11、15 |

共享文件检查：任务 3～7 共享协议时先改 schema 再改消费者；任务 8 与 11 共同修改页面只允许串行；任务 12～14 共同修改 DockSidebar，按先 Presenter、再图标、再布局的顺序执行；任务 15 的添加路径依赖任务 9，不能直接在对话框回调启动 CLI。

自审检查项：类型名统一；所有新测试类登记到项目；每项不完整能力有明确错误；未用新旧路径双写绕过迁移；未将设计和计划标记为实现完成。执行中每项完成后将实际命令、退出码、日志路径和剩余限制记入进度文档。

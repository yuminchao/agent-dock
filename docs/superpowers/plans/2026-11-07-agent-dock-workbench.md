# Agent Dock 终端工作台实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 交付可独立使用的 Windows Terminal 原生工作台，支持按 workspace 添加本地 agent 和管理终端会话。

**Architecture:** 保留上游 Tab、连接和进程管理，把可见导航替换为 workspace／agent／会话列表。独立的 Dock 模型保存项目和客户端登记，运行时桥接保存会话与原生 Tab 的映射，不以 UI 选择状态拥有进程。

**Tech Stack:** Windows Terminal、C++/WinRT、XAML、上游 WEX 测试框架、PowerShell；元数据首期使用原子写入的 JSON。

**Spec:** `docs/superpowers/specs/2026-11-07-agent-dock-design.md`。下一计划：`2026-11-07-agent-dock-memory.md`，最后执行 `2026-11-07-agent-dock-integration.md`。实施前阅读包含 history 在内的四份计划及规格。

补充计划：`2026-11-07-agent-dock-history.md`。聊天历史独立使用 SQLite，不将 DockStore 的 JSON 会话登记替换为历史全文存储；DockStore 身份是历史关联依据。历史浏览／搜索从侧栏独立入口打开，不能取代原生终端或阻止会话切换。

## Global Constraints

- 所有设计文档必须使用中文编写。
- 初始不预置 agent 分组；只有本地客户端检测成功并添加后，才在当前 workspace 展示。
- 首期支持 Codex CLI、Claude Code、OpenCode、DeepSeek Harness（dsh），同时支持普通终端。
- 除明确批准的导航界面替换外，保留 Windows Terminal 原有功能，并以固定上游版本建立兼容验收清单。
- 切换项目不结束后台会话；右侧一次显示一个原生 Tab，保留 Tab 内分屏、多窗口与原有布局能力。
- 保留设置 UI、settings.json、自定义 profiles 和 SSH 配置与连接；不因 agent 类型限制普通终端配置。
- 不开发自有 agent，不重写终端模拟器，不自动安装 CLI。
- 项目踩坑记忆固定入口名为 `lesson.md`，关键决策保存为 `adr/*.md`。
- 编码前读取 `C:\Users\NUC\.codex\rules\coding.md` 及拉取后适用的仓库规则；复杂方法和接口采用中文 Google 风格契约注释。
- 提交前读取 `C:\Users\NUC\.codex\rules\git-commit.md`，仅提交任务文件，不使用 `git add .`。每项完成后独立提交。

---

## 执行约定与文件地图

2026-11-07 查询到上游提交 `cbc857bdf7749981890c5b561ee44ea31948bfb1`；执行时以此为基线，若无法构建先报告证据，不静默改为浮动 main。当前目录仅有文档、没有 Git 仓库，本轮只编写计划，不拉取或编译。

执行时将上游克隆到临时同级目录，再使用 using-git-worktrees 技能创建功能工作区。保留上游完整历史，把当前 `docs/superpowers` 复制进去并纳入版本管理；不要在当前目录先创建无关的根提交。命令里的 `<source>`、`<worktree>` 表示工具实际返回的绝对路径，禁止作为字面命令执行。

已核实的上游修改位置：

- `src/cascadia/TerminalApp/TerminalPage.xaml`：左侧两区及右侧内容布局。
- `src/cascadia/TerminalApp/TerminalPage.h`、`TerminalPage.cpp`：原生 Tab 生命周期桥接。
- `src/cascadia/TerminalApp/TerminalAppLib.vcxproj`、`.filters`：新增编译项。
- `src/cascadia/LocalTests_TerminalApp/TerminalApp.LocalTests.vcxproj`：测试注册。
- `src/cascadia/LocalTests_TerminalApp/TabTests.cpp`：沿用现有 Tab 测试装配方式。

新增文件均在这些目录内：`TerminalApp/DockTypes.h`、`DockStore.h/.cpp`、`DockController.h/.cpp`、`DockClientProbe.h/.cpp`、`DockTabBridge.h/.cpp`；对应测试为 `LocalTests_TerminalApp/DockStoreTests.cpp`、`DockClientProbeTests.cpp`、`DockTabBridgeTests.cpp`。UI 使用 TerminalPage 内局部控件和视图构建函数，首期不另造通用 MVVM 框架。

统一提交动作（每项先用实际文件路径执行 `git add`）：

```powershell
$commitStamp = [TimeZoneInfo]::ConvertTimeBySystemTimeZoneId([DateTimeOffset]::UtcNow, 'China Standard Time').ToString('yyyyMMddHHmmss')
git commit -m "$commitStamp feat 完成当前任务的具体交付内容"
```

把总结替换为该任务给出的中文标题，时间必须在执行提交时生成。文档涉及接口的代码块是新增项目内接口契约，不冒充已存在的上游 API。

## Task 1：建立可复现的原生构建与测试基线

**Files:** 创建 `docs/development/windows-build.md`、`docs/development/upstream-lock.json`、`tools/agent-dock/Test-Workbench.ps1`；复制并提交当前规格与四份计划。

**Interfaces:** 输入为上游固定提交；输出为可启动的原生开发包、已通过的上游测试与统一验证脚本。

- [ ] 检查 Git、VS C++/WinRT 工具链、README 所需 SDK、开发包部署环境；缺失时记录具体组件，不宣称构建成功。先读上游 `AGENTS.md`、`doc/building.md`、`tools/OpenConsole.psm1`，再执行其环境准备。
- [ ] 在无用户修改的克隆中固定上述提交，恢复 submodule，创建隔离工作区，迁入文档。将实际 SHA、工具版本和构建命令写入 `upstream-lock.json` 与构建说明。
- [ ] 建立基线，按官方入口运行：

```powershell
git submodule update --init --recursive
Import-Module .\tools\OpenConsole.psm1
Set-MsBuildDevEnvironment
Invoke-OpenConsoleBuild /p:Configuration=Debug /p:Platform=x64
Invoke-OpenConsoleTests
```

- [ ] 创建 `Test-Workbench.ps1`，包装相同的环境初始化、构建、测试调用；每步检查 `$LASTEXITCODE`，非零立即 `throw`，不将命令未找到当作测试通过。通过 VS 的 CascadiaPackage 原生调试入口启动，不假定裸 exe 可直接运行。
- [ ] 从固定上游建立 `docs/development/windows-terminal-compatibility.md` 的原版对照结果，至少完成配置 UI／JSON、自定义 profile、SSH、分屏、多窗口与布局恢复的原版实测；未具备 SSH 主机等条件时标记阻碍，不填通过。保存终端输入中文、复制粘贴、滚动和正常退出的日志及实际测试计数，提交标题为“建立原生终端构建与测试基线”。

## Task 2：项目、客户端登记及会话元数据

执行时基线核查补充：纯元数据使用已实测通过的 `src/cascadia/ut_app/TerminalApp.UnitTests.vcxproj`（51/51）注册 `DockStoreTests.cpp`，不依赖需要 Te.Service 的 LocalTests TestHost。产品仍编入 TerminalAppLib；不改变 UI／包激活测试的后续验收要求。完整默认测试尚有独立的上游失败，必须保留证据并在最终发布前解决，不将本任务绿测扩张为全基线通过。

**Files:** 创建 `DockTypes.h`、`DockStore.h/.cpp`、`DockStoreTests.cpp`；修改上述两个 `.vcxproj` 及 `.filters`。

**Interfaces:** `DockStore` 的公开类型统一位于 `agent_dock` 命名空间：

```cpp
enum class AgentKind { Codex, ClaudeCode, OpenCode, Pi, Dsh };
enum class SessionState { Starting, Running, Exited, Failed };
struct Workspace { std::wstring id, name, path; };
struct Client { std::wstring id, workspaceId, executable, distribution; AgentKind kind; };
struct Session { std::wstring id, workspaceId, clientId, name, nativeId; SessionState state; bool archived; };
// clientId 为空表示普通终端；distribution 为空表示 Windows 原生。
// DockStore(path)：读取或创建状态文件；损坏时返回可诊断错误并保留原文件。
// AddWorkspace(path, name) -> Workspace；同一规范化路径返回原身份。
// AddClient(Client) -> Client；每个 workspace、每种 AgentKind 仅一个。
// AddSession(Session)、RenameSession(id,name)、SetState(id,state)、Archive(id)。
// Workspaces()、Clients(workspaceId)、Sessions(workspaceId) 返回记录副本。
// RemoveWorkspace(id)：有 Starting/Running 会话时抛出 Busy。
// Save()：临时文件写入后原子替换，失败不破坏旧文件。
```

- [ ] 用 WEX 添加真实临时目录测试；测试体包含以下断言，按 `TabTests.cpp` 的测试类宏注册：

```cpp
DockStore store{statePath};
const auto first = store.AddWorkspace(projectPath, L"项目");
const auto again = store.AddWorkspace(projectPath, L"另一个名字");
VERIFY_ARE_EQUAL(first.id, again.id);
VERIFY_IS_TRUE(store.Clients(first.id).empty());
store.Save();
DockStore reopened{statePath};
VERIFY_ARE_EQUAL(size_t{1}, reopened.Workspaces().size());
```

- [ ] 运行 `pwsh -File tools/agent-dock/Test-Workbench.ps1`，确认新增行为测试失败；编译缺失类型只证明测试接入，接口完成后还需看到行为失败。
- [ ] 实现 ID、Windows 路径规范化、JSON 版本 1、按项目过滤与原子保存；增加重复 client、跨项目过滤、运行中禁止归档／移除、坏文件保留测试。元数据不保存 CLI 密钥、模型上下文或终端全文。
- [ ] 重启时将持久化的 Starting/Running 标记为 Exited 并显示需要恢复，不能把旧 PID 当作活进程。运行完整测试并提交，标题“新增项目与会话持久化模型”。

## Task 3：本地客户端检测与动态添加

**Files:** 创建 `DockClientProbe.h/.cpp`、`DockClientProbeTests.cpp`、`DockController.h/.cpp`；修改 `TerminalPage.xaml/.h/.cpp` 和工程登记。

**Interfaces:** `ProbeRequest{AgentKind kind; std::wstring explicitPath, distribution;}`；`ProbeResult{bool available; std::wstring executable, version, reason;}`；`DockClientProbe::Probe(request)` 异步返回结果；`DockController::AddClient(workspaceId, request)` 仅成功后持久化 Client。探测的执行器可替换为测试实现，超时固定五秒，不在 UI 线程等待。

- [ ] 增加失败测试：执行器返回 FileNotFound、超时或非零退出码时 `available == false`、store 无新增分组；成功时只添加当前 workspace，同类型重复添加返回已有记录。
- [ ] 运行工作台测试，确认行为失败。
- [ ] 实现 PATH 与显式路径探测；通过可执行路径及参数数组启动，不把用户路径拼接到任意 shell 字符串。Windows 的 `.cmd` shim 使用固定解释器及专门的引用函数，测试空格、中文、`&`、引号；WSL 使用固定 distro 和参数边界，不依靠默认发行版。
- [ ] 通过各实际 CLI 的版本／帮助输出固定探测方式，结果记入 `docs/development/cli-capabilities.md`；不预先假定四者使用同一标志。未安装工具保留“未验证”状态，不编造输出。
- [ ] 在下区添加“添加 Agent”按钮与对话框，支持类型、运行环境、路径、检测结果、重新检测。检测成功才启用确认；添加不启动进程。补齐键盘焦点与屏幕阅读名称。
- [ ] 运行测试，手动完成“初始空列表→未安装不能添加→选择已安装路径→只出现该分组→重启保留”。提交标题“支持检测本地客户端并按项目添加”。

## Task 4：原生终端桥接、导航与会话生命周期

**Files:** 创建 `DockTabBridge.h/.cpp`、`DockTabBridgeTests.cpp`、`docs/development/workbench-acceptance.md`；修改 `TerminalPage.xaml/.h/.cpp`、工程登记。

**Interfaces:** `LaunchSpec{std::wstring executable, cwd, distribution; std::vector<std::wstring> args;}`；`DockTabBridge::Open(Session, LaunchSpec)`、`Select(sessionId)`、`Close(sessionId)`、`Contains(sessionId)`。生产实现将 ID 映射到原生 Tab，一个 Tab 可有多个原生 Pane，禁止强行压缩成一个进程。测试实现记录启动／终止次数。上游现有 `TerminalPage::FocusTab(const TerminalApp::Tab&)` 用于焦点切换；创建／关闭接入点执行前以固定 SHA 的实现为准定位，不新开一个外部终端窗口。

- [ ] 增加生命周期测试：开 A/B 两个会话，Select(A)、Select(B)、切换 workspace 后，启动次数仍为二、终止次数为零；Close(A) 后仅 A 关闭。模拟进程退出后清理映射，历史元数据保留。
- [ ] 覆盖原生 MovePane 合并／拆出：多个来源会话合并后各自只指向同一个真实 Tab，选择时聚焦所属窗格；拆到新 Tab 使用独立身份。模拟部分拆出元数据保存失败，验证两 Tab 的身份不混淆、草稿可见且重试不重复创建。多窗格逐个退出、整 Tab 跨窗移动及两窗口交错保存均须有真实逻辑测试，不能把任一窗格关闭当作全部进程退出。
- [ ] 执行工作台测试确认失败。
- [ ] 实现桥接并让新增终端走上游创建流程。agent 使用任务 3 登记的客户端；普通终端通过用户选定的上游 profile 创建。`.cmd`、WSL 和工作目录引用沿用已测试的启动构造，不向输入区发送伪造命令。
- [ ] 在 `TerminalPage.xaml` 添加左右列和左列上下区，将 `TabContent` 放到右列。隐藏可见 TabRow 时同时处理其标题栏重挂载路径、快捷键选择、关闭、空内容与设置页入口；保留 Tab 对象及连接，不仅设置 Visibility 就视作完成。为原标签菜单、重排、跨窗口移动提供等效入口，保持分屏／焦点／调整窗格大小及新窗口操作；通过侧栏调用上游动作，避免重写命令行为。
- [ ] 原生设置 UI 和 JSON 编辑入口继续可达；普通终端配置选择器展示所有可用 profiles，包括 SSH 和自定义命令，尊重原有配置优先级。恢复原生布局时复用 Dock 元数据身份映射，不重复创建 Tab 或丢弃窗格布局；保留命令行启动与窗口定位语义。
- [ ] 固定上游已存在命名窗口工作区：核对 TerminalPage 的 _PopulateWorkspaceFlyout、_SaveWorkspaceIfNeeded、_OpenWorkspaceWindow 与 ApplicationState 的 PersistedWorkspaces/openWorkspace。保留原生保存／重开入口；Dock 的项目 workspace 使用独立命名空间和 ID，不替换上游窗口工作区或覆盖其存储。
- [ ] 接入分组展开、新建、重命名、结束与归档。恢复只调用后续 CLI 适配器已证明支持的原生恢复参数；本阶段不支持的恢复显示原因。退出窗口与移除项目复用明确的运行会话确认，取消时不结束进程。
- [ ] 手动用两个项目各开一个 agent 和普通 PowerShell，运行持续输出命令并切换；验证输入焦点、滚动位置、内容归属、退出和重启。执行工作台全测试并记录结果，提交标题“完成原生终端侧栏与会话生命周期”。

## 自查与阶段完成条件

规格第 1—4 节的工作台行为由任务 1—4 覆盖；客户端记忆能力、历史恢复参数由集成计划补齐。工作台可在记忆服务未安装时独立使用。新建 workspace 不展示四个固定分组，本地 CLI 缺失不能添加，普通终端始终有入口。

参考：固定 SHA 的 `doc/building.md`、`TerminalPage.xaml`、`TerminalPage.h` 及 `LocalTests_TerminalApp`，源仓库为 https://github.com/microsoft/terminal 。本计划是任务定义，执行结果见 `docs/development/implementation-status.md` 及 SDD 账本；已完成开发构建和部分原生测试，任务 4 的完整生命周期与导航等效功能仍待完成。侧栏未具备拖动、管理员指示及全部等效入口前，不以单独隐藏 TabView 的方式宣称顶部导航替换完成。

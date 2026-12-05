# Agent 快捷平铺添加与交互式终端（BAT）首次检测实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 将支持的 Agent 平铺到侧栏 `＋` 菜单顶部并置灰已添加项，取消点击后的中间选择弹窗，实现“首次自动开交互式终端运行定制 `.bat` 检测/安装、后续免检测直加”，并保证所有 Agent 共享一套统一的 C++ 调度与弹窗逻辑，方便后续低成本扩展新 Agent。

**Architecture:** 以 `DockAgentPolicy.h` 中的 `EnabledDockAgents` 作为唯一声明式注册表（统一维护 `kind`、`id`、`name`、`bootstrapScript`）；C++ 层的菜单平铺、首次/后续分流、交互式 ConPTY 弹窗与结果回传全部基于该注册表数据驱动，**不写任何按 Agent 类型硬编码的 `if/switch` 分支**。每个 Agent 的差异化检测与官方安装指引完全收敛在各自独立的 `src/agent-dock/bootstrap-scripts/bootstrap-<id>.bat` 中，遵循统一的输入参数与 `result.json` 输出契约；未来扩展新 Agent 仅需在注册表新增一行并放入对应 `.bat` 脚本。

**Tech Stack:** C++20、C++/WinRT、WinUI 2、`TermControl` / `ConptyConnection`、`jsoncpp`、Windows Batch（UTF-8 `chcp 65001`）、PowerShell 7.4、TAEF。

**Spec:** [2026-12-05-agent-quick-add-and-bat-bootstrap-design.md](file:///E:/java/agent-dock/docs/superpowers/specs/2026-12-05-agent-quick-add-and-bat-bootstrap-design.md)

## Global Constraints

- 所有文档、复杂方法及新增接口注释使用中文；交付文档须同步至 Trilium 知识库（`知识库 / agent-dock / 分类 / YYYYMMDD-标题`）。
- 统一架构原则：C++ 侧菜单渲染、免检测直加、终端弹窗运行和结果解析严禁按具体 Agent 写死分支，统一通过 `DockAgentPolicy.h` 注册表驱动；各 Agent 专属检测与官方安装命令仅存在于各自的 `bootstrap-<id>.bat`。
- 同一项目下同一 Agent 类型不可重复添加（菜单置灰 + 后端幂等保护）；首次检测未通过或关闭弹窗时不得登记 Agent。
- `.bat` 脚本统一使用 UTF-8（首行 `chcp 65001 >nul`），未安装时须展示官方来源与推荐命令并等待用户 `Y`/`N` 交互确认，不得静默安装第三方软件。
- Git 提交消息严格遵循 `yyyyMMddHHmmss feat|fix 一句话总结`；开发完成后仅推送到远程开发分支并等待指令，不合并 `master`、不打包发布。

## Review Focus

以下五类最易踩坑的边界场景已绑定到对应任务的测试中：

1. **已记录的 CLI 被用户手动卸载或移动**：`bootstrap-records\<kind>.json` 虽存在但 `resolvedExecutable` 路径已不存在于磁盘时，绝不能静默直加失效路径，必须自动回退进入首次交互式检测弹窗（见 Task 2）。
2. **`.bat` 脚本中路径含空格或中文、或未写出 `result.json` 却返回 `0`**：命令行必须正确加双引号传递 `%SCRIPT_PATH%` 与 `%RESULT_FILE%`；脚本返回 `0` 但未写 `result.json` 时，宿主须自动用 `runtime->Probe({kind, {}})` 兜底解析入口后再写入记录（见 Task 3、Task 4）。
3. **用户在交互终端输入 `N`/`no` 或直接关闭弹窗取消**：脚本返回非零或进程被终止时，不得写入 `bootstrap-records`，不得提交 `AddAgent`，并确保 ConPTY 进程树被干净关闭（见 Task 3、Task 4）。
4. **连续快速点击或切换项目时打开 `＋` 菜单**：`AddSessionMenu.Opening` 必须按当前 `_dockActiveWorkspace` 的最新快照动态置灰已添加项；检测进行中（`_dockProbeRunning`）禁用所有 Agent 菜单项防止并发重入（见 Task 5）。
5. **便携构建与正式分发缺漏 `.bat` 文件**：`Build-Portable.ps1` 与 `Build-Distribution.ps1` 均须以目录通配方式复制整个 `bootstrap-scripts` 目录（不硬编码脚本文件名），保证新增 Agent 脚本自动随包交付（见 Task 6）。

---

## 统一扩展契约（新增 Agent 的标准接入方式）

### 1. 注册表契约（`DockAgentPolicy.h`）
```cpp
struct DockAgentOption
{
    AgentKind kind;
    const wchar_t* id;              // 稳定短标识，如 L"codex" / L"dsh" / L"antigravity"
    const wchar_t* name;            // 界面展示名称
    const wchar_t* bootstrapScript; // 脚本文件名，如 L"bootstrap-codex.bat"
};
```
统一提供：
- `const DockAgentOption* FindDockAgentOption(AgentKind kind) noexcept;`
- `std::filesystem::path DockAgentBootstrapScriptPath(const std::filesystem::path& runtimeRoot, AgentKind kind);`

### 2. BAT 脚本统一契约（`src/agent-dock/bootstrap-scripts/bootstrap-<id>.bat`）
- **调用方式**：`cmd.exe /d /c ""%SCRIPT_PATH%" "%RESULT_FILE%""`
- **编码**：首行 `@echo off` + `chcp 65001 >nul` + `setlocal EnableExtensions EnableDelayedExpansion`
- **输出文件（`%RESULT_FILE%`）**：检测/安装通过时写入最小 UTF-8 JSON：
  ```json
  {"ok":true,"executable":"C:\\path\\to\\cli.exe","version":"1.2.3"}
  ```
- **退出码**：`0` 表示检测/安装成功；非 `0` 表示用户取消或检测/安装失败。

---

## 文件职责地图

| 文件 | 变更 | 职责 |
|---|---|---|
| `src/cascadia/TerminalApp/DockAgentPolicy.h` | 修改 | 扩展 `DockAgentOption`（新增 `id`、`bootstrapScript`）并提供统一查找与脚本路径解析函数 |
| `src/cascadia/TerminalApp/DockBootstrapResult.h` | 新建 | 纯头文件：解析并校验 `.bat` 产出的 `result.json`（路径绝对性、文件存在性、大小上限） |
| `src/cascadia/TerminalApp/DockWorkbenchServices.h/.cpp` | 修改 | `TryKnownBootstrap` 命中有效 `bootstrap-records` 且入口存在时跳过 `Probe` 直接添加；新增 `CompleteBatBootstrap` 写入 `bootstrap-records` 并提交 `AddAgent` |
| `src/cascadia/TerminalApp/DockBootstrapView.h` | 修改 | 改为数据驱动的交互式终端检测弹窗：自动查找 `bootstrapScript`、内嵌 `TermControl` 运行 `.bat`、自动聚焦支持 `Y/N` 交互、退出码 `0` 后核验并自动完成添加 |
| `src/cascadia/TerminalApp/DockSidebar.xaml` | 修改 | 移除 `AddAgentMenuItem`，保留 `AddSessionMenu`、`AddTerminalMenuItem`、`AddSshMenuItem` 供动态插入平铺 Agent 项 |
| `src/cascadia/TerminalApp/TerminalPage.Dock.cpp` | 修改 | `AddSessionMenu.Opening` 按 `EnabledDockAgents` 平铺菜单并置灰已添加项；`_DockAddAgent(AgentKind)` 取消中间弹窗，按首次/后续分流 |
| `src/agent-dock/bootstrap-scripts/bootstrap-codex.bat` | 新建 | Codex 官方检测与 `npm install -g @openai/codex` 交互式引导脚本 |
| `src/agent-dock/bootstrap-scripts/bootstrap-dsh.bat` | 新建 | DeepSeek Harness 官方检测与交互式指引/自定义路径复检脚本 |
| `src/agent-dock/bootstrap-scripts/bootstrap-antigravity.bat` | 新建 | Antigravity（`agy`）官方检测与交互式安装指引/复检脚本 |
| `tools/agent-dock/Build-Portable.ps1`、`tools/agent-dock/Build-Distribution.ps1` | 修改 | 整目录复制 `src/agent-dock/bootstrap-scripts` 到运行/分发目录 |
| `src/cascadia/ut_app/DockWorkbenchServicesTests.cpp` | 修改 | 测试注册表查找、`.bat` 结果解析、命中有效记录跳过 `Probe` 直加、失效记录回退检测 |
| `tools/agent-dock/Test-BootstrapScripts.ps1` | 新建 | 隔离 `PATH` 下的 3 个 `.bat` 自动化冒烟测试（mock 已安装返回 `0` 写 JSON / 未安装输入 `N` 返回非零） |

---

### Task 1: 统一 Agent 注册表（`DockAgentPolicy.h`）与 BAT 结果解析模块（`DockBootstrapResult.h`）

**Files:**
- Modify: `src/cascadia/TerminalApp/DockAgentPolicy.h`
- Create: `src/cascadia/TerminalApp/DockBootstrapResult.h`
- Modify: `src/cascadia/TerminalApp/TerminalAppLib.vcxproj`
- Modify: `src/cascadia/ut_app/DockWorkbenchServicesTests.cpp`

**Interfaces:**
- Produces:
  - `DockAgentOption { AgentKind kind; const wchar_t* id; const wchar_t* name; const wchar_t* bootstrapScript; }`
  - `const DockAgentOption* FindDockAgentOption(AgentKind kind) noexcept;`
  - `std::filesystem::path DockAgentBootstrapScriptPath(const std::filesystem::path& runtimeRoot, AgentKind kind);`
  - `struct BatBootstrapResult { bool ok{}; std::wstring executable; std::wstring version; };`
  - `std::optional<BatBootstrapResult> ReadBatBootstrapResult(const std::filesystem::path& resultFile) noexcept;`

- [ ] **Step 1: 在 `DockWorkbenchServicesTests.cpp` 编写失败测试**

新增用例 `AgentPolicyRegistryAndBatResultParsing`：
1. 遍历 `EnabledDockAgents`，断言每个启用的 Agent 均可通过 `FindDockAgentOption` 查到非空 `id`、`name`、`bootstrapScript`，且 `DockAgentBootstrapScriptPath(root, kind)` 指向 `<root>\bootstrap-scripts\<bootstrapScript>`。
2. 写入合法 `result.json`（指向临时存在的模拟可执行文件）→ 断言 `ReadBatBootstrapResult` 返回 `ok == true` 及精确路径与版本。
3. 写入相对路径、指向不存在文件的路径或损坏 JSON → 断言 `ReadBatBootstrapResult` 返回 `std::nullopt`。

- [ ] **Step 2: 扩展 `DockAgentPolicy.h`、创建 `DockBootstrapResult.h` 并注册到 `TerminalAppLib.vcxproj`**

- `DockAgentPolicy.h` 填入 3 个已启用 Agent 的 `id`（`codex`/`dsh`/`antigravity`）与 `bootstrapScript`（`bootstrap-codex.bat`/`bootstrap-dsh.bat`/`bootstrap-antigravity.bat`）。
- `DockBootstrapResult.h` 校验文件非符号链接、大小 ≤ 64KB、JSON 格式合法、`ok == true`、`executable` 为存在的绝对常规文件。

- [ ] **Step 3: 编译并运行 `DockWorkbenchServicesTests` 验证通过**

Run: `pwsh -NoProfile -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*AgentPolicyRegistryAndBatResultParsing*'"`
Expected: PASS

---

### Task 2: 后续添加免检测直加与首次检测完成落盘（`DockWorkbenchServices`）

**Files:**
- Modify: `src/cascadia/TerminalApp/DockWorkbenchServices.h`
- Modify: `src/cascadia/TerminalApp/DockWorkbenchServices.cpp:324-365`
- Modify: `src/cascadia/ut_app/DockWorkbenchServicesTests.cpp`

**Interfaces:**
- Consumes: Task 1 的 `FindDockAgentOption`、`ReadBatBootstrapResult`；既有 `LoadBootstrapRecord`、`SaveBootstrapRecord`
- Produces:
  - `TryKnownBootstrap` 行为升级：空路径调用时先查 `bootstrap-records\<kind>.json`，若记录有效且 `resolvedExecutable`（或 `configuredPath`）仍存在于磁盘，**不调用 `runtime->Probe`**，直接提交 `SessionAction::AddAgent` 返回 `BootstrapReuseResult::Submitted`；若无记录或文件已不存在，返回 `BootstrapReuseResult::MaintenanceRequired`。
  - `void DockWorkbenchServices::CompleteInteractiveBootstrap(OperationContext source, AgentKind kind, std::wstring detectedPath, std::function<void(BootstrapReuseResult, std::optional<OperationError>)> done);`：
    - 若 `detectedPath` 非空且存在，执行一次轻量入口核验（或在为空时执行 `runtime->Probe({kind, {}})` 兜底），通过后保存 `bootstrap-records\<kind>.json` 并提交 `SessionAction::AddAgent`。

- [ ] **Step 1: 在 `DockWorkbenchServicesTests.cpp` 编写失败测试**

新增用例 `KnownBootstrapRecordSkipsProbeAndFallsBackWhenExecutableMissing`：
1. 预先写入指向临时存在的假可执行文件的 `bootstrap-records\<kind>.json` → 调用 `TryKnownBootstrap` → 断言返回 `Submitted` 且 `probeCount == 0`。
2. 删除该临时可执行文件后再调用 `TryKnownBootstrap` → 断言返回 `MaintenanceRequired`（触发首次交互检测）。

- [ ] **Step 2: 更新 `DockWorkbenchServices.h/.cpp` 实现免检测直加与 `CompleteInteractiveBootstrap`**

- 保持对所有 `EnabledDockAgents` 完全通用，无任何按 Agent 硬编码分支。
- 复用既有 `SaveBootstrapRecord` / `LoadBootstrapRecord` 格式，保持向下兼容。

- [ ] **Step 3: 编译并运行 `DockWorkbenchServicesTests` 验证通过**

Run: `pwsh -NoProfile -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*DockWorkbenchServicesTests*'"`
Expected: PASS

---

### Task 3: 编写各 Agent 定制 `.bat` 检测脚本与自动化冒烟测试

**Files:**
- Create: `src/agent-dock/bootstrap-scripts/bootstrap-codex.bat`
- Create: `src/agent-dock/bootstrap-scripts/bootstrap-dsh.bat`
- Create: `src/agent-dock/bootstrap-scripts/bootstrap-antigravity.bat`
- Create: `tools/agent-dock/Test-BootstrapScripts.ps1`

**Interfaces:**
- Produces: 三个符合统一契约的 `.bat` 脚本：
  - `bootstrap-codex.bat`：检测 `where codex` + `codex --version`；未安装时提示 `https://developers.openai.com/codex/cli/` 并交互询问是否执行 `npm install -g @openai/codex`（支持 `Y`/`yes`/`N`/`no`），安装后复检并写 `result.json`。
  - `bootstrap-dsh.bat`：检测 `where dsh` + `dsh --version`；未安装时展示 DeepSeek Harness 官方仓库与构建指引，支持用户输入 `Y` 重新检测、直接输入绝对路径验证，或输入 `N` 取消。
  - `bootstrap-antigravity.bat`：检测 `where agy` 与 `%LOCALAPPDATA%\agy\bin\agy.exe` + `agy --version`；未安装时展示 Google Antigravity CLI 官方指引（`https://antigravity.google/docs/cli-getting-started`）与安装说明，支持用户安装后输入 `Y` 复检或输入 `N` 取消。

- [ ] **Step 1: 创建三个 `.bat` 脚本**

确保：
- 均以 `@echo off` + `chcp 65001 >nul` + `setlocal EnableExtensions EnableDelayedExpansion` 开头；
- 写 `result.json` 时正确转义 Windows 反斜杠 `\` → `\\`；
- 仅在用户明确输入 `Y`/`y`/`yes` 时执行安装，输入 `N`/`n`/`no` 或空输入时干净返回 `exit /b 1`。

- [ ] **Step 2: 创建并运行 `tools/agent-dock/Test-BootstrapScripts.ps1`**

在隔离临时 `PATH` 下分别测试 3 个 `.bat`：
1. 放入 mock `codex.cmd` / `dsh.cmd` / `agy.cmd` → 断言退出码 `0` 且 `result.json` 为合法 JSON、`ok == true`、`executable` 指向 mock 文件；
2. 空 `PATH` 下通过标准输入传入 `N` → 断言退出码非 `0` 且不生成 `result.json`。

Run: `pwsh -NoProfile -File ./tools/agent-dock/Test-BootstrapScripts.ps1`
Expected: PASS（6/6 场景全部通过）

---

### Task 4: 改造 `DockBootstrapView.h` 为交互式 Terminal（BAT）检测弹窗

**Files:**
- Modify: `src/cascadia/TerminalApp/DockBootstrapView.h`

**Interfaces:**
- Consumes: Task 1 的 `FindDockAgentOption`、`DockAgentBootstrapScriptPath`、`ReadBatBootstrapResult`；Task 2 的 `CompleteInteractiveBootstrap`
- Produces:
  - `DockBootstrapView::Begin(AgentKind kind)`（不再需要外部传入 `path`）：
    - 自动查找 `DockAgentBootstrapScriptPath(runtimeRoot, kind)`；
    - 弹窗标题设为 `L"检测与安装 " + option->name`；
    - 通过 `ConptyConnection` 启动 `cmd.exe /d /c ""%SCRIPT_PATH%" "%RESULT_FILE%""`（开启 `maintenanceOwnedProcessTree = true`），挂入原生 `TermControl`（宽度 `720`、高度 `380`）并自动聚焦终端，用户可直接输入 `yes`/`no` 等交互；
    - 监听进程结束：若 `.bat` 成功退出并产出有效 `result.json`（或未写文件时触发兜底 `Probe`），自动调用 `CompleteInteractiveBootstrap` 写记录、提交 `AddAgent` 并自动隐藏弹窗；
    - 若失败或取消，停留在弹窗并启用「重新检测」与「关闭」按钮，方便用户查看输出或重试。

- [ ] **Step 1: 改造 `DockBootstrapView.h`**

- 保留 STA 线程安全释放逻辑（`ShutdownStarting` / `ClearUi`）与 ConPTY 进程树清理；
- 确保重跑「重新检测」时先关闭上一个 `TermControl` 与 `ConptyConnection`，避免句柄泄漏；
- 全程通用驱动，零按 Agent 硬编码分支。

---

### Task 5: 侧栏 `＋` 菜单平铺 Agent、置灰已添加项并取消中间弹窗

**Files:**
- Modify: `src/cascadia/TerminalApp/DockSidebar.xaml:87-96`
- Modify: `src/cascadia/TerminalApp/TerminalPage.Dock.cpp:200-220, 928-1018, 2030-2040`
- Modify: `src/cascadia/TerminalApp/TerminalPage.h`（更新 `_DockAddAgent` 签名）

**Interfaces:**
- Consumes: Task 1 的 `EnabledDockAgents`；Task 2 的 `TryKnownBootstrap`；Task 4 的 `DockBootstrapView::Begin(AgentKind)`
- Produces:
  - `AddSessionMenu` 顶部依次平铺 `EnabledDockAgents`（当前项目已添加的置灰 `IsEnabled(false)`，未选中项目或检测中全部置灰），随后 `MenuFlyoutSeparator`，再放 `新建终端`、`连接 SSH`。
  - `safe_void_coroutine TerminalPage::_DockAddAgent(agent_dock::AgentKind kind);`：无中间弹窗，先调 `TryKnownBootstrap`——命中有效记录直接添加并刷新侧栏；未命中则直接打开交互式终端弹窗 `DockBootstrapView`。

- [ ] **Step 1: 更新 `DockSidebar.xaml` 移除 `AddAgentMenuItem`**

在 `AddSessionMenu` 中移除 `AddAgentMenuItem`，保留 `AddTerminalMenuItem` 与 `AddSshMenuItem`（并在 `TerminalPage.Dock.cpp` 移除对 `AddAgentMenuItem` 的引用）。

- [ ] **Step 2: 在 `TerminalPage.Dock.cpp` 实现动态平铺菜单与直加流程**

- 监听 `sidebar->AddSessionMenu().Opening`，每次打开菜单前清理旧的动态 Agent 项与分隔线，按 `EnabledDockAgents` 重新插入到最前面（位置 `0..N-1`），并按 `_dockActiveWorkspace` 已有客户端置灰已添加项；
- 改造 `_DockAddAgent(agent_dock::AgentKind kind)` 删除旧的 `ComboBox`/`TextBox` 选择弹窗，直接走 `TryKnownBootstrap` → 失败/需维护时打开 `DockBootstrapView`。

---

### Task 6: 构建脚本打包 `bootstrap-scripts`、全量回归验证与推送远程分支

**Files:**
- Modify: `tools/agent-dock/Build-Portable.ps1`
- Modify: `tools/agent-dock/Build-Distribution.ps1`

- [ ] **Step 1: 更新构建与分发脚本复制 `bootstrap-scripts` 目录**

在 `Build-Portable.ps1` 与 `Build-Distribution.ps1` 中整目录复制 `src/agent-dock/bootstrap-scripts` 到输出目录的 `bootstrap-scripts`（不硬编码单个 `.bat` 名称，便于未来扩展）。

- [ ] **Step 2: 构建 Debug Portable 与 `TerminalApp.UnitTests` 并运行全部自动化测试**

Run:
1. `pwsh -NoProfile -File ./tools/agent-dock/Build-Portable.ps1 -Configuration Debug -VcpkgRoot "C:\Users\NUC\.codex\deps\agent-dock-vcpkg" -Portable -IncludeTests`
2. `pwsh -NoProfile -File ./tools/agent-dock/Test-BootstrapScripts.ps1`
3. `pwsh -NoProfile -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*DockWorkbenchServicesTests*'"`
4. `pwsh -NoProfile -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*DockSettingsTests*'"`
5. `pwsh -NoProfile -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*DockStoreTests*'"`
6. `pwsh -NoProfile -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*DockSessionControllerTests*'"`
7. `node --test src/agent-dock/cli-runtime/tests/antigravity.test.mjs src/agent-dock/cli-runtime/tests/protocol.test.mjs`

Expected: 全部 PASS。

- [ ] **Step 3: 按规范提交并推送远程开发分支**

- 提交消息使用 `yyyyMMddHHmmss feat 实现Agent平铺快捷添加与交互式终端BAT首次检测`；
- 推送到 `ownrepo/agent-dock-antigravity-20261205`，停在此处等待用户验收与打包指令（不合并 `master`、不打包发布）。

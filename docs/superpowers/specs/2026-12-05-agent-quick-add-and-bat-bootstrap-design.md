# Agent 快捷平铺添加与交互式终端（BAT）首次检测设计

状态：设计草案，待评审；本文不代表相关改动已经实现。  
日期：2026-12-05。  
范围：Windows 原生 Agent Dock 侧栏菜单（`DockSidebar` / `TerminalPage`）、首次检测记录与交互式终端弹窗（`DockBootstrapView` / `DockWorkbenchServices`）及各 Agent 定制 `.bat` 脚本。

---

## 一、背景与目标

当前在侧栏「Agent 与会话」右侧点击 `＋` 添加 Agent 的流程偏繁琐，存在三处体验痛点：

1. **菜单层级过深**：点击 `＋` 后先看到「添加 Agent / 新建终端 / 连接 SSH」，点「添加 Agent」还要再弹一个选择类型的对话框。
2. **重复弹窗与重复检测**：即使某个 Agent 在本机早已安装并成功添加过，在其他项目中再次添加仍需经过弹窗确认与重新探测。
3. **首次检测/安装缺少原生终端交互**：现有检测弹窗运行的是非交互 `bootstrap.mjs`，当官方安装或检测流程需要用户输入 `yes`/`no`、`Y`/`N` 或执行手动步骤时，无法在终端里直接交互完成。

### 目标（Goals）

- **G1（平铺菜单 + 防重复）**：将当前支持的 Agent（`Codex`、`DeepSeek Harness`、`Antigravity`）直接平铺到 `＋` 下拉菜单最前面，用分隔线隔开后再放「新建终端」「连接 SSH」；当前项目已添加的 Agent 项置灰不可点击，无法重复添加。
- **G2（免弹窗直加 + 仅首次检测）**：点击菜单中的 Agent 项即直接发起添加，取消中间的“选择 Agent 类型与路径”弹窗；本机**首次**添加某类 Agent 时自动进入检测终端弹窗，**之后**在任何项目再次添加该 Agent 时跳过检测，直接完成添加。
- **G3（交互式 Terminal + 定制 BAT 检测）**：首次检测弹窗直接内嵌原生可交互终端（`TermControl` + `ConptyConnection`），按 Agent 类型自动运行对应官方推荐的 `.bat` 检测与安装脚本，支持用户在弹窗终端内直接输入 `yes`/`no` 等交互指令；检测通过后自动记录状态并完成添加。

### 非目标（Non-Goals）

- 不在本次变更中开放尚未启用的 Agent 类型（仍以 `EnabledDockAgents` 为准）。
- 不取消用户对未安装软件的知情确认：`.bat` 脚本在发现未安装时仍须在终端内提示官方推荐命令并等待用户输入 `Y/N` 确认后再执行安装，不静默安装第三方软件。
- 不改变「新建终端」与「连接 SSH」的既有功能。

### 底线（Anti-Goals）

- 同一项目下同一 Agent 类型绝不允许重复登记。
- 首次检测未通过或用户关闭弹窗取消时，不得把未就绪的 Agent 写入 `DockStore`。
- 禁止在主 UI 线程同步阻塞等待 `.bat` 或子进程结束。

---

## 二、方案比较与选型

### 1. 后续添加如何跳过检测

| 方案 | 做法 | 优点 | 代价与问题 | 结论 |
|---|---|---|---|---|
| **方案 A（采用）** | 复用 `%USERPROFILE%\.agent-dock\bootstrap-records\<kind>.json` 记录首次检测通过后的可执行入口与版本；再次添加时检查记录存在且入口文件仍在磁盘上，直接提交 `SessionAction::AddAgent`，不再调用 `Probe` 与弹窗；若记录不存在或入口文件已被卸载删除，则自动进入首次检测弹窗 | 后续添加零等待、无弹窗；同时避免用户卸载 CLI 后静默登记失效路径 | 需在 `DockWorkbenchServices` 新增快速直加分支（绕过重复 `Probe`） | **采用** |
| 方案 B | 仅凭布尔标记跳过检测，不校验记录中的入口文件是否存在 | 实现最简 | 用户卸载或移动 CLI 后仍会静默添加成功，点新建会话才报错 | 放弃 |

### 2. 交互式终端检测弹窗承载方式

| 方案 | 做法 | 优点 | 代价与问题 | 结论 |
|---|---|---|---|---|
| **方案 A（采用）** | 改造现有 [DockBootstrapView.h](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockBootstrapView.h)，继续使用 `ContentDialog` 内嵌原生 `TermControl` + `ConptyConnection`，直接运行随包交付的 `bootstrap-<kind>.bat`（通过 `cmd.exe /d /c`）；脚本退出码 `0` 后宿主做一次快速入口解析、写 `bootstrap-records` 并自动完成添加 | 零外部窗口割裂，与主界面主题一致，原生支持键盘焦点与 `yes`/`no` 交互；复用现有 ConPTY 进程树清理能力 | 需在 `Build-Portable.ps1` / `Build-Distribution.ps1` 中随包复制 `bootstrap-scripts/*.bat` | **采用** |
| 方案 B | 启动外部独立 `cmd.exe` 控制台窗口运行 `.bat` | 无需内嵌 `TermControl` | 脱离 Agent Dock 窗口管理，体验割裂且难以可靠感知关闭与自动回调添加 | 放弃 |

---

## 三、详细设计

### 3.1 `＋` 下拉菜单平铺展示与防重复置灰

#### 菜单结构（[DockSidebar.xaml](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSidebar.xaml#L87-L95) & [TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp)）
- 移除原菜单中的 `AddAgentMenuItem`（「添加 Agent」）。
- 菜单按以下固定顺序展示：
  1. `Codex`（`AgentKind::Codex`）
  2. `DeepSeek Harness`（`AgentKind::Dsh`）
  3. `Antigravity`（`AgentKind::Antigravity`）
  4. `MenuFlyoutSeparator`（分隔线）
  5. `新建终端`（`AddTerminalMenuItem`）
  6. `连接 SSH`（`AddSshMenuItem`）
- **动态状态同步**（在 `AddSessionMenu.Opening` 及 `_RefreshDock()` 中同步）：
  - 遍历 `agent_dock::EnabledDockAgents` 生成/更新顶部的 Agent 菜单项。
  - 若当前无选中项目，或正在执行检测（`_dockProbeRunning`），全部 Agent 菜单项置灰（`IsEnabled(false)`）。
  - 若当前项目已登记某类 Agent（`existingClients` 包含该 `kind`），对应菜单项置灰（`IsEnabled(false)`），文字保留名称或补充 Tooltip「当前项目已添加」，防止重复点击添加。
  - 未添加的 Agent 菜单项可点击，点击后直接调用 `_DockAddAgentByKind(kind)`。

---

### 3.2 点击即添加：首次检测 vs 后续免检测直加

#### 流程设计
```mermaid
flowchart TD
    A[点击平铺菜单中的某个 Agent] --> B{当前项目是否已登记?}
    B -- 是 --> C[直接忽略]
    B -- 否 --> D{检查 bootstrap-records/kind.json}
    D -- 记录存在且入口有效 --> E[跳过检测：直接提交 SessionAction::AddAgent]
    E --> F[左侧栏出现该 Agent 分组并自动同步会话]
    D -- 无记录或入口已失效 --> G[打开交互式终端检测弹窗 DockBootstrapView]
    G --> H[在内置 TermControl 自动运行对应 bootstrap-kind.bat]
    H --> I{脚本退出码 == 0?}
    I -- 否/用户取消 --> J[停留在弹窗，可点「重新检测」或「关闭」]
    I -- 是 --> K[读取检测到的入口并写入 bootstrap-records/kind.json]
    K --> L[自动提交 SessionAction::AddAgent 并关闭弹窗]
```

#### 关键接口调整
1. **[TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp)**：
   - 将 `_DockAddAgent()` 改为 `_DockAddAgent(agent_dock::AgentKind kind)`，彻底删除原 `ContentDialog`（选择 Agent 类型与填写路径的弹窗）。
   - 调用 `_dockWorkbench->TryFastAddAgent(source, kind, callback)`（或改造现有 `TryKnownBootstrap`）：
     - 若返回 `Submitted`：直接完成添加并刷新侧栏，**全程不弹任何窗口**；
     - 若返回 `MaintenanceRequired`：直接打开改造后的交互式终端检测弹窗 `DockBootstrapView`，自动运行对应 `.bat`；
     - 若返回 `RegistrationFailed`：在侧栏状态栏显示中文失败原因。
2. **[DockWorkbenchServices.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockWorkbenchServices.cpp)**：
   - 改造 `TryKnownBootstrap`（在空路径场景下）：
     - 读取 `%USERPROFILE%\.agent-dock\bootstrap-records\<kind>.json`；
     - 若记录有效且其中记录的 `resolvedExecutable`（或 `configuredPath`）在磁盘上真实存在（`std::filesystem::is_regular_file`），**不再重新运行 `Probe`**，直接提交 `SessionAction::AddAgent`！
     - 若记录不存在，或记录的入口文件已不存在，则返回 `BootstrapReuseResult::MaintenanceRequired`，触发首次交互式终端检测弹窗。
   - 当交互式 `.bat` 检测通过后，将通过的入口路径与时间戳写入 `bootstrap-records\<kind>.json`，保证后续在任何项目添加该 Agent 均可秒级直加。

---

### 3.3 交互式终端检测弹窗与各 Agent 定制 `.bat` 脚本

#### 内嵌终端检测弹窗（[DockBootstrapView.h](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockBootstrapView.h)）
- 弹窗标题：`检测与安装 <Agent名称>`（如 `检测与安装 Codex`）。
- 顶部一行简短状态提示（如「正在运行检测脚本，可在下方终端直接输入 Y/N 交互」）。
- 主体区域：单个全宽、支持键盘交互的原生 `TermControl`（建议高度 `380–420 DIP`，宽度 `720 DIP`），打开后自动将焦点交给 `TermControl`，用户可直接输入 `yes`/`no`、`Y`/`N`、回车或按 `Ctrl+C`。
- 启动命令：
  ```text
  cmd.exe /d /c ""%SCRIPT_PATH%" "%RESULT_FILE%""
  ```
  - 工作目录为运行目录或用户目录，传入 UTF-8 代码页（脚本首行 `chcp 65001 >nul` 防止中文乱码）。
  - `RESULT_FILE` 为本次检测专用的私有临时文件路径（位于 `%USERPROFILE%\.agent-dock\bootstrap\<guid>\result.json`），脚本检测/安装成功后可将解析到的可执行文件绝对路径写入该文件，并以 `exit /b 0` 退出。
  - 若脚本未写 `RESULT_FILE` 但以 `0` 退出，宿主自动调用一次后台 `runtime->Probe({kind, {}})` 作为兜底解析入口路径。
- 弹窗按钮：
  - 主按钮：检测通过后自动触发添加并关闭弹窗（若用户希望先看输出，也可保留“添加 Agent”按钮或在成功后 500ms 自动完成添加；**推荐：退出码 0 且入口核验通过后自动写入记录、提交 `AddAgent` 并关闭弹窗**，实现“点击即添加”的一气呵成体验；失败时主按钮隐藏或禁用）。
  - 次按钮：`重新检测`（终止旧终端进程并重新运行对应 `.bat`）。
  - 关闭按钮：`关闭`（取消本次添加，关闭 ConPTY 进程树，不写入登记）。

#### 随包定制 `.bat` 脚本（位于 `src/agent-dock/bootstrap-scripts/`，构建与分发时复制到 `<运行目录>\bootstrap-scripts\`）

所有脚本统一约定：
- 首行 `@echo off` + `chcp 65001 >nul` + `setlocal EnableExtensions EnableDelayedExpansion`。
- 接收 `%~1` 作为可选结果输出文件路径。
- 先按官方方式检测是否已安装；已安装时直接输出版本与路径、写结果文件并返回 `exit /b 0`。
- 未安装时清晰展示官方来源与推荐安装命令，通过 `set /p ANSWER=...` 支持用户输入 `Y`/`yes`/`N`/`no` 交互确认：
  - 输入 `Y`/`yes` 后在当前终端内直接执行官方推荐安装命令（全程实时输出，命令内部若再弹出 `yes`/`no` 也可直接交互输入），安装结束后自动复检；
  - 输入 `N`/`no` 时提示已取消并返回非零退出码（`exit /b 1`）。

各 Agent 脚本内容规划：

1. **`bootstrap-codex.bat`（Codex）**
   - **检测**：依次检查 `where codex` 及 `codex --version`（支持 `.exe`/`.cmd`）。
   - **官方推荐安装**：若未安装，提示官方来源 `https://developers.openai.com/codex/cli/`，询问 `未检测到 Codex CLI，是否立即运行 npm install -g @openai/codex 进行安装？(Y/N): `；确认后先检查 `where npm`，执行 `call npm install -g @openai/codex`，随后复检 `where codex` 与 `codex --version`。
   - **成功输出**：打印路径与版本，写入结果文件并返回 `0`。

2. **`bootstrap-dsh.bat`（DeepSeek Harness）**
   - **检测**：检查环境变量或 `where dsh` 及 `dsh --version`。
   - **官方推荐安装**：若未安装，打印 DeepSeek Harness 官方仓库与构建指引（`https://github.com/deepseek-ai/deepseek-harness`），询问用户是否已按指引配置好入口或手动输入可执行路径 / 重试检测（`输入 Y 重新检测，或直接输入 dsh 可执行文件绝对路径，输入 N 取消:`），支持交互验证后写入结果文件并返回 `0`。

3. **`bootstrap-antigravity.bat`（Antigravity / `agy`）**
   - **检测**：依次检查 `where agy` 与 `%LOCALAPPDATA%\agy\bin\agy.exe`，验证 `agy --version` 与 `agy --help` 包含 `--conversation`。
   - **官方推荐安装**：若未安装，提示官方来源 `https://antigravity.google/docs/cli-getting-started` 及官方 Windows 安装命令，交互询问 `未检测到 Antigravity CLI (agy)，输入 Y 执行官方安装并复检，或输入 N 取消 (Y/N): `（若官方提供标准 PowerShell/winget 一键安装命令则直接调用，否则打开/展示官方指引并在用户安装完成后按回车复检），复检通过后写入结果文件并返回 `0`。

#### 构建与分发同步
- 在 [Build-Portable.ps1](file:///E:/java/agent-dock/tools/agent-dock/Build-Portable.ps1) 与 [Build-Distribution.ps1](file:///E:/java/agent-dock/tools/agent-dock/Build-Distribution.ps1) 中将 `src/agent-dock/bootstrap-scripts/*.bat` 复制到 `<输出目录>\bootstrap-scripts\`，确保便携版与正式发行 ZIP 均包含完整脚本。

---

## 四、测试与验收方案

### 自动化测试
1. **C++ 单元测试（`ut_app`）**：
   - `DockWorkbenchServicesTests`：
     - 验证存在有效 `bootstrap-records\<kind>.json`（且入口文件存在）时，`TryKnownBootstrap` **不调用 `Probe`**，直接提交 `AddAgent` 并返回 `Submitted`；
     - 验证无记录或记录中的入口文件已删除时，返回 `MaintenanceRequired`。
   - 脚本路径与结果解析测试：验证 `Codex`/`Dsh`/`Antigravity` 映射到各自 `.bat` 文件名，且正确解析有效 `result.json`、拒绝损坏/越界路径。
2. **BAT 脚本冒烟测试（PowerShell / cmd）**：
   - 在隔离 `PATH` 环境下运行 `bootstrap-codex.bat`、`bootstrap-antigravity.bat`、`bootstrap-dsh.bat`：
     - 模拟已安装（临时目录放 mock 可执行文件）→ 返回码 `0` 且写出有效 `result.json`；
     - 模拟未安装并向 stdin 输入 `N` → 提示官方安装信息并干净返回非零退出码，不执行安装。

### 手工 UI 验收
1. **平铺菜单与置灰**：点击侧栏「Agent 与会话」右侧 `＋`，确认顶部依次平铺 `Codex`、`DeepSeek Harness`、`Antigravity`，分隔线下方为 `新建终端`、`连接 SSH`；当前项目已添加的 Agent 呈置灰不可点击状态。
2. **首次添加交互式检测**：清空某个 Agent 的 `bootstrap-records\<kind>.json` 后点击菜单项，确认不再弹旧的选择对话框，直接打开内嵌终端检测弹窗并自动运行对应 `.bat`；终端内可正常键入 `Y`/`N` 交互，检测通过后自动添加到侧栏并关闭弹窗。
3. **后续添加免检测直加**：切换到另一个项目，点击刚才已通过检测的同一 Agent，确认**无任何弹窗、无重新检测等待**，直接出现在当前项目的侧栏 Agent 列表中。

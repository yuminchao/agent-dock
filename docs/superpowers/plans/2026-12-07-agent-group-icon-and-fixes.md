# Agent 分组品牌 SVG 图标、详情预览空内容、启动准备超时及首次添加自动建会话实施计划

> **For agentic workers:** 按任务顺序逐项实现并验证，每完成一个可独立验证的任务即运行测试并检查结果。

**Goal:** 完成侧栏 Agent 分组品牌彩色 SVG 图标替换、修复 Agent 右键「详情」项目记忆预览空内容、为 Codex CLI 探测增加指纹缓存与并行/超时透传、以及修复首次添加 Agent 后自动衔接新建会话。

**Architecture:** 四项改动各自边界清晰、互不耦合：(1) `DockTreeView.h` 抽取统一 `FindDockAgentIconSpec` 并新增 `CreateDockAgentHeaderIcon`；(2) `DockMemoryView.h` 将 `ProjectMemoryDetails` 改为 `noteNames` + `SelectionChanged` + 单槽位 `pendingName` 串行续读；(3) `codex.mjs` 增加 `resolvedExecutable + size + mtimeMs` 原子磁盘缓存与并行探测，`DockCliRuntime.cpp`/`DockSessionController.cpp`/`TerminalPage.Dock.cpp` 放宽超时并透传 `prepare_timeout`；(4) `TerminalPage.Dock.cpp` 在 `_DockAddAgent` 两条成功路径后自动调用 `_DockNewAgentSession`。

**Tech Stack:** C++20 / C++/WinRT / WinUI 2.8（`TerminalApp`）、Node.js ESM（`cli-runtime`、`node:test`）、TAEF / UnitTests（`ut_app`）。

**Spec:** [2026-12-06-agent-group-icon-and-details-preview-design.md](file:///E:/java/agent-dock/docs/superpowers/specs/2026-12-06-agent-group-icon-and-details-preview-design.md)

## Global Constraints

- 保留 `CreateDockChatIcon()` 不变，「最近活跃会话」分组继续使用聊天 SVG。
- `CreateDockAgentHeader()` 在调用 `AppendDockAgentSessionToggle()` 前必须维持精确 2 个子元素：Child 0 为 `TextBlock`（Column 1），Child 1 为图标 `Viewbox`（Column 0）。
- `ProjectMemoryDetails` 任何时候最多只有 1 个在途 `Exchange` 请求，不得并发触发记忆服务 `gate.try_lock()` 忙错误；关闭弹窗后禁止操作 UI 控件。
- Codex 探测缓存必须校验规范化后的 `resolvedExecutable` 与文件 `size` + `Math.trunc(mtimeMs)`；显式 `operation === 'probe'` 绕过缓存实时探测；缓存损坏或目录不可写时静默降级为实时探测。
- 首次添加 Agent 若失败或用户在首次检测弹窗取消，绝不自动新建会话。
- Git 提交遵循 `yyyyMMddHHmmss feat|fix 总结` 格式，不得包含 `Co-authored-by`；开发完成后推送到远端独立分支等待指令。

## Review Focus

- `CreateDockAgentHeaderIcon` 传入未知枚举值（如 `static_cast<AgentKind>(99)`）时回退 `CreateDockChatIcon()` 并保留主题色绑定，不崩溃。
- `ProjectMemoryDetails` 加载出 0 篇项目记忆时不越界访问 `SelectedIndex(0)`，清空预览并显示「该项目暂无记忆」。
- `ProjectMemoryDetails` 在读取文件 A 期间连续切换到 B 再切到 C，最终只保留并展示 C 的正文，`notepadButton` 对应 C 的内容。
- `codex.mjs` 缓存文件被写入非法 JSON 或可执行文件更新（`size`/`mtime` 变化）时自动重探，不抛未捕获异常。
- `_DockAddAgent` 在 `DockBootstrapView` 用户点取消关闭后不误调用 `_DockNewAgentSession`。

---

### Task 1: Agent 分组品牌彩色 SVG 图标

**Files:**
- Modify: `src/cascadia/TerminalApp/DockTreeView.h:247-368`

**Interfaces:**
- Produces:
  - `struct DockAgentIconSpec { std::wstring_view pathData; std::wstring_view brandColor; };`
  - `inline std::optional<DockAgentIconSpec> FindDockAgentIconSpec(AgentKind kind) noexcept;`
  - `inline winrt::Windows::UI::Xaml::Controls::Viewbox CreateDockAgentHeaderIcon(AgentKind kind);`

- [ ] **Step 1: 在 `DockTreeView.h` 中抽出 `FindDockAgentIconSpec(AgentKind)` 并让 `CreateDockAgentMenuIcon` 复用**
  - 按设计文档映射表返回 6 种 `AgentKind` 的 `{pathData, brandColor}`，默认返回 `std::nullopt`。
  - `CreateDockAgentMenuIcon(kind)` 命中时调用 `CreateDockMenuPathIcon(spec->pathData, spec->brandColor)`，未命中回退 `CreateDockMenuPathIcon(DockTerminalMenuPath)`。

- [ ] **Step 2: 新增 `CreateDockAgentHeaderIcon(AgentKind)` 并更新 `CreateDockAgentHeader(const Client&)`**
  - 命中 `FindDockAgentIconSpec(kind)` 时用 `XamlReader::Load` 构造 `Viewbox`（`16×16`、`HorizontalAlignment="Left"`、`VerticalAlignment="Center"`、`IsHitTestVisible="False"`、`AutomationProperties.AutomationId="DockAgentSvg"`），在 `Viewbox.Resources` 定义 `ThemeDictionaries`（`Default`/`Light` 使用品牌色，`HighContrast` 使用 `{ThemeResource SystemColorWindowTextColor}`），内嵌 `Canvas(1024×1024)` + `CompositeTransform(0.875, 0.875, 64, 64)` + `<Path Fill="{ThemeResource AgentBrandBrush}" Data="..." />`。
  - 未命中时回退 `CreateDockChatIcon()` 并保留其 `Path.Fill` 绑定到 `title.Foreground`。
  - 在 `CreateDockAgentHeader` 中移除对品牌 SVG 覆盖 `Path.Fill` 的循环，保持 Child 0 = `title`、Child 1 = `icon`。

---

### Task 2: 修复 Agent 右键「详情」项目记忆预览空内容

**Files:**
- Modify: `src/cascadia/TerminalApp/DockMemoryView.h:67-243`

**Interfaces:**
- Modifies: `agent_dock::memory_ui::ProjectMemoryDetails`（内部字段 `noteNames`、`pendingName`，方法 `Load`、`Create`）

- [ ] **Step 1: 在 `ProjectMemoryDetails` 新增 `std::vector<std::string> noteNames;` 与 `std::string pendingName;`**
- [ ] **Step 2: 改造 `Create()` 与 `Load()` 列表渲染、选中驱动和单槽位串行续读**
  - 清单返回后先 `self->noteNames.clear(); self->notes.Items().Clear();`，遍历 `documents` 追加 `name` 到 `noteNames` 并直接向 `self->notes.Items()` 追加 `TextBlock`（`TextWrapping::Wrap`）。
  - 取消 `IsItemClickEnabled(true)` 与失效的 `ItemClick` 回调，改为监听 `self->notes.SelectionChanged`：取 `SelectedIndex()` 映射 `noteNames[index]` 调用 `Load(view, name)`。
  - 清单非空时自动 `self->notes.SelectedIndex(0)` 触发首篇预览；清空旧 `Items()` 前确保不重复触发。
  - 读取正文期间不禁用 `self->notes`（仅禁用 `self->notepadButton`）；若 `self->busy` 为真且收到非空 `name`，写入 `self->pendingName = std::move(name)` 后返回。
  - 每次后台 `Exchange` 回到 UI 线程置 `self->busy = false` 后，若 `!self->pendingName.empty()`，取出清空并立即发起下一轮 `Load(self, std::move(next))`，丢弃过时渲染结果。

---

### Task 3: Codex CLI 探测指纹缓存、并行探测与超时透传

**Files:**
- Modify: `src/agent-dock/cli-runtime/clients/codex.mjs:1-150`
- Test: `src/agent-dock/cli-runtime/tests/codex.test.mjs`
- Modify: `src/cascadia/TerminalApp/DockCliRuntime.cpp:215-225,310-340`
- Modify: `src/cascadia/TerminalApp/DockSessionController.cpp:339-380`
- Test: `src/cascadia/ut_app/DockSessionControllerTests.cpp`
- Modify: `src/cascadia/TerminalApp/TerminalPage.Dock.cpp:278-291`

**Interfaces:**
- Produces:
  - `codex.mjs`: `probe(request, runtime)` 支持可选 `runtime.probeCachePath`、`runtime.probeTimeoutMs`，日志 `agent_probe_stage_complete` 支持 `cached: true`。
  - `DockSessionController`: 准备阶段超时产出 `OperationError.code == L"prepare_timeout"`，文案 `L"客户端启动准备超时，请稍后重试"`。

- [ ] **Step 1: 为 `codex.test.mjs` 补充失败的探测缓存、失效、降级与并行探测单元测试**
  - 覆盖：(a) `prepare-resume` 首次探测写缓存、第二次命中缓存不再调用子进程；(b) 显式 `operation: 'probe'` 绕过缓存；(c) 可执行文件变化（`size`/`mtimeMs` 变化）自动失效重探；(d) 缓存文件损坏时静默降级实时探测；(e) `--version` 与 `--help` 并行执行。
- [ ] **Step 2: 运行 `node --test src/agent-dock/cli-runtime/tests/codex.test.mjs` 确认新测试失败**
- [ ] **Step 3: 实现 `codex.mjs` 探测指纹缓存、并行探测与 12000ms 默认预算**
  - 默认缓存路径 `%LOCALAPPDATA%\AgentDock\probe-cache-codex.json`（回退 `os.tmpdir()`），按规范化小写 `resolvedExecutable` 索引 `{ size, mtimeMs, version, capabilities }`，原子写入（临时文件 + `rename`），容错降级。
  - 仅在 `request.operation !== 'probe'` 且（未注入 `runtime.runProcess` 或显式传入 `runtime.probeCachePath`）时读缓存；探测成功后始终尝试刷新缓存。
  - 默认总预算 `runtime.probeTimeoutMs ?? 12000`，并行执行 `version` 与 `help`，再按需执行 `resume-help`。
- [ ] **Step 4: 运行 `node --test src/agent-dock/cli-runtime/tests/codex.test.mjs` 确认全部通过**
- [ ] **Step 5: 更新 `DockCliRuntime.cpp`、`DockSessionController.cpp`、`TerminalPage.Dock.cpp` 及控制器单测**
  - `DockCliRuntime.cpp`: `ListSessions` 与 `Prepare` 的 `Execute` 超时由 `10000` 调整为 `20000`。
  - `DockSessionController.cpp`: `Prepared()` 识别 `reply.error && reply.error->code == L"Timeout"` 传出 `L"prepare_timeout"`，`Fail()` 映射中文提示。
  - `TerminalPage.Dock.cpp`: 新增 `code == L"prepare_timeout"` 详细文案分支。
  - `DockSessionControllerTests.cpp`: 补充 `Timeout` → `prepare_timeout` 断言。

---

### Task 4: 首次添加 Agent 自动衔接新建会话

**Files:**
- Modify: `src/cascadia/TerminalApp/TerminalPage.Dock.cpp:1011-1079`

- [ ] **Step 1: 在 `_DockAddAgent(agent_dock::AgentKind kind)` 增加 `findClientId` 并在两条成功出口自动衔接 `_DockNewAgentSession`**
  - 快速直加 `reuse->result == BootstrapReuseResult::Submitted`：刷新后查 `findClientId()`，非空即调用 `_DockNewAgentSession(clientId, {}, workspaceId)`。
  - 首次检测弹窗 `DockBootstrapView` 关闭并复位 `_dockProbeRunning` / `_RefreshDock()` 后：查 `findClientId()`，非空即调用 `_DockNewAgentSession(clientId, {}, workspaceId)`；用户取消时为空，不创建会话。

---

### Task 5: 整仓构建、单测验收与提交推送

- [ ] **Step 1: 运行全部 `cli-runtime` 单元测试**
  - Run: `node --test src/agent-dock/cli-runtime/tests/codex.test.mjs`
  - Expected: 全部 PASS
- [ ] **Step 2: 编译 `TerminalAppLib` 及 `ut_app`（或对应 MSBuild 目标）并运行相关单元测试**
  - 验证零编译错误，`DockSessionControllerTests` 全部通过。
- [ ] **Step 3: 检查 `git diff` 与 `git status`，按规范提交并推送到远端独立开发分支 `ownrepo/feat/agent-group-icon-and-fixes-20261207`**
  - 提交信息格式：`yyyyMMddHHmmss feat|fix 总结`（不含 `Co-authored-by`）。
  - 推送后等待用户验收与打包指令，不主动合入 `master`。

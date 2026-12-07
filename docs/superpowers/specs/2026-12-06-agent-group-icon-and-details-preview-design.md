# Agent 分组品牌 SVG 图标、详情预览空内容、启动准备超时及首次添加自动建会话修复设计

状态：设计草案，待评审；本文不代表相关改动已经实现。  
日期：2026-12-06（2026-12-07 补充 Codex 客户端启动准备超时及首次添加 Agent 自动衔接新建会话修复方案）。  
范围：
- Windows 原生 Agent Dock 侧栏树标题（[DockTreeView.h](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockTreeView.h)）
- Agent 右键「详情」项目记忆预览弹窗（[DockMemoryView.h](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockMemoryView.h)）
- Codex CLI 探测缓存、超时与前台准备错误透传（[codex.mjs](file:///E:/java/agent-dock/src/agent-dock/cli-runtime/clients/codex.mjs)、[DockCliRuntime.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockCliRuntime.cpp)、[DockSessionController.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSessionController.cpp)、[TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp)）
- 新建会话菜单首次添加 Agent 衔接逻辑（[TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp)）

---

## 一、背景与目标

本次包含四项聚焦于侧栏 Agent 分组与会话启动体验的优化与缺陷修复：

1. **Agent 分组图标辨识度不足**：当前侧栏「Agent 与会话」树中，所有 Agent 分组行前都统一显示通用的聊天泡泡 SVG（`CreateDockChatIcon()`），视觉上无法一眼区分 Codex、dsh、Antigravity、Claude Code 等不同 Agent；而「新建会话」菜单已经内置了全部 6 种 Agent 的品牌 SVG 路径与品牌色。
2. **Agent 右键「详情」正文预览始终为空**：在 Agent 分组右键点击「详情」打开项目记忆弹窗后，下方「正文预览」区域默认空白，点击切换文件列表中的任意记忆文件后，预览区依然为空，无法查看正文也无法启用「用记事本打开」。
3. **点击会话偶发/连续报「客户端启动准备失败，请检查配置」**：实测日志显示，用户连续点击恢复 Codex 会话时，`codex.mjs` 的 `probe()` 硬编码 **5 秒总超时** 且每次无缓存地**串行拉起 3 次 `codex.exe`**（`--version`、`--help`、`resume --help`），在 Windows 负载稍高时单次子进程即需 `1.1s ~ 3.0s`，3 次串行频繁击穿 5 秒预算返回 `Timeout`；同时每 30 秒一次的后台 `list-sessions` 也重复执行完整探测，不仅自身常贴近 10 秒红线超时，还会在串行队列中阻塞前台点击。
4. **首次点击「新建会话 → 某 Agent」只添加了 Agent，需要再点一次才建会话**：当当前项目尚未登记该 Agent 时，点击「新建会话」下拉菜单中的 Agent 项会进入 `_DockAddAgent(kind)`；该函数在快速直加或首次检测弹窗成功登记 Agent 后直接返回，未继续调用 `_DockNewAgentSession()`，导致用户必须再点一次菜单才能打开新会话。

### 目标（Goals）

- **G1（分组品牌 SVG 图标）**：将侧栏每个 Agent 分组行前的聊天 SVG 替换为对应 `AgentKind` 的品牌 SVG，保留品牌原色（与「新建会话」菜单配色一致），高对比度模式下自动回退为系统前景色。
- **G2（详情默认预览与切换加载）**：修复 Agent 右键「详情」弹窗中文件列表点击与切换事件，实现弹窗打开加载清单后自动选中并预览第 1 篇项目记忆，点击或键盘上下键切换任意文件时均能稳定展示正文并启用「用记事本打开」。
- **G3（消除 Codex 探测超时与启动阻塞）**：为 Codex `probe()` 增加基于可执行文件指纹（`resolvedExecutable + size + mtimeMs`）的本地磁盘缓存，并支持并行探测与合理超时预算，将日常 `prepare-resume` / `list-sessions` 的探测耗时从 `3.5s ~ 7s` 降至 `< 30ms`；同时细化 `Timeout` 错误透传文案，不再笼统误报「请检查配置」。
- **G4（首次添加 Agent 一步到位新建会话）**：点击「新建会话 → 某 Agent」时，若当前项目尚未登记该 Agent，在登记成功（无论快速直加还是首次检测弹窗通过）后自动紧接着为该新 Agent 新建并打开一个会话，无需用户二次点击。

### 非目标（Non-Goals）

- 不修改「最近活跃会话」分组前的聊天 SVG（继续保留 `CreateDockChatIcon()`）。
- 不新增外部图片/图标资产文件，不改动现有 `AgentKind` 枚举及 6 套内置 SVG 路径数据。
- 不修改 `memory-service` 后端 RPC 协议（已核实 `memory.read_raw` 后端返回完整正常）。
- 不在本次变更中重写 `cli-runtime` 为常驻守护进程（通过缓存 + 并行探测 + 放宽预算即可彻底解决当前超时问题，风险更可控）。

### 底线（Anti-Goals）

- 不破坏 `CreateDockAgentHeader()` 与 `AppendDockAgentSessionToggle()` 之间的子元素顺序契约（Child 0 为标题 `TextBlock`，Child 1 为图标 `Viewbox`，追加展开按钮前必须为 2 个子元素）。
- 不在 `ProjectMemoryDetails` 中引入并发 `Exchange` 调用导致触发记忆服务 `gate.try_lock()` 报错「记忆服务忙」。
- 弹窗关闭后禁止后台回调继续操作已销毁或已关闭的 UI 控件。
- 探测缓存必须强校验可执行文件真实路径与 `stat(size, mtimeMs)`，且仅缓存只读探测结果（`version` + `capabilities`），用户升级/替换/卸载 Codex 后必须自动失效重探，绝不复用脏缓存；显式 `operation === 'probe'`（如手动检测安装）强制绕过缓存实时探测。
- 用户在首次检测弹窗中取消关闭或添加失败时，绝不触发新建会话。

---

## 二、方案比较与选型

### 1. Agent 分组图标配色方式

| 方案 | 做法 | 优点 | 代价与问题 | 结论 |
|---|---|---|---|---|
| **方案 A（采用）** | 复用内置 6 套 Agent SVG 路径并保留品牌原色；通过 `ThemeDictionaries` 在 `HighContrast` 主题下回退 `SystemColorWindowTextColor` | 辨识度高，与右上角「新建会话」菜单视觉完全统一，同时兼顾无障碍高对比度 | 相比同树中的单色文件夹/终端图标色彩更醒目 | **采用** |
| 方案 B | 复用内置 6 套 Agent SVG 路径，继续绑定标题 `TextBlock.Foreground` 随主题单色显示 | 与单色树图标风格一致 | 16×16 小尺寸下不同 Agent 图标辨识度偏弱 | 放弃 |

### 2. 「详情」弹窗文件切换与预览驱动方式

| 方案 | 做法 | 优点 | 代价与问题 | 结论 |
|---|---|---|---|---|
| **方案 A（采用）** | 参照同文件 `View::Create` 已验证模式：用 `std::vector<std::string> noteNames` 与 `ListView.Items()`（直接放 `TextBlock`）一一映射，由 `SelectionChanged` 统一驱动正文加载；清单加载完成后自动选中第 0 项；增加单槽位 `pendingName` 串行续读机制 | 同时修复鼠标点击、键盘方向键切换和首次打开空白问题；天然避开 `ListViewItem` 容器导致的 `ClickedItem` 类型不匹配；快速连续切换不丢单且不触发服务忙 | 需在 `ProjectMemoryDetails` 增加约 20 行状态与续读逻辑 | **采用** |
| 方案 B | 仅将 `ItemClick` 中的 `try_as<ListViewItem>()` 改为 `try_as<TextBlock>()` 或从 `Tag` 取值 | 改动行数最少 | 首次打开依然空白；不支持键盘上下键切换；加载中切换会被 `busy` 吞掉 | 放弃 |

### 3. Codex CLI 启动准备超时修复方式

| 方案 | 做法 | 优点 | 代价与问题 | 结论 |
|---|---|---|---|---|
| **方案 A（采用）** | 在 `codex.mjs` 引入基于 `resolvedExecutable + size + mtimeMs` 的本地只读探测缓存（显式 `probe` 操作绕过缓存，非 `probe` 操作命中即跳过 3 次子进程）；未命中时并行执行 `--version` 与 `--help`，探测总预算放宽至 `12000ms`，C++ 层 `prepare-*` / `list-sessions` 超时同步放宽至 `20000ms`；并将 `Timeout` 透传为 `prepare_timeout` 区分文案 | 彻底消除日常 3 次子进程重复开销（耗时从 4~7s 降至 <30ms），同时彻底修复后台 `list-sessions` 频繁 10s 超时的问题；改动面小、风险低、兼容单元测试注入的 `runtime` | 需原子写缓存文件并处理并发读写容错（损坏/不可写时静默降级为实时探测） | **采用** |
| 方案 B | 仅把 `5000ms` 改成 `15000ms`，不加缓存也不并行 | 改动仅 2 行 | 每次点击会话和每 30 秒后台同步仍要白白拉起 3 次 `codex.exe`，打开会话体感依然卡顿 5~9 秒 | 放弃 |
| 方案 C | 将 `cli-runtime` 重写为常驻后台进程池 | 省去每次 `node.exe` 启动（~500ms） | 架构改动大，涉及进程生命周期/崩溃重启/安全隔离重构，超出本次范围 | 暂缓 |

### 4. 首次添加 Agent 衔接新建会话方式

| 方案 | 做法 | 优点 | 代价与问题 | 结论 |
|---|---|---|---|---|
| **方案 A（采用）** | 在 `TerminalPage::_DockAddAgent(kind)` 的两个成功出口（快速直加 `Submitted` 返回后、以及首次检测弹窗 `DockBootstrapView` 关闭且确认已登记该 `kind` 后），从最新 `_DockSnapshot()->Clients(workspaceId)` 读取新登记的 `client.id` 并直接调用 `_DockNewAgentSession(client.id, {}, workspaceId)` | 改动极小（仅 UI 编排层），不侵入 `DockSessionController` 事务边界；同时覆盖快速直加与首次检测弹窗两条路径；取消弹窗不会误建会话 | 依赖 `TryQuickAddAgent` 与 `DockBootstrapView` 在完成时已把新 Agent 写入 `DockStore`（已核实满足） | **采用** |
| 方案 B | 在 `DockSessionController` 处理 `SessionAction::AddAgent` 时强制顺带执行 `CreateSession` | 后台单动作完成 | 破坏 `AddAgent` 的纯粹语义，影响不需要自动建会话的测试与调用方 | 放弃 |

---

## 三、详细设计

### 3.1 Agent 分组行品牌 SVG 图标（[DockTreeView.h](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockTreeView.h)）

#### 1. 抽出统一的 Agent 图标元数据
在 `agent_dock` 命名空间内新增轻量结构与查找函数，消除 `CreateDockAgentMenuIcon` 与分组标题图标双份维护 `switch` 的风险：

```cpp
struct DockAgentIconSpec
{
    std::wstring_view pathData;
    std::wstring_view brandColor;
};

inline std::optional<DockAgentIconSpec> FindDockAgentIconSpec(AgentKind kind) noexcept;
```

映射关系与现有菜单完全一致：

| `AgentKind` | 路径常量 | 品牌原色 |
|---|---|---|
| `Codex` | `DockAgentCodexPath` | `#10A37F` |
| `Dsh` | `DockAgentDeepSeekPath` | `#4D6BFE` |
| `Antigravity` | `DockAgentAntigravityPath` | `#4285F4` |
| `ClaudeCode` | `DockAgentClaudePath` | `#D97757` |
| `OpenCode` | `DockAgentOpenCodePath` | `#6E7681` |
| `Pi` | `DockAgentPiPath` | `#3E4D70` |
| 其他未知值 | `std::nullopt` | 回退 `CreateDockChatIcon()` |

- `CreateDockAgentMenuIcon(AgentKind kind)` 同步改为调用 `FindDockAgentIconSpec(kind)`，未命中时维持回退 `CreateDockMenuPathIcon(DockTerminalMenuPath)`。

#### 2. 新增 `CreateDockAgentHeaderIcon(AgentKind kind)`
- 命中 `FindDockAgentIconSpec(kind)` 时，通过 `XamlReader::Load` 构造 `Viewbox`：
  - 外框与对齐：`Width="16" Height="16" HorizontalAlignment="Left" VerticalAlignment="Center" IsHitTestVisible="False"`，`AutomationProperties.AutomationId="DockAgentSvg"`。
  - 主题画刷（参考 [DockSessionIcon.h](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSessionIcon.h#L131)）：在 `Viewbox.Resources` 内定义 `ThemeDictionaries`，`Default` 与 `Light` 使用 `<SolidColorBrush x:Key="AgentBrandBrush" Color="<brandColor>" />`，`HighContrast` 使用 `<SolidColorBrush x:Key="AgentBrandBrush" Color="{ThemeResource SystemColorWindowTextColor}" />`。
  - 坐标系与留白：内嵌 `Canvas Width="1024" Height="1024"`，应用与 `CreateDockChatIcon()` / `CreateDockTerminalIcon()` 一致的 `CompositeTransform ScaleX="0.875" ScaleY="0.875" TranslateX="64" TranslateY="64"`，内含单个 `<Path Fill="{ThemeResource AgentBrandBrush}" Data="<pathData>" />`。
- 未命中（未知 `AgentKind`）时，直接返回 `CreateDockChatIcon()`。

#### 3. 更新 `CreateDockAgentHeader(const Client& client)`
- 将原 `CreateDockChatIcon()` 替换为 `CreateDockAgentHeaderIcon(client.kind)`。
- **删除**原代码中把 `chat.Child().as<Canvas>().Children()` 的 `Path.Fill` 强行绑定到 `title.Foreground` 的逻辑（否则会覆盖品牌原色）；仅当未知类型回退到聊天图标时，才沿用随主题前景色。
- **保留原有列与子元素顺序**：
  - `Column 0`（宽 20 DIP）：图标 `Viewbox`（Index 1）；
  - `Column 1`（`*`）：标题 `TextBlock`（Index 0）；
  - `Column 2`（宽 28 DIP）：后续由 `AppendDockAgentSessionToggle` 追加的展开/收起按钮（Index 2）。
- 保留 `CreateDockChatIcon()` 不变，[TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp#L2125) 中的「最近活跃会话」分组不受影响。

---

### 3.2 Agent 右键「详情」正文预览为空的根因与修复（[DockMemoryView.h](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockMemoryView.h)）

#### 1. 根因确认
链路：`TerminalPage::_DockAgentMenu` → `_DockShowAgentDetails` → `agent_dock::memory_ui::ProjectMemoryDetails::Create`。

1. **核心根因（点击/切换文件始终为空）**：
   - `ProjectMemoryDetails::Load()` 向 `self->notes.Items()` 直接追加的是 `ListViewItem` 对象，文件名存于 `item.Tag()`，显示文本 `TextBlock` 存于 `item.Content()`（`DockMemoryView.h` 第 156–162 行）。
   - 在 WinUI / UWP `ListView` 中，当 `Items` 成员本身是 `ListViewItem` 容器时，`ItemClick` 事件传入的 `args.ClickedItem()` 返回的是**容器的 `Content`（即 `TextBlock`）**而非 `ListViewItem` 容器本身。
   - 因此 `args.ClickedItem().try_as<ListViewItem>()`（第 202 行）**恒返回 `nullptr`**，点击任何列表项都不会触发 `Load(view, name)`。
   - 同时未监听 `SelectionChanged`，键盘方向键切换选中项同样无法加载预览。
2. **次要根因（首次打开弹窗预览为空）**：
   - `memory.inventory` 返回非空文件列表后（第 149–165 行），没有自动选中第 1 项并触发读取；刷新清单前也未清理 `notes.Items()`。
3. **边界问题（快速切换被丢弃）**：
   - `Load()` 在 `self->busy` 为真时直接 `co_return` 丢弃新请求，并在请求期间禁用 `self->notes` 导致列表失焦。

#### 2. 修复设计
在 `ProjectMemoryDetails` 中做如下改造：

1. **新增状态字段**：
   - `std::vector<std::string> noteNames;`：与 `notes.Items()` 按下标严格一一对应存储记忆文件名。
   - `std::string pendingName;`：单槽位待续读文件名，用于在 `busy == true` 期间承接用户的最新切换目标。
2. **列表渲染与事件绑定**：
   - 清单加载成功进入 UI 线程后，先执行 `self->noteNames.clear(); self->notes.Items().Clear();`，再遍历 `documents`：向 `self->noteNames` 追加 `name`，并直接向 `self->notes.Items()` 追加设置好 `TextWrapping::Wrap` 的 `TextBlock`（不再手动包装 `ListViewItem` 和 `Tag`）。
   - 移除 `IsItemClickEnabled(true)` 和失效的 `ItemClick` 回调，改为监听 `self->notes.SelectionChanged`：读取 `SelectedIndex()` 并按 `noteNames[index]` 调用 `Load(view, name)`。
3. **默认选中第一篇与串行续读流程**：
   ```mermaid
   flowchart TD
       A[打开详情弹窗] --> B[Load 清单 memory.inventory]
       B --> C{documents 是否非空?}
       C -- 否 --> D[状态提示：该项目暂无记忆]
       C -- 是 --> E[填充 noteNames 与 notes 列表]
       E --> F[设置 SelectedIndex = 0]
       F --> G[触发 SelectionChanged -> Load 正文]
       G --> H{当前是否 busy?}
       H -- 是 --> I[写入 pendingName 并返回]
       H -- 否 --> J[后台调用 memory.read_raw]
       J --> K[回 UI 线程，busy = false]
       K --> L{pendingName 是否非空?}
       L -- 是 --> M[取出并清空 pendingName，立即发起下一轮 Load]
       L -- 否 --> N[渲染 preview 正文并启用记事本按钮]
   ```
   - 请求正文期间**不再禁用 `self->notes`**（避免打断用户鼠标/键盘连续切换），仅禁用 `self->notepadButton`，并在状态栏显示「正在读取正文…」。
   - 若请求期间收到新的切换目标 `pendingName`，本轮返回后直接丢弃过时内容并立刻发起 `pendingName` 的读取，保证：
     - 同一时刻至多只有 1 个后台 `Exchange` 请求，绝不触发 `gate.try_lock()` 忙冲突；
     - 最终预览内容和「用记事本打开」的 `previewContent` 一定与当前列表选中项一致。
   - 若某篇文件读取失败（如文件已被外部删除或服务异常），清空 `previewContent` 和 `preview.Text(L"")`，禁用 `notepadButton`，状态栏显示「无法读取此记忆」。

---

### 3.3 Codex 客户端启动准备超时排查与修复

#### 1. 根因确认（基于 2026-12-07 实测日志 `agent-dock.log`）
用户连续 3 次点击恢复 Codex 会话全部报 `code=prepare_failed`（UI 显示「客户端启动准备失败，请检查配置」），且后台 30 秒定时 `list-sessions` 多次超时失败，根因链条如下：

1. **5 秒总预算 + 3 次串行子进程**（[codex.mjs](file:///E:/java/agent-dock/src/agent-dock/cli-runtime/clients/codex.mjs#L98-L147)）：
   - `probe()` 硬编码 `const deadline = performance.now() + 5000`，却串行拉起 3 次 `codex.exe`（`--version` → `--help` → `resume --help`）。
   - Windows 高负载下每次 `codex.exe` 启动耗时 `1.1s ~ 3.0s`，实测 `version` 用去 `2.1s ~ 2.9s` 后，`help` 或 `resume-help` 剩余预算仅 `1.3s ~ 2.0s`，必然触发 `Timeout`。
2. **无探测结果缓存**（[codex.mjs](file:///E:/java/agent-dock/src/agent-dock/cli-runtime/clients/codex.mjs#L14-L17)、[codex-launch.mjs](file:///E:/java/agent-dock/src/agent-dock/cli-runtime/clients/codex-launch.mjs#L19-L20)）：
   - 每次 `prepare-new` / `prepare-resume` / `list-sessions` / `rename-session` 都会新拉 `node.exe` 进程并完整重跑 3 次探测，哪怕同一个 `codex.exe (0.172.0)` 几秒前刚探测成功。
3. **外部进程超时偏紧且后台同步拖慢前台**（[DockCliRuntime.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockCliRuntime.cpp#L221) / [L333](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockCliRuntime.cpp#L333)）：
   - `list-sessions` 与 `prepare-resume` 均使用 `timeout_ms = 10000` 并共用串行 `worker` 队列；`list-sessions` 探测（~4s）+ 扫描目录（~4.8s）常年贴近 10s 红线，一旦超时就会阻塞后续前台点击 10 秒。
4. **超时错误码被吞成通用配置错误**（[DockSessionController.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSessionController.cpp#L342-L377)、[TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp#L283)）：
   - `DockCliRuntime` 已抛出 `OperationError{L"Timeout", ...}`，但 `DockSessionController::Prepared` 一律归为 `prepare_failed`，UI 提示「请检查配置」，误导排查方向。

#### 2. 修复设计

##### (1) Codex 探测结果本地文件缓存 + 并行探测 + 放宽预算（[codex.mjs](file:///E:/java/agent-dock/src/agent-dock/cli-runtime/clients/codex.mjs)）
- **缓存文件位置**：优先使用 `runtime.probeCachePath`（便于单测注入隔离）；生产默认存于 `%LOCALAPPDATA%\AgentDock\probe-cache-codex.json`（若 `LOCALAPPDATA` 不可用则回退 `os.tmpdir()`，读写失败时静默降级为无缓存实时探测）。
- **缓存命中规则**：
  - 仅在 `request.operation !== 'probe'` 且未注入自定义 `runtime.runProcess`（避免破坏现有单测 mock 断言）时启用缓存读取；显式 `operation === 'probe'` 始终实时探测并刷新缓存。
  - 先执行 `resolveEntry(...)` 获得 `resolvedExecutable`，再对 `resolvedExecutable` 执行 `stat()` 取得 `{ size, mtimeMs }`。
  - 若缓存 JSON 中存在对应 `resolvedExecutable`（按大小写不敏感规范化路径匹配）且 `size` 与 `Math.trunc(mtimeMs)` 完全一致、且 `version` 与 `capabilities` 字段校验通过，则**直接命中缓存返回**，跳过 `--version` / `--help` / `resume --help` 3 次子进程，并记录 `agent_probe_stage_complete`（`phase: 'capabilities'`, `cached: true`）便于日志观测。
  - 缓存写入采用「临时文件 + rename」原子写入，防止并发进程写坏 JSON。
- **未命中缓存时的探测优化**：
  - 将 `probe()` 总预算从 `5000ms` 放宽至 `12000ms`（支持通过 `runtime.probeTimeoutMs` 注入覆盖，保留单测超时测试速度）。
  - 将相互独立的 `--version` 与 `--help` 改为 `Promise.all` 并行执行；`help` 返回确认支持 `resume` 后再执行 `resume --help`（总串行深度由 3 次降为 2 次，正常耗时减少约 35%）。

##### (2) 放宽 C++ 侧 CLI 调度超时并透传 `prepare_timeout`
- **[DockCliRuntime.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockCliRuntime.cpp)**：
  - 将 `ListSessions`（第 221 行）与 `Prepare`（第 333 行）的 `Execute` 超时上限从 `10000ms` 放宽至 `20000ms`（命中探测缓存后实际耗时将大幅缩短，20s 作为冷启动/高负载安全兜底）。
- **[DockSessionController.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSessionController.cpp)**：
  - `Prepared()` 中当 `!reply.ok` 且 `reply.error && reply.error->code == L"Timeout"` 时，调用 `Fail(e, L"prepare_timeout")`，其余失败保持 `L"prepare_failed"`。
  - `Fail()` 中为 `L"prepare_timeout"` 映射文案：`L"客户端启动准备超时，请稍后重试"`。
- **[TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp#L280-L285)**：
  - 在会话打开失败详情映射中增加 `code == L"prepare_timeout"` 分支，显示：`L"客户端响应超时（系统繁忙或 CLI 启动较慢），请稍后重试。"`，保留「重试」按钮。

---

### 3.4 首次添加 Agent 自动衔接新建会话（[TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp#L1011-L1079)）

#### 1. 根因确认（基于 2026-12-07 实测日志 `agent-dock.log`）
- 在 `TerminalPage.Dock.cpp` 第 712–718 行，点击「新建会话」菜单中的某 Agent 项时：
  - 若当前项目已有该 Agent（`!existingClientId.empty()`），调用 `_DockNewAgentSession(existingClientId, {}, workspaceId)` 直接新建会话；
  - 若当前项目尚未登记该 Agent，调用 `_DockAddAgent(kind)`。
- 在 `_DockAddAgent(kind)`（第 1045–1070 行）中：
  - 路径 A（快速直加）：`TryQuickAddAgent` 提交 `SessionAction::AddAgent` 成功并返回 `BootstrapReuseResult::Submitted` 后，第 1060 行直接 `co_return`，未创建会话；
  - 路径 B（首次检测弹窗）：`DockBootstrapView` 完成检测并登记 Agent 关闭弹窗后（第 1070 行），同样直接结束协程，未创建会话。
- 因此用户第一次点击只看到左侧出现空的 Agent 分组，必须再点一次菜单才能真正新建会话。

#### 2. 修复设计
在 `TerminalPage::_DockAddAgent(agent_dock::AgentKind kind)` 内增加统一的“查找刚登记 Agent 并自动建会话”逻辑：

```cpp
const auto findClientId = [&]() -> std::wstring {
    if (const auto latest = _DockSnapshot())
    {
        for (const auto& client : latest->Clients(workspaceId))
            if (client.kind == kind) return client.id;
    }
    return {};
};
```

1. **快速直加成功出口**（`reuse->result == agent_dock::BootstrapReuseResult::Submitted`）：
   - 保持 `_dockProbeRunning = false; _RefreshDock();`，随后立即调用 `findClientId()`；
   - 若返回的 `clientId` 非空，自动调用 `_DockNewAgentSession(clientId, {}, workspaceId);` 发起新建会话并打开终端，再 `co_return`。
   - 若 `reuse->result == SourceGone` 或 `RegistrationFailed`，不创建会话，维持现有错误提示/静默返回逻辑。
2. **首次检测弹窗出口**（`bootstrap->Close()` 之后）：
   - 在 `clearProbe` 复位 `_dockProbeRunning = false` 并 `_RefreshDock()` 后，调用 `findClientId()`；
   - 若 `clientId` 非空（说明检测通过且已成功登记该 Agent），自动调用 `_DockNewAgentSession(clientId, {}, workspaceId);`；
   - 若用户点击取消/关闭弹窗（未登记 Agent），`clientId` 为空，静默结束，不误建会话。

---

## 四、验证与验收计划

1. **构建与单元测试**：
   - 编译 `TerminalApp` 及相关测试目标，确认无编译警告/错误。
   - **分组图标测试**：对全部 6 种 `AgentKind` 调用 `CreateDockAgentHeader(client)`，验证 `Children().Size() == 2`、Child 0 为 `TextBlock`、Child 1 为 `Viewbox`（`AutomationId == L"DockAgentSvg"`、`Width == 16`、`Height == 16`）且 `Path.Data` 与对应品牌常量一致；验证「最近活跃会话」仍使用 `CreateDockChatIcon()`。
   - **Codex 探测缓存与超时测试**（`src/agent-dock/cli-runtime/tests/codex.test.mjs` & `DockSessionControllerTests.cpp`）：
     - 验证同一 `resolvedExecutable` 首次探测写入缓存、第二次 `prepare-resume` / `list-sessions` 命中缓存且不再执行子进程；
     - 验证可执行文件 `mtime` 或 `size` 变化后自动失效重探；显式 `probe` 绕过缓存；缓存文件损坏时静默降级不报错；
     - 验证 `prepare` 返回 `Timeout` 时控制器产出 `code == L"prepare_timeout"` 及超时提示文案，非超时失败仍产出 `prepare_failed`。
2. **手动交互验收**：
   - **侧栏分组图标**：在同一项目下查看 Codex、dsh、Antigravity 等分组，确认左侧图标均已变为对应品牌彩色 SVG，与「新建会话」菜单一致；切换亮色/暗色主题确认视觉清晰，展开/收起按钮及拖拽排序正常工作。
   - **右键「详情」预览**：
     - 右键 Agent 分组点击「详情」：弹窗打开后自动选中第 1 个项目记忆文件并在下方立即展示完整正文，「用记事本打开」按钮可用。
     - 鼠标点击切换、键盘上下方向键切换、快速连续切换多个文件：正文标题与内容实时更新且与最终选中项一致，不再出现空白。
     - 对无项目记忆的项目打开「详情」：列表为空、提示「该项目暂无记忆」、不报错崩溃。
   - **Codex 会话启动与后台同步**：
     - 连续打开/恢复多个 Codex 会话并观察 `agent-dock.log`，确认 `list-sessions` 与 `prepare-resume` 命中探测缓存（耗时显著下降，不再出现 `phase: "help" / "resume-help"` 的 `Timeout` 及「客户端启动准备失败」报错）。
   - **首次添加 Agent 自动建会话**：
     - 在一个尚未添加某 Agent（如 Antigravity / Codex）的项目中，点击「新建会话 → 选择该 Agent」，确认**点击一次**即自动完成添加 Agent 分组并立即新建打开终端会话，无需二次点击；首次检测弹窗点击取消时不创建空会话。

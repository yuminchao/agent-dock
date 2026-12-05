# 侧栏交互与 Antigravity（agy）会话同步优化设计

状态：设计草案，待评审；本文不代表相关改动已经实现。  
日期：2026-12-05。  
范围：Windows 原生 Agent Dock 侧栏（`TerminalApp`）与 Antigravity CLI 运行时适配器（`cli-runtime`）。

---

## 一、背景与目标

当前侧栏与 Antigravity（`agy`）集成存在四处明确的体验与功能缺口：

1. **侧栏拖拽导致 Agent 分组与会话层级混乱**：`AgentTree`（WinUI `TreeView`）未禁用默认跨层重排，拖动 Agent 分组时会被错误嵌套进其他分组，或导致会话与 Agent 层级错乱。
2. **Antigravity（`agy`）缺少右键「同步会话」且改名后侧栏不更新**：`agy` 在 UI 菜单、控制器与 `cli-runtime` 中均被跳过了目录同步；用户在 `agy` 中修改会话名称后，左侧栏标题停留在旧名称或“新建会话”。
3. **会话折叠默认条数偏多且不可配置**：当前每个 Agent 分组默认展示 `10` 条会话（硬编码在 `TerminalPage.Dock.cpp`），无法按用户习惯调整。
4. **Agent 行编辑（新建会话）SVG 图标的 hover 展示不稳定**：期望编辑 SVG 默认隐藏、仅在鼠标悬停（hover）Agent 行时展示，折叠/展开图标保持常驻不变；当前实现存在刷新复用节点时强行覆写 `Opacity` 及悬停命中区不完整的问题。
5. **设置弹窗配置分散且不便手动编辑**：当前设置弹窗内的配置分散在 `appearance.json`、`ssh.json` 和注册表 `HKCU\Software\AgentDock\UpdateProxy` 多处，没有统一的带注释配置文件，也无法通过直接编辑 JSON 文件修改设置并生效。
6. **首页「最近会话」未聚焦活跃上下文且缺少启动模式配置**：当前首页右侧「最近会话」直接平铺所有项目的全部历史会话，无法快速回到上次关闭前正在进行的活跃会话；同时缺少配置项让用户选择每次启动时展示首页还是直接恢复上次活跃会话。

### 目标（Goals）

- **G1**：锁定侧栏树层级结构——Agent 分组仅支持在顶层 Agent 分组之间同级拖动调整顺序并持久化；会话节点保持按时间排序、不支持拖动修改位置；原生终端/SSH 标签页既有拖放能力不受影响。
- **G2**：为 `agy`（Antigravity）接入只读目录同步能力，开放右键「同步会话」、初始同步与定时同步；在 `agy` 中新建或修改会话名称后，侧栏通过同步自动更新列表与标题。
- **G3**：将每个 Agent 分组的默认会话折叠上限从 `10` 调整为 `5`，并在「设置与工具 → 外观」中提供可持久化、实时生效的数字配置项。
- **G4**：确保 Agent 分组行的编辑（新建会话）SVG 仅在 hover（及键盘聚焦）时展示，且不被侧栏刷新打断；折叠/展开图标保持现有常驻行为。
- **G5**：将设置弹窗内部的所有持久化设置统一收敛到单一配置文件 `%USERPROFILE%\.agent-dock\dock-settings.json`（兼容 `AGENT_DOCK_UI_PREFS_ROOT`，独立命名避免与 `memory-service` 占用的 `settings.json` 冲突），文件内附完整中文注释并按当前默认值填充，支持直接修改 JSON 文件并热加载生效；同时支持单向只读同步系统 `%USERPROFILE%\.ssh\config` 中的 SSH 连接配置。
- **G6**：首页改版与启动行为可配置——新增后台守护定时任务定期持久化当前「最近活跃会话」快照；每次打开 Agent Dock 时，首页右侧「最近会话」展示最后一次保存的最近活跃会话列表；并在设置弹窗与 `settings.json` 中提供下拉选项，可选择每次打开是「展示首页」还是「恢复活跃会话」。

### 非目标（Non-Goals）

- **NG1**：本次**不**为 `agy` 会话提供侧栏右键「重命名…」功能。经实测 `agy` CLI（`1.5.24`）仅提供 `conversations list / clean / compact`，无离线重命名子命令；直接改写 `agy` 私有 SQLite/pbtxt 文件存在并发写冲突与版本耦合风险，后续待 `agy` 官方提供稳定写接口后再评估。
- **NG2**：会话节点不支持手动拖动排序，保持按时间排序；也不支持跨 Agent 移动会话。
- **NG3**：不改变「最近活跃会话」「终端」「SSH」等固定虚拟分组的相对层级定位（仅参与当前项目下的 Agent 分组同级重排）。

### 底线（Anti-Goals）

- 不允许任何拖拽操作把 Agent 分组变成其他节点的子项，或把会话节点脱离所属 Agent 变成顶层节点。
- 不允许 `agy` 目录同步写入、锁定或损坏 `agy` 的本地数据库文件（严格只读打开，遵循防符号链接与 WAL 校验规范）。
- 不允许因为 hover 逻辑改动导致 Agent 标题右键菜单、点击折叠/展开或键盘导航失效。
- 不允许将 SSH 密码明文写入 `settings.json`（密码继续仅存 Windows 凭据管理器）；用户手工编辑 `settings.json` 出现语法错误时，不允许覆写破坏原文件；不允许修改或写入用户的 `%USERPROFILE%\.ssh\config`。
- 不允许后台守护线程频繁重写 `settings.json`（活跃会话快照必须独立存储），也不允许应用刚启动尚未打开会话时用空列表误覆盖上次保存的活跃会话快照。

---

## 二、方案比较与选型

### 1. 左侧栏 Agent 分组同级拖拽排序

| 方案 | 做法 | 优点 | 代价与问题 | 结论 |
|---|---|---|---|---|
| **方案 A（采用）** | 关闭 `AgentTree` 原生 `CanDragItems`/`CanReorderItems`，改由 Agent 分组行自身的受控 `CanDrag` + `DragStarting`/`DragOver`/`Drop` 处理，落位后通过控制器持久化到 `DockStore` 并重绘 | 彻底消除跨层错乱与错误的子级插入指示线；顺序持久化且与 `DockSidebarPresenter` 稳定节点机制兼容 | 需新增 `ReorderClients` 命令与同级插入位置判定逻辑 | **采用** |
| 方案 B | 保留 WinUI `TreeView` 原生重排，在 `DragItemsCompleted` 中校验层级并回滚 | 改动表面较小 | 拖拽过程中仍会显示“拖入成为子项”的误导提示；事后挪回节点易触发 WinUI `TreeViewNodeVector` 已知崩溃和焦点异常 | 放弃 |

### 2. Antigravity（`agy`）会话同步与标题更新

| 方案 | 做法 | 优点 | 代价与问题 | 结论 |
|---|---|---|---|---|
| **方案 A（采用）** | 新增 `antigravity-catalog.mjs`，沿用 `opencode-catalog.mjs` 的 `node:sqlite` 只读模式读取 `%USERPROFILE%\.gemini\antigravity-cli\conversation_summaries.db`，放开菜单与控制器同步链路 | 包含完整的 `workspace_uris`、`title`、`preview`、`last_modified_time`、`parent_conversation_id`；不截断长标题；纯只读、零进程启动开销、可精确按项目过滤 | 依赖 `conversation_summaries` 表核心列，需做列存在性校验与降级错误码（`UnsupportedMetadataSchema`） | **采用** |
| 方案 B | 调用 `agy conversations list` 子进程解析表格文本 | 不直接读 SQLite | 实测输出不含项目路径（无法按当前项目过滤），且长标题被截断为 `…`，无法准确更新名称 | 放弃 |

### 3. 会话折叠默认数量配置

- **唯一合理方案**：将默认值改为 `5`，在「设置与工具 → 外观」面板新增数字输入控件，持久化至统一设置文件 `settings.json`（`appearance.sessionPreviewLimit` 字段），变更时通过回调立即刷新侧栏。

### 4. Agent 区编辑 SVG hover 展示

- **唯一合理方案**：保持折叠/展开图标（`DockAgentSessionToggle`）常驻；将编辑 SVG（`DockNewAgentSession`）的 hover 状态与 `TreeViewItem` 行区域对齐，并修复 `DockSidebarPresenter::_Apply` 复用节点时误覆写 `Opacity` 的缺陷。

### 5. 设置弹窗统一 JSON 配置文件

| 方案 | 做法 | 优点 | 代价与问题 | 结论 |
|---|---|---|---|---|
| **方案 A（采用）** | 统一读写 `%USERPROFILE%\.agent-dock\settings.json`（JSONC 风格，支持 `//` 注释，复用仓库已有的 `jsoncpp` 注释解析能力），首次启动从旧配置迁移并生成带中文注释的默认文件；监听文件变更 + 打开设置弹窗时重载 | 符合 Windows Terminal 等开发工具习惯；无需引入新解析依赖；文件可读性强、手改即生效 | UI 保存时需按带注释模板原子写回以保留注释 | **采用** |
| 方案 B | 使用标准 JSON，把注释写成 `_comment_*` 字段 | 兼容任意严格 JSON 解析器 | 字段冗余、手改体验差，且结构不干净 | 放弃 |

---

## 三、详细设计

### 3.1 左侧栏 Agent 分组同级拖拽排序（锁定层级）

#### 根因与现状
- [DockSidebar.xaml](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSidebar.xaml#L97) 的 `mux:TreeView` 未关闭 `CanDragItems` / `CanReorderItems`（WinUI 2 默认允许树节点自由重排和跨层嵌套）。
- [TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp#L541) 仅通过 `_DockDropTarget` 接管原生终端标签的拖放，未接管 Agent 分组排序，也未阻止会话节点触发原生树拖拽。

#### 交互与约束规则
1. **禁用 `TreeView` 原生重排**：在 [DockSidebar.xaml](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSidebar.xaml#L97) 与 [DockTreeView.h](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockTreeView.h) 初始化中显式设置：
   - `AgentTree.CanDragItems(false)`
   - `AgentTree.CanReorderItems(false)`
   - 保留 `AllowDrop(true)` 以继续支持原生终端标签页拖放到侧栏。
2. **仅 Agent 分组可拖拽**：
   - 在 `CreateDockAgentHeader` 或 `TerminalPage.Dock.cpp` 构建 Agent 节点时，为 Agent 分组标题行开启 `CanDrag(true)`，并在 `DragStarting` 中写入自定义内部格式（例如 `agent-dock/agent-reorder`，载荷为 `workspaceId` + `clientId`，使用 `DataPackageOperation::Move`）。
   - 会话节点、展开按钮、「最近活跃会话」「终端」「SSH」分组标题均**不开启** `CanDrag`（原生终端标签页继续使用其既有 `DragStarting` 载荷，与 `agent-dock/agent-reorder` 互不冲突）。
3. **仅同项目内的 Agent 分组为合法放置目标**：
   - Agent 标题行注册 `DragOver` / `DragLeave` / `Drop`：
     - `DragOver`：仅当载荷为 `agent-dock/agent-reorder` 且 `workspaceId` 匹配当前项目且 `sourceClientId != targetClientId` 时，接受 `DataPackageOperation::Move` 并设置 `Handled(true)`；根据指针相对当前行中线的 Y 坐标决定插入到目标 Agent **之前**还是**之后**，在目标行顶部或底部显示清晰的水平插入指示线（不出现“嵌套为子项”的框选效果）。
     - 若拖放到会话行、非 Agent 分组行或空白处：`DragOver` 不接受 `agent-dock/agent-reorder`（保持 `DataPackageOperation::None`），松手后无任何变更，层级与位置均保持原样。
     - `Drop`：计算目标位置，提交排序意图到会话控制器，清除插入指示线。

#### 数据模型与持久化
- **控制面契约**（[DockSessionContracts.h](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSessionContracts.h)）：
  - `SessionAction` 新增 `ReorderClients`。
  - `SessionCommand` 携带目标 `workspaceId` 以及重排后的 `clientIds`（或 `sourceClientId` + `targetClientId` + `insertAfter`）。
- **存储层**（[DockStore.h](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockStore.h)、[DockStore.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockStore.cpp)）：
  - 新增 `DockStore::ReorderClients(const std::wstring& workspaceId, const std::vector<std::wstring>& orderedClientIds)`（或在 `_clients` 中按该工作区内的目标顺序重排该工作区的客户端记录）。
  - 校验：`workspaceId` 必须存在；`orderedClientIds` 必须与该工作区当前已登记的客户端集合一一对应（无重复、无缺失、无未知 ID），否则抛 `std::invalid_argument`。
  - 持久化：`_clients` 数组在 `state.json` 中原本即按顺序序列化与反序列化，无需破坏现有 schema 版本（保持版本 1 向后兼容）。
- **控制器与视图同步**（[DockSessionController.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSessionController.cpp)）：
  - 执行 `ReorderClients` 时在副本上调用 `candidate.ReorderClients(...)` → `ports.save(candidate)` → 替换 `*store` → `Publish()`。
  - `DockSidebarPresenter::Render` 通过 `_Sync(tree.RootNodes(), desired)` 复用既有 Agent `TreeViewNode`，保留每个 Agent 的展开/收起状态和下属会话节点，不破坏当前选中会话。

---

### 3.2 Antigravity（`agy`）右键「同步会话」与标题更新

#### 根因与现状
1. [TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp#L1010)：`usesExternalCatalog` 显式排除了 `AgentKind::Antigravity`，导致右键菜单不显示「同步会话」。
2. [DockSessionController.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSessionController.cpp#L509)、[#L832](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSessionController.cpp#L832)、[#L1255](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSessionController.cpp#L1255)：初始登记、手动 `SessionAction::Refresh`、定时 `RefreshSelectedCatalog` 三处均直接跳过 `Antigravity`。
3. [antigravity.mjs](file:///E:/java/agent-dock/src/agent-dock/cli-runtime/clients/antigravity.mjs#L54)：`probe()` 返回 `capabilities.listSessions = false`，且未导出 `listSessions`。

#### `agy` 本地数据来源与解析规范
实测 `agy`（1.5.24）本地存储位于 `%USERPROFILE%\.gemini\antigravity-cli\conversation_summaries.db`（支持环境变量覆盖以便测试，如 `ANTIGRAVITY_CLI_HOME` 或基于 `USERPROFILE` 推导）。

核心表 `conversation_summaries` 包含以下关键字段：
- `conversation_id`（TEXT, PK）：UUID，对应 `nativeId`
- `title`（TEXT）：用户设置或系统生成的会话标题（用户改名后直接更新此列）
- `preview`（TEXT）：首条消息预览（`title` 为空时的标题回退）
- `workspace_uris`（TEXT）：JSON 数组，如 `["file:///E:/java/agent-dock"]`
- `last_modified_time`（DATETIME）：ISO/RFC 风格时间戳，如 `2026-12-05 09:07:24.5447911+00:00`
- `parent_conversation_id`（TEXT）与 `nesting_depth`（INTEGER）：用于识别并排除子代理会话

#### 新增模块：`src/agent-dock/cli-runtime/clients/antigravity-catalog.mjs`
参照 [opencode-catalog.mjs](file:///E:/java/agent-dock/src/agent-dock/cli-runtime/clients/opencode-catalog.mjs) 的安全与只读约束实现 `listSessions(request, runtime)`：
1. **路径与安全校验**：
   - 定位数据库文件（默认 `<home>/.gemini/antigravity-cli/conversation_summaries.db`）。
   - 执行全祖先符号链接检查（`unlinked`）、文件 `dev/ino` 前后一致性检查；对 `-wal` / `-shm` 做同样符号链接检查；当存在 `-wal` 但缺少 `-shm` 时返回 `ReadOnlyMetadataUnavailable`，避免 SQLite 只读打开尝试创建文件。
   - 使用 `node:sqlite` 的 `new DatabaseSync(file, { readOnly: true })` 并执行 `PRAGMA query_only=ON; PRAGMA busy_timeout=50;`。
   - 若数据库文件不存在（全新未启动过 `agy` 的环境），返回空目录页 `{ entries: [], complete: true, sourceRevision, errors: [] }`（或遵循既有缺失策略；推荐：若 `antigravity-cli` 目录不存在或 `conversation_summaries.db` 不存在时返回空且 `complete: true`，避免新安装 `agy` 时报错）。
2. **Schema 校验**：
   - 通过 `PRAGMA table_info(conversation_summaries)` 检查必备列：`conversation_id`、`title`、`preview`、`workspace_uris`、`last_modified_time`、`parent_conversation_id`、`nesting_depth`。缺失任一列则抛出 `UnsupportedMetadataSchema`。
3. **行过滤与项目匹配**：
   - 查询上限 `LIMIT 20001`（超 20000 抛 `MetadataLimit`），总耗时上限 5 秒（超时抛 `Timeout`）。
   - 排除子会话：`parent_conversation_id` 非空或 `nesting_depth > 0` 的记录跳过。
   - 校验 `conversation_id` 符合 UUID 正则（`conversationIdPattern`）。
   - 解析 `workspace_uris` JSON 数组：将 `file:///` URI 转为 Windows 本地路径（处理 URI 解码与前导斜杠），对存在路径执行 `realpath` 归一化（目录已删除时按规范化字符串比对），与当前 `request.scope.projectPath` 匹配后纳入结果。
4. **标题与时间计算**：
   - 标题优先取 `title.trim()`；若为空则取 `preview` 经单行空白折叠并截断（例如最多 120 字符）作为展示标题；若两者皆空则回退 `conversation_id`。
   - `updatedAt`：解析 `last_modified_time` 为 UTC 毫秒时间戳（兼容空格分隔日期时间与小数秒超过 3 位的格式，如 `2026-12-05 09:07:24.5447911+00:00` → 截断微秒/百纳秒到毫秒后 `Date.parse`）。
5. **修订号与分页**：
   - 按 `nativeId` 稳定排序，基于 `[project, evidence]` 计算 SHA-256 `sourceRevision`；支持每页 200 条与 `cursor` / `SourceRevisionMismatch` 校验（与 `codex-catalog.mjs` / `opencode-catalog.mjs` 协议完全一致）。

#### `antigravity.mjs` 与 C++ 宿主接入
1. **[antigravity.mjs](file:///E:/java/agent-dock/src/agent-dock/cli-runtime/clients/antigravity.mjs)**：
   - `probe()` 返回 `capabilities.listSessions = true`。
   - 导出 `listSessions(request, runtime)`：先执行 `probe` 校验客户端入口，再委托 `antigravity-catalog.mjs` 读取目录。
2. **[TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp#L1002-L1029)**：
   - 移除 `agent->kind != agent_dock::AgentKind::Antigravity` 的特判，让 `Antigravity` 的 Agent 右键菜单正常显示「同步会话」。
3. **[DockSessionController.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSessionController.cpp)**：
   - 移除第 509 行（初始登记跳过刷新）、第 832 行（`SessionAction::Refresh` 短路返回）、第 1255 行（`RefreshSelectedCatalog` 定时同步跳过）三处针对 `AgentKind::Antigravity` 的排除分支。
   - 同步结果进入既有 `CatalogPage`（第 699–731 行）：
     - 新发现的 `agy` 会话自动登记为历史会话；
     - 已登记会话若 `metadata.title` 变化，自动调用 `candidate.RenameSession(found->id, metadata.title)` 持久化并触发 `Publish()`，左侧栏及「最近活跃会话」随之更新；
     - `updatedAt` 同步更新以保证时间排序准确。

---

### 3.3 会话折叠默认数量改为 5 且支持在「外观」设置中修改

#### 现状
- [TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp#L2053)：`constexpr uint32_t previewLimit = 10;` 硬编码。
- [DockSidebar.xaml](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSidebar.xaml#L185-L191) 的 `AppearancePanel` 目前只有深/浅色主题单选框，保存在 `%USERPROFILE%\.agent-dock\appearance.json`（参见 [DockSidebar.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSidebar.cpp#L32-L53)）。

#### 设计细节
1. **默认值与范围**：
   - 默认值：`5`。
   - 合法范围：`1` 到 `50`（整数）；配置文件缺失、非整数或越界时自动回退/钳制到合法值（缺失或非法回退 `5`，数值越界钳制到 `[1, 50]`）。
2. **外观设置 UI**（[DockSidebar.xaml](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSidebar.xaml#L185-L191)）：
   - 在 `AppearancePanel` 中主题选项下方新增“会话折叠”配置区块：
     - 标题说明：“每个 Agent 默认显示会话数”（副说明：“超出部分将折叠，点击展开按钮可查看全部”）。
     - 控件：`mux:NumberBox`（`x:Name="SessionPreviewLimitBox"`，`Minimum="1"`，`Maximum="50"`，`SmallChange="1"`，`SpinButtonPlacementMode="Compact"`，`AutomationProperties.AutomationId="DockSessionPreviewLimit"`）。
   - 值变更（确认或点击步进按钮）后校验整数范围，触发更新并立即保存。
3. **持久化**（[DockSidebar.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSidebar.cpp) & [DockSidebar.h](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSidebar.h)）：
   - 统一接入第 3.5 节的 `settings.json`（字段 `appearance.sessionPreviewLimit`），通过统一设置模块原子写回，不再单独写 `appearance.json`。
   - `DockSidebar` 暴露：
     - `uint32_t SessionPreviewLimit() const { return _sessionPreviewLimit; }`
     - `void SetSessionPreviewLimit(uint32_t limit);`
     - `std::function<void(uint32_t)> SessionPreviewLimitChanged;`
4. **侧栏渲染接入**（[TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp#L2053)）：
   - 将 `constexpr uint32_t previewLimit = 10;` 替换为 `const uint32_t previewLimit = sidebar->SessionPreviewLimit();`。
   - 订阅 `sidebar->SessionPreviewLimitChanged`，数值变化后调用 `_QueueDockRefresh()` 立即重绘侧栏。
   - 选中会话位于折叠区间之外时，继续沿用现有 `leadingCount = selectedIndex > previewLimit ? previewLimit - 1 : previewLimit` 逻辑确保当前选中项始终可见（当 `previewLimit == 1` 且选中第 2 项以后时，`leadingCount = 0`，展示当前选中项 + 展开按钮）。

---

### 3.4 Agent 区编辑 SVG 改为 hover 展示，折叠 icon 保持现状

#### 根因与现状
- [DockTreeView.h](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockTreeView.h#L267-L312) 中 `DockNewAgentSession`（编辑 SVG）初始 `Opacity = 0`、`IsHitTestVisible = false`，通过 `row.PointerEntered` / `PointerExited` 切换显隐；`DockAgentSessionToggle`（折叠/展开箭头）在第 2 列常驻显示。
- 存在两处缺陷：
  1. [DockSidebarPresenter.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSidebarPresenter.cpp#L72-L78) 在刷新复用 Agent 节点时执行了 `previousPlus.Opacity(nextPlus.Opacity());`，由于 `nextPlus` 新建时 `Opacity` 恒为 `0`，任意一次侧栏刷新（如定时同步、状态变更）都会把正在 hover 的编辑图标强行隐藏，且未同步 `IsHitTestVisible`。
  2. `PointerEntered`/`PointerExited` 仅绑定在内层 `row` Grid 上；当鼠标位于 `TreeViewItem` 容器边缘或鼠标移出后未触发退出时，状态容易不一致。

#### 设计细节
1. **折叠 icon 保持现状**：
   - `DockAgentSessionToggle` 维持第 2 列常驻可见（有子会话时 `Visible`，无子会话时 `Collapsed`），布局、图标与点击逻辑不做改动。
2. **编辑 SVG 仅在 hover / 键盘聚焦时展示**：
   - `DockNewAgentSession` 默认状态固定为 `Opacity = 0`、`IsHitTestVisible = false`。
   - 当鼠标 hover 到该 Agent 行时显示（`IsEnabled ? 1.0 : 0.4`，`IsHitTestVisible = true`）；鼠标离开行区域且按钮未处于键盘焦点时隐藏（`Opacity = 0`，`IsHitTestVisible = false`）。
   - 同时保留按钮的 `IsEnabledChanged` 监听：当 `DockSidebarPresenter::_Apply` 仅更新 `previousPlus.IsEnabled(nextPlus.IsEnabled())` 时，自动调用 `updateEdit()` 按当前 `hovering || keyboardFocus` 状态刷新 `Opacity`，**删除** `DockSidebarPresenter.cpp` 第 77 行的 `previousPlus.Opacity(nextPlus.Opacity())`。
   - 若鼠标 hover 发生在 `TreeViewItem` 容器级（外层填充区域），可通过在 `InitializeDockTreeContent` 或容器关联时转发/共享行 hover 状态，确保鼠标停在整行任意位置都能稳定触发编辑图标显示。

---

### 3.5 设置弹窗统一 JSON 配置文件（带中文注释与热加载）

#### 现状盘点（设置弹窗全部页签）
核对 [DockSidebar.xaml](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockSidebar.xaml#L170-L216) 与 [TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp#L352-L534)：
- **外观（Appearance）**：主题（原 `appearance.json`）+ 新增的会话默认展示数。
- **更新（Update）**：HTTP 代理 IP 与端口（原注册表 `HKCU\Software\AgentDock\UpdateProxy`）。
- **SSH**：已保存的 SSH 连接列表（原 `ssh.json`；密码仅存 Windows 凭据管理器，不落盘）。
- **长期记忆 / 聊天历史 / 终端菜单 / 窗口布局**：均为数据浏览器或原生菜单入口，无独立持久化设置项。
- *说明*：`sidebar-width.json` 与 `sidebar-split.json` 属于窗口拖动产生的布局几何状态，不在设置弹窗内，继续独立保存，避免拖动侧栏宽度或分隔线时高频重写 `settings.json`。

#### 配置文件路径与默认模板
- **路径**：`%USERPROFILE%\.agent-dock\dock-settings.json`（若设置了合法绝对路径的 `AGENT_DOCK_UI_PREFS_ROOT`，则使用 `<AGENT_DOCK_UI_PREFS_ROOT>\dock-settings.json`；不复用 `settings.json` 以免与 `memory-service` 内部的严格 JSON 记忆开关文件冲突）。
- **格式**：UTF-8 带 `//` 中文注释的 JSON（JSONC），由项目现有 `jsoncpp`（`allowComments = true`）直接解析。
- **默认文件内容**（首次创建时按当前默认值写入）：

```jsonc
{
  // Agent Dock 设置配置文件（支持 // 注释；修改保存后自动生效）

  // 外观设置
  "appearance": {
    // 侧栏与设置弹窗主题："default"（跟随默认）、"dark"（黑色）、"light"（白色）
    "theme": "default",
    // 每个 Agent 分组默认显示的会话数量（超出部分折叠，范围 1~50）
    "sessionPreviewLimit": 5
  },

  // 启动设置
  "startup": {
    // 每次打开 Agent Dock 时的默认行为："home"（展示首页）、"restoreActiveSessions"（恢复上次活跃会话）
    "behavior": "home"
  },

  // 更新设置
  "update": {
    // 检查和下载更新使用的 HTTP 代理 IP（留空表示使用系统代理）
    "proxyHost": "",
    // HTTP 代理端口（1~65535；与 proxyHost 同时填写或同时留空）
    "proxyPort": ""
  },

  // SSH 连接配置（密码仅保存在 Windows 凭据管理器，不写入此文件）
  "ssh": {
    // 是否单向只读同步系统 %USERPROFILE%\.ssh\config 中的 SSH 连接（不会修改系统文件）
    "syncSystemConfig": true,
    // 按连接名称索引的自定义连接字典（与系统 .ssh/config 同名时优先使用此处配置），示例：
    // "my-server": {
    //   "host": "127.0.0.1",
    //   "port": "22",
    //   "user": "root",
    //   "useKey": false,
    //   "key": ""
    // }
    "profiles": {}
  }
}
```

#### 统一设置模块设计（如 `DockSettings.h` / `DockSettings.cpp`）
1. **结构化内存模型**：
   - `DockSettings` 包含 `appearance`（`theme`、`sessionPreviewLimit`）、`update`（`proxyHost`、`proxyPort`）、`ssh`（`profiles`，复用 `agent_dock::ssh::Connection` 与现有 `Validate` 校验规则）。
2. **首次迁移与默认生成**：
   - 若 `settings.json` 不存在：依次尝试读取旧版 `appearance.json`、`ssh.json` 与注册表 `HKCU\Software\AgentDock\UpdateProxy` 合并到默认值中，然后原子写入带完整中文注释的 `settings.json`（不删除旧文件以保证降级回滚安全）。
   - 若 `settings.json` 已存在：解析并校验各字段；缺失字段自动补齐默认值，非法字段回退默认值或按安全规则拒绝（如单条 SSH 配置非法时跳过/报错，不崩溃）。
3. **保存与注释保留**：
   - 任何通过设置弹窗 UI 修改的项（切换主题、修改会话折叠数、保存/删除 SSH 连接、执行更新时保存代理）统一调用 `DockSettings::Save()`，按固定带注释模板原子写入（临时文件 + `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`），确保文件内中文注释始终完整清晰。
   - 更新代理保存时，同时保留与 `RunDockUpdate` 既有接口的兼容（不再以注册表为主存储，以 `settings.json` 为单一事实来源）。
4. **手动修改 JSON 生效（热加载）**：
   - **文件监听**：在设置目录启动轻量目录变更监听（防抖约 200ms，忽略自身刚写入的同时间/同内容变更），检测到 `settings.json` 被外部修改后在后台解析，解析成功即切回 UI 线程应用：
     - `appearance.theme` 变更 → 更新主题单选框并调用 `SelectTheme`；
     - `appearance.sessionPreviewLimit` 变更 → 更新数字输入框并刷新侧栏树；
     - `update.proxyHost` / `proxyPort` 变更 → 同步更新「更新」页签输入框；
     - `ssh.profiles` 变更 → 刷新「SSH」页签下拉列表与连接菜单。
   - **打开弹窗兜底重载**：每次点击齿轮打开「设置与工具」弹窗时，按文件修改时间检查是否需要重载一次，确保即使目录监听偶发丢失也能立即反映最新 JSON 内容。
   - **容错保护**：用户编辑 `settings.json` 期间出现半成品/语法错误或字段校验失败时，保留上次有效内存设置，**不覆写**用户正在编辑的文件，并在侧栏状态栏提示中文原因（如“配置文件格式有误，已保留当前生效设置”）。
5. **系统 `~/.ssh/config` 单向只读同步**：
   - **开关控制**：由 `settings.json` 中的 `ssh.syncSystemConfig`（默认 `true`）控制；设为 `false` 时仅使用 `ssh.profiles`。
   - **只读解析规则**：只读解析 `%USERPROFILE%\.ssh\config`（文件不存在时返回空，大小上限 1MB）：
     - 忽略 `#` 注释与空行，支持 `Key Value` 与 `Key=Value`（键名大小写不敏感）。
     - 仅提取具体 `Host` 别名，跳过包含通配符（`*`、`?`）或否定前缀（`!`）的模式；遇到 `Match` 块时跳过直至下一个 `Host` 块。
     - 映射字段：`HostName`（缺省为 `Host` 别名）、`Port`（缺省 `"22"`）、`User`（可缺省）、`IdentityFile`（展开 `~/` 或 `~\` 为 `%USERPROFILE%`，标记 `useKey = true`）。
   - **合并与优先级**：合并系统条目与 `settings.json` 的 `ssh.profiles`；同名时以 `settings.json` 优先。
   - **启动行为**：
     - 来自 `settings.json` 的自定义/覆盖连接：沿用 `DockSsh::Commandline`（支持已保存凭据、显式端口/账号/密钥）。
     - 仅来自系统 `~/.ssh/config` 的连接：直接以 `"<ssh.exe>" -- <alias>` 启动，保留 `ProxyJump`、`ProxyCommand`、`ForwardAgent` 等原生 OpenSSH 配置完整生效。
   - **UI 交互与保护**：
     - 「连接 SSH」菜单直接展示合并后的全部连接；设置弹窗 SSH 页签下拉列表对系统来源条目展示来源提示（如 `（系统 .ssh/config）`）。
     - 在设置弹窗中对系统条目点击「保存」会在 `settings.json` 中写入同名覆盖配置，**绝不写入或修改 `~/.ssh/config`**；点击「删除」仅删除 `settings.json` 中的自定义/覆盖记录（系统只读条目禁用删除，删除覆盖项后自动恢复展示系统条目）。
6. **快捷入口（建议）**：
   - 在设置弹窗左侧菜单底部或标题栏提供“打开配置文件”按钮，直接用系统默认编辑器打开 `settings.json`，方便用户修改。

---

### 3.6 首页改版：守护线程定时保存最近活跃会话与启动行为配置

#### 现状
- [TerminalPage.xaml](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.xaml#L60-L124) 中的 `DockHome` 为左右两栏：左侧 `最近项目`（`DockHomeProjects`），右侧 `最近会话`（`DockHomeSessions`）。
- [TerminalPage.Dock.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/TerminalPage.Dock.cpp#L1875-L1972) 的 `_RefreshDockHome()` 当前直接遍历 `_dockWorkbench->StartupWorkspaces()` 把所有项目的全部会话塞进右侧列表，未区分上次真正活跃的会话。
- [DockWorkbenchServices.cpp](file:///E:/java/agent-dock/src/cascadia/TerminalApp/DockWorkbenchServices.cpp#L238-L252) 已有工作台后台串行队列与定时调度基础设施（`ThreadPoolTimer`）。

#### 方案选型与核心设计

1. **独立快照文件（与 `settings.json` 解耦）**：
   - 路径：`%USERPROFILE%\.agent-dock\last-active-sessions.json`（兼容 `AGENT_DOCK_UI_PREFS_ROOT` 覆盖）。
   - 不写入 `settings.json`，避免守护线程定时落盘干扰用户手动编辑 `settings.json` 或触发设置热加载。
   - JSON 结构（版本 1）：
     ```json
     {
       "version": 1,
       "savedAtUtcMs": 1796471600000,
       "sessions": [
         {
           "workspaceId": "{...}",
           "agentId": "{...}",
           "appSessionId": "{...}",
           "name": "会话标题",
           "workspaceName": "项目名",
           "agentName": "Antigravity"
         }
       ]
     }
     ```
2. **后台守护定时保存（`DockWorkbenchServices`）**：
   - 在 `DockWorkbenchServices` 初始化就绪后启动周期性守护定时任务（建议每 **15 秒**执行一次，走工作台后台线程，不阻塞 UI）：
     - 从控制器快照收集所有处于 `InstancePhase::Running`（运行中）的会话，按与侧栏「最近活跃会话」一致的规则排序（项目名 → 项目 ID → `openedOrder`）。
     - **防误覆盖保护（关键）**：
       - 启动后尚未有任何会话进入过 `Running` 状态前，**不覆盖**磁盘上已有的 `last-active-sessions.json`（防止应用刚打开停在首页时，守护线程把上次保存的活跃会话清成空数组）。
       - 若本轮周期内曾经打开过活跃会话，之后用户主动把所有活跃会话全部关闭，则允许写回空列表（或保留空列表并记录变更）；窗口正在退出销毁标签阶段停止守护定时器，不把销毁过程中的半关闭状态写入快照。
     - 仅当序列化内容相对上次已写入快照发生变化时才原子落盘（临时文件 + `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`），减少无效磁盘写入。
3. **首页右侧「最近会话」改版**：
   - 每次打开 Agent Dock 展示首页时，`_RefreshDockHome()` 左侧 `最近项目` 保持不变，右侧 `最近会话` 改为读取 `last-active-sessions.json` 中最后一次保存的最近活跃会话列表：
     - 与当前 `WorkbenchSnapshot` 核对身份（`workspaceId` + `agentId` + `appSessionId` 仍存在且未归档），显示最新的会话标题、项目名与 Agent 名（`workspaceName · agentName`）；若某条历史快照对应的项目或会话已被移除则自动过滤。
     - 若快照不存在或过滤后为空，右侧显示空状态文案「暂无最近活跃会话」。
     - 点击任意条目直接调用现有 `_DockActivate(session.key)` 恢复并聚焦该会话（自动隐藏首页）。
4. **设置弹窗与 `settings.json` 启动行为配置**：
   - **配置文件**：在 `settings.json` 中新增 `startup.behavior` 字段：
     - `"home"`（默认值）：每次打开展示首页。
     - `"restoreActiveSessions"`：每次打开自动恢复最后一次保存的最近活跃会话。
     - 非法值自动回退 `"home"`。
   - **设置弹窗 UI**：在「设置与工具 → 外观」面板（会话折叠数下方）新增「启动行为」下拉框（`ComboBox x:Name="StartupBehaviorBox"`，`AutomationProperties.AutomationId="DockStartupBehavior"`），包含两项：
     - `展示首页`（对应 `"home"`）
     - `恢复活跃会话`（对应 `"restoreActiveSessions"`）
     - 选择后立即通过 `DockSidebar::UpdateSettings` 原子写入 `settings.json`，同样支持手改 `settings.json` 热加载同步下拉框状态。
   - **启动执行流程**：
     - 窗口启动、工作台模型进入 `Ready` 且无外部命令行指定启动动作时，读取 `settings.startup.behavior`：
       - 若为 `"home"`：保持展示 `DockHome`，右侧渲染最后一次保存的最近活跃会话。
       - 若为 `"restoreActiveSessions"`：读取 `last-active-sessions.json` 并过滤出仍有效的会话列表；若列表非空，依次调用 `_DockActivate(key)` 恢复全部活跃会话（首个会话打开后自动隐藏首页，全部发起恢复后聚焦主会话）；若列表为空或全部已失效，**优雅降级为展示首页**。
     - 仅在进程首个窗口初始化时执行一次自动恢复（设置热加载或新建后续窗口时不重复批量恢复）。

---

## 四、测试与验收方案

### 自动化测试
1. **C++ 单元测试（`ut_app`）**：
   - `DockStoreTests`：验证 `ReorderClients` 正常重排、持久化重新加载后顺序保持不变、非法/缺失/重复 `clientId` 抛异常且不破坏原数据。
   - `DockSessionControllerTests`：
     - 验证 `SessionAction::ReorderClients` 提交后快照中的 `agents` 顺序与持久化结果一致；
     - 验证 `AgentKind::Antigravity` 的初始登记、`SessionAction::Refresh` 与 `RefreshSelectedCatalog` 均正常调用目录拉取，并在 `metadata.title` 变更时更新会话名称。
   - `DockSidebarLayoutTests` / 统一设置与 SSH 同步测试：验证 `settings.json` 首次生成包含完整中文注释和正确默认值（`theme="default"`、`sessionPreviewLimit=5`、`startup.behavior="home"`、`proxyHost=""`、`proxyPort=""`、`syncSystemConfig=true`、`profiles={}`）；验证支持 `//` 注释解析、旧配置（`appearance.json` / `ssh.json` / `UpdateProxy`）迁移、越界钳制、语法错误时不覆写原文件、外部修改后重载生效；验证系统 `.ssh/config` 只读解析（跳过 `Host *`/通配符/`Match`、展开 `~` 路径、同名被 `settings.json` 覆盖、系统条目生成 `ssh -- <alias>` 命令且不写入原文件）。
   - `DockActiveSessionsSnapshotTests`：验证 `last-active-sessions.json` 读写与原子保存、启动未活跃时不覆盖已有快照、活跃会话变更后按序持久化、失效/已删除会话过滤，以及 `startup.behavior == "restoreActiveSessions"` 在有/无有效快照时的恢复与降级首页逻辑。
2. **Node.js 单元测试（`cli-runtime/tests/antigravity.test.mjs`）**：
   - 验证 `probe()` 返回 `capabilities.listSessions === true`。
   - 使用临时 SQLite 文件（`node:sqlite`）构造 `conversation_summaries` 表，验证：
     - 按 `workspace_uris` 准确过滤当前项目；
     - 过滤 `parent_conversation_id` 非空或 `nesting_depth > 0` 的子会话；
     - 优先使用 `title`，为空时回退 `preview`；
     - 正确解析带 7 位小数的 `last_modified_time`；
     - 数据库不存在时安全返回空列表；缺少必需列时返回 `UnsupportedMetadataSchema`；符号链接或缺失 `-shm` 的 WAL 返回预期安全错误码；分页与 `SourceRevisionMismatch` 正常。

### 手工 UI 验收
1. **拖拽层级锁定**：
   - 拖动任意 Agent 分组到另一个 Agent 分组上方/下方，观察插入指示线并松手，确认位置交换且重启应用后顺序保留。
   - 尝试将 Agent 分组拖到某个会话行上或拖进另一个 Agent 内部，确认无法嵌套、层级不变。
   - 尝试拖动会话行，确认会话行不可拖动改位且保持按时间排序。
   - 验证普通终端标签页仍可在侧栏正常拖放排序。
2. **`agy` 同步与改名**：
   - 右键 `Antigravity` 分组，确认菜单出现「同步会话」；点击后拉取当前项目的历史 `agy` 会话。
   - 在运行中的 `agy` 会话内修改会话名称，点击右键「同步会话」（或等待定时同步），确认左侧栏及「最近活跃会话」标题同步更新。
3. **默认折叠条数与统一配置文件**：
   - 首次打开（无 `settings.json`）时自动生成带中文注释的 `%USERPROFILE%\.agent-dock\settings.json`，且超过 5 个会话的 Agent 分组默认仅显示 5 个 + 展开按钮。
   - 打开「设置与工具 → 外观」，修改数字（如改为 `3` 或 `8`），确认侧栏实时更新且 `settings.json` 保留注释并写入新值；切换深/浅色主题后该数字不被重置。
   - 用外部文本编辑器直接修改 `settings.json` 中的 `theme`、`sessionPreviewLimit`、`update.proxyHost`/`proxyPort`、`ssh.syncSystemConfig`、`ssh.profiles` 并保存，确认应用无需重启即生效；故意写入非法 JSON 后确认原文件不被覆写、应用不崩溃且给出中文提示。
   - 在 `%USERPROFILE%\.ssh\config` 配置测试 `Host` 后打开「连接 SSH」与「设置 → SSH」，确认自动只读列出并可直接连接，且在 Agent Dock 中保存/删除不会修改系统 `.ssh/config`。
4. **Agent 编辑 SVG hover**：
   - 鼠标未悬停 Agent 行时，仅显示折叠/展开箭头，不显示编辑 SVG。
   - 鼠标悬停 Agent 整行时显示编辑 SVG；悬停期间触发「同步会话」等刷新动作，编辑 SVG 不闪烁消失；移开鼠标后隐藏，折叠箭头始终保持现状。
5. **首页最近活跃会话与启动行为设置**：
   - 打开 2 个活跃会话并等待守护定时保存（确认生成 `%USERPROFILE%\.agent-dock\last-active-sessions.json`），关闭并重新打开 Agent Dock：
     - 当启动行为为「展示首页」时，首页右侧「最近会话」仅展示上述 2 个上次活跃会话，点击可直接恢复。
     - 在「设置与工具 → 外观」中将启动行为下拉切换为「恢复活跃会话」（验证 `settings.json` 写入 `"behavior": "restoreActiveSessions"`），重启 Agent Dock 后自动恢复这 2 个活跃会话并关闭首页；若清空所有活跃会话再重启，则优雅回退展示首页。

---

## 五、留给实施阶段的细节

以下实现细节可由实施者在编写计划与代码时自行决定：
- 拖拽插入指示线的具体视觉样式（例如 2px 主题强调色横线）与命中判定阈值（上下半区 50% 切分）。
- `antigravity-catalog.mjs` 中 `preview` 回退标题的具体截断长度（建议 80–120 字符）及控制字符清理规则。
- `settings.json` 文件监听的防抖间隔与“打开配置文件”按钮的具体摆放位置。

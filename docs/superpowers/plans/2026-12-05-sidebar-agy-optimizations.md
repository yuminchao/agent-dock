# 侧栏交互、统一配置与 Antigravity（agy）会话同步优化实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 完成五项优化：锁定侧栏层级并支持 Agent 分组同级拖拽持久化、接入 Antigravity（`agy`）只读会话目录同步与改名更新、将会话默认折叠数改为 5 且可配置、修复 Agent 行编辑 SVG 的 hover 显隐、以及将设置弹窗全部持久化配置统一到带中文注释且支持热加载和 `~/.ssh/config` 单向只读同步的 `settings.json`。

**Architecture:** 设置层新增纯头文件 `DockSettings.h` 统一读写带 `//` 注释的 `%USERPROFILE%\.agent-dock\settings.json` 并单向只读解析 `%USERPROFILE%\.ssh\config`；`cli-runtime` 新增 `antigravity-catalog.mjs` 以只读 `node:sqlite` 读取 `conversation_summaries.db`；业务层在 `DockStore` 与 `DockSessionController` 增加 `ReorderClients` 并放开 `Antigravity` 同步链路；UI 层关闭 `TreeView` 原生重排、实现 Agent 标题行受控同级拖放并修复 `DockSidebarPresenter` 的 hover 覆写缺陷。

**Tech Stack:** C++20、C++/WinRT、WinUI 2、`jsoncpp`、Node.js 24 ESM（`node:sqlite`、`node:test`）、TAEF、PowerShell 7.4。

**Spec:** [2026-12-05-sidebar-agy-optimizations-design.md](file:///E:/java/agent-dock/docs/superpowers/specs/2026-12-05-sidebar-agy-optimizations-design.md)

## Global Constraints

- 所有文档、复杂方法及新增接口注释使用中文；交付文档须同步至 Trilium 知识库。
- 默认会话折叠数 `sessionPreviewLimit` 为 `5`，合法范围为 `1` 到 `50`（缺失/非法回退 `5`，越界钳制到 `[1, 50]`）。
- `dock-settings.json` 默认位于 `%USERPROFILE%\.agent-dock\dock-settings.json`（若 `AGENT_DOCK_UI_PREFS_ROOT` 为合法绝对路径则使用 `<AGENT_DOCK_UI_PREFS_ROOT>\dock-settings.json`；独立命名以避免与 `memory-service` 占用的 `settings.json` 冲突），采用 UTF-8 带 `//` 注释格式；SSH 密码严禁明文写入 JSON，继续仅存 Windows 凭据管理器。
- `%USERPROFILE%\.ssh\config` 严格只读，绝不修改或删除；默认开启 `ssh.syncSystemConfig = true`，同名连接以 `settings.json` 的 `ssh.profiles` 优先。
- `antigravity-catalog.mjs` 必须以只读方式打开 `conversation_summaries.db`，并沿用符号链接校验、`-wal`/`-shm` 检查、5 秒超时与 20000 行上限；本次不实现 `agy` 侧栏右键重命名。
- 会话节点保持按时间排序、不支持拖动改位；任何拖拽不得改变 Agent 分组与会话节点的层级关系；保留普通终端/SSH 标签页既有拖放能力。
- 完成后仅推送代码到 GitHub 远程开发分支并等待指令；未收到打包指令前，不合并到 `master`、不打包、不发布。

## Review Focus

以下五类最容易在实际使用中触发的边界与故障场景，均已绑定到对应任务的测试中：

1. **编辑 `settings.json` 中途保存导致语法错误或字段越界**：必须保留上次有效内存配置、给出中文状态提示，且**绝不覆写**用户正在编辑的 `settings.json`（见 Task 1、Task 2）。
2. **`~/.ssh/config` 包含 `Host *`、`Host web-*`、`Match` 块、省略 `User` 或使用 `~/` 密钥路径**：必须准确跳过通配符/`Match`、展开 `~`、对未覆盖系统项直接生成 `ssh -- <alias>` 保留原生 `ProxyJump` 等能力（见 Task 1、Task 2）。
3. **`agy` 的 `conversation_summaries.db` 不存在、包含 7 位小数时间戳、子会话（`nesting_depth > 0`）或只有 `preview` 无 `title`**：必须安全返回空页（数据库缺失）、正确解析时间戳、过滤子会话、并在 `title` 为空时回退 `preview`（见 Task 3）。
4. **拖动 Agent 分组落到会话行、非 Agent 分组（「最近活跃会话」/「终端」/「SSH」）或跨项目失效载荷**：必须拒绝放置（`DataPackageOperation::None`），既不改变层级也不触发崩溃或写入错误顺序（见 Task 5、Task 6）。
5. **鼠标悬停在 Agent 行期间触发定时同步或状态刷新**：`DockNewAgentSession` 编辑 SVG 必须保持可见且可点击，不被刷新重置为 `Opacity = 0`（见 Task 6）。

---

## 文件职责地图

| 文件 | 变更 | 职责 |
|---|---|---|
| `src/cascadia/TerminalApp/DockSettings.h` | 新建 | 统一设置结构、带中文注释 `settings.json` 读写与旧配置迁移、`~/.ssh/config` 只读解析与合并 |
| `src/cascadia/TerminalApp/DockSsh.h` | 修改 | 扩展 `Connection` 来源标记（`fromSystemConfig`）、支持系统条目 `ssh -- <alias>` 命令行生成，复用 `DockSettings.h` |
| `src/cascadia/TerminalApp/DockSidebar.h/.cpp/.xaml` | 修改 | 外观页新增 `SessionPreviewLimitBox`（默认 5）、接入 `DockSettings` 保存与外部修改热加载、提供“打开配置文件”入口 |
| `src/cascadia/TerminalApp/TerminalPage.Dock.cpp` | 修改 | 接入 `SessionPreviewLimit` 与 `DockSettings`（更新代理、SSH 合并与只读保护）、放开 `Antigravity`「同步会话」菜单、实现 Agent 同级拖拽并禁用 `TreeView` 原生重排 |
| `src/cascadia/TerminalApp/DockTreeView.h` | 修改 | `InitializeDockTreeContent` 关闭 `CanDragItems`/`CanReorderItems`；`CreateDockAgentHeader` 完善整行 hover 与 `IsEnabledChanged` 联动 |
| `src/cascadia/TerminalApp/DockSidebarPresenter.cpp` | 修改 | 修复 `_Apply` 复用 Agent 节点时误将 `previousPlus.Opacity` 覆写回 `0` 的缺陷 |
| `src/cascadia/TerminalApp/DockSessionContracts.h` | 修改 | `SessionAction` 新增 `ReorderClients`，`SessionCommand` 新增 `orderedClientIds` |
| `src/cascadia/TerminalApp/DockStore.h/.cpp` | 修改 | 新增 `DockStore::ReorderClients` 并保持 `state.json` v1 兼容 |
| `src/cascadia/TerminalApp/DockSessionController.cpp` | 修改 | 处理 `SessionAction::ReorderClients`；移除 3 处跳过 `AgentKind::Antigravity` 目录同步的分支 |
| `src/agent-dock/cli-runtime/clients/antigravity-catalog.mjs` | 新建 | 只读 `node:sqlite` 扫描 `conversation_summaries.db`，按项目过滤并输出标准目录页 |
| `src/agent-dock/cli-runtime/clients/antigravity.mjs` | 修改 | `probe` 开放 `listSessions: true`，导出 `listSessions` |
| `src/agent-dock/cli-runtime/tests/antigravity.test.mjs` | 修改 | 覆盖 `antigravity-catalog.mjs` 全量正常与异常用例 |
| `src/cascadia/ut_app/DockSettingsTests.cpp` | 新建 | 测试 `DockSettings.h` 默认模板、注释解析、旧配置迁移、错误保护、`~/.ssh/config` 只读同步与合并 |
| `src/cascadia/ut_app/DockStoreTests.cpp` | 修改 | 测试 `DockStore::ReorderClients` 与持久化往返 |
| `src/cascadia/ut_app/DockSessionControllerTests.cpp` | 修改 | 测试 `ReorderClients` 与 `Antigravity` 初始/手动/定时同步及改名更新 |
| `src/cascadia/TerminalApp/TerminalAppLib.vcxproj`、`src/cascadia/ut_app/TerminalApp.UnitTests.vcxproj` | 修改 | 注册新建的 `DockSettings.h` 与 `DockSettingsTests.cpp` |

---

### Task 1: 统一设置模块（`DockSettings.h`）与系统 `~/.ssh/config` 只读解析

**Files:**
- Create: `src/cascadia/TerminalApp/DockSettings.h`
- Modify: `src/cascadia/TerminalApp/DockSsh.h:10-137`
- Modify: `src/cascadia/TerminalApp/TerminalAppLib.vcxproj`
- Create: `src/cascadia/ut_app/DockSettingsTests.cpp`
- Modify: `src/cascadia/ut_app/TerminalApp.UnitTests.vcxproj`

**Interfaces:**
- Consumes: `agent_dock::ssh::Connection`、`agent_dock::ssh::Validate`、`jsoncpp`
- Produces:
  - `struct agent_dock::DockAppearanceSettings { std::wstring theme{ L"default" }; uint32_t sessionPreviewLimit{ 5 }; };`
  - `struct agent_dock::DockUpdateSettings { std::wstring proxyHost; std::wstring proxyPort; };`
  - `struct agent_dock::DockSshSettings { bool syncSystemConfig{ true }; std::vector<ssh::Connection> profiles; };`
  - `struct agent_dock::DockSettings { DockAppearanceSettings appearance; DockUpdateSettings update; DockSshSettings ssh; };`
  - `std::filesystem::path agent_dock::SettingsPath();`
  - `DockSettings agent_dock::LoadOrInitializeSettings(const std::filesystem::path& settingsPath, const std::filesystem::path& legacyDir, const std::wstring& legacyUpdateProxy = {});`
  - `DockSettings agent_dock::ParseSettingsFile(const std::filesystem::path& settingsPath);`（语法或根对象错误时抛 `std::invalid_argument`，不修改磁盘文件）
  - `void agent_dock::SaveSettings(const std::filesystem::path& settingsPath, const DockSettings& settings);`（按带中文 `//` 注释的固定模板原子写入）
  - `std::vector<ssh::Connection> agent_dock::ssh::LoadSystemConfig(const std::filesystem::path& configPath, const std::filesystem::path& homeDir);`
  - `std::vector<ssh::Connection> agent_dock::ssh::MergeProfiles(const std::vector<ssh::Connection>& customProfiles, const std::vector<ssh::Connection>& systemProfiles, bool syncSystemConfig);`
  - `ssh::Connection::fromSystemConfig`（`bool`，默认 `false`）与 `ssh::Commandline` 对 `fromSystemConfig == true` 直接生成 `"<ssh.exe>" -- <name>`

- [ ] **Step 1: 编写 `DockSettingsTests.cpp` 失败测试**

在 `src/cascadia/ut_app/DockSettingsTests.cpp` 中编写 TAEF 测试类 `DockSettingsTests`，覆盖：
1. `GeneratesCommentedDefaultSettings`：空目录调用 `LoadOrInitializeSettings`，断言生成 `settings.json`，包含 `//` 中文注释且 `theme == L"default"`、`sessionPreviewLimit == 5`、`syncSystemConfig == true`、`profiles.empty()`。
2. `MigratesLegacyAppearanceSshAndProxy`：准备旧版 `appearance.json`（`light`）、`ssh.json`（1 条连接）及 `legacyUpdateProxy = L"http://127.0.0.1:7890"`，断言迁移合并后写入 `settings.json` 且不删除旧文件。
3. `ClampsPreviewLimitAndRejectsCorruptJsonWithoutOverwriting`：分别验证 `sessionPreviewLimit` 为 `0`/`99` 时钳制为 `1`/`50`；写入非法 JSON 后调用 `ParseSettingsFile` 抛 `std::invalid_argument` 且磁盘原文件内容字节不变。
4. `LoadsAndMergesSystemSshConfigReadOnly`：构造含 `Host *`、`Host prod web-*`、`HostName`、`Port`、`User`、`IdentityFile ~/.ssh/id_ed25519`、`Match host foo` 的临时 `config`，验证：
   - 只提取具体别名 `prod`（跳过 `*`、`web-*`、`Match` 块内配置）；
   - `IdentityFile` 展开为 `<homeDir>\.ssh\id_ed25519` 且 `useKey == true`、`fromSystemConfig == true`；
   - `MergeProfiles` 中同名项以 `customProfiles` 优先，`syncSystemConfig == false` 时忽略系统项；
   - `Commandline` 对 `fromSystemConfig == true` 返回 `"ssh.exe" -- prod`。

- [ ] **Step 2: 将 `DockSettingsTests.cpp` 注册到 `TerminalApp.UnitTests.vcxproj` 并编译验证失败**

Run: 构建 `TerminalApp.UnitTests`（x64 Debug）
Expected: FAIL（`DockSettings.h` 尚不存在）

- [ ] **Step 3: 扩展 `DockSsh.h` 并实现 `DockSettings.h`**

- 在 `src/cascadia/TerminalApp/DockSsh.h` 中为 `Connection` 增加 `bool fromSystemConfig{};`，更新 `Commandline`：当 `connection.fromSystemConfig` 为 `true` 时校验别名非空且无非法字符后返回 `L"\"" + executable + L"\" -- " + connection.name`；补充 `LoadSystemConfig` 与 `MergeProfiles`。
- 创建 `src/cascadia/TerminalApp/DockSettings.h` 并注册到 `TerminalAppLib.vcxproj`：
  - 使用 `Json::CharReaderBuilder`（`allowComments = true`）解析带 `//` 注释的 `settings.json`；
  - `SaveSettings` 按设计文档第 3.5 节的带中文注释模板格式化输出，通过临时文件 + `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` 原子落盘；
  - `LoadOrInitializeSettings` 在 `settings.json` 不存在时读取旧 `appearance.json`、`ssh.json` 与传入的 `legacyUpdateProxy` 合并后落盘。

- [ ] **Step 4: 编译并运行 `DockSettingsTests` 验证通过**

Run: `pwsh -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*DockSettingsTests*'"`
Expected: PASS（4/4 用例全部通过）

- [ ] **Step 5: Commit**

```powershell
git add src/cascadia/TerminalApp/DockSettings.h src/cascadia/TerminalApp/DockSsh.h src/cascadia/TerminalApp/TerminalAppLib.vcxproj src/cascadia/ut_app/DockSettingsTests.cpp src/cascadia/ut_app/TerminalApp.UnitTests.vcxproj
git commit -m "feat: 新增统一带注释配置文件 DockSettings 与系统 .ssh/config 只读解析"
```

---

### Task 2: 接入设置弹窗 UI（默认折叠 5 个 + 统一保存 + 外部修改热加载 + 系统 SSH 合并）

**Files:**
- Modify: `src/cascadia/TerminalApp/DockSidebar.xaml:170-216`
- Modify: `src/cascadia/TerminalApp/DockSidebar.h`
- Modify: `src/cascadia/TerminalApp/DockSidebar.cpp:32-125`
- Modify: `src/cascadia/TerminalApp/TerminalPage.Dock.cpp:350-431, 1445-1715, 2050-2095`

**Interfaces:**
- Consumes: Task 1 的 `DockSettings`、`SettingsPath`、`LoadOrInitializeSettings`、`ParseSettingsFile`、`SaveSettings`、`ssh::LoadSystemConfig`、`ssh::MergeProfiles`
- Produces:
  - `DockSidebar::Settings() const`、`DockSidebar::SessionPreviewLimit() const`
  - `DockSidebar::SetSessionPreviewLimit(uint32_t limit)`、`DockSidebar::ReloadSettingsFromDisk(bool reportError)`
  - `DockSidebar::UpdateSettings(std::function<void(agent_dock::DockSettings&)> mutate)`
  - `DockSidebar::SettingsChanged` 回调（通知 `TerminalPage` 刷新侧栏树、更新代理输入框与 SSH 下拉列表）

- [ ] **Step 1: 更新 `DockSidebar.xaml` 外观页与“打开配置文件”入口**

- 在 `AppearancePanel` 中主题单选框下方新增“每个 Agent 默认显示会话数”说明与 `mux:NumberBox x:Name="SessionPreviewLimitBox"`（`Minimum="1"`、`Maximum="50"`、`SmallChange="1"`、`SpinButtonPlacementMode="Compact"`、`AutomationProperties.AutomationId="DockSessionPreviewLimit"`）。
- 在 `SettingsMenu` 底部新增 `Button x:Name="OpenSettingsFileButton"`（`Content="打开配置文件"`，`Style="{StaticResource DockSettingsMenuItemStyle}"`，`AutomationProperties.AutomationId="DockOpenSettingsFile"`）。

- [ ] **Step 2: 改造 `DockSidebar.h/.cpp` 接入 `DockSettings` 与目录变更热加载**

- 构造时调用 `LoadOrInitializeSettings(SettingsPath(), SettingsPath().parent_path(), ReadLegacyUpdateProxy())` 加载统一设置，同步初始化主题单选框与 `SessionPreviewLimitBox.Value(_settings.appearance.sessionPreviewLimit)`。
- `SelectTheme` 与 `SessionPreviewLimitBox.ValueChanged` 统一通过 `UpdateSettings` 修改内存并调用 `SaveSettings` 原子写回（记录自身最近写入时间/哈希以忽略自触发监听事件）。
- 在 `DockSidebar` 生命周期内（`Loaded` 启动、`Unloaded` 停止并回收）启动轻量后台监听线程监控 `SettingsPath().parent_path()`（`FindFirstChangeNotificationW` / `ReadDirectoryChangesW` + 200ms 防抖），检测到外部修改时调用 `ParseSettingsFile`：
  - 成功则切回 UI 线程更新 `_settings`、同步控件并触发 `SettingsChanged`；
  - 失败则保留原 `_settings`、绝不写回磁盘，在 `StatusText` 显示 `L"配置文件格式有误，已保留当前生效设置"`。
- `OpenSettingsFileButton().Click` 调用 `ShellExecuteW(nullptr, L"open", SettingsPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL)` 打开 `settings.json`。

- [ ] **Step 3: 改造 `TerminalPage.Dock.cpp` 接通折叠条数、更新代理与系统 SSH 只读同步**

- 第 2053 行将 `constexpr uint32_t previewLimit = 10;` 改为 `const uint32_t previewLimit = sidebar->SessionPreviewLimit();`，订阅 `sidebar->SettingsChanged` 触发 `_QueueDockRefresh()` 并同步更新「更新」页签的 `proxyAddress`/`proxyPort`。
- 每次点击 `SettingsButton` 打开设置弹窗前调用 `sidebar->ReloadSettingsFromDisk(true)` 兜底重载。
- 「更新」页签从 `sidebar->Settings().update` 读取 `proxyHost`/`proxyPort`；点击「检测更新」/「强制更新」通过校验后同步写回 `settings.json`（保留 `RunDockUpdate` 既有参数调用）。
- 「SSH」页签与 `AddSshMenuItem` 改为通过 `ssh::MergeProfiles(settings.ssh.profiles, ssh::LoadSystemConfig(...), settings.ssh.syncSystemConfig)` 获取合并列表：
  - 下拉框对 `fromSystemConfig == true` 的项显示后缀 `（系统 .ssh/config）`，选中后禁用「删除」按钮，点击「保存」时写入 `settings.json` 的 `ssh.profiles` 形成覆盖项（不碰 `~/.ssh/config`）；
  - 启动连接时，对 `fromSystemConfig == true` 的项走 `ssh::Commandline` 生成 `ssh -- <alias>`，不传密码凭据环境变量。

- [ ] **Step 4: 编译并运行 `TerminalApp` 相关单元测试**

Run: `pwsh -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*DockSettingsTests*' OR @Name='*DockSidebarLayoutTests*'"`
Expected: PASS

- [ ] **Step 5: Commit**

```powershell
git add src/cascadia/TerminalApp/DockSidebar.xaml src/cascadia/TerminalApp/DockSidebar.h src/cascadia/TerminalApp/DockSidebar.cpp src/cascadia/TerminalApp/TerminalPage.Dock.cpp
git commit -m "feat: 统一设置弹窗到 settings.json、默认折叠改为5个并接入系统 SSH 只读同步"
```

---

### Task 3: Antigravity（`agy`）只读会话目录适配器（`cli-runtime`）

**Files:**
- Create: `src/agent-dock/cli-runtime/clients/antigravity-catalog.mjs`
- Modify: `src/agent-dock/cli-runtime/clients/antigravity.mjs:53-56`
- Modify: `src/agent-dock/cli-runtime/tests/antigravity.test.mjs`

**Interfaces:**
- Consumes: `node:sqlite`（`DatabaseSync`）、`../common/strict-json.mjs`（`rejectDuplicateKeys`）、`./antigravity.mjs`（`conversationIdPattern`、`probe`）
- Produces:
  - `export async function listSessions(request, runtime = {})`（在 `antigravity-catalog.mjs` 实现，由 `antigravity.mjs` 校验 `probe` 后转发）
  - 返回符合 `protocol-v1.schema.json` 的 `{ entries, complete, sourceRevision, errors, nextCursor? }`
  - `antigravity.mjs::probe` 返回 `capabilities.listSessions === true`

- [ ] **Step 1: 在 `antigravity.test.mjs` 补充失败测试**

在 `src/agent-dock/cli-runtime/tests/antigravity.test.mjs` 中新增以下 `node:test` 用例：
1. `probe reports listSessions true`：断言 `capabilities.listSessions === true`。
2. `listSessions filters by workspace_uris, skips subagents, falls back to preview, parses 7-digit timestamp`：在临时目录创建真实 SQLite `conversation_summaries.db`，插入：
   - 当前项目有 `title` 的主会话 → 断言返回 `title` 与正确 `updatedAt` 毫秒数；
   - 当前项目 `title === ""` 且有 `preview` 的主会话 → 断言回退为规范化后的 `preview`；
   - 当前项目 `nesting_depth === 1` 或 `parent_conversation_id` 非空的子会话 → 断言被过滤；
   - 其他项目的会话 → 断言被过滤。
3. `listSessions returns empty complete page when db is missing`：指向不存在的 `ANTIGRAVITY_CLI_HOME`，断言 `{ entries: [], complete: true, errors: [] }`。
4. `listSessions rejects missing required columns with UnsupportedMetadataSchema`：创建缺少 `workspace_uris` 列的表，断言抛出 `code === 'UnsupportedMetadataSchema'`。
5. `listSessions supports pagination and detects SourceRevisionMismatch`：验证超过 200 条时的 `nextCursor` 与修改标题后 `SourceRevisionMismatch`。

- [ ] **Step 2: 运行测试验证失败**

Run: `node --test src/agent-dock/cli-runtime/tests/antigravity.test.mjs`
Expected: FAIL（`listSessions` 未导出 / `capabilities.listSessions` 为 `false`）

- [ ] **Step 3: 实现 `antigravity-catalog.mjs` 并在 `antigravity.mjs` 中接入**

- 参照 `opencode-catalog.mjs` 实现 `antigravity-catalog.mjs`：
  - 目录定位：优先 `env.ANTIGRAVITY_CLI_HOME`，否则 `path.join(os.homedir(), '.gemini', 'antigravity-cli')`，库文件为 `conversation_summaries.db`；若文件不存在（`ENOENT`），计算空集合 `sourceRevision` 并返回 `{ entries: [], complete: true, sourceRevision, errors: [] }`。
  - 安全校验：对库文件及 `-wal`/`-shm` 做 `unlinked`、`dev/ino` 校验与 WAL 无 SHM 拒绝（`ReadOnlyMetadataUnavailable`）；`DatabaseSync(file, { readOnly: true })` + `PRAGMA query_only=ON; PRAGMA busy_timeout=50;`。
  - 列校验：`conversation_id`、`title`、`preview`、`workspace_uris`、`last_modified_time`、`parent_conversation_id`、`nesting_depth`。
  - URI 转换：`file:///E:/java/agent-dock` 解码并转为 Windows 路径，归一化比对 `request.scope.projectPath`；时间解析兼容 `YYYY-MM-DD HH:MM:SS.fffffff+00:00`（替换空格为 `T` 并截断小数秒至 3 位后 `Date.parse`）；`preview` 单行压缩空白并截断至 120 字符。
- 更新 `antigravity.mjs`：`probe()` 中 `listSessions: true`，并导出 `listSessions(request, runtime = {})`（先调 `(runtime.probe ?? probe)(request, runtime)` 再调 `readCatalog(request, runtime)`）。

- [ ] **Step 4: 运行 Node.js 测试验证通过**

Run: `node --test src/agent-dock/cli-runtime/tests/antigravity.test.mjs src/agent-dock/cli-runtime/tests/protocol.test.mjs`
Expected: PASS

- [ ] **Step 5: Commit**

```powershell
git add src/agent-dock/cli-runtime/clients/antigravity-catalog.mjs src/agent-dock/cli-runtime/clients/antigravity.mjs src/agent-dock/cli-runtime/tests/antigravity.test.mjs
git commit -m "feat: 为 Antigravity(agy) 实现只读 SQLite 会话目录同步"
```

---

### Task 4: 放开 C++ 控制器与侧栏菜单的 Antigravity 同步链路

**Files:**
- Modify: `src/cascadia/TerminalApp/DockSessionController.cpp:509-514, 831-836, 1255`
- Modify: `src/cascadia/TerminalApp/TerminalPage.Dock.cpp:1005-1030`
- Modify: `src/cascadia/ut_app/DockSessionControllerTests.cpp`

**Interfaces:**
- Consumes: Task 3 的 `antigravity` `list-sessions` 协议能力
- Produces: `AgentKind::Antigravity` 与其他 Agent 一致参与初始登记同步、右键手动 `SessionAction::Refresh` 与定时 `RefreshSelectedCatalog`，并在目录返回新 `title` 时自动 `RenameSession`

- [ ] **Step 1: 在 `DockSessionControllerTests.cpp` 增加 Antigravity 同步与改名测试**

新增测试 `AntigravityCatalogSyncImportsAndRenamesSessions`：
1. 注册 `AgentKind::Antigravity` 客户端，验证初始登记触发目录拉取并导入返回的会话；
2. 模拟目录返回同一 `nativeId` 的新标题，提交 `SessionAction::Refresh`（及调用 `RefreshSelectedCatalog`），验证快照与持久化存储中的会话 `name` 更新为新标题。

- [ ] **Step 2: 编译并运行测试验证失败**

Run: `pwsh -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*AntigravityCatalogSyncImportsAndRenamesSessions*'"`
Expected: FAIL（当前控制器在 3 处跳过了 `AgentKind::Antigravity`）

- [ ] **Step 3: 移除 `DockSessionController.cpp` 与 `TerminalPage.Dock.cpp` 中的 Antigravity 同步排除分支**

- `DockSessionController.cpp`：
  - 第 509–513 行：移除 `if (client.kind == AgentKind::Antigravity) { FinishInitialRegistration(id, true); return; }`，让初始登记后走标准 `SessionAction::Refresh`；
  - 第 832–836 行：移除 `if (c.kind == AgentKind::Antigravity) { Finish(id, true); return; }`；
  - 第 1255 行：将 `if (client == clients.end() || client->kind == AgentKind::Antigravity) return;` 改为 `if (client == clients.end()) return;`。
- `TerminalPage.Dock.cpp`：
  - 第 1006–1029 行：移除 `usesExternalCatalog` 对 `AgentKind::Antigravity` 的排除，使右键菜单始终展示「同步会话」。

- [ ] **Step 4: 编译并运行 `DockSessionControllerTests` 验证通过**

Run: `pwsh -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*DockSessionControllerTests*'"`
Expected: PASS

- [ ] **Step 5: Commit**

```powershell
git add src/cascadia/TerminalApp/DockSessionController.cpp src/cascadia/TerminalApp/TerminalPage.Dock.cpp src/cascadia/ut_app/DockSessionControllerTests.cpp
git commit -m "feat: 开放 Antigravity 右键同步会话、定时同步与标题更新"
```

---

### Task 5: 存储与控制器支持 `ReorderClients`

**Files:**
- Modify: `src/cascadia/TerminalApp/DockSessionContracts.h:38-115`
- Modify: `src/cascadia/TerminalApp/DockStore.h:34-48`
- Modify: `src/cascadia/TerminalApp/DockStore.cpp`
- Modify: `src/cascadia/TerminalApp/DockSessionController.cpp:810-850`
- Modify: `src/cascadia/ut_app/DockStoreTests.cpp`
- Modify: `src/cascadia/ut_app/DockSessionControllerTests.cpp`

**Interfaces:**
- Consumes: `DockStore::_clients`、`DockSessionController::Execute`
- Produces:
  - `SessionAction::ReorderClients`
  - `SessionCommand::orderedClientIds`（`std::vector<std::wstring>`）
  - `void DockStore::ReorderClients(const std::wstring& workspaceId, const std::vector<std::wstring>& orderedClientIds);`

- [ ] **Step 1: 在 `DockStoreTests.cpp` 与 `DockSessionControllerTests.cpp` 编写失败测试**

- `DockStoreTests::ReorderClientsPersistsOrderAndRejectsInvalidSets`：
  - 登记 3 个同项目客户端 `[c1, c2, c3]` 与另一个项目的 `[other]`；
  - 调用 `ReorderClients(w1, { c3, c1, c2 })`、`Save()` 并重新构造 `DockStore`，断言 `Clients(w1)` 顺序为 `[c3, c1, c2]` 且 `Clients(w2)` 不受影响；
  - 传入缺失项、重复项、未知 ID 或不存在的 `workspaceId` 时断言抛 `std::invalid_argument` 且原顺序不变。
- `DockSessionControllerTests::ReorderClientsUpdatesSnapshotOrder`：
  - 提交 `SessionAction::ReorderClients`，断言命令成功、持久化保存、快照 `workspaces[0].agents` 顺序与目标一致。

- [ ] **Step 2: 编译并运行测试验证失败**

Run: `pwsh -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*ReorderClients*'"`
Expected: FAIL（`ReorderClients` 尚未声明）

- [ ] **Step 3: 实现 `DockSessionContracts.h`、`DockStore` 与 `DockSessionController`**

- `DockSessionContracts.h`：`SessionAction` 追加 `ReorderClients`；`SessionCommand` 增加 `std::vector<std::wstring> orderedClientIds;`。
- `DockStore.h/.cpp`：实现 `ReorderClients`——校验工作区存在，收集该工作区全部客户端 ID，确认 `orderedClientIds` 与之一一对应（无重无漏），按 `orderedClientIds` 顺序重写该工作区在 `_clients` 中对应的位置。
- `DockSessionController.cpp`：在 `Execute` 中处理 `SessionAction::ReorderClients`——在 `candidate = *store` 上调用 `candidate.ReorderClients(command.context.target.workspaceId, command.orderedClientIds)`，`ports.save(candidate)`，替换 `*store`，`Finish(id, true)`，`Publish()`。

- [ ] **Step 4: 编译并运行测试验证通过**

Run: `pwsh -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*DockStoreTests*' OR @Name='*DockSessionControllerTests*'"`
Expected: PASS

- [ ] **Step 5: Commit**

```powershell
git add src/cascadia/TerminalApp/DockSessionContracts.h src/cascadia/TerminalApp/DockStore.h src/cascadia/TerminalApp/DockStore.cpp src/cascadia/TerminalApp/DockSessionController.cpp src/cascadia/ut_app/DockStoreTests.cpp src/cascadia/ut_app/DockSessionControllerTests.cpp
git commit -m "feat: 存储与控制器支持同项目 Agent 分组顺序重排与持久化"
```

---

### Task 6: 侧栏树层级锁定、Agent 分组同级拖拽排序与编辑 SVG hover 修复

**Files:**
- Modify: `src/cascadia/TerminalApp/DockSidebar.xaml:97`
- Modify: `src/cascadia/TerminalApp/DockTreeView.h:73-136, 239-326`
- Modify: `src/cascadia/TerminalApp/DockSidebarPresenter.cpp:63-88`
- Modify: `src/cascadia/TerminalApp/TerminalPage.Dock.cpp:540-550, 2034-2110`

**Interfaces:**
- Consumes: Task 5 的 `SessionAction::ReorderClients`
- Produces:
  - `AgentTree` 禁用原生 `CanDragItems`/`CanReorderItems`，彻底杜绝跨层嵌套
  - Agent 标题行支持内部载荷 `agent-dock/agent-reorder` 的同级拖放并提交 `ReorderClients`
  - `DockNewAgentSession` 仅在 hover 整行 Agent（或键盘聚焦）时可见，刷新不闪烁；`DockAgentSessionToggle` 保持常驻不变

- [ ] **Step 1: 禁用 `AgentTree` 原生跨层重排并修复 `DockSidebarPresenter` hover 覆写**

- `DockSidebar.xaml:97` 与 `DockTreeView.h::InitializeDockTreeContent` 显式设置 `CanDragItems="False"`、`CanReorderItems="False"`（保留 `AllowDrop="True"` 以继续支持原生终端标签页拖放）。
- `DockSidebarPresenter.cpp:72-78`：复用 Agent 节点标题时，**仅**同步 `previousPlus.IsEnabled(nextPlus.IsEnabled())`，删除 `previousPlus.Opacity(nextPlus.Opacity())`；在 `DockTreeView.h::CreateDockAgentHeader` 中为 `add` 注册 `IsEnabledChanged` 回调触发 `updateEdit()`，使禁用/启用状态切换时自动按当前 `*hovering || keyboardFocus` 重算透明度。
- 在 `DockTreeView.h::InitializeDockTreeContent` 容器遍历中，确保 Agent 节点对应的 `TreeViewItem` 外层与内层 `row` 共享 hover 触发（或确保 `row` 铺满容器宽度、无遗漏死区），保持 `DockAgentSessionToggle`（折叠 icon）第 2 列常驻逻辑不变。

- [ ] **Step 2: 为 Agent 分组标题行实现受控同级拖拽排序**

- 在 `TerminalPage.Dock.cpp` 构建 Agent 节点时（第 2034–2052 行）：
  - 对 Agent 标题 `header` 设置 `CanDrag(true)` 与 `AllowDrop(true)`；会话行、展开按钮及「最近活跃会话」「终端」「SSH」分组均不开启 `CanDrag`、不接受 `agent-dock/agent-reorder`。
  - `DragStarting`：将 `workspaceId + "\n" + clientId` 写入 `args.Data().Properties().Insert(L"agent-dock/agent-reorder", ...)`，设置 `RequestedOperation(DataPackageOperation::Move)`。
  - `DragOver`：仅当存在 `agent-dock/agent-reorder` 且 `workspaceId == _dockActiveWorkspace` 且 `sourceClientId != targetClientId` 时接受 `DataPackageOperation::Move` 并 `args.Handled(true)`；按指针 Y 坐标相对 `header.ActualHeight() / 2.0` 判断插在目标前/后，并在 `header` 顶部或底部高亮 2px 强调色横线指示落位（`DragLeave` / `Drop` 时清除）。
  - `Drop`：基于当前 `_dockWorkbenchSnapshot` 中该项目的 `agents` 顺序计算新的 `orderedClientIds`，提交 `SessionAction::ReorderClients`；若拖放到非 Agent 行或载荷不匹配则直接忽略。

- [ ] **Step 3: 编写/运行相关构建与测试验证**

Run:
1. 构建 `WindowsTerminal` 与 `TerminalApp.UnitTests`（x64 Debug）
2. `pwsh -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*Dock*'"`
Expected: 编译通过，全部 `Dock*` 单元测试通过

- [ ] **Step 4: Commit**

```powershell
git add src/cascadia/TerminalApp/DockSidebar.xaml src/cascadia/TerminalApp/DockTreeView.h src/cascadia/TerminalApp/DockSidebarPresenter.cpp src/cascadia/TerminalApp/TerminalPage.Dock.cpp
git commit -m "fix: 锁定侧栏层级实现 Agent 同级拖拽并修复编辑图标 hover 展示"
```

---

### Task 7: 全量回归验证、手工验收与远程分支推送

**Files:**
- 无新增源码改动；仅运行验证并按项目记忆规则推送开发分支

- [ ] **Step 1: 运行 Node.js 与 C++ 回归测试套件**

Run:
1. `node --test src/agent-dock/cli-runtime/tests/antigravity.test.mjs src/agent-dock/cli-runtime/tests/protocol.test.mjs`
2. `pwsh -File ./tools/agent-dock/Test-TerminalApp.ps1 -Configuration Debug -Selection "@Name='*Dock*'"`
Expected: 全部 PASS

- [ ] **Step 2: 启动本地构建应用完成 5 项手工 UI 验收**

对照设计文档第四节逐项验证：
1. Agent 分组同级拖拽排序与重启持久化；尝试拖到会话/非 Agent 分组时无嵌套；会话不可拖拽；普通终端标签拖放正常。
2. `agy` 右键出现「同步会话」，点击可同步历史会话；在 `agy` 中改名后同步，左侧栏与「最近活跃会话」标题更新。
3. 首次启动生成带中文注释的 `%USERPROFILE%\.agent-dock\settings.json`，默认折叠 5 个；外观设置修改即时生效；外部手改 `settings.json` 热加载生效，故意写错语法不覆写原文件。
4. 配置 `~/.ssh/config` 后单向只读同步到「连接 SSH」和设置页，连接可用，保存/删除不改动系统 `.ssh/config`。
5. Agent 行编辑 SVG 默认隐藏、hover 整行显示、刷新期间不闪烁消失，折叠 icon 常驻不变。

- [ ] **Step 3: 推送代码到 GitHub 远程开发分支并等待指令**

按项目记忆规则：
- 确认当前分支非 `master`（如需则从 `ownrepo/master` 切独立开发分支），推送当前开发分支到远端 `ownrepo`；
- **停在此处等待用户指令**——未收到打包指令前，不合并到 `master`、不执行打包与发布。

---

### Task 8: 修复 `settings.json` 冲突改名为 `dock-settings.json` 并实现首页最近活跃会话改版与启动行为配置

**Files:**
- Modify: `src/cascadia/TerminalApp/DockSettings.h`（改为 `dock-settings.json` 并新增 `startup.behavior`）
- Create: `src/cascadia/TerminalApp/DockActiveSessions.h`（`last-active-sessions.json` 读写、过滤与防误覆盖保护器）
- Modify: `src/cascadia/TerminalApp/DockWorkbenchServices.cpp`（15 秒周期守护定时保存运行中会话快照）
- Modify: `src/cascadia/TerminalApp/DockSidebar.xaml/.h/.cpp`（外观页新增「启动行为」下拉框并接入 `dock-settings.json`）
- Modify: `src/cascadia/TerminalApp/TerminalPage.Dock.cpp`（首页右侧「最近会话」改为读取上次活跃会话快照，并在配置为 `restoreActiveSessions` 时启动自动恢复）
- Modify: `src/cascadia/ut_app/DockSettingsTests.cpp`（补充 `startup.behavior` 与 `ActiveSessionsSnapshotGuard` 单元测试）

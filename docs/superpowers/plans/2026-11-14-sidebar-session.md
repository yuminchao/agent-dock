# 侧栏与原生会话联动实施计划

**目标：** 实现已确认设计中的五项侧栏与会话优化。
**架构：** 保留原生 C++/WinRT 与 CLI 适配层；虚拟 Agent 分组归属于项目。原生会话目录提供跨项目搜索数据，导航复用既有终端生命周期。
**技术栈：** C++20、WinUI XAML、Node CLI 适配器、TAEF、PowerShell。
**规格：** `docs/superpowers/specs/2026-11-14-sidebar-session-design.md`。

## 全局约束

- 设计文档及新增复杂方法注释使用中文；遵守编码规则。
- Agent 分组不创建实体文件夹，同一项目 Agent 类型唯一。
- 不进行公开发布或提交；原生会话身份需验证，禁止仅依据终端文字改绑采集权限。
- 当前功能分支 `codex/agent-dock` 已有完整构建依赖，在当前工作区执行，避免复制大型原生构建环境。

## 任务一：侧栏视图

- [x] 修改 `DockSidebar.xaml/.cpp/.h`：胶囊按钮、可拖动边缘、宽度持久化，底部 `GlobalSearchBox` 与设置弹层；现有宿主 Auto 列不需要改动。
- [x] 保留现有命名按钮及事件接口，XAML 与原生代码构建通过；实际界面交互另行验收。

## 任务二：项目与 Agent 创建

- [x] 修改 `TerminalPage.Dock.cpp` 的 `_DockAddWorkspace` 与 `_DockAddAgent`：目录选择器、名称默认、重复检测、新 Agent 自动新会话。
- [x] 确认现有元数据菜单支持项目重命名，保留取消和保存失败的事务语义。

## 任务三：原生会话目录

- [x] 新增 `DockSessionCatalog.h` 与针对性测试，按目录枚举四类 CLI 会话和标题；dsh 使用 Node.js 24 解压独立元数据首帧。
- [x] 核验已有 `DockAdapter` 的精确恢复参数及兼容条件；保留能力验证边界。
- [x] 用隔离的原生记录测试跨项目过滤、原生身份、标题和坏文件容错；不以合成测试替代真实 CLI 验收。

## 任务四：导航与搜索集成

- [x] 修改 `TerminalPage.h` 与 `TerminalPage.Dock.cpp`：异步目录刷新、合并登记、底部全局搜索、点击与回车统一导航。
- [x] 导航使用稳定项目/会话 ID；异步操作回 UI 后核验项目及客户端仍存在，保存失败不覆盖原状态。
- [x] 按用户补充改为接管精确 `/resume` 命令及单独粘贴的该命令，选择目标后切换独立终端与左侧树，来源终端继续后台运行。持久布局延迟启动；跨窗口接入重绑导航；粘贴依据实际拦截结果禁止执行和广播。

## 任务五：集成验证

- [x] 构建 Debug 原生主程序和便携运行布局，执行相关 TAEF 与 CLI 适配器测试。
- [ ] 检查界面、目录选择、重命名、拖动宽度、搜索导航与新 Agent 启动。
- [ ] 按 CLI 分别记录真实会话枚举、恢复和终端内切换验证结果及剩余限制。

## 协作与审查

视图任务与目录任务可独立实现；项目创建与导航集成共享文件，但限定不同函数。整合后检查所有接口、构建结果与规格覆盖，修复发现的问题。

## 已取得的验证证据

- 最新原生主程序和便携运行布局均构建通过，输出为 `bin/x64/Debug/WindowsTerminal/WindowsTerminal.exe`。已核验 DLL、合并资源、便携标记及 dsh 辅助脚本；辅助脚本与源码 SHA256 一致。运行目录已补齐四类适配器及既有 Rust 服务、MCP 桥。最终主程序日志为 `obj/sidebar-final-main.log`，运行 DLL 时间晚于最后源码修改，两份 DLL 哈希一致。
- 最新应用测试：DockStoreTests 21/21、DockAdapterTests 8/8、DockLayoutRestoreTests 13/13，均无失败或阻塞。
- 控件测试：DockResumeCommandTests 3/3，无失败或阻塞。C++ 合计 45 项通过。
- Node 适配器相关测试 35/35；dsh 在本机原生压缩日志目录完成只读发现验证。
- 独立审查发现的重复登记竞争、Codex 子代理过滤、跨窗口导航接入、分段粘贴广播和移动中粘贴竞争均已处理。
- 尚未完成全部界面点击和四类 CLI 真实会话切换验收。历史回填、未知编辑及带参数 `/resume` 命令不在精确输入拦截范围内。

构建和测试日志保存于 `obj/sidebar-native-build.log`、`obj/sidebar-unit-build.log`、`obj/sidebar-control-build.log`、`obj/sidebar-store-run.log`、`obj/sidebar-adapter-run.log`、`obj/sidebar-layout-run.log`、`obj/sidebar-resume-run.log`；运行布局整理记录为 `obj/sidebar-portable-prepare.log`。

## Agent 区域追加调整

- 添加 Agent 时先读取当前项目的原生会话并保存，再自动创建和启动新会话；新会话标题使用原生 ID 或临时创建提示，随后跟随 CLI 标题。
- 增加指针及键盘右键删除入口、确认对话框和事务删除；保留原生会话文件，活动终端需先关闭。
- 新增两项删除模型测试，先确认缺少接口时编译失败，再实现通过；相关回归测试共 44 项通过（Store 23、Adapter 8、Layout 13）。
- 追加构建和测试日志：`obj/agent-area-test-red.log`、`obj/agent-area-test-build.log`、`obj/agent-area-main-build.log`、`obj/agent-area-DockStoreTests.log`、`obj/agent-area-DockAdapterTests.log`、`obj/agent-area-DockLayoutRestoreTests.log`。
- 原生 DLL 编译成功；更新原运行目录时因正在运行的 WindowsTerminal.exe 占用 DLL 而复制失败，未终止用户程序。已从完整运行布局复制独立版本到 `E:\java\agent-dock-builds\agent-area-20261114-231716` 并替换为最新 DLL，核验必需文件齐全且 DLL 哈希与编译输出一致。当前打开的旧程序尚未更新，右键菜单的实际交互仍需运行新版验证。

## 会话切换崩溃修复

- 从用户真实转储定位 WinUI 在树重建后清理旧选中节点事件时访问冲突，故障偏移为 `0x14239`。
- 改为先清除选中节点再重建根节点，跳过重复的程序选中设置；独立真实控件测试验证原始顺序产生同偏移访问冲突，修复版包含冷启动检查和连续 500 次刷新，通过。
- 修复版目录为 `E:\java\agent-dock-builds\agent-area-crashfix-20261114-234550`，包含新 DLL 及匹配 PDB，未覆盖用户正在使用的程序。
- 完整证据和验证命令见 `docs/development/2026-11-14-session-tree-crash.md`。

## 节点显示名称修复（2026-11-15）

- 真实控件回归测试增加视觉树文字断言：修复前无法找到 Agent 名称和会话名称，退出码为 8，记录 `obj/tree-label-red.log`。
- `DockTreeView.h` 增加 Content 绑定模板，侧栏初始化时配置；Agent 分组由登记类型映射为对应 CLI 名称，避免显示 TreeViewNode 类型名。
- 用户新建会话的默认名称为“新建会话”，绑定原生身份及读取只有 ID 的元数据时保留默认名称，取得 CLI 实际标题后再更新。
- 真实视觉树验证 Codex 与“新建会话”显示成功，保留连续 500 次刷新与选择回归，记录 `obj/tree-label-green.log`。
- 相关回归测试 45 项通过：Store 24、Adapter 8、Layout 13，包含新建名称、原生身份、实际标题的独立持久化测试。
- 新版目录：`E:\java\agent-dock-builds\agent-area-labels-20261115-122208`。运行 DLL 与编译输出哈希一致，匹配 PDB 与必需运行文件已核验；未覆盖用户已有版本。日志：`obj/tree-label-app-build.log`、`obj/tree-label-dll-build.log`、`obj/tree-label-DockStoreTests.log`、`obj/tree-label-DockAdapterTests.log`、`obj/tree-label-DockLayoutRestoreTests.log`。

## Agent 行加号与新会话归属修正（2026-11-15）

- Agent 行改为星号列和自动列布局，树项内容横向拉伸；右侧加号使用无外框模板，保留键盘及无障碍点击入口。
- 行构建函数接收完整客户端登记，统一产生名称并捕获项目、Agent 身份，再将两者传给创建入口，不依赖当前项目状态。
- 创建入口接收固定来源项目，验证客户端归属；完成后刷新来源项目、展开分组并同步选中新会话。
- 真实控件回归修复前退出码 9：加号右边缘为 121，树宽 580；修复后加号右边缘为 576。Agent 名称横坐标 44、会话名称为 60，子节点缩进保留。
- 回归在选择另一 Agent 的会话后，通过真实控件调用点击入口，验证生产行函数仍传出固定来源项目和 Agent 标识，追加节点仅属于目标根节点；连续 500 次重建、选择仍通过。
- 此回归覆盖控件布局、点击回调身份和树归属；完整 CLI 异步创建流程的绑定与转发经过独立静态审查，未宣称完成四种 CLI 的端到端操作测试。
- 日志：`obj/agent-row-red.log`、`obj/agent-row-green.log`、`obj/agent-row-build.log`。新版目录：`E:\java\agent-dock-builds\agent-area-plus-20261115-201708`，运行 DLL 哈希与编译输出一致。

# Agent Dock

> 2026-11-21 开发索引更新：当前本地验证目录为 `E:/java/agent-dock-builds/sidebar-terminal-20261121-release-r7`，启动其中 `WindowsTerminal.exe`。以下阶段记录按时间保留，旧 r6 及待审描述不代表当前状态。正式需求、设计、计划、测试及验收以 Trilium“知识库 / agent-dock”分类文档为准：测试 `HWLehMkU2Niz`，验收 `SR9IwMjfg7wM`。本地实现与隔离验证已完成，真实四 CLI 全链、SSH 实机连接和完整物理键鼠验收仍未执行；未提交或推送。

基于 Windows Terminal 的原生工作台二次开发。设计、开发进度与验证记录使用中文；本文件描述开发中的项目，不表示最终验收完成。

## 目标与范围

- 左侧上区选择项目，下区只展示用户已添加的 Agent 及其会话；右侧复用原生终端与多窗格。
- 首期客户端为 Codex、Claude Code、OpenCode、DeepSeek Harness。Pi 暂缓支持。先探测本地安装；缺失时维护窗口提供需确认的用户范围安装或人工策略，版本与正式扩展能力分别验证。
- 个人与项目两层长期记忆使用 Markdown，包括 `MEMORY.md`、主题笔记、`lesson.md` 和 ADR；提供独立总开关。
- SQLite 聊天历史与长期记忆分开，支持结构化消息、跨会话搜索、录制开关及删除。
- 除已批准的导航替换外保留 Windows Terminal 功能，按固定上游提交验收 SSH、配置、分屏、多窗口及其他原有能力。

## 开发构建

需要 Windows、VS 2026 的 C++／WinUI 工具、Windows SDK、.NET Framework 4.7.2 Targeting Pack、Rust 和 PowerShell 7.4 或更高版本。详细组件与已验证环境见 [Windows 构建说明](docs/development/windows-build.md)。

```powershell
pwsh -NoProfile -File tools/agent-dock/Build-Portable.ps1 -Configuration Debug -Portable
```

脚本构建原生程序和 Rust 服务，准备 DLL、合并资源、MCP 桥及适配资源。运行输出目录中的 `WindowsTerminal.exe`；必须保留完整目录，不能只复制单个 EXE。Release 构建可将 `Configuration` 改为 `Release`，最终交付仍须从指定目录重新构建与验收。

## 当前证据与限制

已有原生侧栏、记忆管理、聊天历史界面、服务进程与宿主桥的实现和测试。四种 CLI 的正式消息源、开场注入及生产调度仍在集成和复审；库测试、合成事件、本地模型探针、真实 CLI 与完整应用交互是不同证据，不能互相替代。GUI 点击、完整兼容清单和最终交付尚未全部通过。

最终完整源码目录为 `E:\java\agent-dock`，已在其中建立独立的已提交源码快照并保存原有文档。开发中的未提交改动仍须审查、提交后同步，再从目标目录构建与验收。代码目标仓库为 `https://github.com/yuminchao/agent-dock.git`；源码快照不表示已经推送或完成最终交付。

- [设计规格](docs/superpowers/specs/2026-11-07-agent-dock-design.md)
- [开发与验证状态](docs/development/implementation-status.md)
- [固定上游兼容清单](docs/development/windows-terminal-compatibility.md)
- [客户端兼容证据](docs/development/cli-compatibility.md)

## 来源

保留 Windows Terminal 上游历史和 MIT 许可。固定上游为 `cbc857bdf7749981890c5b561ee44ea31948bfb1`。记忆内核 codync-mem 的原始归档身份和本地改动分别记录在 `third_party/codync-mem/upstream-lock.json` 与 `LOCAL-PATCHES.md`，其原许可证随源码保留。dsh 历史 TUI 与兼容补丁的来源、许可证和已验证边界见客户端说明；不将当前 Web 启动器冒充终端版。

## 2026-11-19 侧栏解耦收口（Task16A）

工作台业务状态由进程级 Services、Controller 与 TerminalHost 持有。页面只投影快照并提交固定项目／Agent／会话身份；树、搜索和 resume picker 共用激活入口，每会话复用一个后台终端。项目内同种 Agent 唯一，Agent 是虚拟节点，普通原生终端仍保留独立菜单、分屏及缓冲恢复。

启动加载登记成功后，服务主动只读扫描所有项目和 Agent 的原生会话目录；切换项目由同一服务刷新该项目，扫描不 prepare、不打开终端、不选中会话。无需先点击项目，也不依赖渲染副作用。未知版本或目录不可读不会回退执行旧 C++ CLI 启动器；现有登记仍保留。

随包 Node 固定 24.10.0，校验官方二进制与完整许可 SHA256。明确支持的 CLI 版本为 Codex 0.157.1、Claude Code 2.1.283、OpenCode 1.17.11／1.19.5、dsh 0.0.1；Pi 暂缓。首次添加先检测与展示维护策略，用户确认后才安装，安装后再次检测；返回码零不代表可用。关闭维护窗口只结束其自有进程树。此轮没有真实全局安装、登录或模型请求。

已移除 Page 旧业务 Store／Lifecycle／内容映射和停用的布局自动 Prepare／Bind／Capture 路径。生产 CLI 配置及执行只经脚本计划。旧 PowerShell／配置生成逻辑移到 ut_app/DockLegacyTestLaunch.h，仅用于保留权限、历史与缓冲回归，不进入产品启动路径。通用授权、正文票据、历史、记忆及普通 native/buffer 机制保留。

Test-SessionDecoupling.ps1 的 Contracts／Runtime／Host／Controller／Sidebar／Bootstrap／All 均有真实检查。TAEF 按单类运行并动态核验计数；Runtime 发现全部 runtime 与 adapter Node 测试并串行执行文件，同时核验全部脚本资源哈希。任一失败、零项或关键跳过令阶段返回非零，All 保留各项结果继续收集矩阵。需要 PowerShell 7.4+；CLI 布局参数为 -RuntimeDirectory，专用原生目录为 -NativeRuntimeDirectory，日志为 -LogDirectory。

Task16A 不等于完整发行验收。最终 Release 独立目录、逐资源 manifest、完整实际 UI／截图和当前桌面下安全键盘路径仍属于 Task16B。物理键测试遇到 foreground=0 时保留安全拒绝和非零结果，不向外部窗口发送输入，不将未执行算通过。详细红绿、实际计数与剩余项见计划工作台 task-16a-report.md。

当前还存在待 Task16B 修复的首次 view／固定来源边界：零点击首项目 AddAgent 的 Controller 初始选择未显式建立；维护期间切到 B 会错误地让仍存在的来源 A 失效。最终应允许完成操作只写捕获的 A，删除 A 才拒绝，三条实际 Page 流程均需验证。现有 SourceSwitchAndDeleteRejectAdd 通过不能替代这一语义。

## 2026-11-19：Task16 完整 Release 与本地验收

应用服务在模型就绪时只读枚举全部已登记项目/Agent的原生历史，切项目只刷新该项目，不创建或激活终端。窗口订阅建立已有首项目视图，所以首次零点击添加Agent可用。维护操作固定捕获来源：切到B仍只向原来源A完成；真实删除尚无Agent的A后拒绝添加，运行中项目仍受删除保护。

侧栏保留原生标题/重命名控件、普通终端和底部搜索/settings；Agent与plus不参与业务选择，业务会话通过固定key复用后台terminal。六状态与动画、独立上下split偏好均有原生回归。侧栏浅/深色/系统高对比使用成对颜色，活动终端的背景不再覆盖侧栏；终端本身配色保持原逻辑。History和Memory已通过实际按钮打开原生对话框的私有服务验证。

最终本地交付候选为 `E:/java/agent-dock-builds/sidebar-terminal-20261119-release-r6`，运行其中 `WindowsTerminal.exe`。旧无后缀/r2–r5目录只作诊断，不作为交付。完整清单429项；固定Node24.10.0及完整LICENSE、四adapter/plugin/vendor、runner/bootstrap、history/memory/MCP服务和WinUI资源均随包。新编译资源守卫核对43项PRI内XBF与当前编译源，拒绝旧SearchBoxControl/TermControl资源；Control DLL打包目标会同步当前静态库完整PRI/XAML树。

构建可使用 `Build-Portable.ps1 -Configuration Release -Portable -IncludeTests`，在同一构建图完成App+UT之后才准备layout。`Test-SessionDecoupling.ps1`新增Configuration，All使用包内Node/runner/tests，并包含NativeLayoutResources、同配置NativePage/Bootstrap/Views。原生验证以完整包副本运行，UseRuntimeComponents不覆盖为Debug组件。重新构建后须制作新的完整包并核对来源，不以旧冻结包代替当前产物。

当前桌面的输入证明明确为自有HWND/线程上的Native2真实消息；点击等价为UIAutomation，不冒称物理键鼠。真实四CLI只读版本为Codex0.157.1、ClaudeCode2.1.283、OpenCode1.19.5、dsh0.1.5-rc.3；未执行真实安装、登录或模型请求。维护安装使用隔离fakeCLI；两实际STA Page共享Services并独立取消，最后验证自有根/窗口/dispatcher关闭。已知Win10 XAML卸载边界沿用生产WindowEmperor自进程退出方式，保留实际失败码。

证据与原始需求映射：`.superpowers/sdd/2026-11-16-sidebar-terminal-decoupling/task-16-report.md`、`task-16b-report.md`。最终截图在 `obj/task16b-final-visuals`，都是自有夹具实际XAML渲染，无用户桌面或后期补字。最终全计划独立审查由主控完成；本地测试不替代该审查。分发合同中唯一文件symlink权限项单列未执行，不计成通过。

最终验收结果：All 24/24、12类TAEF191/191、包内Node164/164、ConPTY2/2，exit0，关键项零跳过。日志：obj/task16b-release-r6-final2-all；资源43/43、包及测试副本各429项SHA一致。一次未复现Node入口超时及其重跑证据保留在16B报告。等待主控全计划最终独立审查。

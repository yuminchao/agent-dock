# Windows 原生构建基线

## TerminalApp 组件测试部署

已构建 Debug portable 布局与 `src/cascadia/ut_app/TerminalApp.UnitTests.vcxproj` 后，运行 `pwsh -NoProfile -File tools/agent-dock/Test-TerminalApp.ps1`。可传 `-Selection "@Name='*DockLayoutRestoreTests*'"` 选定范围；排除用 `not(@Name='*方法名*')`，语法见 [微软 TAEF 选择文档](https://learn.microsoft.com/en-us/windows-hardware/drivers/taef/selection)。脚本只运行该程序集，不代表全部上游套件或 GUI 已验收。

该脚本在本树 `obj/agent-dock-test-runs` 下建立独立 TAEF 运行目录并复制合并 PRI，保证资源管理器可以初始化；同时为组件 DLL 准备同轮 `OpenConsole.exe`，核对其哈希，防止静态 ConPTY 库在缺少配套宿主时回退系统 conhost。真实组件测试先检查资源和宿主，再通过本轮 DLL 的 factory 激活；不向系统注册类、不启用开发者模式。日志目录包含依赖哈希、输出及真实原生退出码。TAEF 副本仅供测试，不纳入 EXE 分发。

当前新组件回读测试曾因缺少 PRI 导致资源加载失败，再因缺少配套宿主无法完成输入。补齐部署后已完成缺宿主失败／恢复宿主通过的对照，真实写入、QI 和子进程反转 nonce 三项通过；它不等同真实用户输入来源与自动记忆提炼已经接通。

固定上游：`microsoft/terminal` 的 `cbc857bdf7749981890c5b561ee44ea31948bfb1`。现已完成原生编译及完整 portable 目录的 EXE 启动验证；默认单元测试有部分通过及已记录失败／阻塞，完整 GUI、SSH 和兼容实测尚未完成。逐套结果见 implementation-status.md，不将进程响应当作全部功能通过。

## 环境与缺口

编辑工具注意：本机 `python` 命令解析到 Windows Store 应用执行别名，可能不执行管道传入脚本；不能仅凭退出码判断编辑生效。优先用 `apply_patch` 或 PowerShell 原生文件接口；确需 Python 时先验证 `py.exe` 的版本和实际运行输出。修改后检查文件差异，新增测试未进入源码／工程时，原有测试通过不算新增行为的 RED/GREEN。

初始预检环境为 Windows 11 build 26200、PowerShell 7.6.4。经用户授权后已安装 VS Community 2026、C++／WinUI 工具、Windows SDK 26100.9457、.NET Framework 4.7.2 Targeting Pack 和 .NET SDK 10.0.403；实际原生构建已成功。Rust 1.99.1 位于 `C:\Users\NUC\.cargo\bin`，供新增本地服务构建；它不是固定上游本身的必要条件。版本和磁盘余量应在复现时重新检查，不能将初始未安装状态当成当前结论。没有自动重启或更改开发者模式。

## 依赖准备与复现

固定 README 要求 VS 2026 18.6+、Windows 11 SDK 10.0.26100.8249+、C++ 桌面开发、WinUI 应用开发、.NET Framework 4.7.2 Targeting Pack。本机已按授权安装相应官方组件；以下保留在其他机器复现的安装方式。从 [VS 官方下载](https://visualstudio.microsoft.com/downloads/) 获取 Community 2026 bootstrapper `vs_Community.exe`，在其所在目录执行下列命令。无需导入仓库包含 ARM/F# 等广泛组件的整份 .vsconfig。

```powershell
.\vs_Community.exe --wait --passive --norestart --add Microsoft.VisualStudio.Workload.NativeDesktop --add Microsoft.VisualStudio.Workload.Universal --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 --add Microsoft.VisualStudio.Component.WindowsAppSdkSupport.Cpp --add Microsoft.VisualStudio.ComponentGroup.UWP.VC --add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging --add Microsoft.VisualStudio.Component.Windows11SDK.26100 --add Microsoft.Net.Component.4.7.2.TargetingPack
```

组件 ID 依据 [VS 2026 官方组件目录](https://learn.microsoft.com/en-us/visualstudio/install/workload-component-id-vs-community?view=vs-2026)。不使用 includeOptional/includeRecommended。安装后在 Installer 核实 18.6+；SDK 组件 ID 不保证补丁版本，从 [SDK 官方下载](https://developer.microsoft.com/windows/downloads/windows-sdk/) 获取 26100 系列 8249 或更高补丁，检查注册表 KitsRoot10 下 Include 的实际版本与 bin 工具。通过 Windows 设置的“开发者模式”开启本地包部署；不得在当前轮自动启用或重启。PowerShell 需要 7.4+（本包装器利用原生命令异常传播），上游仅要求 7+。

## 执行

```powershell
pwsh -NoProfile -File tools/agent-dock/Test-Workbench.ps1 -PreflightOnly
pwsh -NoProfile -File tools/agent-dock/Test-Workbench.ps1
```

固定版本没有 .gitmodules，脚本仅在实际存在时执行 `git submodule update --init --recursive`。脚本导入 tools/OpenConsole.psm1，调用 Set-MsBuildDevEnvironment、Invoke-OpenConsoleBuild（Debug/x64）、Invoke-OpenConsoleTests（默认单元测试）。模块会下载本地 VSSetup 模块及 NuGet 依赖，需要网络。遇网络问题可使用用户提供的代理 192.168.3.50:7890，注意不要将凭证写入日志。

上游构建函数连续运行两次 NuGet 和 MSBuild，测试函数循环执行 TAEF，仅检查最终 LASTEXITCODE 会遗漏早期失败。包装器使用 ErrorActionPreference=Stop 和 PSNativeCommandUseErrorActionPreference=true，使内部每次非零原生退出立即中止，同时显式检查阶段退出码。未找到命令也抛错。默认 tests.xml 包含 12 套 unit；feature/uia/winconpty 不属于默认单元测试，不宣称已覆盖。

当前 `LocalTests_TerminalApp` 的 UAP 用例需要匹配版本的 Te.Service 及包部署条件。普通权限下前台启动实际返回 `0x80070005`；管理员安装请求被系统报告为用户取消，服务未安装，不能把 UI 测试项目编译成功当成用例通过。没有更改 RunAs 来绕过宿主，也没有自动开启开发者模式。后续在具备条件的机器按[微软 Te.Service 文档](https://learn.microsoft.com/windows-hardware/drivers/taef/te-service)准备测试环境再运行；其余纯原生测试和 Rust 服务测试可独立执行。

## 启动与验收

### 已实测的完整 EXE 目录

本次实跑确认普通命令行 Build 仅产出文件不保证可启动布局：缺少合并 `resources.pri` 和 full XAML 时，`TerminalApp.App` 激活失败 `0x80040154`，最终 abort。执行原生 `_WTPrepareUnpackagedLayoutForRun` 后，生成约11MiB的 `resources.pri`、复制完整 `Microsoft.UI.Xaml.dll` 与 `OpenConsole.exe`，开发 EXE 已建立正常窗口并响应，未开启开发者模式。

可复现命令：

```powershell
pwsh -NoProfile -File tools/agent-dock/Build-Portable.ps1 -Configuration Debug -VcpkgRoot 'C:\Users\NUC\.codex\deps\agent-dock-vcpkg' -Portable
```

该命令构建输出目录内的完整运行布局，不自动启动、不部署 AppX、不修改系统默认终端。启动 `bin/x64/Debug/WindowsTerminal/WindowsTerminal.exe` 时须保留同目录全部 DLL／资源；不能单独复制 EXE。当前正常窗口的进程证据不等于按钮、会话、SSH、记忆等全部交互已验收，也不代表最终 Agent Dock 已完成。

固定源码另有 unpackaged／portable 路径：`TerminalSettingsModel/FileUtils.cpp` 检测 EXE 同目录的 `.portable` 标记，`AppLogic.cpp` 也明确处理未打包资源语言设置。下面沿用的 building.md 包部署说明不能据此推断当前版本绝不支持直接 EXE；最终分发应优先验证完整产物目录的 portable 启动（DLL／PRI／资源齐全），记录真实结果后确定交付方式。不得仅复制单个 EXE 并声称可用，也不应为未验证的启动假设自动开启开发者模式。

构建通过后用 Visual Studio 打开 OpenConsole.slnx，设置 CascadiaPackage 为启动项目，将 Application process 与 Background task process 设为 Native Only，再 F5 部署调试。不要直接启动裸 WindowsTerminal.exe。参考固定上游 doc/building.md；其中 2022 硬编码部署路径不适用于当前机器，不照搬。

从完整 portable 目录或 AppX 部署路径启动后，逐项执行 windows-terminal-compatibility.md，记录测试总数、通过数、失败数、阻碍数、中文输入、复制粘贴、滚动和正常退出日志。SSH 需要可用主机。原生编译、portable 正常窗口和响应已验证，AppX 部署及完整兼容交互尚未验收；未通过的默认套件和兼容项仍须在最终发布前处理，不能用纯模型或编译结果代替。

安装空间由 Installer 根据实际选择计算；当前 C 约 230 GiB、E 约 854 GiB 可用，不能据此保证安装成功。安装器会请求管理员权限，--norestart 禁止自动重启，但依赖仍可能要求随后人工重启。SDK 补丁从卸载注册表的 DisplayVersion 核实，Include 的 10.0.26100.0 目录并不包含补丁号；记录不足时预检保守失败。CLI 版本证据见本地 ledger 的 cli-preflight.md，仅是预检。
预检仅核实当前实现列出的登记项；WinUI/.NET targeting pack 与 MSVC/SDK 工具文件的完整性尚需 Installer 和实际编译验证，不能将登记项通过视为完整环境就绪。原生失败偏好在 OpenConsole 模块脚本作用域设置，并在 finally 中恢复；跨模块契约运行未修改的真实包装器副本，受控依赖不会替代原生验收。

开发者模式属于本地开发包部署条件，不是纯编译前置。关闭时包装器输出部署条件未满足警告，纯预检和编译仍可继续；脚本不会写注册表或切换系统模式。默认 TAEF 若实际依赖部署而失败，仍按真实非零退出传播，不跳过或降级为通过。完整原生部署和兼容验收门槛保持不变。

## 独立分发目录与清单

从最终源码目录运行以下命令，脚本默认先完整构建原生宿主和 Rust 服务，再打包到新的目录；目标已有内容时直接拒绝，不覆盖文件：

```powershell
pwsh -NoProfile -File tools/agent-dock/Build-Distribution.ps1 -Configuration Debug -OutputDirectory 'E:\java\agent-dock-dist' -VcpkgRoot 'C:\Users\NUC\.codex\deps\agent-dock-vcpkg'
```

分发包含根级 EXE／DLL／PRI／WINMD／XML、完整已知 XAML 组件目录、四种适配器与嵌套 vendor 依赖、许可证，以及新建的 `.portable` 标记。文件链接被读取后写成普通文件，目录重解析点被拒绝；不复制开发输出内的 settings、memory、history、chat、缓存、数据库或 Git 数据。`-IncludeSymbols` 可另附 PDB。运行时应保留整个目录并启动其中的 `WindowsTerminal.exe`，不能仅复制 EXE。

`build-manifest.json` 记录源码提交和 dirty 状态、构建起止 UTC、打包 UTC、每个载荷文件大小与 SHA256，以及 EXE／DLL 的可用文件／产品版本（Rust 服务无版本资源时为 null，其精确身份由文件摘要记录）。清单不对自身计算摘要。脚本不启动程序、不执行交互验收、不更改默认终端。

只检查已有布局时可显式使用 `-SkipBuild -RuntimeDirectory <完整运行布局>`。该模式将构建时间记为 null、来源标记为 `not-final-existing-layout-source-match-unproven`，表示没有证明现有二进制对应当前源码，不能作为最终从 E 盘源码构建的证据。默认完整构建仍需后续真实启动与功能验收，未签名目录不代表正式安装包。

契约验证：`pwsh -NoProfile -File tools/agent-dock/Test-Distribution.ps1`。临时 fixture 检查语言与插件资源、用户数据排除、清单摘要、拒绝覆盖、缺依赖和目录链接；系统不允许创建文件符号链接时明确报告 SKIP。

## 干净源码树的 NuGet 恢复

`Build-Portable.ps1`（以及默认调用它的 `Build-Distribution.ps1`）会先建立 VS 构建环境，在原生 `Build;_WTPrepareUnpackagedLayoutForRun` 前依次恢复 `OpenConsole.slnx` 和 `dep/nuget/packages.config`。两步使用源码树自带的 `dep/nuget/nuget.exe`，显式指定本树的 `NuGet.config` 和 `packages` 目录；任一步失败立即中止，不继续原生构建。没有调用会额外构建整份 solution 的 `Invoke-OpenConsoleBuild`，也不修改上游模块。目标根 packages 与 NuGet.config 的 repositorypath/globalPackagesFolder、上游 TAEF 路径保持一致。

干净 clone 没有开发目录的 packages 或 `.PowershellModules`，首次恢复需要访问 NuGet.config 内的公开 TerminalDependencies 源；上游构建环境初始化还可能下载 VSSetup 模块。需要已安装的 VS／SDK／Rust 工具。solution 恢复本身会评估项目 import，因此也需要 vcpkg 工具目录：若仓库的 `dep/vcpkg` 尚未准备，请使用已有完整工具目录，例如 `-VcpkgRoot 'C:\Users\NUC\.codex\deps\agent-dock-vcpkg'`；不能以复制开发 packages 代替恢复。`vcpkg.props` 缺失会产生 MSB4019，先修正工具根再重试。包下载不证明后续原生编译或最终应用验收通过。

可单独运行恢复失败传播与顺序契约：`pwsh -NoProfile -File tools/agent-dock/Test-NativeRestore.ps1`。该测试使用受控执行器验证两阶段顺序、两种非零退出中止、目标包路径，以及真实 Build-Portable 调用位于原生构建之前，不执行 Cargo 或原生构建。

## 独立历史服务检查

运行 `pwsh -NoProfile -File tools/agent-dock/Test-History.ps1`，依次执行历史服务的 `cargo fmt --check`、`cargo clippy --all-targets -- -D warnings`、`cargo test` 和 `cargo build --release`，后三步使用锁文件。任一步失败立即终止；脚本不启动服务、不运行原生界面，也不把库测试当作四种 CLI 的联合验收。可用 `-CargoExecutable` 指定 Cargo 的完整路径。

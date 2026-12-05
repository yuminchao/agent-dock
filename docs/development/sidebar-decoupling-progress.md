# 侧栏解耦实施进度

> 2026-11-21 过程索引：本地实现与隔离验证已完成，审查问题均已关闭；运行目录 `E:/java/agent-dock-builds/sidebar-terminal-20261121-release-r7`。正式需求、设计、计划、测试和验收已通过 Trilium MCP 归档到“知识库 / agent-dock”；测试 `HWLehMkU2Niz`、验收 `SR9IwMjfg7wM`。真实四 CLI 全链、SSH 实机连接及完整物理键鼠验收仍未执行。下文是保留的历史过程证据，不是最终交付载体。

## 基线

HEAD：265200a257c0e6d3ea7102fe0371c164c8ba2275。保留全部既有未提交改动；不提交、不复制认证配置或对话正文。
运行目录：E:\java\agent-dock-builds\agent-area-treefix-20261115-235040。
历史证据：docs/development/2026-11-15-tree-recycled-labels.md；历史结果不代替本次执行。

| 原始状态及路径 | UTC 修改时间 | SHA256 |
|---|---|---|
|  M src/agent-dock/adapters/dsh/README.md | 2026-11-14T10:06:12.6447871Z | 542869DDB93A298C059B45E9215970A15817ADF14E1F4EAD76384B57C1820205 |
|  M src/cascadia/TerminalApp/DockClientProbe.cpp | 2026-11-15T15:29:52.1217138Z | C0A9EFA90BCE7F9A3B814AAFFFEEA74356B47B8B57EB12F62BDF2E1D162345FE |
|  M src/cascadia/TerminalApp/DockLayoutRestore.h | 2026-11-14T10:14:46.2563636Z | 999354B9C03F94D2A376472A5A350C12E6D15D349B8F08AE99AA0B608BB65DEF |
|  M src/cascadia/TerminalApp/DockSidebar.cpp | 2026-11-15T04:17:20.2484531Z | F6D2918F592037CC160DF6608E2E03879F76A9327852B94CE6D457F4502B6AA9 |
|  M src/cascadia/TerminalApp/DockSidebar.h | 2026-11-14T09:59:30.3292978Z | 69B30267AD699741F9BC347E0D865C72515A4DDBDA3FDD599211F6FB7990EBE4 |
|  M src/cascadia/TerminalApp/DockSidebar.xaml | 2026-11-14T10:07:28.5234862Z | A8B05F512D230D066315D4A7F7ED093C2E770626D2F4B3668BE80B6EE49D727D |
|  M src/cascadia/TerminalApp/DockStore.cpp | 2026-11-14T15:10:50.2931425Z | 1498D3E4D3DA5CFB1D27EE556BFD1ABF33040768E996FF9741DB0766CBB007AC |
|  M src/cascadia/TerminalApp/DockStore.h | 2026-11-14T15:10:50.2931425Z | 4C39D83E13E08A7736B1AA58D988AB095CB1E4172CFF7F97895BD23F84019C61 |
|  M src/cascadia/TerminalApp/TerminalPage.Dock.cpp | 2026-11-15T15:35:26.7334979Z | F5C0F83A2104E30160A611FECF542301C4C2C7AF5C2381985375A8F3BF0CDDBD |
|  M src/cascadia/TerminalApp/TerminalPage.cpp | 2026-11-14T10:25:02.4777754Z | E30CBA37739A73E53EBED2A2888398405971B9970878672D67EAC5E5ECD42202 |
|  M src/cascadia/TerminalApp/TerminalPage.h | 2026-11-15T12:08:11.4377189Z | F5750887F133FD7EABAF86E6D95948528831D5C12313964F2207C3776804A49A |
|  M src/cascadia/TerminalControl/TermControl.cpp | 2026-11-14T10:23:35.0801305Z | 0FC60298365AD046E0F8A6D2D39AF2E1FB77E6EE024953EC7EE8AD0E944014CE |
|  M src/cascadia/TerminalControl/TermControl.h | 2026-11-14T10:23:35.1213993Z | 466CA41E41C717BD60DD7B69D6225A5A21674B05FB67A4843E1C4D1945560AF0 |
|  M src/cascadia/TerminalControl/TermControl.idl | 2026-11-14T10:23:35.1613096Z | A53F1092BCAA99A11FC860415DFD8216D82903B62AEFE93C93C46881D3362A12 |
|  M src/cascadia/UnitTests_Control/Control.UnitTests.vcxproj | 2026-11-14T10:23:35.2013410Z | C59AE59A4DFFF443EC6866BEE9BA6E6FB8839D579C4F3442300CC600D4CE44CA |
|  M src/cascadia/ut_app/DockAdapterTests.cpp | 2026-11-14T10:17:52.3595206Z | 96F2DD417BE73F85FB16DE9529F2CBE0151729D91B28E598BD24F5AB0E523AC2 |
|  M src/cascadia/ut_app/DockAgentBrokerTests.cpp | 2026-11-15T15:31:25.2716752Z | 2A35BD6C373B3C12F370A01959E34AE785365DC3D5EB41CD9289A7319FFA6A4F |
|  M src/cascadia/ut_app/DockClientProbeTests.cpp | 2026-11-15T15:28:17.2804184Z | 72AB4509331DFD059913D3F8AFE9C4CD55EDD5C00C99858DA998DA5050A04DCA |
|  M src/cascadia/ut_app/DockLayoutRestoreTests.cpp | 2026-11-14T10:15:08.4774294Z | 6A241301F93EFD2E2501172CF163D25A16C432A6B0B4519D34B2E49A91C8D89A |
|  M src/cascadia/ut_app/DockStoreTests.cpp | 2026-11-15T04:18:02.4191951Z | EC15CEED78CE6966613D10706ED22192856613DD36D669F313E6539E1072844A |
| ?? docs/development/2026-11-14-session-tree-crash.md | 2026-11-14T15:49:35.9928385Z | 5A74E8C643C2363601AF0CFA8FADB4FBCF553FDD9E3E2CACD58E0B46412B2C54 |
| ?? docs/development/2026-11-15-codex-npm-launch.md | 2026-11-15T15:38:14.2886885Z | 5C5F6CC7F00930BE3011CEE9D198C20966066DE81D45617A23CE39B42C9850DA |
| ?? docs/development/2026-11-15-tree-recycled-labels.md | 2026-11-15T15:51:32.9465764Z | AF8222B9BE719CB4383B5E7C4BB3E99F7C4B90235062EB4570B0C1294B55CD6E |
| ?? docs/superpowers/plans/2026-11-14-sidebar-session.md | 2026-11-15T12:17:32.0495881Z | 50611652DB2452629FC0FCCFBE8931E34855D0EF427E3A848E59A7905F292515 |
| ?? docs/superpowers/plans/2026-11-16-sidebar-terminal-decoupling.md | 2026-11-15T16:23:09.8076917Z | 08ECD307F4799F3CFBB916735D027760DE2327367B5213C3741F7B87D2FB588E |
| ?? docs/superpowers/specs/2026-11-14-sidebar-session-design.md | 2026-11-15T12:17:32.0482282Z | 1C7ACE201BDF3E2B2AD0E7D49AC781F9557032E4760595D0DFA429916F7BED94 |
| ?? docs/superpowers/specs/2026-11-15-sidebar-terminal-decoupling-design.md | 2026-11-15T16:21:59.3778324Z | AA5AFF1AD0BC43B52FD789914ADD66E0F6221E8A6A70EC1F591A79D68C2482E9 |
| ?? src/agent-dock/adapters/dsh/session-catalog.mjs | 2026-11-14T10:03:27.1144847Z | 935817D3CF325AD1F5FA798BF931F60CF50ECAC5A29EA01D9EF698221D6B1CAE |
| ?? src/agent-dock/adapters/dsh/session-catalog.test.mjs | 2026-11-14T10:04:18.7866113Z | 64D44C631D2843E0C5038621DCA100FEAC9AEBA296FD9CDFA05B3C341B62BDAA |
| ?? src/cascadia/TerminalApp/DockLabels.h | 2026-11-15T04:17:20.2494529Z | 9C878B397B4D1813F68E732566CBC7D303C80B0F1539B4138E5B8BDE357FE851 |
| ?? src/cascadia/TerminalApp/DockSearch.h | 2026-11-14T10:03:52.2603894Z | 59737DF6931DB987AC3F98878961D29F47137149F3FF2AC91D38710CA89030AF |
| ?? src/cascadia/TerminalApp/DockSessionCatalog.h | 2026-11-14T10:17:52.3595206Z | BD2F82F325FCA4AFCE99E447B245E8A5D9E4BFC4A565D1D439ACEF215E80DFEB |
| ?? src/cascadia/TerminalApp/DockTreeView.h | 2026-11-15T15:48:07.2084972Z | 933F4923DC14C8AE6C34835B097D4DA472CD463C9E6BED6DA8EE1BF3DF82596C |
| ?? src/cascadia/TerminalControl/DockResumeCommand.h | 2026-11-14T10:13:06.9321812Z | FF6ABCCB0A20977A0ADEFE463581DA8E4FFD789B1A2710AF0751257CEBCF52CD |
| ?? src/cascadia/UnitTests_Control/DockResumeCommandTests.cpp | 2026-11-14T10:14:34.0945970Z | 31DD91351F7013C37BB27AA8B69FA923DF2196D2333B65C900515C7680A9A6C9 |
| ?? tools/agent-dock/Test-TreeSelection.ps1 | 2026-11-15T15:51:32.9465764Z | BF63215F1E910B5FDCAC5754B80600C5A32F4FB04BC19A817C0B2718B4031768 |
| ?? tools/agent-dock/TreeSelectionRegression.cpp | 2026-11-15T15:49:25.0910791Z | D3BDB835F0332A7C792CC88DC4F2961F1E665346E951145B14F22244C0488D5F |

## 原生运行产物

| 路径 | UTC 修改时间 | SHA256 |
|---|---|---|
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\agent-dock-mcp.exe | 2026-11-13T15:49:08.7177925Z | 6F65876FD37965173341C8D91A42526A573806AEDB778BA6A25E9ED4E2E8C921 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\history-service.exe | 2026-11-13T15:48:55.7179554Z | A34F8EBA3BC3F70186BF9EEEC9E6573882825B57B3EC553F10FE88084529EF03 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\memory-service.exe | 2026-11-13T15:49:06.3697822Z | DB7D387BAA9E284ABB7F410D8876B4072FE1F342431F63DEB9FD5A2DEFCB8DCF |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.Terminal.Control.dll | 2026-11-14T10:37:30.9459279Z | 0489AF7CB846FA42213FE6FD8D654E30A910455D861706BFE4770CBA286DEF14 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.Terminal.Control.pri | 2026-11-14T10:02:49.1802255Z | 850202E5243E4AD6052693F616CB6DD0CA7CF8E09E7A4C71B1DB010C9AA8EC42 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.Terminal.Settings.Editor.dll | 2026-11-14T10:42:14.0574156Z | 617182857451E7CA537DA63EAFA69D0E83FCCA75E503C2C0B1EB1C3511EF9EC3 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.Terminal.Settings.Editor.pri | 2026-11-14T10:07:38.9184577Z | 6E21E583A0CE94C3FFC095165CDC29A52E2DE3DFCF5ADBDE16144CEB8648924D |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.Terminal.Settings.Model.dll | 2026-11-14T10:37:57.9129790Z | 2B04410258DEA4CE13F00552DD9AF7F2FD56F87665F0F75692BFFCAAA50580F0 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.Terminal.Settings.Model.pri | 2026-11-14T10:04:32.4311795Z | 133F34F40D6348938764FC43BA3C80F47B1C19F17AB4051001F440681147CEFE |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.Terminal.TerminalConnection.pri | 2026-11-14T10:36:12.8058368Z | 6DDF2B179BFA2F2DC83CACDF0B64226B321FB25FEE11D60400B3F5186273EFE4 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.Terminal.UI.dll | 2026-11-14T10:36:30.8337977Z | 00B79E781C0D1B545B80A4F042E5DE5176AB4202B5F1454C37C5DFF18EF0C745 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.Terminal.UI.Markdown.dll | 2026-11-14T10:37:03.0381717Z | CDA5F1477C3D6F618FC37CA061A15D637A41F11954FC48A135F5ABF35319D678 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.Terminal.UI.Markdown.pri | 2026-11-14T10:37:03.1684423Z | 2917784538EDB1234E7FF390EA5C23A275DFCDE216C5CDF7FF4A0CF604DF961E |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.Terminal.UI.pri | 2026-11-14T10:36:30.9852641Z | 1EEBF8C675F22404491A1B2416BB650E43D837A6F1B08CBD9C79FA96F172D69A |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.UI.Xaml.dll | 2023-05-05T10:38:34.0000000Z | 8B92DE46C8950CED663E970A3352D3930FF3C978F3C73770935B5316CF6CA5AD |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\Microsoft.UI.Xaml.pri | 2023-05-05T18:59:42.0000000Z | 740D50A9E4B5BEA02E39AE58A150A6E2937880615D13E4305563F89D5B8074C3 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\OpenConsole.exe | 2026-11-14T10:42:03.6494610Z | A8FF77FE1D98A83E0091C5A071237AECA320F00F8504DA9E2CD9EB4EC6E75F64 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\resources.pri | 2026-11-14T10:39:36.0689852Z | 3EC00F161EB31499036C3FFF036032284156A80A59311D0CF84C5C96EEC5D095 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\TerminalApp.dll | 2026-11-15T15:48:49.2414233Z | BD8ABA0336697205C7D38579C4EEDBA1B796BC010F3915D80C17EB07897D973F |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\TerminalApp.pri | 2026-11-14T10:10:55.1840603Z | 9D79763B7C7235F7FF362A9BE22ABD9B353AF4BEF1B2550E0B8D30A1F912886C |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\TerminalConnection.dll | 2026-11-14T10:36:12.6032250Z | 65BD94930D990E8C41F9F06D110CFB8A08D4304A9170638E57B98651993DB14A |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\TerminalThemeHelpers.dll | 2025-08-11T22:01:52.0000000Z | 929DDFB7696BBE75234B2BF2AE1997B05502CC45B263CE53A5D27E7BF23ABD77 |
| E:\java\agent-dock-builds\agent-area-treefix-20261115-235040\WindowsTerminal.exe | 2026-11-14T10:42:31.4646595Z | 119A06E7F331AB62B5E75CDDEAD8D8F7E3569DF7D74C4B89EF6A9992258C50EC |

## 任务状态与决策

| 任务 | 状态 | 决策及证据 |
|---|---|---|
| 1 | 完成 | 旧版基线入口，仅聚合现有检查；新模块阶段明确 NotImplemented |
| 2 | 完成 | 身份／状态契约与纯Reducer；TAEF7/7；独立审查和修复复审通过 |
| 3 | 完成 | Node13、原生TAEF11及发行回归通过；四项审查问题和清理所有权协议已修复并复审通过 |
| 4 | 完成 | Codex脚本完整接入；Node55和生产C++/driver/原生只读契约1通过，子任务均完成独立审查 |
| 5 | 完成 | Claude入口/目录/准备与driver；74项脚本和转发测试、真实只读准备及独立审查通过 |
| 6 | 完成 | OpenCode脚本、版本与正式元数据；Node109、原生精确12及独立复审通过 |
| 7 | 完成 | dsh入口/目录/启动准备与原生配置合并；串行106测试、真实隔离准备及独立审查通过 |
| 8 | 完成 | runner/宿主/真实Page后端与迁移；独立ConPTY、跨STA、UI和原生80项验证通过 |
| 9 | 完成 | 协调器与Agent/项目命令独立审查通过，六类120项；UI尚待11接线 |
| 10 | 完成 | 缓存分页/原生身份事务/可信元数据及字段重试通过独立复审 |
| 11 | 完成 | 全Page业务切Controller与纯快照投影；独立184项及实际UI导航/布局/原生功能通过 |
| 12 | 完成 | 生产Presenter及不可选Agent；独立105项/Single500/None500和实际Page验证通过 |
| 13 | 完成 | 六态24/16、独立选择、主题/动画释放/真实UI；独立105项通过 |
| 14 | 完成 | 真实分割/偏好/resize/底栏无业务副作用；独立106项及实际Page通过 |
| 15 | 完成 | 真实维护TermControl确认/复检/取消树/业务隔离；独立111原生+39脚本与actualBootstrap通过 |
| 16 | 实施中 | 原始需求最终审计/启动扫描/旧路清理/全聚合验证及完整发行 |

## 本次验证（2026-11-16）

- 原生树控件独立执行退出 0：500 轮重建及回收标签检查通过，日志 `obj/tree-selection-regression/ea7198709fcc4960bcd496ee722418d9`。
- DockStoreTests 独立执行退出 0：24/24，日志 `obj/agent-dock-test-runs/0e202b46547d41c8bb20ba7d9ceb4675`。
- All 聚合执行退出 0：3 项检查；Node 目录测试 1 项、DockStoreTests 24 项、真实树控件 500 轮。独立日志 `obj/session-decoupling/b12692c51eac4bc18764591dc15f7d2d`。
- Contracts 未实现阶段退出 1；Sidebar 传入临时目录下不存在的运行目录退出 1。未执行不存在的测试类。
- 首轮 All 检测到 Node 默认 spec reporter 无 TAP 计数而拒绝通过（退出 1）；固定 `--test-reporter=tap` 后通过，未降低零测试检查要求。
- Runtime 和 Sidebar 仅代表旧目录适配器、旧树控件基线；Contracts、Host、Controller、Bootstrap 尚未实现。All 仅汇总现有检查，不代表完整解耦验收。
- 未运行原生主工程构建；树控件测试只编译独立回归宿主。完整应用人工验收仍需后续进行。

## 任务2验证

- 原生构建通过，TAEF最终7/7，无失败／阻塞／跳过。
- 预期nativeId保护和Opened保持Busy的回归先红灯5/7，修复后7/7。
- 日志：`obj/dock-state-task2/review1-red-taef.log`、`obj/dock-state-task2/review1-green-taef.log`、`obj/dock-state-task2/review1-green-build.log`。

## 任务3验证

- Node13/13、原生TAEF11/11，无跳过，含真实子进程的Unicode大输入、独立stderr及反压超时检查。
- 发行目录核验固定Node、完整许可和脚本实际存在及哈希，并覆盖输出脚本篡改拒绝。
- 已修复UTF8替换、取消完成竞态、分发遗漏及安装计划类型化接口；cleanup保留登记的资源归属信息。独立复审Spec/Quality通过。
- 最终聚合证据：`obj/session-decoupling/1a54c09b5d8e4d319cb5749343d117eb`；发行回归：`obj/task3-round1-distribution.log`。
- 现有页面仍使用旧业务路径；新运行时尚未接入客户端、runner和控制器，不将基础模块通过表述为完整解耦完成。

## 任务4子任务

- 4A宿主公开管道/PID和类型化安装策略：Node15、TAEF12通过；修复URL有效性审查问题后复审通过。
- 4B1 Codex入口与能力探测：独立入口7项及协议/进程合计22项通过；实际本机0.157.1原生入口只读探测支持精确恢复。修复子命令帮助与shim错误归一问题后复审通过。
- 4B2原生目录：Node25及TAEF13通过，无跳过，含201条分页、同名跨项目、子代理、命名空间路径、junction和partial结果。游标结构与页范围问题已先红后绿修复，独立复审通过。
- 4B3A通用计划和资源manifest：资源15项及回归25项通过；元数据超限问题已先红后绿修复并复审通过。只清理核验后的清单文件，额外文件保留。
- 4B3B Codex启动参数、宿主钩子和driver注册：Node55通过，实际隔离probe/prepare/cleanup通过。真实跨层测试发现默认资源根定位错误，修复后加入无根路径注入的driver子进程用例，复审通过。
- 4C生产C++类型化运行时到driver及已安装原生Codex的契约测试：原失败用例复验1/1、无跳过，真实计划归属、清理和项目哨兵断言通过；审查通过。证据：`obj/task4-contract-taef-green`。
- 本阶段未启动交互模型，不宣称已实现任务8终端宿主/runner或已完成UI端到端验收。

## 任务5验证

- Claude入口与只读目录：57/57通过，无跳过；冲突身份整文件失效与错误数量上限经红绿修复后独立复审通过。
- 启动准备、私有插件/MCP、精确恢复、预分配原生ID、安装策略和driver注册：全部脚本与Claude转发测试74/74通过；独立审查通过。
- 真实本机2.1.283仅执行帮助探测和隔离prepare/read/cleanup，未安装、登录或调用模型。旧cli.js入口明确不支持；现行原生入口和官方npm原生shim已覆盖。
- 新架构仍未接入页面；当前进入任务6，不将脚本模块完成表述为UI解耦完成。

## 任务6子任务

- 6A OpenCode 1.17.11/1.19.5入口和SQLite只读目录：全部runtime78/78通过，无跳过；真实本机1.19.5只读probe成功。归档/子会话/项目过滤、分页、WAL最新提交和稳定revision均有合成库证据；不读取实际用户会话库。
- 审查发现目录游标重复JSON键问题，三个客户端等价解析已窄修，新增用例先红后绿，复审通过。
- SQLite允许现存SHM的正常读取同步标记；主数据库和WAL无业务写入，缺失所需SHM时明确报告不可读。同步单步与链接检查仍有已记录限制。
- 6B启动准备、JSONC配置合并、精确恢复和环境删除契约：runtime及plugin/opening103/103通过，实际1.19.5隔离准备/清理通过，独立审查通过。
- 6C来源版本与正式标题/busy/idle回调完成；修复子会话抢绑定和宿主确认前保存JS状态，新增行为测试先红后绿，独立复审通过。Node109/109；原生精确12项通过，无跳过。
- 当前来源版本与历史会话创建版本分开核验，支持升级后恢复旧会话；回调仍待任务10接controller，环境删除待runner消费，不宣称已整合到新UI。

## 任务7与8子任务

- dsh完整入口/目录/准备/原生个人配置合并：串行106测试与实际隔离prepare/read/cleanup通过，7A/7B独立审查通过；固定launcher指定的数据根不存在时明确报告，不创建原生历史目录。
- 8A统一runner、只读inspect、计划原子消费和受控资源清理：全runtime及旧adapter163/163通过。补充畸形JSON挂起回归先红后绿，复审通过；输入透传、环境删除、退出码、重复消费和迟到claim均有实际子进程或受控竞态证据。
- Windows信号、真实TTY/ConPTY、原生进程树关闭尚待8C；8B C++宿主核心正在实施，页面仍未切换新业务路径。

## 任务8完整验证

- runner与类型化计划消费、宿主核心、实际Page后端、精确窗格操作、跨窗口迁移及原生焦点事实均完成并通过分步审查。
- 真实Win32 ConPTY两项、Control/Page/Confirm/Quick四项UI矩阵和独立STA迁移验证通过；关闭时自有进程树退出，源保留引用最后释放正常。同content/connection/root、后台输出、描述所有权、只关闭目标窗格及快速退出均有实际证据。
- 真实测试复现并修复确认恢复后访问detached ID/只读副作用、owner窗口召回遗漏、跨STA dispatcher归属和已关闭core最终释放断言；fixture错误不计为产品失败或验收通过。
- 独立审查重跑ConPTY2、CrossThread、Page、Confirm及原生六类80/80，并核验八份组件哈希一致。报告见本计划执行记录task-8c3-report.md，完整日志在obj/task8c3-*。
- 任务11才将已有后端注册到新协调器并切换导航入口；当前侧栏业务仍未完成解耦，进入任务9，不将任务8完成等同整个需求完成。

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

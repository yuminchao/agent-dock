# 会话树切换崩溃排查与修复

## 用户现象

点击或切换会话时应用退出。2026-11-14 23:21:47 的 Windows Application Error 事件指向 `agent-area-20261114-231716/WindowsTerminal.exe`，故障模块为 `Microsoft.UI.Xaml.dll`，异常 `0xc0000005`，偏移 `0x14239`。22:57、22:59、23:00 的旧版记录也有相同异常和偏移，因此不是新增 Agent 删除操作单独引入的问题。

## 转储证据

解析本机 `WindowsTerminal.exe.27640.dmp`，并加载对应应用 PDB 与微软符号服务器提供的 WinUI PDB。关键调用链：

```text
TerminalPage::_DockNewAgentSession
TerminalPage::_RefreshDock
TerminalPage::_DockSyncSelectedTab
TreeView::put_SelectedNode
SelectedTreeNodeVector::Clear
SelectedTreeNodeVector::RemoveAt
ViewModel::UpdateNodeSelection
event_base::remove
tracker_ref::set  ← Microsoft.UI.Xaml.dll + 0x14239
```

地址扫描的分析记录为 `obj/crash-stack-27640.log`；完整转储包含用户运行时数据，不纳入仓库。

## 根因与可复现信号

刷新侧栏时，应用先调用 `RootNodes().Clear()`，随后设置新的 `SelectedNode`。旧选择尚未解除，WinUI 后续清理旧节点选择事件时访问无效的跟踪引用。

新增独立的桌面 XAML 回归宿主，使用当前运行目录的真实 WinUI DLL、已加载的 TreeView 和消息循环，不创建终端、不读取项目登记。原始顺序在数次刷新内产生 `0xc0000005`，Windows 事件确认故障仍是 `Microsoft.UI.Xaml.dll + 0x14239`，与用户故障一致。仅修改为先清选择再清根节点后，连续 500 次通过。

## 修复

- `DockTreeView.h` 集中处理树重建：先清空 `SelectedNodes`，再清空 `RootNodes`。
- 所有侧栏程序选中入口复用同一函数；目标已经选中时不重复执行 WinUI 的清理和重新注册。
- 保留原有会话与终端身份、项目归属、后台运行及延迟启动行为。

## 验证与复现

```powershell
# 正常回归：验证清空、选择、重复选择、取消选择及重新选择，连续 500 次。
pwsh -NoProfile -File tools/agent-dock/Test-TreeSelection.ps1 -RuntimeDirectory 'E:\java\agent-dock-builds\agent-area-crashfix-20261114-234550'

# 仅用于验证原始崩溃信号；此模式预期访问冲突退出。
pwsh -NoProfile -File tools/agent-dock/Test-TreeSelection.ps1 -RuntimeDirectory 'E:\java\agent-dock-builds\agent-area-20261114-231716' -UnsafeOriginalOrder
```

原始顺序的失败记录：`obj/tree-regression-red.log`。修复后共享生产辅助函数的通过记录：`obj/tree-regression-green.log`。原生应用 DLL 构建记录：`obj/tree-crash-fix-build.log`。独立静态审查未发现本次修复的重要问题。

最终修复版运行目录的复测记录为 `obj/tree-regression-packaged.log`，退出码为零：控件尚未加载时的清空和取消选择通过，加载后连续 500 次重建、选择、重复选择和取消选择通过。

修复版完整运行目录：`E:\java\agent-dock-builds\agent-area-crashfix-20261114-234550`。DLL 和匹配 PDB 已更新，运行 DLL SHA256 为 `9844E91A252F8561702AFA8E7BA7979BE447D7F6A009A3EA4DB7FED9D086886B`。未终止用户已有程序，也未覆盖正在使用的运行目录。

此验证覆盖真实控件中与用户相同的崩溃路径；未宣称已经人工操作完整应用中的全部 CLI 会话流程。

## 参考

微软上游有相同选择清理调用链的历史报告：[microsoft-ui-xaml #3495](https://github.com/microsoft/microsoft-ui-xaml/issues/3495)。本次结论以本机转储和可复现的同偏移访问冲突为依据，未仅凭上游报告判断。

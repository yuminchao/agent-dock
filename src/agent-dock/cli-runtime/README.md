# CLI 运行时

发行目标为 Windows x64，固定 Node.js 24.10.0；应用不得通过 PATH 选择 Node。运行时放在发行根目录 `runtime/node/node.exe`，完整许可和来源清单位于相同目录。协议只通过 stdin/stdout 传递 JSON，stderr 独立用于诊断，不允许把诊断拼入响应。

首次离线构建前，显式准备本地已下载的官方文件。示例中的路径须替换为实际文件：

```powershell
$env:AGENT_DOCK_NODE_SOURCE = 'E:/node-v24.10.0/node.exe'
pwsh -NoProfile -File tools/agent-dock/Prepare-CliRuntime.ps1 `
  -OutputDirectory obj/cli-runtime-cache-layout `
  -NodeExecutable $env:AGENT_DOCK_NODE_SOURCE `
  -LicensePath obj/node-v24.10.0-LICENSE
```

构建脚本接受同一个环境变量，也可预先把核验后的文件缓存到忽略的 `obj/cli-runtime-cache/node.exe`。准备脚本不下载、不全局安装，不执行待核验文件；实际字节与 `tools/agent-dock/CliRuntime.lock.json` 不符时立即失败。完整许可由锁定哈希单独核验，不能用短许可证说明代替。

```powershell
pwsh -NoProfile -File tools/agent-dock/Prepare-CliRuntime.ps1 -OutputDirectory obj/task3-runtime -VerifyOnly
pwsh -NoProfile -File tools/agent-dock/Test-SessionDecoupling.ps1 -Stage Runtime -RuntimeDirectory obj/task3-runtime
```

请求包含版本、请求 ID、操作、客户端和工作区范围。新建与恢复采用不同 schema；恢复原生身份字段为 `session.nativeSessionId`，实例字段为 `instance:{id,generation}`。成功负载位于 `result`，失败位于 `error`，响应回显范围及实例以便关联校验。客户端适配器尚未接入时 driver 返回明确的 `UnsupportedClient`，不会猜测命令或执行安装。

`cleanup-plan` 必须携带 `launchPlanId`、绝对 `privateResourceDirectory`、完整 `instance` 和原始 `session`，并保留原 `client`、`scope`。C++ 只能从已登记 prepare 请求复制这些字段；响应不能指定清理路径，未知或已经丢弃的 ID 不触发进程。脚本层结构校验不能替代所有权校验：任务8及客户端资源实现必须核验该目录的 manifest 所有者身份、实例代次和受控相对文件列表后才可删除，不能仅凭目录存在或不透明计划 ID 删除文件。

后续原生消费者调用 `DockCliRuntime::Probe`、`ListSessions`、`Prepare`、`InstallationPlan`、`DiscardPlan`。所有查询使用头文件中的类型化 DTO；后台与结果调度器由应用串行队列提供，UI 不参与 JSON 构造或解析。

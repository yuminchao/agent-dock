# 受限共享记忆 stdio MCP 桥

启动：`agent-dock-mcp.exe --pipe NAME --host-pid PID`。NAME、PID 是公开定位信息，均不是授权凭据；不读取用户 CLI 配置、模型凭据或环境密钥，不传管理 bootstrap。宿主进程对象在启动时固定；客户端连接后核验真实服务 PID、同用户 SID 和创建时间。最终身份由 C++ 会话管道对真实 ConPTY 根进程后代的验证决定，固定 Agent/workspace/channel，桥不能绑定身份。

Windows 的 NAME 支持原短名称，以及启动器传入的规范本机路径 `\\.\pipe\NAME`。仅精确剥离一次该前缀，余下名称仍须为 1–200 个 ASCII 字母、数字、连字符或下划线。远程 UNC、localhost 别名、其他设备前缀、嵌套路径及路径穿越均拒绝；管道路径本身不授予权限，宿主句柄、SID、服务 PID 和进程创建时间验证不变。

## MCP 契约

只支持 JSON-RPC 2.0 JSONL。明确支持 `2024-11-05`、`2025-03-26`、`2025-06-18`；未知请求版本回传最新已支持版本 `2025-06-18`，客户端自行决定是否断开。initialize 返回 tools capability，客户端发送 `notifications/initialized` 后才可调用工具；支持 ping。通知和未知通知无响应，通知形式的 tools/call 不执行写操作。EOF 退出，stdout 仅协议 JSON；stderr 仅固定诊断，不输出请求、正文、路径或异常。

| 工具 | 必需参数 |
|---|---|
| memory_list | 无 |
| memory_read | scope、name |
| memory_write | scope、name、expected、content |
| memory_delete | scope、name、expected |

scope 仅 personal/project；name 为相对 `.md` 路径；expected 是 u64 整数；content 为字符串。不接受其他字段，尤其 workspace_id/actor/session/context/source。不暴露 export、versions、restore、set_enabled 或管理信封。底层可由可信启动钩子调用 memory.opening，但它不出现在模型工具列表。

`tools/call.params` 顶层仅允许 `name`、`arguments` 和可选 `_meta`。`_meta` 必须是对象，允许客户端扩展字段（如 Codex 的 callId、turn metadata 和 progressToken），随后整体丢弃，不进入后端请求；其中的 actor、workspace、session、source 或 sandbox 声明不能证明身份、权限或用户授权。工具 `arguments` 仍严格限制为上表字段，额外身份字段或内嵌 `_meta` 均拒绝。缺省元数据兼容原调用，null/数组/字符串等非对象返回 InvalidParams，原帧大小、递归和重复字段限制继续生效。依据 [MCP 2025-06-18 通用字段](https://modelcontextprotocol.io/specification/2025-06-18/basic#meta) 与 [官方 Request schema](https://github.com/modelcontextprotocol/modelcontextprotocol/blob/main/schema/2025-06-18/schema.ts)。

参数错误返回 JSON-RPC InvalidParams；业务失败返回文本 content 和 isError:true，保留后端固定业务错误（含 Disabled/OverBudget 详细信息）。关闭时工具仍可列举，调用由服务返回 Disabled，不产生正文。路径权限、人工文档保护、预算及 CAS 均由真正后端决定，桥不伪造来源作者。

后端帧合法但 MCP 二次转义后的响应超过 1 MiB 时，返回同一请求 ID 的固定 isError 工具结果，继续处理会话。`BackendRejectedResponseTooLarge` 表示后端已经明确拒绝操作，详细错误或草稿因输出限制而省略；`BackendCompletedResponseTooLarge` 表示后端已经完成操作但结果无法交付，写操作可能已经提交，不能自动重试。两者均不返回截断正文或截断 draft。序列化使用固定容量 writer，检测转义后的长度，而不是先分配完整膨胀输出。

## 会话管道

每次工具调用建立一次本地连接，使用 UTF-8 JSONL：

```json
{"id":1,"method":"memory","request":{"id":1,"method":"memory.list","params":{}}}
```

响应直接是 memory-v1 内层响应，必须有相同整数 ID 且仅 result/error 之一。重复字段（包括内层）和非 UTF-8 拒绝。每帧最多 1 MiB，读写共享十秒截止时间；超时取消重叠 I/O，取消一秒未完成则结束桥进程以保护缓冲生命周期。断连及宿主退出返回固定 Unavailable。没有 TCP、无限重连或自动重试；写超时可能已生效，调用者不得视为确定未写入，需重新读取版本再决定后续操作。单线程顺序调用，没有无界队列。

## 验证范围

tool_contract 包含真实桥子进程、合成 stdio、参数越权、重复字段、非 UTF-8、超限及 Disabled fixture。Windows 单元测试使用真实 Win32 命名管道检查 ID 错配、错误服务 PID 和十秒超时；fixture 只验证桥的传输契约，不能证明真实 C++ broker/持久化后端已经完成端到端集成。

官方主规范：[生命周期](https://modelcontextprotocol.io/specification/2025-06-18/basic/lifecycle)、[工具](https://modelcontextprotocol.io/specification/2025-06-18/server/tools)。兼容版本仅实现这些版本共有的 JSON-RPC、stdio 和文本工具子集。

后端结果再次编码为 MCP 文本导致超限时，普通大小的请求 ID 会收到同 ID 的固定工具错误，区分后端已拒绝与已完成，并继续会话；已完成的写操作不得自动重试。若请求 ID 本身接近帧上限，使固定错误也无法在 1 MiB 内编码，桥会安全关闭而不输出半帧，不能承诺此极端情况继续 ping。

# OpenCode 1.17.11 正式结构化采集

仅针对官方 `anomalyco/opencode` 的 `v1.17.11`，不使用 ANSI 文本推断。`plugin.mjs` 通过正式 `plugin: ["file:///…/plugin.mjs"]` 会话配置注册 `event` / `dispose`。依赖同目录 `capture-core.mjs`。`prepare-config.mjs <managed-json-file>` 在子进程内合并原 `OPENCODE_CONFIG_CONTENT` 的插件和 MCP，保留其余字段与原 `OPENCODE_CONFIG` 路径；通过随资源分发的官方同版本依赖 jsonc-parser 3.3.1 解析 JSONC，支持注释及尾逗号；无效配置明确失败且不打印内容。

只选择绑定目录当前新建的 `session.created`，或宿主明确设置的 `AGENT_DOCK_NATIVE_SESSION_ID` 恢复目标。只接入之后收到的事件；通过官方 SDK `session.message` 获取该事件明确关联的单消息，保留 info/parts 和原生事件 ID。不会枚举全局历史或读取数据库。恢复时不自动导入之前的消息。

恢复目标通过官方 `session.get` 读取唯一会话元数据，发送 `request: opening / session.bound`；宿主必须已预绑定同一恢复 ID，不能靠插件环境扩大授权。新建继续使用正式 `session.created`。固定版本 SDK 的消息事件为 `message.updated`（并无 `message.created`）。

模型请求通过固定提交 `67aec2212010d67775c35e696d8b8b54902eb338` 的正式 `experimental.chat.system.transform` 注入开场。该 hook 等待已有事件链绑定，并要求官方输入 sessionID 与绑定一致；每次通过 `session.get` 核对精确 ID、目录与版本，再向宿主只读请求当前 opening。只追加两摘要及 scope/name/description 白名单索引，不读取主题正文、不构造用户消息、不缓存上轮摘要；关闭、错误或 metadata 不匹配均不追加。关掉记忆不会撤回已经进入模型上下文的旧内容。源码依据：[hook 接口](https://github.com/anomalyco/opencode/blob/67aec2212010d67775c35e696d8b8b54902eb338/packages/plugin/src/index.ts#L282)、[模型请求中的等待与 system 映射](https://github.com/anomalyco/opencode/blob/67aec2212010d67775c35e696d8b8b54902eb338/packages/opencode/src/session/llm/request.ts#L62)。Node 契约通过不等于真实 CLI 联合验收已通过。

宿主设置 `AGENT_DOCK_EVENT_PIPE`，插件向专用管道发送 UTF-8 JSON 行。frame 严格为 protocol/event_id/event，protocol 为 `agent-dock-opencode-plugin-v1`，event 为 source_version/native_event/message（opening 无 message）。最大正文 1MiB、发送及 SDK 请求超时 2 秒、最多 64 待处理事件、排队寿命 4 秒、退出排空总限时 3 秒；失败不终止 CLI，不记录正文或凭证。`dispose` 在总期限内排空已接入任务，超时取消 SDK/发送并报告未发送计数（无正文）。超限或不可用时可能丢失事件，不能声称可靠重放或断线补全。

ScopeID/Actor 由内核 PID 认证后的 broker 绑定；插件不提供授权。revision 为宿主接收顺序，原生并无消息 revision。用户引用/粘贴分类未知，`quoted_or_pasted=true` 保守保留，History 完整保留块不代表可将正文用作 User 记忆事实。

发送必须读取宿主 `capture_outcome` 明确收据：`Accepted` 才成功，`Retry` 在有限预算内重发原始 Buffer（保持 event_id 与 SDK 快照不变），`Revoked`、`Rejected`、未知收据或 socket 失败均报告未发送。宿主保存原双票据分别重试两服务；本插件不通过重新读取 SDK 或重新 capture 绕过删除、关闭或开关边界。

真实本地 mock 验证与原始证据见 `.superpowers/sdd/2026-11-07-agent-dock-workbench/opencode-source-report.md`；此目录的脚本测试不等于整合后的 Page/ConPTY 产品交互验收。

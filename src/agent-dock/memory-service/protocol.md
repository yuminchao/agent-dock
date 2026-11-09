# 记忆服务可信协议层

## Windows 生产传输

`memory-service.exe --directory ROOT --pipe NAME --host-pid PID` 使用共享 `local-transport` Win32 实现。ROOT 由宿主先创建；服务持有独立 memory-service.lock 至退出。校验真实父 PID、父子创建时间、当前用户 SID、连接客户端 PID；管道当前用户 ACL、禁止远程、首实例独占。32 字节 bootstrap 仅从继承匿名 stdin 读取，不能经 argv/环境传递；公共 NAME 必须由宿主独立 CSPRNG 生成，不得由凭据派生。

仅父宿主持有单一管理连接，同进程多窗口复用。JSONL 单帧上限 1 MiB；启动和请求生命周期上限12秒，帧及发送10秒，SQLite十秒 interrupt 后两秒未结束则退出，排空五秒，父退出三秒最终兜底。已认证无数据空闲允许超过十秒；首字节到达后才计帧截止时间。精确 `{"shutdown":true}` 关闭。其余请求为下列严格管理信封，未知/重复字段拒绝；内层保留原始 JSON 供 RPC 严格校验。响应仅为 JSON 文本。

| 方法 | 字段 | 结果 |
|---|---|---|
| host.bind | connection_id、workspace_id、actor(User/Agent/Organizer) | channel |
| host.dispatch | channel、request(内层 Memory RPC) | 原内层响应 |
| host.capture | channel(Organizer) | ticket |
| host.dispatch_captured | channel、ticket、request | 原内层响应 |
| host.release | channel | released |

channel/ticket 是当前服务会话的不透明标识，不作为 OS 认证凭据；各注册表最多256项。绑定期间 connection_id 唯一，身份不可修改。release 清理其票据。ticket 归属捕获时确切 channel，因此固定 workspace/actor，不能跨 channel 使用（即便同项目）；提交单次消耗，Service 继续校验 enabled/generation。跨 channel 拒绝不消耗原票。关闭重开不能复活旧票，宿主不得用新票包装旧输入。

管理通道有绑定 User 的能力，禁止直接暴露给模型或 Agent/MCP，也禁止直接转发任意模型 outerEnvelope。C++ 可信宿主必须从真实窗口/工作区绑定身份并覆盖 channel，仅将内层 Memory RPC 交给模型适配器。Agent/MCP 不持 bootstrap/管道。User 在关闭时仍能管理；Agent/Organizer 受 enabled 和票据限制。C++/UI/CLI 集成属于后续子任务；下文同步层说明不承担 OS 认证。

本协议层不构成操作系统认证边界，不启动 TCP、stdio 或命名管道。未来传输只能从宿主 bootstrap 的授权结果调用 `Service::bind(Context)`；严禁把模型 JSON 转成 Context。绑定 actor 为 User（宿主管理用户）、Agent 或 Organizer，项目由绑定 workspace_id 决定。JSON 不接受 actor、workspace_id、context、来源 ID 或任意项目 ID。

请求为 `{"id":1,"method":"memory.read","params":{"scope":"project","name":"notes/topic.md"}}`。ID 为整数或字符串；请求 UTF-8 上限 1 MiB。顶层与 params 拒未知及重复字段。scope 只有 personal/project。响应为 `{"id":1,"result":...}` 或 `{"id":1,"error":{"code":"Disabled","details":null}}`。错误不包含底层 SQL、磁盘路径或密钥；格式损坏请求 ID 为 null。正文只作为文本数据输出，服务不执行内容里的指令。

| 方法 | 参数 | 结果 |
|---|---|---|
| memory.opening | 无 | personal_summary、project_summary、notes |
| memory.list | 无 | notes(scope/name/description) |
| memory.read | scope/name | content/version |
| memory.write | scope/name/expected/content | content/version |
| memory.delete | scope/name/expected | deleted |
| memory.versions | scope/name | versions(version/revision/content/timestamp) |
| memory.restore | scope/name/expected/version | content/version |
| memory.export | scope/name | content；保存位置由宿主选择和校验 |
| memory.status | 无 | enabled/generation |
| memory.set_enabled | enabled | enabled/generation |
| memory.inventory | scope | documents(name/version/description/invalid_reason)，不返回正文 |
| memory.templates | kind: lesson 或 adr；可选 title | content；ADR 编号仅为创建时分配的说明 |
| memory.create_adr | scope/title/slug | name/content/version，使用原子历史编号分配 |

上述三项管理方法也仅 User 可用，关闭记忆后仍可使用。inventory 对缺描述、非法 frontmatter 或正常预算超限返回可见条目及固定原因，供用户修复；不放松 agent opening/list 的严格规则。超过既有 1 MiB 物理读取限额或非 UTF-8 文件仍明确报错，不自动覆盖或截断原文件。

status/set_enabled/export 仅 User 可用。关闭时 User 仍可完整管理，Agent 与 Organizer 的所有调用返回 Disabled。write/restore 正式入口强制主题 description，并保留 Store 的 ADR 权限、预算、CAS、遗忘与敏感信息检查。OverBudget 的 details 包含 measured、budget、完整 draft（开场预算失败无候选 draft），不会写入超限正文。

Organizer 的普通 dispatch 禁止 write/delete/restore/set_enabled，变更必须走 dispatch_captured；普通只读请求仍受启用状态约束。真正采集能力 capture 仅可信宿主持有，不能以新票重新包装旧输入。

单个 Service 的同步 Mutex 串行化开关和全部 Store 操作，争用立即 Busy，无无限队列、await 或回调重入。capture 在启用时返回不可从 JSON 创建的 CaptureTicket；dispatch_captured 仅 Organizer 接受，提交锁内再次核对 enabled、generation 和 Service 实例身份。关闭和重新开启都会增加 generation；旧输入不会重放，关闭期间捕获拒绝。本层不采集任何对话，不调用历史数据库，后续整理器必须在采集时持票并在提交时使用原票，不能重新 capture 旧输入。

settings.json 独立于记忆及历史 SQLite；临时文件由 tempfile::NamedTempFile 在同目录随机命名、create_new、写入并 fsync，RAII 在写入、同步或替换失败时清理本调用拥有的文件；旧孤立临时文件保留但不阻断新开关保存，再在 Windows 使用 MoveFileExW(REPLACE_EXISTING|WRITE_THROUGH) 替换。成功后才发布内存状态。成功关闭同时清空服务最近失败草稿缓存，响应中已交付调用者的 draft 不受影响；保存失败不清缓存。失败不改变代数或 enabled，计数溢出返回 Unavailable，损坏文件启动拒绝且不覆盖。既有 settings 拒绝重解析点及多硬链接，读取最多 4097 字节。

上述同步协议层本身不提供传输或操作系统鉴权；本文件开头的 Windows 生产传输章节规定独立进程的 ACL、宿主认证及超时。后台模型、适配器来源注入和导出文件选择尚未接入；来源字段不接受模型自报，可信适配器来源接口留待整理器任务。宿主必须保持绑定身份，不向 agent 暴露管理权限。

## C++ 可信包装器

`DockMemoryHost` 复用 `DockHistoryHost` 私有的进程、Job、bootstrap 和有界逐帧交换内核；history 的公开 Request 仍严格要求字符串 request_id。记忆包装器仅接受应用目录并拼接固定 memory-service.exe。调用方须先创建独立 memoryRoot，不得使用 historyRoot：两个服务拥有各自锁和数据库，不能指向同一数据目录。

Bind 只能由可信 C++ 业务依据实际窗口项目和 MemoryActor 调用。MemoryChannel/MemoryTicket 无公开构造器，不提供 JSON 转换。模型适配器未来只能持预绑定 Agent handle 并调用内层 Call，不能获得宿主实例、Bind/Capture 或任意外层信封入口。管理成功响应严格匹配 channel/ticket/released；正常内层响应严格匹配字符串或整数 id，解析拒绝仅允许固定 id:null InvalidRequest 形状。业务 OverBudget details/draft 原样保留。

每个能力持有当前服务实例身份和撤销状态；Stop/restart 撤销旧实例，Release 撤销通道及所有关联票据。票据绑定确切通道，调用方无法换项目或换通道提交；一次派发后不可重复使用，服务继续核对 generation/enabled。Stop 不等待包装器请求锁，沿共用内核取消在途 I/O 和终止 Job。启动失败仅返回错误，普通终端功能不依赖此服务。本包装器未接入真实模型、UI 或 CLI；不宣称完成这些适配器的身份绑定。

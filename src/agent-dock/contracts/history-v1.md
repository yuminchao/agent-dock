# 历史存储协议 v1

本协议规定本地存储库、纯 codec 与可信宿主分派；Windows 生产 IPC 见文末；原生启动集成、UI 和 CLI 采集留给后续任务。

## 纯库协议 codec（独立子交付）

`protocol` 模块只解码和校验，不分派、不访问数据库、不创建监听。调用者必须是已经授权的管理宿主；生产 IPC 必须先实现当前用户 ACL、宿主 bootstrap 和 workspace 授权，再调用此模块。JSON 中的 actor、权限声明不作为授权依据；本模块不是 agent 工具入口。后续生产 IPC 还负责并发工作线程和读查询十秒中断。

请求为逐行 UTF-8 JSON：`{"request_id":"r1","method":"status","params":{}}`。request_id 必须为非空字符串；method 区分大小写。顶层只允许这三个字段，params 必须为对应对象，拒绝未知字段；ingest.event 的未知字段也拒绝，content_blocks 自身仍允许任意 JSON。所有必填字段必须存在且类型正确；可选搜索字段缺失或 null 均表示不筛选。身份有效性、revision/operation、录制状态和存储语义由后续分派及现有 Service/History 校验；通过 codec 不代表操作可执行或已保存。

| method | params（未注明可选的均必填） |
| --- | --- |
| register | workspace_id、workspace_name、client_id、agent_kind、session_id、session_name、native_session_id：字符串；可选 client_version（缺省空字符串） |
| ingest | event：完整 HistoryEvent 对象，字段类型与公开 Rust 模型一致 |
| messages / delete_session | session_id：字符串 |
| search | query：最多256 Unicode字符；offset：u32；limit：1—100；可选 workspace_id/client_id/session_id/role：字符串；可选 from_ms/to_ms：i64，前者不能大于后者 |
| context | message_row_id：正 i64；before/after：0—50 的 u32 |
| status | 空对象 |
| set_recording | enabled：布尔值 |
| list_sessions | 可选 workspace_id/client_id：字符串或 null；offset：u32，缺省0；limit：1—100，缺省20；兼容空对象 |

`decode_request(&[u8]) -> Result<Request, ErrorResponse>` 校验直接调用的字节上限。`read_request_line(&mut impl BufRead)` 返回 `io::Result<Option<Result<Vec<u8>, ErrorResponse>>>`：无剩余数据为 None；行读取成功后仍需调用 decode_request；空行交由解码器拒绝。每行 JSON 最多 1 MiB（1,048,576 UTF-8 字节），LF 或 CRLF 不计入，EOF 前无换行的最后一行也接受。超限行排空到下一 LF 或 EOF，只保留至多上限加1字节的内容，随后返回 InvalidParams；不会把超限行尾部当作新请求。调用方负责 reader 内部缓冲及读取超时；排空本身同步，不能声称具备时间上限。io::Error 后边界可能丢失，应关闭流，不尝试盲目恢复。

成功响应模型 `SuccessResponse<T>` 仅含 request_id/result，由后续分派取得真实结果后构造；错误响应 `ErrorResponse` 仅含 request_id/error{code,message}。错误码集合为 InvalidParams、Disabled、Stale、Busy、Unavailable、Cancelled、Timeout、Unsupported。codec 只生成固定中文信息的 InvalidParams，不回显正文或底层错误。JSON 可解析且 request_id 为字符串时，参数/方法错误带回该 ID；无效 JSON、无字符串 ID 或超限行返回 null。每次解析独立，不保留上次请求 ID。响应序列化后由后续传输添加 LF，当前没有发送 API。

## 可信宿主 Dispatcher

`Dispatcher::open(directory, timeout)` 打开同目录 history.db 与独立设置，内部独占一个 Arc<Service>、一个 WriteQueue 和管理连接；同一目录不得建立第二个协调实例。`dispatch_bytes` 解码并执行真实操作，返回 JSON Value，由传输序列化并追加 LF。本层不是鉴权边界，不接受 actor 权限声明；调用者必须是可信宿主，未来传输负责当前用户 ACL、宿主 bootstrap、workspace 绑定与授权，不得向 agent 暴露管理入口。Windows 生产监听器已在独立可执行程序实现，见文末。

成功 result：register 为 `{registered:true}`；ingest 为 `{outcome:"Saved"}` 或 `{outcome:"Duplicate"}`；messages/context 为 `{messages:[Message...]}`；search 为 `{hits:[SearchHit...]}`；delete_session 为 `{deleted:true}`；status/set_recording 为 `{enabled:bool,generation:u64}`。Message 与 SearchHit 字段对应公开 Rust 模型。Saved 仅在真实收据确认 Applied 后返回。旧代数/墓碑映射 Stale，禁用映射 Disabled，版本缺口或身份冲突映射 InvalidParams；Busy、Cancelled、Unavailable 分别保留，固定中文错误不泄露正文、路径或 SQL。

ingest 使用唯一队列的 try_submit 和真实收据 wait_timeout；Timeout 表示结果未知（可能已经保存），可以同 event 幂等重试。等待上限由宿主配置，不包含同步解码、捕获或管理操作耗时，不能宣称所有调用均有端到端时间上限。关闭录制只阻止采集，已有记录仍可查询和删除；重新开启不补采。delete_session 通过 Service 同锁删除并推进代数。宿主可以使用 Dispatcher::interrupt_handle 从其他线程取消管理连接当前查询；传输层仍须实现请求生命周期和十秒读查询中断。

## 分层会话浏览

`list_sessions` 执行真实 SQLite 快照查询，result 为 `{sessions:[SessionSummary...]}`。SessionSummary 字段为 id（会话ID）、workspace_id、workspace_name（登记名称快照）、client_id、agent_kind、session_name、native_session_id（字符串或 null）、message_count（有效消息数）、last_message_at（最近有效消息时间毫秒，空会话为 null）。不返回正文或文件路径。仅列有效项目、客户端与会话；空会话及删除历史后的会话仍保留登记快照，数量为0。按 last_message_at DESC、id DESC 排序，null 排最后，offset/limit 在聚合后分页；不足 limit 表示该快照已无下一页。多页间存在并发写入时不承诺同一长期快照。累计序列化预算复用 bounded_rows，超限返回 ResultTooLarge；中断与 Busy 沿用已有查询语义。

本接口仅供可信宿主管理，不能向 agent 暴露跨项目读取权限。workspace_id=None 只允许原生宿主在用户明确选择“全部项目”时绑定；客户端筛选使用稳定 client_id，不以 agent_kind 替代登记身份。

## 捕获与删除

服务必须在排队时调用 capture_generation(session_id)，并且只通过 ingest_captured(event, expected_generation) 写入。代数在同一写事务内核验；旧代数或已清除的消息身份返回 Stale，不能当作已保存。同步 ingest 仅兼容现有调用与测试，不可作为后续服务入口。删除事务物理移除消息和关联事件，推进会话 capture_generation，保留无正文墓碑；同一消息在新代数重放仍被拒绝，新消息正常记录。后续服务另须取消排队及在途捕获，不补导源文件。

## 搜索与上下文

SearchRequest 指定项目、客户端、会话、角色、时间闭区间、查询、offset 和 limit；limit 为 1—100，查询最多256字符，空查询列出过滤消息。workspace_id=None 仅供本地用户明确选择所有项目，不能赋予 agent 跨项目权限。文本和 content_blocks JSON 文本均支持字面子串搜索；百分号、下划线和反斜杠不充当通配符。每页在快照事务中按 occurred_at_ms DESC,id DESC 排序。

SearchHit 返回稳定 message_row_id、项目／agent／会话名称快照、实际命中字段 snippet 和时间。snippet 必须作为纯文本展示，不能解释为 HTML。context 使用数据库行号定位，仅返回同来源会话、窗格、原生会话消息，前后各最多50条；目标已清除返回空。消息行号使用 AUTOINCREMENT，删除后不复用。并发写入间各页不是同一个长期快照。

interrupt_handle 可跨线程调用 interrupt；读取取消映射为 HistoryError::Cancelled，锁冲突映射 Busy。参数错误为 InvalidSearch。

## 数据迁移及边界

schema v3 兼容 v1/v2，保留消息行号、ctime/mtime、事件、索引及外键。新增 tombstone 公共字段均为非空 INTEGER，isvalid 默认1且限0/1，ctime/mtime 默认0但实际插入显式UTC毫秒；更新只推进mtime。capture_generation 为非负 INTEGER 默认0。SQLite sqlite_sequence 是系统表。

清除状态可由 capture_generation>0 表达。删除历史不删除长期记忆，不调用记忆接口；后续界面必须说明长期记忆独立。未承诺取证级擦除文件或备份。存储调用为同步，后续界面须放入工作线程；本任务不声称 UI 非阻塞已验收。

## Windows 生产宿主传输

`history-service.exe --directory DIR --pipe NAME --host-pid PID` 是真实生产服务入口；参数顺序固定，目录须已存在。NAME 仅允许 1—128 字节 ASCII 字母、数字和连字符，服务仅创建 `\\.\pipe\NAME`，不接受路径、远程主机或 TCP。`--help` 不打开数据。失败仅打印固定中文诊断，不打印路径、正文、SQL、令牌或底层异常。

启动方必须是可信原生宿主进程，服务以 Toolhelp 查询实际父 PID，与参数核对，并打开父进程句柄比较主令牌用户 SID。安全边界不是单纯同用户 ACL：管道以显式当前 SID/SYSTEM DACL、FIRST_PIPE_INSTANCE、REJECT_REMOTE_CLIENTS 创建；连接后以 GetNamedPipeClientProcessId 强制等于启动宿主 PID。因此 agent/MCP 即使同一用户且拿到管道名，也不能成为管理客户端。恶意同用户程序对宿主进程本身的注入、调试或句柄窃取不在该边界内。

原生启动约定：宿主用 BCryptGenRandom(BCRYPT_USE_SYSTEM_PREFERRED_RNG) 生成全新 32 字节一次性随机值；CreatePipe 创建匿名管道，读端可继承、写端清除 HANDLE_FLAG_INHERIT。通过 STARTUPINFOEX/PROC_THREAD_ATTRIBUTE_HANDLE_LIST 仅白名单继承匿名读端及必要标准流，STARTF_USESTDHANDLES 的 hStdInput 设为读端，CreateProcessW 开启 bInheritHandles。不要继承宿主其他句柄，不要把凭据正文放进 argv、环境或日志。宿主关闭自己持有的读端，将恰好32字节写入写端后关闭。服务十秒内通过 PeekNamedPipe 判断可读字节后读取匿名管道，父进程退出立即终止；不读取任何用户 token/auth profile 文件。测试 launcher 使用 Rust Command 的标准输入继承真实匿名管道路径，并实际调用 BCryptGenRandom。

宿主从自己的 PID 连接命名管道，第一行必须为严格对象 `{"bootstrap":"64位小写十六进制凭据"}`，无额外字段；服务只接受一次并回复 `{"authenticated":true}`。其后连接具有固定可信宿主管理能力，不能通过 JSON actor 字段切换身份。宿主必须在转发前最终覆盖事件 workspace/client/session 绑定，并对 UI 的跨项目搜索意图授权；禁止把管理凭据或连接转交给 agent/MCP。当前只服务启动宿主同进程的多窗口，不支持未授权的其他应用进程共享。断开、鉴权失败或超时即退出，不重连，不重新使用 bootstrap。若宿主需要重启服务，必须生成新凭据。

单实例：服务在读取设置和打开数据库之前以 CreateFileW(OPEN_ALWAYS, share=0) 独占同目录 history-service.lock，整个服务生命周期保持句柄，退出自动释放；不截断锁文件。另一个生产实例即使使用不同管道名也失败。同名管道碰撞也失败，不接管已有端点。纯 Rust History/Dispatcher 仍是内部库接口，不应从另一个生产入口绕过该锁。

每连接顺序处理一个请求；仅一个服务连接和一个存储队列，不无限创建连接线程。命名管道 accept/read/write 使用 OVERLAPPED 事件，每25毫秒检查宿主生存与截止时间，超时 CancelIoEx 并等待该操作回收后关闭；不是用阻塞 ReadFile 模拟超时。accept、bootstrap、首字节到每完整帧、每响应发送各最多十秒；认证后尚无下一帧首字节时允许持久空闲，无需心跳，仅每25毫秒检测宿主生存；慢速逐字节发送不能重置帧截止时间。服务要求 LF/CRLF，不接受 EOF 结束的未完整帧（纯 codec 的 EOF 接受行为不适用于生产传输）。JSON 正文最多1MiB；超限即关闭连接，不无限排空无LF输入。畸形但完整的普通请求返回固定 InvalidParams，可继续后续请求。

管理请求执行期间独立十秒定时线程触发 SQLite interrupt；同步 SQLite busy 最多3秒，真实写入收据最多5秒。定时器完成后立即回收，最多一个计时线程；不是无限 thread-per-request。内部队列仍有256容量，但生产串行入口不会并发灌满它。有限 shutdown 使用鉴权后的精确帧 `{"shutdown":true}`，回复相同帧后排空队列退出；宿主断开、退出也关闭服务。未来原生启动方仍应放入 KILL_ON_JOB_CLOSE Job，作为宿主非正常退出的额外进程寿命保障。

响应 JSON 正文同样最多1MiB，序列化通过有限 Writer，超限返回固定 InvalidParams。SQLite 每行长度限制1MiB，查询逐条累计序列化预算超过1,048,000字节即失败，不先加载整会话。messages/context 超预算应改用 search 的 offset/limit 分页缩小范围；这里不声称无界会话可一次返回，也不悄悄截断数据。search 每页1—100条；查询分页不是长期一致快照。

本次仅交付传输与进程接口。原生 CreateProcess/Job 集成、宿主 workspace 绑定实现、UI/CLI 采集及全 Task3 验收仍须后续完成。

请求十秒执行超时会先触发 SQLite interrupt；若再两秒仍未返回，进程以固定诊断失败退出，避免同步文件系统异常造成无限等待。此时结果未知，宿主应以相同事件身份重试。正常 shutdown 和断连均走有界队列排空。

### 审查后补充：生命周期与查询超限

父进程句柄除 PID/SID 外必须通过 GetProcessTimes 创建时间检查：父创建时间不可晚于服务创建时间，防止打开句柄前 PID 被复用。独立生命周期监控覆盖初始化十二秒、请求十二秒；父进程消失后的最终退出上限三秒，所有退出路径在 Dispatcher/写队列析构前启动五秒排空最终期限，超限以失败进程退出（结果未知）。空闲已认证连接没有阶段期限，不因十秒无请求被杀死。最终 monitor 只在资源已析构完毕后停止。

查询累计预算与最终响应预算超限统一为新增错误码 `ResultTooLarge`、固定中文“响应超限，请分页或缩小查询范围”。保留1MiB预算，查询失败不删除已有历史。之前把该情况归为 InvalidParams 的说明由此替代。

匿名 stdin、恰好32字节后关闭是启动宿主契约；服务实际仅检验 PIPE 类型并读满前32字节，不验证匿名性或第33字节/EOF。测试公开管道名使用独立 CSPRNG 随机数，禁止从 bootstrap 推导名称。


## 会话客户端版本快照（schema v4）

`register` 与 `ensure_registered` 接受可选 `client_version`，最多 256 个 UTF-8 字节、禁止 NUL；非法输入返回 InvalidParams。旧宿主省略字段时视为空，不伪造 CLI 版本。Rust 旧 `History::register` 保持兼容，新 `register_with_version` 尾部参数接收版本。

`history_sessions.client_version` 为非空 TEXT，默认空，数据库 CHECK 同时约束文本类型、字节上限与 NUL。它表示宿主最近一次在该应用会话真实启动/恢复时探测并登记的 CLI 版本。同一个应用会话恢复到新版本会更新快照，空输入不会擦除已有值。宿主必须从真实 probe 结果取值，不能使用事件辅助程序常量或不可信正文提供版本。身份作用域和已有 native_session_id 必须验证通过才可更新；ensure_registered 保留用户友好名称。

`list_sessions` 的每个 SessionSummary 增加 `client_version` 字符串供界面展示。该字段不是每条消息产生时的版本溯源，旧消息没有逐条版本记录；不得把当前快照解释为全部旧消息的产生版本。

schema v4 在单一事务内从 v3 增加列与推进 user_version；兼容 v1/v2 原有迁移。已有会话默认空，保留消息主键、正文、事件 payload_hash、ctime/mtime、来源引用和捕获代数；升级不重算事件摘要。已有生命周期约束不变，新登记显式写入 UTC 毫秒，更新不改 ctime。未知未来版本及不符合版本字段约束的弱结构拒绝打开，迁移失败回滚。

## 请求级只读取消传输附录（2026-11-12）

仅在 bootstrap/SID/PID 认证成功后，History transport 显式支持以下信封；旧业务帧保持兼容，Memory/默认 Handler 不支持信封。不得把取消元数据放入业务 params。

```json
{"transport_version":1,"body":{"request_id":"q","method":"list_sessions","params":{}},"cancel_event":"Local\\AgentDockHistoryQueryCancel-<64个小写十六进制字符>"}
```

信封必须恰好含上述三个字段，版本必须为整数1，body必须为原业务对象。只允许 search、list_sessions、context；包括 status 在内的其余方法在执行前返回 InvalidParams。错误关联 body.request_id；错误消息不得包含事件名称。事件名称为精确前缀 `Local\AgentDockHistoryQueryCancel-` 加32字节密码学随机数的64位小写hex，不接受其它命名空间、路径、大小写变化或额外字符。非法信封/名称返回 InvalidParams；事件无法打开返回 Unavailable，均不执行 SQL。原帧和信封共用既有1MiB帧预算。

宿主为每个真正发送的只读请求创建独立 manual-reset event，采用当前SID与SYSTEM受限DACL；BCryptGenRandom产生32随机字节，ERROR_ALREADY_EXISTS时重新生成，绝不 ResetEvent 或复用旧事件。宿主保持句柄至完整相关响应排空；取消只 SetEvent，不关闭管道、不 CancelIoEx、不杀 Job、不停止共用服务。服务仅以 SYNCHRONIZE 权限 OpenEventW；事件名不写日志、命令行或配置。本方案沿用当前用户可信边界，不抵抗同用户恶意进程。

请求监控约每5ms检查事件，以 Active→CancelRequested/Completed 原子状态决定取消与完成的胜负。预取消直接返回 Cancelled；执行中只中断管理查询连接，SQLite progress handler 同时检查锁存以覆盖VM启动前窗口。成功、协议/SQL失败和取消均移除进度钩子；回收监控线程后才发送响应/接收下一请求。CancelRequested胜出时丢弃部分结果，Completed胜出后的旧事件无效。录制开关、独立写队列与捕获票据不由取消修改。

取消响应沿用业务错误格式和原request_id，error.code=Cancelled。原十秒执行期限、十二秒生命周期最终保障仍是故障处理，不能当正常取消；宿主只有排空并验证原ID的Cancelled响应或尚未发送的本地预取消，才可报告取消成功。

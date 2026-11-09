# 历史存储协议 v1

本协议规定本地存储库、纯 codec 与可信宿主分派；生产 IPC、UI 和 CLI 采集留给后续任务。

## 纯库协议 codec（独立子交付）

`protocol` 模块只解码和校验，不分派、不访问数据库、不创建监听。调用者必须是已经授权的管理宿主；生产 IPC 必须先实现当前用户 ACL、宿主 bootstrap 和 workspace 授权，再调用此模块。JSON 中的 actor、权限声明不作为授权依据；本模块不是 agent 工具入口。后续生产 IPC 还负责并发工作线程和读查询十秒中断。

请求为逐行 UTF-8 JSON：`{"request_id":"r1","method":"status","params":{}}`。request_id 必须为非空字符串；method 区分大小写。顶层只允许这三个字段，params 必须为对应对象，拒绝未知字段；ingest.event 的未知字段也拒绝，content_blocks 自身仍允许任意 JSON。所有必填字段必须存在且类型正确；可选搜索字段缺失或 null 均表示不筛选。身份有效性、revision/operation、录制状态和存储语义由后续分派及现有 Service/History 校验；通过 codec 不代表操作可执行或已保存。

| method | params（未注明可选的均必填） |
| --- | --- |
| register | workspace_id、workspace_name、client_id、agent_kind、session_id、session_name、native_session_id：字符串 |
| ingest | event：完整 HistoryEvent 对象，字段类型与公开 Rust 模型一致 |
| messages / delete_session | session_id：字符串 |
| search | query：最多256 Unicode字符；offset：u32；limit：1—100；可选 workspace_id/client_id/session_id/role：字符串；可选 from_ms/to_ms：i64，前者不能大于后者 |
| context | message_row_id：正 i64；before/after：0—50 的 u32 |
| status | 空对象 |
| set_recording | enabled：布尔值 |
| list_sessions | 空对象；分派明确返回 Unsupported，尚无存储列表实现 |

`decode_request(&[u8]) -> Result<Request, ErrorResponse>` 校验直接调用的字节上限。`read_request_line(&mut impl BufRead)` 返回 `io::Result<Option<Result<Vec<u8>, ErrorResponse>>>`：无剩余数据为 None；行读取成功后仍需调用 decode_request；空行交由解码器拒绝。每行 JSON 最多 1 MiB（1,048,576 UTF-8 字节），LF 或 CRLF 不计入，EOF 前无换行的最后一行也接受。超限行排空到下一 LF 或 EOF，只保留至多上限加1字节的内容，随后返回 InvalidParams；不会把超限行尾部当作新请求。调用方负责 reader 内部缓冲及读取超时；排空本身同步，不能声称具备时间上限。io::Error 后边界可能丢失，应关闭流，不尝试盲目恢复。

成功响应模型 `SuccessResponse<T>` 仅含 request_id/result，由后续分派取得真实结果后构造；错误响应 `ErrorResponse` 仅含 request_id/error{code,message}。错误码集合为 InvalidParams、Disabled、Stale、Busy、Unavailable、Cancelled、Timeout、Unsupported。codec 只生成固定中文信息的 InvalidParams，不回显正文或底层错误。JSON 可解析且 request_id 为字符串时，参数/方法错误带回该 ID；无效 JSON、无字符串 ID 或超限行返回 null。每次解析独立，不保留上次请求 ID。响应序列化后由后续传输添加 LF，当前没有发送 API。

## 可信宿主 Dispatcher

`Dispatcher::open(directory, timeout)` 打开同目录 history.db 与独立设置，内部独占一个 Arc<Service>、一个 WriteQueue 和管理连接；同一目录不得建立第二个协调实例。`dispatch_bytes` 解码并执行真实操作，返回 JSON Value，由传输序列化并追加 LF。本层不是鉴权边界，不接受 actor 权限声明；调用者必须是可信宿主，未来传输负责当前用户 ACL、宿主 bootstrap、workspace 绑定与授权，不得向 agent 暴露管理入口。没有生产监听器或 Windows 命名管道实现。

成功 result：register 为 `{registered:true}`；ingest 为 `{outcome:"Saved"}` 或 `{outcome:"Duplicate"}`；messages/context 为 `{messages:[Message...]}`；search 为 `{hits:[SearchHit...]}`；delete_session 为 `{deleted:true}`；status/set_recording 为 `{enabled:bool,generation:u64}`。Message 与 SearchHit 字段对应公开 Rust 模型。Saved 仅在真实收据确认 Applied 后返回。旧代数/墓碑映射 Stale，禁用映射 Disabled，版本缺口或身份冲突映射 InvalidParams；Busy、Cancelled、Unavailable 分别保留，固定中文错误不泄露正文、路径或 SQL。

ingest 使用唯一队列的 try_submit 和真实收据 wait_timeout；Timeout 表示结果未知（可能已经保存），可以同 event 幂等重试。等待上限由宿主配置，不包含同步解码、捕获或管理操作耗时，不能宣称所有调用均有端到端时间上限。关闭录制只阻止采集，已有记录仍可查询和删除；重新开启不补采。delete_session 通过 Service 同锁删除并推进代数。宿主可以使用 Dispatcher::interrupt_handle 从其他线程取消管理连接当前查询；传输层仍须实现请求生命周期和十秒读查询中断。

## 捕获与删除

服务必须在排队时调用 capture_generation(session_id)，并且只通过 ingest_captured(event, expected_generation) 写入。代数在同一写事务内核验；旧代数或已清除的消息身份返回 Stale，不能当作已保存。同步 ingest 仅兼容现有调用与测试，不可作为后续服务入口。删除事务物理移除消息和关联事件，推进会话 capture_generation，保留无正文墓碑；同一消息在新代数重放仍被拒绝，新消息正常记录。后续服务另须取消排队及在途捕获，不补导源文件。

## 搜索与上下文

SearchRequest 指定项目、客户端、会话、角色、时间闭区间、查询、offset 和 limit；limit 为 1—100，查询最多256字符，空查询列出过滤消息。workspace_id=None 仅供本地用户明确选择所有项目，不能赋予 agent 跨项目权限。文本和 content_blocks JSON 文本均支持字面子串搜索；百分号、下划线和反斜杠不充当通配符。每页在快照事务中按 occurred_at_ms DESC,id DESC 排序。

SearchHit 返回稳定 message_row_id、项目／agent／会话名称快照、实际命中字段 snippet 和时间。snippet 必须作为纯文本展示，不能解释为 HTML。context 使用数据库行号定位，仅返回同来源会话、窗格、原生会话消息，前后各最多50条；目标已清除返回空。消息行号使用 AUTOINCREMENT，删除后不复用。并发写入间各页不是同一个长期快照。

interrupt_handle 可跨线程调用 interrupt；读取取消映射为 HistoryError::Cancelled，锁冲突映射 Busy。参数错误为 InvalidSearch。

## 数据迁移及边界

schema v3 兼容 v1/v2，保留消息行号、ctime/mtime、事件、索引及外键。新增 tombstone 公共字段均为非空 INTEGER，isvalid 默认1且限0/1，ctime/mtime 默认0但实际插入显式UTC毫秒；更新只推进mtime。capture_generation 为非负 INTEGER 默认0。SQLite sqlite_sequence 是系统表。

清除状态可由 capture_generation>0 表达。删除历史不删除长期记忆，不调用记忆接口；后续界面必须说明长期记忆独立。未承诺取证级擦除文件或备份。存储调用为同步，后续界面须放入工作线程；本任务不声称 UI 非阻塞已验收。

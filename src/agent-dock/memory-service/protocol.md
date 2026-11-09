# 记忆服务可信协议层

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

status/set_enabled/export 仅 User 可用。关闭时 User 仍可完整管理，Agent 与 Organizer 的所有调用返回 Disabled。write/restore 正式入口强制主题 description，并保留 Store 的 ADR 权限、预算、CAS、遗忘与敏感信息检查。OverBudget 的 details 包含 measured、budget、完整 draft（开场预算失败无候选 draft），不会写入超限正文。

Organizer 的普通 dispatch 禁止 write/delete/restore/set_enabled，变更必须走 dispatch_captured；普通只读请求仍受启用状态约束。真正采集能力 capture 仅可信宿主持有，不能以新票重新包装旧输入。

单个 Service 的同步 Mutex 串行化开关和全部 Store 操作，争用立即 Busy，无无限队列、await 或回调重入。capture 在启用时返回不可从 JSON 创建的 CaptureTicket；dispatch_captured 仅 Organizer 接受，提交锁内再次核对 enabled、generation 和 Service 实例身份。关闭和重新开启都会增加 generation；旧输入不会重放，关闭期间捕获拒绝。本层不采集任何对话，不调用历史数据库，后续整理器必须在采集时持票并在提交时使用原票，不能重新 capture 旧输入。

settings.json 独立于记忆及历史 SQLite；临时文件由 tempfile::NamedTempFile 在同目录随机命名、create_new、写入并 fsync，RAII 在写入、同步或替换失败时清理本调用拥有的文件；旧孤立临时文件保留但不阻断新开关保存，再在 Windows 使用 MoveFileExW(REPLACE_EXISTING|WRITE_THROUGH) 替换。成功后才发布内存状态。成功关闭同时清空服务最近失败草稿缓存，响应中已交付调用者的 draft 不受影响；保存失败不清缓存。失败不改变代数或 enabled，计数溢出返回 Unavailable，损坏文件启动拒绝且不覆盖。既有 settings 拒绝重解析点及多硬链接，读取最多 4097 字节。

本任务不包含传输、OS ACL、连接鉴权、十秒客户端超时、后台模型、适配器来源注入或导出文件选择。来源字段不接受模型自报；可信适配器来源接口留待整理器任务。production 传输必须保持绑定身份，不暴露宿主管理权限。

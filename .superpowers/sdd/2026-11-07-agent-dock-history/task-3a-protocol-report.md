# Task 3a 协议 codec 独立子交付报告

## 范围与结果

基线为 `55e3da64ad85122b5520e256e0c70068c823ebee`。采用 brief 明确允许的预算回退范围：codec、请求校验及有界行读取已完成，完整协议分派任务未完成。本地实验与提交，不公开发布、不 push、不创建监听、不派生代理。

新增 `src/protocol.rs`，公开 Request、Method、各 params 类型、ErrorCode、ErrorResponse、SuccessResponse，以及 decode_request/read_request_line。所有方法白名单均有参数类型；未知字段拒绝，搜索及上下文数量范围提前校验。HistoryEvent 添加 serde deny_unknown_fields，防止 ingest.event 注入未经定义字段；content_blocks 保留任意 JSON。

行读取最多保留 1 MiB + 1 字节内容（Vec 分配容量可能高于逻辑长度，但保持常数上界），识别 LF/CRLF，UTF-8 按字节计，超限后持续排空下一 LF/EOF，再允许读取下一请求。排空不具备超时；reader 缓冲大小和读取超时由调用方控制。无效 JSON/UTF-8、错误字段类型、未知方法等均返回固定 InvalidParams，不输出正文和底层错误。参数错误关联当前字符串 request_id；无法解码或超限时 ID 为 null，无跨请求状态。

`contracts/history-v1.md` 已明确接口、全部参数、授权边界和子交付限制。codec 不执行任何操作；模型的成功响应不是实际保存证明。生产 IPC 必须先鉴权，并负责并发、取消和工作线程。

## RED 与验证

先新增 protocol_contract 测试，首次 cargo 报缺失 protocol 模块。为排除仅编译失败，补充类型/空实现后再次运行，三个测试均真实断言失败：有效 status 被拒绝，以及行读取返回 None。实现后原三个测试通过，随后补充全部白名单参数和边界覆盖，最终 focused 为5项通过。

所有命令使用绝对 `C:\Users\NUC\.cargo\bin\cargo.exe`，依赖全部 `--offline`，无系统环境修改。最终依次运行：

- `cargo test --offline --test protocol_contract`：5项通过。
- `cargo test --offline`：30项集成测试通过，单元/文档测试0项，无失败。
- `cargo fmt --check`：退出0。
- `cargo clippy --offline --all-targets -- -D warnings`：退出0。

## 尚未实现（不得视为验收通过）

- Dispatcher 和 register→ingest→search→context→delete 生命周期协议测试。
- Receipt::wait_timeout、有界等待和真实收据结果错误映射；Timeout 的结果未知语义只在契约中规定。
- 关闭录制期间查询可用的协议层验收（现有 Service/History 未修改）。
- 命中附近最多256字符 snippet 修复。
- Task2 Minor 的通配符负对照、多条 context 同时间/多 pane/截断断言。
- list_sessions 实现；codec 仅识别方法，未来分派须明确 Unsupported。

没有改动现有锁、队列、Service 和存储算法。等待本子交付 review 后继续剩余范围，不声称完整 Task3a 完成。

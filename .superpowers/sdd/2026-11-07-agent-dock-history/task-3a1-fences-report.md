# 捕获票据与提交栅栏

只修改 server.rs、switch_contract.rs；无 schema、队列、IPC、协议或 UI 改动。

新增私有字段 CaptureTicket，capture 在录制锁内读取 enabled、录制代数与会话代数；commit 持同一锁贯穿 ingest_captured 事务，关闭重开后的旧票据返回 Stale；delete_history 持同锁推进会话代数。公开注释限定单历史库单 Service 实例；票据仅是应用内版本，不是 IPC 安全凭据。ServiceError 区分 Io、History、Disabled、LockPoisoned。既有设置接口仍保持 io::Result 兼容。

## 验证证据

初始接口 RED：cargo test --offline --manifest-path src/agent-dock/history-service/Cargo.toml --test switch_contract，exit 1，13 个 E0599（缺失 capture/commit/delete_history）。这不是行为 RED。
实现后补充真实行为反证：临时将旧录制代数分支改为 Applied，运行 tickets_obey_recording_and_session_fences：FAILED，assertion failed: !matches!(service.commit(&mut h, ticket), Ok(IngestResult::Applied))；0 passed; 1 failed。随后恢复正确实现。此反证发生在实现后，不宣称严格先行为 RED 的 TDD 顺序。

恢复后 focused GREEN：4 passed; 0 failed。
全 crate test：ingest 9、schema 4、search 3、switch 4，全部通过（20 项）；doc tests 0。
cargo fmt 完成；cargo clippy --offline --manifest-path src/agent-dock/history-service/Cargo.toml --all-targets -- -D warnings：Finished dev profile，exit 0。
git diff --check 初次发现文件末尾空行；重新 fmt 后无输出。

覆盖关闭期间 capture 拒绝、关闭重开旧票据拒绝、删除前旧票据 Stale、当前代数正常写入、墓碑拒绝旧 message、新 message 可写，以及重复设置不推进代数、true 后重新打开持久化。

提交：见本报告所在本地提交（不推送）。


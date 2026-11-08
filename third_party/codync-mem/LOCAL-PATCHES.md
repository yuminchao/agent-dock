# 本地兼容补丁

来源始终为 upstream-lock.json 固定提交；该锁记录原始归档而非修改后源码。此目录现为本地修改版，不声称等同上游。原 LICENSE、README、Cargo.lock 保留。

补丁集中在 schema.rs、files、dream/log.rs、legacy.rs、store.rs：全部业务表包含非空 isvalid（默认1、限制0/1）、ctime/mtime（默认0），所有运行时插入显式计算 SQLite UTC 当前毫秒，更新显式推进 mtime，ctime 不变。at/rev/updated_at 保持上游语义。文件观察时间列改为 observed_mtime；Rust File.mtime 和 Change.mtime 仍为观察时间接口。

迁移使用单一事务，包括元数据表创建、旧表补列、entries 重建、schema 标记，任何一步失败全部回滚。旧数据缺失或零管理时间使用实际迁移时间，不从外部记录时间推导。已存在元数据保留；不使用触发器。已完成 legacy::finish 的库不重新创建旧 entries 表。

tests/metadata.rs 覆盖全表约束、重复迁移、旧库观察时间及历史字段、迁移失败回滚、记录/来源/观察更新、版本、梦日志、墓碑和历史 INSERT SELECT。原库47条测试保留。

审查补丁：最终验证支持的8/10表集合、版本范围与元数据列完整约束，拒绝未知或弱化结构并回滚；新增写入显式isvalid=1，重建复制原有效标记，UPSERT保留原标记，避免复活无效记录。

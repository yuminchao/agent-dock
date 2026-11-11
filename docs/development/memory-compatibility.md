# codync-mem 兼容性

固定原始提交 099394b92e24937b1e9ead0ad39059ba4695c8f2（0.3.3），归档锁及 Apache-2.0 LICENSE 保留。此目录已修改为本地兼容分支，修改说明见 third_party/codync-mem/LOCAL-PATCHES.md，不冒充未修改版。

10张业务表及 entries 重建表均包含 isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1))、ctime/mtime INTEGER NOT NULL DEFAULT 0。所有运行时新增写入显式提供 isvalid=1 及真实 UTC 毫秒；UPSERT/UPDATE 保留 ctime 并显式修改 mtime。已有 at/rev 等记录时间不变。memory_files 原 mtime 迁移为 observed_mtime，管理 mtime 独立；Rust观察接口保持原语义。迁移以一个事务完成，失败全部回滚，wrapper 只映射 Unavailable，不把 SQL 暴露给模型。

实际验证：原库47条测试、生产元数据8条测试通过；服务兼容测试检查全表及wrapper回滚。原始日志保存在 .superpowers/sdd/2026-11-07-agent-dock-memory/vendor-metadata-*.log。

复用边界仍为版本、来源和事实内核。原策略仍会拒绝无凭据的 system prompt 配置错误、api_key 从环境读取；项目策略必须由服务实现，不能伪造 User 作者。上游 opening 的数据库快照行为不直接作为产品入口；Agent Dock 已另行实现 Markdown 正文、权限、摘要索引、文件事务、版本恢复及本地服务 IPC。原生文件是长期记忆的可读来源，数据库记录用于事实、版本、整理队列等内部状态；这与独立聊天历史数据库分开。CLI 的完整产品接入仍须单独验收。

上游 FOLDER_CAP=20，不用它截断项目历史；ADR仍采用ASCII序号与slug，中文用于标题正文。

独立审查补充：迁移最终验证支持的8/10表集合、管理字段类型/非空/默认及有效值CHECK；负版本、未来版本、缺必需表或弱字段原子拒绝。UPSERT保留既有isvalid和ctime，不复活无效记录。详见vendor-metadata-production-review.md及对应review日志。

## 后续服务层证据

生产调度及模型设置版本（a1184a8b8）完整 94 项测试通过，并已运行 clippy 和 release 构建。原生管理页面、模型设置及共享宿主已提交；后者相关 7 项原生测试通过。自动整理通过受宿主验证的来源入口接收消息，不能用模型工具参数冒充用户事实。当前正在补齐 Native 批量消息接收前的旧票据及关闭／重开边界，未将四种 CLI 到最终界面的全链路标记为完成。

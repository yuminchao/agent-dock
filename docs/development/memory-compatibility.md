# codync-mem 兼容性观察

固定官方提交 099394b92e24937b1e9ead0ad39059ba4695c8f2（0.3.3），来源和归档 SHA256 见 third_party/codync-mem/upstream-lock.json。保留原 LICENSE、README；原归档没有 NOTICE，没有生成假上游声明。未修改上游 Rust 实现；仅增加归档锁及本地 target 忽略规则，Cargo.lock 由真实构建产生。

本轮只提供隔离内存数据库兼容 probe，不连接生产数据库，不构成完整记忆服务。服务 Cargo.lock 固定依赖，rusqlite=0.40.2 bundled 与上游 re-export 为同一版本。

## 已运行证据

Windows x64 实际运行 vendor_compat：3 passed。原库测试实际运行：47 passed。原始输出保存在 .superpowers/sdd/2026-11-07-agent-dock-memory/ 下。编译通过不代表满足产品约束。

- schema::migrate 的10张表均缺 isvalid、ctime；除 memory_files 已有观察用途 mtime 外，其余表缺 mtime。probe 断言已观察到缺口，而非声称契约通过。
- 无凭据的 `system prompt 配置错误` 返回 Err(Instruction)，`api_key 从环境读取` 返回 Err(Secret)；中文编码规范检查通过。check_change 对新增行调用同一 content 校验，因此不能原样用于项目笔记策略。
- opening::load 从 SQLite 当前版本加载，probe 记录 workspace:test 的数据库快照后成功返回；API 不接收磁盘路径。必须自行实现以磁盘为准的摘要与核对流程。
- files::FOLDER_CAP 为20；它是上游限制，不能直接变成项目历史截断策略。上游名称校验使用 ASCII，ADR 应采用 ASCII 序号及 slug。

## 复用边界与后续

仅评估事实、版本和来源记录内核的局部复用；项目策略、权限、摘要、磁盘事务必须由服务实现。不得伪造 User 作者绕过检查，不直接将上游写入路径接生产。

下一轮需审计10表、重建表、INSERT SELECT及全部写入路径；isvalid 为非空 INTEGER 默认1且 CHECK 0/1，ctime/mtime 为非空 INTEGER 默认0但插入显式真实 UTC 毫秒，更新只推进 mtime。旧时间不可恢复时使用迁移时间。files.mtime 改为 observed_mtime 保留观察语义，管理时间另设，不能替换原秒值 at/rev。补 fresh/重复/旧库/回滚测试后方能启用生产迁移。

随后实现 Markdown 单一正文来源、手动保护、版本冲突、遗忘、双层范围、预算与 IPC。当前仅定义错误分类及不会泄漏 SQL 的迁移错误映射；未提供生产协议服务器。

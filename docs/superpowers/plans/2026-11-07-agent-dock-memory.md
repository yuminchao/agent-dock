# Agent Dock 本地文件记忆服务实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 交付无需 Docker、可独立测试和调用的双层 Markdown 记忆服务，支持 lesson.md、ADR、受控修改与遗忘。

**Architecture:** Rust 服务封装 codync-mem，由宿主提供身份、模型和进程管理。正文以磁盘 Markdown 为准，SQLite 仅作为可核对的版本、来源和遗忘元数据；对外使用稳定的 JSON 协议，UI 与 CLI 不直接依赖上游库。

**Tech Stack:** Rust 1.88 或更高、codync-mem 0.3.3 兼容分支、rusqlite 0.40.2 bundled、serde、Windows 本地 IPC；测试使用 Cargo 与临时目录。

**Spec:** `docs/superpowers/specs/2026-11-07-agent-dock-design.md`；宿主实施计划为 `2026-11-07-agent-dock-workbench.md`；UI／CLI 接入为 `2026-11-07-agent-dock-integration.md`。本服务可用协议测试客户端独立验收，不以 UI 完成为前提。

## Global Constraints

- 所有设计文档必须使用中文编写。
- 除明确批准的导航界面替换外，保留 Windows Terminal 原有功能，并以固定上游版本建立兼容验收清单。记忆故障不影响 SSH、自定义配置或普通终端。
- 个人偏好和通用规范跨 workspace 共享；项目知识只在当前 workspace 内共享。
- Markdown 是记忆正文的唯一事实来源；不使用向量库，不要求 Docker。
- 项目踩坑记忆固定文件名为 `lesson.md`；关键决策一项一篇 `adr/<序号>-<主题>.md`。
- 界面允许直接编辑和删除，自动整理不得覆盖手动内容。
- 关闭记忆不删除文件，不能撤回已进入 CLI 上下文的内容。
- SQLite 聊天历史按独立 history 计划实现，数据库和开关独立；关闭记忆不强制关闭历史记录，重新开启不自动提炼记忆关闭期间保存的历史。
- 新建或修改的每张数据库表必须包含 `isvalid`、`ctime`、`mtime`，实施前读取全局 database-design.md。
- 个人摘要约 400 token，项目摘要约 1200 token，单篇笔记约 2000 token；超限保留草稿，不静默截断。
- 按工作台计划规定动态生成上海时间提交消息；每项精确暂存、独立提交。Rust 接口及复杂方法按全局编码规则添加中文契约说明。

---

## 文件地图与协议

新建 `src/agent-dock/memory-service/Cargo.toml`、`Cargo.lock`；`src/main.rs` 仅启动；`src/lib.rs` 导出模块；`src/protocol.rs` 定义消息；`src/scope.rs` 绑定作用域；`src/store.rs` 管理文件事务；`src/vendor_bridge.rs` 封装库；`src/opening.rs` 输出摘要及索引；`src/policy.rs` 处理作者与保护规则；`src/reconcile.rs` 检测外部编辑；`src/server.rs` 处理连接与开关；`src/templates.rs` 定义 lesson／ADR 模板。

测试创建 `tests/vendor_compat.rs`、`tests/store_contract.rs`、`tests/opening_contract.rs`、`tests/protocol_contract.rs`。开源兼容分支位于 `third_party/codync-mem/`，保存原始许可证、NOTICE 和 upstream-lock.json，修改集中在其 schema 及写入路径；上游 SHA 为 `099394b92e24937b1e9ead0ad39059ba4695c8f2`。不更改上游发行版本后仍冒充原版。

新增 JSON 契约文件 `src/agent-dock/contracts/memory-v1.md`。请求为 `{request_id, method, params}`，回复为 `{request_id, result}` 或 `{request_id, error:{code,message}}`。错误码固定为 Disabled、Conflict、Forbidden、InvalidPath、OverBudget、Unavailable、InvalidDocument、Busy。

方法固定为 `memory.opening`、`memory.list`、`memory.read`、`memory.write`、`memory.delete`、`memory.versions`、`memory.restore`、`memory.export`、`memory.status`、`memory.set_enabled`。scope 为 `personal` 或 `project`，project 不接受模型自报 ID，身份由已登记连接绑定。写入参数为 `name, content, expected_version, evidence`；用户界面以宿主身份提交，agent 身份与模型生成内容不能提升权限。

## Task 1：验证并封装开源库，落实数据库约束

**Files:** 创建 Cargo 工程、`vendor_bridge.rs`、`tests/vendor_compat.rs`、`third_party/codync-mem/`、`docs/development/memory-compatibility.md`。

**Interfaces:** 导出 `pub fn migrate(conn: &codync_mem::rusqlite::Connection) -> Result<(), MemoryError>`；`MemoryError` 在 protocol.rs 定义上述错误码及内部诊断，禁止把 SQL 或密钥直接显示给模型。

- [ ] 获取固定 SHA 的库并审查 LICENSE、Cargo.toml、schema.rs、files/mod.rs、opening.rs。Cargo 依赖指向本地兼容分支，复用该库 re-export 的 rusqlite，并启用同版本 bundled 特性，避免两个 SQLite 链接版本。
- [ ] 先写表结构契约测试，遍历 `sqlite_master` 中非 `sqlite_%` 的表，对 `PRAGMA table_info` 检查三个必需字段：

```rust
#[test]
fn every_managed_table_has_required_metadata() {
    let conn = codync_mem::rusqlite::Connection::open_in_memory().unwrap();
    agent_dock_memory::vendor_bridge::migrate(&conn).unwrap();
    let mut names = conn.prepare("SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'").unwrap();
    for name in names.query_map([], |r| r.get::<_, String>(0)).unwrap() {
        let name = name.unwrap();
        assert!(name.chars().all(|c| c.is_ascii_alphanumeric() || c == '_'));
        let mut info = conn.prepare(&format!("PRAGMA table_info({name})")).unwrap();
        let cols: Vec<String> = info.query_map([], |r| r.get(1)).unwrap().map(Result::unwrap).collect();
        for required in ["isvalid", "ctime", "mtime"] { assert!(cols.iter().any(|c| c == required), "{name}: {required}"); }
    }
}
```

- [ ] 执行 `cargo test --manifest-path src/agent-dock/memory-service/Cargo.toml --test vendor_compat`，确认原始迁移不满足约束。
- [ ] 明确并记录字段规范：`isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1))`；`ctime/mtime INTEGER NOT NULL DEFAULT 0`，单位 UTC 毫秒，插入时必须提供真实时间，更新时显式更新 mtime，ctime 保持。历史迁移无法还原时使用迁移时间。修改所有第三方建表和新建／重建表路径，并更新写入路径；不加会递归更新自身的触发器。保留原有 at/rev 语义，不用毫秒替换上游已有秒值。
- [ ] 测试 fresh、重复 migrate、旧 schema 迁移、回滚与原库测试。验证 bot 键 `workspace:<id>` 能作为第二层映射，验证项目规则／lesson／ADR 内容不会被原库个人记忆策略错误拒绝；不兼容时写出具体失败并停止依赖集成，重新评估复用范围。
- [ ] 已有静态核查发现直接复用风险，兼容测试必须包含无真实凭据的 `system prompt 配置错误`、`api_key 从环境读取`，以及用户编写的编码规范；原策略按子串可能误拒。复用边界优先限定为版本／来源／事实记录，项目策略和摘要渲染由服务实现，不伪造 User 作者绕过校验。先跑测试验证，再决定是否采用此封装，保留确定性密钥检查与来源校验。
- [ ] `files.mtime` 在上游代表磁盘修改时间，兼容迁移将其映射为 observed_mtime，保留原有观察语义，另建用户要求的管理 mtime；核对原始10张表及重建表、INSERT SELECT、迁移元数据和所有写入路径，不用默认0冒充真实时间。目录只用 workspace ID，不把数据库键中的冒号用于Windows目录。
- [ ] ADR 文件名采用 ASCII 序号与 slug，中文用于标题和正文，适配库的命名限制；中文主题不直接作为磁盘文件名。核实20篇笔记限制，只将其作为已发现的上游行为，不擅自把项目历史截断到20篇。
- [ ] 执行库自身测试和服务测试；记录 Windows x64 构建结果、上游接口及必要修改，提交标题“封装并验证文件记忆开源内核”。

## Task 2：双层文件事务、手动保护和遗忘

**Files:** 创建 `scope.rs`、`store.rs`、`policy.rs`、`reconcile.rs`、`tests/store_contract.rs`；修改 `protocol.rs`。

**Interfaces:** 导出 `Scope::{Personal,Project(String)}`、`Actor::{User,Agent,Organizer}`、`Context{workspace_id:String,actor:Actor}`、`Document{content:String,version:u64}`；`Store::new(root:PathBuf)->Result<Store,MemoryError>`；`read(&mut self,ctx:&Context,scope:Scope,name:&str)->Result<Document,MemoryError>`；`write(&mut self,ctx:&Context,scope:Scope,name:&str,expected:u64,content:&str)->Result<Document,MemoryError>`；`delete(...,expected:u64)->Result<(),MemoryError>`；不存在的文件版本为 0。来源记录由连接绑定，不从 Actor 参数外部反序列化。

- [ ] 添加失败测试：

```rust
#[test]
fn stale_writer_cannot_destroy_a_user_edit() {
    use agent_dock_memory::{store::Store, scope::{Scope, Context, Actor}};
    let dir = tempfile::tempdir().unwrap();
    let mut store = Store::new(dir.path().to_owned()).unwrap();
    let user = Context { workspace_id: "a".into(), actor: Actor::User };
    let first = store.write(&user, Scope::Project("a".into()), "lesson.md", 0,
        "---\ndescription: 遇到构建失败时阅读\n---\n# 构建\n确认 SDK 版本。\n").unwrap();
    assert!(store.write(&user, Scope::Project("a".into()), "lesson.md", 0, "旧内容").is_err());
    assert_eq!(store.read(&user, Scope::Project("a".into()), "lesson.md").unwrap().version, first.version);
    assert!(store.read(&user, Scope::Project("b".into()), "lesson.md").is_err());
}
```

- [ ] 运行 `cargo test --manifest-path src/agent-dock/memory-service/Cargo.toml --test store_contract`，确认失败。
- [ ] 实现路径白名单与规范化：仅允许相对 `.md` 路径，拒绝 `..`、绝对路径、ADS、符号链接／junction 越界；建立个人与项目目录映射。写入先校验 expected_version 与 Actor，再落盘。agent／整理器不能覆盖手动条目，后台请求不能借证据字段升级为 User。
- [ ] 用单写入队列加持久化事务日志实现文件与 SQLite 协调：记录旧版本及目标 hash→写同卷临时文件→原子替换→提交元数据→清除日志。启动恢复根据 hash 重放或回滚；每个中断点加入故障测试。读取前核对正文 hash，外部变更作为手动修改导入，磁盘优先。
- [ ] 实现版本、恢复、删除及遗忘标记；明确遗忘匹配为规范化事实指纹与来源消息，不能宣称能阻断所有语义改写。自动整理拒绝原来源再引入，User 明确恢复允许重新记住；恢复旧版本也经过权限和版本检查。
- [ ] 补充两个线程同版本竞争、崩溃恢复、外部编辑、手动保护、重复删除、遍历路径测试。运行全服务测试并提交，标题“实现双层记忆文件事务与保护规则”。

## Task 3：摘要、lesson 与 ADR 模板和预算

**Files:** 创建 `templates.rs`、`opening.rs`、`tests/opening_contract.rs`；修改 `store.rs`。

**Interfaces:** `Opening{personal_summary:String,project_summary:String,notes:Vec<NoteIndex>}`；`NoteIndex{scope:Scope,name:String,description:String}`；`build_opening(store:&mut Store,ctx:&Context)->Result<Opening,MemoryError>`；不返回主题正文。`templates::lesson()->String`、`templates::adr(number:u32,title:&str)->String` 生成中文模板。

- [ ] 测试建立个人 MEMORY.md、项目 MEMORY.md、lesson.md 与一篇 ADR，断言 opening 包含两层摘要与 description，但不包含笔记正文标记字符串；项目 b 的条目不能出现。
- [ ] 运行 `cargo test --manifest-path src/agent-dock/memory-service/Cargo.toml --test opening_contract`，确认失败。
- [ ] 实现 Markdown frontmatter 解析及目录索引，忽略管理文件。个人摘要 400、项目摘要 1200、单篇笔记 2000 token；先用上游明确的估算方法并在文档说明。超限返回 OverBudget 和测量结果，保留界面／调用方草稿，不改写原文。
- [ ] 模板正文采用如下字段；描述放在 frontmatter，正文按需加载：

```markdown
---
description: 遇到相似问题时阅读项目踩坑记录
---
# 项目踩坑记录
## 问题标题
- 环境与版本：
- 现象与触发条件：
- 根因及证实状态：
- 失败尝试：
- 有效方案及验证结果：
- 来源：
```

```markdown
---
description: 调整对应架构或技术选型前阅读
status: proposed
---
# ADR-0001 决策标题
## 日期与来源
## 背景
## 候选方案
## 选择与理由
## 影响与取舍
## 验证方式
## 取代关系
```

- [ ] ADR 状态支持 proposed/accepted/deprecated/superseded，界面显示中文；后台只能生成 proposed，accepted 需可信批准来源；编号由服务分配且并发不重复。lesson.md 超限时保留精简结论和详细主题链接，不改为 pitfalls 目录。
- [ ] 添加超限不改文件、无 description、重复 ADR 编号、后台越权 accepted 测试；运行全服务测试，提交标题“新增记忆摘要与踩坑决策笔记”。

## Task 4：本地协议、服务开关与故障隔离

**Files:** 创建 `server.rs`、`main.rs`、`tests/protocol_contract.rs`、协议文档、`tools/agent-dock/Test-Memory.ps1`。

**Interfaces:** 服务采用 Windows 命名管道供宿主访问，限制当前用户 ACL；每个会话独立授权连接。接入 CLI 的 stdio MCP 桥留给集成计划。管理连接可调用全部方法，agent 连接只能读写绑定作用域。`ServiceState{enabled:bool,generation:u64}`；请求捕获 generation，提交前再次比较，不匹配返回 Disabled。

- [ ] 添加协议失败测试：开启时排队写入，执行 set_enabled(false)，释放队列后必须返回 Disabled 且磁盘未变化；管理连接仍可读取／修改，agent 读取被拒绝。
- [ ] 运行 `cargo test --manifest-path src/agent-dock/memory-service/Cargo.toml --test protocol_contract`，确认失败。
- [ ] 实现逐行 JSON 编解码、请求 ID 对应、长度限制 1 MiB、超时十秒和明确错误码；stdio 仅供自动化协议测试，生产不监听任意网络接口。无效 JSON 返回错误且不崩溃，未授权连接拒绝。
- [ ] set_enabled 持久化设置并递增 generation，关闭期间不采集对话；协议导出只写用户指定的本地目录，文件路径仍通过目标检查。服务死亡客户端返回 Unavailable，不让宿主退出。
- [ ] 上一步“不采集对话”限定为记忆提炼输入；不得因此暂停独立历史库。每个提炼来源保留历史 message_id（若该消息已持久化）或适配器稳定来源 ID，历史关闭／不可用时不能伪造数据库引用。历史删除不自动删除记忆，遗忘标记仍生效。
- [ ] 创建验证脚本，实际内容执行 `cargo fmt --check`、`cargo clippy --all-targets -- -D warnings`、`cargo test`、`cargo build --release`，全部指定本工程 manifest，逐条检查退出码。
- [ ] 执行 `pwsh -File tools/agent-dock/Test-Memory.ps1`，用独立协议客户端验证无 UI 时可完整 CRUD、索引、版本恢复及关闭读写。提交标题“提供受控本地记忆服务与总开关”。

## 自查与完成条件

2026-11-14 来源契约澄清：按规格第 6 节分别认证官方用户提交与分类内容。CLI 普通模型工具调用、伪造角色／来源字段或 agent 间消息不能获得用户提交资格；正式消息及原始采集票据唯一绑定，重试不得换票或升级未知来源。文档、引用、附件、工具输出和归属不明的混合内容不作为本人事实。明确本人全局偏好与项目约定分别保留个人／项目正向用例，不能以所有消息永久排除来替代接线。逐键直接输入证据是独立附加保证，不冒用它来表示官方用户事件认证；后台角色不升级为 `Actor::User`，手动保护、关闭期间排除及遗忘规则保持适用。

规格第 5—8 节的持久化、作用域、手动管理、预算与服务开关由本计划覆盖；后台模型提炼、UI 及四种 CLI 由集成计划覆盖。正文 Markdown 与 SQLite 中的副本有明确优先级与恢复流程，第三方表也满足用户数据库字段规则。

参考：https://github.com/leepokai/codync-mem 与 https://www.codync.dev/codync-mem 。这些来源证明候选库及其依赖存在，不证明本项目兼容性已经通过。

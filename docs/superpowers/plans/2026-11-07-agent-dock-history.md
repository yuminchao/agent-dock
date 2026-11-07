# Agent Dock SQLite 聊天历史实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 按 workspace → agent → 会话保存结构化聊天消息，提供跨会话搜索与上下文定位，独立于长期记忆。

**Architecture:** 独立 Rust history-service 管理 history.db，宿主将已验证的 CLI 事件送入单写入队列，页面通过本地协议浏览和搜索。DockStore 继续登记 workspace／client／session，历史库保存关联身份与名称快照，移除项目或归档会话不隐式删历史。长期记忆仅引用来源消息，不自动回放聊天。

**Tech Stack:** Rust、rusqlite bundled、SQLite WAL、serde、Windows 当前用户命名管道、C++/WinRT／XAML；首期使用参数化 LIKE 子串搜索，支持中文，不引入向量库或全文索引影子表。

**Spec:** `docs/superpowers/specs/2026-11-07-agent-dock-design.md` 第 7.1 节。依赖 workbench 计划的稳定身份和 integration 计划的结构化 CLI 适配事件；数据库与搜索可通过合成事件独立测试。

## Global Constraints

- 文档使用中文；实施前读取全局 coding.md、database-design.md 以及仓库更具体规则。
- 除明确批准的导航界面替换外，保留 Windows Terminal 原有功能，并以固定上游版本建立兼容验收清单。
- 历史数据库为 `~/.agent-dock/history/history.db`，不与记忆元数据数据库合并，不把消息正文写入 Markdown 记忆。
- 按 workspace、agent 登记、会话及窗格关联可信结构化事件；不从 ANSI／SSH／shell 输出猜测聊天。
- 历史记录默认开启，开关独立于记忆；关闭期间不补采，已有记录仍可搜索。
- 每张表包含 isvalid、ctime、mtime，字段规范见下文；不创建缺少这些字段的业务表或迁移记录表。
- 首期不扫描 CLI 私有数据目录、不自动导入既有历史、不自动上传、不向 agent 暴露跨项目历史搜索工具。
- 各任务精确暂存并独立提交，消息使用执行时的上海时间：`yyyyMMddHHmmss feat 一句话总结`。

---

## 文件地图与公共契约

创建 `src/agent-dock/history-service/`：Cargo.toml、Cargo.lock、src/lib.rs、src/main.rs、src/schema.rs、src/model.rs、src/store.rs、src/search.rs、src/server.rs；对应 tests/schema_contract.rs、ingest_contract.rs、search_contract.rs、switch_contract.rs。

创建 `src/agent-dock/contracts/history-v1.md`，修改 C++ 的 `DockAdapter.h`、新增 `DockEventRouter.h/.cpp`、`DockHistoryClient.h/.cpp`、`DockHistoryPage.xaml/.idl/.h/.cpp`；在 `TerminalAppLib.vcxproj/.filters` 注册，原生测试新增 `DockEventRouterTests.cpp`。创建 `tools/agent-dock/Test-History.ps1`，将 history-service 纳入 Build-Distribution.ps1 与整体验收。

公共事件 HistoryEvent（同步扩展 integration 计划的 TranscriptEvent）：

```rust
#[derive(serde::Serialize, serde::Deserialize, Clone)]
pub struct HistoryEvent {
    pub event_id: String,
    pub workspace_id: String,
    pub client_id: String,
    pub session_id: String,
    pub pane_id: String,
    pub native_session_id: String,
    pub message_id: String,
    pub role: String, // user、assistant、tool、system
    pub revision: i64, // SQLite INTEGER；输入必须为非负数。
    pub operation: String, // snapshot 或 delta
    pub text: String,
    pub content_blocks: serde_json::Value,
    pub occurred_at_ms: i64,
    pub is_final: bool,
    pub quoted_or_pasted: bool,
}
```

workspace/client/session 身份由宿主会话映射覆盖，不信任插件提供的任意作用域。不同 CLI 的角色、内容块和流式事件由适配器规范化；没有稳定原生 message_id 时只能由已证明可靠的会话事件关联策略生成，无法关联则报告不可采集。正文展示必须转义，不能把工具输出中的 HTML／链接命令作为应用指令执行。

## Task 1：数据库迁移、消息幂等与流式归并

**Files:** 创建 Cargo 工程、schema.rs、model.rs、store.rs、schema_contract.rs、ingest_contract.rs。

**Interfaces:** `History::open(path:&Path)->Result<History,HistoryError>`；`register(workspace_id,workspace_name,client_id,agent_kind,session_id,session_name,native_session_id)->Result<()>`；`ingest(&HistoryEvent)->Result<IngestResult>`，IngestResult 为 Applied、Duplicate、Stale、Gap、Disabled；`messages(session_id)->Result<Vec<Message>>`。HistoryError 为 InvalidEvent、IdentityMismatch、Storage、Busy；失败不返回已保存。

- [ ] 明确四张表：`history_workspaces` 保存 ID／名称快照；`history_clients` 保存 ID、workspace_id、agent_kind；`history_sessions` 保存 ID、client_id、workspace_id、名称及 native_session_id；`history_messages` 保存消息身份、角色、文本、内容块 JSON、修订号、窗格、原生会话、完成标记及时间。另有 `history_events` 保存事件唯一键、所属消息、revision 和 operation，负责精确去重；迁移版本用 `PRAGMA user_version`，不增加无规范字段的版本表。
- [ ] 每张表统一增加 `isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN (0,1))`、`ctime INTEGER NOT NULL DEFAULT 0`、`mtime INTEGER NOT NULL DEFAULT 0`。插入显式传入 UTC 毫秒，更新显式推进 mtime，ctime 不变。必填身份／角色／正文非空且无默认值；可空 native_session_id 仅用于尚未取得 ID 的会话登记，消息入库时必须绑定可靠来源。content_blocks 默认 `[]`，is_final 默认 0，revision 默认 0，均非空且校验类型／取值。
- [ ] 消息唯一键为 `(session_id,pane_id,native_session_id,message_id)`；事件唯一键为 `(session_id,pane_id,native_session_id,event_id)`。复合外键约束 client 属于 workspace、session 属于 client；消息不得引用其他项目会话。建立 `(workspace_id,session_id,occurred_at_ms,id)`、角色与 client 过滤索引；所有业务读取排除 isvalid=0。
- [ ] 先写 schema 测试，遍历全部自有表检查必需字段、NOT NULL、外键、唯一约束，并写以下行为测试；执行 cargo test 确认失败：

```rust
#[test]
fn duplicate_stream_event_does_not_append_twice() {
    use agent_dock_history::{History, HistoryEvent};
    let dir = tempfile::tempdir().unwrap();
    let mut history = History::open(&dir.path().join("history.db")).unwrap();
    history.register("w1", "项目一", "c1", "codex", "s1", "会话一", "native1").unwrap();
    let event = HistoryEvent {
        event_id:"e1".into(), workspace_id:"w1".into(), client_id:"c1".into(),
        session_id:"s1".into(), pane_id:"p1".into(), native_session_id:"native1".into(),
        message_id:"m1".into(), role:"assistant".into(), revision:1,
        operation:"delta".into(), text:"你好".into(), content_blocks:serde_json::json!([]),
        occurred_at_ms:1_000, is_final:false, quoted_or_pasted:false,
    };
    history.ingest(&event).unwrap();
    history.ingest(&event).unwrap();
    let messages = history.messages("s1").unwrap();
    assert_eq!(messages.len(), 1);
    assert_eq!(messages[0].text, "你好");
}
```

- [ ] 用事务同时记录 event 和更新 message，启用 foreign_keys、WAL、busy_timeout=3000、synchronous=FULL。delta 必须 revision 连续，缺口返回 Gap 不乱序拼接；完整 snapshot 可推进至更高 revision 并替换同消息，旧版本返回 Stale。重发同 event 返回 Duplicate，重复身份但内容冲突返回 InvalidEvent。最终消息后拒绝未经适配器明确确认的增量。
- [ ] 添加恢复重放、跨窗格同 message_id、跨项目伪造身份、最终消息、乱序缺口、坏 JSON、重开数据库及磁盘错误测试。写入队列满时返回 Busy，宿主显示历史缺口，不阻塞终端输入，也不静默丢弃后继续宣称完整。
- [ ] 执行 `cargo test --manifest-path src/agent-dock/history-service/Cargo.toml`，通过后提交“新增独立 SQLite 聊天历史与消息归并”。

## Task 2：跨会话搜索、上下文定位与删除

**Files:** 创建 search.rs、search_contract.rs；修改 store.rs；创建 history-v1.md。

**Interfaces:** `SearchRequest{workspace_id:Option<String>,client_id:Option<String>,session_id:Option<String>,role:Option<String>,from_ms:Option<i64>,to_ms:Option<i64>,query:String,offset:u32,limit:u32}`；None workspace 仅由本地用户明确选择全部范围；`search(request)->Result<Vec<SearchHit>>`；`context(message_row_id,before:u32,after:u32)->Result<Vec<Message>>`；`delete_session_history(session_id)->Result<()>`。SearchHit 包含消息 ID、项目／agent／会话标签、正文命中片段和时间。

- [ ] 添加失败测试：两个项目各两个会话存入中文“连接超时”，当前项目搜索返回两个会话，全部范围返回四个；role／时间过滤有效，`%`、`_`、反斜杠按字面搜索，SQL 注入字符串不扩大结果。
- [ ] 执行 `cargo test --manifest-path src/agent-dock/history-service/Cargo.toml --test search_contract`，确认失败。
- [ ] 采用参数化 `LIKE ? ESCAPE '\'`，转义查询中的反斜杠、百分号和下划线，支持中文子串；ORDER BY occurred_at_ms DESC,id DESC，limit 为 1—100，query 最大 256 字符；查询用只读快照事务保证一页一致性。按作用域先缩小范围，无查询词时列出过滤后的消息，不拼接用户 SQL。
- [ ] context 只返回同一来源会话／窗格／原生会话相邻消息，before/after 各不超过 50，不跨项目串联。流式快照更新可以改变显示正文，搜索命中定位统一使用数据库消息 ID。
- [ ] 删除指定会话历史时事务内清除消息和关联去重事件，保留该会话“已清除历史”的状态说明；取消在途采集并推进会话采集 generation，防止旧重试立即写回。删除后运行会话的新消息可继续记录；不重新补导原始文件。不得调用记忆删除接口，UI 明确说明长期记忆独立。
- [ ] 删除同时保留无正文的已清除消息身份标记，防止 CLI 重连重放旧消息使删除失效；所有新增表仍满足通用元数据规则。持久化会话 capture_generation，在同一写入事务内核验捕获代数。后续服务只使用带代数摄取入口，关闭／删除时取消排队任务；本任务先保证存储层旧代数拒绝。搜索命中使用不会因删除而重新分配给另一条消息的数据库 ID。
- [ ] 测试删除前后搜索、上下文及重开数据库，不残留可搜索正文；注册信息和其他会话历史保持。以十万条合成中文／英文消息验证分页、取消和 UI 非阻塞，记录耗时及样本配置，不用单次计时宣称无限规模可用。
- [ ] 运行完整 Cargo 测试，提交“新增跨会话历史搜索与上下文定位”。

## Task 3：独立开关、宿主路由、历史界面与打包

**Files:** 创建 server.rs／main.rs、switch_contract.rs、DockEventRouter、DockHistoryClient、DockHistoryPage、DockEventRouterTests、Test-History.ps1；修改适配器契约、工程登记和分发脚本。

**Interfaces:** history-v1 协议提供 `history.register`、`history.ingest`、`history.list_sessions`、`history.messages`、`history.search`、`history.context`、`history.delete_session`、`history.status`、`history.set_recording`。只监听当前用户命名管道，不增加 agent 可调用的跨项目历史工具。`RecordingState{enabled:bool,generation:u64}` 独立持久化于配置文件，关闭后提交前校验 generation。

- [ ] 添加四种组合测试：历史开／记忆开，两路均收到事件；历史开／记忆关，仅历史写入；历史关／记忆开，仅记忆收到合规来源事件；两者关，均不写入。历史关闭不禁止本地用户搜索既有记录，重新开启不重放停用期间事件。
- [ ] 添加 Router 测试：history-service 崩溃不阻止记忆事件和终端操作；memory-service 崩溃不阻止历史；历史提交成功才生成数据库来源 ID，失败时保留原生来源 ID 和错误状态。运行测试先看到行为失败。
- [ ] 实现命名管道 ACL、长度 1 MiB 限制、十秒超时、明确 InvalidParams／Disabled／Conflict／Unavailable 错误。独立服务启动失败由历史入口显示，不影响原生终端启动；队列 generation 与删除／关闭协调，跨窗口路由使用原始会话身份。
- [ ] 界面提供项目→agent→会话历史列表，搜索默认当前项目、可明确切换全部，提供角色／时间过滤、分页、命中上下文、采集状态与独立记录开关；删除动作显示范围和与记忆独立的说明。只读展示历史，不把编辑记忆的能力误用于修改原始聊天。
- [ ] 从五个 CLI 适配器规范化事件，不支持的类型显示不可采集；普通终端／SSH 不注册为 agent 聊天来源。消息内容块和 quoted_or_pasted 保留，历史可以保存引用但记忆提炼不得据此认定是用户事实。
- [ ] Test-History.ps1 依次运行本工程 cargo fmt --check、cargo clippy --all-targets -- -D warnings、cargo test、cargo build --release，并检查每步退出码；分发包内置 history-service.exe，启动／退出与应用协调，不要求用户安装数据库服务器。
- [ ] 在真实可采集 CLI 中完成流式、恢复重连、两项目跨会话检索、四种开关组合、删除期间在途事件、服务宕机及重启验收。更新 compatibility 清单的故障隔离项，确保 SSH、分屏和配置功能持续可用；提交“接入独立聊天历史采集与搜索界面”。

## 自查与执行顺序

数据库任务 1—2 可在 workbench 稳定 ID 契约确认后独立完成；任务 3 在 integration 任务 1 验证结构化来源后接入，必须先于整体验收和打包。不开启云端上传，不把聊天历史混同长期记忆，不改变原生 CLI 对历史恢复的要求。没有可靠结构化来源的工具必须报告缺口，不能在验收表中标为采集通过。

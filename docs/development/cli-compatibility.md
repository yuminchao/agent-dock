# 本地 CLI 适配证据

本表记录 Windows 本机只读 `--version` 和 `--help` 的结果，不表示已完成真实会话、模型调用、恢复、记忆注入或聊天历史采集。核查日期为 2026-11-08。启动参数和扩展协议必须按实际客户端版本验证，不能因为命令存在就启用全部能力。

| 客户端 | 本机版本 | 已核实的公开命令入口 | 仍需完成 |
| --- | --- | --- | --- |
| Codex | 0.157.1 | 默认交互入口；`resume [SESSION_ID]`；MCP、插件及 app-server 子命令 | 获取当前原生会话身份；验证交互会话的结构化事件及作用域配置；不能用 `exec` 输出代替 TUI 历史 |
| Claude Code | 2.1.283 | 默认交互入口；`--session-id`、`--resume`、`--settings`、`--mcp-config` | 隔离且不覆盖用户配置的 hooks／MCP 接入；实际事件、增量、去重和恢复测试；`stream-json` 明确仅适用于 `--print` |
| OpenCode | 1.17.11 | 默认 TUI；`--session`、`--continue`、`export`、插件、MCP、ACP 和服务端入口 | 验证交互插件事件与会话身份；不能扫描导入用户既有会话或将 ACP／无头入口冒充原生 TUI |
| Pi | 首期暂缓支持 | 用户于 2026-11-08 确认暂不支持 | 不展示添加选项，不列入首期启动、记忆和历史验收；保留枚举及既有记录兼容 |
| DeepSeek Harness（dsh） | 0.1.5-rc.3 | `--profile`；启动器会将其余参数转交给 profile 应用 | 默认 web 与终端交互要求不符；已安装包的 shipped profiles 不包含 TUI，需核实并接入官方 TUI 组合及恢复协议 |

本机命令来自 npm 全局安装目录；桌面内置 Codex 二进制属于另一个版本来源，不能混用其版本证据。检测版本不访问模型、不读取认证文件、不修改用户配置。

## dsh 官方历史 TUI 路径

进一步核查确认，官方曾提供支持 Windows 的 TUI，后在 2026-08-04 的提交 `10bb9cbf4a22b5095bb9ff04d1425907af8f08af` 中移除。保留完整官方 TUI 的候选源码固定为 `5329bef04d71e003ce07dd978d84dc2c4ab0795b`；其 TUI package 为 private，不能把包名存在当作当前 npm 已发布。见[官方 Windows 支持记录](https://github.com/deepseek-ai/deepseek-harness/blob/master/.agents/notes/archived/feature/2026-07-20-windows-tui-support.md)及[固定版本 TUI 源码](https://github.com/deepseek-ai/deepseek-harness/tree/5329bef04d71e003ce07dd978d84dc2c4ab0795b/packages/ui/tui)。

该固定源码归档已从官方 codeload 下载，SHA256 为 `E715931CFF439F907B1B60D659E976518669EE616DF65D34556D1B31D4135D61`。隔离目录使用 Node 24.10.0、pnpm 11.7.0 与原 lockfile 完成依赖安装，未覆盖用户当前 dsh。历史源码许可证为 BSD 3-Clause，分发时必须保留该版本声明，不能套用当前主分支的许可证。

已在 Windows 运行官方 `apps/cli/tests/tui-keyless-smoke.e2e.ts` 的三项限定 ConPTY 用例：默认 CLI 终端启动；脚本化模型切换、流式回复和问答；不存在的恢复 ID 明确失败。结果为 3 通过、21 未执行。这些测试使用隔离目录和脚本模型，不证明真实模型、有效会话恢复、工作台集成、MCP 或历史采集已完成。测试进程移除真实认证环境变量并关闭该历史版本默认的会话遥测。

固定版本的 `build:lib` 已通过，built 入口上的上述三项 ConPTY 用例也通过。进一步的有效 `/resume` 用例发现 Windows 的 `process.execve` 平台限制，已通过 `scripts/dsh-windows-resume-compat/` 提供可重放兼容层；修复后的原恢复用例通过，另有五项真实子进程检查及并发验证脚本通过。真实键盘 Ctrl-C 广播仍待端到端验证。不能把旧 TUI 单包混装进本机 `0.1.5-rc.3`，也不能将新版 `--profile` 语义套用到历史 CLI；工作台的恢复入口、MCP、记忆及事件采集仍待接入。

原生检测除版本外，还以有界的 `--help` 命令检查已支持 TUI 的默认交互说明及 `--resume` 参数。Web 启动器、缺少恢复参数或帮助命令失败时不允许添加／新建，已有记录保留。回归测试先复现 Web 被误接受，修复后四项客户端检测用例通过。帮助匹配只表示该固定接口可识别，不能替代来源信任、真实交互或完整记忆能力验证；其他版本需重新验证适配契约。

## 启动与验收边界

- 保留各 CLI 原有的权限、信任、认证与模型设置；适配层不为方便运行而自动增加跳过权限或信任检查的参数。
- 原生终端的启动成功、CLI 的会话恢复、共享记忆和聊天历史是四个独立能力，分别记录真实验证结果与不可用原因。
- 聊天历史仅采集接入后的可信结构化事件，不从 ANSI 屏幕推断用户、助手或工具角色，不默认扫描旧用户会话目录。
- 不支持的恢复参数必须明确阻止或解释，不能改为新建会话后声称恢复成功。dsh 的 TUI 可用性须在启动前检查，不能静默打开浏览器或用 headless 替代。
- 四种客户端均需在专用项目验证新建、恢复、跨项目隔离、开关及采集删除后的旧事件拒绝；本表的帮助命令证据不足以判定上述用例通过。

## 首期代码契约（2026-11-09）

四种 header-only 原生适配器及 Registry 已实现于 TerminalApp/DockAdapters。dsh 使用上述固定官方 0.0.1 隔离 TUI 入口，不使用全局 0.1.5 Web。参数使用数组和独立 cwd；恢复要求精确 nativeId。Codex/Claude/OpenCode 尚无本轮隔离有效恢复证据，resume 能力为 false；正式参数生成机制已保留供验证。

Claude 插件资源可通过 --plugin-dir 加载正式 UserPromptSubmit 钩子，Node 子进程命名管道脚本合成测试通过；工作台可信接收器尚未连接，不能声称用户实际会话已经采集。该钩子没有原生消息 ID，完整助手/工具/流式历史不可用。各工具 MCP、摘要注入、完整结构化历史与运行中更新仍待接入，能力均为 false。详细实现及真实红绿证据见 .superpowers/sdd/2026-11-07-agent-dock-workbench/cli-adapter-contracts-report.md。

## 正式扩展资源与接线进展（2026-11-11）

此前“首期代码契约”描述的是早期阶段，下列证据为后续增量，不替代最终验收。

| 客户端 | 新增实际证据 | 仍不能据此宣称 |
| --- | --- | --- |
| Codex 0.157.1 | 正式 SessionStart MCP hook；隔离真实 CLI 与本地 mock 验证双摘要进入模型请求；helper 9 项测试通过，修复 UTF-8 分块及退出截尾 | MCP 参数是用户消息来源；原生 transcript 接线、TUI、恢复及完整工作台已验收 |
| Claude Code 2.1.283 | 正式插件、SessionStart additionalContext；临时真实 Memory Store 开／关注入与原生 transcript UUID 消息到真实 HistoryHost，在一个原生集成测试内通过 | Page／ConPTY、全部工具／流式、恢复与 compact 生命周期已经通过 |
| OpenCode 1.17.11 | 正式插件与 SDK 快照；JSONC 配置合并；8 项 Node 测试及真实 CLI 本地 mock 验证 user／assistant／tool 事件 | 完整工作台、恢复、两服务联合及所有事件零丢失已经通过 |
| dsh 固定官方 TUI | Cordis 插件、开场 assemble；4 项 Node 测试和脚本化 ConPTY 消息源验证通过 | 当前 Web 发行版支持终端交互；公共宿主与两服务的完整验收已经通过 |

长期记忆由 Agent Dock 统一管理个人／项目 Markdown 文件，通过各 CLI 正式机制接入；不分别以 AGENTS.md 或 CLAUDE.md 作为跨工具共享记忆库。SQLite 聊天记录独立保存。公共 source 的批量消息、删除、关闭后重开和延迟事件边界仍在补充实现及独立审查，能力声明继续按分项实际证据控制。

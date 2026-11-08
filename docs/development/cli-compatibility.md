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

后续先隔离构建整个固定版本及其 lockfile，以原 CLI 默认 TUI／`--resume` 入口验证，保留目标项目 cwd 和独立配置目录。不能把旧 TUI 单包混装进本机 `0.1.5-rc.3`，也不能将新版 `--profile` 语义套用到历史 CLI。此路径已确认存在源码及组合，但依赖安装、构建、PTY 交互、恢复、MCP 和事件采集仍未验证。

## 启动与验收边界

- 保留各 CLI 原有的权限、信任、认证与模型设置；适配层不为方便运行而自动增加跳过权限或信任检查的参数。
- 原生终端的启动成功、CLI 的会话恢复、共享记忆和聊天历史是四个独立能力，分别记录真实验证结果与不可用原因。
- 聊天历史仅采集接入后的可信结构化事件，不从 ANSI 屏幕推断用户、助手或工具角色，不默认扫描旧用户会话目录。
- 不支持的恢复参数必须明确阻止或解释，不能改为新建会话后声称恢复成功。dsh 的 TUI 可用性须在启动前检查，不能静默打开浏览器或用 headless 替代。
- 四种客户端均需在专用项目验证新建、恢复、跨项目隔离、开关及采集删除后的旧事件拒绝；本表的帮助命令证据不足以判定上述用例通过。

# codex 固定适配契约

固定版本：0.157.1；来源：@openai/codex。

正式来源：https://developers.openai.com/codex/cli/reference/

BuildLaunch 仅返回绝对可执行文件、参数数组及 cwd。恢复传入明确 nativeId；不会使用最近会话。宿主仍需检测实际包来源与版本；路径存在不代表来源可信。

恢复参数机制已由帮助确认；除 dsh 外，隔离原生恢复尚未完成，因此 resume 能力为 false。

会话 MCP 记忆桥由原生宿主提供；这里只维护固定版本的支持资源。`opening-config.mjs` 构造正式 `mcp_tool` SessionStart hook，`hook-mcp.mjs` 仅允许只读开场，不接受模型提交的 UserPromptSubmit/Stop 历史事件。

`node --test src/agent-dock/adapters/codex/source.test.mjs` 验证 helper 与安全边界。`node src/agent-dock/adapters/codex/local-mock-probe.mjs <绝对 codex.exe>` 使用独立官方 CODEX_HOME 和127.0.0.1 mock验证真实CLI的开场注入及显式 transcript_path；exec 仅用于测试，不作为产品 TUI 入口。

完整历史应由宿主从正式 hook 明确提供的当前 transcript_path 读取，并校验文件元数据、原生会话、cwd、source时间及游标；不能扫描旧目录或把模型可调用的 MCP 参数当作用户消息。role=user 还必须有 metadata.user_input_order，避免把模型环境上下文误认为用户输入。当前能力文件保守保留 false，等待生产原生宿主与真实交互 TUI 验收。

fixtures 全部合成，不读取用户认证、配置或聊天数据库。

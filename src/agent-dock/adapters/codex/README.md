# codex 固定适配契约

固定版本：0.157.1；来源：@openai/codex。

正式来源：https://developers.openai.com/codex/cli/reference/

BuildLaunch 仅返回绝对可执行文件、参数数组及 cwd。恢复传入明确 nativeId；不会使用最近会话。宿主仍需检测实际包来源与版本；路径存在不代表来源可信。

恢复参数机制已由帮助确认；除 dsh 外，隔离原生恢复尚未完成，因此 resume 能力为 false。

记忆 MCP 会话桥及可信事件接收器尚未接通，read/write/opening/liveRefresh/structuredTranscript 均为 false。

fixtures 全部合成，不读取用户认证、配置或聊天数据库。

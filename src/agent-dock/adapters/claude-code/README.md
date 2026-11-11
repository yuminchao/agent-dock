# claude-code 固定适配契约

固定版本：2.1.283；来源：@anthropic-ai/claude-code。

正式来源：https://code.claude.com/docs/en/hooks

BuildLaunch 仅返回绝对可执行文件、参数数组及 cwd。恢复传入明确 nativeId；不会使用最近会话。宿主仍需检测实际包来源与版本；路径存在不代表来源可信。

恢复参数机制已由帮助确认；除 dsh 外，隔离原生恢复尚未完成，因此 resume 能力为 false。

记忆 MCP 会话桥及可信事件接收器尚未接通，read/write/opening/liveRefresh/structuredTranscript 均为 false。

fixtures 全部合成，不读取用户认证、配置或聊天数据库。

## 本地扩展入口

通过原生交互参数 `--plugin-dir <本目录绝对路径>` 加载正式插件。无需安装到用户全局配置。hooks/hooks.json 使用官方 UserPromptSubmit command hook；脚本仅向宿主 AGENT_DOCK_EVENT_PIPE 转发有界官方载荷。当前工作台尚未提供可信接收器，因此普通加载插件不会采集或注入内容。

命名管道前缀不是认证边界；后续宿主必须设置 ACL、绑定子进程和作用域，并在接收时提供 EventBindings 与顺序。不得直接接受 CLI 载荷中的项目/会话身份。该钩子只说明提交动作，不能证明模型已接受或完成轮次，不支持完整助手/工具历史。quoted_or_pasted 未知时保守标 true。

本地脚本验证：node --test hooks/forward.test.cjs（2 通过）。该测试不启动真实 Claude、不访问用户模型。

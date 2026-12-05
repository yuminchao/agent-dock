# dsh 固定适配契约

固定版本：0.0.1；来源：deepseek-ai/deepseek-harness@5329bef04d71e003ce07dd978d84dc2c4ab0795b。

正式来源：https://github.com/deepseek-ai/deepseek-harness/tree/5329bef04d71e003ce07dd978d84dc2c4ab0795b

BuildLaunch 仅返回绝对可执行文件、参数数组及 cwd。恢复传入明确 nativeId；不会使用最近会话。宿主仍需检测实际包来源与版本；路径存在不代表来源可信。

恢复参数机制已由帮助确认；除 dsh 外，隔离原生恢复尚未完成，因此 resume 能力为 false。

记忆 MCP 会话桥及可信事件接收器尚未接通，read/write/opening/liveRefresh/structuredTranscript 均为 false。

fixtures 全部合成，不读取用户认证、配置或聊天数据库。

## 原生目录只读发现

`session-catalog.mjs` 使用 Node.js 24 的 `node:zlib` Zstandard 支持，读取 `$DSH_HOME/sessions` 下真实日志的独立首帧。该首帧布局依据官方 `packages/session/session-persistence-jsonl/src/index.ts` 的 `readFirstZstdLine` 和 `format.ts` 的会话头契约；不解压后续正文帧。按首帧 `cwd` 的规范路径精确限定项目，保留完整原生 `id`，排除子代理。

标题来自 `storages/session_projcache/sessions/<id>.json`，只有 `createdAt`、`cwd`、`formatVersion` 全部匹配真实日志头时才使用，避免把同 ID 的旧生命周期缓存当成当前会话。缓存缺失或不匹配时显示原生 ID。缺少 Node.js 24、帮助脚本、首帧损坏或扫描超时均返回明确错误；不启动模型，不创建或修复原生日志。适配较旧客户端时，标题缓存格式不兼容可退回显示 ID。

验证：`node --test src/agent-dock/adapters/dsh/session-catalog.test.mjs` 覆盖真实压缩首帧、项目隔离、后续正文不读取、缓存身份不匹配和损坏首帧。原生目录来源为本机官方安装及源码；恢复参数另外由 `dsh --help` 的 `--resume <session>` 示例验证。

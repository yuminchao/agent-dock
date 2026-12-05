# Codex 新增会话在终端创建前失败

## 现象与根因

用户点击 Codex 加号后出现“无法新建 Agent 会话”，未出现终端。当前本机登记路径为 npm 的 `codex.cmd`。

启动准备为 Codex 增加带双引号的 TOML/MCP 配置参数，而批处理启动路径明确拒绝嵌套引号，抛出 `Batch arguments require native executable`。异常发生在创建终端之前，原通用提示没有区分失败阶段。

本机真实安装的 `@openai/codex/bin/codex.js` 明确通过 `@openai/codex-win32-x64` 可选包寻找 `vendor/x86_64-pc-windows-msvc/bin/codex.exe`。本次验证该原生程序存在并能完成版本检测。

## 修复

- 解析被识别为官方 npm Codex shim 的入口后，检查固定的嵌套可选包、根可选包及旧版 vendor 路径，优先返回原生 `codex.exe`。
- 仍执行原生目标版本验证，不解析或执行批处理正文，不放宽批处理参数转义限制。其他 Agent 类型不应用 Codex 解析。
- 已有客户端登记保留原始路径，新建与恢复启动时使用探测的原生路径；布局恢复将原始登记和运行路径分开，保留原有身份校验。
- 新增失败阶段和错误码提示；无法找到原生目标时，批处理参数拒绝会给出选择原生可执行文件的明确原因。

## 验证证据

- `CodexNpmShimResolvesNativeExecutable` 修复前失败，见 `obj/codex-launch-red.log`。
- 客户端检测 5、存储 24、适配器 8、布局 13，共 50 项测试通过。
- 显式启用的 `LocalCodexNpmLaunchPreparation` 使用本机真实 shim 和运行目录：原始 Prepare 触发同一条批处理参数异常；修复后的 Probe 验证原生版本成功，再次 Prepare 成功生成启动脚本。此验证不启动交互会话、不连接模型、不修改用户配置。
- 本机准备验证 1/1 通过，记录 `obj/codex-launch-smoke.log`。应用 DLL 构建通过，见 `obj/codex-launch-dll-build.log`。独立审查发现的布局身份路径比较问题已修正，复查未发现新的重要问题。

完整修复版目录为 `E:\java\agent-dock-builds\agent-area-codexfix-20261115-233717`，运行 DLL 与编译输出一致，包含匹配 PDB。未覆盖用户已有版本，也没有修改用户 Agent 登记文件。尚未人工点击完整应用验证交互 CLI 启动。

# Windows `/resume` 兼容层

上游固定版本：deepseek-ai/deepseek-harness `5329bef04d71e003ce07dd978d84dc2c4ab0795b`。
源文件及修改版按 BSD-3-Clause 再分发，完整版权和许可见 LICENSE.deepseek。此兼容层仅作本地实验，不提交上游。

在任意盘符的固定源码根目录安装 frozen 依赖后，从本目录执行：

```powershell
node apply.mjs E:/path/to/deepseek-harness-5329bef04d71e003ce07dd978d84dc2c4ab0795b
```

脚本先检查全部源文件的 SHA-256（统一 LF），才写入完整替换文件；未知修改拒绝覆盖，重复应用安全。manifest.json 记录原始和替换摘要。已在原始 zip 的 tui.ts 上验证首次和重复重放。然后在源码根目录构建：

```powershell
pnpm exec tsc -b apps/cli
pnpm exec tsdown --config apps/cli/tsdown.config.ts --cwd apps/cli
```

请在启动测试的进程环境中移除所有真实 key/token/password/secret/credential 变量，设置 DSH_TELEMETRY_DISABLED=1。聚焦原始官方 built 用例：

```powershell
$env:DSH_EXAMPLE_MODE='lib'
pnpm exec vitest run --config vitest.e2e.config.ts apps/cli/tests/tui-keyless-smoke.e2e.ts -t 'exec-replaces the TUI for /resume'
node /path/to/this/check.mjs E:/path/to/deepseek-harness-5329bef04d71e003ce07dd978d84dc2c4ab0795b
```

官方用例使用隔离 DSH_HOME 和 scripted provider。check.mjs 自建隔离目录并再次过滤秘密变量，验证实际子进程的退出码、参数、cwd、环境、启动失败、取消退出码与 SIGTERM 转发；没有调用模型。

Windows 在旧应用释放终端后用无 shell 的 spawn 继承终端、cwd 与环境。父进程等待子进程退出，保持退出码；共享控制台 Ctrl-C 留给子进程处理，父进程不重复转发而打断其终端清理。父进程 SIGTERM 则结束整个已创建的恢复子树，并等待系统工具完成清理。POSIX 继续使用 execve。取消测试通过程序发出父进程 SIGINT 并让子进程以 130 结束，未模拟 OS 控制台广播；真实键盘 Ctrl-C 的端到端行为仍由终端/TUI 负责。

## 终止与并发验证

Windows 父进程的 SIGTERM 分支用系统 taskkill.exe `/PID <本次child.pid> /T /F` 结束整个恢复子树，禁用 shell；必须等工具结束才退出，避免中间进程先 exit 使清理中断。真实 A→B→C 用例已确认 B/C 均消失。检查脚本 runner 改放唯一临时 home，新增 check-ownership.mjs 验证同源根并发运行和已有同名文件保留：

```powershell
node /path/to/this/check-ownership.mjs E:/path/to/fixed-source-root
```

check.mjs 共 5 项通过，并发验证脚本通过；真实键盘 Ctrl-C 广播仍待端到端验证。

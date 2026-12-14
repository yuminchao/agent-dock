# Agent Dock 远程会话同步与服务端实施计划（v0.1.18）

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 新建基于 Node.js/TypeScript 的 `E:\java\agent-dock-server` 单容器服务（接入 `ymc-pub` SSO 并支持多台 Windows Agent Dock 接入与手机端实时终端查看/回复），并在 `E:\java\agent-dock` 客户端新增远程同步配置、开关、终端输出采集与输入注入能力，最终以 Docker Compose + Nginx 部署到 CentOS 8。

**Architecture:** 服务端采用单容器 Node.js + TypeScript（Express + `ws` + Vite/`xterm.js` 静态前端），纯内存维护多设备在线会话表与每会话 256KB 环形输出缓冲，浏览器鉴权实时请求内网 `ymc-pub-backend:8090/api/auth/status` 校验 `ymc_pub_session` Cookie；Windows 客户端基于原生 `WinHTTP WebSocket API` 实现进程级单例 `DockRemoteSync`，复用 `ControlCore::_connectionOutputHandler`、`TermControl::ReadEntireBuffer()` 与 `TermControl::SendInput()` 完成双向同步，密钥存入 Windows 凭据管理器。

**Tech Stack:** Node.js 22/24, TypeScript, Express, `ws`, Vitest, Vite, `@xterm/xterm`, Docker Compose, Nginx; Windows C++/WinRT, WinUI 2.8, WinHTTP WebSocket API (`winhttp.lib`), Windows Credential Manager (`wincred.h`).

**Spec:** [2026-12-13-remote-session-sync-design.md](file:///E:/java/agent-dock/docs/superpowers/specs/2026-12-13-remote-session-sync-design.md)（Trilium：`知识库 / agent-dock / 设计 / 20261213-v0.1.18-远程会话同步与服务端设计`，noteId `YOzztiTq5pp8`）

## Global Constraints

- **双仓库与分支基线**：`E:\java\agent-dock` 必须从 `ownrepo/master` 创建独立开发分支，保留既有未提交改动与用户数据；`E:\java\agent-dock-server` 初始化为独立 Git 仓库。
- **Git 提交规范**：提交消息必须匹配 `^\d{14} (feat|fix) .+$`（14 位本地时间 `yyyyMMddHHmmss` + `feat|fix` + 中文一句话总结）；禁止 `Co-authored-by` 署名 AI。
- **零新增 C++ 第三方依赖**：`E:\java\agent-dock` 网络层仅使用 Windows 原生 `WinHTTP WebSocket API`（`winhttp.lib`）与 `wincred.h`。
- **凭据安全**：接入密钥保存在 Windows 凭据管理器（目标名 `AgentDock/RemoteSync/Token`），严禁写入 `dock-settings.json` 明文；客户端与服务端所有日志严禁打印 `token` 或 `ymc_pub_session` 原值。
- **不干扰本地终端**：同步开关关闭时零外连、零终端输出拷贝开销；禁止从手机端向本地 Windows Terminal 发送 `resize`。
- **SSO Fail-Closed**：浏览器端所有受保护 HTTP 接口与 WebSocket 握手均须实时校验 `SSO_VERIFY_URL`，超时或异常一律拒绝；在线 WS 每 60s 定期复核且收到 `input` 距上次校验超过 10s 时即时复核，失效发 `auth_expired` 并以 `4401` 关闭。
- **纯内存无数据库**：服务端不引入任何数据库，每会话内存环形缓冲默认 `262144` 字节（256KB），远端 `input` 单帧上限 `65536` 字节（64KB）。
- **代码注释规范**：复杂方法、含外部调用的方法及头文件/接口声明须加中文 Google 风格 docstring（含 Args、Returns、Raises）。

## Review Focus

1. **UTF-8 多字节字符（中文/Emoji）在 256KB 环形缓冲截断边界被劈成半个字符**：截断头部时必须跳过 UTF-8 续字节（`0x80..0xBF`），避免手机端首帧开头出现乱码 ``（由 Task 3 与 Task 9 测试固定）。
2. **`ymc-pub-backend` SSO 校验接口超时、连接失败或返回 5xx/非 JSON**：服务端必须 fail-closed 拒绝（HTTP 401 / WS 拒绝升级 / 在线 WS 触发 `auth_expired` + `4401`），不得放行或未捕获异常崩溃（由 Task 2 与 Task 4 测试固定）。
3. **同台 Windows 电脑启动第二个 Agent Dock 进程（相同 `deviceId`）**：服务端接管新连接并以 `4001` 关闭旧连接；旧客户端收到 `4001` 后必须停止自动重连，防止两进程无限互踢死循环（由 Task 3 与 Task 9 测试固定）。
4. **浏览器发送超过 64KB 的 `input` 帧，或向已离线设备/已关闭 `sessionId` 发送输入**：服务端拒绝超大帧且对离线目标安全忽略不崩溃；客户端对已关闭会话静默忽略并触发 `sessions_sync` 校准（由 Task 3 与 Task 9 测试固定）。
5. **用户填写带尾斜杠/不同协议的 `serverUrl`（如 `https://ymc.pub:8080/dock/`、`http://127.0.0.1:3080/dock`）或密钥为空时打开开关**：客户端必须规范化为正确 WS 地址，空密钥或非法 URL 时拒绝建连并输出清晰状态，且日志无明文密钥（由 Task 7 与 Task 9 测试固定）。

---

## 文件结构总览

### 仓库一：`E:\java\agent-dock-server`（新建）
- `package.json`, `tsconfig.json`, `vitest.config.ts`：单仓库脚本与 TypeScript 配置
- `server/src/config.ts`：环境变量读取、默认值与合法性校验
- `server/src/protocol.ts`：Agent/Browser JSON 帧类型定义与解析校验
- `server/src/auth.ts`：常量时间 Bearer Token 校验、`ymc_pub_session` Cookie 提取与 `SSO_VERIFY_URL` 实时校验
- `server/src/hub.ts`：UTF-8 安全环形缓冲、多设备/多会话内存注册表、同 `deviceId` 顶替（`4001`）、订阅与输入路由
- `server/src/index.ts`：Express HTTP 接口、静态资源托管、`/ws/agent` 与 `/ws/browser` Upgrade 鉴权、定期 SSO 复核与优雅退出
- `web/`：Vite + TypeScript + `@xterm/xterm` 移动端 SPA（SSO 登录跳转、设备/会话抽屉、按本地 `cols` 渲染、字号缩放、快捷按键条、软键盘适配输入栏）
- `Dockerfile`, `docker-compose.yml`, `.env.example`, `deploy/nginx-dock.conf.example`：CentOS 8 容器化与 Nginx 反代配置

### 仓库二：`E:\java\agent-dock`（现有）
- `src/cascadia/TerminalControl/ControlCore.h`, `ControlCore.cpp`, `TermControl.idl`, `TermControl.h`, `TermControl.cpp`：新增 `TerminalOutput` 事件（无订阅者零开销）
- `src/cascadia/TerminalApp/DockSettings.h`：新增 `DockRemoteSyncSettings`（`enabled`, `serverUrl`, `deviceName`, `deviceId`）及 JSONC 读写
- `src/cascadia/TerminalApp/DockRemoteSyncCredentials.h`：基于 Windows 凭据管理器（`AgentDock/RemoteSync/Token`）读写/清除接入密钥
- `src/cascadia/TerminalApp/DockRemoteSync.h`, `DockRemoteSync.cpp`：进程级单例同步引擎（WinHTTP WebSocket、URL 规范化、输出节流合并、本地 256KB UTF-8 安全环形缓冲、指数退避重连、`401`/`4001` 停重试、30s 心跳、跨窗口会话聚合与输入路由）
- `src/cascadia/TerminalApp/DockWorkbenchServices.h`, `DockWorkbenchServices.cpp`：托管进程级 `DockRemoteSync` 实例
- `src/cascadia/TerminalApp/DockSidebar.xaml`, `DockSidebar.h`, `DockSidebar.cpp`, `TerminalPage.Dock.cpp`：「设置与工具」新增「远程同步」页面、活跃会话挂接/首帧 `ReadEntireBuffer()` 快照、远端输入路由至 `SendInput`
- `src/cascadia/TerminalApp/TerminalAppLib.vcxproj`：注册新增头文件/源文件并链接 `winhttp.lib`
- `tools/agent-dock/Test-RemoteSync.ps1` + C++ 单元测试：验证配置、凭据、URL 规范化、环形缓冲与状态机

---

## 第一部分：`E:\java\agent-dock-server` 服务端与前端

### Task 1: 初始化 `agent-dock-server` 仓库、配置与协议模块

**Files:**
- Create: `E:\java\agent-dock-server\package.json`
- Create: `E:\java\agent-dock-server\tsconfig.json`
- Create: `E:\java\agent-dock-server\vitest.config.ts`
- Create: `E:\java\agent-dock-server\.gitignore`
- Create: `E:\java\agent-dock-server\server\src\config.ts`
- Create: `E:\java\agent-dock-server\server\src\protocol.ts`
- Test: `E:\java\agent-dock-server\server\test\config-protocol.test.ts`

**Interfaces:**
- Consumes: Node.js 22+ runtime, `process.env`
- Produces:
  - `ServerConfig` & `loadConfig(env?: NodeJS.ProcessEnv): ServerConfig`（含 `port`, `basePath`, `agentSyncToken`, `ssoVerifyUrl`, `ssoLoginUrl`, `sessionBufferBytes`, `ssoTimeoutMs`, `ssoDevBypass`）
  - `AgentMessage` (`hello` | `sessions_sync` | `session_snapshot` | `output` | `ping`)、`BrowserMessage` (`subscribe` | `unsubscribe` | `input`)、`SessionMeta`、`DeviceSummary`
  - `parseAgentMessage(raw: string): AgentMessage | null`
  - `parseBrowserMessage(raw: string, maxInputBytes?: number): BrowserMessage | null`

- [ ] **Step 1: 初始化 Git 仓库与依赖清单**

在 `E:\java\agent-dock-server` 执行 `git init`，创建 `package.json`（依赖 `express`, `ws`；开发依赖 `typescript`, `tsx`, `vitest`, `@types/node`, `@types/express`, `@types/ws`）、`tsconfig.json`、`vitest.config.ts`、`.gitignore`，执行 `npm install`。

- [ ] **Step 2: 编写配置与协议的失败测试**

在 `server/test/config-protocol.test.ts` 编写测试：
```ts
describe("loadConfig", () => {
  it("normalizes basePath and applies spec defaults", () => {
    const cfg = loadConfig({ AGENT_SYNC_TOKEN: "secret-token-123" });
    expect(cfg.port).toBe(3080);
    expect(cfg.basePath).toBe("/dock");
    expect(cfg.ssoVerifyUrl).toBe("http://ymc-pub-backend:8090/api/auth/status");
    expect(cfg.ssoLoginUrl).toBe("/pub/login");
    expect(cfg.sessionBufferBytes).toBe(262144);
  });
  it("throws when AGENT_SYNC_TOKEN is missing", () => {
    expect(() => loadConfig({})).toThrow(/AGENT_SYNC_TOKEN/);
  });
});

describe("parseBrowserMessage", () => {
  it("rejects input frame larger than 64KB", () => {
    const raw = JSON.stringify({ type: "input", deviceId: "d1", sessionId: "s1", data: "a".repeat(65537) });
    expect(parseBrowserMessage(raw, 65536)).toBeNull();
  });
});
```

- [ ] **Step 3: 运行测试确认失败**

Run: `npm test -- server/test/config-protocol.test.ts`
Expected: FAIL（模块不存在）

- [ ] **Step 4: 实现 `server/src/config.ts` 与 `server/src/protocol.ts`**

实现 `loadConfig`（去除 `BASE_PATH` 尾斜杠、强制非空 `AGENT_SYNC_TOKEN`、解析正整数 `PORT` 与 `SESSION_BUFFER_BYTES`）与 `parseAgentMessage` / `parseBrowserMessage`（严格字段类型校验与 `Buffer.byteLength(data, "utf8") <= 65536` 校验）。

- [ ] **Step 5: 运行测试确认通过并提交**

Run: `npm test -- server/test/config-protocol.test.ts`
Expected: PASS
Commit: `git commit -m "<yyyyMMddHHmmss> feat 初始化服务端配置与协议解析模块"`

---

### Task 2: SSO 实时校验与 Agent Token 鉴权模块

**Files:**
- Create: `E:\java\agent-dock-server\server\src\auth.ts`
- Test: `E:\java\agent-dock-server\server\test\auth.test.ts`

**Interfaces:**
- Consumes: `ServerConfig`（from Task 1）
- Produces:
  - `extractCookieValue(cookieHeader: string | undefined, name: string): string | null`
  - `verifyAgentToken(authHeader: string | undefined, expectedToken: string): boolean`（使用 `crypto.timingSafeEqual`）
  - `verifySsoSession(cookieHeader: string | undefined, config: Pick<ServerConfig, "ssoVerifyUrl" | "ssoTimeoutMs" | "ssoDevBypass">, fetchImpl?: typeof fetch): Promise<boolean>`

- [ ] **Step 1: 编写鉴权与 fail-closed 失败测试**

在 `server/test/auth.test.ts` 覆盖：
- `verifyAgentToken`：正确 Bearer token 返回 `true`；错误长度/错误值/缺失 header 返回 `false`；
- `extractCookieValue`：从多 Cookie 头准确提取 `ymc_pub_session`；
- `verifySsoSession`：
  - 上游返回 `200 {"authenticated":true}` → `true`；
  - 上游返回 `200 {"authenticated":false}` → `false`；
  - 无 `ymc_pub_session` Cookie → 不发请求直接 `false`；
  - **Review Focus #2**：上游超时（`AbortError`）、返回 `502` 或返回非 JSON 文本 → 一律 fail-closed 返回 `false` 且不抛未捕获异常。

- [ ] **Step 2: 运行测试确认失败**

Run: `npm test -- server/test/auth.test.ts`
Expected: FAIL

- [ ] **Step 3: 实现 `server/src/auth.ts`**

使用 `crypto.timingSafeEqual`（先比较 SHA-256 摘要或等长 buffer 防止长度时序侧信道）；`verifySsoSession` 使用 `AbortController` 实施 `ssoTimeoutMs`（默认 3000ms）超时，透传 `Cookie: ymc_pub_session=<val>`，任何非 200 / JSON 异常 / 超时均返回 `false`。

- [ ] **Step 4: 运行测试确认通过并提交**

Run: `npm test -- server/test/auth.test.ts`
Expected: PASS
Commit: `git commit -m "<yyyyMMddHHmmss> feat 实现SSO实时校验与Agent密钥鉴权"`

---

### Task 3: 内存多设备/多会话 Hub 与 UTF-8 安全环形缓冲

**Files:**
- Create: `E:\java\agent-dock-server\server\src\hub.ts`
- Test: `E:\java\agent-dock-server\server\test\hub.test.ts`

**Interfaces:**
- Consumes: `SessionMeta`, `DeviceSummary`（from Task 1）
- Produces:
  - `class RingBuffer { constructor(maxBytes: number); append(chunk: Buffer): void; replace(snapshot: Buffer): void; toBuffer(): Buffer; }`
  - `interface SocketPeer { sendJson(payload: unknown): void; close(code?: number, reason?: string): void; }`
  - `class SessionHub`:
    - `registerAgent(peer: SocketPeer, deviceId: string, deviceName: string, appVersion: string): void`
    - `unregisterAgent(peer: SocketPeer): void`
    - `syncSessions(peer: SocketPeer, sessions: SessionMeta[]): void`
    - `applySnapshot(peer: SocketPeer, sessionId: string, cols: number, rows: number, data: Buffer): void`
    - `appendOutput(peer: SocketPeer, sessionId: string, data: Buffer): void`
    - `registerBrowser(peer: SocketPeer): void`
    - `unregisterBrowser(peer: SocketPeer): void`
    - `subscribeBrowser(peer: SocketPeer, deviceId: string, sessionId: string): void`
    - `unsubscribeBrowser(peer: SocketPeer): void`
    - `forwardInput(deviceId: string, sessionId: string, data: string): boolean`
    - `listDevices(): DeviceSummary[]`

- [ ] **Step 1: 编写环形缓冲与 Hub 路由失败测试**

在 `server/test/hub.test.ts` 覆盖：
- **Review Focus #1**：向容量 10 字节的 `RingBuffer` 写入 `"A你好世界"`（UTF-8 多字节中文），验证截断后 `toBuffer().toString("utf8")` 不包含替代字符 `\uFFFD` 且保留完整尾部字符；
- **Review Focus #3**：同 `deviceId` 的第二个 Agent 注册时，旧 `peer.close(4001, ...)` 被调用，且新 `peer` 接管设备；旧 `peer` 随后触发 `unregisterAgent` 不得误删新连接；
- 多台设备同时在线时 `listDevices()` 按设备聚合返回，浏览器 `subscribeBrowser` 立即收到 `snapshot`，后续 `appendOutput` 仅推送给订阅该会话的浏览器；
- **Review Focus #4**：`forwardInput` 指向离线设备或不存在的 `sessionId` 返回 `false` 且不抛异常；会话从 `syncSessions` 移除时，向已订阅浏览器发送 `session_closed`。

- [ ] **Step 2: 运行测试确认失败**

Run: `npm test -- server/test/hub.test.ts`
Expected: FAIL

- [ ] **Step 3: 实现 `server/src/hub.ts`**

实现 `RingBuffer`（超过 `maxBytes` 时裁切头部并向前跳过所有 UTF-8 续字节 `(byte & 0xc0) === 0x80`）与 `SessionHub`（纯内存 `Map`，设备离线自动清理其会话并向所有在线浏览器广播 `devices_updated`）。

- [ ] **Step 4: 运行测试确认通过并提交**

Run: `npm test -- server/test/hub.test.ts`
Expected: PASS
Commit: `git commit -m "<yyyyMMddHHmmss> feat 实现内存多设备会话Hub与UTF8环形缓冲"`

---

### Task 4: HTTP/WS 服务入口与端到端集成测试

**Files:**
- Create: `E:\java\agent-dock-server\server\src\index.ts`
- Test: `E:\java\agent-dock-server\server\test\server.integration.test.ts`

**Interfaces:**
- Consumes: `loadConfig`, `parseAgentMessage`, `parseBrowserMessage`（Task 1）；`verifyAgentToken`, `verifySsoSession`（Task 2）；`SessionHub`（Task 3）
- Produces:
  - `createAppServer(config: ServerConfig, options?: { fetchImpl?: typeof fetch; ssoRevalidateIntervalMs?: number; inputRevalidateThrottleMs?: number; staticDir?: string }): { server: http.Server; hub: SessionHub; close: () => Promise<void> }`

- [ ] **Step 1: 编写真实本地 HTTP/WS 集成测试**

在 `server/test/server.integration.test.ts` 启动真实 HTTP + WS 服务器与本地 Mock SSO HTTP 服务，验证：
- `GET /dock/api/health` 返回 `200 {"ok":true}`；
- `GET /dock/api/devices` 无 Cookie 返回 `401`，带有效 `ymc_pub_session` 返回 `200`；
- `WS /dock/ws/agent` 错误 token 升级被拒（`401`）；正确 token 建立连接、发送 `hello` + `sessions_sync` + `output`；
- `WS /dock/ws/browser` 带有效 Cookie 升级成功、收到 `devices_updated`、发送 `subscribe` 收到 `snapshot`、发送 `input` 被转发到 Agent WS 连接；
- **Review Focus #2**：Mock SSO 切为 `authenticated: false` 或 `500` 后，浏览器发送 `input` 触发即时复核，收到 `auth_expired` 且连接以 `4401` 关闭，Agent 侧不收到该 `input`；
- Agent `ping` 收到 `pong`；错误 JSON 帧不导致服务崩溃。

- [ ] **Step 2: 运行测试确认失败**

Run: `npm test -- server/test/server.integration.test.ts`
Expected: FAIL

- [ ] **Step 3: 实现 `server/src/index.ts`**

实现 Express 路由挂载在 `config.basePath`、`http.Server` 手动处理 `upgrade` 事件（区分 `${basePath}/ws/agent` 与 `${basePath}/ws/browser`，握手期鉴权失败直接写 `HTTP/1.1 401 Unauthorized\r\n\r\n` 销毁 socket）、浏览器 WS 60s 定期 SSO 复核与 `input` 10s 节流即时复核、静态 SPA 托管与 `SIGTERM`/`SIGINT` 优雅退出。

- [ ] **Step 4: 运行全套服务端测试确认通过并提交**

Run: `npm test`
Expected: ALL PASS
Commit: `git commit -m "<yyyyMMddHHmmss> feat 实现HTTP与WebSocket服务入口及集成测试"`

---

### Task 5: 移动端优先 Web 前端（Vite + TypeScript + `xterm.js`）

**Files:**
- Create: `E:\java\agent-dock-server\web\index.html`
- Create: `E:\java\agent-dock-server\web\vite.config.ts`
- Create: `E:\java\agent-dock-server\web\src\main.ts`
- Create: `E:\java\agent-dock-server\web\src\styles.css`
- Create: `E:\java\agent-dock-server\web\src\api.ts`
- Create: `E:\java\agent-dock-server\web\src\ws.ts`
- Create: `E:\java\agent-dock-server\web\src\ui\terminalView.ts`
- Create: `E:\java\agent-dock-server\web\src\ui\sessionDrawer.ts`
- Create: `E:\java\agent-dock-server\web\src\ui\inputBar.ts`
- Test: `E:\java\agent-dock-server\server\test\web-helpers.test.ts`

**Interfaces:**
- Consumes: `GET <base>/api/auth/status`, `GET <base>/api/devices`, `WS <base>/ws/browser`（from Task 4）
- Produces: 构建输出 `E:\java\agent-dock-server\dist\web\`（供 `server/src/index.ts` 托管）；快捷按键序列映射表（`Enter`→`\r`, `Esc`→`\x1b`, `Ctrl+C`→`\x03`, `Tab`→`\t`, `↑`→`\x1b[A`, `↓`→`\x1b[B`, `y`→`y\r`, `n`→`n\r`）

- [ ] **Step 1: 安装前端依赖并配置 Vite（`base: './'` 适配任意 `BASE_PATH`）**

安装 `vite`, `@xterm/xterm`，在 `web/vite.config.ts` 配置 `base: "./"`、`build.outDir: "../dist/web"`。

- [ ] **Step 2: 编写前端核心辅助逻辑单元测试**

在 `server/test/web-helpers.test.ts` 测试：SSO 回跳 URL 构造（仅站内路径）、Base64 UTF-8 解码（含中文/Emoji）、快捷按键映射表、输入框提交自动追加 `\r` 与可选不追加回车模式。

- [ ] **Step 3: 实现移动端 SPA 界面与交互**

- `api.ts`：启动时调用 `./api/auth/status`，`authenticated === false` 立即跳 `${loginUrl}?redirect=${encodeURIComponent(location.pathname + location.search)}`；
- `ws.ts`：连接 `./ws/browser`（自动匹配 `ws:`/`wss:`），断线指数退避重连，收到 `auth_expired` 提示并跳转登录；
- `terminalView.ts`：封装 `Terminal`（`@xterm/xterm`），收到 `snapshot` 时按服务端下发的本地 `cols`/`rows` 调整前端 xterm 尺寸并 `reset()` + `write()`，**绝不向上游发送任何 resize**；提供 `A-`/`A+` 字号调节与横向滚动容器；
- `sessionDrawer.ts`：按「Windows 设备（在线状态） → 工作区 → 活跃会话」分组展示，支持一键切换，设备/会话离线时展示离线提示并禁用输入；
- `inputBar.ts`：横向可滚动快捷按键条 + 多行输入栏 + 发送按钮，监听 `window.visualViewport` 实时调整主容器高度适配手机软键盘。

- [ ] **Step 4: 执行前端构建与测试并提交**

Run: `npm run build && npm test`
Expected: `dist/web/index.html` 生成成功，测试全部 PASS
Commit: `git commit -m "<yyyyMMddHHmmss> feat 实现移动端xterm终端与SSO前端页面"`

---

### Task 6: Docker 多阶段构建、Docker Compose 与 Nginx 反代模板

**Files:**
- Create: `E:\java\agent-dock-server\Dockerfile`
- Create: `E:\java\agent-dock-server\docker-compose.yml`
- Create: `E:\java\agent-dock-server\.env.example`
- Create: `E:\java\agent-dock-server\deploy\nginx-dock.conf.example`
- Create: `E:\java\agent-dock-server\README.md`

**Interfaces:**
- Consumes: `npm run build` 产出 `dist/server/` 与 `dist/web/`
- Produces: 可在 CentOS 8 直接 `docker compose up -d --build` 的容器编排与 Nginx `/dock/` + `/dock/ws/` 反代片段

- [ ] **Step 1: 编写 `Dockerfile`（Node 22 Alpine 多阶段构建）**

Stage 1 构建后端 TS 与前端 Vite 静态资源；Stage 2 仅保留 `node_modules`（`--omit=dev`）与 `dist/`，配置 `HEALTHCHECK` 请求 `http://127.0.0.1:3080/dock/api/health`。

- [ ] **Step 2: 编写 `docker-compose.yml`、`.env.example` 与 `deploy/nginx-dock.conf.example`**

- `docker-compose.yml` 加入外部共享网络（通过 `EXTERNAL_NETWORK` 环境变量配置，默认对接 `ymc-pub` 与 `nginx-custom` 所在网络），仅 `expose: ["3080"]`，配置 `restart: unless-stopped`；
- `nginx-dock.conf.example` 包含 `location ^~ /dock/ws/`（`proxy_http_version 1.1`、`Upgrade`、`Connection "upgrade"`、`proxy_read_timeout 3600s`）与 `location ^~ /dock/`。

- [ ] **Step 3: 本地冒烟验证构建产物可独立运行并提交**

Run: `$env:AGENT_SYNC_TOKEN='smoke-token'; $env:SSO_DEV_BYPASS='true'; node dist/server/index.js` 并验证 `GET http://127.0.0.1:3080/dock/api/health` 返回 `{"ok":true}` 后停止进程。
Commit: `git commit -m "<yyyyMMddHHmmss> feat 添加Docker容器构建与Nginx反代配置"`

---

## 第二部分：`E:\java\agent-dock` Windows 客户端

> 执行前须先从 `ownrepo/master` 创建独立开发分支（例如 `feat/remote-session-sync`），核对并保留工作区既有未提交改动。

### Task 7: 远程同步配置模型与 Windows 凭据管理

**Files:**
- Modify: `E:\java\agent-dock\src\cascadia\TerminalApp\DockSettings.h`
- Create: `E:\java\agent-dock\src\cascadia\TerminalApp\DockRemoteSyncCredentials.h`
- Modify: `E:\java\agent-dock\src\cascadia\TerminalApp\TerminalAppLib.vcxproj`
- Create/Test: `E:\java\agent-dock\tools\agent-dock\RemoteSyncTests.cpp` & `E:\java\agent-dock\tools\agent-dock\Test-RemoteSync.ps1`

**Interfaces:**
- Consumes: `DockSshCredentials.h` 模式（`CredReadW`/`CredWriteW`/`CredDeleteW`）
- Produces:
  - `struct DockRemoteSyncSettings { bool enabled{ false }; std::wstring serverUrl; std::wstring deviceName; std::wstring deviceId; };`（挂在 `DockSettings::remoteSync`）
  - `namespace agent_dock::remote_sync`:
    - `inline constexpr wchar_t TokenCredentialTarget[] = L"AgentDock/RemoteSync/Token";`
    - `std::optional<std::string> ReadToken();`、`bool HasToken();`、`void SaveToken(std::wstring_view token);`、`void RemoveToken();`
    - `std::optional<std::wstring> NormalizeAgentWsUrl(std::wstring_view rawServerUrl);`
    - `std::wstring EnsureDeviceId(std::wstring_view existing);`

- [ ] **Step 1: 编写配置、凭据与 URL 规范化的失败测试**

在 `tools/agent-dock/RemoteSyncTests.cpp` 测试：
- `DockSettings` 保存并重新解析 `remoteSync` 字段，确认 JSON 文本中不包含任何 `token` 字段；
- **Review Focus #5**：`NormalizeAgentWsUrl` 测试用例：
  - `https://ymc.pub:8080/dock` → `wss://ymc.pub:8080/dock/ws/agent`
  - `https://ymc.pub:8080/dock/` → `wss://ymc.pub:8080/dock/ws/agent`
  - `http://127.0.0.1:3080/dock` → `ws://127.0.0.1:3080/dock/ws/agent`
  - `wss://ymc.pub:8080/dock/ws/agent` → `wss://ymc.pub:8080/dock/ws/agent`
  - 空字符串或非 `http/https/ws/wss` 协议 → `std::nullopt`；
- `EnsureDeviceId` 保留已有非空 ID，空值生成合法 UUID。

- [ ] **Step 2: 运行测试确认失败**

Run: `pwsh -File tools/agent-dock/Test-RemoteSync.ps1`
Expected: FAIL

- [ ] **Step 3: 实现 `DockSettings.h` 扩展与 `DockRemoteSyncCredentials.h`**

在 `DockSettings.h` 增加 `DockRemoteSyncSettings` 序列化/反序列化（保留向后兼容，旧配置文件缺少 `remoteSync` 时默认关闭）；实现 `DockRemoteSyncCredentials.h`（使用 `SecureZeroMemory` 清理临时密钥缓冲）及 URL 规范化函数；在 `TerminalAppLib.vcxproj` 注册新头文件。

- [ ] **Step 4: 运行测试确认通过并提交**

Run: `pwsh -File tools/agent-dock/Test-RemoteSync.ps1`
Expected: PASS
Commit: `git commit -m "<yyyyMMddHHmmss> feat 新增远程同步配置模型与凭据存储"`

---

### Task 8: `ControlCore` / `TermControl` 透出原始终端输出事件

**Files:**
- Modify: `E:\java\agent-dock\src\cascadia\TerminalControl\ControlCore.h`
- Modify: `E:\java\agent-dock\src\cascadia\TerminalControl\ControlCore.cpp:2400-2427`
- Modify: `E:\java\agent-dock\src\cascadia\TerminalControl\TermControl.idl`
- Modify: `E:\java\agent-dock\src\cascadia\TerminalControl\TermControl.h`
- Modify: `E:\java\agent-dock\src\cascadia\TerminalControl\TermControl.cpp`

**Interfaces:**
- Consumes: `ControlCore::_connectionOutputHandler(winrt::array_view<const char16_t> str)`
- Produces:
  - `ControlCore` 事件：`til::event<winrt::Windows::Foundation::TypedEventHandler<ControlCore, hstring>> TerminalOutput;`
  - `TermControl.idl` 事件：`event Windows.Foundation.TypedEventHandler<Object, String> TerminalOutput;`

- [ ] **Step 1: 在 `ControlCore` 与 `TermControl` 新增 `TerminalOutput` 事件**

- 在 `ControlCore::_connectionOutputHandler` 写入 `_terminal->Write(...)` 之后，**仅当 `TerminalOutput` 有订阅者（`static_cast<bool>(TerminalOutput)`）时**构造 `hstring` 并触发事件，保证开关关闭时零额外内存分配与拷贝；
- 在 `TermControl` 透传该事件到 WinRT ABI，供 `TerminalPage` 订阅/撤销。

- [ ] **Step 2: 编译 `TerminalControl` 验证 IDL 与 ABI 无报错并提交**

Run: 构建 `TerminalControl` 工程（MSBuild Release/Debug x64）
Expected: 编译通过，无 MIDL/链接错误
Commit: `git commit -m "<yyyyMMddHHmmss> feat 为TermControl新增轻量终端输出事件"`

---

### Task 9: `DockRemoteSync` 进程级同步引擎（WinHTTP WebSocket）

**Files:**
- Create: `E:\java\agent-dock\src\cascadia\TerminalApp\DockRemoteSync.h`
- Create: `E:\java\agent-dock\src\cascadia\TerminalApp\DockRemoteSync.cpp`
- Modify: `E:\java\agent-dock\src\cascadia\TerminalApp\TerminalAppLib.vcxproj`（添加文件并链接 `winhttp.lib`）
- Modify/Test: `E:\java\agent-dock\tools\agent-dock\RemoteSyncTests.cpp`

**Interfaces:**
- Consumes: `DockRemoteSyncSettings`, `NormalizeAgentWsUrl`, `ReadToken`（Task 7）
- Produces:
  - `enum class RemoteSyncState { Disabled, Misconfigured, Connecting, Connected, AuthFailed, Replaced, Reconnecting };`
  - `struct RemoteSessionDescriptor { std::wstring sessionId, workspaceId, workspaceName, agentId, agentName, name; int32_t cols{ 120 }, rows{ 36 }; };`
  - `class DockRemoteSync`:
    - `void Configure(const DockRemoteSyncSettings& settings, std::optional<std::string> tokenOverride = std::nullopt);`
    - `void ReconnectNow();`
    - `void RegisterWindow(uint64_t windowId, std::function<void(std::wstring sessionId, std::string utf8Input)> onInput);`
    - `void UnregisterWindow(uint64_t windowId);`
    - `void UpdateWindowSessions(uint64_t windowId, std::vector<RemoteSessionDescriptor> sessions);`
    - `void SeedSessionSnapshot(const std::wstring& sessionId, int32_t cols, int32_t rows, std::string_view utf8Text);`
    - `void PushSessionOutput(const std::wstring& sessionId, std::string_view utf8Chunk);`
    - `void SetStatusCallback(std::function<void(RemoteSyncState, size_t syncedCount, std::wstring detail)> cb);`
    - 独立可测纯函数：`AppendUtf8RingBuffer(std::string& buf, std::string_view chunk, size_t maxBytes)`、`NextReconnectAction(uint16_t closeCode, uint32_t attempt)`

- [ ] **Step 1: 编写环形缓冲、重连状态机与输入路由失败测试**

在 `tools/agent-dock/RemoteSyncTests.cpp` 补充测试：
- **Review Focus #1**：`AppendUtf8RingBuffer` 截断多字节中文时不产生非法 UTF-8 开头；
- **Review Focus #3**：`NextReconnectAction(4001, 0)` 返回停止重连并切到 `RemoteSyncState::Replaced`；`401` 握手失败切到 `RemoteSyncState::AuthFailed` 停止重连；普通断线按 `1s→2s→4s→8s→16s→30s` 指数退避；
- **Review Focus #4**：跨窗口路由 `input` 时，已注销窗口或不存在的 `sessionId` 安全忽略并标记触发 `sessions_sync`；
- **Review Focus #5**：`enabled=true` 但 `token` 为空或 `serverUrl` 非法时切到 `RemoteSyncState::Misconfigured` 且不建立连接。

- [ ] **Step 2: 运行测试确认失败**

Run: `pwsh -File tools/agent-dock/Test-RemoteSync.ps1`
Expected: FAIL

- [ ] **Step 3: 实现 `DockRemoteSync.h` 与 `DockRemoteSync.cpp`**

- 独立后台工作线程，使用 `WinHttpOpen` / `WinHttpConnect` / `WinHttpOpenRequest` / `WinHttpSetOption(WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET)` / `WinHttpWebSocketCompleteUpgrade` 建立 `ws://`/`wss://` 长连接并携带 `Authorization: Bearer <token>`（日志严禁输出明文 token）；
- 维护跨窗口会话聚合表与每会话 256KB 本地环形缓冲；输出经 40ms 合并窗口批量发送（单帧上限 32KB），不阻塞调用方线程；
- 收到远端 `input` 帧后查所属窗口回调分发；30s 发送 `ping` 检测心跳超时。

- [ ] **Step 4: 运行单元测试并验证通过，提交**

Run: `pwsh -File tools/agent-dock/Test-RemoteSync.ps1`
Expected: PASS
Commit: `git commit -m "<yyyyMMddHHmmss> feat 实现WinHTTP进程级远程同步引擎"`

---

### Task 10: `TerminalPage` 与「设置与工具」弹窗接入

**Files:**
- Modify: `E:\java\agent-dock\src\cascadia\TerminalApp\DockWorkbenchServices.h`
- Modify: `E:\java\agent-dock\src\cascadia\TerminalApp\DockWorkbenchServices.cpp`
- Modify: `E:\java\agent-dock\src\cascadia\TerminalApp\DockSidebar.xaml`
- Modify: `E:\java\agent-dock\src\cascadia\TerminalApp\DockSidebar.h`
- Modify: `E:\java\agent-dock\src\cascadia\TerminalApp\DockSidebar.cpp`
- Modify: `E:\java\agent-dock\src\cascadia\TerminalApp\TerminalPage.Dock.cpp`

**Interfaces:**
- Consumes: `DockRemoteSync`（Task 9）、`TermControl::TerminalOutput`（Task 8）、`TermControl::ReadEntireBuffer()`、`TermControl::SendInput()`、`CollectRunningSessions()`
- Produces: 「设置与工具 → 远程同步」完整 UI 与全链路实时双向同步

- [ ] **Step 1: 在 `DockWorkbenchServices` 挂载进程级 `DockRemoteSync` 单例**

新增 `std::shared_ptr<DockRemoteSync> RemoteSync() const;`，并在进程启动加载 `DockSettings` 后自动调用 `Configure(...)`（仅当 `enabled == true` 时才会建连）。

- [ ] **Step 2: 在 `DockSidebar.xaml/.h/.cpp` 新增「远程同步」菜单项与内容面板**

- 在 `SettingsMenu` 新增 `RemoteSyncButton`（内容「远程同步」）；
- 在 `SettingsPreview` 新增 `RemoteSyncPanel`（`Visibility="Collapsed"`）：包含 `RemoteSyncToggle`（`ToggleSwitch`）、`RemoteSyncUrlBox`（`TextBox`）、`RemoteSyncTokenBox`（`PasswordBox`，已保存密钥时显示占位提示「已保存密钥，留空保持不变」）、`RemoteSyncDeviceNameBox`（`TextBox`）、`RemoteSyncStatusText`（`TextBlock`）、`RemoteSyncSaveButton` 与 `RemoteSyncReconnectButton`；
- 绑定菜单切换、配置回填、保存写入 `dock-settings.json` + Windows 凭据管理器并即时通知 `DockRemoteSync::Configure`。

- [ ] **Step 3: 在 `TerminalPage.Dock.cpp` 挂接活跃会话输出与远端输入注入**

- 窗口初始化时向 `DockRemoteSync::RegisterWindow` 注册输入回调：收到 `(sessionId, utf8Input)` 后切回 `Dispatcher` UI 线程，调用 `_DockFindRunningControl(sessionId)`，若存活则 UTF-8→UTF-16 调用 `control.SendInput(...)`；
- 每次工作台快照更新或远程同步开关打开时，收集本窗口所有 `InstancePhase::Running` 会话并调用 `UpdateWindowSessions`；
- 对新挂接的存活 `TermControl`：先调用一次 `control.ReadEntireBuffer()`（截取尾部 256KB UTF-8）调用 `SeedSessionSnapshot`，再订阅 `control.TerminalOutput` 推送实时增量；
- 开关关闭或会话/窗口关闭时，立即撤销对应 `TerminalOutput` 事件订阅并注销窗口。

- [ ] **Step 4: 全量编译并执行客户端回归测试，提交**

Run: 编译 `TerminalApp` 并运行 `tools/agent-dock/Test-RemoteSync.ps1` 及 `tools/agent-dock/Test-TerminalApp.ps1`
Expected: 编译与测试全部 PASS
Commit: `git commit -m "<yyyyMMddHHmmss> feat 接入远程同步设置界面与终端双向同步"`

---

## 第三部分：CentOS 8 部署与端到端联调验收

### Task 11: CentOS 8 Docker Compose 部署、Nginx 接入与全链路验收

**Files:**
- Remote host (CentOS 8): `/data/agent-dock-server/`（代码、`.env`、`docker-compose.yml`）与 `/home/data/nginx/nginx.conf`

**Interfaces:**
- Consumes: `E:\java\agent-dock-server` 完整代码与 `Dockerfile`、`ymc-pub` SSO（`http://ymc-pub-backend:8090/api/auth/status`）、`nginx-custom`
- Produces: 生产可用的 `https://ymc.pub:8080/dock/` 服务与完整验收证据

- [ ] **Step 1: SSH 登录 CentOS 8 核对现有 Docker 网络与 `nginx.conf`**

核实 `ymc-pub-backend` 与 `nginx-custom` 所在 Docker 网络名，备份 `/home/data/nginx/nginx.conf`（带时间戳后缀）。

- [ ] **Step 2: 同步 `agent-dock-server` 代码至 `/data/agent-dock-server` 并启动容器**

配置 `.env`（生成高强度随机 `AGENT_SYNC_TOKEN`、填好 `EXTERNAL_NETWORK` 与 `SSO_VERIFY_URL`），执行 `docker compose up -d --build`，核验容器 `healthy` 且 `curl http://127.0.0.1:3080/dock/api/health`（容器内）返回 `{"ok":true}`。

- [ ] **Step 3: 增量更新 `nginx.conf` 并重载 `nginx-custom`**

在 `https://ymc.pub:8080` server 块加入 `/dock/ws/` 与 `/dock/` 反代配置，执行 `docker exec nginx-custom nginx -t` 并 `docker compose up -d --force-recreate` 重载（按现有单文件挂载规范）。

- [ ] **Step 4: 端到端真机验收**

1. 无痕浏览器访问 `https://ymc.pub:8080/dock/` → 自动跳转 `/pub/login?redirect=%2Fdock%2F` → 登录后回跳 `/dock/`；
2. 本地 Windows Agent Dock 打开「设置与工具 → 远程同步」，填入 `https://ymc.pub:8080/dock` 与密钥，打开开关 → 状态显示「已连接（已同步 N 个活跃会话）」；
3. 手机浏览器查看会话列表、切换会话，核对中途开启能看到已有屏幕内容，发送回复并验证本地 Windows CLI 实时收到执行且输出同步回手机；
4. 验证门户退出登录后，手机端 `/dock/` 立即失效跳转登录页；验证关闭 Agent Dock 同步开关后服务端会话立刻下线。

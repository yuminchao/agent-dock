# Agent Dock 远程会话同步与服务端设计（v0.1.18）

- **日期**：2026-12-13
- **关联仓库**：
  - 客户端：`E:\java\agent-dock`（对应下一发行版本 `v0.1.18`）
  - 服务端：`E:\java\agent-dock-server`（新建独立仓库）
- **Trilium 归档目标**：`知识库 / agent-dock / 设计 / 20261213-v0.1.18-远程会话同步与服务端设计`

---

## 1. 背景与目标

### 1.1 使用场景
用户在 Windows 电脑上正常使用 Agent Dock 运行各类 Agent CLI（如 Codex、Claude Code 等）。离开电脑时，希望通过手机浏览器访问远端服务端，实时查看当前所有活跃会话的输出，并直接回复 Agent 消息（包括处理确认提示、输入后续指令），且与本地 Windows CLI 保持实时同步。

### 1.2 核心目标
1. **新建独立服务端 `agent-dock-server`**：打包为 Docker 镜像，通过 Docker Compose 部署到 CentOS 8，由既有 `nginx-custom` 反向代理至同源子路径（默认 `/dock/`）。
2. **接入 `ymc-pub` 统一 SSO**：手机浏览器访问网页、API 及建立 WebSocket 时，复用同域 `ymc_pub_session` Cookie 并实时向 `ymc-pub-backend` 校验登录态；未登录自动跳转门户登录页并回跳。
3. **支持多台 Windows Agent Dock 同时接入**：服务端可同时接入多个 Windows Agent Dock 实例，按设备区分并聚合展示所有在线设备的活跃会话。
4. **Agent Dock 客户端开关与配置**：在 `dock-settings.json` 与「设置与工具」弹窗中新增远程同步配置及总开关；打开后自动同步活跃会话列表、实时推送终端输出并接收远端输入写回本地 CLI。
5. **纯内存实时中转与缓冲**：服务端不引入数据库、不做长期历史存储，仅在内存中维护在线设备、活跃会话状态与每会话最近一段终端输出缓冲。

### 1.3 非目标（第一版明确不做）
- 不在浏览器端新建、重启或关闭本地会话（仅查看与回复已有活跃会话）。
- 不做服务端持久化存储或离线历史查询（电脑离线或会话关闭后仅从在线列表移除）。
- 不做多用户账号体系或权限分级（单人自用，复用 `ymc-pub` 管理员会话）。
- 不自研结构化聊天流视图（采用实时终端镜像 + 移动端底部输入栏与常用快捷键，覆盖所有 CLI 与 TUI 交互）。

### 1.4 反目标（绝对不可破坏的红线）
- **不得影响本地 Agent Dock 正常使用**：同步开关关闭时零外连、零终端输出拷贝开销；同步开启时网络抖动或服务端不可达不得阻塞 UI 线程或卡顿本地终端输入输出。
- **不得反向改变本地终端尺寸**：手机端查看会话时禁止向本地 Windows Terminal 发送 `resize`，避免打乱桌面端正在查看的排版。
- **不得存在未鉴权输入注入通道**：浏览器端未通过 SSO 校验、或客户端未携带有效接入密钥时，一律拒绝连接与操作（fail-closed）。
- **不得在日志中泄露明文凭据**：客户端日志与服务端日志禁止打印 `token` 和 `ymc_pub_session` 原值。

---

## 2. 约束与既有基础设施

1. **客户端技术约束（`E:\java\agent-dock`）**：
   - 基于 Windows Terminal C++/WinRT 架构；远程同步网络通信直接采用 Windows 原生 `WinHTTP WebSocket API`（`winhttp.lib`），**不引入新的 C++ 第三方依赖**。
   - 终端输出复用 `ControlCore::_connectionOutputHandler`（`src/cascadia/TerminalControl/ControlCore.cpp`）；终端输入复用现成 `TermControl::SendInput`（`src/cascadia/TerminalControl/TermControl.idl`）；活跃会话列表复用 `CollectRunningSessions`（`src/cascadia/TerminalApp/DockActiveSessions.h`）。
   - 配置统一存放在 `~/.agent-dock/dock-settings.json`（JSONC 格式，由 `src/cascadia/TerminalApp/DockSettings.h` 管理）。
2. **SSO 契约（`ymc-pub`）**：
   - 同源 HTTPS 入口（如 `https://ymc.pub:8080`），会话 Cookie 名为 `ymc_pub_session`（`Path=/`）。
   - 内网实时校验接口：`GET http://ymc-pub-backend:8090/api/auth/status`（透传 `Cookie: ymc_pub_session=<value>`），返回 HTTP 200 JSON：`{"setupRequired": false, "authenticated": true | false}`。
   - 未登录回跳入口：`/pub/login?redirect=<encoded_path>`（`ymc-pub` 仅放行以 `/` 开头且不以 `//` 开头的站内路径）。
3. **部署约束（CentOS 8）**：
   - 由 `docker compose` 启动单容器 `agent-dock-server`，接入与 `ymc-pub-backend`、`nginx-custom` 互通的 Docker 网络，仅向内网暴露服务端口，不直接对外暴露端口。

---

## 3. 方案对比与选型

### 3.1 移动端视图方案
- **聊天式对话流**：依赖解析各 Agent 原生 JSONL，无法覆盖实时流式输出、权限确认弹窗与非 Codex/Claude 会话。
- **实时终端镜像（已选）**：直接镜像 `ControlCore` 原始 VT 输出并在移动端用 `xterm.js` 渲染，配合移动端底部输入栏与常用快捷键（`Enter`、`Esc`、`Ctrl+C`、`Tab`、`↑`、`↓`、`y`、`n`）。客户端改动最小，天然兼容所有 CLI 与交互式提示。
- **双视图切换**：同时维护结构化流与终端流，复杂度翻倍，第一版不采纳。

### 3.2 服务端技术栈方案
| 方案 | 形态 | 取舍 | 结论 |
|---|---|---|---|
| **方案 A（已选）** | Node.js + TypeScript 单容器（Express/Fastify + `ws` + Vite/`xterm.js` 静态前端） | 前后端统一 TS，WebSocket 中转轻量，镜像约 80MB、内存约 50MB，本机已有 Node 24 | **采用** |
| 方案 B | Go 单二进制 + 独立前端构建 | 资源最省，但需同时维护 Go 与前端两套工具链，且新增语言栈 | 放弃 |
| 方案 C | Java Spring Boot + 独立前端构建 | 与 `ymc-pub` 同语言，但纯内存 WebSocket 中转使用 JVM 镜像与内存偏重 | 放弃 |

---

## 4. 整体架构与数据流

```mermaid
flowchart LR
    subgraph Win1["Windows PC 1 (Agent Dock)"]
        TC1["ControlCore / TermControl"]
        RS1["DockRemoteSync (WinHTTP WS)"]
        TC1 <--> RS1
    end

    subgraph Win2["Windows PC N (Agent Dock)"]
        TC2["ControlCore / TermControl"]
        RS2["DockRemoteSync (WinHTTP WS)"]
        TC2 <--> RS2
    end

    subgraph CentOS["CentOS 8 (Docker Compose)"]
        NGX["nginx-custom (https://ymc.pub:8080/dock/)"]
        SRV["agent-dock-server (Node.js/TS 内存 Hub + 静态 SPA)"]
        SSO["ymc-pub-backend:8090 (/api/auth/status)"]
        NGX <--> SRV
        SRV --> SSO
    end

    subgraph Mobile["手机浏览器"]
        WEB["xterm.js + 底部输入栏 / 快捷键"]
    end

    RS1 <-->|"wss://.../dock/ws/agent (Bearer Token)"| NGX
    RS2 <-->|"wss://.../dock/ws/agent (Bearer Token)"| NGX
    WEB <-->|"HTTPS + WSS /dock/ws/browser (ymc_pub_session Cookie)"| NGX
```

### 核心数据流
1. **设备上线与会话同步**：Agent Dock 开启远程同步后，后台线程连接 `/dock/ws/agent`，发送 `hello`（设备标识与名称）及 `sessions_sync`（当前所有 `InstancePhase::Running` 的活跃会话，含当前列宽/行数 `cols`/`rows`）。每当本地会话新增、关闭、重命名或终端尺寸变化时，增量/全量同步最新会话列表。
2. **输出同步与环形缓冲**：
   - 本地 `ControlCore` 产生输出时，按会话写入本地轻量环形缓冲（256KB），并异步推送 `output` 帧到 `agent-dock-server`（做短窗口合并如 30–50ms，避免逐字符发包）。
   - `agent-dock-server` 为每个在线活跃会话维护 256KB 内存环形缓冲，并将新到达的 `output` 实时广播给已订阅该会话的浏览器连接。
   - 手机打开某会话并发送 `subscribe` 时，服务端立即下发当前环形缓冲作为 `snapshot`，随后持续推送实时 `output` 增量。
3. **远端回复与本地 CLI 同步**：
   - 手机端用户在底部输入框发送文本（默认附带 `\r` 回车，可切换仅发文本）或点击快捷键，浏览器通过 WS 发送 `input` 帧。
   - 服务端复核该浏览器连接当前登录态，将 `input` 路由至目标 `deviceId` 的 Agent WS 连接。
   - Agent Dock 收到 `input` 后切回 UI 线程，通过 `_DockFindRunningControl(sessionId)` 定位存活的 `TermControl`，调用 `SendInput(...)` 写入本地 PTY；本地 Windows CLI 立即执行并回显，回显又经输出通路同步回手机端。

---

## 5. 服务端接口与 WebSocket 协议

所有对外路径均挂载在可配置的 `BASE_PATH`（默认 `/dock`）之下。

### 5.1 HTTP 接口
| 方法与路径 | 鉴权 | 作用 |
|---|---|---|
| `GET /dock/` 及 `/dock/assets/*` | 前端路由鉴权 | 托管移动端 SPA 静态资源 |
| `GET /dock/api/health` | 无（仅返回 `{ "ok": true }`） | Docker 容器健康检查，不返回任何会话或设备数据 |
| `GET /dock/api/auth/status` | 透传 `ymc_pub_session` Cookie | 服务端向 `SSO_VERIFY_URL` 校验，返回 `{ "authenticated": boolean, "loginUrl": "/pub/login" }` |
| `GET /dock/api/devices` | 必须通过 SSO（否则 401） | 返回当前在线设备列表及各设备活跃会话元信息 |

### 5.2 Agent 侧 WebSocket（`WS /dock/ws/agent`）
- **鉴权**：HTTP Upgrade 请求头携带 `Authorization: Bearer <AGENT_SYNC_TOKEN>`，使用常量时间比较校验，不匹配直接返回 `401 Unauthorized` 拒绝升级。
- **同设备重连**：若同一 `deviceId` 建立新连接，服务端接管该设备并关闭旧连接（close code `4001`），避免僵尸连接占位。
- **消息帧（UTF-8 JSON）**：
  - `Agent -> Server`：
    - `{"type":"hello","deviceId":"...","deviceName":"...","appVersion":"0.1.18"}`
    - `{"type":"sessions_sync","sessions":[{"sessionId":"...","workspaceId":"...","workspaceName":"...","agentId":"...","agentName":"...","name":"...","cols":120,"rows":36}]}`
    - `{"type":"session_snapshot","sessionId":"...","cols":120,"rows":36,"data":"<base64 utf8>"}`（新会话首次同步或重连后补发当前本地缓冲）
    - `{"type":"output","sessionId":"...","data":"<base64 utf8>"}`
    - `{"type":"ping","ts":1734000000000}`
  - `Server -> Agent`：
    - `{"type":"welcome","serverTime":1734000000000}`
    - `{"type":"input","sessionId":"...","data":"<utf8 string>"}`（限制单帧最大 64KB）
    - `{"type":"pong","ts":1734000000000}`

### 5.3 浏览器侧 WebSocket（`WS /dock/ws/browser`）
- **鉴权**：HTTP Upgrade 握手阶段校验请求头中的 `Cookie: ymc_pub_session=...`，向 `SSO_VERIFY_URL` 实时确认 `authenticated === true`，否则返回 `401` 拒绝升级。
- **会话失效防护**：连接建立后每 60 秒定期复核一次 SSO 状态，并在收到 `input` 消息且距上次校验超过 10 秒时即时复核；一旦 `authenticated !== true`，下发 `{"type":"auth_expired"}` 并立即关闭连接（close code `4401`）。
- **消息帧（UTF-8 JSON）**：
  - `Server -> Browser`：
    - `{"type":"devices_updated","devices":[...]}`
    - `{"type":"snapshot","deviceId":"...","sessionId":"...","cols":120,"rows":36,"data":"<base64 utf8>"}`
    - `{"type":"output","deviceId":"...","sessionId":"...","data":"<base64 utf8>"}`
    - `{"type":"session_closed","deviceId":"...","sessionId":"..."}`
    - `{"type":"auth_expired"}`
  - `Browser -> Server`：
    - `{"type":"subscribe","deviceId":"...","sessionId":"..."}`
    - `{"type":"unsubscribe"}`
    - `{"type":"input","deviceId":"...","sessionId":"...","data":"<utf8 string>"}`

---

## 6. Agent Dock 客户端设计（`E:\java\agent-dock`）

### 6.1 配置模型（`DockSettings.h` 与 Windows 凭据管理器）
在 `DockSettings` 中新增 `remoteSync` 节点，序列化到 `~/.agent-dock/dock-settings.json` 并附中文注释：
```jsonc
  // 远程同步设置（将活跃会话同步到 agent-dock-server，供手机浏览器查看与回复；接入密钥保存在 Windows 凭据管理器，不写入此文件）
  "remoteSync": {
    // 是否启用远程同步
    "enabled": false,
    // 服务端地址（例如 https://ymc.pub:8080/dock）
    "serverUrl": "",
    // 本机设备名称（留空时自动使用 Windows 计算机名）
    "deviceName": "",
    // 本机唯一标识（自动生成，用于多机区分与断线重连复用）
    "deviceId": ""
  }
```
> **设计决策（由 AI 拟定）**：沿用项目既有 SSH 凭据规范（`DockSshCredentials.h`），远程同步接入密钥保存于 Windows 凭据管理器（目标名 `AgentDock/RemoteSync/Token`），不以明文写入 `dock-settings.json`；设置界面通过 `PasswordBox` 录入与更新，所有诊断日志严禁输出明文密钥。

### 6.2 设置界面（「设置与工具」弹窗）
在现有左菜单右内容的「设置与工具」弹窗中新增「远程同步」分类页，包含：
- **启用远程同步**开关（`ToggleSwitch`）；
- **服务地址**输入框（`TextBox`，占位示例 `https://ymc.pub:8080/dock`）；
- **接入密钥**输入框（`PasswordBox`）；
- **设备名称**输入框（`TextBox`，留空显示当前计算机名提示）；
- **连接状态行**：实时显示「未启用 / 连接中 / 已连接（已同步 N 个活跃会话）/ 鉴权失败 / 连接断开，重连中」及「保存并应用」「重新连接」按钮。

### 6.3 终端输出采集与输入注入
1. **输出透出与中途开启首帧快照（`ControlCore` / `TermControl`）**：
   - 在 `ControlCore::_connectionOutputHandler` 中新增轻量输出事件（仅当存在订阅者时转发，开关关闭时零持续拷贝开销）。
   - **设计决策（由 AI 拟定）**：当用户在会话运行中途打开远程同步开关、首次挂接某个已运行会话时，调用新增的 `ControlCore` 一次性缓冲区快照方法（在终端锁保护下读取 `TextBuffer` 当前视口及最近回滚行，上限 256KB）作为初始 `session_snapshot` 发送给服务端，确保手机打开即可看到已有上下文，而非空白屏幕。
   - 后续实时输出由监听者转为 UTF-8 写入该会话的本地环形缓冲（256KB），并经 `DockRemoteSync` 批量发送（30–50ms 节流合并，单次上限 32KB）。
2. **输入注入与多窗口路由（进程级协调器 + `TerminalPage`）**：
   - **设计决策（由 AI 拟定）**：`DockRemoteSync` 作为进程级单例（与 `DockTerminalHost` / `DockPageTerminalBackend` 同层），跨窗口聚合同一进程内所有 `TerminalPage` 的活跃会话，并维护 `sessionId -> 所属窗口调度器` 映射。
   - 收到远端 `input(sessionId, utf8Data)` 后，路由至对应窗口的 UI 线程，调用 `_DockFindRunningControl(sessionId)` 获取存活的 `TermControl`，将 UTF-8 转为 UTF-16 后调用 `control.SendInput(...)`。
   - 若会话已关闭或不可写，静默忽略并触发一次 `sessions_sync` 校准服务端状态。
3. **生命周期与多进程防互踢**：
   - 单个窗口关闭仅注销该窗口的会话并触发 `sessions_sync`，进程级 `DockRemoteSync` 保持连接直至最后一个窗口关闭或用户关闭同步开关。
   - **设计决策（由 AI 拟定）**：若本机另启第二个 Agent Dock 进程使用相同 `deviceId` 接入，服务端关闭旧连接并下发 close code `4001`；被顶替的实例收到 `4001` 后**停止自动重连**，并在设置页状态栏显示「已被另一实例接管（点击重新连接可接回）」，防止双进程互踢死循环。

### 6.4 网络与容错（`DockRemoteSync`）
- 使用 Windows 原生 `WinHttpOpen` / `WinHttpConnect` / `WinHttpOpenRequest` / `WinHttpWebSocketCompleteUpgrade` 实现 `ws://` 与 `wss://` 连接（支持读取系统代理或复用 `update` 代理配置）。
- URL 规范化：用户填写 `https://ymc.pub:8080/dock` 时自动转换为 `wss://ymc.pub:8080/dock/ws/agent`（`http://` 对应 `ws://`，去除多余尾斜杠）。
- 断线重连：指数退避（1s → 2s → 4s → 8s → 16s → 最大 30s）；若服务端返回 `401` 鉴权失败，停止高频重试并向 UI 报告「鉴权失败」。
- 心跳保活：每 30 秒发送 `ping`，连续超时未收到 `pong` 则主动重建连接。

---

## 7. 服务端与移动端前端设计（`E:\java\agent-dock-server`）

### 7.1 仓库目录结构
```text
E:\java\agent-dock-server\
├── server/                 # Node.js + TypeScript 后端
│   ├── src/
│   │   ├── index.ts        # HTTP/WS 入口、静态资源与优雅退出
│   │   ├── config.ts       # 环境变量读取与校验
│   │   ├── auth.ts         # ymc-pub SSO 实时校验与 Agent Token 校验
│   │   ├── hub.ts          # 多设备/多会话内存管理、环形缓冲与订阅分发
│   │   └── protocol.ts     # 消息类型定义与校验
│   └── test/               # 单元测试与 WS 集成测试
├── web/                    # 移动端优先前端（Vite + TS + xterm.js）
│   ├── src/
│   │   ├── main.ts
│   │   ├── api.ts          # SSO 状态检查与设备列表请求
│   │   ├── ws.ts           # 浏览器 WS 客户端与自动重连
│   │   └── ui/             # 会话抽屉、xterm 视图、底部输入栏与快捷键条
│   └── index.html
├── deploy/
│   └── nginx-dock.conf.example  # nginx-custom 增量反代片段示例
├── Dockerfile              # 多阶段构建单容器镜像
├── docker-compose.yml      # CentOS 8 生产编排文件
└── .env.example            # 环境变量模板
```

### 7.2 移动端页面交互设计
```text
┌─────────────────────────────────────┐
│ [☰ 会话]  PC-Office / agent-dock  ● │  <- 顶栏：抽屉切换、当前会话、在线状态、字号 A-/A+
├─────────────────────────────────────┤
│                                     │
│  xterm.js 实时终端区域               │  <- 按本地 cols 渲染，支持双指/按钮缩放与横向滚动
│  （原始颜色、进度条、权限提示全可见）  │     绝不反向 resize 本地 Windows Terminal
│                                     │
├─────────────────────────────────────┤
│ [Enter][Esc][Ctrl+C][Tab][↑][↓][y][n]│  <- 横向可滚动快捷按键条
├─────────────────────────────────────┤
│ [ 输入要回复给 Agent 的消息... ] [发送]│  <- 多行输入框 + 发送（自动追加 \r）
└─────────────────────────────────────┘
```
- **虚拟键盘适配**：监听 `window.visualViewport` 变化，手机弹出软键盘时自动收缩终端视口高度并滚动到底部，避免输入框被遮挡。
- **SSO 登录流**：页面初始化先调 `GET /dock/api/auth/status`，若 `authenticated === false`，立即跳转 `/pub/login?redirect=${encodeURIComponent(location.pathname + location.search)}`；运行中若收到 WS `auth_expired`，提示会话已过期并跳转登录页。
- **设备/会话抽屉**：按「设备名（在线状态） → 工作区 → 会话名（Agent 类型）」分组列出，支持一键切换；若当前设备或会话离线，页面给出明确离线提示且禁用发送按钮。

---

## 8. CentOS 8 部署与运维设计

### 8.1 环境变量（`.env`）
- `PORT=3080`
- `BASE_PATH=/dock`
- `AGENT_SYNC_TOKEN=<高强度随机密钥>`
- `SSO_VERIFY_URL=http://ymc-pub-backend:8090/api/auth/status`
- `SSO_LOGIN_URL=/pub/login`
- `SESSION_BUFFER_BYTES=262144`（256KB）

### 8.2 Docker Compose 与 Nginx
- `docker-compose.yml` 将 `agent-dock-server` 加入与 `ymc-pub-backend`、`nginx-custom` 相同的外部 Docker 网络（具体网络名部署前在宿主机核实），配置 `restart: unless-stopped` 与 `healthcheck`。
- `nginx-custom` 在 `https://ymc.pub:8080` 的 server 块中新增 `/dock/` 转发：
  - 普通 HTTP 转发至 `http://agent-dock-server:3080`；
  - `/dock/ws/` 启用 `proxy_http_version 1.1`、`Upgrade`、`Connection "upgrade"`，并设置 `proxy_read_timeout 3600s` 防止长连接被 Nginx 60 秒空闲超时切断。
- **回滚方案**：部署前备份 `nginx.conf`；若异常则 `docker compose down` 停止 `agent-dock-server` 并还原 `nginx.conf` 后重载 `nginx-custom`。

---

## 9. 留给实现阶段的细节
- 前端具体的颜色主题、字体大小档位与手势缩放细节；
- 服务端框架在 Express 与 Fastify 之间二选一（保持最简依赖即可）；
- 服务端与客户端的单元测试组织方式（服务端用 Vitest + 真实本地 WS 集成测试，客户端沿用现有 `tools/agent-dock/` 测试脚本体系）。

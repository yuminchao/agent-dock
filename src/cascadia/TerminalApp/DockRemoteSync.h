#pragma once

// 进程级远程会话同步引擎，基于 Windows 原生 WinHTTP WebSocket API 与 agent-dock-server 通信。

#include "DockSettings.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace agent_dock::remote_sync
{
    // 每窗口只排一个 UI 回调。超过容量时先保留控制消息，控制消息本身过载则关闭视图。
    class DesktopMailbox
    {
    public:
        struct Batch
        {
            uint64_t epoch{};
            bool refresh{}, recover{}, close{};
            std::vector<std::string> frames;
        };

        // Args: epoch 为连接代号，type 为已解析类型，frame 为原文。
        // Returns: 仅首次入队需要调度 UI。
        bool Push(uint64_t epoch, std::string_view type, const std::string& frame)
        {
            std::lock_guard guard{_mutex};
            if (epoch < _batch.epoch) return false;
            if (epoch != _batch.epoch)
            {
                _batch = {};
                _batch.epoch = epoch;
                _bytes = 0;
                _control.clear();
            }
            const bool data = type == "snapshot" || type == "output";
            if (type.empty() || type == "desktop_catalog") _batch.refresh = true;
            else if (!_batch.close && !(data && _batch.recover))
            {
                if (_batch.frames.size() >= 256 || frame.size() + _bytes > 4 * 1024 * 1024)
                {
                    _batch.recover = true;
                    _bytes = 0;
                    std::vector<std::string> kept;
                    for (size_t i = 0; i < _control.size(); ++i)
                    {
                        if (!_control[i]) continue;
                        _bytes += _batch.frames[i].size();
                        kept.emplace_back(std::move(_batch.frames[i]));
                    }
                    _batch.frames = std::move(kept);
                    _control.assign(_batch.frames.size(), true);
                    if (!data && (_batch.frames.size() >= 256 || frame.size() + _bytes > 4 * 1024 * 1024))
                        _batch.close = true;
                }
                if (!_batch.close && !(data && _batch.recover))
                {
                    _batch.frames.push_back(frame);
                    _control.push_back(!data);
                    _bytes += frame.size();
                }
            }
            return !std::exchange(_scheduled, true);
        }
        // Returns: 交换当前批次，允许下一次调度。
        Batch Take()
        {
            std::lock_guard guard{_mutex};
            _bytes = 0;
            _scheduled = false;
            _control.clear();
            Batch result;
            result.epoch = _batch.epoch;
            std::swap(result, _batch);
            return result;
        }
    private:
        std::mutex _mutex;
        std::vector<bool> _control;
        size_t _bytes{};
        bool _scheduled{};
        Batch _batch;
    };
    using DesktopListener = std::function<void(uint64_t, std::string_view, const std::string&)>;
    inline constexpr size_t DefaultSessionBufferBytes = 262144; // 256KB
    inline constexpr size_t MaxOutputFrameBytes = 32768;        // 32KB
    inline constexpr uint16_t CloseCodeReplaced = 4001;

    enum class RemoteSyncState
    {
        Disabled,
        Misconfigured,
        Connecting,
        Connected,
        AuthFailed,
        Replaced,
        Reconnecting
    };

    struct RemoteSyncStatus
    {
        RemoteSyncState state;
        size_t syncedSessions;
        std::wstring detail;
    };

    struct RemoteSessionDescriptor
    {
        std::wstring sessionId;
        std::wstring workspaceId;
        std::wstring workspaceName;
        std::wstring agentId;
        std::wstring agentName;
        std::wstring name;
        int32_t cols{ 120 };
        int32_t rows{ 36 };
        std::wstring runId;
    };

    // 校验输入的实例绑定。Args: bound 为绑定值，live 为实际值。Returns: 是否非空且一致。
    inline bool AcceptRun(std::wstring_view bound, std::wstring_view live) noexcept
    {
        return !bound.empty() && bound == live;
    }

    enum class DesktopState { Offline, Unsupported, Unauthorized, Ready };
    struct DesktopStatus
    {
        uint64_t epoch{};
        DesktopState state{ DesktopState::Offline };
        std::wstring server;
        std::string catalog;
    };

    struct ReconnectDecision
    {
        bool shouldRetry{};
        uint32_t delayMs{};
        RemoteSyncState nextState{ RemoteSyncState::Reconnecting };
    };

    // 将 UTF-8 输出块追加至固定上限的环形缓冲，超出容量时按完整 UTF-8 字符边界从头部裁剪。
    // Args: buffer: 目标 UTF-8 缓冲区；chunk: 待追加的数据块；maxBytes: 缓冲区最大字节数。
    // Returns: 无。
    // Raises: std::bad_alloc（内存分配失败）。
    void AppendUtf8RingBuffer(std::string& buffer, std::string_view chunk, size_t maxBytes = DefaultSessionBufferBytes);

    // 将任意字节序列编码为标准 RFC 4648 Base64 字符串。
    // Args: bytes: 待编码的原始字节视图。
    // Returns: Base64 编码结果字符串。
    // Raises: std::bad_alloc（内存分配失败）。
    std::string Base64Encode(std::string_view bytes);

    // 根据 WebSocket 关闭码、HTTP 握手状态码及重试次数决定重连退避策略。
    // Args: closeCode: WebSocket 关闭码（如 4001 表示被同设备新实例接管）；httpStatus: HTTP 握手状态码；attempt: 当前重试次数（从 0 开始）。
    // Returns: ReconnectDecision（是否继续重连、退避毫秒数及目标同步状态）。
    // Raises: 无。
    ReconnectDecision NextReconnectAction(uint16_t closeCode, uint32_t httpStatus, uint32_t attempt);

    // 将 WinHTTP 错误转换为日志与设置页共用的说明。
    // Args: code 为系统错误码。Returns: 中文说明。Raises: 内存不足时抛出 std::bad_alloc。
    std::wstring DescribeWinHttpError(uint32_t code);

    // 获取当前 Windows 计算机名作为默认设备名称；获取失败时回退为 "Windows-PC"。
    // Args: 无。
    // Returns: 非空设备名称字符串。
    // Raises: 无。
    std::wstring DefaultDeviceName();

    // 进程级远程同步引擎：聚合多窗口活跃会话、节流推送终端输出并将远端输入路由回对应窗口。
    class DockRemoteSync
    {
    public:
        // 构造进程级远程同步引擎实例（默认处于 Disabled 状态，不启动网络线程）。
        // Args: appVersion: 上报给服务端的客户端版本号。
        // Returns: 无。
        // Raises: std::bad_alloc（内部状态分配失败）。
        explicit DockRemoteSync(std::wstring appVersion = L"0.1.18");

        // 析构引擎：安全关闭活动 WinHTTP 句柄并等待后台收发线程退出。
        // Args: 无。
        // Returns: 无。
        // Raises: 无。
        ~DockRemoteSync();

        DockRemoteSync(const DockRemoteSync&) = delete;
        DockRemoteSync& operator=(const DockRemoteSync&) = delete;
        DockRemoteSync(DockRemoteSync&&) = delete;
        DockRemoteSync& operator=(DockRemoteSync&&) = delete;

        // 应用最新远程同步配置（仅更新内存状态并唤醒后台线程，不在调用线程执行网络 I/O）。
        // Args: settings: 远程同步配置项；tokenOverride: 可选明文密钥覆盖（缺省时从 Windows 凭据管理器读取）。
        // Returns: 无。
        // Raises: 无（配置非法时转为 Misconfigured 状态）。
        void Configure(const DockRemoteSyncSettings& settings, std::optional<std::string> tokenOverride = std::nullopt);

        // 重置退避计数与 AuthFailed/Replaced 停机状态，若已启用且配置完整则立即发起重连。
        // Args: 无。
        // Returns: 无。
        // Raises: 无。
        void ReconnectNow();

        // 注册窗口及其远端输入回调（当收到归属该窗口的远端 input 帧时触发）。
        // Args: windowId: 窗口唯一标识；onInput: 接收 (sessionId, utf8Input) 的回调。
        // Returns: 无。
        // Raises: 无。
        void RegisterWindow(uint64_t windowId, std::function<void(std::wstring, std::string, std::wstring, uint64_t)> onInput);

        // 读取当前连接与目录。Returns: 一致的内存快照。
        DesktopStatus Desktop() const;
        // 监听连接和原始协议帧。Args: windowId 为窗口，callback 为空时取消，空帧表示重新读取状态。
        void ListenDesktop(uint64_t windowId, DesktopListener callback);
        // 排队发送查看端请求。Args: epoch 为连接代号，frame 为 UTF-8 JSON。Returns: 当前连接接受请求。
        struct Ticket
        {
            std::mutex mutex;
            std::string subscription;
            bool failed{};
        };
        bool SendDesktop(uint64_t epoch, std::string frame, std::shared_ptr<Ticket> ticket = {});
        // 复核源机授权。Args: epoch 为收到输入时的连接代号。Returns: 是否仍可回复。
        bool AllowsDesktopInput(uint64_t epoch) const;

        // 注销窗口并移除其名下会话，触发 sessions_sync 校准远端状态。
        // Args: windowId: 待注销窗口唯一标识。
        // Returns: 无。
        // Raises: 无。
        void UnregisterWindow(uint64_t windowId);

        // 更新指定窗口的活跃会话列表，跨窗口聚合、清理已关闭会话缓冲并触发 sessions_sync。
        // Args: windowId: 窗口唯一标识；sessions: 该窗口当前活跃会话列表。
        // Returns: 无。
        // Raises: 无。
        void UpdateWindowSessions(uint64_t windowId, std::vector<RemoteSessionDescriptor> sessions);

        // 为会话注入首帧终端快照到 256KB 本地环形缓冲并排入 session_snapshot 发送队列。
        // Args: sessionId: 会话唯一标识；cols: 终端列数；rows: 终端行数；utf8Text: UTF-8 终端文本快照。
        // Returns: 无。
        // Raises: 无。
        void SeedSessionSnapshot(const std::wstring& sessionId, int32_t cols, int32_t rows, std::string_view utf8Text, std::wstring_view runId = {});

        // 写入会话实时终端输出至本地 256KB 环形缓冲，并合入 40ms 节流待发队列（不阻塞调用线程）。
        // Args: sessionId: 会话唯一标识；utf8Chunk: UTF-8 终端输出增量。
        // Returns: 无。
        // Raises: 无。
        void PushSessionOutput(const std::wstring& sessionId, std::string_view utf8Chunk, std::wstring_view runId = {});

        // 路由一条远端输入至所属窗口回调（与 WebSocket input 帧共用同一路由路径，供单元测试直接调用）。
        // Args: sessionId: 目标会话唯一标识；utf8Input: UTF-8 输入内容。
        // Returns: 成功找到所属窗口并派发返回 true；会话或窗口不存在时标记 sessions_sync 并返回 false。
        // Raises: 无（若窗口回调抛出异常则按调用方行为透传）。
        bool DispatchRemoteInputForTest(const std::wstring& sessionId, std::string utf8Input);

        // 设置同步状态变更通知回调。
        // Args: callback: 接收 (state, syncedSessions, detail) 的状态回调。
        // Returns: 无。
        // Raises: 无。
        void SetStatusCallback(std::function<void(RemoteSyncState state, size_t syncedSessions, std::wstring detail)> callback);

        // 获取当前远程同步状态。
        // Args: 无。
        // Returns: 当前 RemoteSyncState。
        // Raises: 无。
        RemoteSyncState CurrentState() const;

        // 一次读取当前状态、会话数和对应的错误说明。
        // Args: 无。Returns: 同步状态快照。Raises: 内存不足时抛出 std::bad_alloc。
        RemoteSyncStatus CurrentStatus() const;

        // 获取当前跨窗口聚合的活跃会话总数。
        // Args: 无。
        // Returns: 活跃会话数量。
        // Raises: 无。
        size_t SyncedSessionCount() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> _impl;
    };
}

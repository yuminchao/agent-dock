#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <winhttp.h>
#include <objbase.h>
#include <wil/resource.h>
#include <wil/result_macros.h>
#include <winrt/base.h>
#include <json/json.h>

#include "DockRemoteSync.h"
#include "DockRemoteSyncCredentials.h"
#include "../../inc/AgentDockLog.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <utility>

#pragma comment(lib, "winhttp.lib")

namespace agent_dock::remote_sync
{
    namespace
    {
        using diagnostics::Level;
        using diagnostics::Log;

        constexpr auto OutputFlushInterval = std::chrono::milliseconds(40);
        constexpr auto PingInterval = std::chrono::seconds(30);
        constexpr auto PongTimeout = std::chrono::seconds(15);
        constexpr size_t MaxInboundFrameBytes = 4 * 1024 * 1024;
        constexpr size_t MaxInboundInputBytes = 64 * 1024;

        void WipeString(std::string& value) noexcept
        {
            if (!value.empty())
            {
                SecureZeroMemory(value.data(), value.size());
                value.clear();
            }
        }

        void WipeWString(std::wstring& value) noexcept
        {
            if (!value.empty())
            {
                SecureZeroMemory(value.data(), value.size() * sizeof(wchar_t));
                value.clear();
            }
        }

        std::string WideToUtf8(std::wstring_view input)
        {
            if (input.empty())
                return {};
            const int required = WideCharToMultiByte(
                CP_UTF8, 0, input.data(), static_cast<int>(input.size()), nullptr, 0, nullptr, nullptr);
            if (required <= 0)
                return {};
            std::string output(static_cast<size_t>(required), '\0');
            WideCharToMultiByte(
                CP_UTF8, 0, input.data(), static_cast<int>(input.size()), output.data(), required, nullptr, nullptr);
            return output;
        }

        std::wstring Utf8ToWide(std::string_view input)
        {
            if (input.empty())
                return {};
            const int required = MultiByteToWideChar(
                CP_UTF8, 0, input.data(), static_cast<int>(input.size()), nullptr, 0);
            if (required <= 0)
                return {};
            std::wstring output(static_cast<size_t>(required), L'\0');
            MultiByteToWideChar(
                CP_UTF8, 0, input.data(), static_cast<int>(input.size()), output.data(), required);
            return output;
        }

        std::string SerializeCompactJson(const Json::Value& value)
        {
            Json::StreamWriterBuilder builder;
            builder["indentation"] = "";
            return Json::writeString(builder, value);
        }

        int64_t EpochMillisecondsNow()
        {
            const auto now = std::chrono::system_clock::now().time_since_epoch();
            return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
        }

        struct ParsedWsUrl
        {
            bool secure{};
            std::wstring host;
            INTERNET_PORT port{};
            std::wstring pathAndQuery;
        };

        std::optional<ParsedWsUrl> ParseNormalizedWsUrl(std::wstring_view wsUrl)
        {
            bool secure = false;
            std::wstring httpUrl;
            if (wsUrl.starts_with(L"wss://"))
            {
                secure = true;
                httpUrl = L"https://" + std::wstring{ wsUrl.substr(6) };
            }
            else if (wsUrl.starts_with(L"ws://"))
            {
                secure = false;
                httpUrl = L"http://" + std::wstring{ wsUrl.substr(5) };
            }
            else
            {
                return std::nullopt;
            }

            URL_COMPONENTSW components{};
            components.dwStructSize = sizeof(components);
            components.dwHostNameLength = static_cast<DWORD>(-1);
            components.dwUrlPathLength = static_cast<DWORD>(-1);
            components.dwExtraInfoLength = static_cast<DWORD>(-1);
            if (!WinHttpCrackUrl(httpUrl.c_str(), static_cast<DWORD>(httpUrl.size()), 0, &components))
                return std::nullopt;

            if (!components.lpszHostName || components.dwHostNameLength == 0)
                return std::nullopt;

            ParsedWsUrl parsed;
            parsed.secure = secure;
            parsed.host.assign(components.lpszHostName, components.dwHostNameLength);
            parsed.port = components.nPort;
            if (components.lpszUrlPath && components.dwUrlPathLength > 0)
                parsed.pathAndQuery.assign(components.lpszUrlPath, components.dwUrlPathLength);
            else
                parsed.pathAndQuery = L"/";
            if (components.lpszExtraInfo && components.dwExtraInfoLength > 0)
                parsed.pathAndQuery.append(components.lpszExtraInfo, components.dwExtraInfoLength);
            return parsed;
        }

        size_t SafeUtf8ChunkLength(std::string_view data, size_t maxBytes) noexcept
        {
            if (data.size() <= maxBytes)
                return data.size();
            size_t len = maxBytes;
            size_t backedUp = 0;
            while (len > 0 && backedUp < 4 && (static_cast<unsigned char>(data[len]) & 0xC0) == 0x80)
            {
                --len;
                ++backedUp;
            }
            return len > 0 ? len : maxBytes;
        }

        struct WindowEntry
        {
            std::function<void(std::wstring, std::string, std::wstring, uint64_t)> onInput;
            std::vector<RemoteSessionDescriptor> sessions;
        };

        struct SnapshotRequest
        {
            int32_t cols{ 120 };
            int32_t rows{ 36 };
        };

        struct ActiveConfig
        {
            ParsedWsUrl endpoint;
            std::string token;
            std::wstring server;
            bool allowDesktop{};
            bool viewer{};
            std::wstring deviceId;
            std::wstring deviceName;
        };

        struct ConnectionResult
        {
            uint16_t closeCode{};
            uint32_t httpStatus{};
            bool connected{};
            DWORD error{};
            std::wstring_view reason{ L"cancelled" };
            std::wstring detail;
        };

        // 仅记录解析后的目标地址，舍弃用户信息、查询参数和片段。
        // Args: url 为已解析的目标。Returns: 日志字段。Raises: 内存不足时抛出 std::bad_alloc。
        std::wstring EndpointFields(const ParsedWsUrl& url)
        {
            return L"host=" + url.host + L" port=" + std::to_wstring(url.port) +
                   L" secure=" + (url.secure ? L"true" : L"false") +
                   L" path=" + url.pathAndQuery.substr(0, url.pathAndQuery.find_first_of(L"?#"));
        }
    }

    std::wstring DescribeWinHttpError(uint32_t code)
    {
        switch (code)
        {
        case ERROR_WINHTTP_SECURE_FAILURE: return L"TLS 证书校验失败（请检查自签名根证书是否已导入）";
        case ERROR_WINHTTP_NAME_NOT_RESOLVED: return L"域名解析失败";
        case ERROR_WINHTTP_CANNOT_CONNECT: return L"无法连接到服务端（请检查网络、端口或系统代理）";
        case ERROR_WINHTTP_TIMEOUT: return L"连接超时";
        case ERROR_WINHTTP_CONNECTION_ERROR:
        case 12031: return L"连接被重置或中断";
        default: return L"WinHTTP 错误 " + std::to_wstring(code);
        }
    }

    void AppendUtf8RingBuffer(std::string& buffer, std::string_view chunk, size_t maxBytes)
    {
        if (maxBytes == 0)
        {
            buffer.clear();
            return;
        }
        if (chunk.size() >= maxBytes)
        {
            size_t start = chunk.size() - maxBytes;
            while (start < chunk.size() && (static_cast<unsigned char>(chunk[start]) & 0xC0) == 0x80)
                ++start;
            buffer.assign(chunk.data() + start, chunk.size() - start);
            return;
        }
        buffer.append(chunk.data(), chunk.size());
        if (buffer.size() > maxBytes)
        {
            size_t trim = buffer.size() - maxBytes;
            while (trim < buffer.size() && (static_cast<unsigned char>(buffer[trim]) & 0xC0) == 0x80)
                ++trim;
            buffer.erase(0, trim);
        }
    }

    std::string Base64Encode(std::string_view bytes)
    {
        static constexpr char kAlphabet[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        if (bytes.empty())
            return {};

        std::string output;
        output.reserve(((bytes.size() + 2) / 3) * 4);

        size_t i = 0;
        while (i + 2 < bytes.size())
        {
            const uint32_t triple =
                (static_cast<uint32_t>(static_cast<unsigned char>(bytes[i])) << 16) |
                (static_cast<uint32_t>(static_cast<unsigned char>(bytes[i + 1])) << 8) |
                static_cast<uint32_t>(static_cast<unsigned char>(bytes[i + 2]));
            output.push_back(kAlphabet[(triple >> 18) & 0x3F]);
            output.push_back(kAlphabet[(triple >> 12) & 0x3F]);
            output.push_back(kAlphabet[(triple >> 6) & 0x3F]);
            output.push_back(kAlphabet[triple & 0x3F]);
            i += 3;
        }

        const size_t remaining = bytes.size() - i;
        if (remaining == 1)
        {
            const uint32_t val = static_cast<uint32_t>(static_cast<unsigned char>(bytes[i])) << 16;
            output.push_back(kAlphabet[(val >> 18) & 0x3F]);
            output.push_back(kAlphabet[(val >> 12) & 0x3F]);
            output.push_back('=');
            output.push_back('=');
        }
        else if (remaining == 2)
        {
            const uint32_t val =
                (static_cast<uint32_t>(static_cast<unsigned char>(bytes[i])) << 16) |
                (static_cast<uint32_t>(static_cast<unsigned char>(bytes[i + 1])) << 8);
            output.push_back(kAlphabet[(val >> 18) & 0x3F]);
            output.push_back(kAlphabet[(val >> 12) & 0x3F]);
            output.push_back(kAlphabet[(val >> 6) & 0x3F]);
            output.push_back('=');
        }

        return output;
    }

    ReconnectDecision NextReconnectAction(uint16_t closeCode, uint32_t httpStatus, uint32_t attempt)
    {
        if (httpStatus == 401)
            return { false, 0, RemoteSyncState::AuthFailed };
        if (closeCode == CloseCodeReplaced)
            return { false, 0, RemoteSyncState::Replaced };

        const uint32_t shift = (std::min)(attempt, 5u);
        const uint32_t delay = (std::min)(30000u, 1000u << shift);
        return { true, delay, RemoteSyncState::Reconnecting };
    }

    std::wstring DefaultDeviceName()
    {
        wchar_t buffer[MAX_COMPUTERNAME_LENGTH + 1]{};
        DWORD size = static_cast<DWORD>(std::size(buffer));
        if (GetComputerNameW(buffer, &size) && size > 0)
            return std::wstring{ buffer, size };
        return L"Windows-PC";
    }

    struct DockRemoteSync::Impl
    {
        explicit Impl(std::wstring version) : appVersion(std::move(version)) {}

        ~Impl()
        {
            {
                std::lock_guard lock{ mutex };
                stopping = true;
                ++generation;
                WipeString(config.token);
            }
            CancelActiveHandles();
            cv.notify_all();
            if (workerThread.joinable())
                workerThread.join();
        }

        void EnsureWorkerStartedLocked()
        {
            if (!workerStarted && !stopping)
            {
                workerStarted = true;
                workerThread = std::thread([this] { WorkerLoop(); });
            }
        }

        void RebuildAggregatedSessionsLocked()
        {
            aggregatedSessions.clear();
            auto previous = std::move(runs);
            runs.clear();
            sessionOwners.clear();
            std::set<std::wstring> activeIds;

            for (const auto& [windowId, entry] : windows)
            {
                for (const auto& session : entry.sessions)
                {
                    if (session.sessionId.empty())
                        continue;
                    if (activeIds.insert(session.sessionId).second)
                    {
                        aggregatedSessions.push_back(session);
                        runs[session.sessionId] = session.runId;
                        if (previous[session.sessionId] != session.runId)
                        {
                            sessionBuffers.erase(session.sessionId);
                            pendingOutput.erase(session.sessionId);
                            pendingSnapshots.erase(session.sessionId);
                        }
                        sessionOwners[session.sessionId] = windowId;
                    }
                }
            }

            for (auto it = sessionBuffers.begin(); it != sessionBuffers.end();)
            {
                if (activeIds.find(it->first) == activeIds.end())
                    it = sessionBuffers.erase(it);
                else
                    ++it;
            }
            for (auto it = pendingOutput.begin(); it != pendingOutput.end();)
            {
                if (activeIds.find(it->first) == activeIds.end())
                    it = pendingOutput.erase(it);
                else
                    ++it;
            }
            for (auto it = pendingSnapshots.begin(); it != pendingSnapshots.end();)
            {
                if (activeIds.find(it->first) == activeIds.end())
                    it = pendingSnapshots.erase(it);
                else
                    ++it;
            }
        }

        bool NotifyStatusIfGeneration(uint64_t expectedGeneration, RemoteSyncState newState, std::wstring detail)
        {
            std::function<void(RemoteSyncState, size_t, std::wstring)> cb;
            size_t count = 0;
            {
                std::lock_guard lock{ mutex };
                if (stopping || generation != expectedGeneration)
                    return false;
                if (state == newState && detail.empty())
                    return true;
                state = newState;
                statusDetail = detail;
                cb = statusCallback;
                count = aggregatedSessions.size();
            }
            if (cb)
                cb(newState, count, std::move(detail));
            return true;
        }

        bool DispatchRemoteInput(const std::wstring& sessionId, std::string utf8Input, std::wstring run = {}, uint64_t epoch = 0, uint64_t expected = 0)
        {
            std::function<void(std::wstring, std::string, std::wstring, uint64_t)> targetCallback;
            {
                std::lock_guard lock{ mutex };
                if (expected && generation != expected) return false;
                const auto ownerIt = sessionOwners.find(sessionId);
                if (ownerIt != sessionOwners.end())
                {
                    if (epoch && (!sourceAllowed || desktop.epoch != epoch || !AcceptRun(run, runs.at(sessionId)))) return false;
                    run = runs.at(sessionId);
                    const auto winIt = windows.find(ownerIt->second);
                    if (winIt != windows.end() && winIt->second.onInput)
                        targetCallback = winIt->second.onInput;
                }
                if (!targetCallback)
                {
                    sessionsSyncDirty = true;
                    cv.notify_all();
                    return false;
                }
            }

            targetCallback(sessionId, std::move(utf8Input), std::move(run), epoch);
            return true;
        }

        void SetActiveHandle(HINTERNET& slot, HINTERNET handle)
        {
            std::lock_guard lock{ handleMutex };
            slot = handle;
        }

        void CloseActiveHandle(HINTERNET& slot)
        {
            HINTERNET toClose = nullptr;
            {
                std::lock_guard lock{ handleMutex };
                toClose = slot;
                slot = nullptr;
            }
            if (toClose)
                WinHttpCloseHandle(toClose);
        }

        void ShutdownAndCloseActiveWsHandle(bool sendGracefulClose)
        {
            HINTERNET toClose = nullptr;
            {
                std::lock_guard lock{ handleMutex };
                toClose = activeWsHandle;
                activeWsHandle = nullptr;
            }
            if (toClose)
            {
                if (sendGracefulClose)
                    WinHttpWebSocketShutdown(toClose, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
                WinHttpCloseHandle(toClose);
            }
        }

        void CancelActiveHandles()
        {
            HINTERNET ws = nullptr;
            HINTERNET req = nullptr;
            {
                std::lock_guard lock{ handleMutex };
                ws = activeWsHandle;
                activeWsHandle = nullptr;
                req = activeRequestHandle;
                activeRequestHandle = nullptr;
            }
            if (ws)
                WinHttpCloseHandle(ws);
            if (req)
                WinHttpCloseHandle(req);
        }

        // 记录 WebSocket 直接返回的错误码。
        // Args: hWebSocket 为已升级的句柄，payload 为消息，result 为本次连接结果。
        // Returns: 是否发送成功。Raises: 内存不足时抛出 std::bad_alloc。
        static bool SendWsText(HINTERNET hWebSocket, const std::string& payload, ConnectionResult& result)
        {
            const DWORD err = WinHttpWebSocketSend(
                hWebSocket,
                WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                const_cast<char*>(payload.data()),
                static_cast<DWORD>(payload.size()));
            if (err == NO_ERROR)
                return true;
            result.reason = L"send_error";
            result.error = err;
            result.detail = L"发送失败，" + DescribeWinHttpError(err);
            return false;
        }

        std::string BuildHelloJson(const ActiveConfig& cfg) const
        {
            Json::Value root(Json::objectValue);
            root["type"] = "hello";
            root["desktopV1"] = true;
            root["allowDesktop"] = cfg.allowDesktop;
            root["deviceId"] = WideToUtf8(cfg.deviceId);
            root["deviceName"] = WideToUtf8(cfg.deviceName);
            root["appVersion"] = WideToUtf8(appVersion);
            return SerializeCompactJson(root);
        }

        static std::string BuildSessionsSyncJson(const std::vector<RemoteSessionDescriptor>& sessions)
        {
            Json::Value root(Json::objectValue);
            root["type"] = "sessions_sync";
            Json::Value arr(Json::arrayValue);
            for (const auto& s : sessions)
            {
                Json::Value item(Json::objectValue);
                item["sessionId"] = WideToUtf8(s.sessionId);
                item["runId"] = WideToUtf8(s.runId);
                item["workspaceId"] = WideToUtf8(s.workspaceId);
                item["workspaceName"] = WideToUtf8(s.workspaceName);
                item["agentId"] = WideToUtf8(s.agentId);
                item["agentName"] = WideToUtf8(s.agentName);
                item["name"] = WideToUtf8(s.name);
                item["cols"] = s.cols;
                item["rows"] = s.rows;
                arr.append(std::move(item));
            }
            root["sessions"] = std::move(arr);
            return SerializeCompactJson(root);
        }

        static std::string BuildSnapshotJson(const std::wstring& sessionId, const std::wstring& run, int32_t cols, int32_t rows, std::string_view utf8Data)
        {
            Json::Value root(Json::objectValue);
            root["type"] = "session_snapshot";
            root["sessionId"] = WideToUtf8(sessionId);
            root["runId"] = WideToUtf8(run);
            root["cols"] = cols;
            root["rows"] = rows;
            root["data"] = Base64Encode(utf8Data);
            return SerializeCompactJson(root);
        }

        static std::string BuildOutputJson(const std::wstring& sessionId, const std::wstring& run, std::string_view utf8Data)
        {
            Json::Value root(Json::objectValue);
            root["type"] = "output";
            root["sessionId"] = WideToUtf8(sessionId);
            root["runId"] = WideToUtf8(run);
            root["data"] = Base64Encode(utf8Data);
            return SerializeCompactJson(root);
        }

        static std::string BuildPingJson()
        {
            Json::Value root(Json::objectValue);
            root["type"] = "ping";
            root["ts"] = static_cast<Json::Int64>(EpochMillisecondsNow());
            return SerializeCompactJson(root);
        }

        // 清除上一连接的权限与待发输入。调用方持有 mutex。
        void ResetDesktopLocked()
        {
            desktop = { desktop.epoch + 1, DesktopState::Offline, config.server, {} };
            requests.clear();
            bound.clear();
            sourceAllowed = false;
            outbox.clear();
            queuedBytes = 0;
        }

        // 在锁外通知各窗口。Args: payload 为空表示状态发生变化。
        void NotifyDesktop(const std::string& payload = {}, uint64_t expectedEpoch = 0)
        {
            decltype(listeners) callbacks;
            uint64_t epoch;
            {
                std::lock_guard lock{ mutex };
                epoch = desktop.epoch;
                if (expectedEpoch && epoch != expectedEpoch) return;
                callbacks = listeners;
            }
            for (const auto& entry : callbacks)
            {
                try { entry.second(epoch, payload); }
                catch (...) {}
            }
        }

        // 校验当前连接的协商和输入。Args: payload 为原始帧，awaitingPong 为心跳标志，expected 为配置代号。
        void HandleServerMessage(const std::string& payload, std::atomic<bool>& awaitingPong, uint64_t expected)
        {
            Json::CharReaderBuilder builder;
            builder["collectComments"] = false;
            Json::Value root;
            std::string errs;
            std::istringstream stream{ payload };
            if (!Json::parseFromStream(builder, stream, &root, &errs) || !root.isObject())
                return;

            const auto& typeNode = root["type"];
            if (!typeNode.isString())
                return;

            const std::string type = typeNode.asString();
            uint64_t epoch{};
            {
                std::lock_guard lock{ mutex };
                if (generation != expected || stopping) return;
                epoch = desktop.epoch;
                if (type == "welcome")
                {
                    if (desktop.state != DesktopState::Offline) return;
                    const bool supported = root["desktopV1"].isBool();
                    sourceAllowed = supported && config.allowDesktop;
                    desktop.state = !supported ? DesktopState::Unsupported :
                        config.viewer && root["desktopV1"].asBool() ? DesktopState::Ready : DesktopState::Unauthorized;
                }
                else if (type != "input" && type != "desktop_input" && type != "pong")
                {
                    if (desktop.state != DesktopState::Ready) return;
                    if (type == "snapshot" || (type == "desktop_error" && root["operation"] == "subscribe"))
                    {
                        const auto id = type == "snapshot" ? root["subscriptionId"].asString() : std::string{};
                        if (!bound.contains(id))
                        {
                            const auto request = requests.find(Target(root));
                            if (request == requests.end()) return;
                            const auto ticket = request->second.lock();
                            requests.erase(request);
                            std::unique_lock<std::mutex> guard;
                            if (ticket) guard = std::unique_lock{ ticket->mutex };
                            if (!ticket || ticket->failed)
                            {
                                if (!id.empty())
                                {
                                    Json::Value cancel;
                                    cancel["type"] = "unsubscribe";
                                    cancel["subscriptionId"] = id;
                                    auto message = Json::writeString(Json::StreamWriterBuilder{}, cancel);
                                    queuedBytes += message.size();
                                    outbox.emplace_back(std::move(message));
                                    cv.notify_all();
                                }
                                return;
                            }
                            ticket->subscription = id;
                            ticket->failed = id.empty();
                            if (!id.empty()) bound.emplace(id, ticket);
                        }
                    }
                    if (type == "session_closed") bound.erase(root["subscriptionId"].asString());
                    if (type == "desktop_catalog" && root["devices"].isArray()) desktop.catalog = payload;
                    else if (type != "snapshot" && type != "output" && type != "session_closed" && type != "desktop_error") return;
                }
            }
            if (type == "welcome" || type == "pong")
            {
                awaitingPong.store(false, std::memory_order_release);
                if (type == "welcome") NotifyDesktop();
            }
            else if (type != "input" && type != "desktop_input")
            {
                NotifyDesktop(payload, epoch);
            }
            else
            {
                const auto& sidNode = root["sessionId"];
                const auto& dataNode = root["data"];
                if (!sidNode.isString() || !dataNode.isString())
                    return;
                std::string inputData = dataNode.asString();
                if (inputData.size() > MaxInboundInputBytes)
                    return;
                const std::wstring sessionId = Utf8ToWide(sidNode.asString());
                if (sessionId.empty())
                    return;
                try
                {
                    if (type == "input")
                        DispatchRemoteInput(sessionId, std::move(inputData), {}, 0, expected);
                    else if (root["runId"].isString())
                        DispatchRemoteInput(sessionId, std::move(inputData), Utf8ToWide(root["runId"].asString()), epoch, expected);
                }
                catch (...)
                {
                }
            }
        }

        // 建立连接，收发会话事件并收集本轮断开原因。
        // Args: cfg 为本轮配置，myGeneration 为配置版本，result 接收诊断信息。
        // Returns: 无。Raises: 内存分配或线程创建失败时抛出异常。
        void RunSingleConnection(const ActiveConfig& cfg, uint64_t myGeneration, ConnectionResult& result)
        {
            const auto& parsed = cfg.endpoint;
            const auto target = EndpointFields(parsed);
            Log(Level::Info, "remote-sync", "connect-start", target);
            const auto warn = [&](const wchar_t* stage, DWORD error) {
                Log(Level::Warn, "remote-sync", "connect-failed",
                    std::wstring{ L"stage=" } + stage + L" " + target + L" win32=" + std::to_wstring(error) +
                        L" detail=" + DescribeWinHttpError(error));
            };
            const auto fail = [&](const wchar_t* stage, DWORD error) {
                warn(stage, error);
                result.reason = L"connect_error";
                result.error = error;
                result.detail = DescribeWinHttpError(error);
            };

            HINTERNET hSession = WinHttpOpen(
                L"AgentDock-RemoteSync/1.0",
                WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS,
                0);
            if (!hSession)
            {
                warn(L"open-auto-proxy", GetLastError());
                hSession = WinHttpOpen(
                    L"AgentDock-RemoteSync/1.0",
                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                    WINHTTP_NO_PROXY_NAME,
                    WINHTTP_NO_PROXY_BYPASS,
                    0);
            }
            if (!hSession)
                return fail(L"open", GetLastError());
            const auto closeSession = wil::scope_exit([&] { WinHttpCloseHandle(hSession); });

            if (!WinHttpSetTimeouts(hSession, 10000, 10000, 15000, 15000))
                warn(L"set-timeouts", GetLastError());

            HINTERNET hConnect = WinHttpConnect(hSession, parsed.host.c_str(), parsed.port, 0);
            if (!hConnect)
                return fail(L"connect", GetLastError());
            const auto closeConnect = wil::scope_exit([&] { WinHttpCloseHandle(hConnect); });

            const DWORD reqFlags = parsed.secure ? WINHTTP_FLAG_SECURE : 0;
            HINTERNET hRequest = WinHttpOpenRequest(
                hConnect,
                L"GET",
                parsed.pathAndQuery.c_str(),
                nullptr,
                WINHTTP_NO_REFERER,
                WINHTTP_DEFAULT_ACCEPT_TYPES,
                reqFlags);
            if (!hRequest)
                return fail(L"open-request", GetLastError());

            SetActiveHandle(activeRequestHandle, hRequest);
            const auto closeRequest = wil::scope_exit([&] { CloseActiveHandle(activeRequestHandle); });
            {
                std::lock_guard lock{ mutex };
                if (stopping || generation != myGeneration)
                    return;
            }

            if (!WinHttpSetOption(hRequest, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0))
                return fail(L"set-option", GetLastError());

            {
                std::wstring authHeader = L"Authorization: Bearer ";
                std::wstring wideToken = Utf8ToWide(cfg.token);
                authHeader.append(wideToken);
                authHeader.append(L"\r\n");
                WipeWString(wideToken);
                const auto wipeAuth = wil::scope_exit([&] { WipeWString(authHeader); });
                if (cfg.viewer && cfg.endpoint.secure)
                {
                    try
                    {
                        auto secret = ReadToken(DesktopTarget(cfg.server));
                        if (secret)
                        {
                            const auto wipeSecret = wil::scope_exit([&] { WipeString(*secret); });
                            if (HasDesktopHeader(*secret))
                            {
                                DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
                                if (!WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)))
                                    return fail(L"redirect-policy", GetLastError());
                                auto wide = Utf8ToWide(*secret);
                                authHeader.append(L"X-Dock-Desktop-Token: ").append(wide).append(L"\r\n");
                                WipeWString(wide);
                            }
                        }
                    }
                    catch (...) {}
                }

                if (!WinHttpAddRequestHeaders(
                        hRequest,
                        authHeader.c_str(),
                        static_cast<DWORD>(authHeader.size()),
                        WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE))
                {
                    return fail(L"add-headers", GetLastError());
                }
            }

            if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
                return fail(L"send-request", GetLastError());

            if (!WinHttpReceiveResponse(hRequest, nullptr))
                return fail(L"receive-response", GetLastError());

            DWORD statusCode = 0;
            DWORD statusSize = sizeof(statusCode);
            if (!WinHttpQueryHeaders(
                    hRequest,
                    WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX,
                    &statusCode,
                    &statusSize,
                    WINHTTP_NO_HEADER_INDEX))
            {
                return fail(L"query-status", GetLastError());
            }
            result.httpStatus = statusCode;
            if (statusCode != 101)
            {
                result.reason = L"http_upgrade";
                result.detail = L"HTTP " + std::to_wstring(statusCode);
                Log(Level::Warn, "remote-sync", statusCode == 401 ? "auth-failed" : "connect-failed",
                    L"stage=http-upgrade http_status=" + std::to_wstring(statusCode) + L" " + target);
                return;
            }

            HINTERNET hWebSocket = WinHttpWebSocketCompleteUpgrade(hRequest, 0);
            if (!hWebSocket)
                return fail(L"complete-upgrade", GetLastError());

            // Upgrade succeeded; request handle is no longer needed.
            CloseActiveHandle(activeRequestHandle);
            SetActiveHandle(activeWsHandle, hWebSocket);
            const auto closeWs = wil::scope_exit([&] { CloseActiveHandle(activeWsHandle); });
            {
                std::lock_guard lock{ mutex };
                if (stopping || generation != myGeneration)
                    return;
            }

            // Disable receive timeout on upgraded WebSocket so idle connections stay open.
            DWORD zeroTimeout = 0;
            if (!WinHttpSetOption(hWebSocket, WINHTTP_OPTION_RECEIVE_TIMEOUT, &zeroTimeout, sizeof(zeroTimeout)))
                warn(L"receive-timeout", GetLastError());

            result.connected = true;

            // Initial handshake sequence: hello -> sessions_sync -> session_snapshot for each buffered session.
            if (!SendWsText(hWebSocket, BuildHelloJson(cfg), result))
                return;

            std::vector<RemoteSessionDescriptor> initialSessions;
            std::vector<std::tuple<std::wstring, std::wstring, int32_t, int32_t, std::string>> initialSnapshots;
            {
                std::lock_guard lock{ mutex };
                if (stopping || generation != myGeneration)
                    return;
                initialSessions = aggregatedSessions;
                sessionsSyncDirty = false;
                pendingSnapshots.clear();
                for (const auto& s : initialSessions)
                {
                    const auto bufIt = sessionBuffers.find(s.sessionId);
                    if (bufIt != sessionBuffers.end() && !bufIt->second.empty())
                        initialSnapshots.emplace_back(s.sessionId, s.runId, s.cols, s.rows, bufIt->second);
                    pendingOutput.erase(s.sessionId);
                }
            }

            if (!SendWsText(hWebSocket, BuildSessionsSyncJson(initialSessions), result))
                return;

            for (const auto& [sid, run, cols, rows, data] : initialSnapshots)
            {
                if (!SendWsText(hWebSocket, BuildSnapshotJson(sid, run, cols, rows, data), result))
                    return;
            }

            if (!NotifyStatusIfGeneration(myGeneration, RemoteSyncState::Connected, L""))
                return;
            Log(Level::Info, "remote-sync", "connected", target + L" sessions=" + std::to_wstring(initialSessions.size()));

            std::atomic<bool> disconnected{ false };
            // 接收线程独占写入，主线程在 join 后读取。
            USHORT rxCloseCode{};
            DWORD rxError{};
            std::atomic<bool> awaitingPong{ false };

            std::thread receiverThread([&] {
                std::string message;
                bool dropMessage = false;
                char chunk[8192];
                for (;;)
                {
                    DWORD bytesRead = 0;
                    WINHTTP_WEB_SOCKET_BUFFER_TYPE bufferType = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
                    const DWORD err = WinHttpWebSocketReceive(
                        hWebSocket,
                        chunk,
                        static_cast<DWORD>(sizeof(chunk)),
                        &bytesRead,
                        &bufferType);
                    if (err == ERROR_WINHTTP_TIMEOUT)
                    {
                        if (disconnected.load(std::memory_order_acquire))
                            break;
                        continue;
                    }
                    if (err != NO_ERROR)
                    {
                        rxError = err;
                        disconnected.store(true, std::memory_order_release);
                        cv.notify_all();
                        break;
                    }
                    if (bufferType == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE)
                    {
                        USHORT closeStatus = 0;
                        char reasonBuf[128]{};
                        DWORD reasonLen = 0;
                        if (WinHttpWebSocketQueryCloseStatus(
                                hWebSocket,
                                &closeStatus,
                                reasonBuf,
                                static_cast<DWORD>(sizeof(reasonBuf)),
                                &reasonLen) == NO_ERROR)
                        {
                            rxCloseCode = closeStatus;
                        }
                        disconnected.store(true, std::memory_order_release);
                        cv.notify_all();
                        break;
                    }

                    if (bytesRead > 0 && !dropMessage)
                    {
                        if (message.size() + bytesRead <= MaxInboundFrameBytes)
                        {
                            message.append(chunk, bytesRead);
                        }
                        else
                        {
                            message.clear();
                            dropMessage = true;
                        }
                    }

                    if (bufferType == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE)
                    {
                        if (!dropMessage && !message.empty())
                            HandleServerMessage(message, awaitingPong, myGeneration);
                        message.clear();
                        dropMessage = false;
                    }
                    else if (bufferType == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE)
                    {
                        message.clear();
                        dropMessage = false;
                    }
                }
            });

            auto lastFlush = std::chrono::steady_clock::now();
            auto lastPing = std::chrono::steady_clock::now();
            auto pingSentAt = lastPing;

            for (;;)
            {
                bool shouldSendSync = false;
                std::vector<RemoteSessionDescriptor> syncSessions;
                std::vector<std::tuple<std::wstring, std::wstring, int32_t, int32_t, std::string>> snapshotsToSend;
                std::vector<std::tuple<std::wstring, std::wstring, std::string>> outputsToSend;
                std::vector<std::string> requests;

                {
                    std::unique_lock lock{ mutex };
                    const auto now = std::chrono::steady_clock::now();
                    auto nextWake = lastPing + PingInterval;
                    if (awaitingPong.load(std::memory_order_acquire))
                        nextWake = (std::min)(nextWake, pingSentAt + PongTimeout);

                    const bool hasOutput = !pendingOutput.empty();
                    if (hasOutput)
                        nextWake = (std::min)(nextWake, lastFlush + OutputFlushInterval);

                    if (!stopping && generation == myGeneration && !disconnected.load(std::memory_order_acquire) &&
                        !sessionsSyncDirty && outbox.empty() && pendingSnapshots.empty())
                    {
                        if (!hasOutput)
                        {
                            cv.wait_until(lock, nextWake, [&] {
                                return stopping || generation != myGeneration ||
                                       disconnected.load(std::memory_order_acquire) ||
                                       sessionsSyncDirty || !outbox.empty() || !pendingSnapshots.empty() || !pendingOutput.empty();
                            });
                        }
                        else if (now < lastFlush + OutputFlushInterval)
                        {
                            cv.wait_until(lock, nextWake, [&] {
                                return stopping || generation != myGeneration ||
                                       disconnected.load(std::memory_order_acquire) ||
                                       sessionsSyncDirty || !outbox.empty() || !pendingSnapshots.empty();
                            });
                        }
                    }

                    if (stopping || generation != myGeneration || disconnected.load(std::memory_order_acquire))
                        break;

                    requests.swap(outbox);
                    queuedBytes = 0;
                    if (sessionsSyncDirty)
                    {
                        shouldSendSync = true;
                        syncSessions = aggregatedSessions;
                        sessionsSyncDirty = false;
                    }

                    if (!pendingSnapshots.empty())
                    {
                        for (const auto& [sid, req] : pendingSnapshots)
                        {
                            const auto bufIt = sessionBuffers.find(sid);
                            if (bufIt != sessionBuffers.end() && !bufIt->second.empty())
                                snapshotsToSend.emplace_back(sid, runs.at(sid), req.cols, req.rows, bufIt->second);
                            pendingOutput.erase(sid);
                        }
                        pendingSnapshots.clear();
                    }

                    const auto afterWait = std::chrono::steady_clock::now();
                    if (!pendingOutput.empty() && afterWait >= lastFlush + OutputFlushInterval)
                    {
                        for (auto it = pendingOutput.begin(); it != pendingOutput.end();)
                        {
                            if (it->second.empty())
                            {
                                it = pendingOutput.erase(it);
                                continue;
                            }
                            const size_t chunkLen = SafeUtf8ChunkLength(it->second, MaxOutputFrameBytes);
                            outputsToSend.emplace_back(it->first, runs.at(it->first), it->second.substr(0, chunkLen));
                            it->second.erase(0, chunkLen);
                            if (it->second.empty())
                                it = pendingOutput.erase(it);
                            else
                                ++it;
                        }
                        lastFlush = afterWait;
                    }
                }

                if (shouldSendSync && !SendWsText(hWebSocket, BuildSessionsSyncJson(syncSessions), result))
                    break;

                for (const auto& frame : requests)
                    if (!SendWsText(hWebSocket, frame, result))
                    {
                        disconnected = true;
                        break;
                    }
                if (disconnected) break;

                bool sendFailed = false;
                for (const auto& [sid, run, cols, rows, data] : snapshotsToSend)
                {
                    if (!SendWsText(hWebSocket, BuildSnapshotJson(sid, run, cols, rows, data), result))
                    {
                        sendFailed = true;
                        break;
                    }
                }
                if (sendFailed)
                    break;

                for (const auto& [sid, run, data] : outputsToSend)
                {
                    if (!SendWsText(hWebSocket, BuildOutputJson(sid, run, data), result))
                    {
                        sendFailed = true;
                        break;
                    }
                }
                if (sendFailed)
                    break;

                const auto now = std::chrono::steady_clock::now();
                if (awaitingPong.load(std::memory_order_acquire))
                {
                    if (now - pingSentAt >= PongTimeout)
                    {
                        result.reason = L"pong_timeout";
                        result.detail = L"心跳响应超时";
                        break;
                    }
                }
                else if (now - lastPing >= PingInterval)
                {
                    if (!SendWsText(hWebSocket, BuildPingJson(), result))
                        break;
                    awaitingPong.store(true, std::memory_order_release);
                    pingSentAt = now;
                    lastPing = now;
                }
            }

            disconnected.store(true, std::memory_order_release);
            bool sendGracefulClose = false;
            {
                std::lock_guard lock{ mutex };
                sendGracefulClose = !stopping && generation == myGeneration;
            }
            // Atomically claim and close activeWsHandle once so CancelActiveHandles() never races on shutdown.
            ShutdownAndCloseActiveWsHandle(sendGracefulClose);
            if (receiverThread.joinable())
                receiverThread.join();

            result.closeCode = rxCloseCode;
            if (sendGracefulClose && result.detail.empty())
            {
                result.error = rxError;
                result.reason = rxError ? L"receive_error" : L"close_frame";
                result.detail = rxError ? L"接收失败，" + DescribeWinHttpError(rxError) :
                                          L"服务端关闭连接，关闭码 " + std::to_wstring(rxCloseCode);
            }
        }

        void WorkerLoop()
        {
            for (;;)
            {
                ActiveConfig localCfg;
                uint64_t myGeneration = 0;
                {
                    std::unique_lock lock{ mutex };
                    cv.wait(lock, [&] {
                        return stopping || (desiredEnabled && configValid && !halted);
                    });
                    if (stopping)
                        return;
                    localCfg = config;
                    myGeneration = generation;
                }
                const auto wipeLocalToken = wil::scope_exit([&] { WipeString(localCfg.token); });

                if (!NotifyStatusIfGeneration(myGeneration, RemoteSyncState::Connecting, L""))
                    continue;

                ConnectionResult result;
                RunSingleConnection(localCfg, myGeneration, result);
                {
                    std::lock_guard lock{ mutex };
                    ResetDesktopLocked();
                }
                NotifyDesktop();

                uint32_t delayMs = 0;
                RemoteSyncState nextState = RemoteSyncState::Reconnecting;
                bool shouldRetry = false;
                bool configChangedOrStopped = false;

                {
                    std::lock_guard lock{ mutex };
                    if (stopping || generation != myGeneration || !desiredEnabled || !configValid)
                    {
                        configChangedOrStopped = true;
                        result.reason = L"cancelled";
                    }
                    else
                    {
                        if (result.connected)
                            reconnectAttempt = 0;
                        const auto decision = NextReconnectAction(result.closeCode, result.httpStatus, reconnectAttempt);
                        shouldRetry = decision.shouldRetry;
                        delayMs = decision.delayMs;
                        nextState = decision.nextState;
                        if (shouldRetry)
                            ++reconnectAttempt;
                        else
                            halted = true;
                    }
                }

                const auto nextName = configChangedOrStopped ? L"cancelled" :
                                      nextState == RemoteSyncState::AuthFailed ? L"AuthFailed" :
                                      nextState == RemoteSyncState::Replaced ? L"Replaced" : L"Reconnecting";
                Log(Level::Warn, "remote-sync", "disconnected",
                    L"reason=" + std::wstring{ result.reason } + L" close_code=" + std::to_wstring(result.closeCode) +
                        L" win32=" + std::to_wstring(result.error) + L" next_retry_ms=" + std::to_wstring(delayMs) +
                        L" next_state=" + nextName);
                if (configChangedOrStopped)
                    continue;

                if (!shouldRetry)
                {
                    std::wstring detail;
                    if (nextState == RemoteSyncState::AuthFailed)
                        detail = L"HTTP 401";
                    else if (nextState == RemoteSyncState::Replaced)
                        detail = L"Close 4001";
                    NotifyStatusIfGeneration(myGeneration, nextState, std::move(detail));
                    continue;
                }

                if (!NotifyStatusIfGeneration(myGeneration, RemoteSyncState::Reconnecting, std::move(result.detail)))
                    continue;

                std::unique_lock lock{ mutex };
                cv.wait_for(lock, std::chrono::milliseconds(delayMs), [&] {
                    return stopping || generation != myGeneration || !desiredEnabled || !configValid;
                });
            }
        }

        std::wstring appVersion;

        mutable std::mutex mutex;
        std::condition_variable cv;
        bool stopping{};
        bool workerStarted{};
        std::thread workerThread;

        bool desiredEnabled{};
        bool configValid{};
        bool halted{};
        uint64_t generation{};
        std::unordered_map<std::wstring, std::wstring> runs;
        DesktopStatus desktop;
        bool sourceAllowed{};
        size_t queuedBytes{};
        std::vector<std::string> outbox;
        std::map<uint64_t, std::function<void(uint64_t, const std::string&)>> listeners;
        // 提取完整订阅目标。Args: frame 为请求或首帧。Returns: 匹配键。
        static std::vector<std::string> Target(const Json::Value& frame)
        {
            return { frame["deviceId"].asString(), frame["workspaceId"].asString(),
                     frame["sessionId"].asString(), frame["runId"].asString() };
        }
        std::multimap<std::vector<std::string>, std::weak_ptr<Ticket>> requests;
        std::map<std::string, std::weak_ptr<Ticket>> bound;
        uint32_t reconnectAttempt{};
        RemoteSyncState state{ RemoteSyncState::Disabled };
        std::wstring statusDetail;
        ActiveConfig config;

        std::map<uint64_t, WindowEntry> windows;
        std::vector<RemoteSessionDescriptor> aggregatedSessions;
        std::unordered_map<std::wstring, uint64_t> sessionOwners;
        std::unordered_map<std::wstring, std::string> sessionBuffers;
        std::unordered_map<std::wstring, std::string> pendingOutput;
        std::unordered_map<std::wstring, SnapshotRequest> pendingSnapshots;
        bool sessionsSyncDirty{};

        std::function<void(RemoteSyncState, size_t, std::wstring)> statusCallback;

        std::mutex handleMutex;
        HINTERNET activeRequestHandle{};
        HINTERNET activeWsHandle{};
    };

    DockRemoteSync::DockRemoteSync(std::wstring appVersion)
        : _impl(std::make_unique<Impl>(std::move(appVersion)))
    {
    }

    DockRemoteSync::~DockRemoteSync() = default;

    void DockRemoteSync::Configure(const DockRemoteSyncSettings& settings, std::optional<std::string> tokenOverride)
    {
        const auto wipeOverride = wil::scope_exit([&] {
            if (tokenOverride.has_value())
                WipeString(*tokenOverride);
        });

        if (!settings.enabled)
        {
            Log(Level::Info, "remote-sync", "configured", L"enabled=false state=Disabled");
            std::function<void(RemoteSyncState, size_t, std::wstring)> cb;
            size_t count = 0;
            {
                std::lock_guard lock{ _impl->mutex };
                _impl->desiredEnabled = false;
                _impl->configValid = false;
                _impl->halted = false;
                _impl->reconnectAttempt = 0;
                ++_impl->generation;
                _impl->config.server.clear();
                _impl->ResetDesktopLocked();
                WipeString(_impl->config.token);
                _impl->config.endpoint = {};
                _impl->statusDetail.clear();
                _impl->pendingOutput.clear();
                _impl->pendingSnapshots.clear();
                _impl->state = RemoteSyncState::Disabled;
                cb = _impl->statusCallback;
                count = _impl->aggregatedSessions.size();
            }
            _impl->CancelActiveHandles();
            _impl->NotifyDesktop();
            _impl->cv.notify_all();
            if (cb)
                cb(RemoteSyncState::Disabled, count, L"");
            return;
        }

        const auto normalizedUrl = NormalizeAgentWsUrl(settings.serverUrl);
        const auto endpoint = normalizedUrl ? ParseNormalizedWsUrl(*normalizedUrl) : std::nullopt;
        std::optional<std::string> resolvedToken;
        if (tokenOverride.has_value())
        {
            resolvedToken = std::move(*tokenOverride);
        }
        else
        {
            try
            {
                resolvedToken = ReadToken();
            }
            catch (...)
            {
                resolvedToken = std::nullopt;
            }
        }
        const auto wipeResolved = wil::scope_exit([&] {
            if (resolvedToken.has_value())
                WipeString(*resolvedToken);
        });

        if (!endpoint || !resolvedToken.has_value() || resolvedToken->empty())
        {
            std::function<void(RemoteSyncState, size_t, std::wstring)> cb;
            size_t count = 0;
            const std::wstring detail = !endpoint ? L"服务端地址无效" : L"缺少接入密钥";
            Log(Level::Warn, "remote-sync", "configured", !endpoint ?
                L"enabled=true state=Misconfigured reason=invalid_url" :
                L"enabled=true state=Misconfigured reason=missing_token " + EndpointFields(*endpoint));
            {
                std::lock_guard lock{ _impl->mutex };
                _impl->desiredEnabled = true;
                _impl->configValid = false;
                _impl->halted = false;
                _impl->reconnectAttempt = 0;
                ++_impl->generation;
                _impl->config.server.clear();
                _impl->ResetDesktopLocked();
                WipeString(_impl->config.token);
                _impl->config.endpoint = {};
                _impl->statusDetail = detail;
                _impl->state = RemoteSyncState::Misconfigured;
                cb = _impl->statusCallback;
                count = _impl->aggregatedSessions.size();
            }
            _impl->CancelActiveHandles();
            _impl->NotifyDesktop();
            _impl->cv.notify_all();
            if (cb)
                cb(RemoteSyncState::Misconfigured, count, detail);
            return;
        }

        Log(Level::Info, "remote-sync", "configured", L"enabled=true state=Connecting " + EndpointFields(*endpoint));
        std::wstring deviceId;
        try
        {
            deviceId = EnsureDeviceId(settings.deviceId);
        }
        catch (...)
        {
            deviceId = settings.deviceId.empty() ? L"agent-dock-device" : settings.deviceId;
        }
        const std::wstring deviceName = settings.deviceName.empty() ? DefaultDeviceName() : settings.deviceName;

        std::function<void(RemoteSyncState, size_t, std::wstring)> cb;
        size_t count = 0;
        {
            std::lock_guard lock{ _impl->mutex };
            WipeString(_impl->config.token);
            _impl->config.endpoint = *endpoint;
            _impl->config.server = *normalizedUrl;
            _impl->config.viewer = !tokenOverride && !DesktopTarget(settings.serverUrl).empty();
            _impl->config.allowDesktop = settings.allowDesktop && !DesktopTarget(settings.serverUrl).empty();
            _impl->config.token = std::move(*resolvedToken);
            _impl->config.deviceId = std::move(deviceId);
            _impl->config.deviceName = deviceName;
            _impl->desiredEnabled = true;
            _impl->configValid = true;
            _impl->halted = false;
            _impl->reconnectAttempt = 0;
            ++_impl->generation;
            _impl->ResetDesktopLocked();
            _impl->state = RemoteSyncState::Connecting;
            _impl->statusDetail.clear();
            _impl->EnsureWorkerStartedLocked();
            cb = _impl->statusCallback;
            count = _impl->aggregatedSessions.size();
        }
        _impl->CancelActiveHandles();
        _impl->NotifyDesktop();
        _impl->cv.notify_all();
        if (cb)
            cb(RemoteSyncState::Connecting, count, L"");
    }

    DesktopStatus DockRemoteSync::Desktop() const
    {
        std::lock_guard lock{ _impl->mutex };
        return _impl->desktop;
    }

    void DockRemoteSync::ListenDesktop(uint64_t windowId, std::function<void(uint64_t, const std::string&)> callback)
    {
        std::lock_guard lock{ _impl->mutex };
        if (callback) _impl->listeners[windowId] = std::move(callback);
        else _impl->listeners.erase(windowId);
    }

    bool DockRemoteSync::AllowsDesktopInput(uint64_t epoch) const
    {
        std::lock_guard lock{ _impl->mutex };
        return _impl->desktop.epoch == epoch && _impl->sourceAllowed;
    }

    bool DockRemoteSync::SendDesktop(uint64_t epoch, std::string frame, std::shared_ptr<Ticket> ticket)
    {
        if (frame.size() > 512 * 1024) return false;
        Json::CharReaderBuilder builder;
        builder["rejectDupKeys"] = true;
        builder["failIfExtra"] = true;
        Json::Value root;
        std::istringstream input{ frame };
        std::string errors;
        if (!Json::parseFromStream(builder, input, &root, &errors) || !root.isObject() || !root["type"].isString()) return false;
        const auto type = root["type"].asString();
        if (type == "desktop_input")
        {
            if (!root["data"].isString() || root["data"].asString().size() > MaxInboundInputBytes) return false;
        }
        else if (type != "subscribe" && type != "unsubscribe") return false;
        std::lock_guard lock{ _impl->mutex };
        if (_impl->desktop.state != DesktopState::Ready || _impl->desktop.epoch != epoch ||
            _impl->queuedBytes + frame.size() > 4 * 1024 * 1024 || _impl->outbox.size() >= 4096) return false;
        if (type == "subscribe")
        {
            if (!ticket || _impl->requests.size() >= 128) return false;
            _impl->requests.emplace(Impl::Target(root), ticket);
        }
        if (type == "unsubscribe") _impl->bound.erase(root["subscriptionId"].asString());
        _impl->queuedBytes += frame.size();
        _impl->outbox.emplace_back(std::move(frame));
        _impl->cv.notify_all();
        return true;
    }

    void DockRemoteSync::ReconnectNow()
    {
        std::function<void(RemoteSyncState, size_t, std::wstring)> cb;
        size_t count = 0;
        bool started = false;
        {
            std::lock_guard lock{ _impl->mutex };
            if (!_impl->desiredEnabled || !_impl->configValid)
                return;
            _impl->halted = false;
            _impl->reconnectAttempt = 0;
            ++_impl->generation;
            _impl->ResetDesktopLocked();
            _impl->state = RemoteSyncState::Connecting;
            _impl->EnsureWorkerStartedLocked();
            _impl->statusDetail.clear();
            cb = _impl->statusCallback;
            count = _impl->aggregatedSessions.size();
            started = true;
        }
        if (started)
        {
            _impl->CancelActiveHandles();
            _impl->NotifyDesktop();
            _impl->cv.notify_all();
            if (cb)
                cb(RemoteSyncState::Connecting, count, L"");
        }
    }

    void DockRemoteSync::RegisterWindow(uint64_t windowId, std::function<void(std::wstring, std::string, std::wstring, uint64_t)> onInput)
    {
        std::lock_guard lock{ _impl->mutex };
        _impl->windows[windowId].onInput = std::move(onInput);
    }

    void DockRemoteSync::UnregisterWindow(uint64_t windowId)
    {
        std::function<void(RemoteSyncState, size_t, std::wstring)> cb;
        RemoteSyncState currentState = RemoteSyncState::Disabled;
        std::wstring detail;
        size_t count = 0;
        {
            std::lock_guard lock{ _impl->mutex };
            _impl->listeners.erase(windowId);
            if (_impl->windows.erase(windowId) == 0)
                return;
            _impl->RebuildAggregatedSessionsLocked();
            _impl->sessionsSyncDirty = true;
            cb = _impl->statusCallback;
            currentState = _impl->state;
            detail = _impl->statusDetail;
            count = _impl->aggregatedSessions.size();
        }
        _impl->cv.notify_all();
        if (cb)
            cb(currentState, count, std::move(detail));
    }

    void DockRemoteSync::UpdateWindowSessions(uint64_t windowId, std::vector<RemoteSessionDescriptor> sessions)
    {
        std::function<void(RemoteSyncState, size_t, std::wstring)> cb;
        RemoteSyncState currentState = RemoteSyncState::Disabled;
        std::wstring detail;
        size_t count = 0;
        {
            std::lock_guard lock{ _impl->mutex };
            _impl->windows[windowId].sessions = std::move(sessions);
            _impl->RebuildAggregatedSessionsLocked();
            _impl->sessionsSyncDirty = true;
            cb = _impl->statusCallback;
            currentState = _impl->state;
            detail = _impl->statusDetail;
            count = _impl->aggregatedSessions.size();
        }
        _impl->cv.notify_all();
        if (cb)
            cb(currentState, count, std::move(detail));
    }

    void DockRemoteSync::SeedSessionSnapshot(const std::wstring& sessionId, int32_t cols, int32_t rows, std::string_view utf8Text, std::wstring_view runId)
    {
        if (sessionId.empty())
            return;
        {
            std::lock_guard lock{ _impl->mutex };
            const auto live = _impl->runs.find(sessionId);
            if (live == _impl->runs.end() || live->second != runId) return;
            AppendUtf8RingBuffer(_impl->sessionBuffers[sessionId], utf8Text, DefaultSessionBufferBytes);
            _impl->pendingSnapshots[sessionId] = SnapshotRequest{ cols, rows };
        }
        _impl->cv.notify_all();
    }

    void DockRemoteSync::PushSessionOutput(const std::wstring& sessionId, std::string_view utf8Chunk, std::wstring_view runId)
    {
        if (sessionId.empty() || utf8Chunk.empty())
            return;
        {
            std::lock_guard lock{ _impl->mutex };
            const auto live = _impl->runs.find(sessionId);
            if (live == _impl->runs.end() || live->second != runId) return;
            AppendUtf8RingBuffer(_impl->sessionBuffers[sessionId], utf8Chunk, DefaultSessionBufferBytes);
            if (_impl->desiredEnabled && _impl->configValid)
                AppendUtf8RingBuffer(_impl->pendingOutput[sessionId], utf8Chunk, DefaultSessionBufferBytes);
        }
        _impl->cv.notify_all();
    }

    bool DockRemoteSync::DispatchRemoteInputForTest(const std::wstring& sessionId, std::string utf8Input)
    {
        return _impl->DispatchRemoteInput(sessionId, std::move(utf8Input));
    }

    void DockRemoteSync::SetStatusCallback(std::function<void(RemoteSyncState state, size_t syncedSessions, std::wstring detail)> callback)
    {
        std::lock_guard lock{ _impl->mutex };
        _impl->statusCallback = std::move(callback);
    }

    RemoteSyncState DockRemoteSync::CurrentState() const
    {
        std::lock_guard lock{ _impl->mutex };
        return _impl->state;
    }

    RemoteSyncStatus DockRemoteSync::CurrentStatus() const
    {
        std::lock_guard lock{ _impl->mutex };
        return { _impl->state, _impl->aggregatedSessions.size(), _impl->statusDetail };
    }

    size_t DockRemoteSync::SyncedSessionCount() const
    {
        std::lock_guard lock{ _impl->mutex };
        return _impl->aggregatedSessions.size();
    }
}

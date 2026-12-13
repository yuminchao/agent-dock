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
        constexpr auto OutputFlushInterval = std::chrono::milliseconds(40);
        constexpr auto PingInterval = std::chrono::seconds(30);
        constexpr auto PongTimeout = std::chrono::seconds(15);
        constexpr size_t MaxInboundFrameBytes = 256 * 1024;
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
            std::function<void(std::wstring, std::string)> onInput;
            std::vector<RemoteSessionDescriptor> sessions;
        };

        struct SnapshotRequest
        {
            int32_t cols{ 120 };
            int32_t rows{ 36 };
        };

        struct ActiveConfig
        {
            std::wstring wsUrl;
            std::string token;
            std::wstring deviceId;
            std::wstring deviceName;
        };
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
                cb = statusCallback;
                count = aggregatedSessions.size();
            }
            if (cb)
                cb(newState, count, std::move(detail));
            return true;
        }

        bool DispatchRemoteInput(const std::wstring& sessionId, std::string utf8Input)
        {
            std::function<void(std::wstring, std::string)> targetCallback;
            {
                std::lock_guard lock{ mutex };
                const auto ownerIt = sessionOwners.find(sessionId);
                if (ownerIt != sessionOwners.end())
                {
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

            targetCallback(sessionId, std::move(utf8Input));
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

        static bool SendWsText(HINTERNET hWebSocket, const std::string& payload)
        {
            if (!hWebSocket)
                return false;
            const DWORD err = WinHttpWebSocketSend(
                hWebSocket,
                WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                const_cast<char*>(payload.data()),
                static_cast<DWORD>(payload.size()));
            return err == NO_ERROR;
        }

        std::string BuildHelloJson(const ActiveConfig& cfg) const
        {
            Json::Value root(Json::objectValue);
            root["type"] = "hello";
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

        static std::string BuildSnapshotJson(const std::wstring& sessionId, int32_t cols, int32_t rows, std::string_view utf8Data)
        {
            Json::Value root(Json::objectValue);
            root["type"] = "session_snapshot";
            root["sessionId"] = WideToUtf8(sessionId);
            root["cols"] = cols;
            root["rows"] = rows;
            root["data"] = Base64Encode(utf8Data);
            return SerializeCompactJson(root);
        }

        static std::string BuildOutputJson(const std::wstring& sessionId, std::string_view utf8Data)
        {
            Json::Value root(Json::objectValue);
            root["type"] = "output";
            root["sessionId"] = WideToUtf8(sessionId);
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

        void HandleServerMessage(const std::string& payload, std::atomic<bool>& awaitingPong)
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
            if (type == "welcome" || type == "pong")
            {
                awaitingPong.store(false, std::memory_order_release);
            }
            else if (type == "input")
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
                    DispatchRemoteInput(sessionId, std::move(inputData));
                }
                catch (...)
                {
                }
            }
        }

        void RunSingleConnection(const ActiveConfig& cfg, uint64_t myGeneration, uint16_t& outCloseCode, uint32_t& outHttpStatus, bool& outConnectedOnce)
        {
            outCloseCode = 0;
            outHttpStatus = 0;
            outConnectedOnce = false;

            const auto parsed = ParseNormalizedWsUrl(cfg.wsUrl);
            if (!parsed.has_value())
                return;

            HINTERNET hSession = WinHttpOpen(
                L"AgentDock-RemoteSync/1.0",
                WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS,
                0);
            if (!hSession)
            {
                hSession = WinHttpOpen(
                    L"AgentDock-RemoteSync/1.0",
                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                    WINHTTP_NO_PROXY_NAME,
                    WINHTTP_NO_PROXY_BYPASS,
                    0);
            }
            if (!hSession)
                return;
            const auto closeSession = wil::scope_exit([&] { WinHttpCloseHandle(hSession); });

            WinHttpSetTimeouts(hSession, 10000, 10000, 15000, 15000);

            HINTERNET hConnect = WinHttpConnect(hSession, parsed->host.c_str(), parsed->port, 0);
            if (!hConnect)
                return;
            const auto closeConnect = wil::scope_exit([&] { WinHttpCloseHandle(hConnect); });

            const DWORD reqFlags = parsed->secure ? WINHTTP_FLAG_SECURE : 0;
            HINTERNET hRequest = WinHttpOpenRequest(
                hConnect,
                L"GET",
                parsed->pathAndQuery.c_str(),
                nullptr,
                WINHTTP_NO_REFERER,
                WINHTTP_DEFAULT_ACCEPT_TYPES,
                reqFlags);
            if (!hRequest)
                return;

            SetActiveHandle(activeRequestHandle, hRequest);
            const auto closeRequest = wil::scope_exit([&] { CloseActiveHandle(activeRequestHandle); });
            {
                std::lock_guard lock{ mutex };
                if (stopping || generation != myGeneration)
                    return;
            }

            if (!WinHttpSetOption(hRequest, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0))
                return;

            {
                std::wstring authHeader = L"Authorization: Bearer ";
                std::wstring wideToken = Utf8ToWide(cfg.token);
                authHeader.append(wideToken);
                authHeader.append(L"\r\n");
                WipeWString(wideToken);
                const auto wipeAuth = wil::scope_exit([&] { WipeWString(authHeader); });

                if (!WinHttpAddRequestHeaders(
                        hRequest,
                        authHeader.c_str(),
                        static_cast<DWORD>(authHeader.size()),
                        WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE))
                {
                    return;
                }
            }

            if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
                return;

            if (!WinHttpReceiveResponse(hRequest, nullptr))
                return;

            DWORD statusCode = 0;
            DWORD statusSize = sizeof(statusCode);
            if (WinHttpQueryHeaders(
                    hRequest,
                    WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX,
                    &statusCode,
                    &statusSize,
                    WINHTTP_NO_HEADER_INDEX))
            {
                outHttpStatus = statusCode;
            }
            if (outHttpStatus != 101)
                return;

            HINTERNET hWebSocket = WinHttpWebSocketCompleteUpgrade(hRequest, 0);
            if (!hWebSocket)
                return;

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
            WinHttpSetOption(hWebSocket, WINHTTP_OPTION_RECEIVE_TIMEOUT, &zeroTimeout, sizeof(zeroTimeout));

            outConnectedOnce = true;

            // Initial handshake sequence: hello -> sessions_sync -> session_snapshot for each buffered session.
            if (!SendWsText(hWebSocket, BuildHelloJson(cfg)))
                return;

            std::vector<RemoteSessionDescriptor> initialSessions;
            std::vector<std::tuple<std::wstring, int32_t, int32_t, std::string>> initialSnapshots;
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
                        initialSnapshots.emplace_back(s.sessionId, s.cols, s.rows, bufIt->second);
                    pendingOutput.erase(s.sessionId);
                }
            }

            if (!SendWsText(hWebSocket, BuildSessionsSyncJson(initialSessions)))
                return;

            for (const auto& [sid, cols, rows, data] : initialSnapshots)
            {
                if (!SendWsText(hWebSocket, BuildSnapshotJson(sid, cols, rows, data)))
                    return;
            }

            if (!NotifyStatusIfGeneration(myGeneration, RemoteSyncState::Connected, L""))
                return;

            std::atomic<bool> disconnected{ false };
            std::atomic<uint16_t> rxCloseCode{ 0 };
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
                            rxCloseCode.store(closeStatus, std::memory_order_release);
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
                            HandleServerMessage(message, awaitingPong);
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
                std::vector<std::tuple<std::wstring, int32_t, int32_t, std::string>> snapshotsToSend;
                std::vector<std::pair<std::wstring, std::string>> outputsToSend;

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
                        !sessionsSyncDirty && pendingSnapshots.empty())
                    {
                        if (!hasOutput)
                        {
                            cv.wait_until(lock, nextWake, [&] {
                                return stopping || generation != myGeneration ||
                                       disconnected.load(std::memory_order_acquire) ||
                                       sessionsSyncDirty || !pendingSnapshots.empty() || !pendingOutput.empty();
                            });
                        }
                        else if (now < lastFlush + OutputFlushInterval)
                        {
                            cv.wait_until(lock, nextWake, [&] {
                                return stopping || generation != myGeneration ||
                                       disconnected.load(std::memory_order_acquire) ||
                                       sessionsSyncDirty || !pendingSnapshots.empty();
                            });
                        }
                    }

                    if (stopping || generation != myGeneration || disconnected.load(std::memory_order_acquire))
                        break;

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
                                snapshotsToSend.emplace_back(sid, req.cols, req.rows, bufIt->second);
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
                            outputsToSend.emplace_back(it->first, it->second.substr(0, chunkLen));
                            it->second.erase(0, chunkLen);
                            if (it->second.empty())
                                it = pendingOutput.erase(it);
                            else
                                ++it;
                        }
                        lastFlush = afterWait;
                    }
                }

                if (shouldSendSync && !SendWsText(hWebSocket, BuildSessionsSyncJson(syncSessions)))
                    break;

                bool sendFailed = false;
                for (const auto& [sid, cols, rows, data] : snapshotsToSend)
                {
                    if (!SendWsText(hWebSocket, BuildSnapshotJson(sid, cols, rows, data)))
                    {
                        sendFailed = true;
                        break;
                    }
                }
                if (sendFailed)
                    break;

                for (const auto& [sid, data] : outputsToSend)
                {
                    if (!SendWsText(hWebSocket, BuildOutputJson(sid, data)))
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
                        break;
                }
                else if (now - lastPing >= PingInterval)
                {
                    if (!SendWsText(hWebSocket, BuildPingJson()))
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

            outCloseCode = rxCloseCode.load(std::memory_order_acquire);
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

                uint16_t closeCode = 0;
                uint32_t httpStatus = 0;
                bool connectedOnce = false;
                RunSingleConnection(localCfg, myGeneration, closeCode, httpStatus, connectedOnce);

                uint32_t delayMs = 0;
                RemoteSyncState nextState = RemoteSyncState::Reconnecting;
                bool shouldRetry = false;
                bool configChangedOrStopped = false;

                {
                    std::lock_guard lock{ mutex };
                    if (stopping)
                        return;
                    if (generation != myGeneration || !desiredEnabled || !configValid)
                    {
                        configChangedOrStopped = true;
                    }
                    else
                    {
                        if (connectedOnce)
                            reconnectAttempt = 0;
                        const auto decision = NextReconnectAction(closeCode, httpStatus, reconnectAttempt);
                        shouldRetry = decision.shouldRetry;
                        delayMs = decision.delayMs;
                        nextState = decision.nextState;
                        if (shouldRetry)
                            ++reconnectAttempt;
                        else
                            halted = true;
                    }
                }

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

                if (!NotifyStatusIfGeneration(myGeneration, RemoteSyncState::Reconnecting, L""))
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
        uint32_t reconnectAttempt{};
        RemoteSyncState state{ RemoteSyncState::Disabled };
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
            std::function<void(RemoteSyncState, size_t, std::wstring)> cb;
            size_t count = 0;
            {
                std::lock_guard lock{ _impl->mutex };
                _impl->desiredEnabled = false;
                _impl->configValid = false;
                _impl->halted = false;
                _impl->reconnectAttempt = 0;
                ++_impl->generation;
                WipeString(_impl->config.token);
                _impl->config.wsUrl.clear();
                _impl->pendingOutput.clear();
                _impl->pendingSnapshots.clear();
                _impl->state = RemoteSyncState::Disabled;
                cb = _impl->statusCallback;
                count = _impl->aggregatedSessions.size();
            }
            _impl->CancelActiveHandles();
            _impl->cv.notify_all();
            if (cb)
                cb(RemoteSyncState::Disabled, count, L"");
            return;
        }

        const auto normalizedUrl = NormalizeAgentWsUrl(settings.serverUrl);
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

        if (!normalizedUrl.has_value() || !resolvedToken.has_value() || resolvedToken->empty())
        {
            std::function<void(RemoteSyncState, size_t, std::wstring)> cb;
            size_t count = 0;
            const std::wstring detail = !normalizedUrl.has_value() ? L"Invalid serverUrl" : L"Missing token";
            {
                std::lock_guard lock{ _impl->mutex };
                _impl->desiredEnabled = true;
                _impl->configValid = false;
                _impl->halted = false;
                _impl->reconnectAttempt = 0;
                ++_impl->generation;
                WipeString(_impl->config.token);
                _impl->config.wsUrl.clear();
                _impl->state = RemoteSyncState::Misconfigured;
                cb = _impl->statusCallback;
                count = _impl->aggregatedSessions.size();
            }
            _impl->CancelActiveHandles();
            _impl->cv.notify_all();
            if (cb)
                cb(RemoteSyncState::Misconfigured, count, detail);
            return;
        }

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
            _impl->config.wsUrl = *normalizedUrl;
            _impl->config.token = std::move(*resolvedToken);
            _impl->config.deviceId = std::move(deviceId);
            _impl->config.deviceName = deviceName;
            _impl->desiredEnabled = true;
            _impl->configValid = true;
            _impl->halted = false;
            _impl->reconnectAttempt = 0;
            ++_impl->generation;
            _impl->state = RemoteSyncState::Connecting;
            _impl->EnsureWorkerStartedLocked();
            cb = _impl->statusCallback;
            count = _impl->aggregatedSessions.size();
        }
        _impl->CancelActiveHandles();
        _impl->cv.notify_all();
        if (cb)
            cb(RemoteSyncState::Connecting, count, L"");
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
            _impl->state = RemoteSyncState::Connecting;
            _impl->EnsureWorkerStartedLocked();
            cb = _impl->statusCallback;
            count = _impl->aggregatedSessions.size();
            started = true;
        }
        if (started)
        {
            _impl->CancelActiveHandles();
            _impl->cv.notify_all();
            if (cb)
                cb(RemoteSyncState::Connecting, count, L"");
        }
    }

    void DockRemoteSync::RegisterWindow(uint64_t windowId, std::function<void(std::wstring sessionId, std::string utf8Input)> onInput)
    {
        std::lock_guard lock{ _impl->mutex };
        _impl->windows[windowId].onInput = std::move(onInput);
    }

    void DockRemoteSync::UnregisterWindow(uint64_t windowId)
    {
        std::function<void(RemoteSyncState, size_t, std::wstring)> cb;
        RemoteSyncState currentState = RemoteSyncState::Disabled;
        size_t count = 0;
        {
            std::lock_guard lock{ _impl->mutex };
            if (_impl->windows.erase(windowId) == 0)
                return;
            _impl->RebuildAggregatedSessionsLocked();
            _impl->sessionsSyncDirty = true;
            cb = _impl->statusCallback;
            currentState = _impl->state;
            count = _impl->aggregatedSessions.size();
        }
        _impl->cv.notify_all();
        if (cb)
            cb(currentState, count, L"");
    }

    void DockRemoteSync::UpdateWindowSessions(uint64_t windowId, std::vector<RemoteSessionDescriptor> sessions)
    {
        std::function<void(RemoteSyncState, size_t, std::wstring)> cb;
        RemoteSyncState currentState = RemoteSyncState::Disabled;
        size_t count = 0;
        {
            std::lock_guard lock{ _impl->mutex };
            _impl->windows[windowId].sessions = std::move(sessions);
            _impl->RebuildAggregatedSessionsLocked();
            _impl->sessionsSyncDirty = true;
            cb = _impl->statusCallback;
            currentState = _impl->state;
            count = _impl->aggregatedSessions.size();
        }
        _impl->cv.notify_all();
        if (cb)
            cb(currentState, count, L"");
    }

    void DockRemoteSync::SeedSessionSnapshot(const std::wstring& sessionId, int32_t cols, int32_t rows, std::string_view utf8Text)
    {
        if (sessionId.empty())
            return;
        {
            std::lock_guard lock{ _impl->mutex };
            AppendUtf8RingBuffer(_impl->sessionBuffers[sessionId], utf8Text, DefaultSessionBufferBytes);
            _impl->pendingSnapshots[sessionId] = SnapshotRequest{ cols, rows };
        }
        _impl->cv.notify_all();
    }

    void DockRemoteSync::PushSessionOutput(const std::wstring& sessionId, std::string_view utf8Chunk)
    {
        if (sessionId.empty() || utf8Chunk.empty())
            return;
        {
            std::lock_guard lock{ _impl->mutex };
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

    size_t DockRemoteSync::SyncedSessionCount() const
    {
        std::lock_guard lock{ _impl->mutex };
        return _impl->aggregatedSessions.size();
    }
}

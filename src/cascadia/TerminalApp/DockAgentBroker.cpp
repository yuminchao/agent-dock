#include "pch.h"
#include "DockAgentBroker.h"
#include "DockBotWorkspace.h"
#include <TlHelp32.h>
#include <sddl.h>
#include <set>
#include <map>
#include <vector>

namespace agent_dock
{
    namespace
    {
        constexpr size_t MaxFrame = 1024 * 1024;
        constexpr DWORD DeadlineMs = 10000;
        // 读取创建时间，拒绝查询失败或已退出的进程。
        // Args: process: 进程句柄。 Returns: 创建时间；失败为零。 Raises: 无。
        unsigned long long Created(HANDLE process) noexcept
        {
            FILETIME created{}, exited{}, kernel{}, user{};
            if (WaitForSingleObject(process, 0) != WAIT_TIMEOUT || !GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
            return (static_cast<unsigned long long>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
        }
        // 用快照父链和持有的进程句柄验证根及后代，创建时间防止旧 PID 被复用。
        // Args: client: 管道内核报告 PID；root: 可信根句柄。 Returns: 是否属于会话。 Raises: 内存分配失败。
        bool Descendant(DWORD client, HANDLE root)
        {
            const auto rootTime = Created(root);
            if (!rootTime) return false;
            const auto rootId = GetProcessId(root);
            wil::unique_handle snapshot{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)};
            if (!snapshot || snapshot.get() == INVALID_HANDLE_VALUE) return false;
            std::map<DWORD, DWORD> parents;
            PROCESSENTRY32W entry{sizeof(entry)};
            if (!Process32FirstW(snapshot.get(), &entry)) return false;
            do { parents.emplace(entry.th32ProcessID, entry.th32ParentProcessID); } while (Process32NextW(snapshot.get(), &entry));
            std::vector<wil::unique_handle> held;
            std::set<DWORD> seen;
            auto childTime = ~0ull;
            for (auto pid = client; pid && seen.insert(pid).second;)
            {
                wil::unique_handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid)};
                if (!process) return false;
                const auto time = Created(process.get());
                if (!time || time > childTime) return false;
                held.push_back(std::move(process));
                if (pid == rootId) return time == rootTime && Created(root) == rootTime;
                childTime = time;
                const auto parent = parents.find(pid);
                if (parent == parents.end()) return false;
                pid = parent->second;
            }
            return false;
        }
        Json::Value Failure(const Json::Value& id, const char* code)
        {
            Json::Value result;
            result["id"] = id;
            result["error"]["code"] = code;
            result["error"]["details"] = Json::nullValue;
            return result;
        }
        // 只允许固定内层工具字段，拒绝身份覆盖与管理入口。
        // Args: envelope: 收到的信封。 Returns: 是否符合允许协议。 Raises: 内存分配失败。
        bool Allowed(const Json::Value& envelope)
        {
            if (!envelope.isObject() || envelope.size() != 3 || !envelope.isMember("id") || envelope["method"] != "memory" || !envelope.isMember("request")) return false;
            const auto& request = envelope["request"];
            if (!request.isObject() || request.size() != 3 || !request.isMember("params") || !request["params"].isObject() || request["id"] != envelope["id"] || !(request["id"].isString() || request["id"].isIntegral()) || !request["method"].isString()) return false;
            const auto method = request["method"].asString();
            std::set<std::string> keys;
            if (method == "memory.opening" || method == "memory.list" || method == "memory.contract") {}
            else if (method == "memory.receipt" || method == "bot.receipt") return request["params"].size() == 1 && request["params"]["receipt"].isString();
            else if (method == "bot.history_read") keys = {"after", "limit"};
            else if (method == "memory.read" || method == "memory.read_raw") keys = {"scope", "name"};
            else if (method == "memory.edit") keys = {"scope", "name", "action", "expected_version", "content"};
            else if (method == "memory.write") keys = {"scope", "name", "expected", "content"};
            else if (method == "memory.delete") keys = {"scope", "name", "expected"};
            else if (method == "review.create") keys = {"doc_path", "title", "doc_type", "summary", "focus", "source_session_id"};
            else if (method == "review.list") keys = {"status", "limit"};
            else if (method == "review.get") keys = {"request_id"};
            else if (method == "review.submit_result") keys = {"request_id", "verdict", "comments"};
            else if (method == "review.send_message") keys = {"message", "title", "source_session_id"};
            else if (method == "review.reply_message") keys = {"request_id", "reply", "status"};
            else if (method == "schedule.create") keys = {"title", "prompt", "schedule_type", "preset", "time", "weekday", "cron_expr", "run_at", "missed_run_grace_minutes", "creation_key", "enabled", "source_session_id"};
            else if (method == "schedule.list") keys = {"enabled_only"};
            else if (method == "schedule.update") keys = {"task_id", "title", "prompt", "schedule_type", "preset", "time", "weekday", "cron_expr", "run_at", "missed_run_grace_minutes", "enabled"};
            else if (method == "schedule.delete") keys = {"task_id"};
            else return false;
            for (const auto& key : request["params"].getMemberNames()) if (!keys.contains(key)) return false;
            return true;
        }
    }
    struct DockAgentBroker::State
    {
        wil::unique_handle root, stop, pipe;
        std::shared_ptr<DockAgentCancellation> cancellation;
        std::function<void()> beforeWriteForTest;
        std::mutex issuance;
        std::wstring name;
        std::shared_ptr<DockMemoryHost> host;
        CaptureHandler capture;
        BotHistoryBinding botHistory;

        // 将已验证的终端绑定写入历史服务请求。
        // Args: envelope 为已验证帧，timeout 为剩余时间。
        // Returns: 关联响应，参数无效或服务失败时返回固定错误。
        // Raises: 内存分配失败。
        Json::Value ReadBotHistory(const Json::Value& envelope, unsigned timeout)
        {
            const auto& id = envelope["id"];
            const auto& args = envelope["request"]["params"];
            if (!botHistory.history || args.size() != 2 || !args["after"].isIntegral() ||
                !args["after"].isInt64() || args["after"].asInt64() < 0 ||
                !args["limit"].isIntegral() || !args["limit"].isUInt() ||
                args["limit"].asUInt() < 1 || args["limit"].asUInt() > 100)
                return Failure(id, "Forbidden");

            Json::Value request;
            request["request_id"] = "bot-history-read";
            request["method"] = "bot.history_read";
            request["params"] = args;
            request["params"]["targetAgent"] = botHistory.agent;
            const auto native = botHistory.verifiedNative ? botHistory.verifiedNative() : botHistory.nativeId;
            if (native.empty()) return Failure(id, "Forbidden");
            request["params"]["targetNativeId"] = native;
            const auto reply = botHistory.history->Request(request, timeout);
            if (!reply.ok() || !reply.response["result"].isObject())
                return Failure(id, "Unavailable");
            Json::Value response;
            response["id"] = id;
            response["result"] = reply.response["result"];
            return response;
        }
        std::map<std::string, ULONGLONG> writtenPrompts;
        std::function<bool(const std::string&)> botReceiptHandler;
        std::function<bool(const std::string&)> receiptHandler;
        FrameBegin beginFrame;
        SnapshotCaptureHandler snapshotCapture;
        DWORD peerPid{};
        std::shared_ptr<MemoryChannel> channel;
        // 取得共享的发起门，使发布前的关闭也与 I/O 发起线性化。
        // Args: 无。 Returns: 发起互斥锁。 Raises: 无。
        std::mutex& Issuance() noexcept { return cancellation ? cancellation->issuance : issuance; }
        // 完成重叠 I/O 或取消后等待完成再释放 OVERLAPPED，根退出立即中止传输。
        // Args: operation: 在途操作；started/error: API 返回；deadline: 绝对期限。 Returns: 字节数或失败。 Raises: 无。
        bool Complete(OVERLAPPED& operation, BOOL started, DWORD error, ULONGLONG deadline, DWORD& bytes) noexcept
        {
            if (!started && error != ERROR_IO_PENDING) return false;
            if (started) return GetOverlappedResult(pipe.get(), &operation, &bytes, FALSE) != FALSE && Active() && GetTickCount64() < deadline;
            const HANDLE events[]{stop.get(), root.get(), operation.hEvent, cancellation ? cancellation->event.get() : stop.get()};
            const auto now = GetTickCount64();
            const auto wait = WaitForMultipleObjects(cancellation ? 4 : 3, events, FALSE, now < deadline ? static_cast<DWORD>(deadline - now) : 0);
            if (wait == WAIT_OBJECT_0 + 2) return GetOverlappedResult(pipe.get(), &operation, &bytes, FALSE) != FALSE && Active() && GetTickCount64() < deadline;
            CancelIoEx(pipe.get(), &operation);
            GetOverlappedResult(pipe.get(), &operation, &bytes, TRUE);
            return false;
        }
        bool Active() const noexcept { return (!cancellation || WaitForSingleObject(cancellation->event.get(), 0) == WAIT_TIMEOUT) && WaitForSingleObject(stop.get(), 0) == WAIT_TIMEOUT && Created(root.get()) != 0; }
        // 顺序服务连接，每个请求共享读写总期限；宿主业务错误原样保留。
        // Args: 无。 Returns: 无。 Raises: 异常由 Run 捕获。
        void Serve()
        {
            while (Active())
            {
                const auto deadline = GetTickCount64() + DeadlineMs;
                auto originalTicket = beginFrame ? beginFrame(peerPid) : std::shared_ptr<SourceFrameTicket>{};
                std::string line;
                while (line.size() <= MaxFrame)
                {
                    char byte{};
                    wil::unique_handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
                    if (!event) return;
                    OVERLAPPED op{}; op.hEvent = event.get();
                    DWORD bytes{};
                    BOOL started{}; DWORD error{};
                    {
                        // 撤销与 I/O 发起共用线性化锁；重叠 API 不等待对端。
                        std::lock_guard lock{Issuance()};
                        if (!Active() || GetTickCount64() >= deadline) return;
                        started = ReadFile(pipe.get(), &byte, 1, nullptr, &op);
                        error = started ? ERROR_SUCCESS : GetLastError();
                    }
                    if (!Complete(op, started, error, deadline, bytes) || bytes != 1) return;
                    if (byte == '\n') break;
                    line.push_back(byte);
                }
                if (line.size() > MaxFrame || !Active()) return;
                Json::CharReaderBuilder reader;
                reader["rejectDupKeys"] = true;
                reader["failIfExtra"] = true;
                std::unique_ptr<Json::CharReader> parser{reader.newCharReader()};
                Json::Value envelope;
                std::string errors;
                Json::Value response;
                std::string promptTurn;
                if (!parser->parse(line.data(), line.data() + line.size(), &envelope, &errors) || (!capture && !snapshotCapture && !Allowed(envelope)))
                {
                    const auto failId = (envelope.isObject() && envelope.isMember("id")) ? envelope["id"] : Json::nullValue;
                    response = Failure(failId, "InvalidRequest");
                }
                else
                {
                    const auto now = GetTickCount64();
                    if (now >= deadline) return;
                    const auto& frame = envelope;
                    if (snapshotCapture && frame.isObject() && frame["event"].isObject() &&
                        frame["event"]["hook_event_name"] == "UserPromptSubmit" && frame["event_id"].isString())
                    {
                        promptTurn = frame["event_id"].asString();
                        std::erase_if(writtenPrompts, [now](const auto& item) { return item.second <= now; });
                        if (writtenPrompts.contains(promptTurn) || writtenPrompts.size() >= 512) return;
                    }
                    if (snapshotCapture) response = snapshotCapture(envelope, peerPid, originalTicket);
                    else if (capture) response = capture(envelope, peerPid);
                    else if (envelope["request"]["method"] == "bot.history_read")
                        response = ReadBotHistory(envelope, static_cast<unsigned>(deadline - now));
                    else if (botHistory.history) response = Failure(envelope["id"], "Forbidden");
                    else if (envelope["request"]["method"] == "memory.receipt" || envelope["request"]["method"] == "bot.receipt")
                    {
                        const auto& handler = envelope["request"]["method"] == "bot.receipt" ? botReceiptHandler : receiptHandler;
                        if (handler && handler(envelope["request"]["params"]["receipt"].asString()))
                        {
                            response["id"] = envelope["id"];
                            response["result"]["acknowledged"] = true;
                        }
                        else response = Failure(envelope["id"], "Forbidden");
                    }
                    else
                    {
                        const auto isBusyResponse = [](const HistoryHostResult& candidate) {
                            return candidate.error == HistoryHostError::Busy ||
                                (candidate.ok() && candidate.response.isObject() &&
                                 candidate.response["error"].isObject() &&
                                 candidate.response["error"]["code"] == "Busy");
                        };
                        auto result = host->Call(channel, envelope["request"], static_cast<unsigned>(deadline - now));
                        // 宿主锁忙或记忆服务短暂锁忙时，在当前端点有效期间退避重试。
                        const auto retryUntil = (std::min)(deadline, now + 500);
                        while (isBusyResponse(result) && Active() && GetTickCount64() < retryUntil)
                        {
                            Sleep(10);
                            const auto next = GetTickCount64();
                            if (!Active() || next >= retryUntil) break;
                            result = host->Call(channel, envelope["request"], static_cast<unsigned>(deadline - next));
                        }
                        if (result.ok()) response = std::move(result.response);
                        else response = Failure(envelope["id"], result.error == HistoryHostError::Busy ? "Busy" : result.error == HistoryHostError::Timeout ? "Timeout" : "Unavailable");
                    }
                }
                if (!Active()) return;
                Json::StreamWriterBuilder writer; writer["indentation"] = "";
                auto output = Json::writeString(writer, response) + '\n';
                if (output.size() > MaxFrame) return;
                if (beforeWriteForTest) beforeWriteForTest();
                size_t offset{};
                while (offset < output.size())
                {
                    wil::unique_handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
                    if (!event) return;
                    OVERLAPPED op{}; op.hEvent = event.get();
                    DWORD bytes{};
                    BOOL started{}; DWORD error{};
                    {
                        // 撤销与 I/O 发起共用线性化锁；重叠 API 不等待对端。
                        std::lock_guard lock{Issuance()};
                        if (!Active() || GetTickCount64() >= deadline) return;
                        started = WriteFile(pipe.get(), output.data() + offset, static_cast<DWORD>(output.size() - offset), nullptr, &op);
                        error = started ? ERROR_SUCCESS : GetLastError();
                    }
                    if (!Complete(op, started, error, deadline, bytes) || !bytes) return;
                    offset += bytes;
                }
                // 管道写完才去重，失败允许原轮重试。此处不确认模型接收。
                if (!promptTurn.empty() && response.isObject() && response["prompt_context"].isObject())
                    writtenPrompts.emplace(promptTurn, GetTickCount64() + 120000);
            }
        }
        // 等待内核认证的连接，根退出或停止后销毁端点；所有异常均撤销端点。
        // Args: 无。 Returns: 无。 Raises: 无。
        void Run() noexcept
        {
            try
            {
                while (Active())
                {
                    wil::unique_handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
                    if (!event) break;
                    OVERLAPPED op{}; op.hEvent = event.get();
                    DWORD bytes{};
                    BOOL started{}; DWORD error{};
                    {
                        // 撤销与 I/O 发起共用线性化锁；重叠 API 不等待对端。
                        std::lock_guard lock{Issuance()};
                        if (!Active()) break;
                        started = ConnectNamedPipe(pipe.get(), &op);
                        error = started ? ERROR_SUCCESS : GetLastError();
                    }
                    if (error != ERROR_PIPE_CONNECTED && !Complete(op, started, error, GetTickCount64() + DeadlineMs, bytes))
                    {
                        if (!Active()) break;
                        DisconnectNamedPipe(pipe.get());
                        continue;
                    }
                    ULONG pid{};
                    if (Active() && GetNamedPipeClientProcessId(pipe.get(), &pid) && Descendant(pid, root.get())) { peerPid = pid; Serve(); }
                    DisconnectNamedPipe(pipe.get());
                }
            }
            catch (...) {}
            { std::lock_guard lock{Issuance()}; pipe.reset(); }
            try { if (host) host->Release(channel); } catch (...) {}
        }
    };
    DockAgentBroker::~DockAgentBroker() { Stop(); }
    HistoryHostResult DockAgentBroker::Start(std::shared_ptr<DockMemoryHost> host, const std::string& workspace, HANDLE root, const std::wstring& publicPipeName, std::shared_ptr<DockAgentCancellation> cancellation, CaptureHandler capture, FrameBegin beginFrame, SnapshotCaptureHandler snapshotCapture, BotHistoryBinding botHistory)
    {
        if (_state) return {HistoryHostError::Busy, {}, L"会话端点已启动"};
        auto state = std::make_shared<State>();
        state->cancellation = std::move(cancellation);
        if (state->cancellation && (!state->cancellation->event || WaitForSingleObject(state->cancellation->event.get(), 0) != WAIT_TIMEOUT)) return {HistoryHostError::Unavailable, {}, L"会话已关闭"};
        HANDLE copy{};
        if (botHistory.history && (workspace != BotWorkspace || host || capture || snapshotCapture ||
                                   botHistory.agent.empty() || (botHistory.nativeId.empty() && !botHistory.verifiedNative)))
            return {HistoryHostError::Unauthorized, {}, L"Invalid Bot history binding"};
        if ((!host && !capture && !snapshotCapture && !botHistory.history) || !root || !DuplicateHandle(GetCurrentProcess(), root, GetCurrentProcess(), &copy, PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 0)) return {HistoryHostError::Unavailable, {}, L"会话根进程未就绪"};
        state->root.reset(copy);
        if (!Created(copy)) return {HistoryHostError::Unavailable, {}, L"会话根进程未就绪"};
        state->stop.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!state->stop) return {HistoryHostError::Unavailable, {}, L"端点创建失败"};
        wil::unique_handle token;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put())) return {HistoryHostError::Unavailable, {}, L"端点创建失败"};
        DWORD size{}; GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
        std::vector<BYTE> buffer(size);
        if (!GetTokenInformation(token.get(), TokenUser, buffer.data(), size, &size)) return {HistoryHostError::Unavailable, {}, L"端点创建失败"};
        LPWSTR sid{};
        if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid)) return {HistoryHostError::Unavailable, {}, L"端点创建失败"};
        const auto freeSid = wil::scope_exit([&] { LocalFree(sid); });
        const auto sddl = std::wstring(L"D:P(A;;GA;;;") + sid + L")";
        PSECURITY_DESCRIPTOR descriptor{};
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) return {HistoryHostError::Unavailable, {}, L"端点创建失败"};
        const auto freeDescriptor = wil::scope_exit([&] { LocalFree(descriptor); });
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
        state->name = publicPipeName.empty() ? NewPipeName() : publicPipeName;
        if (!state->name.starts_with(L"\\\\.\\pipe\\agent-dock-session-") || state->name.size() > 128 || state->name.find_first_of(L"/\\", 9) != std::wstring::npos) return {HistoryHostError::InvalidFrame, {}, L"端点名称无效"};
        state->pipe.reset(CreateNamedPipeW(state->name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 0, &attributes));
        if (!state->pipe || state->pipe.get() == INVALID_HANDLE_VALUE) return {HistoryHostError::Unavailable, {}, L"端点创建失败"};
        state->capture = std::move(capture);
        state->botHistory = std::move(botHistory);
        if (IsBotLikeWorkspace(workspace)) state->botReceiptHandler = botReceiptHandler;
        state->receiptHandler = receiptHandler;
        state->beginFrame = std::move(beginFrame);
        state->snapshotCapture = std::move(snapshotCapture);
        if (!state->capture && !state->snapshotCapture && !state->botHistory.history)
        {
            auto bound = host->Bind(workspace, MemoryActor::Agent);
            if (!bound.result.ok() || !bound.channel) return bound.result.ok() ? HistoryHostResult{HistoryHostError::Unauthorized, {}, L"绑定失败"} : bound.result;
            if (state->cancellation && WaitForSingleObject(state->cancellation->event.get(), 0) != WAIT_TIMEOUT)
            { host->Release(bound.channel); return {HistoryHostError::Unavailable, {}, L"会话已关闭"}; }
            state->host = std::move(host);
            state->channel = std::move(bound.channel);
        }
        state->beforeWriteForTest = _beforeWriteForTest;
        // 分离 worker 要求代码长于 WinRT owner；显式进程期 pin，状态仍按期限回收。
        HMODULE module{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                               reinterpret_cast<LPCWSTR>(&Created), &module))
        {
            if (state->host) state->host->Release(state->channel);
            return {HistoryHostError::Unavailable, {}, L"模块保活失败"};
        }
        _worker = std::thread([state] { state->Run(); });
        _state = std::move(state);
        return {};
    }
    HistoryHostResult DockAgentBroker::StartForChild(std::shared_ptr<DockMemoryHost> host, const std::string& workspace, HANDLE driver, DWORD childPid)
    {
        wil::unique_handle child{ OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, childPid) };
        const auto created = child ? Created(child.get()) : 0;
        if (!driver || !created || childPid == GetProcessId(driver) ||
            !Descendant(childPid, driver) || Created(child.get()) != created)
        {
            return {HistoryHostError::Unauthorized, {}, L"App Server 进程不属于当前会话"};
        }
        return Start(std::move(host), workspace, child.get());
    }
    std::wstring DockAgentBroker::NewPipeName()
    {
        GUID guid{};
        if (FAILED(CoCreateGuid(&guid))) return {};
        wchar_t text[40]{};
        if (!StringFromGUID2(guid, text, ARRAYSIZE(text))) return {};
        std::wstring suffix{text};
        suffix.erase(suffix.begin());
        suffix.pop_back();
        return std::wstring(L"\\\\.\\pipe\\agent-dock-session-") + suffix;
    }
    void DockAgentBroker::Stop() noexcept
    {
        if (!_state) return;
        {
            std::lock_guard lock{_state->Issuance()};
            SetEvent(_state->stop.get());
            if (_state->pipe) CancelIoEx(_state->pipe.get(), nullptr);
        }
        // worker owns State only; both in-flight host call and release have a 10s hard deadline.
        if (_worker.joinable()) _worker.detach();
        _state.reset();
    }
    std::wstring DockAgentBroker::PipeName() const { return _state ? _state->name : std::wstring{}; }
}

#include "pch.h"
#include "DockHistoryHost.h"
#include <bcrypt.h>
#include <filesystem>
#include <array>
#include <atomic>
#include <sddl.h>
#pragma comment(lib, "bcrypt.lib")
namespace agent_dock
{
    namespace
    {
        constexpr size_t MaxFrame = 1048576;
        HistoryHostResult Failure(HistoryHostError code)
        {
            const auto message = code == HistoryHostError::Cancelled ? L"查询已取消" : code == HistoryHostError::Busy ? L"历史服务忙" : code == HistoryHostError::Timeout ? L"历史请求超时，结果未知" : code == HistoryHostError::InvalidFrame ? L"历史响应无效" : code == HistoryHostError::Unauthorized ? L"历史服务授权失败" : L"历史服务不可用";
            return {code, {}, message};
        }
        // 精确转义 Windows argv；不经过 shell。
        // Args: value: 单参数。 Returns: 引号包围的参数。 Raises: 内存分配失败。
        std::wstring Quote(const std::wstring& value)
        {
            std::wstring out = L"\"";
            size_t slashes = 0;
            for (auto c : value)
            {
                if (c == L'\\') { ++slashes; continue; }
                out.append(slashes * (c == L'"' ? 2 : 1), L'\\');
                slashes = 0;
                if (c == L'"') out += L'\\';
                out += c;
            }
            out.append(slashes * 2, L'\\');
            return out + L'"';
        }
        std::string Hex(const unsigned char* bytes, size_t count)
        {
            std::string out;
            constexpr char digits[] = "0123456789abcdef";
            for (size_t i = 0; i < count; ++i) { out += digits[bytes[i] >> 4]; out += digits[bytes[i] & 15]; }
            return out;
        }
        // 验证子进程创建时间及主令牌 SID，避免仅凭公开 PID 信任端点。
        // Args: process: CreateProcess 返回的稳定句柄。 Returns: 身份是否一致。 Raises: 内存分配失败。
        bool VerifyIdentity(HANDLE process)
        {
            FILETIME parent{}, child{}, exit{}, kernel{}, user{};
            if (!GetProcessTimes(GetCurrentProcess(), &parent, &exit, &kernel, &user) || !GetProcessTimes(process, &child, &exit, &kernel, &user) || CompareFileTime(&parent, &child) > 0) return false;
            wil::unique_handle a, b;
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, a.put()) || !OpenProcessToken(process, TOKEN_QUERY, b.put())) return false;
            DWORD na{}, nb{};
            GetTokenInformation(a.get(), TokenUser, nullptr, 0, &na);
            GetTokenInformation(b.get(), TokenUser, nullptr, 0, &nb);
            std::vector<unsigned char> av(na), bv(nb);
            if (!GetTokenInformation(a.get(), TokenUser, av.data(), na, &na) || !GetTokenInformation(b.get(), TokenUser, bv.data(), nb, &nb)) return false;
            return EqualSid(reinterpret_cast<TOKEN_USER*>(av.data())->User.Sid, reinterpret_cast<TOKEN_USER*>(bv.data())->User.Sid) != FALSE;
        }
    }
    std::shared_ptr<HistoryQueryCancellation> HistoryQueryCancellation::Create()
    {
        wil::unique_handle token;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put())) return {};
        DWORD size{};
        GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
        std::vector<unsigned char> storage(size);
        if (!GetTokenInformation(token.get(), TokenUser, storage.data(), size, &size)) return {};
        wil::unique_hlocal_string sid;
        if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(storage.data())->User.Sid, sid.put())) return {};
        const auto dacl = std::wstring{L"D:P(A;;GA;;;SY)(A;;GA;;;"} + sid.get() + L")";
        wil::unique_hlocal_security_descriptor descriptor;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(dacl.c_str(), SDDL_REVISION_1, descriptor.put(), nullptr)) return {};
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor.get(), FALSE};
        for (unsigned attempt = 0; attempt < 8; ++attempt)
        {
            std::array<unsigned char, 32> random{};
            if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return {};
            auto result = std::make_shared<HistoryQueryCancellation>();
            const auto hex = Hex(random.data(), random.size());
            result->_name = L"Local\\AgentDockHistoryQueryCancel-" + std::wstring(hex.begin(), hex.end());
            result->_event.reset(CreateEventW(&attributes, TRUE, FALSE, result->_name.c_str()));
            const auto error = GetLastError();
            if (!result->_event) return {};
            if (error != ERROR_ALREADY_EXISTS) return result;
        }
        return {};
    }
    struct DockHistoryHost::State
    {
        wil::unique_handle job, process, pipe;
        std::atomic<bool> stopped{false};
        // 执行 OVERLAPPED I/O，取消后等待内核释放缓冲区。
        // Args: buffer/size: 有界数据；write: 方向；end: 总期限。
        // Returns: 字节数，失败返回零。 Raises: 无。
        DWORD Transfer(void* buffer, DWORD size, bool write, ULONGLONG end)
        {
            const auto expired = [&] { return stopped || GetTickCount64() >= end || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT; };
            if (expired()) return 0;
            wil::unique_handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
            if (!event) return 0;
            OVERLAPPED op{};
            op.hEvent = event.get();
            if (expired()) return 0;
            const auto started = write ? WriteFile(pipe.get(), buffer, size, nullptr, &op) : ReadFile(pipe.get(), buffer, size, nullptr, &op);
            if (!started && GetLastError() != ERROR_IO_PENDING) return 0;
            DWORD count{};
            for (;;)
            {
                const auto wait = WaitForSingleObject(event.get(), 10);
                if (wait == WAIT_OBJECT_0)
                {
                    const auto completed = GetOverlappedResult(pipe.get(), &op, &count, FALSE);
                    return completed && !expired() ? count : 0;
                }
                if (wait != WAIT_TIMEOUT || expired())
                {
                    CancelIoEx(pipe.get(), &op);
                    GetOverlappedResult(pipe.get(), &op, &count, TRUE);
                    return 0;
                }
            }
        }
        // 逐行传输并严格限制 JSON 大小和截止时间。
        // Args: request: JSON；end: 总期限。 Returns: 原始响应。 Raises: 内存分配失败。
        HistoryHostResult Exchange(const Json::Value& request, ULONGLONG end, const std::shared_ptr<HistoryQueryCancellation>& cancellation = {})
        {
            if (GetTickCount64() >= end) return Failure(HistoryHostError::Timeout);
            Json::StreamWriterBuilder writer;
            writer["indentation"] = "";
            auto bytes = Json::writeString(writer, request);
            if (GetTickCount64() >= end) return Failure(HistoryHostError::Timeout);
            if (bytes.size() > MaxFrame) return Failure(HistoryHostError::InvalidFrame);
            bytes += '\n';
            if (cancellation && cancellation->IsCancelled()) return Failure(HistoryHostError::Cancelled);
            size_t offset = 0;
            while (offset < bytes.size())
            {
                auto n = Transfer(bytes.data() + offset, static_cast<DWORD>(bytes.size() - offset), true, end);
                if (!n) return Failure(GetTickCount64() >= end ? HistoryHostError::Timeout : HistoryHostError::Unavailable);
                offset += n;
            }
            bytes.clear();
            // 不预读下一响应，服务严格串行且每请求只有一个响应。
            for (;;)
            {
                char chunk[8192]{};
                const auto count = Transfer(chunk, sizeof(chunk), false, end);
                if (!count) return Failure(GetTickCount64() >= end ? HistoryHostError::Timeout : HistoryHostError::Unavailable);
                bytes.append(chunk, count);
                const auto newline = bytes.find('\n');
                if (newline != std::string::npos)
                {
                    if (newline + 1 != bytes.size()) return Failure(HistoryHostError::InvalidFrame);
                    bytes.pop_back();
                    break;
                }
                if (bytes.size() > MaxFrame + 1) return Failure(HistoryHostError::InvalidFrame);
            }
            if (!bytes.empty() && bytes.back() == '\r') bytes.pop_back();
            if (bytes.size() > MaxFrame) return Failure(HistoryHostError::InvalidFrame);
            Json::CharReaderBuilder reader;
            reader["rejectDupKeys"] = true;
            reader["failIfExtra"] = true;
            Json::Value response;
            std::string errors;
            if (!std::unique_ptr<Json::CharReader>{reader.newCharReader()}->parse(bytes.data(), bytes.data() + bytes.size(), &response, &errors) || !response.isObject()) return Failure(HistoryHostError::InvalidFrame);
            if (GetTickCount64() >= end) return Failure(HistoryHostError::Timeout);
            if (stopped || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT) return Failure(HistoryHostError::Unavailable);
            return {HistoryHostError::None, std::move(response), {}};
        }
    };
    DockHistoryHost::~DockHistoryHost() { Stop(); }
    void DockHistoryHost::AttachTestPipe(void* pipe)
    {
        auto state = std::make_shared<State>();
        state->pipe.reset(pipe);
        state->job.reset(CreateJobObjectW(nullptr, nullptr));
        HANDLE process{};
        THROW_IF_WIN32_BOOL_FALSE(DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &process, 0, FALSE, DUPLICATE_SAME_ACCESS));
        state->process.reset(process);
        _state.store(std::move(state));
    }
    bool DockHistoryHost::IsRunning() const noexcept
    {
        auto state = _state.load();
        return state && !state->stopped && WaitForSingleObject(state->process.get(), 0) == WAIT_TIMEOUT;
    }
    HistoryHostResult DockHistoryHost::Start(const std::wstring& executable, const std::wstring& directory)
    {
        std::unique_lock lock{_requests, std::try_to_lock};
        if (!lock.owns_lock()) return Failure(HistoryHostError::Busy);
        if (_state.load()) return Failure(HistoryHostError::Busy);
        if (!std::filesystem::path(executable).is_absolute() || executable.find(L'\0') != std::wstring::npos || directory.find(L'\0') != std::wstring::npos) return Failure(HistoryHostError::Unavailable);
        const auto epoch = _epoch.load();
        auto state = std::make_shared<State>();
        state->job.reset(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!state->job || !SetInformationJobObject(state->job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return Failure(HistoryHostError::Unavailable);
        std::array<unsigned char, 32> secret{};
        std::array<unsigned char, 16> nonce{};
        auto clear = wil::scope_exit([&] { SecureZeroMemory(secret.data(), secret.size()); });
        if (BCryptGenRandom(nullptr, secret.data(), static_cast<ULONG>(secret.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0 || BCryptGenRandom(nullptr, nonce.data(), static_cast<ULONG>(nonce.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return Failure(HistoryHostError::Unavailable);
        const auto nameBytes = Hex(nonce.data(), nonce.size());
        const auto name = L"agent-dock-history-" + std::wstring(nameBytes.begin(), nameBytes.end());
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        wil::unique_handle input, output;
        if (!CreatePipe(input.put(), output.put(), &sa, 0) || !SetHandleInformation(output.get(), HANDLE_FLAG_INHERIT, 0)) return Failure(HistoryHostError::Unavailable);
        wil::unique_handle nullOutput{CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr)};
        if (!nullOutput) return Failure(HistoryHostError::Unavailable);
        SIZE_T size{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<unsigned char> storage(size);
        auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size)) return Failure(HistoryHostError::Unavailable);
        auto cleanup = wil::scope_exit([&] { DeleteProcThreadAttributeList(attributes); });
        HANDLE handles[]{input.get(), nullOutput.get()};
        if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr)) return Failure(HistoryHostError::Unavailable);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = input.get();
        startup.StartupInfo.hStdOutput = startup.StartupInfo.hStdError = nullOutput.get();
        startup.lpAttributeList = attributes;
        auto command = Quote(executable) + L" --directory " + Quote(directory) + L" --pipe " + Quote(name) + L" --host-pid " + std::to_wstring(GetCurrentProcessId());
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &info)) return Failure(HistoryHostError::Unavailable);
        state->process.reset(info.hProcess);
        wil::unique_handle thread{info.hThread};
        auto abort = wil::scope_exit([&] { TerminateProcess(state->process.get(), 1); });
        if (!AssignProcessToJobObject(state->job.get(), state->process.get()) || ResumeThread(thread.get()) == static_cast<DWORD>(-1)) return Failure(HistoryHostError::Unavailable);
        input.reset();
        DWORD sent{};
        if (!WriteFile(output.get(), secret.data(), 32, &sent, nullptr) || sent != 32) return Failure(HistoryHostError::Unavailable);
        output.reset();
        const auto end = GetTickCount64() + 10000;
        const auto pipeName = L"\\\\.\\pipe\\" + name;
        while (GetTickCount64() < end && WaitForSingleObject(state->process.get(), 0) == WAIT_TIMEOUT)
        {
            state->pipe.reset(CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
            if (state->pipe) break;
            WaitForSingleObject(state->process.get(), 10);
        }
        if (!state->pipe) return Failure(HistoryHostError::Unavailable);
        ULONG server{};
        if (!GetNamedPipeServerProcessId(state->pipe.get(), &server) || server != info.dwProcessId || !VerifyIdentity(state->process.get())) return Failure(HistoryHostError::Unauthorized);
        DWORD mode = PIPE_READMODE_BYTE;
        if (!SetNamedPipeHandleState(state->pipe.get(), &mode, nullptr, nullptr)) return Failure(HistoryHostError::Unavailable);
        Json::Value auth;
        auth["bootstrap"] = Hex(secret.data(), secret.size());
        auto result = state->Exchange(auth, end);
        if (!result.ok() || result.response.size() != 1 || result.response["authenticated"] != true) return Failure(HistoryHostError::Unauthorized);
        _state.store(state);
        if (_epoch.load() != epoch)
        {
            _state.exchange({});
            return Failure(HistoryHostError::Unavailable);
        }
        abort.release();
        return {};
    }
    HistoryHostResult DockHistoryHost::Request(const Json::Value& request, unsigned timeoutMs)
    {
        if (!request.isObject() || !request["request_id"].isString() || request["request_id"].asString().empty()) return Failure(HistoryHostError::InvalidFrame);
        return ExchangeValidated(request, timeoutMs, [&](const Json::Value& response) { return response["request_id"] == request["request_id"]; });
    }
    HistoryHostResult DockHistoryHost::RequestQuery(const Json::Value& request, const std::shared_ptr<HistoryQueryCancellation>& cancellation, unsigned timeoutMs)
    {
        if (!request.isObject() || !request["request_id"].isString() || request["request_id"].asString().empty() ||
            !request["method"].isString() || !cancellation) return Failure(HistoryHostError::InvalidFrame);
        const auto method = request["method"].asString();
        if (method != "search" && method != "list_sessions" && method != "context") return Failure(HistoryHostError::InvalidFrame);
        if (cancellation->IsCancelled()) return Failure(HistoryHostError::Cancelled);
        Json::Value envelope{Json::objectValue};
        envelope["transport_version"] = 1;
        envelope["body"] = request;
        const auto& name = cancellation->EventName();
        // 事件名称由固定ASCII前缀及小写hex构成，逐字符显式窄化不受代码页影响。
        std::string asciiName;
        for (const auto character : name) asciiName.push_back(static_cast<char>(character));
        envelope["cancel_event"] = std::move(asciiName);
        auto result = ExchangeValidated(envelope, timeoutMs, [&](const Json::Value& response) { return response["request_id"] == request["request_id"]; }, cancellation);
        cancellation->Complete();
        return result;
    }
    HistoryHostResult DockHistoryHost::ExchangeValidated(const Json::Value& request, unsigned timeoutMs, const std::function<bool(const Json::Value&)>& validate, const std::shared_ptr<HistoryQueryCancellation>& cancellation)
    {
        if (cancellation && cancellation->IsCancelled()) return Failure(HistoryHostError::Cancelled);
        std::unique_lock lock{_requests, std::try_to_lock};
        if (!lock.owns_lock()) return Failure(HistoryHostError::Busy);
        auto state = _state.load();
        if (!state || state->stopped) return Failure(HistoryHostError::Unavailable);
        if (!timeoutMs || timeoutMs > 10000 || !request.isObject()) return Failure(HistoryHostError::InvalidFrame);
        auto result = state->Exchange(request, GetTickCount64() + timeoutMs, cancellation);
        if (result.ok() && !validate(result.response)) result = Failure(HistoryHostError::InvalidFrame);
        if (!result.ok() && result.error != HistoryHostError::Cancelled) { state->stopped = true; TerminateJobObject(state->job.get(), 1); _state.store({}); }
        return result;
    }
    void DockHistoryHost::Stop() noexcept
    {
        ++_epoch;
        auto state = _state.exchange({});
        if (!state) return;
        std::unique_lock lock{_requests, std::try_to_lock};
        if (lock.owns_lock())
        {
            try { Json::Value shutdown; shutdown["shutdown"] = true; state->Exchange(shutdown, GetTickCount64() + 1000); WaitForSingleObject(state->process.get(), 1000); } catch (...) {}
        }
        state->stopped = true;
        TerminateJobObject(state->job.get(), 1);
    }
}

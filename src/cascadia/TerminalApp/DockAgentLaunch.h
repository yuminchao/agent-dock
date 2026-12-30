#pragma once
#include "DockAdapters/DockAdapterRegistry.h"
#include "DockAgentBroker.h"
#include "DockStructuredCapture.h"
#include "DockServiceHosts.h"
#include "DockCliRuntime.h"
#include "AgentDockLog.h"
#include <fstream>
#include <functional>
#include <thread>
#include <sddl.h>

class DockCodexMemoryToolsTests;
class DockClaudeConptyTests;

namespace agent_dock
{
    // 单个终端内容的配置、真实根句柄和端点；不持有页面或 XAML 对象。
    class DockAgentLaunch final : public std::enable_shared_from_this<DockAgentLaunch>
    {
        std::filesystem::path _directory, _cursorFile;
        std::wstring _pipe, _capturePipe;
        int64_t _preparedAtMs{};
        std::shared_ptr<DockAgentBroker> _captureBroker;
        std::shared_ptr<DockAgentBroker> _historyBroker;
        std::shared_ptr<DockStructuredCapture> _capture;
        std::function<void(const CapturedEvent&)> _memoryCapture;
        std::shared_ptr<DockMemoryHost> _organizerHost;
        std::shared_ptr<MemoryChannel> _organizerChannel;
        std::shared_ptr<MemoryChannel> _openingChannel;
        std::function<Json::Value(const std::string&, const std::string&, const std::string&)> _openingRead;
        std::mutex _gate;
        friend class ::DockAgentBrokerTests;
        friend class DockLegacyTestLaunch;
        friend class ::DockCodexMemoryToolsTests;
        friend class ::DockClaudeConptyTests;
        std::shared_ptr<DockAgentBroker> _broker;
        std::shared_ptr<DockAgentCancellation> _cancellation{std::make_shared<DockAgentCancellation>()};
        std::function<void()> _afterStartForTest;
        std::atomic<bool> _closed{};
        bool _scriptMode{}, _scriptPlanApplied{};
        OperationContext _scriptOperation;
        InstanceKey _scriptInstance;
    public:
        // 保护宿主新建的私有资源目录。Args: directory 为自有目录。Returns: 无。Raises: Windows 安全 API 错误。
        static void ProtectOwnedDirectory(const std::filesystem::path& directory) { Protect(directory); }
        std::wstring nativeSessionId;
        // 本次可信 Probe 返回的运行客户端版本，不从旧来源文件推断。
        std::wstring clientVersion;
        std::function<bool(const std::string&)> botReceipt;
        std::function<std::string()> botNative;
        std::function<Json::Value(const std::string&)> botOpening;
        LaunchSpec launch;
        std::wstring commandline;
        std::atomic<bool> ready{};
        // 撤销端点；脚本模式仅回收自有空目录，非空资源留给计划清理。
        // Args: 无。 Returns: 无。 Raises: 无。
        ~DockAgentLaunch()
        {
            Stop();
            std::error_code error;
            if (_scriptMode)
            {
                if (!_directory.empty()) std::filesystem::remove(_directory, error);
            }
            else std::filesystem::remove_all(_directory, error);
        }
        // 分配脚本启动的空私有目录与公开端点，不生成客户端文件。
        // Args: directory 为新目录；checkpoint 为目录外稳定缓存；operation/instance 为固定身份。
        // Returns: 生命周期对象。 Raises: 无效身份、路径或目录安全设置错误。
        static std::shared_ptr<DockAgentLaunch> AllocateForScript(const std::filesystem::path& directory,
            const std::filesystem::path& checkpoint, OperationContext operation, InstanceKey instance)
        {
            const auto root = directory.lexically_normal();
            const auto cursor = checkpoint.lexically_normal();
            const auto relative = cursor.lexically_relative(root);
            if (!root.is_absolute() || !cursor.is_absolute() || relative.empty() || *relative.begin() != L".." ||
                operation.operationId.empty() || operation.target.workspaceId.empty() || operation.target.agentId.empty() ||
                operation.target.appSessionId.empty() || instance.id.empty() || !instance.generation)
                throw std::invalid_argument{"Invalid script allocation"};
            auto self = std::make_shared<DockAgentLaunch>();
            self->_scriptMode = true;
            self->_scriptOperation = std::move(operation); self->_scriptInstance = std::move(instance);
            self->_cursorFile = cursor;
            self->_pipe = DockAgentBroker::NewPipeName(); self->_capturePipe = DockAgentBroker::NewPipeName();
            if (IsBotLikeWorkspace(winrt::to_string(self->_scriptOperation.target.workspaceId))) self->_pipe += L"-bot";
            if (!std::filesystem::create_directory(root)) throw std::runtime_error{"Session directory unavailable"};
            self->_directory = root;
            try { Protect(root); }
            catch (...) { std::error_code error; std::filesystem::remove(root, error); throw; }
            self->_preparedAtMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            return self;
        }
        // 返回脚本准备所需的公开定位符。 Args: 无。 Returns: 当前宿主端点。 Raises: 无。
        CliHostIntegration ScriptHostIntegration() const { return { GetCurrentProcessId(), _capturePipe, _pipe }; }
        // 返回脚本资源目录。 Args: 无。 Returns: 应用分配目录。 Raises: 无。
        std::wstring PrivateResourceDirectory() const { return _directory.wstring(); }
        // 应用同一实例已消费的核验计划，仅设置预期身份，不绑定原生会话。
        // Args: plan 为运行时核验结果。 Returns: 无。 Raises: 计划身份或代次不匹配。
        void ApplyScriptPlan(const ConsumedPlan& plan)
        {
            const auto& a = _scriptOperation; const auto& b = plan.operation;
            if (!_scriptMode || _closed || _scriptPlanApplied || !plan.ok || plan.version.empty() || plan.version.size() > 32768 ||
                plan.version.find(L'\0') != std::wstring::npos || plan.launchPlanId.empty() ||
                std::filesystem::path(plan.planPath).lexically_normal() != (_directory / L"launch-plan.json") ||
                a.operationId != b.operationId || a.originWindowId != b.originWindowId ||
                a.target.workspaceId != b.target.workspaceId || a.target.agentId != b.target.agentId ||
                a.target.appSessionId != b.target.appSessionId || _scriptInstance.id != plan.instance.id ||
                _scriptInstance.generation != plan.instance.generation)
                throw std::invalid_argument{"Script plan mismatch"};
            nativeSessionId = plan.expectedNativeSessionId; clientVersion = plan.version; _scriptPlanApplied = true;
        }
        // 按 Windows CRT 规则编码单个参数，包含空串及引号前反斜杠。
        // Args: value: 参数。 Returns: 带外层引号的参数。 Raises: 内存分配失败。
        static std::wstring Quote(const std::wstring& value)
        {
            if (value.find(L'\0') != std::wstring::npos) throw std::invalid_argument{"NUL argument"};
            std::wstring result{L"\""}; size_t slashes{};
            for (const auto c : value)
            {
                if (c == L'\\') { ++slashes; continue; }
                result.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
                result += c; slashes = 0;
            }
            result.append(slashes * 2, L'\\'); result += L'"'; return result;
        }
        // 在终端创建后、根绑定前固定 pane 与应用身份；只允许宿主调用。
        // Args: client/workspace/session/pane: 宿主对象；memory/nativeSession/status/history: 可信回调；sessionName: 模型显示名快照。
        // Returns: 无。 Raises: 内存分配失败。
        void ConfigureCapture(const Client& client, const Workspace& workspace, const std::wstring& session,
                              const std::wstring& pane, std::function<void(const CapturedEvent&)> memory = {},
                              std::function<void(const std::string&)> nativeSession = {},
                              std::function<void(const std::string&)> status = {},
                              std::function<HistoryHostResult(const std::string&,Json::Value)> history = {}, const std::wstring& sessionName = {},
                              std::function<void(const DockSourceMetadata&)> metadata = {})
        {
            if (client.kind != AgentKind::ClaudeCode && client.kind != AgentKind::OpenCode && client.kind != AgentKind::Dsh && client.kind != AgentKind::Codex && client.kind != AgentKind::Antigravity) return;
            if (_scriptMode && (!_scriptPlanApplied || _closed || client.id != _scriptOperation.target.agentId ||
                workspace.id != _scriptOperation.target.workspaceId || session != _scriptOperation.target.appSessionId))
                throw std::invalid_argument{"Script capture mismatch"};
            _memoryCapture = std::move(memory);
            EventBindings binding;
            binding.workspaceId = winrt::to_string(workspace.id); binding.clientId = winrt::to_string(client.id);
            binding.sessionId = winrt::to_string(session); binding.paneId = winrt::to_string(pane);
            binding.nativeSessionId = winrt::to_string(nativeSessionId);
            binding.clientVersion=winrt::to_string(clientVersion);
            binding.workspaceName=winrt::to_string(workspace.name);binding.sessionName=winrt::to_string(sessionName);
            auto sourceStatus = [status = std::move(status), session](const std::string& code) {
                diagnostics::Log(code == "OpeningAvailable" ? diagnostics::Level::Debug : diagnostics::Level::Warn,
                    "source-adapter", "source-status", L"session=" + session + L" code=" + winrt::to_hstring(code).c_str());
                if (status) status(code);
            };
            _capture = std::make_shared<DockStructuredCapture>(std::move(binding), client.kind, workspace.path, [weak = weak_from_this()](const CapturedEvent& event) {
                if (auto self = weak.lock()) if (self->_memoryCapture) self->_memoryCapture(event);
            }, std::move(nativeSession), _preparedAtMs, std::function<Json::Value()>{}, std::move(sourceStatus), _cursorFile, std::move(history));
            _capture->UseOpening([weak = weak_from_this(), agent = winrt::to_string(client.id)](const std::string& native, const std::string& prompt) {
                if (auto self = weak.lock())
                {
                    auto value = self->_openingRead ? self->_openingRead(agent, native, prompt) : Json::Value{};
                    if (self->botOpening && prompt.empty())
                    {
                        auto batch = self->botOpening(native);
                        if (batch.isObject())
                        {
                            if (!value.isObject())
                            {
                                value["personal_summary"] = "";
                                value["project_summary"] = "";
                                value["notes"] = Json::arrayValue;
                            }
                            value["bot_handoff"] = std::move(batch);
                        }
                    }
                    return value;
                }
                return Json::Value{};
            });
            _capture->UseSourceMetadata(std::move(metadata));
        }
        // 后台等待真实 ConPTY 根句柄；成功后保持端点到明确关闭或根退出。
        // Args: root: 仅返回捕获 Connection 的 RootProcessHandle；workspace: 固定可信项目。
        // Returns: 无。 Raises: 线程创建失败。
        void Bind(std::function<uint64_t()> root, std::string workspace)
        {
            if (_scriptMode && (!_scriptPlanApplied || !_capture || workspace != winrt::to_string(_scriptOperation.target.workspaceId)))
                throw std::invalid_argument{"Script binding mismatch"};
            auto self = shared_from_this();
            std::thread([self, root = std::move(root), workspace = std::move(workspace)] {
                const auto started = GetTickCount64();
                try
                {
                    winrt::init_apartment(winrt::apartment_type::multi_threaded);
                    const auto process = self->WaitForRoot(root, started);
                    if (!process || self->_closed)
                    {
                        diagnostics::Log(diagnostics::Level::Debug, "memory-adapter", "broker_bind_aborted",
                                         winrt::to_hstring("workspace=" + workspace + " wait_ms=" + std::to_string(GetTickCount64() - started)));
                        return;
                    }
                    auto& service = DockServiceHosts::Shared();
                    { std::lock_guard lock{service.gate}; service.Ensure(); }
                    self->StartBroker(service.host, workspace, process.get(), started);
                    while (!self->_closed && WaitForSingleObject(process.get(), 250) == WAIT_TIMEOUT) { if(self->_capture)self->_capture->Poll(); }
                    self->Stop();
                    std::error_code error; if (!self->_scriptMode) std::filesystem::remove_all(self->_directory, error);
                }
                catch (...)
                {
                    const auto error = winrt::to_hresult();
                    self->Stop();
                    diagnostics::Log(diagnostics::Level::Warn, "memory-adapter", "broker_start_failed",
                                     winrt::to_hstring("workspace=" + workspace + " error=" + std::to_string(error.value)));
                }
            }).detach();
        }
        // 明确关闭时同步撤销端点，不终止任何终端进程。 Args: 无。 Returns: 无。 Raises: 无。
        void Stop() noexcept
        {
            _closed = true;
            if(_capture)_capture->Stop();
            { std::lock_guard lock{_cancellation->issuance}; if (_cancellation->event) SetEvent(_cancellation->event.get()); }
            std::shared_ptr<DockAgentBroker> broker, captureBroker, historyBroker;
            std::shared_ptr<DockMemoryHost> organizerHost;
            std::shared_ptr<MemoryChannel> organizerChannel, openingChannel;
            { std::lock_guard lock{_gate}; broker = std::move(_broker); captureBroker = std::move(_captureBroker);
              historyBroker = std::move(_historyBroker);
              organizerHost = std::move(_organizerHost); organizerChannel = std::move(_organizerChannel); openingChannel = std::move(_openingChannel); ready = false; }
            if (broker) broker->Stop();
            if (captureBroker) captureBroker->Stop();
            if (historyBroker) historyBroker->Stop();
            if (organizerHost && openingChannel)
            {
                try { std::thread([host = organizerHost, channel = std::move(openingChannel)] {
                    try { host->Release(channel); } catch (...) {}
                }).detach(); } catch (...) {}
            }
            if (organizerHost && organizerChannel)
            {
                try { std::thread([host = std::move(organizerHost), channel = std::move(organizerChannel)] {
                    try { host->Release(channel); } catch (...) {}
                }).detach(); } catch (...) {}
            }
        }
    private:
        // 等待延迟启动的终端，关闭会话时由撤销事件唤醒。
        // Args: root 提供当前根句柄，started 为等待起点。Returns: 持有的进程句柄，撤销时为空。Raises: 句柄复制或等待失败。
        wil::unique_handle WaitForRoot(const std::function<uint64_t()>& root, ULONGLONG started) const
        {
            while (!_closed)
            {
                if (const auto handle = root())
                {
                    HANDLE copy{};
                    THROW_IF_WIN32_BOOL_FALSE(DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(handle),
                                                             GetCurrentProcess(), &copy, PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 0));
                    return wil::unique_handle{copy};
                }
                const DWORD interval = GetTickCount64() - started < 5000 ? 50 : 200;
                const auto wait = WaitForSingleObject(_cancellation->event.get(), interval);
                THROW_LAST_ERROR_IF(wait == WAIT_FAILED);
                if (wait == WAIT_OBJECT_0) break;
            }
            return {};
        }
        // 在后台建立候选端点；服务 RPC 不持有 UI 关闭门，迟到结果不得发布。
        // Args: host/workspace/root: 固定可信绑定；started: 等待起点。 Returns: 无。 Raises: 分配或服务错误。
        void StartBroker(const std::shared_ptr<DockMemoryHost>& host, const std::string& workspace, HANDLE root, ULONGLONG started = GetTickCount64())
        {
            if (_closed) return;
            auto candidate = std::make_shared<DockAgentBroker>();
            candidate->botReceiptHandler = botReceipt;
            candidate->receiptHandler = [weak = weak_from_this(), host](const std::string& receipt) {
                std::shared_ptr<MemoryChannel> channel;
                if (auto self = weak.lock())
                {
                    std::lock_guard lock{self->_gate};
                    if (!self->_closed) channel = self->_openingChannel;
                }
                return channel && host->Receipt(channel, receipt);
            };
            const auto result = candidate->Start(host, workspace, root, _pipe, _cancellation);
            if (_afterStartForTest) _afterStartForTest();
            bool published{};
            { std::lock_guard lock{_gate};
              if (!_closed && result.ok()) { _broker = candidate; ready = true; published = true; } }
            if (!published) candidate->Stop();
            if (published)
            {
                diagnostics::Log(diagnostics::Level::Debug, "memory-adapter", "broker_ready",
                                 winrt::to_hstring("workspace=" + workspace + " wait_ms=" + std::to_string(GetTickCount64() - started)));
            }
            else if (!result.ok())
            {
                diagnostics::Log(diagnostics::Level::Warn, "memory-adapter", "broker_start_failed",
                                 winrt::to_hstring("workspace=" + workspace + " error=" + std::to_string(static_cast<int>(result.error))));
            }
            if (_capture && !_closed)
            {
                if (workspace == BotWorkspace && botNative)
                {
                    auto reader = std::make_shared<DockAgentBroker>();
                    // 进程共用历史宿主，生命周期长于各终端实例。
                    auto history = std::shared_ptr<DockHistoryHost>{ &history_ui::Host(), [](DockHistoryHost*) {} };
                    DockAgentBroker::BotHistoryBinding binding{ history, winrt::to_string(_scriptOperation.target.agentId), {}, botNative };
                    const auto opened = reader->Start({}, workspace, root, _pipe + L"-history", _cancellation, {}, {}, {}, binding);
                    std::lock_guard lock{_gate};
                    if (_closed || !opened.ok()) return;
                    _historyBroker = std::move(reader);
                }
                _capture->UseRootProcess(root);
                auto receiver = std::make_shared<DockAgentBroker>();
                const auto opening = host->Bind(workspace, MemoryActor::Agent);
                bool openingPublished{};
                if (opening.result.ok() && opening.channel)
                {
                    std::lock_guard lock{_gate};
                    if (!_closed) { _organizerHost = host; _openingChannel = opening.channel; openingPublished = true; }
                }
                if (!openingPublished && opening.channel) host->Release(opening.channel);
                if (openingPublished) _openingRead = [this, host, workspace](const std::string& agent, const std::string& native, const std::string& prompt) {
                    std::shared_ptr<MemoryChannel> currentChannel;
                    {
                        std::lock_guard lock{_gate};
                        if (_closed) return Json::Value{};
                        currentChannel = _openingChannel;
                    }
                    auto result = host->PrepareOpening(currentChannel, agent, native, prompt);
                    auto extractError = [](const auto& callResult) -> std::string {
                        if (callResult.response.isMember("error") && callResult.response["error"].isMember("code") &&
                            callResult.response["error"]["code"].isString())
                            return callResult.response["error"]["code"].asString();
                        return "none";
                    };
                    std::string rpcError = extractError(result);
                    // 通道因记忆开关切换或服务重建失效时，单次重新绑定后重试，避免单个会话永久丢失开场记忆。
                    if (!result.ok() || rpcError == "Disabled" || rpcError == "Unauthorized" || rpcError == "InvalidChannel")
                    {
                        const auto rebound = host->Bind(workspace, MemoryActor::Agent);
                        if (rebound.result.ok() && rebound.channel)
                        {
                            std::shared_ptr<MemoryChannel> staleChannel;
                            bool swapped{};
                            {
                                std::lock_guard lock{_gate};
                                if (!_closed)
                                {
                                    staleChannel = std::move(_openingChannel);
                                    _openingChannel = rebound.channel;
                                    currentChannel = rebound.channel;
                                    swapped = true;
                                }
                            }
                            if (swapped)
                            {
                                if (staleChannel) host->Release(staleChannel);
                                result = host->PrepareOpening(currentChannel, agent, native, prompt);
                                rpcError = extractError(result);
                                diagnostics::Log(diagnostics::Level::Debug, "memory-adapter", "opening_rebound",
                                    winrt::to_hstring(std::string{"mode=opening transport_ok="} + (result.ok() ? "1" : "0") + " rpc_error=" + rpcError));
                            }
                            else
                            {
                                host->Release(rebound.channel);
                            }
                        }
                    }
                    auto opening = result.ok() && result.response.isMember("result") ? result.response["result"] : Json::Value{};
                    if (!prompt.empty())
                    {
                        const auto ok = opening.isObject();
                        const auto version = result.response["rules_version"].isString() ? result.response["rules_version"].asString() : "unknown";
                        diagnostics::Log(ok ? diagnostics::Level::Debug : diagnostics::Level::Warn, "memory-adapter",
                            ok ? "prompt_prepared" : "prompt_unavailable",
                            winrt::to_hstring("mode=pending version=" + version + " count=" + std::to_string(result.response["change_count"].asUInt()) +
                                " transport=" + std::to_string(static_cast<int>(result.error)) + " reason=" + rpcError));
                        return opening;
                    }
                    const auto available = opening.isObject() && opening["contract"]["version"].isString();
                    diagnostics::Log(available ? diagnostics::Level::Debug : diagnostics::Level::Warn, "memory-adapter",
                        available ? "opening_available" : "opening_unavailable",
                        winrt::to_hstring(std::string{"mode=opening"} +
                            (available ? " contract=" + opening["contract"]["version"].asString() :
                                         " transport_ok=" + std::string{result.ok() ? "1" : "0"} +
                                         " rpc_error=" + rpcError +
                                         " has_result=" + (result.response.isMember("result") ? "1" : "0"))));
                    return opening;
                };
                _capture->RestoreKnownResume();
                const auto capture = _capture;
                const auto received = receiver->Start({}, workspace, root, _capturePipe, _cancellation,
                    {}, [capture](DWORD pid) { return capture->BeginFrame(pid); },
                    [capture](const Json::Value& frame, DWORD pid, std::shared_ptr<SourceFrameTicket> ticket) { return capture->Receive(frame, pid, std::move(ticket)); });
                std::lock_guard lock{_gate};
                if (!_closed && received.ok()) _captureBroker = receiver;
                else receiver->Stop();
            }
        }
        // 以当前用户的受保护继承 DACL 限制会话目录，避免个人层的字面量凭据向其他账户泄露。
        // Args: directory: 刚创建且应用拥有的目录。 Returns: 无。 Raises: Windows 安全 API 错误。
        static void Protect(const std::filesystem::path& directory)
        {
            wil::unique_handle token;
            THROW_IF_WIN32_BOOL_FALSE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put()));
            DWORD size{}; GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
            std::vector<BYTE> buffer(size);
            THROW_IF_WIN32_BOOL_FALSE(GetTokenInformation(token.get(), TokenUser, buffer.data(), size, &size));
            LPWSTR sid{};
            THROW_IF_WIN32_BOOL_FALSE(ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid));
            const auto freeSid = wil::scope_exit([&] { LocalFree(sid); });
            const auto sddl = std::wstring{L"D:P(A;OICI;FA;;;"} + sid + L")";
            PSECURITY_DESCRIPTOR descriptor{};
            THROW_IF_WIN32_BOOL_FALSE(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr));
            const auto freeDescriptor = wil::scope_exit([&] { LocalFree(descriptor); });
            THROW_IF_WIN32_BOOL_FALSE(SetFileSecurityW(directory.c_str(), DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, descriptor));
        }


    };
}

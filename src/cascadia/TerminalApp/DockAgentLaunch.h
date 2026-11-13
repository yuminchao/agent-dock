#pragma once
#include "DockAdapters/DockAdapterRegistry.h"
#include "DockAgentBroker.h"
#include "DockStructuredCapture.h"
#include "DockServiceHosts.h"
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
        std::shared_ptr<DockStructuredCapture> _capture;
        std::function<void(const CapturedEvent&)> _memoryCapture;
        std::shared_ptr<DockMemoryHost> _organizerHost;
        std::shared_ptr<MemoryChannel> _organizerChannel;
        std::shared_ptr<MemoryChannel> _openingChannel;
        std::function<Json::Value()> _openingRead;
        std::mutex _gate;
        friend class ::DockAgentBrokerTests;
        friend class ::DockCodexMemoryToolsTests;
        friend class ::DockClaudeConptyTests;
        std::shared_ptr<DockAgentBroker> _broker;
        std::shared_ptr<DockAgentCancellation> _cancellation{std::make_shared<DockAgentCancellation>()};
        std::function<void()> _afterStartForTest;
        std::atomic<bool> _closed{};
    public:
        std::wstring nativeSessionId;
        // 本次可信 Probe 返回的运行客户端版本，不从旧来源文件推断。
        std::wstring clientVersion;
        LaunchSpec launch;
        std::wstring commandline;
        std::atomic<bool> ready{};
        // 清理仅本会话拥有的配置。 Args: 无。 Returns: 无。 Raises: 无。
        ~DockAgentLaunch() { Stop(); std::error_code error; std::filesystem::remove_all(_directory, error); }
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
        // 序列化不含能力秘密的 MCP 配置；字段遵循客户端公开 schema。
        // Args: kind: 客户端；bridge: 应用内桥；pipe: 公开定位符；pid: 宿主 PID。
        // Returns: JSON 配置；dsh 使用 JSON 兼容 YAML patch list。 Raises: 不支持的类型。
        static Json::Value Config(AgentKind kind, const std::wstring& bridge, const std::wstring& pipe, DWORD pid)
        {
            Json::Value server{Json::objectValue};
            server["command"] = winrt::to_string(bridge);
            server["args"] = Json::Value{Json::arrayValue};
            for (const auto& arg : std::vector<std::wstring>{L"--pipe", pipe, L"--host-pid", std::to_wstring(pid)}) server["args"].append(winrt::to_string(arg));
            Json::Value result;
            if (kind == AgentKind::ClaudeCode) { server["type"] = "stdio"; result["mcpServers"]["agent_dock_memory"] = server; }
            else if (kind == AgentKind::OpenCode)
            {
                Json::Value command{Json::arrayValue}; command.append(server["command"]);
                for (const auto& arg : server["args"]) command.append(arg);
                result["mcp"]["agent_dock_memory"]["type"] = "local";
                result["mcp"]["agent_dock_memory"]["command"] = command;
                result["mcp"]["agent_dock_memory"]["enabled"] = true;
            }
            else if (kind == AgentKind::Dsh)
            {
                server["serverName"] = "agent_dock_memory"; server["transport"] = "stdio";
                server["failOnStartupError"] = false;
                Json::Value row; row["id"] = "agent-dock-memory"; row["name"] = "@deepseek-ai/dsh-mcp-client"; row["config"] = server;
                Json::Value patch; patch["insert"] = Json::Value{Json::arrayValue}; patch["insert"].append(row);
                result = Json::Value{Json::arrayValue}; result.append(patch);
            }
            else if (kind == AgentKind::Codex) result["mcp_servers"]["agent_dock_memory"] = server;
            else throw std::invalid_argument{"Unsupported agent"};
            return result;
        }
        // 为新会话生成专用配置及原生交互命令，不读取或修改用户配置。
        // Args: client/workspace: 已验证绑定；application: 应用目录；directory: 专属新目录；captureCheckpoint: cursor 路径；resume: 已登记精确原生身份。
        // Returns: 生命周期控制器。 Raises: 路径、配置写入或适配错误。
        static std::shared_ptr<DockAgentLaunch> Prepare(const Client& client, const Workspace& workspace,
            const std::filesystem::path& application, const std::filesystem::path& directory, const std::filesystem::path& captureCheckpoint = {}, const std::optional<ResumeRequest>& resume = {})
        {
            auto self = std::make_shared<DockAgentLaunch>();
            self->_preparedAtMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            self->launch = DockAdapterRegistry{}.Get(client.kind).BuildLaunch(client, workspace, resume);
            if(resume)self->nativeSessionId=resume->nativeId;
            self->_pipe = DockAgentBroker::NewPipeName();
            self->_capturePipe = DockAgentBroker::NewPipeName();
            if (self->_pipe.empty() || !std::filesystem::create_directory(directory)) throw std::runtime_error{"Session directory unavailable"};
            self->_directory = directory;
            self->_cursorFile = captureCheckpoint.empty() ? directory / L"transcript-cursor.json" : captureCheckpoint;
            Protect(directory);
            const auto config = directory / L"mcp.json";
            const auto bridge = application / L"agent-dock-mcp.exe";
            auto value = Config(client.kind, bridge.wstring(), self->_pipe, GetCurrentProcessId());
            if (client.kind == AgentKind::OpenCode)
            {
                const auto plugin = application / L"adapters/opencode/plugin.mjs";
                auto path = plugin.generic_wstring();
                const auto uri = winrt::Windows::Foundation::Uri{L"file:///" + path};
                value["plugin"] = Json::Value{Json::arrayValue};
                value["plugin"].append(winrt::to_string(uri.AbsoluteUri()));
            }
            if(client.kind==AgentKind::Dsh)
            {
                const auto plugin=application/L"adapters/dsh/source-plugin.mjs";
                if(std::filesystem::is_regular_file(plugin))
                {
                    const auto uri=winrt::Windows::Foundation::Uri{L"file:///"+plugin.generic_wstring()};
                    Json::Value row,patch;row["id"]="agent-dock-dsh-source";row["name"]=winrt::to_string(uri.AbsoluteUri());row["config"]["opening"]=true;
                    patch["insert"]=Json::Value{Json::arrayValue};patch["insert"].append(row);value.append(patch);
                }
            }
            Json::StreamWriterBuilder writer; writer["indentation"] = "";
            const auto json = Json::writeString(writer, value);
            Write(config, json);
            const auto dshMerge = application / L"adapters/dsh/runtime-merge.mjs";
            const bool mergeAvailable = client.kind == AgentKind::Dsh && std::filesystem::is_regular_file(dshMerge);
            auto& args = self->launch.args;
            if (client.kind == AgentKind::ClaudeCode)
            {
                self->nativeSessionId = resume?resume->nativeId:self->_capturePipe.substr(self->_capturePipe.size() - 36);
                auto plugin = application / L"adapters/claude-code";
                if (std::filesystem::is_regular_file(plugin / L"hooks/forward.cjs"))
                {
                    // 会话私有副本使用 exec-form 绝对路径；不依赖 CLI 启动的 Shell 是否保留 Node PATH。
                    wchar_t node[32768]{};
                    const auto length = SearchPathW(nullptr, L"node.exe", nullptr, ARRAYSIZE(node), node, nullptr);
                    if (!length || length >= ARRAYSIZE(node)) throw std::runtime_error{"Capture requires Node executable"};
                    const auto privatePlugin = directory / L"capture-plugin";
                    std::filesystem::copy(plugin, privatePlugin, std::filesystem::copy_options::recursive);
                    Json::Value hook, row, hooks;
                    hook["type"] = "command"; hook["command"] = winrt::to_string(node);
                    hook["args"] = Json::Value{Json::arrayValue}; hook["args"].append("${CLAUDE_PLUGIN_ROOT}/hooks/forward.cjs");
                    hook["timeout"] = 3;
                    row["hooks"] = Json::Value{Json::arrayValue}; row["hooks"].append(hook);
                    hooks["hooks"]["UserPromptSubmit"] = Json::Value{Json::arrayValue}; hooks["hooks"]["UserPromptSubmit"].append(row);
                    hook["timeout"] = 8; row["hooks"][0] = hook;
                    hooks["hooks"]["SessionStart"] = Json::Value{Json::arrayValue}; hooks["hooks"]["SessionStart"].append(row);
                    for(const auto* event : {"Stop","PostToolUse","SessionEnd"}) { hooks["hooks"][event]=Json::Value{Json::arrayValue};hooks["hooks"][event].append(row); }
                    Write(privatePlugin / L"hooks/hooks.json", Json::writeString(writer, hooks));
                    plugin = privatePlugin;
                }
                args = {L"--mcp-config", config.wstring(), L"--plugin-dir", plugin.wstring(), resume?L"--resume":L"--session-id", self->nativeSessionId};
            }
            else if (client.kind == AgentKind::Dsh && mergeAvailable) {args = {L"--config", config.wstring()};if(resume){args.emplace_back(L"--resume");args.push_back(resume->nativeId);}}
            else if (client.kind == AgentKind::Codex)
            {
                args = {L"--no-daemon"};
                const auto& server = value["mcp_servers"]["agent_dock_memory"];
                const auto literal = [](const std::wstring& text) {
                    if (text.find_first_of(L"'\r\n") != std::wstring::npos) throw std::invalid_argument{"Unsupported TOML literal"};
                    return L"'" + text + L"'";
                };
                args.emplace_back(L"-c"); args.push_back(L"mcp_servers.agent_dock_memory.command=" + literal(bridge.wstring()));
                std::wstring array{L"["};
                for (const auto& arg : server["args"]) { if (array.size() > 1) array += L","; array += literal(winrt::to_hstring(arg.asString()).c_str()); }
                args.emplace_back(L"-c"); args.push_back(L"mcp_servers.agent_dock_memory.args=" + array + L"]");
                const auto hook=application/L"adapters/codex/hook-mcp.mjs";
                if(std::filesystem::is_regular_file(hook))
                {
                    wchar_t node[32768]{};const auto length=SearchPathW(nullptr,L"node.exe",nullptr,ARRAYSIZE(node),node,nullptr);
                    if(!length||length>=ARRAYSIZE(node))throw std::runtime_error{"Capture requires Node executable"};
                    args.insert(args.end(),{L"--enable",L"hooks"});
                    args.emplace_back(L"-c");args.push_back(L"mcp_servers.agent_dock_hook.command="+literal(node));
                    args.emplace_back(L"-c");args.push_back(L"mcp_servers.agent_dock_hook.args=["+literal(hook.wstring())+L"]");
                    args.emplace_back(L"-c");args.emplace_back(L"mcp_servers.agent_dock_hook.env_vars=['AGENT_DOCK_EVENT_PIPE']");
                    args.emplace_back(L"-c");args.emplace_back(LR"(hooks.SessionStart=[{hooks=[{type="mcp_tool",server="agent_dock_hook",tool="forward_hook",timeout=8,input={event={hook_event_name="${hook_event_name}",session_id="${session_id}",cwd="${cwd}",transcript_path="${transcript_path}",source="${source}"}}}]}])");
                }
            }
            if(resume&&client.kind==AgentKind::Codex){args.emplace_back(L"resume");args.push_back(resume->nativeId);}
            std::wstring arguments;
            for (const auto& arg : args) { if (!arguments.empty()) arguments += L' '; arguments += Quote(arg); }
            auto executable = self->launch.executable;
            auto extension = std::filesystem::path{executable}.extension().wstring();
            std::transform(extension.begin(), extension.end(), extension.begin(), towlower);
            if (extension == L".cmd" || extension == L".bat")
            {
                if (executable.find_first_of(L"%\r\n\"") != std::wstring::npos) throw std::invalid_argument{"Unsafe batch path"};
                // cmd 不理解 CRT 的反斜杠转义；拒绝生成含嵌套引号的 batch 参数，避免 Shell 重解释。
                for (const auto& arg : args) if (arg.find_first_of(L"%\r\n\"") != std::wstring::npos) throw std::invalid_argument{"Batch arguments require native executable"};
                wchar_t system[MAX_PATH]{}; if (!GetSystemDirectoryW(system, ARRAYSIZE(system))) throw std::runtime_error{"System path unavailable"};
                arguments = L"/d /v:off /s /c \"" + Quote(executable) + (arguments.empty() ? L"" : L" " + arguments) + L"\"";
                executable = (std::filesystem::path{system} / L"cmd.exe").wstring();
            }
            // PowerShell 只承载每子进程环境和 .NET CreateProcess，参数由 CRT 编码；不通过脚本 eval 执行用户文本。
            std::wstring script = L"$ErrorActionPreference='Stop'\r\n";
            if (client.kind == AgentKind::ClaudeCode || client.kind == AgentKind::OpenCode || client.kind == AgentKind::Dsh || client.kind==AgentKind::Codex) script += L"$env:AGENT_DOCK_EVENT_PIPE=" + Ps(self->_capturePipe) + L"\r\n";
            if (client.kind == AgentKind::OpenCode)
            {
                if(resume)script+=L"$env:AGENT_DOCK_NATIVE_SESSION_ID="+Ps(resume->nativeId)+L"\r\n";
                else script+=L"Remove-Item Env:AGENT_DOCK_NATIVE_SESSION_ID -ErrorAction SilentlyContinue\r\n";
                const auto helper = application / L"adapters/opencode/prepare-config.mjs";
                if (std::filesystem::is_regular_file(helper))
                {
                    wchar_t node[32768]{};
                    const auto length = SearchPathW(nullptr, L"node.exe", nullptr, ARRAYSIZE(node), node, nullptr);
                    if (!length || length >= ARRAYSIZE(node)) throw std::runtime_error{"Capture requires Node executable"};
                    script += L"$env:OPENCODE_CONFIG_CONTENT=(& " + Ps(node) + L" " + Ps(helper.wstring()) + L" " + Ps(config.wstring()) +
                        L")\r\nif ($LASTEXITCODE -ne 0) { throw 'AgentDockConfigMergeFailed' }\r\n";
                }
                else script += L"$env:OPENCODE_CONFIG=" + Ps(config.wstring()) + L"\r\n";
            }
            if (mergeAvailable)
                script += L"$env:NODE_OPTIONS=($env:NODE_OPTIONS + ' --import=' + ([System.Uri]::new(" + Ps(dshMerge.wstring()) + L")).AbsoluteUri).Trim()\r\n";
            script += L"$p=New-Object System.Diagnostics.ProcessStartInfo\r\n$p.UseShellExecute=$false\r\n$p.FileName=" + Ps(executable) +
                L"\r\n$p.Arguments=" + Ps(arguments) + L"\r\n$p.WorkingDirectory=" + Ps(workspace.path) +
                L"\r\n$c=[System.Diagnostics.Process]::Start($p)\r\n$c.WaitForExit()\r\nexit $c.ExitCode\r\n";
            Write(directory / L"launch.ps1", "\xef\xbb\xbf" + winrt::to_string(script));
            wchar_t system[MAX_PATH]{}; if (!GetSystemDirectoryW(system, ARRAYSIZE(system))) throw std::runtime_error{"System path unavailable"};
            self->commandline = Quote((std::filesystem::path{system} / L"WindowsPowerShell/v1.0/powershell.exe").wstring()) +
                L" -NoLogo -NoProfile -ExecutionPolicy Bypass -File " + Quote((directory / L"launch.ps1").wstring());
            return self;
        }
        // 在终端创建后、根绑定前固定 pane 与应用身份；只允许宿主调用。
        // Args: client/workspace/session/pane: 宿主对象；memory/nativeSession/status/history: 可信回调；sessionName: 模型显示名快照。
        // Returns: 无。 Raises: 内存分配失败。
        void ConfigureCapture(const Client& client, const Workspace& workspace, const std::wstring& session,
                              const std::wstring& pane, std::function<void(const CapturedEvent&)> memory = {},
                              std::function<void(const std::string&)> nativeSession = {},
                              std::function<void(const std::string&)> status = {},
                              std::function<HistoryHostResult(const std::string&,Json::Value)> history = {}, const std::wstring& sessionName = {})
        {
            if (client.kind != AgentKind::ClaudeCode && client.kind != AgentKind::OpenCode && client.kind != AgentKind::Dsh && client.kind!=AgentKind::Codex) return;
            _memoryCapture = std::move(memory);
            EventBindings binding;
            binding.workspaceId = winrt::to_string(workspace.id); binding.clientId = winrt::to_string(client.id);
            binding.sessionId = winrt::to_string(session); binding.paneId = winrt::to_string(pane);
            binding.nativeSessionId = winrt::to_string(nativeSessionId);
            binding.clientVersion=winrt::to_string(clientVersion);
            binding.workspaceName=winrt::to_string(workspace.name);binding.sessionName=winrt::to_string(sessionName);
            _capture = std::make_shared<DockStructuredCapture>(std::move(binding), client.kind, workspace.path, [weak = weak_from_this()](const CapturedEvent& event) {
                if (auto self = weak.lock()) if (self->_memoryCapture) self->_memoryCapture(event);
            }, std::move(nativeSession), _preparedAtMs, [weak = weak_from_this()] {
                if (auto self = weak.lock()) if (self->_openingRead) return self->_openingRead();
                return Json::Value{};
            }, std::move(status), _cursorFile, std::move(history));
        }
        // 后台有限等待真实 ConPTY 根句柄；成功后保持端点到明确关闭或根退出。
        // Args: root: 仅返回捕获 Connection 的 RootProcessHandle；workspace: 固定可信项目。
        // Returns: 无。 Raises: 线程创建失败。
        void Bind(std::function<uint64_t()> root, std::string workspace)
        {
            auto self = shared_from_this();
            std::thread([self, root = std::move(root), workspace = std::move(workspace)] {
                winrt::init_apartment(winrt::apartment_type::multi_threaded);
                try
                {
                    wil::unique_handle process;
                    for (unsigned retry = 0; retry < 100 && !self->_closed; ++retry)
                    {
                        if (const auto handle = root())
                        {
                            HANDLE copy{};
                            if (DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(handle), GetCurrentProcess(), &copy, PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 0)) { process.reset(copy); break; }
                        }
                        Sleep(50);
                    }
                    if (!process || self->_closed) return;
                    auto& service = DockServiceHosts::Shared();
                    { std::lock_guard lock{service.gate}; service.Ensure(); }
                    self->StartBroker(service.host, workspace, process.get());
                    while (!self->_closed && WaitForSingleObject(process.get(), 250) == WAIT_TIMEOUT) { if(self->_capture)self->_capture->Poll(); }
                    self->Stop();
                    std::error_code error; std::filesystem::remove_all(self->_directory, error);
                }
                catch (...) { self->Stop(); }
            }).detach();
        }
        // 明确关闭时同步撤销端点，不终止任何终端进程。 Args: 无。 Returns: 无。 Raises: 无。
        void Stop() noexcept
        {
            _closed = true;
            if(_capture)_capture->Stop();
            { std::lock_guard lock{_cancellation->issuance}; if (_cancellation->event) SetEvent(_cancellation->event.get()); }
            std::shared_ptr<DockAgentBroker> broker, captureBroker;
            std::shared_ptr<DockMemoryHost> organizerHost;
            std::shared_ptr<MemoryChannel> organizerChannel, openingChannel;
            { std::lock_guard lock{_gate}; broker = std::move(_broker); captureBroker = std::move(_captureBroker);
              organizerHost = std::move(_organizerHost); organizerChannel = std::move(_organizerChannel); openingChannel = std::move(_openingChannel); ready = false; }
            if (broker) broker->Stop();
            if (captureBroker) captureBroker->Stop();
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
        // 在后台建立候选端点；服务 RPC 不持有 UI 关闭门，迟到结果不得发布。
        // Args: host/workspace/root: 固定可信绑定。 Returns: 无。 Raises: 分配或服务错误。
        void StartBroker(const std::shared_ptr<DockMemoryHost>& host, const std::string& workspace, HANDLE root)
        {
            if (_closed) return;
            auto candidate = std::make_shared<DockAgentBroker>();
            const auto result = candidate->Start(host, workspace, root, _pipe, _cancellation);
            if (_afterStartForTest) _afterStartForTest();
            bool published{};
            { std::lock_guard lock{_gate};
              if (!_closed && result.ok()) { _broker = candidate; ready = true; published = true; } }
            if (!published) candidate->Stop();
            if (_capture && !_closed)
            {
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
                if (openingPublished) _openingRead = [host, channel = opening.channel] {
                    Json::Value request;
                    request["id"] = "source-opening"; request["method"] = "memory.opening"; request["params"] = Json::Value{Json::objectValue};
                    const auto result = host->Call(channel, request, 1500);
                    return result.ok() && result.response.isMember("result") ? result.response["result"] : Json::Value{};
                };
                const auto organizer = host->Bind(workspace, MemoryActor::Organizer);
                bool organizerPublished{};
                if (organizer.result.ok() && organizer.channel)
                {
                    std::lock_guard lock{_gate};
                    if (!_closed) { _organizerHost = host; _organizerChannel = organizer.channel; organizerPublished = true; }
                }
                if (!organizerPublished && organizer.channel) host->Release(organizer.channel);
                if(organizerPublished)_capture->UseMemory(host,organizer.channel);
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
        // 编码 PowerShell 常量，不执行字符串。 Args: value: 常量。 Returns: 单引号字面量。 Raises: 内存不足。
        static std::wstring Ps(const std::wstring& value) { std::wstring out{L"'"}; for (auto c : value) { out += c; if (c == L'\'') out += c; } return out + L"'"; }
        // 完整写入应用拥有的文件。 Args: path/content: 目标和字节。 Returns: 无。 Raises: I/O 失败。
        static void Write(const std::filesystem::path& path, const std::string& content) { std::ofstream stream{path, std::ios::binary}; stream.exceptions(std::ios::failbit | std::ios::badbit); stream << content; stream.close(); }
    };
}

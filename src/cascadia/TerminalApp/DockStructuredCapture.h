#pragma once
#include <AgentDockLog.h>
#include "DockAdapters/DockAdapterRegistry.h"
#include "DockHistoryRuntime.h"
#include "DockSourceMetadata.h"
#include "DockNativeTranscript.h"
#include "DockTranscriptSinks.h"
#include "DockSnapshotAdmission.h"
#include "DockAdapters/DshSourceParser.h"
#include "DockAdapters/CodexDiscovery.h"
#include <chrono>
#include <map>
namespace agent_dock
{
    class DockStructuredCapture : public std::enable_shared_from_this<DockStructuredCapture>
    {
        std::function<void(const DockSourceMetadata&)> _metadata;
        EventBindings _binding;
        AgentKind _kind;
        std::wstring _cwd;
        std::function<void(const CapturedEvent&)> _memory;
        std::function<void(const std::string&)> _nativeSession;
        std::function<Json::Value()> _opening;
        std::function<Json::Value(const std::string&, const std::string&)> _prepareOpening;

        // 按已验证身份取快照。Args: native 为原生会话。Returns: 模型上下文或空值。Raises: 回调错误。
        Json::Value Opening(const std::string& native)
        {
            if (_prepareOpening) return _prepareOpening(native, {});
            return _opening ? _opening() : Json::Value{};
        }
        std::function<void(const std::string&)> _status;
        std::string _lastStatus;
        Json::Value _antigravityOpening;
        uint32_t _antigravityUnchangedCount{};
        static constexpr uint32_t kMemoryReminderInterval = 8;
        std::filesystem::path _checkpoint;
        std::unique_ptr<DockTranscriptSinks> _transcript;
        std::unique_ptr<DockSnapshotAdmission> _snapshots;
        std::map<std::string,uint64_t> _snapshotRevisions;
        uint64_t _nextRevision{};
        bool _sourceOpened{};
        bool _preboundNative{};
        std::shared_ptr<DockMemoryHost> _memoryHost;
        std::shared_ptr<MemoryChannel> _memoryChannel;
        std::function<HistoryHostResult(const std::string&,Json::Value)> _history;
        std::mutex _sourceGate;
        std::atomic<bool> _stopped{};
        std::filesystem::path _boundTranscript;
        DWORD _rootPid{};
        wil::unique_handle _rootProcess;
        uint64_t _rootCreated{};
        // 新正文读取同时受关闭状态和持有的原根进程实例限制。
        // Args: 无。Returns: 来源是否仍可读取。Raises: 无。
        bool SourceAlive() const noexcept {return !_stopped.load()&&(!_rootProcess||WaitForSingleObject(_rootProcess.get(),0)==WAIT_TIMEOUT);}
        void Status(const std::string& value) { if (_lastStatus != value) { _lastStatus = value; if (_status) _status(value); } }
        int64_t _attachedAtMs{};
        static int64_t Now() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
        // 仅导入官方明确路径 cursor 后的原生 UUID 消息；附件和未知记录不作为用户事实。
        // Args: event: 官方 hook 元数据；pid: 内核对端。 Returns: 分条实际收据。 Raises: 来源或 cursor 错误。
        Json::Value ReadClaude(const Json::Value& event,DWORD pid)
        {
            if(!_transcript||!event["transcript_path"].isString())throw std::runtime_error{"MissingTranscript"};
            return _transcript->Pump(std::filesystem::path{winrt::to_hstring(event["transcript_path"].asString()).c_str()},pid);
        }
    public:
        // 启动前安装宿主快照回调。Args: prepare 为可信开场读取器。Returns: 无。Raises: 无。
        void UseOpening(std::function<Json::Value(const std::string&, const std::string&)> prepare) { _prepareOpening = std::move(prepare); }
        // 固定本应用会话身份；nativeSessionId 必须来自明确启动参数，不能由第一条 hook 任意绑定。
        // Args: binding: 固定身份；kind: 客户端；cwd: 项目；memory: 独立可信提炼回调。
        // Returns: 接收器。 Raises: 内存分配失败。
        DockStructuredCapture(EventBindings binding, AgentKind kind, std::wstring cwd,
                              std::function<void(const CapturedEvent&)> memory = {},
                              std::function<void(const std::string&)> nativeSession = {}, int64_t attachedAtMs = 0, std::function<Json::Value()> opening = {}, std::function<void(const std::string&)> status = {}, std::filesystem::path checkpoint = {}, std::function<HistoryHostResult(const std::string&,Json::Value)> history = {}) :
            _binding(std::move(binding)), _kind(kind), _cwd(std::move(cwd)), _memory(std::move(memory)), _nativeSession(std::move(nativeSession)), _opening(std::move(opening)), _status(std::move(status)), _checkpoint(std::move(checkpoint)), _history(std::move(history)), _attachedAtMs(attachedAtMs ? attachedAtMs : Now()) {_preboundNative=!_binding.nativeSessionId.empty();}
        // 显式订阅无正文元数据；回调不会产生正文票据。
        // Args: callback: 元数据接收器。Returns: 无。Raises: 分配错误。
        void UseSourceMetadata(std::function<void(const DockSourceMetadata&)> callback){std::lock_guard lock{_sourceGate};_metadata=std::move(callback);}
        // 接入可信 Organizer 实例；后续原票据与只读 receipt 不改变项目范围。
        // Args: host/channel: 宿主实际绑定。Returns: 无。Raises: 无。
        void UseMemory(std::shared_ptr<DockMemoryHost> host,std::shared_ptr<MemoryChannel> channel){_memoryHost=std::move(host);_memoryChannel=std::move(channel);if(_transcript)_transcript->UseMemory(_memoryHost,_memoryChannel);}
        // 绑定可信根 PID 仅用作来源证据，不接受 JSON 自报值。
        // Args: pid: 真实 ConPTY 根句柄报告的 PID。Returns: 无。Raises: 无。
        void UseRoot(DWORD pid){_rootPid=pid;if(_transcript)_transcript->UseRoot(pid);}
        // 复制宿主真实根句柄，禁止 PID 复用或换根延长原来源授权。
        // Args: root: ConPTY 的原进程句柄。Returns: 无。Raises: 根无效或重绑定。
        void UseRootProcess(HANDLE root)
        {
            FILETIME created{},exit{},kernel{},user{};
            if(!root||WaitForSingleObject(root,0)!=WAIT_TIMEOUT||!GetProcessTimes(root,&created,&exit,&kernel,&user))throw std::runtime_error{"SourceRootUnavailable"};
            const auto version=(static_cast<uint64_t>(created.dwHighDateTime)<<32)|created.dwLowDateTime;
            std::lock_guard lock{_sourceGate};if(_stopped)return;
            if(_rootProcess){if(_rootPid==GetProcessId(root)&&_rootCreated==version)return;throw std::runtime_error{"SourceRootRebindRejected"};}
            HANDLE copy{};if(!DuplicateHandle(GetCurrentProcess(),root,GetCurrentProcess(),&copy,PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,0))throw std::runtime_error{"SourceRootUnavailable"};
            _rootProcess.reset(copy);_rootCreated=version;_rootPid=GetProcessId(copy);if(_transcript)_transcript->UseRoot(_rootPid);
        }
        // 正式恢复缺少 SessionStart 时，仅接回宿主已验证的精确来源，并重新取 EOF。
        // Args: 无。Returns: 是否恢复来源；失败不扫描其他文件。Raises: 状态回调错误。
        bool RestoreKnownResume()
        {
            std::lock_guard lock{_sourceGate};
            if(_kind!=AgentKind::Codex||!_preboundNative||!_rootProcess||!SourceAlive())return false;
            if(!_boundTranscript.empty())return true;
            try{
                const auto checkpoint = IsBotLikeWorkspace(_binding.workspaceId) ?
                    DockNativeTranscript::BotCheckpoint(_checkpoint, _binding.nativeSessionId) : _checkpoint;
                const auto source=DockNativeTranscript::ReadKnownSource(checkpoint,_binding.nativeSessionId);
                DockNativeTranscript::FirstRecord(source.path,[&](const Json::Value& header){
                    if(!SourceAlive()||!CodexDiscoveryMatches(header,_binding.nativeSessionId,_cwd,0,Now()))throw std::runtime_error{"ResumeSourceMismatch"};
                    auto sinks=std::make_unique<DockTranscriptSinks>(_binding,_kind,_cwd,_checkpoint,_history,[this](const std::string& status){Status(status);},_memory,[this]{return SourceAlive();});
                    sinks->UseMemory(_memoryHost,_memoryChannel);sinks->UseRoot(_rootPid);sinks->Attach(source.path,false,source.identity);
                    _transcript=std::move(sinks);_boundTranscript=source.path;
                });
                if(_nativeSession)_nativeSession(_binding.nativeSessionId);Status("ResumeSourceReady");return true;
            }catch(...){Status("ResumeSourceUnavailable");return false;}
        }
        // 明确关闭只撤销后续读取，不等待后台服务或持有 UI 门。
        // Args: 无。Returns: 无。Raises: 无。
        void Stop() noexcept
        {
            if(_stopped.exchange(true))return;
            if(auto self=weak_from_this().lock())try{std::thread([self]{
                const auto deadline=GetTickCount64()+15000;
                while(true){
                    try{if(self->FlushPending())break;}catch(...){}
                    bool retainUnknown{};
                    {std::lock_guard lock{self->_sourceGate};retainUnknown=!self->_history&&self->_snapshots&&self->_snapshots->HasUnknown();}
                    if(GetTickCount64()>=deadline&&!retainUnknown)break;
                    Sleep(GetTickCount64()<deadline?25:1000);
                }
            }).detach();}catch(...){}
        }
        // 测试与后台关闭路径共用原批次排空，不创建新的来源授权。
        // Args: 无。Returns: 是否完成。Raises: 服务或分配错误。
        bool FlushPending(){std::lock_guard lock{_sourceGate};const bool a=!_transcript||_transcript->FlushPending();const bool b=!_snapshots||_snapshots->FlushPending();return a&&b;}
        // 根仍存活时重试原批次并刷新已绑定的单文件，不接收新的来源路径。
        // Args: 无。Returns: 无。Raises: 错误经固定状态报告。
        void Poll()
        {
            if(_stopped)return;std::unique_lock lock{_sourceGate,std::try_to_lock};
            if(!lock.owns_lock()||_stopped)return;
            if(_snapshots)_snapshots->FlushPending();
            if(!_transcript||_boundTranscript.empty())return;
            _transcript->Pump(_boundTranscript,0);
        }
        // 在读取正文之前为已绑定来源冻结双票，首次 metadata 不产生正文权限。
        // Args: pid: 内核对端。Returns: 私有原票或空。Raises: 服务或分配错误。
        std::shared_ptr<SourceFrameTicket> BeginFrame(DWORD pid = 0)
        {
            std::lock_guard lock{_sourceGate};
            if(!SourceAlive()||(_kind!=AgentKind::OpenCode&&_kind!=AgentKind::Dsh)||!_sourceOpened)return {};
            if(!_snapshots)_snapshots=std::make_unique<DockSnapshotAdmission>(_binding,_kind,_memoryHost,_memoryChannel,_history);
            return _snapshots->BeginFrame(pid);
        }
        // 解析固定版本官方事件并仅使用读取前原票，同文不同原生身份保持独立。
        // Args: frame: 原始消息；pid: 内核对端；ticket: 读取前冻结的双票。Returns: 原票收据。Raises: 服务错误。
        Json::Value Receive(const Json::Value& frame, DWORD pid, std::shared_ptr<SourceFrameTicket> ticket = {})
        {
            std::lock_guard lock{_sourceGate};
            Json::Value response;
            const auto fail = [&](const char* reason) { response["capture_error"] = reason; response["capture_outcome"]="Rejected"; Status(reason); return response; };
            if(_stopped)return fail("CaptureClosed");
            if(_rootProcess&&!SourceAlive())return fail("SourceRootClosed");
            const bool claude = _kind == AgentKind::ClaudeCode;
            const bool openCode = _kind == AgentKind::OpenCode;
            const bool dsh = _kind == AgentKind::Dsh;
            const bool codex = _kind == AgentKind::Codex;
            const bool antigravity = _kind == AgentKind::Antigravity;
            if ((!claude && !openCode && !dsh && !codex && !antigravity) || !frame.isObject() || frame.size() != 3 ||
                frame["protocol"] != (claude ? "agent-dock-claude-hook-v2" : openCode ? "agent-dock-opencode-plugin-v1" : codex ? "agent-dock-codex-source-v1" : antigravity ? "agent-dock-antigravity-hook-v1" : "agent-dock-dsh-plugin-v1") ||
                !frame["event_id"].isString() || (frame["event_id"].asString().empty() || frame["event_id"].asString().size() > 512) || !frame["event"].isObject()) return fail("UnknownSchema");
            const auto& event = frame["event"];
            if (antigravity)
            {
                static const std::regex uuid{"[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}"};
                if (!_rootProcess || (event["hookEventName"] != "SessionStart" && event["hookEventName"] != "PreInvocation") ||
                    !event["conversationId"].isString() || event["conversationId"].asString().size() != 36 ||
                    !std::regex_match(event["conversationId"].asString(), uuid) || !event["cwd"].isString() ||
                    !CodexProjectPathMatches(winrt::to_hstring(event["cwd"].asString()).c_str(), _cwd))
                    return fail("NativeBindingMismatch");
                const auto native = event["conversationId"].asString();
                if (!_binding.nativeSessionId.empty() && _binding.nativeSessionId != native) return fail("NativeBindingMismatch");
                if (!_sourceOpened)
                {
                    _binding.nativeSessionId = native;
                    if (_nativeSession) _nativeSession(native);
                    _sourceOpened = true;
                }
                const auto opening = Opening(native);
                const char* delivery = "unavailable";
                if (opening.isObject())
                {
                    if (opening != _antigravityOpening)
                    {
                        response["opening"] = opening;
                        _antigravityOpening = opening;
                        _antigravityUnchangedCount = 0;
                        delivery = "full";
                    }
                    else
                    {
                        response["unchanged"] = true;
                        ++_antigravityUnchangedCount;
                        if (_antigravityUnchangedCount % kMemoryReminderInterval == 0)
                        {
                            response["reminder"] = true;
                            delivery = "reminder";
                        }
                        else
                        {
                            delivery = "unchanged";
                        }
                    }
                }
                else
                {
                    response["unchanged"] = true;
                }
                diagnostics::Log(diagnostics::Level::Debug, "memory-adapter", "opening_delivery",
                    winrt::to_hstring(std::string{"client=antigravity delivery="} + delivery +
                        " unchanged_count=" + std::to_string(_antigravityUnchangedCount)));
                Status(opening.isObject() ? "OpeningAvailable" : "OpeningDisabledOrUnavailable");
                return response;
            }
            if(codex)
            {
                const bool opening = event["request"] == "opening";
                const bool discovery = event["request"] == "discovery";
                if(event["source_version"]!="0.157.1"||(!opening&&!discovery)||!event["native_event"].isObject())return fail("ReadonlyDiscoveryOnly");
                const auto& input=event["native_event"];
                const auto logMismatch = [&](const char* reason, bool hasPath) {
                    const auto hookName = input["hook_event_name"].isString() ? input["hook_event_name"].asString() : "";
                    const auto sourceVal = input["source"].isString() ? input["source"].asString() : "";
                    diagnostics::Log(diagnostics::Level::Warn, "source-adapter", "binding-mismatch",
                        winrt::to_hstring("kind=codex reason=" + std::string{reason} +
                            " hook_event=" + hookName + " source=" + sourceVal +
                            " prebound=" + (_preboundNative ? "1" : "0") +
                            " has_bound_native=" + (!_binding.nativeSessionId.empty() ? "1" : "0") +
                            " has_bound_transcript=" + (!_boundTranscript.empty() ? "1" : "0") +
                            " has_path=" + (hasPath ? "1" : "0")));
                    return fail("NativeBindingMismatch");
                };
                if(input["hook_event_name"]!=(opening?"SessionStart":"Stop")||!input["session_id"].isString()||input["session_id"].asString().empty()||!input["cwd"].isString()||
                    !CodexProjectPathMatches(winrt::to_hstring(input["cwd"].asString()).c_str(),_cwd))return logMismatch("event_or_cwd", input["transcript_path"].isString());
                const auto native=input["session_id"].asString();
                if(!_binding.nativeSessionId.empty()&&_binding.nativeSessionId!=native)return logMismatch("session_id", input["transcript_path"].isString());
                if (opening && _boundTranscript.empty() && input["source"] != "startup" &&
                    !(input["source"] == "resume" && _preboundNative)) return logMismatch("source", input["transcript_path"].isString());
                if (discovery && !_boundTranscript.empty()) return response;
                const auto path = input["transcript_path"].isString() ?
                    std::filesystem::path{winrt::to_hstring(input["transcript_path"].asString()).c_str()} : std::filesystem::path{};
                if (discovery && path.empty()) return fail("SourceMetadataUnavailable");
                if(!_boundTranscript.empty()&&!path.empty()&&_boundTranscript!=path)return logMismatch("transcript_path", true);
                if(_boundTranscript.empty() && !path.empty())try{
                    DockNativeTranscript::FirstRecord(path,[&](const Json::Value& header){
                        const bool resume=(discovery||input["source"]=="resume")&&_preboundNative;
                        if((!discovery&&input["source"]!="startup"&&!resume)||!CodexDiscoveryMatches(header,native,_cwd,resume?0:_attachedAtMs,Now()))throw std::runtime_error{"NativeBindingMismatch"};
                        auto candidate=_binding;candidate.nativeSessionId=native;
                        auto sinks=std::make_unique<DockTranscriptSinks>(candidate,_kind,_cwd,_checkpoint,_history,[this](const std::string& status){Status(status);},_memory,[this]{return SourceAlive();});
                        sinks->UseMemory(_memoryHost,_memoryChannel);sinks->UseRoot(_rootPid);sinks->Attach(path,!resume);
                        _binding=std::move(candidate);_transcript=std::move(sinks);_boundTranscript=path;
                    });
                    if(_nativeSession)_nativeSession(native);
                }catch(...){
                    if (discovery || (input["source"]!="startup" && input["source"]!="resume")) return fail("SourceMetadataMismatch");
                    Status("SourceBindingDeferred");
                }
                if (discovery) return response;
                response["opening"]=Opening(native);Status(response["opening"].isObject()?"OpeningAvailable":"OpeningDisabledOrUnavailable");return response;
            }
            if (claude && (event["session_id"] != _binding.nativeSessionId || !event["cwd"].isString() ||
                std::filesystem::path{winrt::to_hstring(event["cwd"].asString()).c_str()}.lexically_normal() != std::filesystem::path{_cwd}.lexically_normal())) return fail("NativeBindingMismatch");
            if (claude && event["hook_event_name"] == "SessionStart")
            {
                bool sourceReady{};
                if(event["transcript_path"].isString())
                {
                    try
                    {
                        if(!_transcript){_transcript=std::make_unique<DockTranscriptSinks>(_binding,_kind,_cwd,_checkpoint,_history,[this](const std::string& status){Status(status);},_memory,[this]{return SourceAlive();});_transcript->UseMemory(_memoryHost,_memoryChannel);_transcript->UseRoot(_rootPid);}
                        _transcript->Attach(std::filesystem::path{winrt::to_hstring(event["transcript_path"].asString()).c_str()});
                        _boundTranscript=std::filesystem::path{winrt::to_hstring(event["transcript_path"].asString()).c_str()};
                        sourceReady=true;
                    }
                    catch(...) {response["capture_error"]="TranscriptUnavailable";}
                }
                // 精确预期 ID、项目与 transcript 均已验证后只发布一次身份，不申请正文票据。
                if(sourceReady && !_sourceOpened)
                {
                    _sourceOpened=true;
                    if(_nativeSession)_nativeSession(_binding.nativeSessionId);
                }
                if (!_opening && !_prepareOpening) return fail("OpeningUnavailable");
                response["opening"] = Opening(_binding.nativeSessionId);
                Status(sourceReady || !event.isMember("transcript_path") ? (response["opening"].isObject() ? "OpeningAvailable" : "OpeningDisabledOrUnavailable") : "TranscriptUnavailable");
                return response;
            }
            if (claude && event["hook_event_name"] == "UserPromptSubmit" && _prepareOpening)
            {
                response["awaiting_transcript"] = true;
                response["prompt_context"] = _prepareOpening(_binding.nativeSessionId, frame["event_id"].asString());
                return response;
            }
            if(claude && _transcript)
            {
                if(event["hook_event_name"]=="UserPromptSubmit") {response["awaiting_transcript"]=true;return response;}
                if(event["hook_event_name"]=="Stop"||event["hook_event_name"]=="PostToolUse"||event["hook_event_name"]=="SessionEnd")
                {
                    try {return ReadClaude(event,pid);}catch(...){return fail("TranscriptUnavailable");}
                }
            }
            if(claude && event["hook_event_name"]!="UserPromptSubmit")return fail("UnsupportedNativeEvent");
            if(dsh)
            {
                if(event["source_version"]!="0.0.1"||event["source_revision"]!="5329bef04d71e003ce07dd978d84dc2c4ab0795b"||!event["session"].isObject())return fail("UnknownSourceVersion");
                if(event["request"]=="opening")
                {
                    const auto& session=event["session"];
                    if(!session["id"].isString()||session["id"].asString().empty()||session["id"].asString().size()>512||!session["createdAt"].isInt64()||
                        (session["createdAt"].asInt64()<_attachedAtMs&&!_preboundNative)||session["createdAt"].asInt64()>Now()||!event["cwd"].isString()||
                        std::filesystem::path{winrt::to_hstring(event["cwd"].asString()).c_str()}.lexically_normal()!=std::filesystem::path{_cwd}.lexically_normal()||
                        (!_binding.nativeSessionId.empty()&&session["id"]!=_binding.nativeSessionId))return fail("NativeBindingMismatch");
                    _binding.nativeSessionId=session["id"].asString();if(_nativeSession)_nativeSession(_binding.nativeSessionId);
                    response["source_opened"]=true;response["opening"]=Opening(_binding.nativeSessionId);_sourceOpened=true;Status("SourceBound");return response;
                }
                if(event["session"]["id"]!=_binding.nativeSessionId)return fail("NativeBindingMismatch");
                if(event["native_event"]["type"]=="assistant/chunk"||event["native_event"]["type"]=="tool/call")
                {response["awaiting_native_message"]=true;return response;}
            }
            if (openCode && ((event["source_version"] != "1.17.11" && event["source_version"] != "1.19.5") || (!_binding.clientVersion.empty() && event["source_version"] != _binding.clientVersion))) return fail("UnknownSourceVersion");
            if (openCode && (event["native_event"]["type"] == "session.created" || event["native_event"]["type"] == "session.bound"))
            {
                const auto& info = event["native_event"]["properties"]["info"];
                if ((info.isMember("parentID") && !info["parentID"].isNull()) || !info["id"].isString() || !info["id"].asString().starts_with("ses_") || info["id"].asString().size() > 128 ||
                    (event["native_event"]["type"]=="session.created" && ((info.isMember("version") && info["version"] != event["source_version"]) || (!_binding.clientVersion.empty() && info["version"] != _binding.clientVersion))) || !info["directory"].isString() || !info["time"]["created"].isIntegral() || info["time"]["created"].asInt64()>Now() || (info["time"]["created"].asInt64() < _attachedAtMs && event["native_event"]["type"]!="session.bound") ||
                    (event["native_event"]["type"]=="session.bound"&&(_binding.nativeSessionId.empty()||info["id"]!=_binding.nativeSessionId||!info["version"].isString()||info["version"].asString().empty()||info["version"].asString().size()>128)) ||
                    std::filesystem::path{winrt::to_hstring(info["directory"].asString()).c_str()}.lexically_normal() != std::filesystem::path{_cwd}.lexically_normal() ||
                    (!_binding.nativeSessionId.empty() && info["id"] != _binding.nativeSessionId)) return fail("NativeBindingMismatch");
                _binding.nativeSessionId = info["id"].asString();
                if (_nativeSession) _nativeSession(_binding.nativeSessionId);
                response["source_opened"] = true;
                // 精确元数据只读开场不生成消息票；每轮查询反映当前 Memory 开关。
                if(event["native_event"]["type"]=="session.bound"&&event["request"]=="opening")response["opening"]=Opening(_binding.nativeSessionId);
                _sourceOpened=true;Status("SourceBound");
                return response;
            }
            if(openCode && (event["native_event"]["type"]=="session.updated" || event["native_event"]["type"]=="session.status"))
            {
                if(!_metadata || !_rootProcess || !SourceAlive() || !_sourceOpened || _binding.nativeSessionId.empty())return fail("MissingSourceOpening");
                const auto& props=event["native_event"]["properties"];
                DockSourceMetadata metadata{DockSourceMetadata::Kind::Title,_binding.nativeSessionId,{}};
                if(event["native_event"]["type"]=="session.updated"){
                    const auto& info=props["info"];
                    if((info.isMember("parentID") && !info["parentID"].isNull()) || info["id"]!=_binding.nativeSessionId || !info["version"].isString() || info["version"].asString().empty() || info["version"].asString().size()>128 || !info["directory"].isString() || !info["title"].isString() ||
                       std::filesystem::path{winrt::to_hstring(info["directory"].asString()).c_str()}.lexically_normal()!=std::filesystem::path{_cwd}.lexically_normal())return fail("NativeBindingMismatch");
                    metadata.title=info["title"].asString();
                }else{
                    if(props["sessionID"]!=_binding.nativeSessionId || (props["status"]["type"]!="busy" && props["status"]["type"]!="idle"))return fail("NativeBindingMismatch");
                    metadata.kind=props["status"]["type"]=="busy"?DockSourceMetadata::Kind::Busy:DockSourceMetadata::Kind::Idle;
                }
                _metadata(metadata);response["source_opened"]=true;return response;
            }
            if (_binding.nativeSessionId.empty()) return fail("MissingSourceOpening");
            if(!_sourceOpened||!ticket||!_snapshots)return fail("MissingSourceTicket");
            auto binding=_binding;binding.eventId=frame["event_id"].asString();
            std::vector<CapturedEvent> captured;
            if(dsh)captured=ParseDshCapturedSource(event,binding,pid,Now());
            else if(openCode){
                if(_snapshotRevisions.size()>=4096&&!_snapshotRevisions.contains(binding.eventId))return fail("CaptureCapacity");
                auto [it,inserted]=_snapshotRevisions.emplace(binding.eventId,_nextRevision+1);if(inserted)++_nextRevision;
                binding.revision=it->second;binding.occurredAtMs=Now();
                Json::StreamWriterBuilder writer;writer["indentation"]="";
                auto parsed=DockAdapterRegistry{}.Get(_kind).ParseEvent(Json::writeString(writer,event),binding);
                if(parsed){CapturedEvent item;item.historyEvent=*parsed;item.sourceProtocol="agent-dock-opencode-plugin-v1";item.nativeEventName=event["native_event"]["type"].asString();item.nativeMessageId=(*parsed)["message_id"].asString();item.nativeEventId=event["native_event"]["id"].isString()?event["native_event"]["id"].asString():"";item.nativeSessionId=_binding.nativeSessionId;item.sourceEventId=binding.eventId;item.peerPid=pid;item.capturedAtMs=Now();item.sourceEvidence["bound_root_pid"]=Json::UInt{_rootPid};captured.push_back(std::move(item));}
            }
            if(captured.empty())return fail("UnknownNativeSchema");
            auto result=_snapshots->Submit(std::move(ticket),captured);
            if(result["capture_error"]=="CaptureCapacity")Status("CaptureCapacity");
            else if(result["history_admission"]=="NotDelivered")Status("HistoryNotDelivered");
            else if(result["capture_outcome"]=="Accepted")Status(result["memory_admission"]=="NotDelivered"?"MemoryNotDelivered":result["history"].empty()?"CaptureExcluded":"HistorySavedQuotedUnknown");
            else if(result["capture_outcome"]=="Retry")Status(result["memory_admission"]=="UnknownReceipt"?"MemoryUnknownReceipt":"CapturePending");
            else if(result["capture_outcome"]=="Revoked")Status("CaptureRevoked");
            else Status("CaptureRejected");
            return result;
        }
    };
}

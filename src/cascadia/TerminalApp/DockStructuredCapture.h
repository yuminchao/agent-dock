#pragma once
#include "DockAdapters/DockAdapterRegistry.h"
#include "DockHistoryRuntime.h"
#include "DockNativeTranscript.h"
#include "DockTranscriptSinks.h"
#include <chrono>
#include <map>
namespace agent_dock
{
    class DockStructuredCapture : public std::enable_shared_from_this<DockStructuredCapture>
    {
        EventBindings _binding;
        AgentKind _kind;
        std::wstring _cwd;
        std::function<void(const CapturedEvent&)> _memory;
        std::function<void(const std::string&)> _nativeSession;
        std::function<Json::Value()> _opening;
        std::function<void(const std::string&)> _status;
        std::string _lastStatus;
        std::filesystem::path _checkpoint;
        std::unique_ptr<DockTranscriptSinks> _transcript;
        std::shared_ptr<DockMemoryHost> _memoryHost;
        std::shared_ptr<MemoryChannel> _memoryChannel;
        std::function<HistoryHostResult(const std::string&,Json::Value)> _history;
        std::mutex _sourceGate;
        std::atomic<bool> _stopped{};
        std::filesystem::path _boundTranscript;
        DWORD _rootPid{};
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
        // 固定本应用会话身份；nativeSessionId 必须来自明确启动参数，不能由第一条 hook 任意绑定。
        // Args: binding: 固定身份；kind: 客户端；cwd: 项目；memory: 独立可信提炼回调。
        // Returns: 接收器。 Raises: 内存分配失败。
        DockStructuredCapture(EventBindings binding, AgentKind kind, std::wstring cwd,
                              std::function<void(const CapturedEvent&)> memory = {},
                              std::function<void(const std::string&)> nativeSession = {}, int64_t attachedAtMs = 0, std::function<Json::Value()> opening = {}, std::function<void(const std::string&)> status = {}, std::filesystem::path checkpoint = {}, std::function<HistoryHostResult(const std::string&,Json::Value)> history = {}) :
            _binding(std::move(binding)), _kind(kind), _cwd(std::move(cwd)), _memory(std::move(memory)), _nativeSession(std::move(nativeSession)), _opening(std::move(opening)), _status(std::move(status)), _checkpoint(std::move(checkpoint)), _history(std::move(history)), _attachedAtMs(attachedAtMs ? attachedAtMs : Now()) {}
        // 接入可信 Organizer 实例；后续原票据与只读 receipt 不改变项目范围。
        // Args: host/channel: 宿主实际绑定。Returns: 无。Raises: 无。
        void UseMemory(std::shared_ptr<DockMemoryHost> host,std::shared_ptr<MemoryChannel> channel){_memoryHost=std::move(host);_memoryChannel=std::move(channel);if(_transcript)_transcript->UseMemory(_memoryHost,_memoryChannel);}
        // 绑定可信根 PID 仅用作来源证据，不接受 JSON 自报值。
        // Args: pid: 真实 ConPTY 根句柄报告的 PID。Returns: 无。Raises: 无。
        void UseRoot(DWORD pid){_rootPid=pid;if(_transcript)_transcript->UseRoot(pid);}
        // 明确关闭只撤销后续读取，不等待后台服务或持有 UI 门。
        // Args: 无。Returns: 无。Raises: 无。
        void Stop() noexcept
        {
            if(_stopped.exchange(true))return;
            if(auto self=weak_from_this().lock())try{std::thread([self]{
                const auto deadline=GetTickCount64()+15000;
                do{try{if(self->FlushPending())break;}catch(...){}if(GetTickCount64()<deadline)Sleep(25);}while(GetTickCount64()<deadline);
            }).detach();}catch(...){}
        }
        // 测试与后台关闭路径共用原批次排空，不创建新的来源授权。
        // Args: 无。Returns: 是否完成。Raises: 服务或分配错误。
        bool FlushPending(){std::lock_guard lock{_sourceGate};return !_transcript||_transcript->FlushPending();}
        // 根仍存活时重试原批次并刷新已绑定的单文件，不接收新的来源路径。
        // Args: 无。Returns: 无。Raises: 错误经固定状态报告。
        void Poll()
        {
            if(_stopped)return;std::unique_lock lock{_sourceGate,std::try_to_lock};
            if(!lock.owns_lock()||_stopped||!_transcript||_boundTranscript.empty())return;
            _transcript->Pump(_boundTranscript,0);
        }
        // 只解析版本固定的官方 hook；同文不同 event_id 是独立提交，不按正文散列去重。
        // Args: frame: 已验证根后代传输；pid: 内核对端；Returns: 收据和明确拒绝原因。 Raises: 服务错误。
        Json::Value Receive(const Json::Value& frame, DWORD pid)
        {
            std::lock_guard lock{_sourceGate};
            Json::Value response;
            const auto fail = [&](const char* reason) { response["capture_error"] = reason; Status(reason); return response; };
            if(_stopped)return fail("CaptureClosed");
            const bool claude = _kind == AgentKind::ClaudeCode;
            const bool openCode = _kind == AgentKind::OpenCode;
            const bool dsh = _kind == AgentKind::Dsh;
            if ((!claude && !openCode && !dsh) || !frame.isObject() || frame.size() != 3 ||
                frame["protocol"] != (claude ? "agent-dock-claude-hook-v2" : openCode ? "agent-dock-opencode-plugin-v1" : "agent-dock-dsh-plugin-v1") ||
                !frame["event_id"].isString() || (frame["event_id"].asString().empty() || frame["event_id"].asString().size() > 512) || !frame["event"].isObject()) return fail("UnknownSchema");
            const auto& event = frame["event"];
            if (claude && (event["session_id"] != _binding.nativeSessionId || !event["cwd"].isString() ||
                std::filesystem::path{winrt::to_hstring(event["cwd"].asString()).c_str()}.lexically_normal() != std::filesystem::path{_cwd}.lexically_normal())) return fail("NativeBindingMismatch");
            if (claude && event["hook_event_name"] == "SessionStart")
            {
                bool sourceReady{};
                if(event["transcript_path"].isString())
                {
                    try
                    {
                        if(!_transcript){_transcript=std::make_unique<DockTranscriptSinks>(_binding,_kind,_cwd,_checkpoint,_history,[this](const std::string& status){Status(status);},_memory,[this]{return !_stopped.load();});_transcript->UseMemory(_memoryHost,_memoryChannel);_transcript->UseRoot(_rootPid);}
                        _transcript->Attach(std::filesystem::path{winrt::to_hstring(event["transcript_path"].asString()).c_str()});
                        _boundTranscript=std::filesystem::path{winrt::to_hstring(event["transcript_path"].asString()).c_str()};
                        sourceReady=true;
                    }
                    catch(...) {response["capture_error"]="TranscriptUnavailable";}
                }
                if (!_opening) return fail("OpeningUnavailable");
                response["opening"] = _opening();
                Status(sourceReady || !event.isMember("transcript_path") ? (response["opening"].isObject() ? "OpeningAvailable" : "OpeningDisabledOrUnavailable") : "TranscriptUnavailable");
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
                        session["createdAt"].asInt64()<_attachedAtMs||!event["cwd"].isString()||
                        std::filesystem::path{winrt::to_hstring(event["cwd"].asString()).c_str()}.lexically_normal()!=std::filesystem::path{_cwd}.lexically_normal()||
                        (!_binding.nativeSessionId.empty()&&session["id"]!=_binding.nativeSessionId))return fail("NativeBindingMismatch");
                    _binding.nativeSessionId=session["id"].asString();if(_nativeSession)_nativeSession(_binding.nativeSessionId);
                    response["source_opened"]=true;response["opening"]=_opening?_opening():Json::Value{};Status("PendingIntegration");return response;
                }
                if(event["session"]["id"]!=_binding.nativeSessionId)return fail("NativeBindingMismatch");
                if(event["native_event"]["type"]=="assistant/chunk"||event["native_event"]["type"]=="tool/call")
                {response["awaiting_native_message"]=true;return response;}
            }
            if (openCode && event["source_version"] != "1.17.11") return fail("UnknownSourceVersion");
            if (openCode && event["native_event"]["type"] == "session.created")
            {
                const auto& info = event["native_event"]["properties"]["info"];
                if (!info["id"].isString() || !info["id"].asString().starts_with("ses_") || info["id"].asString().size() > 128 ||
                    !info["directory"].isString() || !info["time"]["created"].isIntegral() || info["time"]["created"].asInt64() < _attachedAtMs ||
                    std::filesystem::path{winrt::to_hstring(info["directory"].asString()).c_str()}.lexically_normal() != std::filesystem::path{_cwd}.lexically_normal() ||
                    (!_binding.nativeSessionId.empty() && info["id"] != _binding.nativeSessionId)) return fail("NativeBindingMismatch");
                _binding.nativeSessionId = info["id"].asString();
                if (_nativeSession) _nativeSession(_binding.nativeSessionId);
                response["source_opened"] = true;
                Status("PendingIntegration");
                return response;
            }
            if (_binding.nativeSessionId.empty()) return fail("MissingSourceOpening");
            return fail("PendingIntegration");
        }
    };
}

#pragma once
#include "DockBotTurns.h"
#include "DockBotPumpBackoff.h"
#include <AgentDockLog.h>
#include "DockCapturedEvent.h"
#include "DockAdapters/DockAdapterRegistry.h"
#include "DockMemoryHost.h"
#include "DockHistoryRuntime.h"
#include "DockNativeTranscript.h"
#include <chrono>
#include <thread>
#include <exception>
class DockAgentBrokerTests;
namespace agent_dock
{
    // 两个独立 cursor 与原票据重试，History 的锁/失败不能阻断 Memory 的读取。
    class DockTranscriptSinks
    {
        friend class ::DockAgentBrokerTests;
        // 测试显式转移拥有生命周期的清理回调；普通借用回调不进入析构线程。
        std::function<HistoryHostResult(const std::string&,Json::Value)> _ownedCleanupForTest;
        struct Item { DockNativeTranscript::Record record; std::optional<CapturedEvent> event; bool observed{}; };
        struct HistoryPending { std::string ticket; std::vector<Item> items; size_t index{}; };
        struct MemoryPending { std::shared_ptr<MemoryTicket> ticket; Json::Value events; std::vector<Item> items; size_t index{}; bool done{},unknown{}; };
        EventBindings _binding;
        AgentKind _kind;
        std::wstring _cwd;
        BotTurns _botTurns;
        BotPumpBackoff _botBackoff;
        DockNativeTranscript _historyCursor, _memoryCursor;
        std::unique_ptr<HistoryPending> _historyPending;
        std::unique_ptr<MemoryPending> _memoryPending;
        std::shared_ptr<DockMemoryHost> _memoryHost;
        std::shared_ptr<MemoryChannel> _memoryChannel;
        std::shared_ptr<MemoryChannel> _receiptChannel;
        std::vector<std::string> _historyReleasePending;
        std::function<HistoryHostResult(const std::string&,Json::Value)> _exchange;
        std::function<void(const std::string&)> _status;
        std::function<void(const CapturedEvent&)> _observer;
        std::function<bool()> _active;
        DWORD _rootPid{};
        bool _historyReady{},_memoryReady{};
        bool _ownsMemoryChannel{};
        static int64_t Now() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
        bool Active() const {return !_active||_active();}
        HistoryHostResult Exchange(const std::string& method,Json::Value params) { return _exchange?_exchange(method,std::move(params)):history_ui::Exchange(method,std::move(params)); }
        static bool Retry(const HistoryHostResult& result)
        {
            const auto code=result.response["error"]["code"];
            return !result.ok()||code=="Busy"||code=="Timeout"||code=="Unavailable"||code=="Cancelled";
        }
        // 清理只复用原票，Busy 保留到后续尝试，明确 Stale 表示旧实例已无该资源。
        // Args: ticket: 原历史票据。Returns: 是否已终态清理。Raises: 分配错误。
        bool ReleaseHistory(const std::string& ticket)
        {
            Json::Value request;request["ticket"]=ticket;const auto result=Exchange("release_capture",request);
            return result.ok()&&(result.response["result"]["released"]==true||result.response["error"]["code"]=="Stale");
        }
        // 多维来源以无歧义元组编码，重试与只读收据使用同一原始字符串。
        // Args: event: 规范消息。Returns: 稳定来源身份。Raises: 分配错误。
        std::string SourceId(const CapturedEvent& event) const
        {
            Json::Value tuple{Json::arrayValue};tuple.append(event.sourceProtocol);
            for(const auto* key:{"workspace_id","client_id","session_id","pane_id","native_session_id","message_id","revision"})tuple.append(event.historyEvent[key]);
            Json::StreamWriterBuilder writer;writer["indentation"]="";return "agent-dock-source-v1:"+Json::writeString(writer,tuple);
        }
        // 未知写入结果只查询稳定来源的既有 admission，不产生新 capture 或重投。
        // Args: pending: 原批次。Returns: 全部已确定接纳/排除。Raises: 分配错误。
        bool ResolveMemory(MemoryPending& pending)
        {
            Json::Value events{Json::arrayValue};for(const auto& item:pending.events)events.append(item["event"]);
            if(events.empty())return true;
            if(!_receiptChannel){auto bound=_memoryHost->Bind(_binding.workspaceId,MemoryActor::Organizer);if(!bound.channel)return false;_receiptChannel=std::move(bound.channel);}
            const auto result=_memoryHost->SourceReceipts(_receiptChannel,events);
            if(!result.ok()||result.response.isMember("error"))
            {
                if(result.error!=HistoryHostError::Busy)_receiptChannel.reset();return false;
            }
            for(const auto& item:result.response["results"])if(item["status"]!="KnownAdmitted"&&item["status"]!="Excluded")return false;
            return true;
        }
        // 只规整经过固定文件身份验证的原生消息，不推断系统附件和未知 schema。
        // Args: records: 当前票据取得后读出的行；pid: 内核 PID。Returns: 原始边界和可选规范消息。Raises: 分配错误。
        std::vector<Item> Normalize(std::vector<DockNativeTranscript::Record> records,DWORD pid,DockNativeTranscript& cursor)
        {
            std::vector<Item> result;Json::StreamWriterBuilder writer;writer["indentation"]="";
            for(auto& record:records)
            {
                Item item{std::move(record),{},false};const auto& row=item.record.value;
                if(!item.record.valid){if(_status)_status("UnknownNativeSchema");result.push_back(std::move(item));continue;}
                if(_kind==AgentKind::Codex)
                {
                    if(row["type"]!="response_item"){result.push_back(std::move(item));continue;}
                    if(!row["timestamp"].isString()){if(_status)_status("UnknownNativeSchema");result.push_back(std::move(item));continue;}
                    const auto time=NativeSourceTime(row["timestamp"].asString());
                    if(!time||(!row["ordinal"].isUInt64()&&!row["payload"]["id"].isString())){if(_status)_status("UnknownNativeSchema");result.push_back(std::move(item));continue;}
                    auto binding=_binding;binding.eventId="codex-jsonl:"+binding.nativeSessionId+":"+std::to_string(item.record.begin);
                    binding.messageId=row["payload"]["id"].isString()?row["payload"]["id"].asString():"codex-ordinal:"+binding.nativeSessionId+":"+row["ordinal"].asString();
                    binding.revision=item.record.begin+1;binding.occurredAtMs=*time;
                    Json::Value wrapper;wrapper["source_version"]="0.157.1";wrapper["native_event"]=row;
                    const auto parsed=DockAdapterRegistry{}.Get(_kind).ParseEvent(Json::writeString(writer,wrapper),binding);
                    if(parsed){item.event=CapturedEvent{*parsed,"codex-transcript-v1",row["payload"]["type"].asString(),row["payload"]["id"].isString()?row["payload"]["id"].asString():"","",binding.nativeSessionId,binding.eventId,pid,Now(),cursor.Evidence(item.record)};
                        item.event->sourceEvidence["native_ordinal"]=row["ordinal"];item.event->sourceEvidence["bound_root_pid"]=static_cast<Json::UInt>(_rootPid);}
                    result.push_back(std::move(item));continue;
                }
                if(row["type"]!="user"&&row["type"]!="assistant"){result.push_back(std::move(item));continue;}
                if(!row["cwd"].isString()||std::filesystem::path{winrt::to_hstring(row["cwd"].asString()).c_str()}.lexically_normal()!=std::filesystem::path{_cwd}.lexically_normal())
                {if(_status)_status("NativeBindingMismatch");result.push_back(std::move(item));continue;}
                auto binding=_binding;binding.eventId="claude-jsonl:"+binding.nativeSessionId+":"+std::to_string(item.record.begin);
                binding.messageId=binding.eventId;binding.revision=item.record.begin+1;binding.occurredAtMs=Now();
                Json::Value wrapper;wrapper["source_version"]="2.1.283";wrapper["native_message"]=row;
                const auto parsed=DockAdapterRegistry{}.Get(_kind).ParseEvent(Json::writeString(writer,wrapper),binding);
                if(parsed){item.event=CapturedEvent{*parsed,"claude-transcript-v1",row["type"].asString(),row["uuid"].asString(),row["uuid"].asString(),binding.nativeSessionId,binding.eventId,pid,Now(),cursor.Evidence(item.record)};
                    item.event->sourceEvidence["bound_root_pid"]=static_cast<Json::UInt>(_rootPid);item.event->sourceEvidence["capture_method"]=pid?"official_hook":"host_poll";}
                else if(_status)_status("UnknownNativeSchema");
                result.push_back(std::move(item));
            }
            return result;
        }
        // 原 Memory 票据与冻结 JSON 一起保留到 Busy 结束；不经 History 路径取得新权限。
        // Args: path: 已绑定文件；pid: 内核 PID。Returns: Memory 收据。Raises: 来源/cursor 错误。
        Json::Value MemoryStep(const std::filesystem::path& path,DWORD pid)
        {
            if(!_memoryReady||!_memoryHost||!_memoryChannel)return Json::Value{};
            if(!_memoryPending)
            {
                if(!Active())return Json::Value{};
                if(!_memoryCursor.HasUnread())return Json::Value{};
                auto authorization=_memoryHost->Capture(_memoryChannel);
                if(!authorization.ticket)
                {
                    if(authorization.result.response["error"]["code"]=="Disabled")_memoryCursor.DiscardToEnd();
                    else if(authorization.result.error==HistoryHostError::Unauthorized&&Active())
                    {
                        // 只为尚未读取的新批次重建绑定；未知原批次仅走只读 receipt。
                        auto rebound=_memoryHost->Bind(_binding.workspaceId,MemoryActor::Organizer);
                        if(rebound.channel){_memoryChannel=std::move(rebound.channel);_ownsMemoryChannel=true;}
                    }
                    if(_status)_status("MemoryUnavailable");return authorization.result.response;
                }
                auto pending=std::make_unique<MemoryPending>();pending->ticket=authorization.ticket;
                if(!Active()){pending->events=Json::Value{Json::arrayValue};_memoryPending=std::move(pending);return Json::Value{};}
                try{pending->items=Normalize(_memoryCursor.Read(path),pid,_memoryCursor);}catch(...){pending->events=Json::Value{Json::arrayValue};_memoryPending=std::move(pending);throw;}
                pending->events=Json::Value{Json::arrayValue};
                for(const auto& item:pending->items)if(item.event)
                {
                    const auto& event=item.event->historyEvent;Json::Value entry;
                    entry["source_time_ms"]=event["occurred_at_ms"];entry["event"]["message_id"]=SourceId(*item.event);
                    entry["event"]["role"]=event["role"]=="user"?"User":event["role"]=="assistant"?"Assistant":"Tool";
                    entry["event"]["text"]=event["text"];entry["event"]["quoted_or_pasted"]=event["quoted_or_pasted"];entry["event"]["verified_personal_preference"]=false;
                    pending->events.append(entry);
                }
                _memoryPending=std::move(pending);
            }
            auto& pending=*_memoryPending;Json::Value response;
            if(!pending.done)
            {
                if(pending.unknown)
                {
                    if(!ResolveMemory(pending)){if(_status)_status("MemoryUnknownReceipt");return Json::Value{};}
                    pending.done=true;if(_status)_status("MemoryAdmissionResolved");
                }
                else
                {
                const auto result=pending.events.empty()?_memoryHost->ReleaseCapture(pending.ticket):_memoryHost->IngestVerifiedCaptured(pending.ticket,pending.events);
                bool busy=result.error==HistoryHostError::Busy||result.response["error"]["code"]=="Busy";
                if(result.response["results"].isArray())for(const auto& item:result.response["results"])busy=busy||item["error"]["code"]=="Busy";
                if(busy){if(_status)_status("MemoryUnavailable");return result.response;}
                if(!result.ok()||result.response["error"]["code"]=="Forbidden")
                {pending.unknown=true;if(_status)_status("MemoryUnknownReceipt");return result.response;}
                pending.done=true;response=result.response;
                }
            }
            while(pending.index<pending.items.size()){_memoryCursor.Commit(pending.items[pending.index].record);++pending.index;}
            _memoryPending.reset();return response;
        }
        // History 在读正文之前取得世代票据，暂时失败保留同批正文/票据和未提交 cursor。
        // Args: path: 已绑定文件；pid: 内核 PID。Returns: 实际逐条收据。Raises: 来源/cursor 错误。
        Json::Value HistoryStep(const std::filesystem::path& path,DWORD pid)
        {
            Json::Value response;response["receipts"]=Json::Value{Json::arrayValue};
            if(!_historyReady){response["capture_error"]="TranscriptUnavailable";return response;}
            if(!_historyPending)
            {
                if(!Active())return response;
                if(!_historyCursor.HasUnread())return response;
                Json::Value metadata;metadata["workspace_id"]=_binding.workspaceId;metadata["workspace_name"]=_binding.workspaceName.empty()?_binding.workspaceId:_binding.workspaceName;metadata["client_id"]=_binding.clientId;
                metadata["agent_kind"]=_kind==AgentKind::Codex?"codex":"claude-code";metadata["session_id"]=_binding.sessionId;metadata["session_name"]=_binding.sessionName.empty()?_binding.sessionId:_binding.sessionName;metadata["native_session_id"]=_binding.nativeSessionId;
                if(!_binding.clientVersion.empty())metadata["client_version"]=_binding.clientVersion;
                const auto registered=Exchange("ensure_registered",metadata);
                if(!registered.ok()||registered.response.isMember("error")){
                    const auto rpcErr = registered.response.isMember("error") && registered.response["error"].isMember("code") && registered.response["error"]["code"].isString() ? registered.response["error"]["code"].asString() : "none";
                    diagnostics::Log(diagnostics::Level::Warn, "source-adapter", "history-register-failed",
                        winrt::to_hstring("session=" + _binding.sessionId + " transport_ok=" + (registered.ok() ? "1" : "0") + " rpc_error=" + rpcErr));
                    if(_status)_status("HistoryRegisterFailed");response["capture_error"]="HistoryRegisterFailed";return response;
                }
                Json::Value binding;binding["workspace_id"]=_binding.workspaceId;binding["client_id"]=_binding.clientId;binding["session_id"]=_binding.sessionId;binding["pane_id"]=_binding.paneId;binding["native_session_id"]=_binding.nativeSessionId;
                const auto authorization=Exchange("capture_session",binding);
                if(authorization.response["error"]["code"]=="Disabled"){_historyCursor.DiscardToEnd();if(_status)_status("HistoryDisabledQuotedUnknown");return response;}
                if(!authorization.ok()||!authorization.response["result"]["ticket"].isString()){if(_status)_status("HistoryUnavailable");response["capture_error"]="HistoryUnavailable";return response;}
                auto pending=std::make_unique<HistoryPending>();pending->ticket=authorization.response["result"]["ticket"].asString();
                if(!Active()){if(!ReleaseHistory(pending->ticket))_historyReleasePending.push_back(pending->ticket);return response;}
                try{pending->items=Normalize(_historyCursor.Read(path),pid,_historyCursor);}catch(...){if(!ReleaseHistory(pending->ticket))_historyReleasePending.push_back(pending->ticket);throw;}
                _historyPending=std::move(pending);
            }
            auto& pending=*_historyPending;
            while(pending.index<pending.items.size())
            {
                auto& item=pending.items[pending.index];
                if(item.event)
                {
                    if(!item.observed){if(_observer)_observer(*item.event);item.observed=true;}
                    Json::Value request;request["ticket"]=pending.ticket;request["event"]=item.event->historyEvent;
                    const auto saved=Exchange("ingest_captured",request);Json::Value receipt;receipt["history"]=saved.response;
                    response["receipts"].append(receipt);
                    if(Retry(saved)){if(_status)_status("HistoryUnavailable");return response;}
                    if(saved.response.isMember("error")){if(_status)_status(saved.response["error"]["code"]=="Disabled"?"HistoryDisabledQuotedUnknown":"HistoryWriteFailed");}
                    else
                    {
                        const auto& value=saved.response["result"];
                        if((value["outcome"]!="Saved"&&value["outcome"]!="Duplicate")||!value["source_ref"]["message_row_id"].isInt64()||value["source_ref"]["message_row_id"].asInt64()<=0)
                        {if(_status)_status("HistoryUnavailable");return response;}
                        if(_status)_status("HistorySavedQuotedUnknown");
                    }
                }
                _historyCursor.Commit(item.record);++pending.index;
            }
            if(!ReleaseHistory(pending.ticket))_historyReleasePending.push_back(pending.ticket);_historyPending.reset();return response;
        }
    public:
        // 建立两个独立的确认 cursor；回调仅来自可信宿主，不接收模型授权字段。
        // Args: binding/kind/cwd: 固定来源；checkpoint: 自有元数据；callbacks: 服务与状态。Returns: 接收器。Raises: 分配错误。
        DockTranscriptSinks(EventBindings binding,AgentKind kind,std::wstring cwd,const std::filesystem::path& checkpoint,
            std::function<HistoryHostResult(const std::string&,Json::Value)> exchange,std::function<void(const std::string&)> status,std::function<void(const CapturedEvent&)> observer,std::function<bool()> active={}):
            _binding(std::move(binding)),_kind(kind),_cwd(std::move(cwd)),_historyCursor(checkpoint),
            _memoryCursor(std::filesystem::path{(IsBotLikeWorkspace(_binding.workspaceId) ?
                DockNativeTranscript::BotCheckpoint(checkpoint, _binding.nativeSessionId) : checkpoint).wstring()+L".memory.json"}),
            _exchange(std::move(exchange)),_status(std::move(status)),_observer(std::move(observer)),_active(std::move(active)) {}
        // 析构不阻塞 UI；生产全局服务后台释放原票，测试自定义回调不越过其栈生命周期。
        // Args: 无。Returns: 无。Raises: 无。
        ~DockTranscriptSinks()
        {
            std::vector<std::string> historyTickets=std::move(_historyReleasePending);
            if(_historyPending)historyTickets.push_back(_historyPending->ticket);
            auto host=_memoryHost;auto pending=_memoryPending?_memoryPending->ticket:std::shared_ptr<MemoryTicket>{};
            auto channel=_ownsMemoryChannel?_memoryChannel:std::shared_ptr<MemoryChannel>{};auto receiptChannel=_receiptChannel;
            const bool globalHistory=!_exchange||static_cast<bool>(_ownedCleanupForTest);
            if((!globalHistory||historyTickets.empty())&&!pending&&!channel&&!receiptChannel)return;
            try{std::thread([historyTickets=std::move(historyTickets),globalHistory,cleanup=std::move(_ownedCleanupForTest),host=std::move(host),pending=std::move(pending),channel=std::move(channel),receiptChannel=std::move(receiptChannel)]()mutable{
                const auto fastRetryUntil=GetTickCount64()+15000;
                do{
                    if(globalHistory)for(auto it=historyTickets.begin();it!=historyTickets.end();){
                        bool released{};
                        try{
                            Json::Value params;params["ticket"]=*it;const auto result=cleanup?cleanup("release_capture",params):history_ui::Exchange("release_capture",params);
                            released=result.ok()&&(result.response["result"]["released"]==true||result.response["error"]["code"]=="Stale");
                        }catch(...){}
                        if(released)it=historyTickets.erase(it);else ++it;
                    }
                    // 每个原资源独立清理；单次异常不得结束其他票据的重试。
                    if(host&&pending)try{const auto result=host->ReleaseCapture(pending);if(result.error!=HistoryHostError::Busy)pending.reset();}catch(...){}
                    if(host&&channel)try{const auto result=host->Release(channel);if(result.error!=HistoryHostError::Busy)channel.reset();}catch(...){}
                    if(host&&receiptChannel)try{const auto result=host->Release(receiptChannel);if(result.error!=HistoryHostError::Busy)receiptChannel.reset();}catch(...){}
                    if((!globalHistory||historyTickets.empty())&&!pending&&!channel&&!receiptChannel)break;
                    // 期限仅降低频率，不丢弃仍 Busy 或结果未知的原 token。
                    Sleep(GetTickCount64()<fastRetryUntil?25:1000);
                }while(true);
            }).detach();}catch(...){}
        }
        // 绑定实际 Organizer 能力，不从事件 JSON 构造能力。
        // Args: host/channel: 可信绑定。Returns: 无。Raises: 无。
        void UseMemory(std::shared_ptr<DockMemoryHost> host,std::shared_ptr<MemoryChannel> channel){_memoryHost=std::move(host);_memoryChannel=std::move(channel);_ownsMemoryChannel=false;}
        // 保存根句柄报告的 PID 作为证据，非认证秘密。
        // Args: pid: 可信根 PID。Returns: 无。Raises: 无。
        void UseRoot(DWORD pid){_rootPid=pid;}
        // 关闭后只排空原批次与原票，不读取文件或取得任何新 capture。
        // Args: 无。Returns: 是否全部终态。Raises: 服务或分配错误。
        bool FlushPending()
        {
            if(_memoryPending)MemoryStep({},0);
            if(_historyPending)HistoryStep({},0);
            for(auto it=_historyReleasePending.begin();it!=_historyReleasePending.end();){if(ReleaseHistory(*it))it=_historyReleasePending.erase(it);else ++it;}
            return !_memoryPending&&!_historyPending&&_historyReleasePending.empty();
        }
        // 两条线路分别建立本次接入 EOF，不扫描历史，也不重置既有同根接入 cursor。
        // Args: path: 官方明确路径。Returns: 无。Raises: 绑定/文件错误。
        void Attach(const std::filesystem::path& path,bool freshVerified=false,const std::string& expectedIdentity={})
        {
            std::exception_ptr failure;
            try
            {
                if (IsBotLikeWorkspace(_binding.workspaceId))
                {
                    _historyCursor.AttachBot(path, _binding.nativeSessionId, expectedIdentity);
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-sync", "bot-attach-ok",
                        std::wstring{ L"session=" } + winrt::to_hstring(_binding.sessionId).c_str() +
                        L" native_id=" + winrt::to_hstring(_binding.nativeSessionId).c_str());
                }
                else _historyCursor.Attach(path,_binding.nativeSessionId,freshVerified,expectedIdentity);
                _historyReady = true;
            }
            catch (const std::exception& e)
            {
                failure = std::current_exception();
                if (IsBotLikeWorkspace(_binding.workspaceId))
                {
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "bot-sync", "bot-attach-failed",
                        std::wstring{ L"session=" } + winrt::to_hstring(_binding.sessionId).c_str() +
                        L" reason=" + winrt::to_hstring(e.what()).c_str());
                }
                if (_status) _status("TranscriptUnavailable");
            }
            catch (...) { failure = std::current_exception(); if (_status) _status("TranscriptUnavailable"); }
            try{_memoryCursor.Attach(path,_binding.nativeSessionId,freshVerified,expectedIdentity);_memoryReady=true;}catch(...){failure=std::current_exception();if(_status)_status("MemoryUnavailable");}
            if(!_historyReady&&!_memoryReady&&failure)std::rethrow_exception(failure);
        }
        // Memory 与 History 使用各自原票据/cursor；任一失败均继续尝试另一条线路。
        // Args: path: 固定来源；pid: 内核 PID。Returns: 独立收据。Raises: 分配错误。
        Json::Value Pump(const std::filesystem::path& path,DWORD pid)
        {
            for(auto it=_historyReleasePending.begin();it!=_historyReleasePending.end();){if(ReleaseHistory(*it))it=_historyReleasePending.erase(it);else ++it;}
            Json::Value memory;
            try{memory=MemoryStep(path,pid);}catch(...){if(_status)_status("MemoryUnavailable");}
            Json::Value result;
            if (IsBotLikeWorkspace(_binding.workspaceId))
            {
                const auto nowMs = Now();
                if (_botBackoff.ShouldSkip(nowMs))
                {
                    return memory;
                }
                const auto emitBotStatus = [&](std::string_view code) {
                    if (_status && _botBackoff.ShouldEmitStatus(code))
                    {
                        _status(std::string{ code });
                    }
                };
                try
                {
                    if (!_historyReady || !Active()) throw std::runtime_error{"Bot source unavailable"};
                    if (_historyCursor.HasUnread())
                    {
                        const auto records = _historyCursor.Read(path);
                        bool emittedBusy = false;
                        for (const auto& record : records)
                        {
                            if (!Active()) throw std::runtime_error{"Bot source inactive"};
                            if (!record.valid)
                            {
                                // 已完整换行的损坏/超限/跳过半行记录安全推进偏移，防止永久卡死 BotStored 与 Review 投递。
                                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "bot-sync", "bot-record-skipped",
                                    std::wstring{ L"session=" } + winrt::to_hstring(_binding.sessionId).c_str() +
                                    L" offset=" + std::to_wstring(record.begin) + L".." + std::to_wstring(record.end) +
                                    L" bytes=" + std::to_wstring(record.byteLength) +
                                    L" reason=" + winrt::to_hstring(record.invalidReason.empty() ? "invalid_record" : record.invalidReason).c_str());
                                _historyCursor.Commit(record, _botTurns.Idle());
                                continue;
                            }
                            if (!emittedBusy)
                            {
                                emittedBusy = true;
                                emitBotStatus("BotBusy");
                            }
                            auto next = _botTurns;
                            Json::Value turn;
                            try
                            {
                                turn = next.Accept(record.value, record.begin, _binding.clientId, _binding.nativeSessionId);
                            }
                            catch (const std::exception& parseError)
                            {
                                // 单条原生记录解析失配时记录日志并安全推进 cursor，防止永久锁死 BotStored 与消息投递队列。
                                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "bot-sync", "bot-record-parse-skipped",
                                    std::wstring{ L"session=" } + winrt::to_hstring(_binding.sessionId).c_str() +
                                    L" offset=" + std::to_wstring(record.begin) + L".." + std::to_wstring(record.end) +
                                    L" reason=" + winrt::to_hstring(parseError.what()).c_str());
                                _historyCursor.Commit(record, _botTurns.Idle());
                                continue;
                            }
                            uint64_t sequence{};
                            if (!turn.isNull())
                            {
                                const auto receipt = Exchange("bot.record", turn);
                                const auto& through = receipt.response["result"]["through"];
                                if (!receipt.ok() || !through.isUInt64() || through.asUInt64() == 0)
                                {
                                    const std::string rpcCode = receipt.response.isObject() && receipt.response["error"].isObject() && receipt.response["error"]["code"].isString()
                                        ? receipt.response["error"]["code"].asString()
                                        : (receipt.ok() ? "invalid_through" : "transport_error");
                                    throw std::runtime_error{"bot.record failed: " + rpcCode};
                                }
                                sequence = through.asUInt64();
                            }
                            _historyCursor.Commit(record, next.Idle());
                            _botBackoff.RecordSuccess();
                            if (_botTurns.Idle() && !next.Idle())
                            {
                                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-sync", "bot-turn-started",
                                    std::wstring{ L"session=" } + winrt::to_hstring(_binding.sessionId).c_str());
                                emitBotStatus("BotStarted");
                            }
                            if (next.Aborted()) emitBotStatus("BotAborted:" + std::to_string(record.end));
                            if (sequence)
                            {
                                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-sync", "bot-turn-completed",
                                    std::wstring{ L"session=" } + winrt::to_hstring(_binding.sessionId).c_str() + L" sequence=" + std::to_wstring(sequence));
                                emitBotStatus("BotCompleted:" + std::to_string(sequence));
                            }
                            _botTurns = std::move(next);
                        }
                    }
                    _botBackoff.RecordSuccess();
                    if (_botTurns.Idle() && !_historyCursor.HasUnread()) emitBotStatus("BotStored");
                }
                catch (const std::exception& e)
                {
                    const auto delayMs = _botBackoff.RecordFailure(nowMs);
                    if (_botBackoff.ShouldEmitStatus("BotHistoryUnavailable"))
                    {
                        agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "bot-sync", "bot-pump-failed",
                            std::wstring{ L"session=" } + winrt::to_hstring(_binding.sessionId).c_str() +
                            L" reason=" + winrt::to_hstring(e.what()).c_str() +
                            L" failures=" + std::to_wstring(_botBackoff.ConsecutiveFailures()) +
                            L" next_retry_ms=" + std::to_wstring(delayMs));
                        if (_status) _status("BotHistoryUnavailable");
                    }
                }
                catch (...)
                {
                    const auto delayMs = _botBackoff.RecordFailure(nowMs);
                    if (_botBackoff.ShouldEmitStatus("BotHistoryUnavailable"))
                    {
                        agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "bot-sync", "bot-pump-failed",
                            std::wstring{ L"session=" } + winrt::to_hstring(_binding.sessionId).c_str() +
                            L" reason=unknown failures=" + std::to_wstring(_botBackoff.ConsecutiveFailures()) +
                            L" next_retry_ms=" + std::to_wstring(delayMs));
                        if (_status) _status("BotHistoryUnavailable");
                    }
                }
                return memory;
            }
            try{result=HistoryStep(path,pid);}catch(...){result["capture_error"]="TranscriptUnavailable";if(_status)_status("TranscriptUnavailable");}
            result["memory"]=std::move(memory);return result;
        }
    };
}

#pragma once
#include "DockCapturedEvent.h"
#include "DockAdapters/DockAdapter.h"
#include "DockMemoryHost.h"
#include "DockHistoryRuntime.h"
#include <map>
#include <mutex>
#include <thread>
#include <array>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
namespace agent_dock
{
    // 票据析构只归队；服务释放由工作线程推进，不阻塞 UI。
    struct SourceFrameCleanup
    {
        struct Resource { std::shared_ptr<MemoryTicket> memory; std::string history; };
        std::mutex gate;
        std::vector<Resource> resources;
        std::shared_ptr<DockMemoryHost> host;
        bool globalHistory{};
        std::shared_ptr<MemoryChannel> receiptChannel;
        // 最后一个读取者释放后仍排空原票，不读取新来源或取得新 capture。
        // Args: 无。Returns: 无。Raises: 无。
        ~SourceFrameCleanup()
        {
            if((resources.empty()&&!receiptChannel)||!globalHistory)return;
            try{std::thread([items=std::move(resources),memoryHost=std::move(host),channel=std::move(receiptChannel)]()mutable{
                const auto deadline=GetTickCount64()+15000;
                do{try{
                    for(auto it=items.begin();it!=items.end();){
                        if(it->memory&&memoryHost){const auto r=memoryHost->ReleaseCapture(it->memory);if(r.error==HistoryHostError::Unauthorized||(r.ok()&&r.response["error"]["code"]!="Busy"&&r.response["error"]["code"]!="Forbidden"))it->memory.reset();}
                        if(!it->history.empty()){Json::Value q;q["ticket"]=it->history;const auto r=history_ui::Exchange("release_capture",q);if(r.ok()&&(r.response["result"]["released"]==true||r.response["error"]["code"]=="Stale"))it->history.clear();}
                        if(!it->memory&&it->history.empty())it=items.erase(it);else ++it;
                    }
                    if(channel&&memoryHost){const auto r=memoryHost->Release(channel);if(r.error!=HistoryHostError::Busy)channel.reset();}
                    if(items.empty()&&!channel)break;
                    }catch(...){}
                    Sleep(GetTickCount64()<deadline?25:1000);
                }while(!items.empty()||channel);
            }).detach();}catch(...){}
        }
    };
    class SourceFrameTicket
    {
        friend class DockSnapshotAdmission;
        EventBindings binding;
        std::shared_ptr<SourceFrameCleanup> cleanup;
        std::shared_ptr<MemoryTicket> memory;
        std::string history;
        bool historyDisabled{},memoryDisabled{};
        HistoryHostError memoryCaptureError{HistoryHostError::None};
        DWORD peerPid{};
        std::string sourceIdentity;
    public:
        // 析构仅登记原票，不调用服务。Args: 无。Returns: 无。Raises: 无。
        ~SourceFrameTicket(){if(cleanup&&(memory||!history.empty()))try{std::lock_guard lock{cleanup->gate};cleanup->resources.push_back({std::move(memory),std::move(history)});}catch(...) {}}
    };
    // 固定 scope，逐 sink 独立推进原 batch，未知 Memory 结果仅查询 admission 收据。
    class DockSnapshotAdmission
    {
        struct Pending {std::shared_ptr<SourceFrameTicket> ticket;Json::Value memory;Json::Value historyReceipts{Json::arrayValue};std::vector<CapturedEvent> events;std::string fingerprint;size_t index{},rawBytes{};bool memoryDone{},historyDone{},unknown{},revoked{},excluded{},notDelivered{},historyNotDelivered{},historyDisabled{};};
        EventBindings _binding;AgentKind _kind;
        std::shared_ptr<DockMemoryHost> _memoryHost;std::shared_ptr<MemoryChannel> _channel,_receiptChannel;
        std::function<HistoryHostResult(const std::string&,Json::Value)> _history;
        std::shared_ptr<SourceFrameCleanup> _cleanup=std::make_shared<SourceFrameCleanup>();
        std::map<std::string,Pending> _pending;
        size_t _pendingBytes{};
        // 规范正文只保留强摘要；已完成身份不继续持有聊天正文。
        // Args: body: 规范 JSON。Returns: SHA-256 十六进制摘要。Raises: 系统哈希错误。
        static std::string Digest(const std::string& body)
        {
            std::array<UCHAR,32> digest{};
            if(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,reinterpret_cast<PUCHAR>(const_cast<char*>(body.data())),static_cast<ULONG>(body.size()),digest.data(),static_cast<ULONG>(digest.size()))<0)throw std::runtime_error{"SourceDigestUnavailable"};
            static constexpr char hex[]{"0123456789abcdef"};std::string result;result.reserve(64);
            for(const auto byte:digest){result.push_back(hex[byte>>4]);result.push_back(hex[byte&15]);}return result;
        }
        // 仅调用宿主固定的 History 服务。Args: method/params: 协议方法和参数。Returns: 服务结果。Raises: 分配错误。
        HistoryHostResult History(const std::string& method,Json::Value params){return _history?_history(method,std::move(params)):history_ui::Exchange(method,std::move(params));}
        // 判断可保留原票重试的 Busy。Args: r: 服务结果。Returns: 是否繁忙。Raises: 无。
        static bool Busy(const HistoryHostResult& r){return r.error==HistoryHostError::Busy||r.response["error"]["code"]=="Busy";}
        // 判断 History 未知结果。Args: r: 原提交结果。Returns: 是否必须保留原票。Raises: 无。
        static bool Retry(const HistoryHostResult& r){const auto c=r.response["error"]["code"];return !r.ok()||c=="Busy"||c=="Timeout"||c=="Unavailable"||c=="Cancelled";}
        // 与后端来源资格规则一致，只判定必然排除，不推断已接纳。
        // Args: events: 冻结的 Memory 批次。Returns: 是否全部不具备提炼资格。Raises: JSON 类型错误。
        static bool Excluded(const Json::Value& events){for(const auto& item:events){const auto& e=item["event"];if(e["role"]=="User"&&!e["quoted_or_pasted"].asBool()&&!e["message_id"].asString().empty())return false;}return true;}
        // 只读核对原来源，不取得新的写票。Args: pending: 原批次。Returns: 是否全部已知。Raises: 分配错误。
        bool Resolve(Pending& pending)
        {
            if(!_receiptChannel){auto bound=_memoryHost->Bind(_binding.workspaceId,MemoryActor::Organizer);if(!bound.channel)return false;_receiptChannel=bound.channel;_cleanup->receiptChannel=_receiptChannel;}
            Json::Value events{Json::arrayValue};for(const auto& entry:pending.memory)events.append(entry["event"]);
            const auto r=_memoryHost->SourceReceipts(_receiptChannel,events);
            if(!r.ok()||r.response.isMember("error")){if(!Busy(r))_receiptChannel.reset();return false;}
            if(!r.response["results"].isArray()||r.response["results"].size()!=events.size())return false;
            for(const auto& entry:r.response["results"])if(entry["status"]!="KnownAdmitted"&&entry["status"]!="Excluded")return false;
            return true;
        }
        // 独立推进两个 sink。Args: p: 原 batch。Returns: 无。Raises: 服务或分配错误。
        void Advance(Pending& p)
        {
            // Memory 不可用时仍推进 History；不为已经读到的正文取得新票。
            if(!p.memoryDone){
                if(p.unknown)p.memoryDone=Resolve(p);
                else if(p.ticket->memory){
                    const auto r=_memoryHost->IngestVerifiedCaptured(p.ticket->memory,p.memory);bool busy=Busy(r);
                    for(const auto& entry:r.response["results"])busy=busy||entry["error"]["code"]=="Busy";
                    if(!busy){
                        if(!r.ok()||r.response["error"]["code"]=="Forbidden"){
                            if(Excluded(p.memory)){p.excluded=true;p.memoryDone=true;}
                            else if(r.error==HistoryHostError::Unauthorized){p.notDelivered=true;p.memoryDone=true;}
                            else p.unknown=true;
                        }else p.memoryDone=true;
                    }
                }else p.memoryDone=p.ticket->memoryDisabled;
            }
            if(!p.historyDone){
                if(p.ticket->history.empty())p.historyDone=p.ticket->historyDisabled;
                else {
                    while(p.index<p.events.size()){
                        Json::Value request;request["ticket"]=p.ticket->history;request["event"]=p.events[p.index].historyEvent;
                        const auto r=History("ingest_captured",request);if(Retry(r))break;
                        if(r.response.isMember("error")){p.revoked=true;p.historyDone=true;break;}
                        const auto& value=r.response["result"];
                        if((value["outcome"]!="Saved"&&value["outcome"]!="Duplicate")||!value["source_ref"]["message_row_id"].isInt64()||value["source_ref"]["message_row_id"].asInt64()<=0)break;
                        p.historyReceipts.append(value);++p.index;
                    }
                    if(p.index==p.events.size())p.historyDone=true;
                }
            }
            // 每条线路完成后立即归队原票；Memory 未知只读核对，不占用 History 槽。
            if((p.memoryDone||p.unknown)&&p.ticket->memory){std::lock_guard lock{_cleanup->gate};_cleanup->resources.push_back({std::move(p.ticket->memory),{}});}
            if(p.historyDone&&!p.ticket->history.empty()){std::lock_guard lock{_cleanup->gate};_cleanup->resources.push_back({{},std::move(p.ticket->history)});p.ticket->history.clear();}
            if(p.memoryDone&&p.historyDone){p.ticket.reset();p.memory=Json::Value{};p.events.clear();_pendingBytes-=p.rawBytes;p.rawBytes=0;}
        }
    public:
        // Args: binding/kind: 宿主范围；host/channel/history: 可信服务。Returns: 实例。Raises: 分配错误。
        DockSnapshotAdmission(EventBindings binding,AgentKind kind,std::shared_ptr<DockMemoryHost> host,std::shared_ptr<MemoryChannel> channel,std::function<HistoryHostResult(const std::string&,Json::Value)> history={}):
            _binding(std::move(binding)),_kind(kind),_memoryHost(std::move(host)),_channel(std::move(channel)),_history(std::move(history)){_cleanup->host=_memoryHost;_cleanup->globalHistory=!_history;}
        // 元数据首次可信绑定后构造实例；不允许空 native scope 授权正文。
        // Args: peerPid: 内核报告的对端 PID，测试宿主可省略。Returns: 读取前冻结双票。Raises: 服务/分配错误。
        std::shared_ptr<SourceFrameTicket> BeginFrame(DWORD peerPid = 0)
        {
            auto t=std::make_shared<SourceFrameTicket>();t->binding=_binding;t->cleanup=_cleanup;t->peerPid=peerPid;
            if(_binding.nativeSessionId.empty())return t;
            t->memoryDisabled=!_memoryHost;
            if(_memoryHost&&_channel){auto c=_memoryHost->Capture(_channel);t->memory=c.ticket;t->memoryCaptureError=c.result.error;t->memoryDisabled=c.result.response["error"]["code"]=="Disabled";}
            Json::Value meta;meta["workspace_id"]=_binding.workspaceId;meta["workspace_name"]=_binding.workspaceName.empty()?_binding.workspaceId:_binding.workspaceName;meta["client_id"]=_binding.clientId;
            meta["session_id"]=_binding.sessionId;meta["session_name"]=_binding.sessionName.empty()?_binding.sessionId:_binding.sessionName;meta["native_session_id"]=_binding.nativeSessionId;meta["agent_kind"]=_kind==AgentKind::OpenCode?"opencode":"dsh";
            if(!_binding.clientVersion.empty())meta["client_version"]=_binding.clientVersion;
            const auto r=History("ensure_registered",meta);
            if(r.ok()&&!r.response.isMember("error")){
                meta.removeMember("workspace_name");meta.removeMember("session_name");meta.removeMember("agent_kind");meta.removeMember("client_version");meta["pane_id"]=_binding.paneId;
                const auto c=History("capture_session",meta);t->historyDisabled=c.response["error"]["code"]=="Disabled";
                if(c.response["result"]["ticket"].isString())t->history=c.response["result"]["ticket"].asString();
            }
            return t;
        }
        // Args: ticket: 原票；events: 固定规范正文。Returns: 明确接纳/重试/撤销。Raises: 分配错误。
        Json::Value Submit(std::shared_ptr<SourceFrameTicket> ticket,const std::vector<CapturedEvent>& events)
        {
            Json::Value response;response["capture_outcome"]="Rejected";
            if(!ticket||ticket->cleanup!=_cleanup||events.empty()||events.size()>256)return response;
            Json::Value body{Json::arrayValue};for(const auto& event:events){const auto& row=event.historyEvent;
                if(ticket->peerPid&&event.peerPid!=ticket->peerPid)return response;
                if(row["workspace_id"]!=ticket->binding.workspaceId||row["client_id"]!=ticket->binding.clientId||row["session_id"]!=ticket->binding.sessionId||row["pane_id"]!=ticket->binding.paneId||row["native_session_id"]!=ticket->binding.nativeSessionId)return response;body.append(row);}
            Json::StreamWriterBuilder w;w["indentation"]="";const auto serialized=Json::writeString(w,body);
            if(serialized.size()>16*1024*1024){response["capture_error"]="CaptureCapacity";return response;}
            const auto fingerprint=Digest(serialized);const auto key=events.front().sourceEventId;
            if(key.empty()||(!ticket->sourceIdentity.empty()&&ticket->sourceIdentity!=key))return response;
            ticket->sourceIdentity=key;auto found=_pending.find(key);
            if(found!=_pending.end()&&found->second.fingerprint!=fingerprint)return response;
            if(found==_pending.end()){
                if(_pending.size()>=4096||serialized.size()>16*1024*1024-_pendingBytes){response["capture_error"]="CaptureCapacity";return response;}
                Pending p;p.ticket=std::move(ticket);p.events=events;p.fingerprint=fingerprint;p.rawBytes=serialized.size();p.memory=Json::Value{Json::arrayValue};
                for(const auto& event:events){const auto& row=event.historyEvent;Json::Value entry,id{Json::arrayValue};id.append(event.sourceProtocol);for(const auto* f:{"workspace_id","client_id","session_id","pane_id","native_session_id","message_id","revision"})id.append(row[f]);
                    entry["source_time_ms"]=row["occurred_at_ms"];entry["event"]["message_id"]="agent-dock-source-v1:"+Json::writeString(w,id);entry["event"]["role"]=row["role"]=="user"?"User":row["role"]=="assistant"?"Assistant":"Tool";entry["event"]["text"]=row["text"];entry["event"]["quoted_or_pasted"]=row["quoted_or_pasted"];entry["event"]["verified_personal_preference"]=false;p.memory.append(entry);}
                if(!p.ticket->memory&&!p.ticket->memoryDisabled){p.excluded=Excluded(p.memory);p.notDelivered=!p.excluded;p.memoryDone=true;}
                p.historyDone=p.ticket->history.empty();p.historyDisabled=p.ticket->historyDisabled;p.historyNotDelivered=p.historyDone&&!p.historyDisabled;
                found=_pending.emplace(key,std::move(p)).first;
                _pendingBytes+=serialized.size();
            }
            auto& p=found->second;if(p.ticket)Advance(p);
            response["capture_outcome"]=p.memoryDone&&p.historyDone?(p.revoked?"Revoked":"Accepted"):"Retry";
            response["history"]=p.historyReceipts;response["memory_admission"]=p.notDelivered?"NotDelivered":p.excluded?"Excluded":p.unknown&&!p.memoryDone?"UnknownReceipt":p.memoryDone?"ResolvedOrExcluded":"Pending";
            response["history_admission"]=p.historyNotDelivered?"NotDelivered":p.historyDisabled?"Disabled":p.revoked?"Revoked":p.historyDone?"Saved":"Pending";
            FlushReleases();return response;
        }
        // Args: 无。Returns: 原票释放是否完成。Raises: 服务错误。
        bool FlushReleases()
        {
            std::lock_guard lock{_cleanup->gate};
            for(auto it=_cleanup->resources.begin();it!=_cleanup->resources.end();){
                if(it->memory){const auto r=_memoryHost->ReleaseCapture(it->memory);if(r.error==HistoryHostError::Unauthorized||(r.ok()&&r.response["error"]["code"]!="Busy"&&r.response["error"]["code"]!="Forbidden"))it->memory.reset();}
                if(!it->history.empty()){Json::Value q;q["ticket"]=it->history;const auto r=History("release_capture",q);if(r.ok()&&(r.response["result"]["released"]==true||r.response["error"]["code"]=="Stale"))it->history.clear();}
                if(!it->memory&&it->history.empty())it=_cleanup->resources.erase(it);else ++it;
            }return _cleanup->resources.empty();
        }
        // Args: 无。Returns: 两 sink 原批次及释放队列是否排空。Raises: 服务错误。
        bool FlushPending(){bool done=true;for(auto& [key,p]:_pending){if(p.ticket)Advance(p);done=done&&p.memoryDone&&p.historyDone;}return FlushReleases()&&done;}
        // 判断关闭后仍需保留的未知正文。Args: 无。Returns: 是否仍有未知 batch。Raises: 无。
        bool HasUnknown() const {for(const auto& [key,p]:_pending)if(p.unknown&&!p.memoryDone)return true;return false;}
    };
}

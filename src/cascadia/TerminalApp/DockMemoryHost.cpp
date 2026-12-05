#include "pch.h"
#include "DockMemoryHost.h"
#include <filesystem>
namespace agent_dock
{
    namespace
    {
        HistoryHostResult MemoryFailure(HistoryHostError code = HistoryHostError::Unauthorized)
        {
            return {code, {}, L"记忆服务请求失败"};
        }
        bool ManagementError(const Json::Value& value)
        {
            return value.size() == 2 && value.isMember("id") && value["id"].isNull() && value["error"].isObject() && value["error"].size() == 2 && value["error"]["code"].isString() && value["error"].isMember("details") && value["error"]["details"].isNull();
        }
        // 校验管理响应的唯一类型，拒绝意外相关 ID 或任意 JSON。
        // Args: value: 服务响应；field: 预期字段。 Returns: 是否符合协议。 Raises: 无。
        bool ManagementResponse(const Json::Value& value, const char* field)
        {
            if (ManagementError(value)) return true;
            return value.size() == 1 && (std::string_view{field} == "released" ? value[field] == true : value[field].isString() && !value[field].asString().empty());
        }
        HistoryHostResult Sanitize(HistoryHostResult result)
        {
            result.message = result.ok() ? L"" : L"记忆服务请求失败";
            return result;
        }
    }
    DockMemoryHost::~DockMemoryHost() { Stop(); }
    HistoryHostResult DockMemoryHost::Start(const std::wstring& applicationDirectory, const std::wstring& memoryRoot)
    {
        std::unique_lock lock{_requests, std::try_to_lock};
        if (!lock.owns_lock()) return MemoryFailure(HistoryHostError::Busy);
        auto session = std::make_shared<MemoryChannel::Session>();
        std::shared_ptr<MemoryChannel::Session> empty;
        if (!_session.compare_exchange_strong(empty, session)) return MemoryFailure(HistoryHostError::Busy);
        auto result = Sanitize(_transport.Start((std::filesystem::path(applicationDirectory) / L"memory-service.exe").wstring(), memoryRoot));
        if (!result.ok() || !session->active)
        {
            session->active = false;
            _session.compare_exchange_strong(session, {});
            _transport.Stop();
            return result.ok() ? MemoryFailure(HistoryHostError::Unavailable) : result;
        }
        return result;
    }
    void DockMemoryHost::Stop() noexcept
    {
        auto session = _session.exchange({});
        if (session) session->active = false;
        _transport.Stop();
    }
    bool DockMemoryHost::Valid(const std::shared_ptr<MemoryChannel>& channel) const noexcept
    {
        auto session = _session.load();
        return channel && channel->_active && session && session->active && channel->_session == session;
    }
    MemoryBindResult DockMemoryHost::Bind(const std::string& workspace, MemoryActor actor)
    {
        std::unique_lock lock{_requests, std::try_to_lock};
        if (!lock.owns_lock()) return {MemoryFailure(HistoryHostError::Busy), {}};
        auto session = _session.load();
        if (!session || !session->active) return {MemoryFailure(HistoryHostError::Unavailable), {}};
        const char* wireActor = nullptr;
        switch (actor) { case MemoryActor::User: wireActor = "User"; break; case MemoryActor::Agent: wireActor = "Agent"; break; case MemoryActor::Organizer: wireActor = "Organizer"; break; default: return {MemoryFailure(), {}}; }
        Json::Value envelope;
        envelope["method"] = "host.bind";
        envelope["connection_id"] = "native-" + std::to_string(++_next);
        envelope["workspace_id"] = workspace;
        envelope["actor"] = wireActor;
        auto result = Sanitize(_transport.ExchangeValidated(envelope, 10000, [](const Json::Value& v) { return ManagementResponse(v, "channel"); }));
        std::shared_ptr<MemoryChannel> channel;
        if (result.ok() && result.response.isMember("channel") && session->active) channel.reset(new MemoryChannel(session, result.response["channel"].asString(), workspace, actor));
        return {std::move(result), std::move(channel)};
    }
    HistoryHostResult DockMemoryHost::Call(const std::shared_ptr<MemoryChannel>& channel, const Json::Value& request, unsigned timeoutMs)
    {
        std::unique_lock lock{_requests, std::try_to_lock};
        if (!lock.owns_lock()) return MemoryFailure(HistoryHostError::Busy);
        return Dispatch(channel, {}, request, timeoutMs);
    }
    MemoryCaptureResult DockMemoryHost::Capture(const std::shared_ptr<MemoryChannel>& channel)
    {
        std::unique_lock lock{_requests, std::try_to_lock};
        if (!lock.owns_lock()) return {MemoryFailure(HistoryHostError::Busy), {}};
        if (!Valid(channel) || channel->_actor != MemoryActor::Organizer) return {MemoryFailure(), {}};
        Json::Value envelope;
        envelope["method"] = "host.capture";
        envelope["channel"] = channel->_wire;
        auto result = Sanitize(_transport.ExchangeValidated(envelope, 10000, [](const Json::Value& v) { return ManagementResponse(v, "ticket"); }));
        std::shared_ptr<MemoryTicket> ticket;
        if (result.ok() && result.response.isMember("ticket") && Valid(channel)) ticket.reset(new MemoryTicket(channel, result.response["ticket"].asString()));
        return {std::move(result), std::move(ticket)};
    }
    HistoryHostResult DockMemoryHost::IngestVerifiedCaptured(const std::shared_ptr<MemoryTicket>& ticket, const Json::Value& events)
    {
        std::unique_lock lock{_requests,std::try_to_lock};
        if(!lock.owns_lock())return MemoryFailure(HistoryHostError::Busy);
        if(!ticket||!ticket->_active||!Valid(ticket->_channel)||ticket->_channel->_actor!=MemoryActor::Organizer)return MemoryFailure();
        if(!events.isArray()||events.empty()||events.size()>256)return MemoryFailure(HistoryHostError::InvalidFrame);
        Json::Value envelope;envelope["method"]="host.ingest_verified_batch_captured";envelope["channel"]=ticket->_channel->_wire;
        envelope["ticket"]=ticket->_wire;envelope["events"]=events;
        auto intercepted=_capturedFaultForTest?_capturedFaultForTest(envelope):std::optional<HistoryHostResult>{};
        auto result=intercepted?std::move(*intercepted):Sanitize(_transport.ExchangeValidated(envelope,1500,[&](const Json::Value& value){
            if(ManagementError(value))return true;
            if(!value.isObject()||value.size()!=1||!value["results"].isArray()||value["results"].size()!=events.size())return false;
            for(const auto& item:value["results"])
            {
                const bool error=item.isObject()&&item.size()==1&&item["error"].isObject()&&item["error"].size()==2&&item["error"]["code"].isString()&&item["error"]["details"].isNull();
                const bool agentManaged=item.isObject()&&item.size()==2&&item["accepted"]==false&&item["reason"]=="agent_managed";
                if(!error&&!agentManaged&&(!item.isObject()||item.size()!=1||!item["accepted"].isBool()))return false;
            }
            return true;
        }));
        bool busy=result.error==HistoryHostError::Busy||result.response["error"]["code"]=="Busy";
        if(result.response["results"].isArray())for(const auto& item:result.response["results"])busy=busy||item["error"]["code"]=="Busy";
        const bool uncertain=!result.ok()||result.response["error"]["code"]=="Forbidden";
        if(!busy&&!uncertain)ticket->_active=false;
        return result;
    }
    HistoryHostResult DockMemoryHost::ReleaseCapture(const std::shared_ptr<MemoryTicket>& ticket)
    {
        std::unique_lock lock{_requests,std::try_to_lock};if(!lock.owns_lock())return MemoryFailure(HistoryHostError::Busy);
        if(!ticket||!ticket->_active||!Valid(ticket->_channel)||ticket->_channel->_actor!=MemoryActor::Organizer)return MemoryFailure();
        Json::Value envelope;envelope["method"]="host.release_capture";envelope["channel"]=ticket->_channel->_wire;envelope["ticket"]=ticket->_wire;
        auto result=Sanitize(_transport.ExchangeValidated(envelope,1500,[](const Json::Value& value){return ManagementResponse(value,"released");}));
        if(result.ok()&&result.response["error"]["code"]!="Busy"&&result.response["error"]["code"]!="Forbidden")ticket->_active=false;
        return result;
    }
    HistoryHostResult DockMemoryHost::SourceReceipts(const std::shared_ptr<MemoryChannel>& channel,const Json::Value& events)
    {
        std::unique_lock lock{_requests,std::try_to_lock};if(!lock.owns_lock())return MemoryFailure(HistoryHostError::Busy);
        if(!Valid(channel)||channel->_actor!=MemoryActor::Organizer)return MemoryFailure();
        if(!events.isArray()||events.empty()||events.size()>256)return MemoryFailure(HistoryHostError::InvalidFrame);
        if(_receiptReadForTest)_receiptReadForTest();
        Json::Value envelope;envelope["method"]="host.source_receipts";envelope["channel"]=channel->_wire;envelope["events"]=events;
        return Sanitize(_transport.ExchangeValidated(envelope,1500,[&](const Json::Value& value){
            if(ManagementError(value))return true;
            if(!value.isObject()||value.size()!=1||!value["results"].isArray()||value["results"].size()!=events.size())return false;
            for(Json::ArrayIndex i=0;i<events.size();++i)
            {
                const auto& item=value["results"][i];if(!item.isObject()||item.size()!=2||item["message_id"]!=events[i]["message_id"]||
                    (item["status"]!="KnownAdmitted"&&item["status"]!="Excluded"&&item["status"]!="Unknown"))return false;
            }
            return true;
        }));
    }
    HistoryHostResult DockMemoryHost::CallCaptured(const std::shared_ptr<MemoryTicket>& ticket, const Json::Value& request, unsigned timeoutMs)
    {
        std::unique_lock lock{_requests, std::try_to_lock};
        if (!lock.owns_lock()) return MemoryFailure(HistoryHostError::Busy);
        if (!ticket || !ticket->_active || !Valid(ticket->_channel)) return MemoryFailure();
        return Dispatch(ticket->_channel, ticket, request, timeoutMs);
    }
    // 在持锁状态构造唯一管理信封并检查内层相关 ID，保留服务业务错误详情。
    // Args: channel/ticket: 已验证能力；request: 内层 RPC；timeoutMs: 总期限。
    // Returns: 原始内层响应或固定错误。 Raises: 内存分配失败。
    HistoryHostResult DockMemoryHost::Dispatch(const std::shared_ptr<MemoryChannel>& channel, const std::shared_ptr<MemoryTicket>& ticket, const Json::Value& request, unsigned timeoutMs)
    {
        if (!Valid(channel)) return MemoryFailure();
        if (!request.isObject()) return MemoryFailure(HistoryHostError::InvalidFrame);
        const auto& id = request["id"];
        if (!request.isObject() || !(id.isString() || id.isIntegral()) || !timeoutMs || timeoutMs > 10000) return MemoryFailure(HistoryHostError::InvalidFrame);
        Json::Value envelope;
        envelope["method"] = ticket ? "host.dispatch_captured" : "host.dispatch";
        envelope["channel"] = channel->_wire;
        envelope["request"] = request;
        if (ticket) { envelope["ticket"] = ticket->_wire; ticket->_active = false; }
        return Sanitize(_transport.ExchangeValidated(envelope, timeoutMs, [&](const Json::Value& v) {
            return (ManagementError(v) && v["error"]["code"] == "InvalidRequest") ||
                   (v.size() == 2 && v.isMember("id") && v["id"] == id && (v.isMember("result") != v.isMember("error")));
        }));
    }
    HistoryHostResult DockMemoryHost::Release(const std::shared_ptr<MemoryChannel>& channel)
    {
        std::unique_lock lock{_requests, std::try_to_lock};
        if (!lock.owns_lock()) return MemoryFailure(HistoryHostError::Busy);
        if (!Valid(channel)) return MemoryFailure();
        channel->_active = false;
        Json::Value envelope;
        envelope["method"] = "host.release";
        envelope["channel"] = channel->_wire;
        return Sanitize(_transport.ExchangeValidated(envelope, 10000, [](const Json::Value& v) { return ManagementResponse(v, "released"); }));
    }
    HistoryHostResult DockMemoryHost::GetModelSettings(const std::shared_ptr<MemoryChannel>& channel)
    {
        Json::Value envelope; envelope["method"] = "host.model.settings.get";
        return ModelManagement(channel, std::move(envelope), false);
    }
    HistoryHostResult DockMemoryHost::ConfigureModel(const std::shared_ptr<MemoryChannel>& channel, const std::string& endpoint, const std::string& model, const std::string& key, bool explicitAck)
    {
        Json::Value envelope; envelope["method"] = "host.model.settings.configure";
        envelope["endpoint"] = endpoint; envelope["model"] = model;
        envelope["key"] = key.empty() ? Json::Value{} : Json::Value{key}; envelope["explicit_ack"] = explicitAck;
        return ModelManagement(channel, std::move(envelope), false);
    }
    HistoryHostResult DockMemoryHost::OrganizerStatus(const std::shared_ptr<MemoryChannel>& channel)
    {
        Json::Value envelope; envelope["method"] = "host.organizer.status";
        return ModelManagement(channel, std::move(envelope), true);
    }
    HistoryHostResult DockMemoryHost::ModelManagement(const std::shared_ptr<MemoryChannel>& channel, Json::Value envelope, bool status)
    {
        std::unique_lock lock{_requests, std::try_to_lock};
        if (!lock.owns_lock()) return MemoryFailure(HistoryHostError::Busy);
        if (!Valid(channel) || channel->_actor != MemoryActor::User) return MemoryFailure();
        envelope["channel"] = channel->_wire;
        return Sanitize(_transport.ExchangeValidated(envelope, 10000, [status](const Json::Value& v) {
            if (!v.isObject()) return false;
            // 外层无请求 ID，故仅接受方法固定形状；含任何额外字段（包括 key/id）均拒绝。
            if (ManagementError(v)) return true;
            if (v.size() == 1 && v["error"].isObject() && v["error"].size() == 2 && v["error"]["code"].isString() &&
                (v["error"]["details"].isNull() || v["error"]["details"].isString())) return true;
            if (status) return v.size() == 2 && v["paused_reason"] == "agent_managed" && v["independent_model"].isBool() && !v["independent_model"].asBool();
            return v.size() == 5 && (v["endpoint"].isNull() || v["endpoint"].isString()) &&
                (v["model"].isNull() || v["model"].isString()) && v["allow_cloud"].isBool() && v["has_key"].isBool() && v["cleanupPending"].isBool();
        }));
    }

}

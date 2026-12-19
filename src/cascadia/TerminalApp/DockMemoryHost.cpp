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
    // 每次启动或恢复重新获取快照，Hook 的返回值不能证明接收，故不确认批次。
    // Args: channel 为当前用户专属记忆库的授权通道，agent/native 为已校验身份。
    // Returns: 仅开场正文或错误。Raises: 分配失败。
    HistoryHostResult DockMemoryHost::PrepareOpening(const std::shared_ptr<MemoryChannel>& channel, const std::string& agent, const std::string& native, const std::string& turn)
    {
        std::unique_lock lock{_requests, std::try_to_lock};
        if (!lock.owns_lock()) return MemoryFailure(HistoryHostError::Busy);
        if (!Valid(channel) || channel->_actor != MemoryActor::Agent || native.empty() || agent.empty()) return MemoryFailure();
        Json::Value request;
        if (turn.empty())
        {
            request["id"] = "source-opening";
            request["method"] = "memory.opening";
            request["params"] = Json::Value{Json::objectValue};
            return Dispatch(channel, {}, request, 1500);
        }
        const auto now = GetTickCount64();
        std::erase_if(channel->_pending, [now](const auto& item) { return item.second.expires <= now; });
        std::erase_if(channel->_delivered, [now](const auto& item) { return item.second <= now; });
        const auto key = std::make_tuple(agent, native, turn);
        if (channel->_delivered.contains(key))
        {
            HistoryHostResult duplicate{};
            duplicate.response["duplicate"] = true;
            return duplicate;
        }
        if (channel->_delivered.size() >= 512 || channel->_pending.size() >= 256) return MemoryFailure(HistoryHostError::Busy);
        GUID token{};
        if (FAILED(CoCreateGuid(&token))) return MemoryFailure(HistoryHostError::Unavailable);
        request["method"] = "memory.notice.prepare";
        request["channel"] = channel->_wire;
        request["user"] = "local";
        request["agent"] = agent;
        request["native_session"] = native;
        request["turn"] = turn;
        auto result = Sanitize(_transport.ExchangeValidated(request, 1500, [](const Json::Value& value) {
            if (ManagementError(value)) return true;
            const auto& data = value["result"];
            return value.size() == 1 && data.isObject() && (data["mode"] == "none" ||
                (data["batch_id"].isString() && data["upper"].isObject() &&
                 ((data["mode"] == "snapshot" && data["opening"].isObject()) ||
                  (data["mode"] == "delta" && data["notice"].isString()))));
        }));
        if (result.ok() && result.response.isMember("result"))
        {
            const auto& data = result.response["result"];
            auto opening = data["opening"];
            opening["reminder"] = "答复前检查是否有长期约定、纠正或已验证经验。按当前记忆要求处理，有依据才更新。";
            if (data["mode"] == "delta") opening["notice"] = data["notice"];
            if (data["batch_id"].isString())
            {
                const auto receipt = winrt::to_string(winrt::to_hstring(winrt::guid{token}));
                opening["receipt"] = receipt;
                request["method"] = "memory.notice.ack";
                request["batch_id"] = data["batch_id"];
                request["upper"] = data["upper"];
                channel->_pending.emplace(receipt, MemoryChannel::PendingNotice{std::move(request), now + 120000});
            }
            channel->_delivered.emplace(key, now + 120000);
            result.response["rules_version"] = data["rules_version"];
            result.response["change_count"] = data["changes"].size() + data["remaining"].asUInt();
            result.response["result"] = std::move(opening);
        }
        return result;
    }
    // 仅向原通道提交宿主保留的完整批次，过期及开关代数由记忆服务复核。
    // Args: channel 为开场通道，receipt 为随机轮次。Returns: 是否确认。Raises: 分配失败。
    bool DockMemoryHost::Receipt(const std::shared_ptr<MemoryChannel>& channel, const std::string& receipt)
    {
        std::unique_lock lock{_requests, std::try_to_lock};
        if (!lock.owns_lock() || !Valid(channel) || receipt.empty()) return false;
        const auto pending = channel->_pending.find(receipt);
        if (pending == channel->_pending.end() || pending->second.expires <= GetTickCount64()) return false;
        const auto result = _transport.ExchangeValidated(pending->second.request, 1500, [](const Json::Value& value) {
            return ManagementError(value) || (value.size() == 1 && value["result"]["acknowledged"] == true);
        });
        if (!result.ok() || result.response["result"]["acknowledged"] != true) return false;
        channel->_pending.erase(pending);
        return true;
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

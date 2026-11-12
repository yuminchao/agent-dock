#pragma once
#include "DockAdapter.h"
namespace agent_dock
{
    // 只处理固定官方版本的 assembled message，chunk 等待完整原生消息身份，不制造伪消息。
    // Args: json: 正式 Cordis 事件封装；binding: 宿主固定身份。 Returns: 完整 history snapshot 或空。 Raises: 内存分配失败。
    inline std::optional<Json::Value> ParseDshSource(std::string_view json, const EventBindings& binding)
    {
        if (json.size()>1048576 || binding.workspaceId.empty() || binding.clientId.empty() || binding.sessionId.empty() ||
            binding.paneId.empty() || binding.nativeSessionId.empty() || binding.eventId.empty()) return {};
        Json::CharReaderBuilder builder; builder["rejectDupKeys"]=true; builder["failIfExtra"]=true; builder["allowComments"]=false;
        Json::Value input; std::string errors; const std::unique_ptr<Json::CharReader> reader{builder.newCharReader()};
        if (!reader->parse(json.data(),json.data()+json.size(),&input,&errors) || !input.isObject() ||
            input["source_version"]!="0.0.1" || input["source_revision"]!="5329bef04d71e003ce07dd978d84dc2c4ab0795b" ||
            !input["session"].isObject() || input["session"]["id"]!=binding.nativeSessionId || !input["native_event"].isObject()) return {};
        const auto& event=input["native_event"];
        if (!event["seq"].isUInt64() || event["seq"].asUInt64()>=static_cast<uint64_t>(INT64_MAX) || !event["time"].isInt64() || event["time"].asInt64()<0 || !event["data"].isObject() || !event["type"].isString()) return {};
        const auto type=event["type"].asString();
        const auto& message=type=="user/message"?event["data"]:event["data"]["message"];
        if (!message.isObject() || !message["id"].isString() || message["id"].asString().empty() || message["id"].asString().size()>512 ||
            !message["source"].isObject() || !message["content"].isArray() || message["content"].empty()) return {};
        std::string role;
        if (type=="user/message" && message["role"]=="user" && message["source"]["kind"]=="user") role="user";
        else if (type=="assistant/message" && message["role"]=="assistant" && message["source"]["kind"]=="model") role="assistant";
        else if (type=="tool/result" && message["role"]=="user" && message["source"]["kind"]=="tool" && message["source"]["callId"].isString()) role="tool";
        else return {};
        std::string text;
        for (const auto& block:message["content"])
        {
            if (!block.isObject() || !block["type"].isString()) return {};
            if (block["type"]=="text") { if (!block["text"].isString()) return {}; text+=block["text"].asString(); }
            else if (block["type"]=="tool-call")
            {
                if (role!="assistant" || !block["id"].isString() || !block["name"].isString() || !block["arguments"].isString()) return {};
            }
            else if (block["type"]=="tool-result")
            {
                if (role!="tool" || block["toolCallId"]!=message["source"]["callId"] || !block["content"].isArray() || !block["isError"].isBool()) return {};
                for (const auto& content:block["content"])
                {
                    if (!content.isObject() || content["type"]!="text" || !content["text"].isString()) return {};
                    text+=content["text"].asString();
                }
            }
            else return {};
        }
        Json::Value result;
        result["workspace_id"]=binding.workspaceId; result["client_id"]=binding.clientId; result["session_id"]=binding.sessionId; result["pane_id"]=binding.paneId;
        result["native_session_id"]=binding.nativeSessionId; result["event_id"]=binding.eventId; result["message_id"]=message["id"];
        result["revision"]=Json::UInt64{event["seq"].asUInt64()+1}; result["occurred_at_ms"]=event["time"];
        result["role"]=role; result["text"]=text; result["content_blocks"]=message["content"]; result["operation"]="snapshot";
        result["is_final"]=true; result["quoted_or_pasted"]=true;
        return result;
    }
}

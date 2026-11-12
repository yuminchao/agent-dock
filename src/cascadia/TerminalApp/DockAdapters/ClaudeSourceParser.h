#pragma once
#include "DockAdapter.h"
#include "NativeSourceTime.h"
namespace agent_dock
{
    // 规范化当前固定版本官方 transcript 的原生 UUID 消息记录，非消息记录不导入。
    // Args: json: 宿主明确单文件 cursor 提供的封装；binding: 已验证来源。 Returns: snapshot 或空。 Raises: 内存分配失败。
    inline std::optional<Json::Value> ParseClaudeSource(std::string_view json,const EventBindings& binding)
    {
        if(json.size()>1048576||binding.workspaceId.empty()||binding.clientId.empty()||binding.sessionId.empty()||binding.paneId.empty()||binding.nativeSessionId.empty()||binding.eventId.empty()||!binding.revision)return {};
        Json::CharReaderBuilder builder;builder["rejectDupKeys"]=true;builder["failIfExtra"]=true;builder["allowComments"]=false;
        Json::Value wrapper;std::string errors;const std::unique_ptr<Json::CharReader> reader{builder.newCharReader()};
        if(!reader->parse(json.data(),json.data()+json.size(),&wrapper,&errors)||!wrapper.isObject()||wrapper["source_version"]!="2.1.283"||!wrapper["native_message"].isObject())return {};
        const auto& row=wrapper["native_message"];const auto& message=row["message"];
        if(row["version"]!="2.1.283"||row["sessionId"]!=binding.nativeSessionId||!row["uuid"].isString()||row["uuid"].asString().size()!=36||
            !row["isSidechain"].isBool()||row["isSidechain"].asBool()||!row["timestamp"].isString()||!message.isObject()||
            (row["type"]!="user"&&row["type"]!="assistant")||message["role"]!=row["type"])return {};
        const auto occurred=NativeSourceTime(row["timestamp"].asString());if(!occurred)return {};
        Json::Value blocks=message["content"];
        if(blocks.isString()){Json::Value block;block["type"]="text";block["text"]=blocks;blocks=Json::Value{Json::arrayValue};blocks.append(block);}
        if(!blocks.isArray()||blocks.empty())return {};
        std::string text;bool allTools=true;
        const auto leaf=[&](const Json::Value& block)->bool{
            if(!block.isObject()||!block["type"].isString())return false;
            if(block["type"]=="text"){if(!block["text"].isString())return false;text+=block["text"].asString();return true;}
            if(block["type"]=="image")return block["source"].isObject()&&(block["source"]["type"]=="base64"||block["source"]["type"]=="url");
            return false;
        };
        for(const auto& block:blocks)
        {
            if(!block.isObject()||!block["type"].isString())return {};
            const auto type=block["type"].asString();if(type!="tool_result")allTools=false;
            if(type=="text"||type=="image"){if(!leaf(block))return {};}
            else if(type=="thinking"){if(row["type"]!="assistant"||!block["thinking"].isString())return {};text+=block["thinking"].asString();}
            else if(type=="redacted_thinking"){if(row["type"]!="assistant"||!block["data"].isString())return {};}
            else if(type=="tool_use"||type=="server_tool_use")
            {if(row["type"]!="assistant"||!block["id"].isString()||!block["name"].isString()||!block["input"].isObject())return {};}
            else if(type=="tool_result")
            {
                if(row["type"]!="user"||!block["tool_use_id"].isString()||(block.isMember("is_error")&&!block["is_error"].isBool()))return {};
                if(block["content"].isString())text+=block["content"].asString();
                else if(block["content"].isArray()){for(const auto& part:block["content"])if(!leaf(part))return {};}
                else return {};
            }
            else return {};
        }
        Json::Value result;
        result["workspace_id"]=binding.workspaceId;result["client_id"]=binding.clientId;result["session_id"]=binding.sessionId;result["pane_id"]=binding.paneId;
        result["native_session_id"]=binding.nativeSessionId;result["event_id"]=binding.eventId;result["message_id"]=row["uuid"];
        result["revision"]=Json::UInt64{binding.revision};result["occurred_at_ms"]=Json::Int64{*occurred};
        result["role"]=row["type"]=="user"&&allTools?Json::Value{"tool"}:row["type"];
        result["text"]=text;result["content_blocks"]=blocks;result["operation"]="snapshot";result["is_final"]=true;result["quoted_or_pasted"]=true;
        return result;
    }
}

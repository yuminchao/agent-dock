#pragma once
#include "NativeSourceTime.h"
#include <json/json.h>
#include <filesystem>
namespace agent_dock
{
    // 对只读 discovery 的自报字段再次以正式文件头验证，不将 MCP 参数转成聊天。
    // Args: header: 已非链接读取的 session_meta；id/cwd: 固定目标；attached/now: 宿主 UTC。
    // Returns: 是否为本次新线程。Raises: 分配错误。
    inline bool CodexDiscoveryMatches(const Json::Value& header,const std::string& id,const std::wstring& cwd,int64_t attached,int64_t now)
    {
        if(!header.isObject()||header["type"]!="session_meta"||!header["payload"].isObject())return false;
        const auto& meta=header["payload"];
        if(meta["id"]!=id||meta["cli_version"]!="0.157.1"||!meta["cwd"].isString()||!meta["timestamp"].isString()||
            (meta["source"]!="cli"&&meta["source"]!="exec")||!header["timestamp"].isString())return false;
        const auto created=NativeSourceTime(meta["timestamp"].asString()),written=NativeSourceTime(header["timestamp"].asString());
        return created&&written&&*created>=attached&&*created<=now&&*written>=*created&&*written<=now&&
            std::filesystem::path{winrt::to_hstring(meta["cwd"].asString()).c_str()}.lexically_normal()==std::filesystem::path{cwd}.lexically_normal();
    }
}

#pragma once
#include "NativeSourceTime.h"
#include <json/json.h>
#include <filesystem>
namespace agent_dock
{
    // 比较普通 Win32 路径与扩展路径。Args: left/right 为项目目录。Returns: 路径是否一致。Raises: 分配错误。
    inline bool CodexProjectPathMatches(std::wstring left, std::wstring right)
    {
        const auto normalize = [](std::wstring path) {
            std::replace(path.begin(), path.end(), L'/', L'\\');
            const std::wstring prefix{L'\\', L'\\', L'?', L'\\'};
            if (path.starts_with(prefix + L"UNC\\"))
                path.replace(0, 8, std::wstring(2, L'\\'));
            else if (path.starts_with(prefix))
                path.erase(0, prefix.size());
            auto normalized = std::filesystem::path{path}.lexically_normal();
            if (normalized != normalized.root_path() && normalized.filename().empty())
                normalized = normalized.parent_path();
            return normalized.wstring();
        };
        left = normalize(std::move(left));
        right = normalize(std::move(right));
        return !left.empty() && !right.empty() && CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
    }
    // 对只读 discovery 的自报字段再次以正式文件头验证，不将 MCP 参数转成聊天。
    // Args: header: 已非链接读取的 session_meta；id/cwd: 固定目标；attached/now: 宿主 UTC。
    // Returns: 是否为本次新线程。Raises: 分配错误。
    inline bool CodexDiscoveryMatches(const Json::Value& header,const std::string& id,const std::wstring& cwd,int64_t attached,int64_t now)
    {
        if(!header.isObject()||header["type"]!="session_meta"||!header["payload"].isObject())return false;
        const auto& meta=header["payload"];
        if(meta["id"]!=id||(!meta["cli_version"].isString()||meta["cli_version"].asString().empty()||meta["cli_version"].asString().size()>128)||!meta["cwd"].isString()||!meta["timestamp"].isString()||
            (meta["source"]!="cli"&&meta["source"]!="exec"&&!(attached==0&&meta["source"]=="vscode"))||!header["timestamp"].isString())return false;
        const auto created=NativeSourceTime(meta["timestamp"].asString()),written=NativeSourceTime(header["timestamp"].asString());
        return created&&written&&*created>=attached&&*created<=now&&*written>=*created&&*written<=now&&
            CodexProjectPathMatches(winrt::to_hstring(meta["cwd"].asString()).c_str(), cwd);
    }
}

#pragma once
#include <json/json.h>
#include <stdexcept>
#include <string>

namespace agent_dock::history_ui
{
    // 构造本地用户授权的搜索参数，拒绝隐式跨项目。
    // Args: query: 字面查询；workspace: 当前项目；all: 明确全局意图；client: 客户端；offset: 分页位置。
    // Returns: 协议参数。 Raises: invalid_argument: 尚未选择范围。
    inline Json::Value Search(const std::string& query, const std::string& workspace, bool all, const std::string& client, unsigned offset)
    {
        if (!all && workspace.empty()) throw std::invalid_argument("scope");
        Json::Value params{ Json::objectValue };
        params["query"] = query;
        params["offset"] = offset;
        params["limit"] = 20;
        if (!all) params["workspace_id"] = workspace;
        if (!client.empty()) params["client_id"] = client;
        return params;
    }
    // 验证稳定行号，不经浮点数或正文推导身份。
    // Args: hit: 服务结果。 Returns: 正整数行号。 Raises: invalid_argument: 响应无效。
    inline Json::Int64 RowId(const Json::Value& hit)
    {
        const auto& row = hit["message_row_id"];
        if ((row.type() != Json::intValue && row.type() != Json::uintValue) || !row.isInt64() || row.asInt64() <= 0) throw std::invalid_argument("row");
        for (const auto key : { "workspace_id", "workspace_name", "client_id", "agent_kind", "session_id", "session_name", "snippet" })
            if (!hit[key].isString()) throw std::invalid_argument("hit");
        const auto& time = hit["occurred_at_ms"];
        if ((time.type() != Json::intValue && time.type() != Json::uintValue) || !time.isInt64()) throw std::invalid_argument("time");
        return hit["message_row_id"].asInt64();
    }
}

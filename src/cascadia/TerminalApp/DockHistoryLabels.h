#pragma once
#include "DockStore.h"
#include <json/json.h>
#include <winrt/base.h>
namespace agent_dock::history_ui
{
    // 仅以宿主模型投影当前显示名，不改变服务行身份或来源引用。
    // Args: row: 已验证服务行；model: 当前宿主快照。Returns: 无。Raises: 模型或字符串错误。
    template<typename ReadModel>
    inline void ApplyModelLabels(Json::Value& row,const ReadModel& model)
    {
        if(!row["workspace_id"].isString()||!row["client_id"].isString())return;
        const auto sessionId=row["session_id"].isString()?row["session_id"].asString():row["id"].isString()?row["id"].asString():std::string{};
        for(const auto& workspace:model.Workspaces())if(winrt::to_string(workspace.id)==row["workspace_id"].asString()){
            row["workspace_name"]=winrt::to_string(workspace.name);
            for(const auto& session:model.Sessions(workspace.id))
                if(winrt::to_string(session.id)==sessionId&&winrt::to_string(session.clientId)==row["client_id"].asString()){
                    if(!session.nativeId.empty()&&row["native_session_id"].isString()&&winrt::to_string(session.nativeId)!=row["native_session_id"].asString())break;
                    row["session_name"]=winrt::to_string(session.name);break;
                }
            break;
        }
    }
}

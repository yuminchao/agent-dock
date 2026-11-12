#pragma once
#include "DockAdapter.h"
#include "DshSourceParser.h"
namespace agent_dock
{
    class DshAdapter final : public NativeDockAdapter
    {
    public:
        // 创建固定客户端适配器。Args: 无。 Returns: 新对象。 Raises: 无。
        DshAdapter() : NativeDockAdapter{AgentKind::Dsh} {}
        // 规范化固定历史版本的正式 assembled message，未知片段不猜测角色。
        // Args: json: Cordis 事件；binding: 真实根绑定。 Returns: 历史消息或空。 Raises: 内存分配失败。
        std::optional<Json::Value> ParseEvent(std::string_view json, const EventBindings& binding) const override { return ParseDshSource(json,binding); }
        // 保留官方字符串型会话身份，包括 main-session-UUID；不截断或猜测身份。
        // Args: client 客户端；workspace 固定项目；resume 已授权精确身份。
        // Returns: 正式交互启动参数。 Raises: invalid_argument 表示身份或路径无效。
        LaunchSpec BuildLaunch(const Client& client, const Workspace& workspace, const std::optional<ResumeRequest>& resume) const override
        {
            auto result = NativeDockAdapter::BuildLaunch(client, workspace, std::nullopt);
            if (resume)
            {
                const auto& id = resume->nativeId;
                if (id.empty() || id.size() > 512 || id.front() == L'-' ||
                    id.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") != std::wstring::npos)
                    throw std::invalid_argument{"Invalid dsh native session id"};
                result.args = {L"--resume", id};
                result.nativeId = id;
            }
            return result;
        }
    };
}

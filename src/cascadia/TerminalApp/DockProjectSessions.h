#pragma once
#include "DockSessionContracts.h"
#include <algorithm>

namespace agent_dock
{
    struct ProjectSessionRow
    {
        const SessionView* session;
        AgentKind kind;

        // 判断会话是否必须保留在预览内。Returns: 启动或运行中返回 true。
        bool Active() const noexcept
        {
            return session->status.phase == InstancePhase::Running || session->status.phase == InstancePhase::Opening;
        }
    };

    struct ProjectSessionList
    {
        std::vector<ProjectSessionRow> rows;
        size_t hidden{};
    };

    // 汇总同一项目的各 Agent 会话。返回的行仅在快照存活期间使用。
    // Args: project 为项目快照，limit 为预览上限，selected 为需保留的会话 ID。
    // Returns: 排序后的完整列表及预览中隐藏的数量。Raises: 内存分配失败。
    inline ProjectSessionList ProjectSessions(const WorkspaceView& project, size_t limit, const std::wstring& selected)
    {
        ProjectSessionList list;
        for (const auto& agent : project.agents)
            for (const auto& session : agent.sessions)
                list.rows.push_back({ &session, agent.kind });
        std::ranges::sort(list.rows, [](const ProjectSessionRow& a, const ProjectSessionRow& b) {
            const auto& left = *a.session;
            const auto& right = *b.session;
            if (left.pinOrder != right.pinOrder) return left.pinOrder > right.pinOrder;
            if (a.Active() != b.Active()) return a.Active();
            if (left.activityTime != right.activityTime) return left.activityTime > right.activityTime;
            return left.key.appSessionId < right.key.appSessionId;
        });
        for (size_t i = limit; i < list.rows.size(); ++i)
        {
            const auto& row = list.rows[i];
            if (!row.Active() && !row.session->pinOrder && row.session->key.appSessionId != selected)
                ++list.hidden;
        }
        return list;
    }
}

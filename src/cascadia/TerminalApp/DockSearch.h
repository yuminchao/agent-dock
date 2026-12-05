#pragma once
#include "DockStore.h"
#include <algorithm>
#include <cwctype>

namespace agent_dock
{
    struct DockSearchHit { std::wstring label, workspaceId, sessionId; };

    // 从登记快照生成有稳定身份的跨项目搜索结果，不依赖 UI 对象。
    // Args: store: 只读快照；query: 查询文本；limit: 最大结果数。
    // Returns: 匹配项目和未归档会话。Raises: 内存分配或登记查询异常。
    template<typename ReadModel>
    inline std::vector<DockSearchHit> SearchDock(const ReadModel& store, std::wstring query, size_t limit = 50)
    {
        std::vector<DockSearchHit> hits;
        if (query.empty() || !limit) return hits;
        const auto lowercase = [](std::wstring text) {
            std::transform(text.begin(), text.end(), text.begin(), [](wchar_t value) { return static_cast<wchar_t>(std::towlower(value)); });
            return text;
        };
        query = lowercase(std::move(query));
        for (const auto& workspace : store.Workspaces())
        {
            if (hits.size() >= limit) break;
            const auto projectText = workspace.name + L" " + workspace.path;
            if (lowercase(projectText).find(query) != std::wstring::npos)
                hits.push_back({ workspace.name + L" / 项目 · " + workspace.path, workspace.id, {} });
            const auto clients = store.Clients(workspace.id);
            for (const auto& session : store.Sessions(workspace.id))
            {
                if (hits.size() >= limit) break;
                if (session.archived) continue;
                std::wstring agentName = L"终端";
                for (const auto& client : clients)
                    if (client.id == session.clientId)
                        switch (client.kind)
                        {
                        case AgentKind::Codex: agentName = L"Codex"; break;
                        case AgentKind::ClaudeCode: agentName = L"Claude Code"; break;
                        case AgentKind::OpenCode: agentName = L"OpenCode"; break;
                        case AgentKind::Pi: agentName = L"Pi"; break;
                        case AgentKind::Dsh: agentName = L"dsh"; break;
                        case AgentKind::Antigravity: agentName = L"Antigravity"; break;
                        }
                if (lowercase(projectText + L" " + agentName + L" " + session.name + L" " + session.nativeId).find(query) != std::wstring::npos)
                    hits.push_back({ workspace.name + L" / " + agentName + L" / " + session.name + L" · " +
                                     (session.nativeId.empty() ? session.id : session.nativeId).substr(0, 8), workspace.id, session.id });
            }
        }
        return hits;
    }
}

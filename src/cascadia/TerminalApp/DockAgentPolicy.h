#pragma once
#include "DockStore.h"
namespace agent_dock {
struct DockAgentOption
{
    AgentKind kind;
    const wchar_t* name;
};

inline constexpr DockAgentOption EnabledDockAgents[]{
    { AgentKind::Codex, L"Codex" },
    { AgentKind::Dsh, L"DeepSeek Harness" },
    { AgentKind::Antigravity, L"Antigravity" },
};

// 判断 Agent 是否已开放。Args: kind 为 Agent 类型。Returns: 是否可添加和运行。
inline bool IsDockAgentEnabled(AgentKind kind) noexcept
{
    for (const auto& option : EnabledDockAgents)
        if (option.kind == kind) return true;
    return false;
}
}

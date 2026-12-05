#pragma once
#include "CodexAdapter.h"
#include "ClaudeCodeAdapter.h"
#include "OpenCodeAdapter.h"
#include "DshAdapter.h"
namespace agent_dock
{
    class DockAdapterRegistry
    {
    public:
        // 查找首期工具；普通终端与 Pi 不注册。
        // Args: kind: 工具持久枚举。 Returns: 稳定适配器引用。 Raises: invalid_argument 表示不支持。
        const DockAdapter& Get(AgentKind kind) const
        {
            switch (kind)
            {
            case AgentKind::Codex: return _codex;
            case AgentKind::ClaudeCode: return _claude;
            case AgentKind::OpenCode: return _opencode;
            case AgentKind::Dsh: return _dsh;
            case AgentKind::Antigravity: return _antigravity;
            default: throw std::invalid_argument{"Unsupported agent kind"};
            }
        }
    private:
        CodexAdapter _codex;
        ClaudeCodeAdapter _claude;
        OpenCodeAdapter _opencode;
        DshAdapter _dsh;
        NativeDockAdapter _antigravity{AgentKind::Antigravity};
    };
}

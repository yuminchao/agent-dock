#pragma once
#include <filesystem>
#include "DockStore.h"

namespace agent_dock
{
    // 统一声明式 Agent 注册表项：新增 Agent 只需在此追加条目并放入对应 bootstrap-<id>.bat。
    struct DockAgentOption
    {
        AgentKind kind;
        const wchar_t* id;
        const wchar_t* name;
        const wchar_t* bootstrapScript;
    };

    inline constexpr DockAgentOption EnabledDockAgents[]{
        { AgentKind::Codex, L"codex", L"Codex", L"bootstrap-codex.bat" },
        { AgentKind::ClaudeCode, L"claude-code", L"Claude Code", L"bootstrap-claude-code.bat" },
        { AgentKind::Dsh, L"dsh", L"DeepSeek Harness", L"bootstrap-dsh.bat" },
        { AgentKind::Antigravity, L"antigravity", L"Antigravity", L"bootstrap-antigravity.bat" },
    };

    // 按类型查找已开放的 Agent 注册项。Args: kind 为 Agent 类型。Returns: 注册项指针或空指针。
    inline const DockAgentOption* FindDockAgentOption(AgentKind kind) noexcept
    {
        for (const auto& option : EnabledDockAgents)
            if (option.kind == kind) return &option;
        return nullptr;
    }

    // 判断 Agent 是否已开放。Args: kind 为 Agent 类型。Returns: 是否可添加和运行。
    inline bool IsDockAgentEnabled(AgentKind kind) noexcept
    {
        return FindDockAgentOption(kind) != nullptr;
    }

    // 定位对应 Agent 的随包检测/安装 .bat 脚本绝对路径。
    // Args: runtimeRoot 为运行根目录，kind 为 Agent 类型。Returns: .bat 路径；未开放类型返回空路径。
    inline std::filesystem::path DockAgentBootstrapScriptPath(const std::filesystem::path& runtimeRoot, AgentKind kind)
    {
        const auto* option = FindDockAgentOption(kind);
        if (!option || runtimeRoot.empty()) return {};
        return runtimeRoot / L"bootstrap-scripts" / option->bootstrapScript;
    }
}

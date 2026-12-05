#pragma once
#include "DockTypes.h"

namespace agent_dock
{
    inline constexpr auto DockNewSessionName = L"新建会话";

    // 从登记的客户端类型取得 Agent 分组名称，不依赖可执行文件名。
    // Args: kind: 客户端类型。Returns: 对应 Agent 名称。Raises: 无。
    inline const wchar_t* DockAgentName(AgentKind kind) noexcept
    {
        switch (kind)
        {
        case AgentKind::Codex: return L"Codex";
        case AgentKind::ClaudeCode: return L"Claude Code";
        case AgentKind::OpenCode: return L"OpenCode";
        case AgentKind::Pi: return L"Pi（暂缓支持）";
        case AgentKind::Dsh: return L"dsh";
        case AgentKind::Antigravity: return L"Antigravity";
        default: return L"Agent";
        }
    }

    // CLI 尚未生成标题时保留新建名称，有实际标题后跟随原生名称。
    // Args: current: 当前名称；nativeId: 原生身份；title: CLI 目录提供的标题。
    // Returns: 更新后的显示名称。Raises: 内存分配失败。
    inline std::wstring DockSessionTitle(const std::wstring& current, const std::wstring& nativeId, const std::wstring& title)
    {
        if (current == DockNewSessionName && (title.empty() || title == nativeId)) return current;
        return title.empty() ? nativeId : title;
    }
}

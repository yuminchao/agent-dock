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

    // 清理重命名输入中的换行、控制字符与首尾空白。
    // Args: rawName 为用户输入的原始名称。Returns: 规范化后的单行名称，无效时返回空串。Raises: 内存分配失败。
    inline std::wstring SanitizeDockRenameTitle(std::wstring_view rawName)
    {
        std::wstring cleaned;
        cleaned.reserve(rawName.size());
        for (const wchar_t ch : rawName)
        {
            if (ch == L'\r' || ch == L'\n' || ch == 0x2028 || ch == 0x2029) continue;
            if (ch < 0x20 || ch == 0x7f) continue;
            cleaned.push_back(ch);
        }
        const auto start = cleaned.find_first_not_of(L" \t\u3000");
        if (start == std::wstring::npos) return {};
        const auto end = cleaned.find_last_not_of(L" \t\u3000");
        return cleaned.substr(start, end - start + 1);
    }

    // 为活跃 Agent 会话构造发送至交互终端的 /rename 指令。
    // Args: rawName 为用户输入的原始名称。Returns: 形如 "/rename <名称>\r" 的指令，无效时返回空串。Raises: 内存分配失败。
    inline std::wstring BuildDockRenameCommand(std::wstring_view rawName)
    {
        const auto title = SanitizeDockRenameTitle(rawName);
        if (title.empty()) return {};
        return L"/rename " + title + L"\r";
    }
}

#pragma once

#include <string_view>

namespace agent_dock
{
    // 宿主内部地址。归属标识 bot:default 只用于界面与会话隔离。
    inline constexpr char BotWorkspace[] = "agent-dock-bot-default";
    // 自动化独立会话工作区标识，与「我的助手」完全隔离。
    inline constexpr char AutomationWorkspace[] = "agent-dock-bot-automation";

    // 判断是否为 Bot 类受管工作区（「我的助手」或「自动化」独立会话）。
    inline bool IsBotLikeWorkspace(std::string_view workspace) noexcept
    {
        return workspace == BotWorkspace || workspace == AutomationWorkspace;
    }
}

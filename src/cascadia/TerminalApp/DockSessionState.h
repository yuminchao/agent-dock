#pragma once
#include "DockSessionContracts.h"
namespace agent_dock
{
    // 投影六种状态图标。Args: status 会话状态。Returns: 图标。Raises: 无。
    SessionIcon ProjectIcon(const SessionStatus& status) noexcept;
    // 接受匹配实例且递增的宿主事件。Args: row 会话；event 事件。Returns: 是否接受。Raises: 无。
    bool ApplyHostEvent(SessionView& row, const HostEvent& event);
    // 接受匹配实例且可信的 CLI 事件。Args: row 会话；event 事件。Returns: 是否接受。Raises: 字符串分配异常。
    bool ApplyCliEvent(SessionView& row, const CliEvent& event);
}

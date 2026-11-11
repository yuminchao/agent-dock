#pragma once
#include "DockAdapter.h"
namespace agent_dock
{
    class ClaudeCodeAdapter final : public NativeDockAdapter
    {
    public:
        // 创建固定客户端适配器。Args: 无。 Returns: 新对象。 Raises: 无。
        ClaudeCodeAdapter() : NativeDockAdapter{AgentKind::ClaudeCode} {}
    };
}

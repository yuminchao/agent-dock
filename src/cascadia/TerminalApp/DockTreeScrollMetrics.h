#pragma once

#include <cmath>

namespace agent_dock
{
    inline constexpr double DockTreeScrollBarReserveWidth = 14.0;

    // 根据侧栏会话树纵向滚动条可见性计算内容区右侧避让留白宽度。
    // Args: verticalScrollBarVisible 为 ScrollViewer 纵向滚动条当前是否可见。
    // Returns: 需预留的右侧避让宽度（DIP），无滚动条时返回 0。
    // Raises: 无异常。
    constexpr double ComputeDockTreeRightPadding(bool verticalScrollBarVisible) noexcept
    {
        return verticalScrollBarVisible ? DockTreeScrollBarReserveWidth : 0.0;
    }

    // 判断当前右侧留白是否需要更新，避免微小浮点误差触发额外布局循环。
    // Args: currentRight 为现有右侧留白，targetRight 为目标右侧留白。
    // Returns: 差值超过阈值时返回 true。
    // Raises: 无异常。
    inline bool ShouldUpdateDockTreeRightPadding(double currentRight, double targetRight) noexcept
    {
        return std::fabs(currentRight - targetRight) > 0.1;
    }
}

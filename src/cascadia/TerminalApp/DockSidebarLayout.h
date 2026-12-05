#pragma once
#include <algorithm>
#include <cmath>

namespace agent_dock
{
    struct SidebarSplit { double projectHeight; double agentHeight; };

    // 计算扣除固定区域后的上下空间分配。
    // Args: available: 可用高度；preferredRatio: 偏好比例；projectMin/agentMin: 最小高度。
    // Returns: 非负且总和不超过可用空间的高度。Raises: 无。
    inline SidebarSplit CalculateSidebarSplit(double available, double preferredRatio, double projectMin = 96, double agentMin = 120) noexcept
    {
        if (!std::isfinite(available) || available <= 0) return { 0, 0 };
        if (!std::isfinite(preferredRatio) || preferredRatio < 0 || preferredRatio > 1) preferredRatio = .3;
        if (!std::isfinite(projectMin) || projectMin < 0) projectMin = 0;
        if (!std::isfinite(agentMin) || agentMin < 0) agentMin = 0;
        double project;
        if (projectMin > available || agentMin > available - projectMin)
        {
            const auto scale = std::max(projectMin, agentMin);
            project = available * (projectMin / scale) / (projectMin / scale + agentMin / scale);
        }
        else project = std::clamp(available * preferredRatio, projectMin, available - agentMin);
        return { project, available - project };
    }
}

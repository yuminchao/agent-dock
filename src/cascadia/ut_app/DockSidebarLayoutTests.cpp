#include "precomp.h"
#include "../TerminalApp/DockSidebarLayout.h"
#include <limits>
namespace TerminalAppLocalTests
{
    class DockSidebarLayoutTests
    {
        TEST_CLASS(DockSidebarLayoutTests);
        // 检查边界、非法数字及恢复。Args: 无。Returns: 无。Raises: 断言失败。
        TEST_METHOD(BoundariesAndRestore)
        {
            using agent_dock::CalculateSidebarSplit;
            const auto nan = std::numeric_limits<double>::quiet_NaN();
            for (const auto height : { -1., 0., 1., 108., 216., 600., nan })
                for (const auto ratio : { -1., 0., .3, .7, 1., 2., nan })
                {
                    const auto split = CalculateSidebarSplit(height, ratio);
                    VERIFY_IS_TRUE(std::isfinite(split.projectHeight) && std::isfinite(split.agentHeight));
                    VERIFY_IS_TRUE(split.projectHeight >= 0 && split.agentHeight >= 0);
                    VERIFY_IS_TRUE(std::abs(split.projectHeight + split.agentHeight - (std::isfinite(height) ? std::max(0., height) : 0.)) < .001);
                }
            VERIFY_ARE_EQUAL(180., CalculateSidebarSplit(600, .3).projectHeight);
            VERIFY_ARE_EQUAL(48., CalculateSidebarSplit(108, .9).projectHeight);
            VERIFY_ARE_EQUAL(96., CalculateSidebarSplit(600, 0).projectHeight);
            VERIFY_ARE_EQUAL(120., CalculateSidebarSplit(600, 1).agentHeight);
            VERIFY_ARE_EQUAL(180., CalculateSidebarSplit(600, nan).projectHeight);
            const auto original = CalculateSidebarSplit(600, .7);
            CalculateSidebarSplit(100, .7);
            VERIFY_ARE_EQUAL(original.projectHeight, CalculateSidebarSplit(600, .7).projectHeight);
        }
    };
}

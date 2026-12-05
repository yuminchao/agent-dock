#include "../../src/cascadia/TerminalApp/DockSidebarLayout.h"
#include <limits>
#include <cstdio>
#include <cmath>

int main()
{
    using agent_dock::CalculateSidebarSplit;
    const auto check = [](double actual, double expected) { return std::abs(actual - expected) < 0.001; };
    auto s = CalculateSidebarSplit(600, .3);
    if (!check(s.projectHeight, 180) || !check(s.agentHeight, 420)) { std::puts("NormalRatio=FAIL"); return 1; }
    for (const auto available : { -1., 0., 1., 100., 216., 600., std::numeric_limits<double>::quiet_NaN() })
        for (const auto ratio : { -1., 0., .1, .5, 1., 2., std::numeric_limits<double>::quiet_NaN() })
        {
            s = CalculateSidebarSplit(available, ratio);
            const auto safe = std::isfinite(available) ? std::max(0., available) : 0.;
            if (!std::isfinite(s.projectHeight) || s.projectHeight < 0 || s.agentHeight < 0 || !check(s.projectHeight+s.agentHeight, safe)) return 2;
        }
    if (!check(CalculateSidebarSplit(108,.9).projectHeight,48)) return 3;
    if (!check(CalculateSidebarSplit(600,0).projectHeight,96)) return 4;
    if (!check(CalculateSidebarSplit(600,1).agentHeight,120)) return 5;
    if (!check(CalculateSidebarSplit(600,-1).projectHeight,180)) return 6;
    const auto before=CalculateSidebarSplit(600,.7);
    CalculateSidebarSplit(100,.7);
    if (!check(CalculateSidebarSplit(600,.7).projectHeight,before.projectHeight)) return 7;
    if (!check(CalculateSidebarSplit(100,.5,-5,std::numeric_limits<double>::quiet_NaN()).projectHeight,50)) return 8;
    std::puts("LayoutBoundariesAndRestore=PASS");
}

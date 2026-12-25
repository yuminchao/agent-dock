#include "../../src/cascadia/TerminalControl/AgentReplyFilter.h"
#include "../../src/cascadia/TerminalApp/DockTreeScrollMetrics.h"
#include "../../src/cascadia/TerminalApp/DockBotPumpBackoff.h"
#include <cassert>
#include <cstdio>

using namespace agent_dock;

static void TestOscColorQueryReplyMatcher()
{
    // 7-bit ST 封装的 OSC 10/11/12/17/4
    assert(IsOscColorQueryReply(L"\x1b]10;rgb:cccc/cccc/cccc\x1b\\"));
    assert(IsOscColorQueryReply(L"\x1b]11;rgb:0c0c/0c0c/0c0c\x1b\\"));
    assert(IsOscColorQueryReply(L"\x1b]12;rgb:ffff/ffff/ffff\x1b\\"));
    assert(IsOscColorQueryReply(L"\x1b]17;rgb:2626/4f4f/7878\x1b\\"));
    assert(IsOscColorQueryReply(L"\x1b]4;0;rgb:0c0c/0c0c/0c0c\x1b\\"));
    assert(IsOscColorQueryReply(L"\x1b]4;15;rgb:f2f2/f2f2/f2f2\x1b\\"));
    assert(IsOscColorQueryReply(L"\x1b]4;255;rgb:eeee/eeee/eeee\x1b\\"));

    // 7-bit BEL 与 8-bit C1 封装
    assert(IsOscColorQueryReply(L"\x1b]11;rgb:0c0c/0c0c/0c0c\x07"));
    assert(IsOscColorQueryReply(L"\x9d" L"11;rgb:0c0c/0c0c/0c0c\x9c"));
    assert(IsOscColorQueryReply(L"\x9d" L"4;7;rgb:cccc/cccc/cccc\x9c"));

    // 严禁误伤裸文本、其他 OSC、CPR 与 DA1
    assert(!IsOscColorQueryReply(L"rgb:0c0c/0c0c/0c0c"));
    assert(!IsOscColorQueryReply(L"11;rgb:0c0c/0c0c/0c0c"));
    assert(!IsOscColorQueryReply(L"\x1b]0;Agent Dock\x1b\\"));
    assert(!IsOscColorQueryReply(L"\x1b]52;c;YWJj\x1b\\"));
    assert(!IsOscColorQueryReply(L"\x1b]4;abc;rgb:0c0c/0c0c/0c0c\x1b\\"));
    assert(!IsOscColorQueryReply(L"\x1b]4;1234;rgb:0c0c/0c0c/0c0c\x1b\\"));
    assert(!IsOscColorQueryReply(L"\x1b[1;1R"));
    assert(!IsOscColorQueryReply(L"\x1b[?61;6;7;21;22;23;24;28;32;42c"));
    assert(!IsOscColorQueryReply(L""));
}

static void TestDecrpm2026Matcher()
{
    assert(IsSyncOutputModeReply(L"\x1b[?2026;0$y"));
    assert(IsSyncOutputModeReply(L"\x1b[?2026;1$y"));
    assert(IsSyncOutputModeReply(L"\x1b[?2026;2$y"));
    assert(IsSyncOutputModeReply(L"\x1b[?2026;3$y"));
    assert(IsSyncOutputModeReply(L"\x1b[?2026;4$y"));
    assert(IsSyncOutputModeReply(L"\x9b?2026;2$y"));

    assert(!IsSyncOutputModeReply(L"\x1b[?2026;5$y"));
    assert(!IsSyncOutputModeReply(L"\x1b[?2026;12$y"));
    assert(!IsSyncOutputModeReply(L"\x1b[?2004;2$y"));
    assert(!IsSyncOutputModeReply(L"26;2$y"));
    assert(!IsSyncOutputModeReply(L""));
}

static void TestDockTreeScrollMetrics()
{
    assert(ComputeDockTreeRightPadding(true) == 14.0);
    assert(ComputeDockTreeRightPadding(false) == 0.0);
    assert(ShouldUpdateDockTreeRightPadding(0.0, 14.0));
    assert(ShouldUpdateDockTreeRightPadding(14.0, 0.0));
    assert(!ShouldUpdateDockTreeRightPadding(14.0, 14.05));
    assert(!ShouldUpdateDockTreeRightPadding(0.0, 0.0));
}

static void TestBotPumpBackoff()
{
    BotPumpBackoff backoff;
    assert(!backoff.ShouldSkip(1000));

    // 指数退避序列：500 -> 1000 -> 2000 -> 5000 -> 10000 -> 30000 -> 30000
    assert(backoff.RecordFailure(1000) == 500);
    assert(backoff.ShouldSkip(1499));
    assert(!backoff.ShouldSkip(1500));

    assert(backoff.RecordFailure(1500) == 1000);
    assert(backoff.RecordFailure(2500) == 2000);
    assert(backoff.RecordFailure(4500) == 5000);
    assert(backoff.RecordFailure(9500) == 10000);
    assert(backoff.RecordFailure(19500) == 30000);
    assert(backoff.RecordFailure(49500) == 30000);

    // 稳态/失败状态去重，事件型状态始终放行
    assert(backoff.ShouldEmitStatus("BotHistoryUnavailable"));
    assert(!backoff.ShouldEmitStatus("BotHistoryUnavailable"));
    assert(backoff.ShouldEmitStatus("BotStored"));
    assert(!backoff.ShouldEmitStatus("BotStored"));
    assert(backoff.ShouldEmitStatus("BotCompleted:42"));
    assert(backoff.ShouldEmitStatus("BotCompleted:42"));

    // 恢复成功后清零退避
    backoff.RecordSuccess();
    assert(!backoff.ShouldSkip(0));
    assert(backoff.ConsecutiveFailures() == 0);
}

int main()
{
    TestOscColorQueryReplyMatcher();
    TestDecrpm2026Matcher();
    TestDockTreeScrollMetrics();
    TestBotPumpBackoff();
    std::puts("V0130Tests=PASS");
    return 0;
}

#include "../../src/cascadia/TerminalApp/DockSessionActivity.h"
#include "../../src/cascadia/TerminalApp/DockActiveSessions.h"
#include <cassert>
#include <cstdio>
#include <string>

using namespace agent_dock;

static bool IsSyncOutputModeReply(std::wstring_view wstr) noexcept
{
    const auto match = [&](std::wstring_view prefix) {
        if (!wstr.starts_with(prefix) || !wstr.ends_with(L"$y")) return false;
        const auto body = wstr.substr(prefix.size(), wstr.size() - prefix.size() - 2);
        return body.size() == 1 && body[0] >= L'0' && body[0] <= L'4';
    };
    return match(L"\x1b[?2026;") || match(L"\x9b?2026;");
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
    assert(!IsSyncOutputModeReply(L"\x1b[1;1R"));
    assert(!IsSyncOutputModeReply(L"26;2$y"));
    assert(!IsSyncOutputModeReply(L""));
}

static void TestSessionActivityTracker()
{
    // 纯控制序列与空白不计可见字符，不触发 Busy
    assert(CountVisibleOutputChars(L"\x1b[?25l\x1b[32m   \r\n\x1b[?25h") == 0);
    assert(CountVisibleOutputChars(L"\x1b]0;title\x07\x1b[1;1H") == 0);
    assert(CountVisibleOutputChars(L"\x1b[36mhello\x1b[0m world") == 10);

    SessionActivityTracker tracker;
    assert(!tracker.IsBusy());

    // 纯控制帧不触发
    assert(!tracker.OnOutput(L"\x1b[?25l\x1b[?25h", 1000));
    assert(!tracker.IsBusy());

    // 单帧短回显不触发
    assert(!tracker.OnOutput(L"a", 1100));
    assert(!tracker.IsBusy());

    // 窗口内第二帧可见输出触发 Busy
    assert(tracker.OnOutput(L"bc", 1500));
    assert(tracker.IsBusy());
    assert(tracker.NeedsIdleTimer());

    // 未到 2500ms 保持 Busy
    assert(tracker.OnTick(3999));
    assert(tracker.IsBusy());

    // 静默满 2500ms 回落 Idle
    assert(!tracker.OnTick(4000));
    assert(!tracker.IsBusy());
    assert(!tracker.NeedsIdleTimer());

    // 单帧 >= 24 可见字符立即触发 Busy
    assert(tracker.OnOutput(L"012345678901234567890123", 5000));
    assert(tracker.IsBusy());

    // P1 结构化 Idle 优先覆盖输出推测
    assert(!tracker.SetStructuredBusy(false));
    assert(!tracker.IsBusy());
    assert(tracker.SetStructuredBusy(true));
    assert(tracker.IsBusy());

    // 释放结构化覆盖，测试 P2 OSC 9;4 进度
    assert(tracker.SetStructuredBusy(std::nullopt));
    assert(!tracker.OnTick(8000));
    assert(tracker.SetProgressBusy(true));
    assert(tracker.IsBusy());
    assert(!tracker.SetProgressBusy(false));
    assert(!tracker.IsBusy());
}

static void TestActiveSessionRestoreProtection()
{
    WorkbenchSnapshot snap;
    WorkspaceView ws;
    ws.id = L"ws-1";
    ws.name = L"Proj";
    AgentView ag;
    ag.workspaceId = L"ws-1";
    ag.agentId = L"ag-1";
    ag.kind = AgentKind::Codex;

    SessionView s1;
    s1.key = { L"ws-1", L"ag-1", L"sess-1" };
    s1.name = L"First";
    s1.status.phase = InstancePhase::Running;
    s1.openedOrder = 1;

    SessionView s2;
    s2.key = { L"ws-1", L"ag-1", L"sess-2" };
    s2.name = L"Second";
    s2.status.phase = InstancePhase::Opening;
    s2.openedOrder = 2;

    SessionView s3;
    s3.key = { L"ws-1", L"ag-1", L"sess-3" };
    s3.name = L"Third";
    s3.status.phase = InstancePhase::Absent;
    s3.openedOrder = 3;

    SessionView s4;
    s4.key = { L"ws-1", L"ag-1", L"sess-4" };
    s4.name = L"FourthClosed";
    s4.status.phase = InstancePhase::Exited;
    s4.openedOrder = 4;

    ag.sessions = { s1, s2, s3, s4 };
    ws.agents = { ag };
    snap.workspaces = { ws };

    // CollectRunningSessions 同时纳入 Running 与 Opening
    const auto collected = CollectRunningSessions(snap);
    assert(collected.size() == 2);
    assert(collected[0].appSessionId == L"sess-1");
    assert(collected[1].appSessionId == L"sess-2");

    // 恢复批次保护：s3 尚未进入 Opening（仍 Absent）时仍被保留，s4 已明确退出则不再保留
    ActiveSessionSnapshotGuard guard;
    guard.BeginRestore({
        { L"ws-1", L"ag-1", L"sess-1", L"First" },
        { L"ws-1", L"ag-1", L"sess-2", L"Second" },
        { L"ws-1", L"ag-1", L"sess-3", L"Third" },
        { L"ws-1", L"ag-1", L"sess-4", L"FourthClosed" }
    }, 1000);

    const auto merged = guard.MergePendingRestore(collected, snap, 2000);
    assert(merged.size() == 3);
    assert(merged[2].appSessionId == L"sess-3");

    // 超过 30 秒保底截止时间后解除屏障，仅保留实际 Running/Opening
    const auto afterTimeout = guard.MergePendingRestore(collected, snap, 32000);
    assert(afterTimeout.size() == 2);
}

int main()
{
    TestDecrpm2026Matcher();
    TestSessionActivityTracker();
    TestActiveSessionRestoreProtection();
    std::puts("V0126Tests=PASS");
    return 0;
}

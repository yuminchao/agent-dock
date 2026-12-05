#ifndef DOCK_STATE_STANDALONE
#include "precomp.h"
#endif
#include "../TerminalApp/DockSessionState.h"
#ifdef DOCK_STATE_STANDALONE
#include <cassert>
#define CHECK(x) assert(x)
#else
#define CHECK(x) VERIFY_IS_TRUE(x)
#endif
using namespace agent_dock;
static SessionView Running()
{
    SessionView r;
    r.instance = InstanceKey{ L"instance", 2 };
    r.status.phase = InstancePhase::Running;
    return r;
}
static void ExitedReturnsInactiveAndOldGenerationCannotChangeCurrent()
{
    auto r = Running();
    CHECK(!ApplyHostEvent(r, { HostEventKind::Exited, { L"instance", 1 }, 1 }));
    CHECK(r.status.phase == InstancePhase::Running);
    CHECK(ApplyHostEvent(r, { HostEventKind::Exited, { L"instance", 2 }, 1 }));
    CHECK(ProjectIcon(r.status) == SessionIcon::Inactive);
}
static void BusyRequiresVerifiedCliEvent()
{
    auto r = Running();
    CliEvent e{ CliEventKind::WorkStarted, { L"instance", 1 }, 1, true };
    CHECK(!ApplyCliEvent(r, e));
    e.instance.generation = 2;
    e.sourceVerified = false;
    CHECK(!ApplyCliEvent(r, e));
    CHECK(r.lastCliSequence == 0);
    e.sourceVerified = true;
    CHECK(ApplyCliEvent(r, e));
    CHECK(ProjectIcon(r.status) == SessionIcon::Busy);
}
static void SelectionDoesNotAffectStatusIcon()
{
    auto r = Running();
    WorkbenchSnapshot s;
    const auto icon = ProjectIcon(r.status);
    s.selectedSession = r.key;
    CHECK(ProjectIcon(r.status) == icon);
    s.selectedSession.reset();
    CHECK(ProjectIcon(r.status) == icon);
}
static void IdentitySequenceAndExitReset()
{
    auto r = Running();
    CHECK(!ApplyCliEvent(r, { CliEventKind::WorkStarted, { L"other", 2 }, 1, true }));
    auto missing = r;
    missing.instance.reset();
    CHECK(!ApplyHostEvent(missing, { HostEventKind::Opened, { L"instance", 2 }, 1 }));
    CHECK(ApplyCliEvent(r, { CliEventKind::WorkStarted, { L"instance", 2 }, 2, true }));
    CHECK(!ApplyCliEvent(r, { CliEventKind::WorkFinished, { L"instance", 2 }, 2, true }));
    CHECK(!ApplyCliEvent(r, { CliEventKind::WorkFinished, { L"instance", 2 }, 1, true }));
    CHECK(ApplyHostEvent(r, { HostEventKind::Exited, { L"instance", 2 }, 3 }));
    CHECK(r.status.work == WorkPhase::Unknown);
    CHECK(!ApplyCliEvent(r, { CliEventKind::WorkStarted, { L"instance", 2 }, 4, true }));
    CHECK(!ApplyHostEvent(r, { HostEventKind::Opened, { L"instance", 2 }, 2 }));
}
static void BindingAndTerminalStateAreStable()
{
    auto r = Running();
    r.name = L"valid";
    CHECK(!ApplyCliEvent(r, { CliEventKind::NativeBound, { L"instance", 2 }, 1, true }));
    CHECK(r.lastCliSequence == 0);
    CHECK(ApplyCliEvent(r, { CliEventKind::NativeBound, { L"instance", 2 }, 1, true, L"native" }));
    CHECK(!ApplyCliEvent(r, { CliEventKind::NativeBound, { L"instance", 2 }, 2, true, L"other" }));
    CHECK(ApplyCliEvent(r, { CliEventKind::NativeBound, { L"instance", 2 }, 2, true, L"native" }));
    CHECK(!ApplyCliEvent(r, { CliEventKind::TitleChanged, { L"instance", 2 }, 3, true }));
    CHECK(r.name == L"valid");
    CHECK(ApplyHostEvent(r, { HostEventKind::Exited, { L"instance", 2 }, 1 }));
    CHECK(!ApplyHostEvent(r, { HostEventKind::Opened, { L"instance", 2 }, 2 }));
    r.status.phase = InstancePhase::Failed;
    CHECK(!ApplyHostEvent(r, { HostEventKind::Opened, { L"instance", 2 }, 2 }));
}
static void ExpectedNativeIdentityCannotBeRebound()
{
    auto r = Running();
    r.nativeId = L"expected";
    CHECK(!ApplyCliEvent(r, { CliEventKind::NativeBound, { L"instance", 2 }, 1, true, L"other" }));
    CHECK(r.nativeId == L"expected");
    CHECK(!r.status.nativeBound);
    CHECK(r.lastCliSequence == 0);
    CHECK(ApplyCliEvent(r, { CliEventKind::NativeBound, { L"instance", 2 }, 1, true, L"expected" }));
    CHECK(r.status.nativeBound);
    CHECK(r.lastCliSequence == 1);
}
static void OpenedPreservesVerifiedBusyAcrossEventStreams()
{
    auto r = Running();
    r.status.phase = InstancePhase::Opening;
    CHECK(ApplyCliEvent(r, { CliEventKind::WorkStarted, { L"instance", 2 }, 1, true }));
    CHECK(ApplyHostEvent(r, { HostEventKind::Opened, { L"instance", 2 }, 1 }));
    CHECK(r.status.work == WorkPhase::Busy);
    CHECK(ProjectIcon(r.status) == SessionIcon::Busy);
    CHECK(ApplyHostEvent(r, { HostEventKind::Opened, { L"instance", 2 }, 2 }));
    CHECK(r.status.work == WorkPhase::Busy);
    CHECK(ProjectIcon(r.status) == SessionIcon::Busy);
    CHECK(r.lastHostSequence == 2);
    CHECK(r.lastCliSequence == 1);
}
#ifdef DOCK_STATE_STANDALONE
int main()
{
    ExpectedNativeIdentityCannotBeRebound();
    OpenedPreservesVerifiedBusyAcrossEventStreams();
    BindingAndTerminalStateAreStable();
    ExitedReturnsInactiveAndOldGenerationCannotChangeCurrent();
    BusyRequiresVerifiedCliEvent();
    SelectionDoesNotAffectStatusIcon();
    IdentitySequenceAndExitReset();
}
#else
namespace TerminalAppLocalTests
{
    class DockSessionStateTests
    {
        TEST_CLASS(DockSessionStateTests);
        // 保留可信启动知识，不从普通 Exited 捏造启动，也不接纳旧代次事实。
        // Returns: 无。Raises: 断言失败。
        TEST_METHOD(StartupKnowledgeIsMonotonicAndGenerationScoped)
        {
            SessionView row;row.instance=InstanceKey{L"attempt",2};row.status.phase=InstancePhase::Opening;
            HostEvent failed{HostEventKind::OpenFailed,*row.instance,1};
            failed.startup=NativeStartup::Attempted;
            CHECK(ApplyHostEvent(row,failed));CHECK(!row.status.everOpened);
            CHECK(row.status.startup==NativeStartup::Attempted);
            auto stopped=HostEvent{HostEventKind::Exited,*row.instance,2};
            CHECK(ApplyHostEvent(row,stopped));CHECK(row.status.startup==NativeStartup::Attempted);
            stopped.instance.generation=1;stopped.sequence=3;stopped.startup=NativeStartup::Confirmed;
            CHECK(!ApplyHostEvent(row,stopped));CHECK(!row.status.everOpened);
            stopped.instance=*row.instance;CHECK(ApplyHostEvent(row,stopped));CHECK(row.status.everOpened);
            stopped.sequence=4;stopped.startup=NativeStartup::Attempted;CHECK(ApplyHostEvent(row,stopped));
            CHECK(row.status.startup==NativeStartup::Confirmed);
            SessionView unattempted;unattempted.instance=InstanceKey{L"not-started",1};
            CHECK(ApplyHostEvent(unattempted,{HostEventKind::Exited,*unattempted.instance,1}));
            CHECK(!unattempted.status.everOpened);CHECK(unattempted.status.startup==NativeStartup::NotAttempted);
        }
        TEST_METHOD(CancelledCloseRecordsNativeStartupWithoutOpenedEvent)
        {
            SessionView row;
            row.instance=InstanceKey{L"late",1};row.status.phase=InstancePhase::Closing;
            CHECK(ApplyHostEvent(row,{HostEventKind::CloseCancelled,*row.instance,1}));
            CHECK(row.status.phase==InstancePhase::Running);
            CHECK(row.status.everOpened);
            CHECK(ApplyHostEvent(row,{HostEventKind::Exited,*row.instance,2}));
            CHECK(row.status.everOpened);
            CHECK(!ApplyHostEvent(row,{HostEventKind::CloseCancelled,*row.instance,3}));
            CHECK(row.status.phase==InstancePhase::Exited);
        }
        TEST_METHOD(ExpectedNativeIdentityCannotBeRebound) { ::ExpectedNativeIdentityCannotBeRebound(); }
        TEST_METHOD(OpenedPreservesVerifiedBusyAcrossEventStreams) { ::OpenedPreservesVerifiedBusyAcrossEventStreams(); }
        TEST_METHOD(BindingAndTerminalStateAreStable) { ::BindingAndTerminalStateAreStable(); }
        TEST_METHOD(ExitedReturnsInactiveAndOldGenerationCannotChangeCurrent) { ::ExitedReturnsInactiveAndOldGenerationCannotChangeCurrent(); }
        TEST_METHOD(BusyRequiresVerifiedCliEvent) { ::BusyRequiresVerifiedCliEvent(); }
        TEST_METHOD(SelectionDoesNotAffectStatusIcon) { ::SelectionDoesNotAffectStatusIcon(); }
        TEST_METHOD(IdentitySequenceAndExitReset) { ::IdentitySequenceAndExitReset(); }
    };
}
#endif

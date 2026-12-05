#include "DockSessionState.h"
namespace agent_dock
{
    namespace
    {
        bool Matches(const SessionView& row, const InstanceKey& key) { return row.instance && row.instance->id == key.id && row.instance->generation == key.generation; }
    }
    SessionIcon ProjectIcon(const SessionStatus& s) noexcept
    {
        switch (s.phase)
        {
        case InstancePhase::Failed:
            return SessionIcon::Error;
        case InstancePhase::Opening:
            return SessionIcon::Starting;
        case InstancePhase::Closing:
            return SessionIcon::Closing;
        case InstancePhase::Running:
            return s.work == WorkPhase::Busy ? SessionIcon::Busy : SessionIcon::Active;
        default:
            return SessionIcon::Inactive;
        }
    }
    bool ApplyHostEvent(SessionView& row, const HostEvent& event)
    {
        if (!Matches(row, event.instance) || event.sequence <= row.lastHostSequence)
            return false;
        switch (event.kind)
        {
        case HostEventKind::Opened:
            if (row.status.phase != InstancePhase::Opening && row.status.phase != InstancePhase::Running)
                return false;
            row.status.phase = InstancePhase::Running;
            row.status.everOpened = true;
            row.status.startup = NativeStartup::Confirmed;
            break;
        case HostEventKind::Exited:
            row.status.phase = InstancePhase::Exited;
            row.status.work = WorkPhase::Unknown;
            break;
        case HostEventKind::OpenFailed:
            row.status.phase = InstancePhase::Failed;
            row.status.work = WorkPhase::Unknown;
            break;
        case HostEventKind::CloseCancelled:
            if (row.status.phase != InstancePhase::Closing)
                return false;
            row.status.phase = InstancePhase::Running;
            row.status.everOpened = true;
            row.status.startup = NativeStartup::Confirmed;
            break;
        case HostEventKind::Focused:
        case HostEventKind::Transferred:
            break;
        default:
            return false;
        }
        if (event.startup == NativeStartup::Confirmed)
        {
            row.status.startup = NativeStartup::Confirmed;
            row.status.everOpened = true;
        }
        else if (event.startup == NativeStartup::Attempted && row.status.startup == NativeStartup::NotAttempted)
            row.status.startup = NativeStartup::Attempted;
        row.lastHostSequence = event.sequence;
        return true;
    }
    bool ApplyCliEvent(SessionView& row, const CliEvent& event)
    {
        if (!Matches(row, event.instance) || !event.sourceVerified || event.sequence <= row.lastCliSequence || (row.status.phase != InstancePhase::Running && row.status.phase != InstancePhase::Opening))
            return false;
        switch (event.kind)
        {
        case CliEventKind::NativeBound:
            if (event.nativeId.empty() || (!row.nativeId.empty() && row.nativeId != event.nativeId))
                return false;
            row.nativeId = event.nativeId;
            row.status.nativeBound = true;
            break;
        case CliEventKind::TitleChanged:
            if (event.title.empty())
                return false;
            row.name = event.title;
            break;
        case CliEventKind::WorkStarted:
            row.status.work = WorkPhase::Busy;
            break;
        case CliEventKind::WorkFinished:
            row.status.work = WorkPhase::Idle;
            break;
        default:
            return false;
        }
        row.lastCliSequence = event.sequence;
        return true;
    }
}

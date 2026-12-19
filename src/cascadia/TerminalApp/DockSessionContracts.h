#pragma once
#include "DockTypes.h"
#include <cstdint>
#include <map>
#include <optional>
#include <vector>
namespace agent_dock
{
    enum class TerminalPurpose
    {
        AgentSession,
        NativeTerminal,
        AgentBootstrap
    };
    enum class InstancePhase
    {
        Absent,
        Opening,
        Running,
        Closing,
        Exited,
        Failed
    };
    enum class WorkPhase
    {
        Unknown,
        Idle,
        Busy
    };
    enum class SessionIcon
    {
        Inactive,
        Starting,
        Active,
        Busy,
        Closing,
        Error
    };
    enum class SessionAction
    {
        AddAgent,
        Create,
        Activate,
        Close,
        RemoveAgent,
        Refresh,
        AddWorkspace,
        RenameWorkspace,
        RemoveWorkspace,
        PinWorkspace,
        PinSession,
        UnpinSession,
        UnpinWorkspace,
        RenameSession,
        FocusRunning,
        ReorderClients,
        MoveWorkspace
    };
    enum class HostEventKind
    {
        Opened,
        Focused,
        FocusAcknowledged,
        Exited,
        OpenFailed,
        Transferred,
        CloseCancelled
        , OperationFailed
    };
    enum class CliEventKind
    {
        NativeBound,
        TitleChanged,
        WorkStarted,
        WorkFinished
    };
    struct SessionKey
    {
        std::wstring workspaceId, agentId, appSessionId;
    };
    struct InstanceKey
    {
        std::wstring id;
        uint64_t generation;
    };
    struct OperationContext
    {
        std::wstring operationId;
        SessionKey target;
        uint64_t originWindowId{};
        bool foregroundRequested{};
    };
    struct AgentRegistration
    {
        AgentKind kind;
        std::wstring configuredClientPath;
        bool skipProbe{};
        std::wstring verifiedVersion;
    };
    struct WorkspaceRegistration
    {
        std::wstring path, name;
    };
    struct WorkspaceMove
    {
        std::wstring anchor;
        bool after{};
        bool pinned{};
        bool operator==(const WorkspaceMove&) const = default;
    };
    struct SessionCommand
    {
        SessionAction action;
        OperationContext context;
        std::optional<AgentRegistration> registration;
        std::optional<WorkspaceRegistration> workspace;
        std::wstring sessionTitle;
        std::vector<std::wstring> orderedClientIds;
        std::optional<WorkspaceMove> workspaceMove;
    };
    // 原生启动知识：已调用后端但未证实结果时，不能假定进程从未启动。
    enum class NativeStartup
    {
        NotAttempted,
        Attempted,
        Confirmed
    };
    struct SessionStatus
    {
        InstancePhase phase{ InstancePhase::Absent };
        WorkPhase work{ WorkPhase::Unknown };
        bool everOpened{}, pendingPersistence{}, nativeBound{};
        NativeStartup startup{ NativeStartup::NotAttempted };
    };
    struct OperationError
    {
        std::wstring code, stage, message;
        bool retryable{};
    };
    struct OperationResult
    {
        OperationContext context;
        bool ok{};
        std::optional<OperationError> error;
    };
    struct SessionView
    {
        SessionKey key;
        std::wstring name, nativeId;
        std::optional<InstanceKey> instance;
        SessionStatus status;
        uint64_t lastHostSequence{}, lastCliSequence{};
        std::optional<OperationError> sourceError;
        // 仅发布固定分类的操作错误；不携带异常文本、启动参数或环境变量。
        std::optional<OperationError> operationError;
        uint64_t openedOrder{};
        std::wstring openingOperationId;
        uint64_t pinOrder{}, activityTime{};
        // 由宿主登记的终端归属，旧项目会话默认为空。
        std::wstring owner;
    };
    struct AgentView
    {
        std::wstring workspaceId, agentId, name;
        std::vector<SessionView> sessions;
        AgentKind kind{AgentKind::Codex};
    };
    struct WorkspaceView
    {
        std::wstring id, name, path;
        std::vector<AgentView> agents;
        bool pinned{};
    };
    enum class WorkbenchModelPhase
    {
        Loading,
        Ready,
        Failed
    };
    struct WorkbenchSnapshot
    {
        uint64_t revision{};
        std::vector<WorkspaceView> workspaces;
        std::optional<SessionKey> selectedSession;
        std::wstring selectedWorkspaceId;
        // 服务初始化状态独立于业务会话状态；Controller 的快照已准备就绪。
        WorkbenchModelPhase modelPhase{ WorkbenchModelPhase::Ready };
        std::optional<OperationError> modelError;
        // Bot 启动入口只取启用且已在本机配置的原生 CLI，按类型去重。
        std::map<std::wstring, std::wstring> botExecutables;
    };
    // 不可写的 UI 查询投影，不持有 Store 或文件路径。
    struct DockReadView
    {
        WorkbenchSnapshot value;
        explicit DockReadView(WorkbenchSnapshot snapshot) : value(std::move(snapshot)) {}
        // 返回窗口快照中的项目。Returns: 内存副本。
        std::vector<Workspace> Workspaces() const
        {
            std::vector<Workspace> result;
            for (const auto& w : value.workspaces) result.push_back({w.id, w.name, w.path, w.pinned});
            return result;
        }
        // 查询固定项目的 Agent。Args: id 为项目身份。Returns: 只读显示数据。
        std::vector<Client> Clients(const std::wstring& id) const
        {
            std::vector<Client> result;
            for (const auto& w : value.workspaces) if (w.id == id)
                for (const auto& a : w.agents) result.push_back({a.agentId, w.id, {}, {}, a.kind});
            return result;
        }
        // 查询固定项目的会话。Args: id 为项目身份。Returns: 只读显示数据。
        std::vector<Session> Sessions(const std::wstring& id) const
        {
            std::vector<Session> result;
            for (const auto& w : value.workspaces) if (w.id == id)
                for (const auto& a : w.agents) for (const auto& s : a.sessions) {
                    const auto phase = s.status.phase;
                    const auto state = phase == InstancePhase::Running ? SessionState::Running :
                        phase == InstancePhase::Opening ? SessionState::Starting :
                        phase == InstancePhase::Failed ? SessionState::Failed : SessionState::Exited;
                    result.push_back({s.key.appSessionId, w.id, a.agentId, s.name, s.nativeId, state, false});
                }
            return result;
        }
    };
    struct HostEvent
    {
        HostEventKind kind;
        InstanceKey instance;
        uint64_t sequence{};
        std::wstring operationId;
        std::optional<OperationError> error;
        uint64_t ownerWindowId{};
        NativeStartup startup{ NativeStartup::NotAttempted };
    };
    struct CliEvent
    {
        CliEventKind kind;
        InstanceKey instance;
        uint64_t sequence{};
        bool sourceVerified{};
        std::wstring nativeId, title;
    };
}

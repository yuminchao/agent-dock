#pragma once
#include "DockStore.h"
#include "DockTerminalHost.h"
namespace agent_dock
{
    struct CodexChatRegistration
    {
        Workspace workspace;
        Client client;
        Session session;
        InstanceKey instance;
    };
    class DockTerminalContextRegistry;
    struct TerminalCaptureCallbacks;
    struct SessionControllerPorts
    {
        std::function<bool(AgentKind)> agentEnabled;
        std::function<void(ClientRequest, std::function<void(ProbeReply)>)> probe;
        std::function<void(PrepareRequest, Client, Workspace, std::function<void(PrepareReply)>)> prepare;
        std::function<void(CatalogRequest, std::function<void(CatalogPage)>)> list;
        std::function<bool(TerminalOpenRequest)> open;
        std::function<bool(InstanceKey, OperationContext)> focus;
        std::function<void(InstanceKey, OperationContext)> close;
        std::function<void(InstanceKey)> retire;
        std::function<void(std::wstring)> discard;
        std::function<void(uint64_t)> clearFocus;
        std::function<void(const DockStore&)> save;
        std::function<std::function<void()>(std::function<void(HostEvent)>)> subscribe;
        // 仅在登记提交前核验来源，具体窗口/取消权威由服务实现。
        std::function<bool(const OperationContext&)> canRegisterSource;
        std::function<void(CatalogRequest, std::wstring, std::wstring, std::function<void(std::optional<OperationError>)>)> rename;
    };
    class DockSessionController
    {
    public:
        // 创建协调器。Args: store 专有登记，ports 外部端口，worker 串行后台队列。Raises: 无效参数。
        DockSessionController(std::shared_ptr<DockStore> store, SessionControllerPorts ports, CliScheduler worker);
        // 连接生产资源。Args: root 私有资源目录；captures 附加固定 operation/instance 的授权来源订阅；其余为共享服务。Raises: 分配异常。
        DockSessionController(std::shared_ptr<DockStore> store, std::shared_ptr<DockCliRuntime> runtime, std::shared_ptr<DockTerminalHost> host, std::shared_ptr<DockTerminalContextRegistry> contexts, std::wstring root, CliScheduler worker, std::function<TerminalCaptureCallbacks(OperationContext, InstanceKey)> captures = {}, std::function<bool(const OperationContext&)> canRegisterSource = {}, std::function<bool(AgentKind)> agentEnabled = {});
        // 解除事件订阅。Returns: 无。
        ~DockSessionController();
        DockSessionController(const DockSessionController&) = delete;
        DockSessionController& operator=(const DockSessionController&) = delete;
        // 异步提交固定来源。Args: command 请求，done 至多一次完成回调。Returns: 立即返回。
        void Submit(SessionCommand command, std::function<void(OperationResult)> done = {});
        // 预留 Codex Chat 的新一代实例。Args: key 为会话来源，done 接收登记或失败。Returns: 立即返回。
        void ReserveCodexChat(SessionKey key, std::function<void(std::optional<CodexChatRegistration>)> done);
        // 保存该代次的原生线程和记忆收据。Args: registration 为预留实例，nativeId 和 receipt 为确认事实，done 接收保存状态。Returns: 立即返回。
        void SaveCodexChat(CodexChatRegistration registration, std::wstring nativeId, std::string receipt, std::function<void(bool)> done);
        // 结束该代次并发布状态。Args: registration 为预留实例，failed 表示驱动失败。Returns: 立即返回。
        void FinishCodexChat(CodexChatRegistration registration, bool failed);
        // 查询窗口内存快照。Args: window 窗口。Returns: 快照，无磁盘副作用。
        WorkbenchSnapshot ReadSnapshot(uint64_t window) const;
        // 在服务启动队列读取已保存的项目和会话。Returns: 目录扫描前的登记快照。
        std::vector<WorkspaceView> ReadStartupWorkspaces();
        // 选择项目视图。Args: window/workspace 来源。Returns: 不执行终端动作。
        void SelectWorkspaceView(uint64_t window, std::wstring workspace);
        void SelectAgentView(uint64_t window, std::wstring workspace, std::wstring agent);
        // 只读枚举登记范围，不创建或激活终端。Args: workspace 为空扫描全部项目；window 为来源窗口。Returns: 异步目录投影。
        void RefreshCatalog(uint64_t window, std::wstring workspace = {});
        void RefreshSelectedCatalog(uint64_t window, std::function<bool()> isCurrent = {});
        // 重试字段持久化。Returns: 不重复启动。
        void RetryPersistence();
        // 接纳宿主已核验来源；不得直接连接 UI 或未授权 JSON。Args: key 固定来源，event 精确代次。Returns: 异步处理。
        void ObserveSource(SessionKey key, CliEvent event);
        // 订阅窗口快照。Args: deliver 窗口队列，callback 接收器。Returns: 解除函数。
        std::function<void()> Subscribe(uint64_t window, CliScheduler deliver, std::function<void(WorkbenchSnapshot)> callback);

    private:
        struct State;
        std::shared_ptr<State> _state;
        std::function<void()> _unsubscribe;
    };
}

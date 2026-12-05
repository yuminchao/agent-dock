#pragma once
#include "DockSessionController.h"
#include "DockPageTerminalBackend.h"
#include "DockAgentBootstrap.h"

namespace agent_dock
{
    enum class BootstrapReuseResult { MaintenanceRequired, Submitted, SourceGone, RegistrationFailed };
    struct WorkbenchRoots { std::wstring runtime, privateRoot; };
    // 端点只保存弱 UI 回调，执行结果必须来自真实维护终端的控制文件。
    struct BootstrapEndpoint
    {
        std::function<bool(std::function<void()>)> dispatch;
        std::function<void(BootstrapExecution, CancelToken, std::function<void(std::string)>)> run;
        std::function<void(BootstrapView)> changed;
        std::function<void()> focus;
    };
    // 订阅句柄只包含纯 C++ 取消令牌，析构不关闭终端。
    struct WorkbenchSubscription
    {
        std::shared_ptr<std::atomic_bool> active{std::make_shared<std::atomic_bool>(true)};
        std::function<void()> release;
        ~WorkbenchSubscription() { active->store(false); if(release)release(); }
    };
    class DockWorkbenchServices
    {
    public:
        // 获取进程唯一服务；首次调用只建立队列，不读取模型。Returns: 共享服务。Raises: 路径或分配异常。
        static std::shared_ptr<DockWorkbenchServices> Shared();
        // 创建隔离服务。Args: roots 为发行和私有根；worker 可注入受控队列。Returns: 独立服务。
        static std::shared_ptr<DockWorkbenchServices> Create(WorkbenchRoots roots, CliScheduler worker = {});
        // 获取同步建立的窗口路由，不等待模型。Returns: 共享路由。
        std::shared_ptr<DockPageTerminalBackend> Router() const;
        // 获取同步建立的终端宿主。Returns: 共享宿主。
        std::shared_ptr<DockTerminalHost> Host() const;
        // 获取固定来源注册表。Returns: 不含 XAML 引用的上下文集合。
        std::shared_ptr<DockTerminalContextRegistry> Contexts() const;
        // 读取进程启动时的登记。Returns: 不可修改的快照，加载中或加载失败时为空指针。
        std::shared_ptr<const std::vector<WorkspaceView>> StartupWorkspaces() const;
        // 获取运行时根目录与私有数据根目录（供交互式 .bat 检测弹窗定位脚本与结果文件）。
        std::wstring RuntimeRoot() const;
        std::wstring PrivateRoot() const;
        // 快捷添加 Agent：若已存在有效首次检测记录且入口文件仍在磁盘上，跳过检测直接添加；否则交由交互式检测弹窗。
        void TryQuickAddAgent(OperationContext source, AgentKind kind, std::function<void(BootstrapReuseResult, std::optional<OperationError>)> done);
        // 交互式 .bat 检测通过后写入首次检测记录并提交 AddAgent（若脚本未写结果文件则自动兜底 Probe）。
        void CompleteInteractiveBootstrap(OperationContext source, AgentKind kind, std::wstring detectedPath, std::wstring detectedVersion, std::function<void(BootstrapReuseResult, std::optional<OperationError>)> done);
        // 注册固定来源并启动只读检测。Args: source 为真实项目来源，endpoint 为弱 UI 端口。Returns: 异步投影。
        void BeginBootstrap(OperationContext source, AgentKind kind, std::wstring path, std::shared_ptr<BootstrapEndpoint> endpoint);
        // 记录只作为候选，真实轻量复检成功后向固定来源提交一次；失败交回首次维护流程。
        // Args: source/kind/path 为不可变请求；done 在服务队列交付。Returns: 立即返回。Raises: 无。
        void TryKnownBootstrap(OperationContext source, AgentKind kind, std::wstring path, std::function<void(BootstrapReuseResult, std::optional<OperationError>)> done);
        // 在共享串行队列执行维护操作。Args: action 只访问协调器，不捕获 XAML 强引用。Returns: 无。
        // 关闭固定来源，即使首次投影尚未到达也能取消。Args: source 为请求 ID。Returns: 无。
        void CancelBootstrap(std::wstring source);
        void BootstrapAction(std::function<void(DockAgentBootstrap&)> action);
        // 三种导航来源共用固定 key 入口，不依赖 UI 节点。Args: key/window/operation 为本次意图；done 是命令结果。
        void Activate(SessionKey key, uint64_t window, std::wstring operation, std::function<void(OperationResult)> done = {});
        // 提交 Agent 新建意图。Args: key 不要求 appSessionId；其余为来源身份。
        void CreateSession(SessionKey key, uint64_t window, std::wstring operation, std::function<void(OperationResult)> done = {});
        // 在工作台的控制队列预留 Codex Chat 会话。Args: key 为已登记来源，done 接收结果。Returns: 立即返回。
        void ReserveCodexChat(SessionKey key, std::function<void(std::optional<CodexChatRegistration>)> done);
        // 在控制队列记录绑定和记忆收据。Args: registration 为实例，nativeId/receipt 为确认值，done 接收结果。Returns: 立即返回。
        void SaveCodexChat(CodexChatRegistration registration, std::wstring nativeId, std::string receipt, std::function<void(bool)> done);
        // 在控制队列发布实例终态。Args: registration 为实例，failed 为异常退出标志。Returns: 立即返回。
        void FinishCodexChat(CodexChatRegistration registration, bool failed);
        // 提交明确命令；结果不会触发隐式导航。Args: command/done 为请求和完成通知。
        void Submit(SessionCommand command, std::function<void(OperationResult)> done = {});
        // 只切换项目视图，不打开终端。Args: window/workspace 为视图身份。
        void SelectWorkspaceView(uint64_t window, std::wstring workspace);
        void SelectAgentView(uint64_t window, std::wstring workspace, std::wstring agent);
        void SetCurrentWindow(uint64_t window);
        // 订阅加载状态及窗口快照，失败也经 deliver 交付；失败不创建空模型或保存文件。
        // Args: deliver 必须有序安全调度；callback 不得持有 Page 强引用。Returns: 取消句柄。
        std::shared_ptr<WorkbenchSubscription> Subscribe(uint64_t window, CliScheduler deliver, std::function<void(WorkbenchSnapshot)> callback);
    private:
        struct State;
        std::shared_ptr<State> _state;
    };
}

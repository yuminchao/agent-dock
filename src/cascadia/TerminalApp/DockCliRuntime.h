#pragma once
#include "DockSessionContracts.h"
#include <atomic>
#include <functional>
#include <memory>
#include <string_view>
#include <Windows.h>

namespace agent_dock
{
    struct CancelToken
    {
        std::shared_ptr<std::atomic_bool> cancelled{ std::make_shared<std::atomic_bool>(false) };
        void Cancel() const noexcept { cancelled->store(true); }
        bool IsCancelled() const noexcept { return cancelled->load(); }
    };
    struct ClientRequest
    {
        AgentKind kind{};
        std::wstring configuredPath;
    };
    struct CliCapabilities
    {
        bool listSessions{}, newSession{}, resumeExact{}, identityEvents{}, titleEvents{}, gracefulExit{};
    };
    struct ProbeReply
    {
        bool ok{};
        std::wstring configuredPath, resolvedExecutable, version;
        CliCapabilities capabilities;
        std::optional<OperationError> error;
    };
    struct CatalogRequest
    {
        ClientRequest client;
        std::wstring workspaceId, agentId, projectPath;
        std::optional<std::wstring> cursor, sourceRevision;
    };
    struct CatalogEntry
    {
        std::wstring nativeId, title, projectPath;
        bool isSubagent{};
        uint64_t createdAt{};
        uint64_t updatedAt{};
    };
    struct CatalogPage
    {
        bool ok{};
        std::wstring workspaceId, agentId;
        std::vector<CatalogEntry> entries;
        std::optional<std::wstring> nextCursor;
        bool complete{};
        std::wstring sourceRevision;
        std::vector<OperationError> errors;
        std::wstring requestId;
    };
    enum class PrepareMode
    {
        New,
        Resume
    };
    // 宿主公开定位符，不授予客户端访问权限；管道限定为本机 agent-dock 前缀。
    struct CliHostIntegration
    {
        uint32_t hostPid{};
        std::wstring eventPipe, memoryPipe;
    };
    struct PrepareRequest
    {
        ClientRequest client;
        OperationContext operation;
        InstanceKey instance;
        std::wstring projectPath;
        PrepareMode mode{};
        std::optional<std::wstring> nativeId;
        std::wstring privateResourceDirectory;
        std::optional<CliHostIntegration> hostIntegration;
    };
    struct PrepareReply
    {
        bool ok{};
        std::optional<std::wstring> launchPlanId;
        std::wstring configuredPath, resolvedExecutable, version, operationId;
        SessionKey session;
        InstanceKey instance;
        std::optional<OperationError> error;
    };
    struct ConsumedPlan
    {
        bool ok{};
        std::wstring launchPlanId, planPath, nodePath, runnerPath;
        std::wstring expectedNativeSessionId, nativeIdentityOrigin, version;
        OperationContext operation;
        InstanceKey instance;
        std::optional<OperationError> error;
    };
    struct CliProcessRequest
    {
        // executable 必须为绝对路径；script 可选，非空时必须为绝对路径，为空时仅拼接 executable 与 arguments。
        std::wstring executable, script, workingDirectory;
        std::string input;
        uint32_t timeoutMs{};
        // 可选的完整双 NUL 环境块；空值沿用既有进程继承语义。
        std::optional<std::vector<wchar_t>> environment;
        std::vector<std::wstring> arguments;
        // 后台轮询后续输入。空字符串表示等待，nullopt 表示关闭 stdin。
        std::function<std::optional<std::string>()> nextInput;
        // 在进程句柄有效期间逐行分发 stdout，行内容仅在调用期间有效。
        std::function<void(HANDLE, std::string_view)> onOutput;
    };
    struct InstallationRequest
    {
        ClientRequest client;
        std::wstring workspaceId, agentId, projectPath;
    };
    // 只读安装步骤；manual 仅供展示，argv 始终为独立参数，不是 shell 文本。
    struct InstallationStep
    {
        std::wstring tool, description;
        std::vector<std::wstring> argv;
    };
    // 用户确认前仅展示的安装策略，不携带业务身份或私有资源路径。
    struct InstallationStrategy
    {
        std::wstring title, officialSource, scope;
        std::vector<std::wstring> prerequisites;
        std::vector<InstallationStep> steps;
    };
    struct InstallationReply
    {
        bool ok{};
        std::optional<InstallationStrategy> strategy;
        std::optional<std::wstring> launchPlanId;
        std::optional<OperationError> error;
    };
    struct CliProcessReply
    {
        bool started{}, timedOut{}, cancelled{}, truncated{};
        uint32_t exitCode{}, error{};
        std::string standardOutput, standardError;
    };
    using CliProcessAdapter = std::function<CliProcessReply(const CliProcessRequest&, const CancelToken&)>;
    using CliScheduler = std::function<void(std::function<void()>)>;
    // 在后台执行受控 Node 子进程；独立收集标准输出和错误输出。
    // Args: request 为固定运行时与脚本路径、JSON 输入和总期限；cancel 为共享取消状态。
    // Returns: 真实进程结果；输出上限为每个请求合计 1 MiB。
    // Raises: 内存分配失败。
    CliProcessReply RunCliProcess(const CliProcessRequest& request, const CancelToken& cancel);
    // 复制当前用户环境并清除自有录制身份。Args: runtimeRoot 为可信发行根。Returns: 独立双 NUL 环境块。Raises: 配置无效或分配失败。
    std::vector<wchar_t> BootstrapEnvironment(const std::wstring& runtimeRoot);
    // 清理显式环境副本，不读取或更改全局环境。Args: runtimeRoot 为可信发行根，inherited 为父环境条目。Returns: 双 NUL 环境块。Raises: 无效配置或分配失败。
    std::vector<wchar_t> BootstrapEnvironment(const std::wstring& runtimeRoot, const std::vector<std::wstring>& inherited);

    class DockCliRuntime
    {
    public:
        // 创建独立后台运行时；结果只交给指定调度队列。
        // Args: runtimeRoot 为发行根目录；adapter 为可注入进程适配器；worker/results 为执行和回调调度器；catalogWorker 为可选的低优目录扫描调度器。
        // Returns: 不启动进程的运行时对象。
        // Raises: 无效调度器或内存分配失败。
        DockCliRuntime(std::wstring runtimeRoot, CliProcessAdapter adapter, CliScheduler worker, CliScheduler results, CliScheduler catalogWorker = {});
        // 使用生产进程适配器创建运行时；worker 必须异步调度到后台队列。
        // Args: runtimeRoot 为发行根目录；worker/results 为后台和结果调度器；catalogWorker 为可选的低优目录扫描调度器。
        // Returns: 不启动进程的运行时对象。
        DockCliRuntime(std::wstring runtimeRoot, CliScheduler worker, CliScheduler results, CliScheduler catalogWorker = {});
        // 只读检测客户端，不安装或登录。
        // Args: request 为客户端；cancel 为取消标志；callback 为至多一次完成回调。
        // Returns: 立即返回，结果在指定队列交付。
        void Probe(ClientRequest request, CancelToken cancel, std::function<void(ProbeReply)> callback) const;
        // 获取显式工作区范围内的一页目录。
        // Args: request 为目录范围和游标；cancel 为取消标志；callback 为完成回调。
        // Returns: 立即返回。
        void ListSessions(CatalogRequest request, CancelToken cancel, std::function<void(CatalogPage)> callback) const;
        // 通过原生 CLI 保存会话名称。
        // Args: request 为固定来源，nativeId/title 为原生会话 ID 和名称，callback 接收错误或成功。
        // Returns: 立即返回，完成通知在结果队列交付。
        void RenameSession(CatalogRequest request, std::wstring nativeId, std::wstring title, std::function<void(std::optional<OperationError>)> callback) const;
        // 准备新建或精确恢复计划，不启动交互终端。
        // Args: request 为完整业务身份和实例；cancel 为取消标志；callback 为完成回调。
        // Returns: 立即返回。
        void Prepare(PrepareRequest request, CancelToken cancel, std::function<void(PrepareReply)> callback) const;
        // 查询安装准备计划，不安装、不登录、不携带业务会话身份。
        // Args: request 为显式 bootstrap 范围；cancel 为取消标志；callback 为完成回调。
        // Returns: 立即返回，在结果队列交付类型化只读策略和确定性策略 ID 或错误。
        void InstallationPlan(InstallationRequest request, CancelToken cancel, std::function<void(InstallationReply)> callback) const;
        // 原子预留并检查已登记计划；未知或身份不符时不调用脚本。
        // Args: id 为计划标识，operation/instance 为固定拥有者，cancel 为取消状态，callback 为结果队列回调。
        // Returns: 立即返回；计划只允许消费一次。
        void ConsumePlan(std::wstring id, OperationContext operation, InstanceKey instance, CancelToken cancel, std::function<void(ConsumedPlan)> callback) const;
        // 丢弃已登记计划；未知 ID 不触碰任何文件。
        // Args: launchPlanId 为本运行时登记的计划标识。
        // Returns: 无。
        void DiscardPlan(const std::wstring& launchPlanId) const;

    private:
        struct State;
        std::shared_ptr<State> _state;
    };
}

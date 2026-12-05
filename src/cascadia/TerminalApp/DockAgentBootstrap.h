#pragma once
#include "DockCliRuntime.h"
#include <map>

namespace agent_dock
{
    enum class BootstrapPhase { Probing, NeedsConfirmation, Installing, ManualRequired, Ready, Failed, Cancelled };
    struct BootstrapSource
    {
        OperationContext operation;
        bool cancelled{}, submitted{};
        // 来源请求的不可变入口，与安装后更新的有效 shim 分离。
        std::wstring requestedClientPath;
    };
    struct BootstrapView
    {
        std::wstring id;
        uint64_t generation{};
        TerminalPurpose purpose{ TerminalPurpose::AgentBootstrap };
        ClientRequest client;
        BootstrapPhase phase{ BootstrapPhase::Probing };
        ProbeReply probe;
        std::optional<InstallationReply> installation;
        std::vector<BootstrapSource> sources;
    };
    struct BootstrapInstallReply { bool ok{}; std::wstring configuredPath; std::optional<OperationError> error; };
    struct BootstrapExecution
    {
        std::wstring nodePath, scriptPath, requestFile, privateDirectory, runtimeRoot;
        std::string requestJson, ownerJson, installationPlanId;
        std::vector<wchar_t> environment;
    };
    // 准备可供 ConPTY 直接执行的私有计划；argv 为 scriptPath、--request-file、requestFile。
    // Args: view 固定来源；operation 仅 probe/plan/install；root/parent 为发行与私有根。Returns: 独立 DTO。Raises: 资源或准备失败。
    BootstrapExecution PrepareBootstrapExecution(const BootstrapView& view, const std::wstring& root, const std::wstring& parent, const std::wstring& operation, const CancelToken& cancel);
    // 读取归属核验后的控制结果 JSON，不从 stdout 解析。Args: execution 为原始 DTO。Returns: JSON 文本。Raises: 伪结果或文件错误。
    std::string ReadBootstrapResult(const BootstrapExecution& execution);
    // 验证并清理该 DTO 资源。Args: execution 为原始 DTO。Returns: 是否清理成功；失败保留未核验文件。
    bool CleanupBootstrapExecution(const BootstrapExecution& execution);
    // 后台运行受控维护脚本。Args: view 为已确认快照，root 为发行目录，parent 为用户私有目录，cancel 为此任务取消。Returns: 安装结果，仍需 Probe。Raises: 无。
    BootstrapInstallReply RunBootstrapInstall(const BootstrapView& view, const std::wstring& root, const std::wstring& parent, const CancelToken& cancel);
    // 原子保存最小检测记录。Args: view 为检测结果，file 为宿主用户记录路径。Returns: 无。Raises: 文件或安全错误。
    void SaveBootstrapRecord(const BootstrapView& view, const std::wstring& file);
    struct BootstrapRecord
    {
        ClientRequest client;
        std::wstring requestedPath, resolvedExecutable, version;
        CliCapabilities capabilities;
    };
    // 读取当前用户保护的版本化记录；记录只允许发起真实复检，不授权安装。
    // Args: file 为私有记录，kind/path 为当前请求。Returns: 完整匹配候选或空。Raises: 无，坏记录降级首次维护。
    std::optional<BootstrapRecord> LoadBootstrapRecord(const std::wstring& file, AgentKind kind, const std::wstring& path) noexcept;
    // 比较真实复检的入口、版本和能力。Args: record 为候选，reply 为本次探测。Returns: 是否仍匹配。Raises: 无。
    bool MatchesBootstrapRecord(const BootstrapRecord& record, const ProbeReply& reply);
    struct BootstrapPorts
    {
        std::function<void(BootstrapView, CancelToken, std::function<void(ProbeReply)>)> probe;
        std::function<void(BootstrapView, CancelToken, std::function<void(InstallationReply)>)> plan;
        std::function<void(BootstrapView, CancelToken, std::function<void(BootstrapInstallReply)>)> install;
        std::function<bool(const OperationContext&)> sourceExists;
        std::function<void(SessionCommand)> submit;
        std::function<void(BootstrapView)> record;
        std::function<void(std::wstring)> focus;
    };
    // 仅在宿主串行队列调用；异步端口的回调也必须交回该队列。
    class DockAgentBootstrap
    {
    public:
        // 创建维护协调器。Args: ports 为受信任宿主端口。Returns: 无进程对象。Raises: 无效端口。
        explicit DockAgentBootstrap(BootstrapPorts ports);
        // 结束全部自有维护任务。Returns: 无。Raises: 无。
        ~DockAgentBootstrap();
        // 固定来源加入同类型维护。Args: source 只含真实工作区，kind/path 为入口。Returns: task ID。Raises: 无效来源或入口冲突。
        std::wstring BeginAdd(OperationContext source, AgentKind kind, std::wstring configuredPath);
        // 仅确认当前代次的原策略。Args: id/hash/generation 为 UI 显示快照。Returns: 是否接受。Raises: 端口异常。
        bool ConfirmInstall(const std::wstring& id, const std::wstring& installationPlanId, uint64_t generation);
        // 显式复检同入口。Args: id 为任务。Returns: 是否接受。Raises: 端口异常。
        bool Reprobe(const std::wstring& id);
        // 提交既有 AddAgent 命令一次。Args: id/generation/source 为已就绪的固定来源。Returns: 是否提交。Raises: 端口异常。
        bool CompleteAdd(const std::wstring& id, uint64_t generation, const std::wstring& sourceOperationId);
        // 取消单一来源；最后来源撤销时才取消维护根进程。Args: id/source 为固定身份。Returns: 无。
        void Cancel(const std::wstring& id, const std::wstring& sourceOperationId);
        // 获取维护投影。Args: id 为 task。Returns: 副本或空。
        std::optional<BootstrapView> Read(const std::wstring& id) const;
        // 订阅维护变化。Args: callback 为串行队列接收器。Returns: 解除函数。
        std::function<void()> Subscribe(std::function<void(BootstrapView)> callback);
    private:
        struct State;
        std::shared_ptr<State> _state;
    };
}

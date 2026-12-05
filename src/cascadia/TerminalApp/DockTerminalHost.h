#pragma once
#include "DockCliRuntime.h"
#include <map>
#include <mutex>

namespace agent_dock
{
    struct TerminalOpenRequest
    {
        TerminalPurpose purpose{ TerminalPurpose::AgentSession };
        std::optional<SessionKey> session;
        InstanceKey instance;
        OperationContext operation;
        std::wstring launchPlanId, placement;
        uint64_t ownerWindowId{};
    };
    struct NativeTerminal
    {
        std::wstring terminalId;
        std::shared_ptr<void> holder;
    };
    struct TerminalBackend
    {
        std::function<void(TerminalOpenRequest, ConsumedPlan, std::function<void(std::optional<NativeTerminal>)>)> open;
        std::function<void(const NativeTerminal&, uint64_t, std::function<void(bool)>)> focus;
        std::function<void(const NativeTerminal&, std::function<void(bool)>)> close;
        std::function<void(const NativeTerminal&, uint64_t, const std::wstring&, std::function<void(bool)>)> transfer;
    };
    class DockTerminalHost
    {
    public:
        using Consumer = std::function<void(std::wstring, OperationContext, InstanceKey, CancelToken, std::function<void(ConsumedPlan)>)>;
        // 创建生产宿主。Args: runtime 为共享运行时，backend 为原生适配器，queue 为串行事件队列。Returns: 宿主。Raises: 分配异常。
        DockTerminalHost(std::shared_ptr<DockCliRuntime> runtime, TerminalBackend backend, CliScheduler queue);
        // 注入受控消费者。Args: consume/discard 为计划接口，backend 为原生适配器，queue 为串行队列。Returns: 宿主。Raises: 分配异常。
        DockTerminalHost(Consumer consume, std::function<void(std::wstring)> discard, TerminalBackend backend, CliScheduler queue);
        // 取消未完成创建并关闭存活终端。Args: 无。Returns: 无。Raises: 无。
        ~DockTerminalHost();
        DockTerminalHost(const DockTerminalHost&) = delete;
        DockTerminalHost& operator=(const DockTerminalHost&) = delete;
        // 创建或聚焦固定实例。Args: request 为完整来源。Returns: 身份是否接受。Raises: 适配器异常。
        bool Open(TerminalOpenRequest request);
        // 聚焦存活实例的原拥有窗口。Args: instance 为代次，operation 为本次操作。Returns: 是否接受异步聚焦；完成事件才表示实际成功。Raises: 调度异常。
        bool Focus(const InstanceKey& instance, OperationContext operation);
        // 重试已停止实例的登记计划清理。Args: instance 为精确代次。Returns: 是否允许重试。Raises: 无。
        // 接收原生焦点事实；不调用后端。Args: instance 为代次，actualWindow 为实际窗口。Returns: 无。Raises: 分配异常。
        void ObserveFocused(const InstanceKey& instance, uint64_t actualWindow);
        // 清除窗口焦点。Args: window 为窗口。Returns: 无。Raises: 无。
        void ObserveFocusCleared(uint64_t window);
        // 接纳原生菜单/拖拽已完成的迁移事实。Args: instance/source/target 为代次及真实窗口。Returns: 无。Raises: 无。
        void ObserveTransferred(const InstanceKey& instance, uint64_t source, uint64_t target);
        bool RetryCleanup(const InstanceKey& instance);
        // 关闭固定实例。Args: instance 为目标代次；operation 为可选本次关闭身份，省略时保留原入口兼容性。Returns: 无。Raises: 适配器异常。
        void Close(const InstanceKey& instance, std::optional<OperationContext> operation = {});
        // 接受原生退出。Args: instance 为目标代次。Returns: 无。Raises: 分配异常。
        void Exited(const InstanceKey& instance);
        // 关闭迁移孤儿后发布可恢复诊断和真实退出。Args: instance 为关闭代次。Returns: 无。Raises: 调度异常。
        void TransferAbandoned(const InstanceKey& instance);
        // 转移同一终端。Args: instance 为代次，window/placement 为目标。Returns: 是否接受异步转移；完成事件才表示实际成功。Raises: 调度异常。
        bool Transfer(const InstanceKey& instance, uint64_t window, std::wstring placement);
        // 订阅事件，返回解除函数。Args: callback 为接收器。Returns: 可重复调用的解除函数。Raises: 分配异常。
        std::function<void()> Subscribe(std::function<void(HostEvent)> callback);
    private:
        struct State;
        std::shared_ptr<State> _state;
    };
}

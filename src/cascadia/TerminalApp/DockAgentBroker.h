#pragma once
#include "DockMemoryHost.h"
#include <thread>
#include <Windows.h>
#include <wil/resource.h>

class DockAgentBrokerTests;

namespace agent_dock
{
    // 发布前后共享的撤销信号；issuance 只覆盖非阻塞 I/O 发起，不覆盖服务 RPC。
    struct DockAgentCancellation
    {
        wil::unique_handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        std::mutex issuance;
    };
    // 本机每会话工具端点；公开管道名不携带能力，身份来自可信 ConPTY 根进程。
    class SourceFrameTicket;
    class DockAgentBroker final
    {
    public:
        using FrameBegin = std::function<std::shared_ptr<SourceFrameTicket>(DWORD)>;
        using SnapshotCaptureHandler = std::function<Json::Value(const Json::Value&, DWORD, std::shared_ptr<SourceFrameTicket>)>;
        using CaptureHandler = std::function<Json::Value(const Json::Value&, DWORD)>;
        // 创建未启动端点。 Args: 无。 Returns: 实例。 Raises: 无。
        DockAgentBroker() = default;
        struct BotHistoryBinding
        {
            std::shared_ptr<DockHistoryHost> history;
            std::string agent;
            std::string nativeId;
            std::function<std::string()> verifiedNative;
        };
        // 立即撤销端点；后台状态在有界宿主调用完成后清理。 Args: 无。 Returns: 无。 Raises: 无。
        ~DockAgentBroker();
        // 启动命令构造前生成公开定位符；无需先注册能力。
        // Args: 无。 Returns: 随机管道名；生成失败为空。 Raises: 内存分配失败。
        static std::wstring NewPipeName();
        // 后台启动并立即复制真实 RootProcessHandle()；根句柄未就绪时返回 Unavailable，调用者可有限重试。
        // Args: host: 可信宿主；workspace: 宿主工作区；root: ConPTY 根进程句柄；publicPipeName: 预生成公开定位符或空；cancellation: 发布前后共享撤销状态或空。
        // Returns: 启动结果；PipeName 仅成功后有效。 Raises: 内存分配或线程创建失败。
        HistoryHostResult Start(std::shared_ptr<DockMemoryHost> host, const std::string& workspace, HANDLE root, const std::wstring& publicPipeName = {}, std::shared_ptr<DockAgentCancellation> cancellation = {}, CaptureHandler capture = {}, FrameBegin beginFrame = {}, SnapshotCaptureHandler snapshotCapture = {}, BotHistoryBinding botHistory = {});
        // 验证 Chat 驱动报告的子进程，再启动项目记忆端点。
        // Args: host 和 workspace 为宿主身份；driver 为已持有的驱动句柄；childPid 为报告的 App Server PID。
        // Returns: 端点启动结果。Raises: 内存分配或线程创建失败。
        HistoryHostResult StartForChild(std::shared_ptr<DockMemoryHost> host, const std::string& workspace, HANDLE driver, DWORD childPid);
        // 立即撤销端点并唤醒 I/O，后台有界清理；不终止终端根进程。
        // Args: 无。 Returns: 无。 Raises: 无。
        void Stop() noexcept;
        // 取得公开本机端点，不能作为认证秘密；只可与 Start/Stop 顺序调用。
        // Args: 无。 Returns: 完整管道名。 Raises: 内存分配失败。
        std::wstring PipeName() const;
        std::function<bool(const std::string&)> botReceiptHandler;
        std::function<bool(const std::string&)> receiptHandler;
    private:
        friend class ::DockAgentBrokerTests;
        std::function<void()> _beforeWriteForTest;
        struct State;
        std::shared_ptr<State> _state;
        std::thread _worker;
    };
}

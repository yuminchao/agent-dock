#pragma once
#include "DockHistoryHost.h"
#include <optional>
#include <map>
#include <tuple>
class DockMemoryHostTests;
namespace agent_dock
{
    enum class MemoryActor { User, Agent, Organizer };
    class DockMemoryHost;
    // 能力仅由可信 C++ 宿主构造，不提供 JSON 或字符串转换。
    class MemoryChannel final
    {
        friend class DockMemoryHost;
        struct Session { std::atomic<bool> active{true}; };
        std::shared_ptr<Session> _session;
        std::string _wire;
        struct PendingNotice { Json::Value request; ULONGLONG expires; };
        std::map<std::string, PendingNotice> _pending;
        std::map<std::tuple<std::string, std::string, std::string>, ULONGLONG> _delivered;
        std::string _workspace;
        MemoryActor _actor;
        std::atomic<bool> _active{true};
        // 固化实例和上下文。 Args: session/wire/workspace/actor: 可信绑定。 Returns: 能力。 Raises: 内存分配失败。
        MemoryChannel(std::shared_ptr<Session> session, std::string wire, std::string workspace, MemoryActor actor) : _session(std::move(session)), _wire(std::move(wire)), _workspace(std::move(workspace)), _actor(actor) {}
    };
    class MemoryTicket final
    {
        friend class DockMemoryHost;
        std::shared_ptr<MemoryChannel> _channel;
        std::string _wire;
        std::atomic<bool> _active{true};
        MemoryTicket(std::shared_ptr<MemoryChannel> channel, std::string wire) : _channel(std::move(channel)), _wire(std::move(wire)) {}
    };
    struct MemoryBindResult { HistoryHostResult result; std::shared_ptr<MemoryChannel> channel; };
    struct MemoryCaptureResult { HistoryHostResult result; std::shared_ptr<MemoryTicket> ticket; };
    // 仅可信窗口/适配器持有本实例；模型只能获得预绑定 Agent 能力和内层 RPC。
    class DockMemoryHost final
    {
    public:
        // 创建独立记忆宿主。 Args: 无。 Returns: 宿主。 Raises: 内存分配失败。
        DockMemoryHost() = default;
        // 终止 Job 并撤销能力。 Args: 无。 Returns: 无。 Raises: 无。
        ~DockMemoryHost();
        // 启动固定应用目录的 memory-service.exe；数据目录必须独立于历史目录且已创建。
        // Args: applicationDirectory: 可信应用目录；memoryRoot: 独立记忆根目录。
        // Returns: 启动结果。 Raises: 内存分配失败。
        HistoryHostResult Start(const std::wstring& applicationDirectory, const std::wstring& memoryRoot);
        // 并发撤销当前实例能力并终止服务。 Args: 无。 Returns: 无。 Raises: 无。
        void Stop() noexcept;
        // 从真实宿主身份建立不可重绑定能力；不得从模型 JSON 推导参数。
        // Args: workspace: 真实项目；actor: 可信身份。 Returns: 绑定结果。 Raises: 内存分配失败。
        MemoryBindResult Bind(const std::string& workspace, MemoryActor actor);
        // 发送内层 RPC，始终覆盖外层身份。
        // Args: channel: 预绑定能力；request: 内层 RPC；timeoutMs: 总期限。
        // Returns: 相关响应或固定错误。 Raises: 内存分配失败。
        HistoryHostResult Call(const std::shared_ptr<MemoryChannel>& channel, const Json::Value& request, unsigned timeoutMs = 10000);
        // 为原生开场准备快照。Args: channel 为宿主绑定，agent/native 为客户端及会话标识。
        // Returns: 仅开场正文或错误。Raises: 分配失败。
        HistoryHostResult PrepareOpening(const std::shared_ptr<MemoryChannel>& channel, const std::string& agent, const std::string& native, const std::string& turn = {});
        // 校验一次性回执。Args: channel 为本会话开场通道，receipt 为模型返回的随机值。
        // Returns: 是否确认。Raises: 分配失败。
        bool Receipt(const std::shared_ptr<MemoryChannel>& channel, const std::string& receipt);
        // 为 Organizer 当前输入采集一次性票据。
        // Args: channel: Organizer 能力。 Returns: 票据或错误。 Raises: 内存分配失败。
        MemoryCaptureResult Capture(const std::shared_ptr<MemoryChannel>& channel);
        // 提交读取前取得的原票据批次；Busy 仅允许同票同正文重试，不重新 capture。
        // Args: ticket: Organizer 原票；events: 固定事件与可信原生 UTC 时间。Returns: 逐条收据。Raises: 内存分配失败。
        HistoryHostResult IngestVerifiedCaptured(const std::shared_ptr<MemoryTicket>& ticket, const Json::Value& events);
        // 放弃未消费或 Busy 票据，不授予新世代。
        // Args: ticket: 原票。Returns: 清理结果。Raises: 内存分配失败。
        HistoryHostResult ReleaseCapture(const std::shared_ptr<MemoryTicket>& ticket);
        // 只读解析原稳定来源是否曾被接纳；不重新捕获或重投旧输入。
        // Args: channel: 当前同项目 Organizer；events: 原事件。Returns: KnownAdmitted/Excluded/Unknown。Raises: 内存分配失败。
        HistoryHostResult SourceReceipts(const std::shared_ptr<MemoryChannel>& channel,const Json::Value& events);
        // 单次提交采集输入；不得以新票重放旧输入。
        // Args: ticket: 原始票据；request: 内层 RPC；timeoutMs: 总期限。
        // Returns: 相关响应或固定错误。 Raises: 内存分配失败。
        HistoryHostResult CallCaptured(const std::shared_ptr<MemoryTicket>& ticket, const Json::Value& request, unsigned timeoutMs = 10000);
        // 撤销绑定及所属票据，即使服务释放失败也不可重用本地能力。
        // Args: channel: 原始能力。 Returns: 释放结果。 Raises: 内存分配失败。
        HistoryHostResult Release(const std::shared_ptr<MemoryChannel>& channel);
        // 读取模型公开设置；仅接受本宿主当前代的 User 能力，绝不返回凭据值。
        // Args: channel: User 能力。 Returns: 固定设置响应。 Raises: 内存分配失败。
        HistoryHostResult GetModelSettings(const std::shared_ptr<MemoryChannel>& channel);
        // 发布模型配置；空 key 明确清除凭据，保存本身不发送正文。
        // Args: channel: User 能力；endpoint/model/key: 用户输入；explicitAck: 云端授权。
        // Returns: 设置或业务错误，Timeout 表示结果未知。 Raises: 内存分配失败。
        HistoryHostResult ConfigureModel(const std::shared_ptr<MemoryChannel>& channel, const std::string& endpoint, const std::string& model, const std::string& key, bool explicitAck);
        // 读取真实整理状态。 Args: channel: User 能力。 Returns: 状态。 Raises: 内存分配失败。
        HistoryHostResult OrganizerStatus(const std::shared_ptr<MemoryChannel>& channel);
    private:
        friend class ::DockMemoryHostTests;
        std::function<std::optional<HistoryHostResult>(const Json::Value&)> _capturedFaultForTest;
        std::function<void()> _receiptReadForTest;
        // 核对本实例存活代及释放状态。 Args: channel: 能力。 Returns: 是否有效。 Raises: 无。
        bool Valid(const std::shared_ptr<MemoryChannel>& channel) const noexcept;
        // 持锁派发内层协议。 Args: channel/ticket: 能力；request: RPC；timeoutMs: 期限。
        // Returns: 相关响应。 Raises: 内存分配失败。
        HistoryHostResult Dispatch(const std::shared_ptr<MemoryChannel>& channel, const std::shared_ptr<MemoryTicket>& ticket, const Json::Value& request, unsigned timeoutMs);
        // 持锁验证管理能力及方法对应的唯一响应形状。
        // Args: channel: User 能力；envelope: 固定方法信封；status: 状态响应。
        // Returns: 管理响应或固定错误。 Raises: 内存分配失败。
        HistoryHostResult ModelManagement(const std::shared_ptr<MemoryChannel>& channel, Json::Value envelope, bool status);
        DockHistoryHost _transport;
        std::atomic<std::shared_ptr<MemoryChannel::Session>> _session;
        std::mutex _requests;
        unsigned long long _next{};
    };
}

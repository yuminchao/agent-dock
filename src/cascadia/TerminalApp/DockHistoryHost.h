#pragma once
#include <json/json.h>
#include <memory>
#include <mutex>
#include <atomic>
#include <functional>
#include "DockHistoryCancellation.h"
class DockHistoryHostTests;
#include <string>
namespace agent_dock
{
    enum class HistoryHostError { None, Busy, Unavailable, Timeout, InvalidFrame, Unauthorized, Cancelled };
    struct HistoryHostResult
    {
        HistoryHostError error{HistoryHostError::None};
        Json::Value response;
        std::wstring message;
        bool ok() const noexcept { return error == HistoryHostError::None; }
    };
    class DockHistoryHost
    {
    public:
        // 创建独立进程宿主。
        // Args: 无。 Returns: 新宿主。 Raises: 内存分配失败。
        DockHistoryHost() = default;
        // 结束受控进程，析构不等待请求锁。
        // Args: 无。 Returns: 无。 Raises: 无。
        ~DockHistoryHost();
        // 启动可信本机服务；调用方在后台调用，目录必须已存在。
        // Args: executable: 应用目录固定绝对路径；directory: 数据目录。
        // Returns: 明确启动结果。 Raises: 内存分配失败。
        HistoryHostResult Start(const std::wstring& executable, const std::wstring& directory);
        // 顺序发送完整管理请求，调用方必须先覆盖 workspace/client/session 授权绑定。
        // Args: request: 协议 JSON；timeoutMs: 1 至 10000 毫秒总期限。
        // Returns: 原始服务响应或固定传输错误，Timeout 表示结果未知。 Raises: 内存分配失败。
        HistoryHostResult Request(const Json::Value& request, unsigned timeoutMs = 10000);
        // 显式发送可取消只读查询；取消后仍校验并排空原响应。
        // Args: request: search/list_sessions/context；cancellation: 独占操作token；timeoutMs: 总期限。
        // Returns: 原响应或明确本地预取消。 Raises: 分配失败。
        HistoryHostResult RequestQuery(const Json::Value& request, const std::shared_ptr<HistoryQueryCancellation>& cancellation, unsigned timeoutMs = 10000);
        // 空闲时有界排空，在途请求则终止 Job；可与 Request 并发。
        // Args: 无。 Returns: 无。 Raises: 无。
        void Stop() noexcept;
        // 检查拥有的服务进程是否存活。
        // Args: 无。 Returns: 存活状态。 Raises: 无。
        bool IsRunning() const noexcept;
    private:
        friend class DockMemoryHost;
        // 在共用有界传输内核中校验指定协议响应；仅可信包装器可调用。
        // Args: request: 管理信封；timeoutMs: 总期限；validate: 响应契约。
        // Returns: 响应或固定传输错误。 Raises: 内存分配失败。
        HistoryHostResult ExchangeValidated(const Json::Value& request, unsigned timeoutMs, const std::function<bool(const Json::Value&)>& validate, const std::shared_ptr<HistoryQueryCancellation>& cancellation = {});
        friend class ::DockHistoryHostTests;
        // 仅供 friend 测试夹具接管管道，不建立生产服务入口。
        // Args: pipe: 转移所有权的本机管道句柄。 Returns: 无。 Raises: 内存分配失败。
        void AttachTestPipe(void* pipe);
        struct State;
        std::atomic<std::shared_ptr<State>> _state;
        std::mutex _requests;
        std::atomic<unsigned long long> _epoch{};
    };
}

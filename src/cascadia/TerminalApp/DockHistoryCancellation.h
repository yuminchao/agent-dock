#pragma once
#include <atomic>
#include <memory>
#include <string>
#include <wil/resource.h>
namespace agent_dock
{
    // 单操作独占的取消锁存；事件永不重置，调用者保持对象至响应排空。
    class HistoryQueryCancellation
    {
    public:
        // 创建当前用户及SYSTEM可访问的随机手动复位事件。
        // Args: 无。 Returns: token，系统失败为空。 Raises: 分配失败。
        static std::shared_ptr<HistoryQueryCancellation> Create();
        // 锁存本操作取消，不获取请求锁、不关闭传输。
        // Args: 无。 Returns: 无。 Raises: 无。
        void Cancel() noexcept
        {
            unsigned expected{};
            if (_state.compare_exchange_strong(expected, 1)) SetEvent(_event.get());
        }
        // 完成本操作；迟到取消不再设置事件。
        // Args: 无。 Returns: 无。 Raises: 无。
        void Complete() noexcept { unsigned expected{}; _state.compare_exchange_strong(expected, 2); }
        // 读取操作取消锁存。Args: 无。 Returns: 是否取消。 Raises: 无。
        bool IsCancelled() const noexcept { return _state.load() == 1; }
        // 获取仅供可信传输使用的事件名，不应记录日志。
        // Args: 无。 Returns: 名称。 Raises: 无。
        const std::wstring& EventName() const noexcept { return _name; }
    private:
        wil::unique_handle _event;
        std::wstring _name;
        std::atomic<unsigned> _state{};
    };
}

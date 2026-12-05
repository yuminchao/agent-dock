#pragma once
#include <cstdint>

namespace agent_dock
{
    // 单个 UI 内容包装器的关闭权限；拆离后身份仍稳定，但不再拥有共享描述。
    class DockPaneContentOwnership
    {
    public:
        explicit DockPaneContentOwnership(uint64_t id) noexcept : _id(id) {}
        // 真实 Detach 成功后撤销来源包装器的关闭权限。Args: 无。Returns: 无。Raises: 无。
        void Detached() noexcept { _detached = true; }
        // 查询稳定内容身份及当前清理权限。Args: 无。Returns: 身份/权限。Raises: 无。
        uint64_t ContentId() const noexcept { return _id; }
        bool OwnsContent() const noexcept { return !_detached && !_closed; }
        // 关闭包装器；共享描述仅由当前拥有者清理。Args: erase/close 为描述及控件清理。Returns: 无。Raises: 清理异常。
        template<typename Erase, typename CloseControl>
        void Close(Erase erase, CloseControl close)
        {
            if (_closed) return;
            if (!_detached) erase(_id);
            close();
            _closed = true;
        }
    private:
        uint64_t _id;
        bool _detached{}, _closed{};
    };

    // UI 线程专用三表事务；Tab 表中的 XAML 引用不会跨线程移动。
    struct DockPageTerminalOwnership
    {
        // 拆离并提交来源登记；提交失败清理自己的连接。Args: prepare/detach/commit/failed 为迁移步骤。Returns: 无。Raises: 步骤异常。
        template<typename Prepare, typename Detach, typename Commit, typename Failed>
        static void DetachPrepared(Prepare prepare, Detach detach, Commit commit, Failed failed)
        {
            auto prepared = prepare();
            detach();
            try { commit(prepared); }
            catch (...) { failed(prepared); throw; }
        }

        // 移除自身精确 content，保留其他内容。Args: id 及三个 UI 表。Returns: 无。Raises: 无。
        template<typename Tabs, typename Instances, typename Purposes>
        static void Erase(uint64_t id, Tabs& tabs, Instances& instances, Purposes& purposes) noexcept
        {
            tabs.erase(id);
            instances.erase(id);
            purposes.erase(id);
        }

        // 批量释放来源 Tab 的全部映射，逐内容执行退休判断。Args: tab、三个表及 beforeErase。Returns: 无。Raises: 回调异常。
        template<typename Tabs, typename Instances, typename Purposes, typename Tab, typename BeforeErase>
        static void ForgetTab(const Tab& tab, Tabs& tabs, Instances& instances, Purposes& purposes, BeforeErase beforeErase)
        {
            for (auto it = tabs.begin(); it != tabs.end();)
            {
                if (it->second != tab) { ++it; continue; }
                const auto id = it->first;
                beforeErase(id);
                ++it;
                Erase(id, tabs, instances, purposes);
            }
        }

        // 原子挂接三个 UI 表，任一步失败撤销本 content。Args: id、三个表及对应值。Returns: 无。Raises: 插入异常。
        template<typename Tabs, typename Instances, typename Purposes, typename Tab, typename Instance, typename Purpose>
        static void Attach(uint64_t id, Tabs& tabs, Instances& instances, Purposes& purposes,
                           const Tab& tab, const Instance& instance, const Purpose& purpose)
        {
            try
            {
                tabs.emplace(id, tab);
                instances.emplace(id, instance);
                purposes.emplace(id, purpose);
            }
            catch (...)
            {
                Erase(id, tabs, instances, purposes);
                throw;
            }
        }
    };
}

#pragma once
#include <cstdint>
#include <mutex>

namespace agent_dock::memory_ui
{
    // 在前台应用只读结果时非阻塞核对共享服务代，并在同一短锁内更新确认状态。
    // Args: gate: 共享服务锁；epoch: 受该锁保护的当前代；readEpoch: 结果所属代；
    // expectedEpoch: 用户已看到的快照代；sameSnapshot: 两次公开配置是否相同；
    // acknowledge: 是否明确确认；unknown/reviewed: 前台恢复状态。
    // Returns: 是否仍属于当前代；锁忙或过期时禁止确认。 Raises: 无。
    inline bool ApplyModelReview(std::mutex& gate, const uint64_t& epoch, uint64_t readEpoch,
        uint64_t expectedEpoch, bool sameSnapshot, bool acknowledge, bool& unknown, bool& reviewed)
    {
        std::unique_lock lock{gate,std::try_to_lock};
        if (!lock.owns_lock() || epoch!=readEpoch) {
            reviewed=false;
            if (acknowledge) unknown=true;
            return false;
        }
        reviewed=unknown;
        if (acknowledge && expectedEpoch==readEpoch && sameSnapshot) {
            unknown=false; reviewed=false;
        }
        return true;
    }
}

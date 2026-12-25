#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace agent_dock
{
    // 控制 Bot 历史同步失败时的指数退避与状态变化去重，避免 260ms 死循环刷屏。
    class BotPumpBackoff
    {
        uint32_t _consecutiveFailures{};
        int64_t _nextAttemptAtMs{};
        std::string _lastSteadyStatus;

    public:
        // 返回当前时间点是否处于失败退避期内，处于退避期时应跳过重复读取与上报。
        // Args: nowMs 为当前单调或 epoch 毫秒时间戳。Returns: 需要跳过返回 true。Raises: 无异常。
        bool ShouldSkip(int64_t nowMs) const noexcept
        {
            return _consecutiveFailures > 0 && nowMs < _nextAttemptAtMs;
        }

        // 记录一次同步失败并推进下次重试时间（500ms -> 1s -> 2s -> 5s -> 10s -> 30s 上限）。
        // Args: nowMs 为当前毫秒时间戳。Returns: 本次计算的退避毫秒数。Raises: 无异常。
        int64_t RecordFailure(int64_t nowMs) noexcept
        {
            static constexpr std::array<int64_t, 6> kScheduleMs{ 500, 1000, 2000, 5000, 10000, 30000 };
            const size_t idx = _consecutiveFailures < kScheduleMs.size() ? _consecutiveFailures : (kScheduleMs.size() - 1);
            const int64_t delay = kScheduleMs[idx];
            if (_consecutiveFailures < 1000)
            {
                ++_consecutiveFailures;
            }
            _nextAttemptAtMs = nowMs + delay;
            return delay;
        }

        // 记录同步恢复成功，清零退避计数。
        // Args: 无。Returns: 无。Raises: 无异常。
        void RecordSuccess() noexcept
        {
            _consecutiveFailures = 0;
            _nextAttemptAtMs = 0;
        }

        // 判断状态码是否需要对外上报；对连续相同的稳态/失败状态去重，事件型状态始终放行。
        // Args: status 为待上报状态字符串。Returns: 应上报返回 true。Raises: 分配异常。
        bool ShouldEmitStatus(std::string_view status)
        {
            if (status == "BotBusy" || status == "BotHistoryUnavailable" || status == "BotStored")
            {
                if (_lastSteadyStatus == status)
                {
                    return false;
                }
                _lastSteadyStatus.assign(status);
                return true;
            }
            _lastSteadyStatus.clear();
            return true;
        }

        uint32_t ConsecutiveFailures() const noexcept { return _consecutiveFailures; }
        int64_t NextAttemptAtMs() const noexcept { return _nextAttemptAtMs; }
    };
}

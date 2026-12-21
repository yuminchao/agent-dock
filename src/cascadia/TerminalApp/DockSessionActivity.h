#pragma once
#include <cstdint>
#include <mutex>
#include <optional>
#include <string_view>

namespace agent_dock
{
    // 统计终端输出片段中去除 ANSI/VT 控制序列与纯空白后的可见字符数，用于区分真实输出与光标/配色心跳帧。
    // Args: chunk 为原始终端输出片段。Returns: 可见非空白字符数量。Raises: 无。
    inline size_t CountVisibleOutputChars(std::wstring_view chunk) noexcept
    {
        enum class State { Ground, Escape, Csi, Osc, OscEscape, String, StringEscape };
        State state{ State::Ground };
        size_t visible{};
        for (const wchar_t ch : chunk)
        {
            switch (state)
            {
            case State::Ground:
                if (ch == 0x1B) state = State::Escape;
                else if (ch == 0x9B) state = State::Csi;
                else if (ch == 0x9D) state = State::Osc;
                else if (ch == 0x90 || ch == 0x98 || ch == 0x9E || ch == 0x9F) state = State::String;
                else if (ch > 0x20 && ch != 0x7F && (ch < 0x80 || ch >= 0xA0)) ++visible;
                break;
            case State::Escape:
                if (ch == L'[') state = State::Csi;
                else if (ch == L']') state = State::Osc;
                else if (ch == L'P' || ch == L'X' || ch == L'^' || ch == L'_') state = State::String;
                else if (ch >= 0x20 && ch <= 0x2F) { /* 中间字节，保持 Escape */ }
                else state = State::Ground;
                break;
            case State::Csi:
                if (ch >= 0x40 && ch <= 0x7E) state = State::Ground;
                else if (ch == 0x18 || ch == 0x1A) state = State::Ground;
                break;
            case State::Osc:
                if (ch == 0x07 || ch == 0x9C) state = State::Ground;
                else if (ch == 0x1B) state = State::OscEscape;
                break;
            case State::OscEscape:
                state = (ch == L'\\') ? State::Ground : State::Osc;
                break;
            case State::String:
                if (ch == 0x9C) state = State::Ground;
                else if (ch == 0x1B) state = State::StringEscape;
                break;
            case State::StringEscape:
                state = (ch == L'\\') ? State::Ground : State::String;
                break;
            }
        }
        return visible;
    }

    // 单个活跃会话的多源「工作中」状态机：融合结构化事件、OSC 9;4 进度与终端可见输出活跃度。
    class SessionActivityTracker
    {
    public:
        static constexpr uint64_t BurstWindowMs = 1200;
        static constexpr uint64_t IdleTimeoutMs = 2500;
        static constexpr size_t BurstMinFrames = 2;
        static constexpr size_t BurstMinChars = 24;

        // 更新结构化适配器上报的忙闲状态（P1 优先级）。
        // Args: busy 为 true 表示工作中，false 表示空闲，nullopt 表示无结构化状态。Returns: 综合后的最新 Busy 状态。
        bool SetStructuredBusy(std::optional<bool> busy)
        {
            std::lock_guard lock{ _gate };
            _structuredBusy = busy;
            return _IsBusyLocked();
        }

        // 更新终端 OSC 9;4 进度状态（P2 优先级）。
        // Args: busy 为是否处于非清除态进度。Returns: 综合后的最新 Busy 状态。
        bool SetProgressBusy(bool busy)
        {
            std::lock_guard lock{ _gate };
            _progressBusy = busy;
            return _IsBusyLocked();
        }

        // 消费一段终端原始输出并更新输出活跃度（P3 兜底）。
        // Args: chunk 为原始输出；nowMs 为单调毫秒时间戳。Returns: 综合后的最新 Busy 状态。
        bool OnOutput(std::wstring_view chunk, uint64_t nowMs)
        {
            const size_t chars = CountVisibleOutputChars(chunk);
            std::lock_guard lock{ _gate };
            if (chars == 0) return _IsBusyLocked();
            if (_outputBusy)
            {
                _lastOutputMs = nowMs;
                return _IsBusyLocked();
            }
            if (_windowStartMs == 0 || nowMs < _windowStartMs || nowMs - _windowStartMs > BurstWindowMs)
            {
                _windowStartMs = nowMs;
                _windowFrames = 0;
                _windowChars = 0;
            }
            ++_windowFrames;
            _windowChars += chars;
            if (_windowFrames >= BurstMinFrames || _windowChars >= BurstMinChars)
            {
                _outputBusy = true;
                _lastOutputMs = nowMs;
            }
            return _IsBusyLocked();
        }

        // 定期检查输出静默超时以自动回落空闲。
        // Args: nowMs 为当前单调毫秒时间戳。Returns: 综合后的最新 Busy 状态。
        bool OnTick(uint64_t nowMs)
        {
            std::lock_guard lock{ _gate };
            if (_outputBusy && nowMs >= _lastOutputMs && nowMs - _lastOutputMs >= IdleTimeoutMs)
            {
                _outputBusy = false;
                _windowStartMs = 0;
                _windowFrames = 0;
                _windowChars = 0;
            }
            return _IsBusyLocked();
        }

        // 是否需要定时器轮询输出静默回落。Returns: 当前是否处于输出推测忙碌态。
        bool NeedsIdleTimer() const
        {
            std::lock_guard lock{ _gate };
            return _outputBusy;
        }

        // 计算当前综合忙碌态：结构化明确态优先，其次 OSC 9;4 进度，再次输出活跃度。
        // Args: 无。Returns: 当前是否处于「工作中」。
        bool IsBusy() const
        {
            std::lock_guard lock{ _gate };
            return _IsBusyLocked();
        }

    private:
        bool _IsBusyLocked() const noexcept
        {
            if (_structuredBusy.has_value()) return *_structuredBusy;
            return _progressBusy || _outputBusy;
        }

        mutable std::mutex _gate;
        std::optional<bool> _structuredBusy;
        bool _progressBusy{};
        bool _outputBusy{};
        uint64_t _windowStartMs{};
        uint64_t _lastOutputMs{};
        size_t _windowFrames{};
        size_t _windowChars{};
    };
}

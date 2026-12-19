#pragma once
#include <atomic>
#include <json/json.h>
#include <stdexcept>

namespace agent_dock
{
    class BotActivity
    {
        std::atomic_uint64_t _generation{};
        std::atomic_uint64_t _pending{}, _lastCompleted{};
        std::atomic_bool _stored{};
    public:
        // 提交后等待原生记录，禁止旧的轮询结果重新开放切换。
        void Submitted() noexcept { ++_pending; Busy(); }
        // 标记来源变动并使旧交接失效。
        void Busy() noexcept { _stored = false; ++_generation; }
        // Args: sequence 为按原生记录顺序提交的历史序号，每个新序号最多解除一次等待。
        void Completed(uint64_t sequence) noexcept
        {
            auto last = _lastCompleted.load();
            do
            {
                if (sequence <= last) return;
            } while (!_lastCompleted.compare_exchange_weak(last, sequence));
            ++_generation;
            auto count = _pending.load();
            while (count && !_pending.compare_exchange_weak(count, count - 1)) {}
        }
        // 来源已读至完整轮次末尾。
        void Stored() noexcept { _stored = true; }
        // Returns: 当前无提交等待且已追平来源。
        bool Idle() const noexcept { return _stored && !_pending; }
        // Returns: 来源变动代数。
        uint64_t Generation() const noexcept { return _generation; }
        // Args: previous 为交接前代数。Returns: 仍然空闲且来源未变。
        bool Unchanged(uint64_t previous) const noexcept { return Idle() && previous == Generation(); }
    };

    class BotTurns
    {
        Json::Value _user;
        bool _started{};
    public:
        // Returns: 当前没有待完成轮次。
        bool Idle() const noexcept { return !_started && _user.isNull(); }

        // Args: row 为已绑定的记录，offset 为来源字节位置，agent/native 为宿主身份。
        // Returns: 完整轮次或空。Raises: 身份不一致或轮次缺失。
        Json::Value Accept(const Json::Value& row, uint64_t offset, const std::string& agent, const std::string& native)
        {
            std::string text, id = std::to_string(offset);
            bool user{};
            if (agent == "codex")
            {
                if (row["type"] != "event_msg") return {};
                const auto& event = row["payload"];
                if (event["type"] == "task_started") { _started = true; return {}; }
                if (event["type"] == "turn_aborted") { _started = false; _user = {}; return {}; }
                user = event["type"] == "user_message";
                if (!user && event["type"] != "task_complete") return {};
                text = event[user ? "message" : "last_agent_message"].asString();
            }
            else
            {
                if (agent != "claude-code") throw std::runtime_error{"Unsupported bot agent"};
                user = row["type"] == "user";
                if ((!user && row["type"] != "assistant") || row["isMeta"] == true || row["isSidechain"] == true ||
                    row["isCompactSummary"] == true || row.isMember("toolUseResult")) return {};
                if (row["sessionId"] != native) throw std::runtime_error{"Bot session mismatch"};
                const auto& message = row["message"];
                if (!user && message["stop_reason"] != "end_turn") return {};
                const auto& content = message["content"];
                if (content.isString()) text = content.asString();
                else for (const auto& part : content)
                {
                    if (part["type"] == "tool_result") return {};
                    if (part["type"] == "text") text += part["text"].asString();
                }
                id = row["uuid"].asString();
            }
            if (text.empty() || id.empty()) throw std::runtime_error{"Missing bot message"};
            Json::Value message;
            message["messageId"] = id;
            message["role"] = user ? "user" : "assistant";
            message["text"] = text;
            if (user)
            {
                if (!_user.isNull()) throw std::runtime_error{"Unfinished bot turn"};
                _user = std::move(message);
                return {};
            }
            if (_user.isNull()) throw std::runtime_error{"Missing bot prompt"};
            Json::Value params;
            params["agent"] = agent;
            params["nativeId"] = native;
            params["messages"].append(_user);
            params["messages"].append(message);
            _user = {};
            _started = false;
            return params;
        }
    };
}

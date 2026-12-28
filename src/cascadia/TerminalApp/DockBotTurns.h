#pragma once
#include "DockBotWorkspace.h"
#include <atomic>
#include <mutex>
#include <string_view>
#include <json/json.h>
#include <stdexcept>

namespace agent_dock
{
    // Args: position 是服务返回的进度，expected 是宿主快照位置。
    // Returns: 进度可无损转换为非负整数，且与宿主位置一致。
    inline bool MatchesBotPosition(const Json::Value& position, uint64_t expected)
    {
        return position.isUInt64() && position.asUInt64() == expected;
    }

    class BotActivity
    {
        mutable std::mutex _gate;
        uint64_t _generation{}, _pending{}, _lastCompleted{}, _lastAborted{};
        bool _stored{}, _draft{};
    public:
        // 提交后等待原生记录，禁止旧的轮询结果重新开放切换。
        void Submitted() noexcept
        {
            std::lock_guard lock{_gate};
            ++_pending;
            _draft = _stored = false;
            ++_generation;
        }
        // Args: text 是一次粘贴或字符输入，内嵌换行不代表提交。
        void Pasted(std::wstring_view text) noexcept
        {
            std::lock_guard lock{_gate};
            _draft |= !text.empty();
            ++_generation;
        }
        // 同一回车的按键与字符事件合并，任务中的审批回车不创建新轮次。
        void Entered() noexcept
        {
            std::lock_guard lock{_gate};
            if (!_draft) return;
            ++_pending;
            _draft = _stored = false;
            ++_generation;
        }
        // 原生轮次开始时认领一个提交，缺少键盘事件时以原生记录为准。
        void Started() noexcept
        {
            std::lock_guard lock{_gate};
            if (!_pending) ++_pending;
            _stored = false;
            ++_generation;
        }
        // 标记来源变动并使旧交接失效。
        void Busy() noexcept { std::lock_guard lock{_gate}; _stored = false; ++_generation; }
        // Args: sequence 为按原生记录顺序提交的历史序号，每个新序号最多解除一次等待。
        void Completed(uint64_t sequence) noexcept { Resolve(_lastCompleted, sequence); }
        // Args: end 为已提交的取消记录末尾位置，与历史序号分别去重。
        void Aborted(uint64_t end) noexcept { Resolve(_lastAborted, end); }
    private:
        // Args: watermark 为来源进度，sequence 为已确认的终止事件位置。
        void Resolve(uint64_t& watermark, uint64_t sequence) noexcept
        {
            std::lock_guard lock{_gate};
            if (sequence <= watermark) return;
            watermark = sequence;
            ++_generation;
            if (_pending) --_pending;
        }
    public:
        // 来源已读至完整轮次末尾。
        void Stored() noexcept { std::lock_guard lock{_gate}; _stored = true; }
        // Returns: 当前无提交等待且已追平来源。
        bool Idle() const noexcept { std::lock_guard lock{_gate}; return _stored && !_pending; }
        // Returns: 来源变动代数。
        uint64_t Generation() const noexcept { std::lock_guard lock{_gate}; return _generation; }
        // Args: previous 为交接前代数。Returns: 仍然空闲且来源未变。
        bool Unchanged(uint64_t previous) const noexcept
        {
            std::lock_guard lock{_gate};
            return _stored && !_pending && previous == _generation;
        }
    };

    class BotTurns
    {
        Json::Value _user;
        Json::Value _fallbackUser;
        std::string _turnId;
        bool _started{}, _aborted{};
    public:
        // Returns: 最近一条记录是否取消了正在处理的轮次。
        bool Aborted() const noexcept { return _aborted; }
        // Returns: 当前没有待完成轮次。
        bool Idle() const noexcept { return !_started && _user.isNull(); }

        // Args: row 为已绑定的记录，offset 为来源字节位置，agent/native 为宿主身份。
        // Returns: 完整轮次或空。Raises: 身份不一致或轮次缺失。
        Json::Value Accept(const Json::Value& row, uint64_t offset, const std::string& agent, const std::string& native)
        {
            _aborted = false;
            std::string text, id = std::to_string(offset);
            bool user{};
            if (agent == "codex")
            {
                if (row["type"] == "response_item")
                {
                    // 兼容新版 Codex（0.178+）：部分轮次仅在 response_item(role=user) 写入用户输入，不发 event_msg/user_message。
                    const auto& payload = row["payload"];
                    if (payload.isObject() && payload["type"] == "message" && payload["role"] == "user" && payload["content"].isArray())
                    {
                        std::string candidate;
                        for (const auto& part : payload["content"])
                        {
                            if (part.isObject() && part["type"] == "input_text" && part["text"].isString())
                            {
                                if (!candidate.empty()) candidate.push_back('\n');
                                candidate += part["text"].asString();
                            }
                        }
                        if (!candidate.empty())
                        {
                            Json::Value fallback;
                            fallback["messageId"] = payload["id"].isString() && !payload["id"].asString().empty()
                                ? payload["id"].asString()
                                : id;
                            fallback["role"] = "user";
                            fallback["text"] = std::move(candidate);
                            _fallbackUser = std::move(fallback);
                        }
                    }
                    return {};
                }
                if (row["type"] != "event_msg") return {};
                const auto& event = row["payload"];
                if (event["type"] == "task_started")
                {
                    _turnId = event["turn_id"].asString();
                    _started = true;
                    _fallbackUser = {};
                    return {};
                }
                if (event["type"] == "turn_aborted")
                {
                    if (Idle() || (!_turnId.empty() && event["turn_id"] != _turnId)) return {};
                    _aborted = true;
                    _turnId.clear();
                    _started = false;
                    _user = {};
                    _fallbackUser = {};
                    return {};
                }
                user = event["type"] == "user_message";
                if (!user && event["type"] != "task_complete") return {};
                if (!_turnId.empty() && event["turn_id"].isString() && event["turn_id"] != _turnId) return {};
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
            if (text.empty() || id.empty())
            {
                if (agent == "codex" && !user)
                {
                    _user = {};
                    _fallbackUser = {};
                    _turnId.clear();
                    _started = false;
                    return {};
                }
                throw std::runtime_error{"Missing bot message"};
            }
            Json::Value message;
            message["messageId"] = id;
            message["role"] = user ? "user" : "assistant";
            message["text"] = text;
            if (user)
            {
                if (!_user.isNull()) throw std::runtime_error{"Unfinished bot turn"};
                _user = std::move(message);
                _fallbackUser = {};
                return {};
            }
            if (_user.isNull() && agent == "codex" && !_fallbackUser.isNull())
            {
                _user = std::move(_fallbackUser);
                _fallbackUser = {};
            }
            if (_user.isNull())
            {
                if (agent == "codex")
                {
                    // 孤立 task_complete（如系统续跑或历史断点后半截轮次）安全重置并跳过，避免锁死 cursor。
                    _fallbackUser = {};
                    _turnId.clear();
                    _started = false;
                    return {};
                }
                throw std::runtime_error{"Missing bot prompt"};
            }
            Json::Value params;
            params["agent"] = agent;
            params["nativeId"] = native;
            params["messages"].append(_user);
            params["messages"].append(message);
            _user = {};
            _fallbackUser = {};
            _turnId.clear();
            _started = false;
            return params;
        }
    };
}

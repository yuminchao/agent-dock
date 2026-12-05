#pragma once
#include "DockAdapter.h"
namespace agent_dock
{
    class OpenCodeAdapter final : public NativeDockAdapter
    {
    public:
        // 创建固定客户端适配器。Args: 无。Returns: 新对象。Raises: 无。
        OpenCodeAdapter() : NativeDockAdapter{AgentKind::OpenCode} {}
        // 解析固定版本正式 SDK 单消息快照，保留原生块及来源；宿主授予全部作用域。
        // Args: json: 插件事件封装；binding: 已认证身份及单调 revision。
        // Returns: history snapshot 或空。Raises: 内存分配失败。
        std::optional<Json::Value> ParseEvent(std::string_view json, const EventBindings& binding) const override
        {
            if (json.size() > 1048576 || binding.workspaceId.empty() || binding.clientId.empty() || binding.sessionId.empty() ||
                binding.paneId.empty() || binding.nativeSessionId.empty() || binding.eventId.empty() || binding.revision == 0) return {};
            Json::CharReaderBuilder builder; builder["rejectDupKeys"] = true; builder["failIfExtra"] = true; builder["allowComments"] = false;
            Json::Value input; std::string errors; const std::unique_ptr<Json::CharReader> reader{builder.newCharReader()};
            if (!reader->parse(json.data(), json.data() + json.size(), &input, &errors) || !input.isObject() || input.size() != 3 ||
                (input["source_version"] != "1.17.11" && input["source_version"] != "1.19.5") || (!binding.clientVersion.empty() && input["source_version"] != binding.clientVersion) || !input["native_event"].isObject() || !input["message"].isObject()) return {};
            const auto& event = input["native_event"]; const auto& message = input["message"]; const auto& info = message["info"];
            if (event["type"] != "message.updated" && event["type"] != "message.part.updated" && event["type"] != "message.part.delta") return {};
            if (!info.isObject() || !info["id"].isString() || info["id"].asString().empty() || info["sessionID"] != binding.nativeSessionId ||
                (info["role"] != "user" && info["role"] != "assistant") || !info["time"]["created"].isInt64() || info["time"]["created"].asInt64() < 0 || !message["parts"].isArray()) return {};
            const auto& props = event["properties"];
            const auto& native = event["type"] == "message.updated" ? props["info"] : event["type"] == "message.part.updated" ? props["part"] : props;
            const auto& nativeMid = event["type"] == "message.updated" ? native["id"] : native["messageID"];
            if (native["sessionID"] != binding.nativeSessionId || nativeMid != info["id"]) return {};
            std::string text;
            for (const auto& part : message["parts"])
            {
                if (!part.isObject() || !part["id"].isString() || part["id"].asString().empty() || part["sessionID"] != binding.nativeSessionId || part["messageID"] != info["id"] || !part["type"].isString()) return {};
                const auto type = part["type"].asString();
                if (type != "text" && type != "reasoning" && type != "tool" && type != "file" && type != "step-start" && type != "step-finish" &&
                    type != "snapshot" && type != "patch" && type != "agent" && type != "retry" && type != "compaction" && type != "subtask") return {};
                if (type == "text" || type == "reasoning") { if (!part["text"].isString()) return {}; text += part["text"].asString(); }
                if (type == "tool")
                {
                    const auto& state = part["state"]; if (!part["callID"].isString() || !part["tool"].isString() || !state.isObject()) return {};
                    if (state["status"] != "pending" && state["status"] != "running" && state["status"] != "completed" && state["status"] != "error") return {};
                }
            }
            if (text.empty() && message["parts"].empty()) return {};
            Json::Value result;
            result["workspace_id"] = binding.workspaceId; result["client_id"] = binding.clientId; result["session_id"] = binding.sessionId;
            result["pane_id"] = binding.paneId; result["native_session_id"] = binding.nativeSessionId; result["event_id"] = binding.eventId;
            result["message_id"] = info["id"]; result["revision"] = Json::UInt64{binding.revision}; result["occurred_at_ms"] = info["time"]["created"];
            result["role"] = info["role"]; result["operation"] = "snapshot"; result["text"] = text; result["content_blocks"] = message["parts"];
            if(info["time"].isMember("completed")&&(!info["time"]["completed"].isInt64()||info["time"]["completed"].asInt64()<info["time"]["created"].asInt64()))return {};
            result["is_final"] = info["role"] == "user" || info["time"]["completed"].isInt64(); result["quoted_or_pasted"] = true;
            return result;
        }
    };
}

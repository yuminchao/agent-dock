#pragma once
#include "DockAdapter.h"
namespace agent_dock
{
    class CodexAdapter final : public NativeDockAdapter
    {
    public:
        // 创建固定客户端适配器。Args: 无。 Returns: 新对象。 Raises: 无。
        CodexAdapter() : NativeDockAdapter{AgentKind::Codex} {}
        // 固定版本正常信任流程下的开场和精确恢复已经真实 ConPTY 验证。
        // Args: 无。Returns: 已验证分项，其他能力仍待验证。Raises: 分配错误。
        Capabilities GetCapabilities() const override
        {
            auto result=NativeDockAdapter::GetCapabilities();result.opening=true;result.resume=true;
            result.unavailableReason=L"开场需在 Codex 原生界面批准自有只读 hook；恢复需已有验证来源，恢复不会自动更新开场记忆。工具与完整流式仍待验证";
            return result;
        }
        // 规范化固定版本正式记录，身份、顺序和时钟由已授权宿主绑定。
        // Args: json: 官方记录包装；binding: 宿主绑定。Returns: 保守引用消息或空。Raises: 内存分配失败。
        std::optional<Json::Value> ParseEvent(std::string_view json, const EventBindings& binding) const override
        {
            if (json.size() > 1048576 || binding.nativeSessionId.empty() || binding.eventId.empty() ||
                binding.messageId.empty() || binding.occurredAtMs < 0) return {};
            Json::CharReaderBuilder builder;
            builder["rejectDupKeys"] = true; builder["failIfExtra"] = true; builder["allowComments"] = false;
            Json::Value input; std::string errors;
            const std::unique_ptr<Json::CharReader> reader{builder.newCharReader()};
            if (!reader->parse(json.data(), json.data() + json.size(), &input, &errors) || !input.isObject() ||
                input["source_version"] != "0.157.1") return {};
            const auto& row = input["native_event"];
            if (!row.isObject() || row["type"] != "response_item" || !row["timestamp"].isString()) return {};
            const auto& item = row["payload"];
            if (!item.isObject() || !item["type"].isString()) return {};
            // 缺少原生消息标识时仅允许生产者持久化的 ordinal，不从正文生成身份。
            if ((!item["id"].isString() || item["id"].asString().empty()) && !row["ordinal"].isUInt64()) return {};
            std::string role, text;
            Json::Value blocks{Json::arrayValue};
            if (item["type"] == "message")
            {
                if (!item["role"].isString() || !item["content"].isArray()) return {};
                role = item["role"].asString();
                if (role != "user" && role != "assistant") return {};
                // 模型上下文中的环境说明也使用 user 角色，只有宿主持久化的输入顺序可区分真实输入。
                if (role == "user" && (!row["metadata"].isObject() || !row["metadata"]["user_input_order"].isUInt64() ||
                    (row["metadata"]["inherited_user_message"].isBool() && row["metadata"]["inherited_user_message"].asBool()))) return {};
                for (const auto& part : item["content"])
                {
                    if (!part.isObject() || !part["type"].isString()) return {};
                    const auto type = part["type"].asString();
                    if (type == "input_text" || type == "output_text")
                    {
                        if (!part["text"].isString()) return {};
                        if (!text.empty()) text += '\n';
                        text += part["text"].asString();
                    }
                    else if (type != "input_image" && type != "input_audio") return {};
                    blocks.append(part);
                }
            }
            else if (item["type"] == "function_call" || item["type"] == "function_call_output" ||
                     item["type"] == "custom_tool_call" || item["type"] == "custom_tool_call_output")
            {
                role = "tool";
                blocks.append(item);
                if (item["output"].isString()) text = item["output"].asString();
            }
            else return {};
            Json::Value result{Json::objectValue};
            result["workspace_id"] = binding.workspaceId; result["client_id"] = binding.clientId;
            result["session_id"] = binding.sessionId; result["pane_id"] = binding.paneId;
            result["native_session_id"] = binding.nativeSessionId;
            result["event_id"] = binding.eventId; result["message_id"] = binding.messageId;
            result["revision"] = Json::UInt64{binding.revision};
            result["occurred_at_ms"] = Json::Int64{binding.occurredAtMs};
            result["role"] = role; result["text"] = text; result["content_blocks"] = blocks;
            result["operation"] = "snapshot"; result["is_final"] = true;
            result["quoted_or_pasted"] = true;
            return result;
        }
    };
}

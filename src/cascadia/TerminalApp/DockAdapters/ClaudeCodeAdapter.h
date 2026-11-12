#pragma once
#include "DockAdapter.h"
#include "ClaudeSourceParser.h"
namespace agent_dock
{
    class ClaudeCodeAdapter final : public NativeDockAdapter
    {
    public:
        // 创建固定客户端适配器。Args: 无。 Returns: 新对象。 Raises: 无。
        ClaudeCodeAdapter() : NativeDockAdapter{AgentKind::ClaudeCode} {}
        // 固定版本的开场分项经真实 Store 与 CLI 本地请求验证，不扩大其它能力。
        // Args: 无。 Returns: 分项能力。 Raises: 内存分配失败。
        Capabilities GetCapabilities() const override
        {
            auto result = NativeDockAdapter::GetCapabilities();
            result.opening = true;
            result.unavailableReason = L"开场摘要与索引已验证；工具、流式及 Page/ConPTY 完整能力仍待验证";
            return result;
        }
        // 识别正式 transcript 封装，其余只保留官方 UserPromptSubmit 保守适配。
        // Args: json: 可信 source；binding: 固定身份。 Returns: snapshot 或空。 Raises: 内存分配失败。
        std::optional<Json::Value> ParseEvent(std::string_view json,const EventBindings& binding) const override
        {
            if (const auto parsed=ParseClaudeSource(json,binding)) return parsed;
            return NativeDockAdapter::ParseEvent(json,binding);
        }

    };
}

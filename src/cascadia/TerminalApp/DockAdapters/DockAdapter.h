#pragma once
#include "../DockTypes.h"
#include <json/json.h>
#include <filesystem>
#include <optional>
#include <memory>
#include <regex>
#include <stdexcept>
#include <string_view>
#include <vector>
namespace agent_dock
{
    struct Capabilities
    {
        bool resume{}, opening{}, read{}, write{}, structuredTranscript{}, liveRefresh{};
        std::wstring unavailableReason{L"会话 MCP 桥和完整结构化历史尚未接入；恢复实测见客户端能力文件"};
    };
    struct ResumeRequest { std::wstring nativeId; };
    struct LaunchSpec
    {
        std::wstring executable;
        std::vector<std::wstring> args;
        std::wstring cwd;
        std::optional<std::wstring> nativeId;
    };
    struct EventBindings
    {
        std::string workspaceId, clientId, sessionId, paneId, nativeSessionId, eventId, messageId;
        uint64_t revision{};
        int64_t occurredAtMs{};
        std::string workspaceName, sessionName;
        std::string clientVersion;
    };
    class DockAdapter
    {
    public:
        // 释放适配器。Args: 无。 Returns: 无。 Raises: 无。
        virtual ~DockAdapter() = default;
        // 返回实际已验证能力。Args: 无。 Returns: 能力状态。 Raises: 内存分配失败。
        virtual Capabilities GetCapabilities() const = 0;
        // 生成原生交互参数；宿主负责执行文件探测及 cmd shim 的安全包装。
        // Args: client: 已探测客户端；workspace: 绑定项目；resume: 精确原生身份。
        // Returns: 独立参数和 cwd。 Raises: invalid_argument 表示无效路径、作用域或身份。
        virtual LaunchSpec BuildLaunch(const Client& client, const Workspace& workspace, const std::optional<ResumeRequest>& resume) const = 0;
        // 规范化可信通道的正式事件；不得将调用方提供的字符串视为身份授权。
        // Args: json: 原生事件；binding: 宿主赋予且经过授权的身份及顺序。
        // Returns: history-v1 消息字段，未知或无效输入返回空。 Raises: 内存分配失败。
        virtual std::optional<Json::Value> ParseEvent(std::string_view json, const EventBindings& binding) const = 0;
    };
    class NativeDockAdapter : public DockAdapter
    {
    public:
        // 创建固定工具适配器。Args: kind: 工具类型。 Returns: 新对象。 Raises: 无。
        explicit NativeDockAdapter(AgentKind kind) : _kind{kind} {}
        // 返回分项能力。Args: 无。 Returns: 已验证状态。 Raises: 内存分配失败。
        Capabilities GetCapabilities() const override
        {
            Capabilities result;
            result.resume = _kind == AgentKind::Dsh || _kind == AgentKind::Antigravity;
            return result;
        }
        // 构造正式交互入口，恢复只接受精确会话身份。
        // Args: client: 本机客户端；workspace: 当前项目；resume: 可选恢复身份。
        // Returns: 无 shell 拼接的参数。 Raises: invalid_argument 表示无效输入。
        LaunchSpec BuildLaunch(const Client& client, const Workspace& workspace, const std::optional<ResumeRequest>& resume) const override
        {
            if (client.kind != _kind || client.workspaceId != workspace.id || workspace.id.empty() ||
                !std::filesystem::path{client.executable}.is_absolute() || !std::filesystem::path{workspace.path}.is_absolute() ||
                client.executable.find(L'\0') != std::wstring::npos || workspace.path.find(L'\0') != std::wstring::npos)
                throw std::invalid_argument{"Invalid client path or workspace binding"};
            LaunchSpec result{client.executable, {}, workspace.path, {}};
            if (resume)
            {
                const auto hex = [](wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'); };
                const auto alphaNumeric = [&](wchar_t c) { return hex(c) || (c >= L'g' && c <= L'z') || (c >= L'G' && c <= L'Z'); };
                const auto& id = resume->nativeId;
                bool valid = _kind == AgentKind::OpenCode ? id.size() == 30 && id.starts_with(L"ses_") : id.size() == 36;
                if (valid)
                    for (size_t i = _kind == AgentKind::OpenCode ? 4 : 0; i < id.size(); ++i)
                    {
                        const bool expectedDash = _kind != AgentKind::OpenCode && (i == 8 || i == 13 || i == 18 || i == 23);
                        if (expectedDash ? id[i] != L'-' : (_kind == AgentKind::OpenCode && i >= 16 ? !alphaNumeric(id[i]) : !hex(id[i]))) { valid = false; break; }
                    }
                if (!valid) throw std::invalid_argument{"Invalid native session id"};
                result.args = {_kind == AgentKind::Codex ? L"resume" : _kind == AgentKind::OpenCode ? L"--session" : _kind == AgentKind::Antigravity ? L"--conversation" : L"--resume", resume->nativeId};
                result.nativeId = resume->nativeId;
            }
            return result;
        }
        // 解析 Claude 正式 UserPromptSubmit；该事件不提供原生消息 ID 或可靠粘贴分类。
        // Args: json: 官方钩子载荷；binding: 可信宿主身份和采集顺序。
        // Returns: 保守标记引用内容的用户事件，其他事件为空。 Raises: 内存分配失败。
        std::optional<Json::Value> ParseEvent(std::string_view json, const EventBindings& binding) const override
        {
            if (_kind != AgentKind::ClaudeCode || json.size() > 65536 || binding.workspaceId.empty() || binding.clientId.empty() ||
                binding.sessionId.empty() || binding.paneId.empty() || binding.nativeSessionId.empty() || binding.eventId.empty() ||
                binding.messageId.empty() || binding.revision == 0 || binding.occurredAtMs < 0) return {};
            Json::CharReaderBuilder builder;
            builder["rejectDupKeys"] = true;
            builder["failIfExtra"] = true;
            builder["allowComments"] = false;
            Json::Value input;
            std::string errors;
            const std::unique_ptr<Json::CharReader> reader{builder.newCharReader()};
            if (!reader->parse(json.data(), json.data() + json.size(), &input, &errors) || !input.isObject() ||
                !input["hook_event_name"].isString() || input["hook_event_name"].asString() != "UserPromptSubmit" || !input["prompt"].isString()) return {};
            Json::Value result{Json::objectValue};
            result["workspace_id"] = binding.workspaceId;
            result["client_id"] = binding.clientId;
            result["session_id"] = binding.sessionId;
            result["pane_id"] = binding.paneId;
            result["native_session_id"] = binding.nativeSessionId;
            result["event_id"] = binding.eventId;
            result["message_id"] = binding.messageId;
            result["revision"] = Json::UInt64{binding.revision};
            result["occurred_at_ms"] = Json::Int64{binding.occurredAtMs};
            result["role"] = "user";
            result["text"] = input["prompt"];
            result["operation"] = "snapshot";
            result["is_final"] = true;
            result["quoted_or_pasted"] = true;
            Json::Value block{Json::objectValue};
            block["type"] = "text";
            block["text"] = input["prompt"];
            result["content_blocks"] = Json::Value{Json::arrayValue};
            result["content_blocks"].append(block);
            return result;
        }
    private:
        AgentKind _kind;
    };
}

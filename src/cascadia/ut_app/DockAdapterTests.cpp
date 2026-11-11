#include "precomp.h"
#include "../TerminalApp/DockAdapters/DockAdapterRegistry.h"
using namespace agent_dock;
class DockAdapterTests
{
    TEST_CLASS(DockAdapterTests);
    // 验证首期注册、作用域及参数边界。
    // Args: 无。 Returns: 断言结果。 Raises: 测试断言异常。
    TEST_METHOD(RegistryAndLaunch)
    {
        DockAdapterRegistry registry;
        Workspace workspace{L"w", L"fixture", L"C:\\fixture & project"};
        for (auto kind : {AgentKind::Codex, AgentKind::ClaudeCode, AgentKind::OpenCode, AgentKind::Dsh})
        {
            Client client{L"c", L"w", L"C:\\fixture\\cli.cmd", L"", kind};
            const auto& adapter = registry.Get(kind);
            const auto launch = adapter.BuildLaunch(client, workspace, {});
            VERIFY_IS_TRUE(launch.executable == client.executable);
            VERIFY_IS_TRUE(launch.cwd == workspace.path);
            VERIFY_IS_TRUE(launch.args.empty());
            VERIFY_IS_FALSE(adapter.GetCapabilities().read);
            VERIFY_IS_FALSE(adapter.GetCapabilities().structuredTranscript);
            const std::wstring nativeId = kind == AgentKind::OpenCode ? L"ses_0123456789abABCDEFGHIJKLMN" : L"00000000-0000-4000-8000-000000000001";
            const auto resumed = adapter.BuildLaunch(client, workspace, ResumeRequest{nativeId});
            VERIFY_IS_TRUE(resumed.args.size() == 2);
            VERIFY_IS_TRUE(resumed.args[1] == nativeId);
            VERIFY_IS_TRUE(resumed.args[0] == (kind == AgentKind::Codex ? L"resume" : kind == AgentKind::OpenCode ? L"--session" : L"--resume"));
            VERIFY_THROWS(adapter.BuildLaunch(client, workspace, ResumeRequest{L"--last & evil"}), std::invalid_argument);
            client.workspaceId = L"other";
            VERIFY_THROWS(adapter.BuildLaunch(client, workspace, {}), std::invalid_argument);
        }
        VERIFY_THROWS(registry.Get(AgentKind::Pi), std::invalid_argument);
    }
    // 验证官方钩子严格类型及宿主身份覆盖，不伪造原生消息标识。
    // Args: 无。 Returns: 断言结果。 Raises: 测试断言异常。
    TEST_METHOD(ClaudeHookIdentity)
    {
        DockAdapterRegistry registry;
        const auto& adapter = registry.Get(AgentKind::ClaudeCode);
        EventBindings binding{"w", "c", "s", "p", "00000000-0000-4000-8000-000000000001", "host-event", "host-message", 1, 123};
        const auto parsed = adapter.ParseEvent(R"({"hook_event_name":"UserPromptSubmit","session_id":"other","workspace_id":"evil","prompt":"synthetic fixture"})", binding);
        VERIFY_IS_TRUE(parsed.has_value());
        VERIFY_IS_TRUE((*parsed)["workspace_id"].asString() == "w");
        VERIFY_IS_TRUE((*parsed)["native_session_id"].asString() == binding.nativeSessionId);
        VERIFY_IS_TRUE((*parsed)["quoted_or_pasted"].asBool());
        VERIFY_IS_TRUE((*parsed)["operation"].asString() == "snapshot");
        VERIFY_IS_TRUE((*parsed)["content_blocks"].size() == 1);
        VERIFY_IS_TRUE((*parsed)["revision"].asUInt64() == 1);
        VERIFY_IS_FALSE(adapter.ParseEvent(R"({"hook_event_name":"UserPromptSubmit","hook_event_name":"UserPromptSubmit","prompt":"duplicate"})", binding).has_value());
        VERIFY_IS_FALSE(adapter.ParseEvent(R"({"hook_event_name":"UserPromptSubmit","prompt":42})", binding).has_value());
        VERIFY_IS_FALSE(adapter.ParseEvent(R"({"hook_event_name":"PostToolUse","prompt":"fake user"})", binding).has_value());
        VERIFY_IS_FALSE(adapter.ParseEvent("{} trailing", binding).has_value());
        binding.eventId.clear();
        VERIFY_IS_FALSE(adapter.ParseEvent(R"({"hook_event_name":"UserPromptSubmit","prompt":"fixture"})", binding).has_value());
    }
};

#include "precomp.h"
#include "../TerminalApp/DockAdapters/DockAdapterRegistry.h"
#include "../TerminalApp/DockAgentLaunch.h"
#include <shellapi.h>
using namespace agent_dock;
class DockAdapterTests
{
    TEST_CLASS(DockAdapterTests);
    // 未经正式 schema 与固定 native 身份核验，不启动服务或调用记忆回调。
    // Args: 无。 Returns: 断言结果。 Raises: 测试断言错误。
    TEST_METHOD(StructuredCaptureRejectsIdentityOverride)
    {
        EventBindings binding; binding.workspaceId = "w"; binding.clientId = "c";
        binding.sessionId = "s"; binding.paneId = "p"; binding.nativeSessionId = "native";
        unsigned calls{};
        DockStructuredCapture capture{binding, AgentKind::ClaudeCode, L"C:\\fixture", [&](const CapturedEvent&) { ++calls; }};
        Json::Value frame;
        VERIFY_ARE_EQUAL(std::string{"UnknownSchema"}, capture.Receive(frame, 1)["capture_error"].asString());
        frame["protocol"] = "agent-dock-claude-hook-v2";
        frame["event_id"] = "00000000-0000-4000-8000-000000000001";
        frame["event"]["session_id"] = "other-session"; frame["event"]["cwd"] = "C:/fixture";
        VERIFY_ARE_EQUAL(std::string{"NativeBindingMismatch"}, capture.Receive(frame, 1)["capture_error"].asString());
        frame["event"]["session_id"] = "native"; frame["event"]["cwd"] = "C:/other-project";
        VERIFY_ARE_EQUAL(std::string{"NativeBindingMismatch"}, capture.Receive(frame, 1)["capture_error"].asString());
        VERIFY_ARE_EQUAL(0u, calls);
    }
    // 正式 session.created 只绑定当前目录及接入后的新会话，拒绝任意重绑定。
    // Args: 无。 Returns: 断言结果。 Raises: 测试断言错误。
    TEST_METHOD(OpenCodeSourceOpeningBindsOnce)
    {
        EventBindings binding; binding.workspaceId="w"; binding.clientId="c"; binding.sessionId="s"; binding.paneId="p";
        std::string bound;
        DockStructuredCapture capture{binding,AgentKind::OpenCode,L"C:\\fixture",{},[&](const std::string& id){bound=id;},100};
        Json::Value frame; frame["protocol"]="agent-dock-opencode-plugin-v1";
        frame["event_id"]="00000000-0000-4000-8000-000000000001";
        frame["event"]["source_version"]="1.17.11"; frame["event"]["native_event"]["type"]="session.created";
        auto& info=frame["event"]["native_event"]["properties"]["info"];
        info["id"]="ses_fixture"; info["directory"]="C:/fixture"; info["time"]["created"]=99;
        VERIFY_IS_TRUE(capture.Receive(frame,1)["capture_error"]=="NativeBindingMismatch"); VERIFY_IS_TRUE(bound.empty());
        info["time"]["created"]=100;
        VERIFY_IS_TRUE(capture.Receive(frame,1)["source_opened"]==true); VERIFY_ARE_EQUAL(std::string{"ses_fixture"},bound);
        info["id"]="ses_other";
        VERIFY_IS_TRUE(capture.Receive(frame,1)["capture_error"]=="NativeBindingMismatch"); VERIFY_ARE_EQUAL(std::string{"ses_fixture"},bound);
    }
    // 使用真实隔离 CLI 的原生消息 fixture 校验 UUID、时间与保守用户来源分类。
    // Args: 无。 Returns: 规范化断言。 Raises: 测试断言或文件系统错误。
    TEST_METHOD(OfficialTranscriptAndDshMessages)
    {
        auto root=std::filesystem::current_path();
        while(!std::filesystem::exists(root/L"src/agent-dock/adapters/claude-code/fixtures/transcript-messages.json")&&root!=root.parent_path())root=root.parent_path();
        Json::Value rows;{std::ifstream file{root/L"src/agent-dock/adapters/claude-code/fixtures/transcript-messages.json"};file>>rows;}
        EventBindings binding{"w","c","s","p",rows[0]["sessionId"].asString(),"source-event","unused",1,1};
        ClaudeCodeAdapter claude;Json::StreamWriterBuilder writer;
        for(const auto& row:rows)
        {
            Json::Value wrapper;wrapper["source_version"]="2.1.283";wrapper["native_message"]=row;
            const auto parsed=claude.ParseEvent(Json::writeString(writer,wrapper),binding);
            VERIFY_IS_TRUE(parsed.has_value());VERIFY_IS_TRUE((*parsed)["message_id"]==row["uuid"]);VERIFY_IS_TRUE((*parsed)["quoted_or_pasted"]==true);
            VERIFY_IS_TRUE((*parsed)["occurred_at_ms"].asInt64()>1);VERIFY_IS_TRUE((*parsed)["role"]==row["type"]);
            wrapper["native_message"]["sessionId"]="other";VERIFY_IS_FALSE(claude.ParseEvent(Json::writeString(writer,wrapper),binding).has_value());
        }
        Json::Value frames;{std::ifstream file{root/L"src/agent-dock/adapters/dsh/fixtures/official-tui-source.json"};file>>frames;}
        DshAdapter dsh;binding.nativeSessionId=frames[0]["event"]["session"]["id"].asString();
        for(const auto index:{1u,3u,5u})
        {
            binding.eventId=frames[index]["event_id"].asString();
            const auto parsed=dsh.ParseEvent(Json::writeString(writer,frames[index]["event"]),binding);
            VERIFY_IS_TRUE(parsed.has_value());VERIFY_IS_TRUE((*parsed)["role"]==(index==1?"user":index==3?"assistant":"tool"));
            VERIFY_IS_TRUE((*parsed)["quoted_or_pasted"]==true);VERIFY_IS_TRUE((*parsed)["is_final"]==true);
        }
        VERIFY_IS_FALSE(dsh.ParseEvent(Json::writeString(writer,frames[2]["event"]),binding).has_value());
    }
    // 验证生产启动器的 CRT 参数往返及四种正式配置入口，均为合成路径。
    // Args: 无。 Returns: 断言结果。 Raises: 测试断言或文件系统错误。
    TEST_METHOD(ProductionLaunchConfiguration)
    {
        const std::vector<std::wstring> values{L"", L"C:\\中文 & project\\", L"embedded\"quote", L"trailing\\\\"};
        std::wstring command{L"fixture.exe"};
        for (const auto& value : values) command += L" " + DockAgentLaunch::Quote(value);
        int count{}; auto argv = CommandLineToArgvW(command.c_str(), &count);
        auto cleanup = wil::scope_exit([&] { LocalFree(argv); });
        VERIFY_ARE_EQUAL(static_cast<int>(values.size() + 1), count);
        for (size_t i = 0; i < values.size(); ++i) VERIFY_IS_TRUE(values[i] == argv[i + 1]);
        Workspace workspace{L"w", L"fixture", L"C:\\中文 & project"};
        for (const auto kind : {AgentKind::Codex, AgentKind::ClaudeCode, AgentKind::OpenCode, AgentKind::Dsh})
        {
            const auto directory = std::filesystem::temp_directory_path() / (L"dock-launch-test-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(static_cast<int>(kind)));
            Client client{L"c", L"w", L"C:\\Program Files\\cli.cmd", L"", kind};
            auto runtime = DockAgentLaunch::Prepare(client, workspace, L"C:\\Program Files\\Agent Dock", directory);
            VERIFY_IS_TRUE(std::filesystem::exists(directory / L"mcp.json"));
            VERIFY_IS_TRUE(runtime->launch.cwd == workspace.path);
            VERIFY_IS_FALSE(runtime->ready);
            std::ifstream file{directory / L"mcp.json"}; Json::Value config; file >> config; file.close();
            if (kind == AgentKind::ClaudeCode) VERIFY_ARE_EQUAL(std::string{"stdio"},config["mcpServers"]["agent_dock_memory"]["type"].asString());
            if (kind == AgentKind::Codex) VERIFY_IS_TRUE(runtime->launch.args.front() == L"--no-daemon");
            if (kind == AgentKind::OpenCode) VERIFY_ARE_EQUAL(std::string{"local"},config["mcp"]["agent_dock_memory"]["type"].asString());
            if (kind == AgentKind::Dsh) VERIFY_ARE_EQUAL(std::string{"@deepseek-ai/dsh-mcp-client"},config[0]["insert"][0]["name"].asString());
            runtime.reset(); VERIFY_IS_FALSE(std::filesystem::exists(directory));
        }
    }
    // 通过生产生成的 PowerShell/.NET/批处理命令启动真实子进程，验证 cwd、参数和退出码。
    // Args: 无。 Returns: 断言结果。 Raises: 测试断言或文件系统错误；不调用模型。
    TEST_METHOD(ProductionCommandExecutesChild)
    {
        const auto directory = std::filesystem::temp_directory_path() / (L"dock launch child " + std::to_wstring(GetTickCount64()));
        std::filesystem::create_directory(directory);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(directory); });
        const auto shim = directory / L"fixture cli.cmd";
        { std::ofstream file{shim}; file << "@echo off\r\n> child.txt echo %~1\r\n>> child.txt echo %~2\r\nexit /b 17\r\n"; }
        Workspace workspace{L"w", L"fixture", directory.wstring()};
        Client client{L"c", L"w", shim.wstring(), L"", AgentKind::ClaudeCode};
        auto runtime = DockAgentLaunch::Prepare(client, workspace, directory, directory / L"session config");
        auto command = runtime->commandline;
        STARTUPINFOW startup{sizeof(startup)}; PROCESS_INFORMATION info{};
        VERIFY_IS_TRUE(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info));
        wil::unique_handle process{info.hProcess}, thread{info.hThread};
        VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(process.get(), 15000));
        DWORD code{}; VERIFY_IS_TRUE(GetExitCodeProcess(process.get(), &code)); VERIFY_ARE_EQUAL(static_cast<DWORD>(17), code);
        std::ifstream output{directory / L"child.txt"}; std::string flag, config; std::getline(output, flag); std::getline(output, config); output.close();
        VERIFY_IS_TRUE(flag.starts_with("--mcp-config"));
        VERIFY_IS_TRUE(config.find("session config") != std::string::npos);
        runtime.reset();
    }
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

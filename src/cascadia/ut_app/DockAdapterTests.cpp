#include "precomp.h"
#include "../TerminalApp/DockAdapters/DockAdapterRegistry.h"
#include "../TerminalApp/DockAgentLaunch.h"
#include <shellapi.h>
using namespace agent_dock;
class DockAdapterTests
{
    TEST_CLASS(DockAdapterTests);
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

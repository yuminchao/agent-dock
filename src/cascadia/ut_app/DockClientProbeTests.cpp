#include "precomp.h"
#include "../TerminalApp/DockClientProbe.h"
#include <filesystem>
#include <fstream>
using namespace WEX::TestExecution;
class DockClientProbeTests
{
    TEST_CLASS(DockClientProbeTests);
    // 官方 npm 包的批处理入口应解析为原生程序，保留配置参数中的引号。
    // Args: 无。Returns: 验证显式路径和 PATH 路径。Raises: 文件或断言错误。
    TEST_METHOD(CodexNpmShimResolvesNativeExecutable)
    {
        using namespace agent_dock;
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        const auto package = root / L"node_modules/@openai/codex";
        const auto native = package / L"node_modules/@openai/codex-win32-x64/vendor/x86_64-pc-windows-msvc/bin/codex.exe";
        std::filesystem::create_directories(native.parent_path());
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        { std::ofstream file{native}; file << "fixture"; }
        const auto shim = root / L"codex.cmd";
        { std::ofstream file{shim}; file << "@echo off\r\nnode \"%dp0%\\node_modules\\@openai\\codex\\bin\\codex.js\" %*\r\n"; }
        const DockClientProbe probe;
        const auto explicitResult = probe.Resolve({AgentKind::Codex, shim.wstring(), {}}, {});
        VERIFY_IS_TRUE(explicitResult.found);
        VERIFY_IS_TRUE(std::filesystem::path{explicitResult.executable} == std::filesystem::canonical(native));
        const auto pathResult = probe.Resolve({AgentKind::Codex, {}, {}}, root.wstring());
        VERIFY_IS_TRUE(std::filesystem::path{pathResult.executable} == std::filesystem::canonical(native));
        const auto other = probe.Resolve({AgentKind::ClaudeCode, shim.wstring(), {}}, {});
        VERIFY_IS_TRUE(std::filesystem::path{other.executable} == std::filesystem::canonical(shim));
    }
    // 验证只接受已支持的终端入口，拒绝 Web、缺恢复参数及失败的帮助命令。
    // Returns: TAEF 断言结果。Raises: 临时文件或 Windows API 错误。
    TEST_METHOD(DshRequiresInteractiveClient)
    {
        using namespace agent_dock;
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        wchar_t suffix[39]{};
        VERIFY_IS_TRUE(StringFromGUID2(guid, suffix, ARRAYSIZE(suffix)) != 0);
        const auto root = std::filesystem::temp_directory_path() / suffix;
        std::filesystem::create_directories(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const auto file = root / L"dsh.cmd";
        const auto writeClient = [&](const std::string& help) {
            std::ofstream shim{file};
            shim << "@echo off\r\nif \"%~1\"==\"--version\" (echo 0.0.1&exit /b 0)\r\n" << help;
        };
        const DockClientProbe probe;
        writeClient("echo dsh: boot a profile\r\necho --profile web\r\nexit /b 0\r\n");
        const auto web = probe.Probe({AgentKind::Dsh, file.wstring(), L""}, L"");
        VERIFY_IS_FALSE(web.available);
        VERIFY_IS_TRUE(web.reason.find(L"TUI") != std::wstring::npos);
        writeClient("echo dsh: an interactive coding agent for your terminal.\r\necho --resume ^<id^>\r\nexit /b 0\r\n");
        VERIFY_IS_TRUE(probe.Probe({AgentKind::Dsh, file.wstring(), L""}, L"").available);
        writeClient("echo dsh: an interactive coding agent for your terminal.\r\nexit /b 0\r\n");
        VERIFY_IS_FALSE(probe.Probe({AgentKind::Dsh, file.wstring(), L""}, L"").available);
        writeClient("echo dsh: an interactive coding agent for your terminal.\r\necho --resume ^<id^>\r\nexit /b 7\r\n");
        VERIFY_IS_FALSE(probe.Probe({AgentKind::Dsh, file.wstring(), L""}, L"").available);
    }
    TEST_METHOD(VersionFailures)
    {
        using namespace agent_dock;
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        wchar_t suffix[39]{};
        VERIFY_IS_TRUE(StringFromGUID2(guid, suffix, ARRAYSIZE(suffix)) != 0);
        const auto root = std::filesystem::temp_directory_path() / suffix;
        std::filesystem::create_directories(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const auto file = root / L"client.cmd";
        const DockClientProbe probe;
        { std::ofstream shim{file}; shim << "@echo off\r\nfor /L %%i in (1,1,10000) do @echo fixture-cli 1.2.3\r\n"; }
        const auto large = probe.Probe({AgentKind::Codex, file.wstring(), L""}, L"");
        VERIFY_IS_FALSE(large.available);
        VERIFY_IS_TRUE(large.reason.find(L"输出过长") != std::wstring::npos);
        { std::ofstream bytes{root / L"invalid.bin", std::ios::binary}; bytes << "1.2.3" << static_cast<char>(0xff); }
        { std::ofstream shim{file}; shim << "@echo off\r\ntype \"%~dp0invalid.bin\"\r\nexit /b 0\r\n"; }
        const auto invalid = probe.Probe({AgentKind::Codex, file.wstring(), L""}, L"");
        VERIFY_IS_FALSE(invalid.available);
        VERIFY_IS_TRUE(invalid.reason.find(L"UTF-8") != std::wstring::npos);
        { std::ofstream shim{file}; shim << "@echo off\r\nping -n 30 127.0.0.1 >nul\r\necho fixture-cli 1.2.3\r\n"; }
        const auto startedAt = GetTickCount64();
        const auto slow = probe.Probe({AgentKind::Codex, file.wstring(), L""}, L"");
        VERIFY_IS_FALSE(slow.available);
        VERIFY_IS_TRUE(slow.reason.find(L"检测超时") != std::wstring::npos);
        VERIFY_IS_TRUE(GetTickCount64() - startedAt < 8000);
    }
    TEST_METHOD(Version)
    {
        using namespace agent_dock;
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        wchar_t suffix[39]{};
        VERIFY_IS_TRUE(StringFromGUID2(guid, suffix, ARRAYSIZE(suffix)) != 0);
        const auto base = std::filesystem::temp_directory_path() / suffix;
        const auto root = base / L"中文 & space !";
        std::filesystem::create_directories(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(base); });
        const auto file = root / L"client.cmd";
        const DockClientProbe probe;
        { std::ofstream shim{file}; shim << "@echo off\r\necho fixture-cli 1.2.3-beta\r\nexit /b 0\r\n"; }
        const auto success = probe.Probe({AgentKind::Codex, file.wstring(), L""}, L"");
        VERIFY_IS_TRUE(success.available);
        VERIFY_IS_TRUE(success.version == L"fixture-cli 1.2.3-beta");
        VERIFY_IS_TRUE(success.executable == std::filesystem::canonical(file).wstring());
        { std::ofstream shim{file}; shim << "@echo off\r\necho fixture-cli 1.2.3\r\nexit /b 7\r\n"; }
        VERIFY_IS_FALSE(probe.Probe({AgentKind::Codex, file.wstring(), L""}, L"").available);
        { std::ofstream shim{file}; shim << "@echo off\r\nexit /b 0\r\n"; }
        VERIFY_IS_FALSE(probe.Probe({AgentKind::Codex, file.wstring(), L""}, L"").available);
        { std::ofstream shim{file}; shim << "@echo off\r\necho no-version\r\nexit /b 0\r\n"; }
        VERIFY_IS_FALSE(probe.Probe({AgentKind::Codex, file.wstring(), L""}, L"").available);
        const auto percent = root / L"percent%.cmd";
        { std::ofstream shim{percent}; shim << "@echo off\r\necho fixture-cli 1.2.3\r\nexit /b 0\r\n"; }
        const auto rejected = probe.Probe({AgentKind::Codex, percent.wstring(), L""}, L"");
        VERIFY_IS_FALSE(rejected.available);
        VERIFY_IS_TRUE(rejected.reason.find(L"百分号") != std::wstring::npos);
        VERIFY_IS_FALSE(probe.Probe({AgentKind::Codex, (root / L"missing.exe").wstring(), L""}, L"").available);
    }
    TEST_METHOD(Resolution)
    {
        using namespace agent_dock;
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        wchar_t suffix[39]{};
        VERIFY_IS_TRUE(StringFromGUID2(guid, suffix, ARRAYSIZE(suffix)) != 0);
        const auto root = std::filesystem::temp_directory_path() / suffix / L"中文 & space";
        std::filesystem::create_directories(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root.parent_path()); });
        const DockClientProbe resolver;
        const wchar_t* names[]{ L"codex", L"claude", L"opencode", L"pi", L"dsh" };
        for (int i = 0; i < 5; ++i)
        {
            const auto file = root / (std::wstring{names[i]} + L".cmd");
            { std::ofstream shim{file}; shim << "not executable fixture"; }
            const auto result = resolver.Resolve({ static_cast<AgentKind>(i), L"", L"" }, root.wstring());
            VERIFY_IS_TRUE(result.found);
            VERIFY_IS_TRUE(result.executable == std::filesystem::canonical(file).wstring());
            VERIFY_IS_FALSE(result.reason.empty());
        }
        const auto file = root / L"codex.cmd";
        VERIFY_IS_TRUE(resolver.Resolve({AgentKind::Codex, L"\"" + file.wstring() + L"\"", L""}, L"").found);
        VERIFY_IS_FALSE(resolver.Resolve({AgentKind::Codex, root.wstring(), L""}, L"").found);
        VERIFY_IS_FALSE(resolver.Resolve({AgentKind::Codex, (root / L"missing.exe").wstring(), L""}, L"").found);
        VERIFY_IS_FALSE(resolver.Resolve({AgentKind::Codex, L"codex.cmd", L""}, root.wstring()).found);
        VERIFY_IS_FALSE(resolver.Resolve({AgentKind::Codex, L"", L""}, L".;relative;").found);
        VERIFY_IS_FALSE(resolver.Resolve({static_cast<AgentKind>(99), file.wstring(), L""}, L"").found);
        VERIFY_IS_FALSE(resolver.Resolve({AgentKind::Codex, file.wstring(), L"Ubuntu"}, L"").found);
        const auto text = root / L"client.txt";
        { std::ofstream shim{text}; shim << "fixture"; }
        VERIFY_IS_FALSE(resolver.Resolve({AgentKind::Codex, text.wstring(), L""}, L"").found);
    }
};

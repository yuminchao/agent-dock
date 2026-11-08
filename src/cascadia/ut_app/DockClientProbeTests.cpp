#include "precomp.h"
#include "../TerminalApp/DockClientProbe.h"
#include <filesystem>
#include <fstream>
using namespace WEX::TestExecution;
class DockClientProbeTests
{
    TEST_CLASS(DockClientProbeTests);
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

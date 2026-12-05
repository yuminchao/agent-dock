#include "precomp.h"
#include "../TerminalApp/DockSettings.h"
#include "../TerminalApp/DockActiveSessions.h"
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace WEX::TestExecution;

namespace
{
    std::string ReadAllBytes(const std::filesystem::path& path)
    {
        std::ifstream input{ path, std::ios::binary };
        std::ostringstream buffer;
        buffer << input.rdbuf();
        return buffer.str();
    }
}

class DockSettingsTests
{
    TEST_CLASS(DockSettingsTests);

    TEST_METHOD(GeneratesCommentedDefaultSettings)
    {
        using namespace agent_dock;
        GUID id{};
        VERIFY_SUCCEEDED(CoCreateGuid(&id));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(id).c_str();
        const auto cleanup = wil::scope_exit([&] { std::error_code ec; std::filesystem::remove_all(root, ec); });
        const auto path = root / L"dock-settings.json";

        const auto loaded = LoadOrInitializeSettings(path, root);
        VERIFY_IS_TRUE(std::filesystem::exists(path));
        VERIFY_ARE_EQUAL(std::wstring{ L"default" }, loaded.appearance.theme);
        VERIFY_ARE_EQUAL(uint32_t{ 5 }, loaded.appearance.sessionPreviewLimit);
        VERIFY_ARE_EQUAL(std::wstring{ L"home" }, loaded.startup.behavior);
        VERIFY_IS_TRUE(loaded.update.proxyHost.empty());
        VERIFY_IS_TRUE(loaded.update.proxyPort.empty());
        VERIFY_IS_TRUE(loaded.ssh.syncSystemConfig);
        VERIFY_ARE_EQUAL(size_t{ 0 }, loaded.ssh.profiles.size());

        const auto text = ReadAllBytes(path);
        VERIFY_IS_TRUE(text.find("//") != std::string::npos);
        VERIFY_IS_TRUE(text.find("\"sessionPreviewLimit\": 5") != std::string::npos);
        VERIFY_IS_TRUE(text.find("\"behavior\": \"home\"") != std::string::npos);
        VERIFY_IS_TRUE(text.find("\"syncSystemConfig\": true") != std::string::npos);

        const auto reparsed = ParseSettingsFile(path);
        VERIFY_ARE_EQUAL(uint32_t{ 5 }, reparsed.appearance.sessionPreviewLimit);
        VERIFY_ARE_EQUAL(std::wstring{ L"home" }, reparsed.startup.behavior);
        VERIFY_IS_TRUE(reparsed.ssh.syncSystemConfig);
    }

    TEST_METHOD(MigratesLegacyAppearanceSshAndProxy)
    {
        using namespace agent_dock;
        GUID id{};
        VERIFY_SUCCEEDED(CoCreateGuid(&id));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(id).c_str();
        const auto cleanup = wil::scope_exit([&] { std::error_code ec; std::filesystem::remove_all(root, ec); });
        std::filesystem::create_directories(root);

        {
            std::ofstream out{ root / L"appearance.json", std::ios::binary };
            out << R"({"theme":"light"})";
        }
        ssh::Save(root / L"ssh.json", { ssh::Connection{ L"prod", L"10.0.0.1", L"ops", L"2222", {}, false } });

        const auto path = root / L"settings.json";
        const auto loaded = LoadOrInitializeSettings(path, root, L"http://127.0.0.1:7890");
        VERIFY_ARE_EQUAL(std::wstring{ L"light" }, loaded.appearance.theme);
        VERIFY_ARE_EQUAL(uint32_t{ 5 }, loaded.appearance.sessionPreviewLimit);
        VERIFY_ARE_EQUAL(std::wstring{ L"127.0.0.1" }, loaded.update.proxyHost);
        VERIFY_ARE_EQUAL(std::wstring{ L"7890" }, loaded.update.proxyPort);
        VERIFY_ARE_EQUAL(size_t{ 1 }, loaded.ssh.profiles.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"prod" }, loaded.ssh.profiles[0].name);
        VERIFY_IS_TRUE(std::filesystem::exists(root / L"appearance.json"));
        VERIFY_IS_TRUE(std::filesystem::exists(root / L"ssh.json"));
    }

    TEST_METHOD(ClampsPreviewLimitAndRejectsCorruptJsonWithoutOverwriting)
    {
        using namespace agent_dock;
        GUID id{};
        VERIFY_SUCCEEDED(CoCreateGuid(&id));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(id).c_str();
        const auto cleanup = wil::scope_exit([&] { std::error_code ec; std::filesystem::remove_all(root, ec); });
        std::filesystem::create_directories(root);

        const auto lowPath = root / L"low.json";
        {
            std::ofstream out{ lowPath, std::ios::binary };
            out << "{\n  // comment\n  \"appearance\": { \"theme\": \"dark\", \"sessionPreviewLimit\": 0 }\n}\n";
        }
        const auto low = ParseSettingsFile(lowPath);
        VERIFY_ARE_EQUAL(std::wstring{ L"dark" }, low.appearance.theme);
        VERIFY_ARE_EQUAL(uint32_t{ 1 }, low.appearance.sessionPreviewLimit);

        const auto highPath = root / L"high.json";
        {
            std::ofstream out{ highPath, std::ios::binary };
            out << R"({"appearance":{"sessionPreviewLimit":99}})";
        }
        VERIFY_ARE_EQUAL(uint32_t{ 50 }, ParseSettingsFile(highPath).appearance.sessionPreviewLimit);

        const auto corruptPath = root / L"corrupt.json";
        const std::string broken = "{ \"appearance\": { \"theme\": ";
        {
            std::ofstream out{ corruptPath, std::ios::binary };
            out << broken;
        }
        VERIFY_THROWS(ParseSettingsFile(corruptPath), std::invalid_argument);
        VERIFY_ARE_EQUAL(broken, ReadAllBytes(corruptPath));
    }

    TEST_METHOD(LoadsAndMergesSystemSshConfigReadOnly)
    {
        using namespace agent_dock::ssh;
        GUID id{};
        VERIFY_SUCCEEDED(CoCreateGuid(&id));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(id).c_str();
        const auto cleanup = wil::scope_exit([&] { std::error_code ec; std::filesystem::remove_all(root, ec); });
        std::filesystem::create_directories(root);

        const auto configPath = root / L"config";
        {
            std::ofstream out{ configPath, std::ios::binary };
            out << "# Global defaults\n"
                << "Host *\n"
                << "  ServerAliveInterval 60\n\n"
                << "Host prod web-* !blocked\n"
                << "  HostName 10.20.30.40\n"
                << "  Port 2200\n"
                << "  User deploy\n"
                << "  IdentityFile ~/.ssh/id_ed25519\n\n"
                << "Match host ignored.example\n"
                << "  HostName 1.2.3.4\n\n"
                << "Host bastion\n"
                << "  HostName bastion.internal\n";
        }

        const auto systemProfiles = LoadSystemConfig(configPath, root);
        VERIFY_ARE_EQUAL(size_t{ 2 }, systemProfiles.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"prod" }, systemProfiles[0].name);
        VERIFY_ARE_EQUAL(std::wstring{ L"10.20.30.40" }, systemProfiles[0].host);
        VERIFY_ARE_EQUAL(std::wstring{ L"2200" }, systemProfiles[0].port);
        VERIFY_ARE_EQUAL(std::wstring{ L"deploy" }, systemProfiles[0].user);
        VERIFY_IS_TRUE(systemProfiles[0].useKey);
        VERIFY_ARE_EQUAL((root / L".ssh" / L"id_ed25519").wstring(), systemProfiles[0].key);
        VERIFY_IS_TRUE(systemProfiles[0].fromSystemConfig);

        VERIFY_ARE_EQUAL(std::wstring{ L"bastion" }, systemProfiles[1].name);
        VERIFY_ARE_EQUAL(std::wstring{ L"bastion.internal" }, systemProfiles[1].host);
        VERIFY_ARE_EQUAL(std::wstring{ L"22" }, systemProfiles[1].port);
        VERIFY_IS_TRUE(systemProfiles[1].user.empty());
        VERIFY_IS_TRUE(systemProfiles[1].fromSystemConfig);

        const auto sysCmd = Commandline(L"ssh.exe", systemProfiles[0]);
        VERIFY_ARE_EQUAL(std::wstring{ L"\"ssh.exe\" -- prod" }, sysCmd);

        const Connection overrideProd{ L"prod", L"192.168.1.9", L"admin", L"22", {}, false, false };
        const auto merged = MergeProfiles({ overrideProd }, systemProfiles, true);
        VERIFY_ARE_EQUAL(size_t{ 2 }, merged.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"prod" }, merged[0].name);
        VERIFY_IS_FALSE(merged[0].fromSystemConfig);
        VERIFY_ARE_EQUAL(std::wstring{ L"192.168.1.9" }, merged[0].host);
        VERIFY_ARE_EQUAL(std::wstring{ L"bastion" }, merged[1].name);
        VERIFY_IS_TRUE(merged[1].fromSystemConfig);

        const auto disabledSync = MergeProfiles({ overrideProd }, systemProfiles, false);
        VERIFY_ARE_EQUAL(size_t{ 1 }, disabledSync.size());
    }

    TEST_METHOD(StartupBehaviorAndActiveSessionsSnapshotGuard)
    {
        using namespace agent_dock;
        GUID id{};
        VERIFY_SUCCEEDED(CoCreateGuid(&id));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(id).c_str();
        const auto cleanup = wil::scope_exit([&] { std::error_code ec; std::filesystem::remove_all(root, ec); });
        std::filesystem::create_directories(root);

        // 验证 startup.behavior 持久化与非法值回退。
        const auto settingsFile = root / L"dock-settings.json";
        DockSettings settings;
        settings.startup.behavior = L"restoreActiveSessions";
        SaveSettings(settingsFile, settings);
        VERIFY_ARE_EQUAL(std::wstring{ L"restoreActiveSessions" }, ParseSettingsFile(settingsFile).startup.behavior);

        const auto invalidStartupFile = root / L"invalid-startup.json";
        {
            std::ofstream out{ invalidStartupFile, std::ios::binary };
            out << R"({"startup":{"behavior":"unknownValue"}})";
        }
        VERIFY_ARE_EQUAL(std::wstring{ L"home" }, ParseSettingsFile(invalidStartupFile).startup.behavior);

        // 验证活跃会话快照收集、过滤与防误覆盖。
        WorkbenchSnapshot snapshot;
        WorkspaceView ws;
        ws.id = L"w1";
        ws.name = L"ProjA";
        AgentView agent;
        agent.agentId = L"a1";
        agent.name = L"Antigravity";
        SessionView s1;
        s1.key = { L"w1", L"a1", L"s1" };
        s1.name = L"会话一";
        s1.status.phase = InstancePhase::Running;
        s1.openedOrder = 2;
        SessionView s2;
        s2.key = { L"w1", L"a1", L"s2" };
        s2.name = L"会话二";
        s2.status.phase = InstancePhase::Running;
        s2.openedOrder = 1;
        SessionView s3;
        s3.key = { L"w1", L"a1", L"s3" };
        s3.name = L"已退出";
        s3.status.phase = InstancePhase::Exited;
        agent.sessions = { s1, s2, s3 };
        ws.agents = { agent };
        snapshot.workspaces = { ws };

        const auto running = CollectRunningSessions(snapshot);
        VERIFY_ARE_EQUAL(size_t{ 2 }, running.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"s2" }, running[0].appSessionId);
        VERIFY_ARE_EQUAL(std::wstring{ L"s1" }, running[1].appSessionId);

        const auto activeFile = root / L"last-active-sessions.json";
        SaveActiveSessions(activeFile, running);
        const auto loaded = LoadActiveSessions(activeFile);
        VERIFY_ARE_EQUAL(size_t{ 2 }, loaded.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"s2" }, loaded[0].appSessionId);

        // 启动后未观测到运行中会话前，空列表不能触发覆写。
        ActiveSessionSnapshotGuard guard;
        VERIFY_IS_FALSE(guard.ShouldPersist({}));
        VERIFY_IS_TRUE(guard.ShouldPersist(running));
        VERIFY_IS_FALSE(guard.ShouldPersist(running));
        VERIFY_IS_TRUE(guard.ShouldPersist({}));

        // 从快照中移除 s1 后，FilterValidActiveSessions 仅保留 s2 并带最新标题。
        snapshot.workspaces[0].agents[0].sessions[1].name = L"会话二改名";
        snapshot.workspaces[0].agents[0].sessions.erase(snapshot.workspaces[0].agents[0].sessions.begin());
        const auto filtered = FilterValidActiveSessions(loaded, snapshot);
        VERIFY_ARE_EQUAL(size_t{ 1 }, filtered.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"s2" }, filtered[0].appSessionId);
        VERIFY_ARE_EQUAL(std::wstring{ L"会话二改名" }, filtered[0].name);
    }
};

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <wil/resource.h>
#include <wil/result_macros.h>
#include <winrt/base.h>

#include "../../src/cascadia/TerminalApp/DockSettings.h"
#include "../../src/cascadia/TerminalApp/DockRemoteSyncCredentials.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>

#pragma comment(lib, "Advapi32.lib")
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "RuntimeObject.lib")

namespace
{
    void Require(bool condition, const char* message)
    {
        if (!condition)
        {
            std::fprintf(stderr, "FAIL: %s\n", message);
            throw std::runtime_error(message);
        }
    }

    std::string ReadAllText(const std::filesystem::path& path)
    {
        std::ifstream input{ path, std::ios::binary };
        Require(static_cast<bool>(input), "ReadAllText open file");
        std::ostringstream buffer;
        buffer << input.rdbuf();
        return buffer.str();
    }

    void TestSettingsRoundTripAndNoToken(const std::filesystem::path& fixtureDir)
    {
        const auto settingsPath = fixtureDir / L"dock-settings.json";
        agent_dock::DockSettings original;
        original.appearance.theme = L"dark";
        original.appearance.sessionPreviewLimit = 12;
        original.startup.behavior = L"restoreActiveSessions";
        original.remoteSync.enabled = true;
        original.remoteSync.serverUrl = L"https://ymc.pub:8080/dock";
        original.remoteSync.deviceName = L"Office-PC";
        original.remoteSync.deviceId = L"123e4567-e89b-12d3-a456-426614174000";

        agent_dock::SaveSettings(settingsPath, original);

        const auto serialized = ReadAllText(settingsPath);
        Require(serialized.find("\"remoteSync\"") != std::string::npos, "Serialized JSONC should contain remoteSync block");
        Require(serialized.find("\"token\"") == std::string::npos, "Serialized JSONC must NEVER contain \"token\"");

        const auto parsed = agent_dock::ParseSettingsFile(settingsPath);
        Require(parsed.remoteSync.enabled == true, "Parsed remoteSync.enabled");
        Require(parsed.remoteSync.serverUrl == original.remoteSync.serverUrl, "Parsed remoteSync.serverUrl");
        Require(parsed.remoteSync.deviceName == original.remoteSync.deviceName, "Parsed remoteSync.deviceName");
        Require(parsed.remoteSync.deviceId == original.remoteSync.deviceId, "Parsed remoteSync.deviceId");
        Require(parsed.appearance.theme == L"dark", "Parsed appearance.theme");
        std::puts("SettingsRoundTripAndNoToken=PASS");
    }

    void TestLegacySettingsBackwardCompatible(const std::filesystem::path& fixtureDir)
    {
        const auto legacyPath = fixtureDir / L"legacy-dock-settings.json";
        {
            std::ofstream out{ legacyPath, std::ios::binary | std::ios::trunc };
            out << "{\n"
                << "  // Legacy settings without remoteSync\n"
                << "  \"appearance\": {\n"
                << "    \"theme\": \"light\",\n"
                << "    \"sessionPreviewLimit\": 8\n"
                << "  },\n"
                << "  \"startup\": {\n"
                << "    \"behavior\": \"home\"\n"
                << "  }\n"
                << "}\n";
        }

        const auto parsed = agent_dock::ParseSettingsFile(legacyPath);
        Require(parsed.appearance.theme == L"light", "Legacy appearance.theme");
        Require(parsed.appearance.sessionPreviewLimit == 8, "Legacy sessionPreviewLimit");
        Require(parsed.remoteSync.enabled == false, "Legacy remoteSync.enabled default false");
        Require(parsed.remoteSync.serverUrl.empty(), "Legacy remoteSync.serverUrl default empty");
        Require(parsed.remoteSync.deviceName.empty(), "Legacy remoteSync.deviceName default empty");
        Require(parsed.remoteSync.deviceId.empty(), "Legacy remoteSync.deviceId default empty");
        std::puts("LegacySettingsBackwardCompatible=PASS");
    }

    void TestNormalizeAgentWsUrl()
    {
        using agent_dock::remote_sync::NormalizeAgentWsUrl;

        Require(NormalizeAgentWsUrl(L"https://ymc.pub:8080/dock") == L"wss://ymc.pub:8080/dock/ws/agent", "https -> wss with /ws/agent");
        Require(NormalizeAgentWsUrl(L"https://ymc.pub:8080/dock/") == L"wss://ymc.pub:8080/dock/ws/agent", "https trailing slash");
        Require(NormalizeAgentWsUrl(L"https://ymc.pub:8080/dock///") == L"wss://ymc.pub:8080/dock/ws/agent", "https multiple trailing slashes");
        Require(NormalizeAgentWsUrl(L"http://127.0.0.1:3080/dock") == L"ws://127.0.0.1:3080/dock/ws/agent", "http -> ws");
        Require(NormalizeAgentWsUrl(L"wss://ymc.pub:8080/dock/ws/agent") == L"wss://ymc.pub:8080/dock/ws/agent", "wss already /ws/agent");
        Require(NormalizeAgentWsUrl(L"wss://ymc.pub:8080/dock/ws/agent/") == L"wss://ymc.pub:8080/dock/ws/agent", "wss already /ws/agent with trailing slash");
        Require(NormalizeAgentWsUrl(L"ws://127.0.0.1:3080/ws/agent") == L"ws://127.0.0.1:3080/ws/agent", "ws already /ws/agent");
        Require(NormalizeAgentWsUrl(L"  HTTPS://ymc.pub:8080/dock/ \t\r\n") == L"wss://ymc.pub:8080/dock/ws/agent", "case-insensitive scheme and whitespace trim");
        Require(NormalizeAgentWsUrl(L"HTTP://localhost:3080") == L"ws://localhost:3080/ws/agent", "root host without path");

        Require(!NormalizeAgentWsUrl(L"").has_value(), "empty string rejected");
        Require(!NormalizeAgentWsUrl(L"   \t ").has_value(), "whitespace-only rejected");
        Require(!NormalizeAgentWsUrl(L"ftp://host/dock").has_value(), "ftp scheme rejected");
        Require(!NormalizeAgentWsUrl(L"https://").has_value(), "empty host rejected");
        Require(!NormalizeAgentWsUrl(L"https:///dock").has_value(), "missing host before path rejected");
        Require(!NormalizeAgentWsUrl(L"ymc.pub:8080/dock").has_value(), "missing scheme rejected");
        Require(!NormalizeAgentWsUrl(L"https://ymc.pub:8080/my dock").has_value(), "embedded whitespace rejected");
        std::puts("NormalizeAgentWsUrl=PASS");
    }

    void TestEnsureDeviceId()
    {
        using agent_dock::remote_sync::EnsureDeviceId;

        Require(EnsureDeviceId(L"my-device-01") == L"my-device-01", "EnsureDeviceId preserves non-empty ID");
        Require(EnsureDeviceId(L"  my-device-02 \t") == L"my-device-02", "EnsureDeviceId trims whitespace");

        const auto generated1 = EnsureDeviceId(L"");
        const auto generated2 = EnsureDeviceId(L"   \r\n ");
        const std::wregex uuidPattern(L"^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$");
        Require(std::regex_match(generated1, uuidPattern), "EnsureDeviceId generates lowercase hyphenated UUID for empty");
        Require(std::regex_match(generated2, uuidPattern), "EnsureDeviceId generates lowercase hyphenated UUID for whitespace");
        Require(generated1 != generated2, "EnsureDeviceId generates distinct UUIDs");
        std::puts("EnsureDeviceId=PASS");
    }

    void TestCredentialsRoundTrip()
    {
        using namespace agent_dock::remote_sync;

        Require(std::wstring_view{ TokenCredentialTarget } == L"AgentDock/RemoteSync/Token", "TokenCredentialTarget constant");

        const auto uniqueSuffix = EnsureDeviceId(L"");
        const std::wstring testTarget = L"AgentDock/RemoteSync/TestToken-" + uniqueSuffix;
        const auto cleanup = wil::scope_exit([&] {
            try { RemoveToken(testTarget); } catch (...) {}
        });

        // Initially absent
        Require(!HasToken(testTarget), "HasToken false initially");
        Require(!ReadToken(testTarget).has_value(), "ReadToken nullopt initially");

        // RemoveToken on non-existent target should ignore ERROR_NOT_FOUND
        RemoveToken(testTarget);

        // Save and read back
        SaveToken(L"dock-secret-token-12345", testTarget);
        Require(HasToken(testTarget), "HasToken true after SaveToken");
        const auto readBack = ReadToken(testTarget);
        Require(readBack.has_value() && *readBack == "dock-secret-token-12345", "ReadToken matches saved value");

        // Overwrite existing token
        SaveToken(L"updated-token-xyz", testTarget);
        const auto updated = ReadToken(testTarget);
        Require(updated.has_value() && *updated == "updated-token-xyz", "ReadToken matches overwritten value");

        // Validation errors
        bool threwEmpty = false;
        try { SaveToken(L"", testTarget); } catch (const std::invalid_argument&) { threwEmpty = true; }
        Require(threwEmpty, "SaveToken rejects empty token");

        bool threwNewline = false;
        try { SaveToken(L"bad\ntoken", testTarget); } catch (const std::invalid_argument&) { threwNewline = true; }
        Require(threwNewline, "SaveToken rejects newline");

        bool threwTooLong = false;
        try { SaveToken(std::wstring(1023, L'a'), testTarget); } catch (const std::invalid_argument&) { threwTooLong = true; }
        Require(threwTooLong, "SaveToken rejects > 1022 UTF-8 bytes");

        // Remove and verify absent
        RemoveToken(testTarget);
        Require(!HasToken(testTarget), "HasToken false after RemoveToken");
        Require(!ReadToken(testTarget).has_value(), "ReadToken nullopt after RemoveToken");
        std::puts("CredentialsRoundTrip=PASS");
    }
}

int main(int argc, char** argv)
{
    try
    {
        const std::filesystem::path fixtureDir = argc > 1
            ? std::filesystem::path{ argv[1] }
            : std::filesystem::temp_directory_path() / L"agent-dock-remote-sync-test";
        std::filesystem::create_directories(fixtureDir);

        TestSettingsRoundTripAndNoToken(fixtureDir);
        TestLegacySettingsBackwardCompatible(fixtureDir);
        TestNormalizeAgentWsUrl();
        TestEnsureDeviceId();
        TestCredentialsRoundTrip();
        std::puts("ALL_REMOTE_SYNC_TESTS=PASS");
        return 0;
    }
    catch (const std::exception& ex)
    {
        std::fprintf(stderr, "Exception: %s\n", ex.what());
        return 1;
    }
    catch (...)
    {
        std::fprintf(stderr, "Unknown exception\n");
        return 2;
    }
}

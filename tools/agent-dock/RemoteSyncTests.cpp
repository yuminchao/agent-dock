#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <wil/resource.h>
#include <wil/result_macros.h>
#include <winrt/base.h>

#include "../../src/cascadia/TerminalApp/DockRemoteProjects.h"
#include "../../src/cascadia/TerminalApp/DockSettings.h"
#include "../../src/cascadia/TerminalApp/DockBotTurns.h"
#include "../../src/cascadia/TerminalApp/DockSessionCatalog.h"
#include "../../src/cascadia/TerminalApp/DockBotState.h"
#include "../../src/cascadia/TerminalApp/DockActiveSessions.h"
#include "../../src/cascadia/TerminalApp/DockRemoteSyncCredentials.h"
#include "../../src/cascadia/TerminalApp/DockRemoteSync.h"

#include <thread>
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

    void TestDefaultBot(const std::filesystem::path& fixtureDir)
    {
        using namespace agent_dock;
        const auto directory = fixtureDir / L"default-bot";
        const auto path = directory / L"bot.json";
        Require(UpdateBotState(directory, [](BotState& state) {
                    state.agent = L"codex";
                    return false;
                }).agent.empty(), "cancelled edit returns committed state");
        Require(LoadBotState(directory).agent.empty(), "initialize empty bot state");
        UpdateBotState(directory, [](BotState& state) {
            state.agent = L"codex";
            state.bindings[L"codex"] = { L"native-1", 42 };
            return true;
        });
        UpdateBotState(directory, [](BotState& state) {
            state.Select(L"claude-code");
            return true;
        });
        const auto secondWindow = LoadBotState(directory);
        Require(secondWindow.pendingAgent == L"claude-code", "defer switch until history handoff");
        Require(secondWindow.agent == L"codex", "second window sees agent selection");
        Require(secondWindow.bindings.at(L"codex").nativeId == L"native-1", "exact saved native ID");
        Require(secondWindow.bindings.at(L"codex").appliedThrough == 42, "saved handoff progress");

        {
            std::ofstream broken{ path, std::ios::binary | std::ios::trunc };
            broken << "{broken";
        }
        bool rejected{};
        try
        {
            UpdateBotState(directory, [](BotState&) { return true; });
        }
        catch (const std::runtime_error&)
        {
            rejected = true;
        }
        Require(rejected && ReadAllText(path) == "{broken", "preserve corrupt configuration");

        auto claim = TryClaimDefaultBotWindow();
        Require(BotWindowOwned(), "settings detect running owner");
        Require(WaitForSingleObject(claim.get(), 0) == WAIT_TIMEOUT, "settings do not signal focus");
        Require(claim.get() && !TryClaimDefaultBotWindow().get(), "one bot owner per user");
        Require(RequestBotFocus(), "notify current owner");
        Require(WaitForSingleObject(claim.get(), 0) == WAIT_OBJECT_0, "owner receives focus");
        Require(WaitForSingleObject(claim.get(), 0) == WAIT_TIMEOUT, "consume once");
        claim.reset();
        Require(!BotWindowOwned(), "settings check does not claim owner");
        Require(!secondWindow.CanReplace(L"codex", L""), "resume unless explicitly confirmed");
        Require(!secondWindow.CanReplace(L"claude-code", L"native-1"), "different agent");
        Require(!secondWindow.CanReplace(L"codex", L"old"), "stale failure");
        Require(secondWindow.CanReplace(L"codex", L"native-1"), "confirmed failed binding");
        const auto cursor = directory / L"test.cursor";
        const auto sessions = directory / L"sessions";
        const auto archive = directory / L"archived_sessions";
        std::filesystem::create_directories(sessions / L"2026/12/19");
        const auto source = sessions / L"rollout-native-1.jsonl";
        Json::Value checkpoint;
        checkpoint["native_session_id"] = "native-1";
        checkpoint["source_path"] = winrt::to_string(source.wstring());
        checkpoint["file_identity"] = "identity";
        checkpoint["offset"] = 1;
        checkpoint["skip_partial"] = false;
        std::ofstream{cursor} << checkpoint;
        Require(DockSessionCatalog::ProvenMissing(cursor, "native-1", sessions), "known file missing");
        Require(!DockSessionCatalog::ProvenMissing(cursor, "other", sessions), "different native");
        Require(!DockSessionCatalog::ProvenMissing(cursor, "native-1", directory / L"other"), "wrong profile");
        std::ofstream{source} << R"({"type":"session_meta","payload":{"id":"native-1","source":"cli"}})" << '\n';
        Require(!DockSessionCatalog::ProvenMissing(cursor, "native-1", sessions), "source returned");
        const auto moved = sessions / L"2026/12/19" / source.filename();
        std::filesystem::rename(source, moved);
        Require(!DockSessionCatalog::ProvenMissing(cursor, "native-1", sessions), "moved Codex session");
        std::filesystem::create_directories(archive);
        std::filesystem::rename(moved, archive / source.filename());
        Require(!DockSessionCatalog::ProvenMissing(cursor, "native-1", sessions), "archived Codex session");
        const auto renamed = archive / L"renamed.jsonl";
        std::filesystem::rename(archive / source.filename(), renamed);
        Require(!DockSessionCatalog::ProvenMissing(cursor, "native-1", sessions), "archived ID in metadata");
        std::ofstream{renamed} << "{broken\n";
        Require(!DockSessionCatalog::ProvenMissing(cursor, "native-1", sessions), "incomplete archive metadata");
        std::ofstream{renamed} << R"({"type":"session_meta","payload":{"id":"native-2","source":"cli"}})" << '\n';
        Require(DockSessionCatalog::ProvenMissing(cursor, "native-1", sessions), "unrelated archive");
        const auto projects = directory / L"projects";
        std::filesystem::create_directories(projects / L"old");
        std::filesystem::create_directories(projects / L"new");
        checkpoint["source_path"] = winrt::to_string((projects / L"old/native-1.jsonl").wstring());
        std::ofstream{cursor} << checkpoint;
        Require(DockSessionCatalog::ProvenMissing(cursor, "native-1", projects), "Claude profile isolated from Codex");
        std::ofstream{projects / L"new/native-1.jsonl"} << R"({"sessionId":"native-1"})" << '\n';
        Require(!DockSessionCatalog::ProvenMissing(cursor, "native-1", projects), "moved Claude session");
        const auto original = ReadAllText(cursor);
        const auto candidate = projects / L"new/native-2.jsonl";
        std::ofstream{candidate} << "{}\n";
        DockNativeTranscript replacement{cursor};
        replacement.AttachBot(candidate, "native-2", {});
        Require(ReadAllText(cursor) == original, "candidate leaves previous cursor intact");
        const auto records = replacement.Read(candidate);
        Require(records.size() == 1, "replacement starts with its own history");
        replacement.Commit(records.front());
        DockNativeTranscript reopened{cursor};
        reopened.AttachBot(candidate, "native-2", {});
        Require(!reopened.HasUnread(), "resume replacement at its own offset");
        Require(ReadAllText(cursor) == original, "previous cursor survives candidate commits");
        DockNativeTranscript retry{cursor};
        bool mismatch{};
        try { retry.AttachBot(candidate, "native-2", "wrong-identity"); }
        catch (const std::runtime_error&) { mismatch = true; }
        Require(mismatch, "reject changed candidate identity");
        mismatch = false;
        try { retry.AttachBot(candidate, "native-2", "wrong-identity"); }
        catch (const std::runtime_error&) { mismatch = true; }
        Require(mismatch, "failed attach must not bypass identity verification on retry");
        retry.AttachBot(candidate, "native-2", {});
        Require(!retry.HasUnread(), "retry resumes the same cursor");
        std::filesystem::remove(candidate);
        Require(DockSessionCatalog::ProvenMissing(cursor, "native-2", projects), "replacement uses its own checkpoint for recovery");
        Require(!RequestBotFocus(), "no stale owner");
        Require(!secondWindow.AcceptsLaunch(L"claude-code"), "reject stale executable");
        Require(secondWindow.AcceptsLaunch(L"codex"), "allow matching executable");
        Require(TryClaimDefaultBotWindow().get() != nullptr, "next window can claim after closing");

        WorkbenchSnapshot snapshot;
        auto& workspace = snapshot.workspaces.emplace_back();
        auto& agent = workspace.agents.emplace_back();
        auto& ordinary = agent.sessions.emplace_back();
        ordinary.status.phase = InstancePhase::Running;
        ordinary.key.appSessionId = L"project";
        auto& bot = agent.sessions.emplace_back();
        bot.status.phase = InstancePhase::Running;
        bot.key.appSessionId = L"bot";
        bot.owner = DefaultBotOwner;
        const auto running = CollectRunningSessions(snapshot);
        Require(running.size() == 1 && running.front().appSessionId == L"project", "only projects enter the remote session list");
    }

    void TestSettingsRoundTripAndNoToken(const std::filesystem::path& fixtureDir)
    {
        const auto settingsPath = fixtureDir / L"dock-settings.json";
        agent_dock::DockSettings original;
        original.appearance.theme = L"dark";
        original.appearance.sessionPreviewLimit = 12;
        original.startup.behavior = L"restoreActiveSessions";
        original.remoteSync.enabled = true;
        original.remoteSync.allowDesktop = true;
        original.remoteSync.serverUrl = L"https://ymc.pub:8080/dock";
        original.remoteSync.deviceName = L"Office-PC";
        original.remoteSync.deviceId = L"123e4567-e89b-12d3-a456-426614174000";

        using namespace agent_dock::remote_projects;
        const auto catalog = Discover(L"s", L"A", R"({"type":"desktop_catalog","devices":[{"deviceId":"A","sessions":[]},{"deviceId":"B","sessions":[{"workspaceId":"w","sessionId":"id","runId":"live"},{"workspaceId":"dead","sessionId":"id"}]},{"deviceId":"C","sessions":[]}]})");
        Require(catalog.devices.size() == 2 && catalog.projects.size() == 1 && catalog.sessions.size() == 1, "local, idle and legacy filtered");
        const ProjectKey key{ L"s", L"B", L"w" };
        const auto named = Discover(L"s", L"A", R"({"type":"desktop_catalog","devices":[{"deviceId":"B","sessions":[
            {"workspaceId":"w","sessionId":"a","runId":"1","agentId":"9d4b44c0-fa79-48b3-a832-3e8173406af0","agentName":"Claude Code"},
            {"workspaceId":"w","sessionId":"b","runId":"2","agentId":"751991c9-4f61-47a9-bc73-4b913dae01e0"}]}]})");
        Require(named.sessions.at(key).at(0).agent == L"Claude Code" && named.sessions.at(key).at(1).agent == L"Agent",
                "agent labels use names and never GUIDs");
        Require(Add(original.remoteProjects, catalog, key) && Add(original.remoteProjects, catalog, key) &&
                original.remoteProjects.size() == 1 && !Add(original.remoteProjects, {}, key), "dedupe and revalidate");
        original.remoteProjects.at(key).machineExpanded = false;
        agent_dock::SaveSettings(settingsPath, original);
        Require(agent_dock::ParseSettingsFile(settingsPath).remoteProjects == original.remoteProjects, "remote reference roundtrip");

        const auto serialized = ReadAllText(settingsPath);
        Require(serialized.find("\"remoteSync\"") != std::string::npos, "Serialized JSONC should contain remoteSync block");
        Require(serialized.find("\"token\"") == std::string::npos, "Serialized JSONC must NEVER contain \"token\"");

        const auto parsed = agent_dock::ParseSettingsFile(settingsPath);
        Require(parsed.remoteSync.enabled == true, "Parsed remoteSync.enabled");
        Require(parsed.remoteSync.allowDesktop, "Explicit desktop grant persisted");
        Require(parsed.remoteSync.serverUrl == original.remoteSync.serverUrl, "Parsed remoteSync.serverUrl");
        Require(parsed.remoteSync.deviceName == original.remoteSync.deviceName, "Parsed remoteSync.deviceName");
        Require(parsed.remoteSync.deviceId == original.remoteSync.deviceId, "Parsed remoteSync.deviceId");
        Require(parsed.appearance.theme == L"dark", "Parsed appearance.theme");
        auto directory = catalog;
        const ProjectKey second{ L"s", L"C", L"w" }, third{ L"s", L"B", L"a" };
        directory.projects[L"C"][L"w"] = L"same";
        directory.projects[L"B"][L"a"] = L"same";
        directory.sessions[second] = directory.sessions.at(key);
        directory.sessions[third] = directory.sessions.at(key);
        std::thread writer([&] {
            agent_dock::EditSettings(settingsPath, [&](auto& settings) {
                Sleep(25);
                Add(settings.remoteProjects, directory, second);
                Add(settings.remoteProjects, directory, third);
            });
        });
        agent_dock::EditSettings(settingsPath, [](auto& settings) {
            Sleep(25);
            settings.appearance.theme = L"light";
        });
        writer.join();
        const auto restarted = agent_dock::ParseSettingsFile(settingsPath);
        const auto& refs = restarted.remoteProjects;
        Require(restarted.appearance.theme == L"light" && refs.size() == 3 && refs.at(key).order < refs.at(second).order &&
                refs.at(second).order < refs.at(third).order && refs.at(third).machineOrder == refs.at(key).machineOrder &&
                refs.at(third).machineOrder < refs.at(second).machineOrder, "concurrent edits and persisted group order");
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
        Require(!parsed.remoteSync.allowDesktop, "No automatic desktop grant");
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

    bool IsValidUtf8(std::string_view s)
    {
        size_t i = 0;
        while (i < s.size())
        {
            const auto c = static_cast<unsigned char>(s[i]);
            if (c <= 0x7F)
            {
                i += 1;
            }
            else if ((c & 0xE0) == 0xC0)
            {
                if (i + 1 >= s.size() || (static_cast<unsigned char>(s[i + 1]) & 0xC0) != 0x80)
                    return false;
                i += 2;
            }
            else if ((c & 0xF0) == 0xE0)
            {
                if (i + 2 >= s.size() ||
                    (static_cast<unsigned char>(s[i + 1]) & 0xC0) != 0x80 ||
                    (static_cast<unsigned char>(s[i + 2]) & 0xC0) != 0x80)
                    return false;
                i += 3;
            }
            else if ((c & 0xF8) == 0xF0)
            {
                if (i + 3 >= s.size() ||
                    (static_cast<unsigned char>(s[i + 1]) & 0xC0) != 0x80 ||
                    (static_cast<unsigned char>(s[i + 2]) & 0xC0) != 0x80 ||
                    (static_cast<unsigned char>(s[i + 3]) & 0xC0) != 0x80)
                    return false;
                i += 4;
            }
            else
            {
                return false;
            }
        }
        return true;
    }

    void TestAppendUtf8RingBuffer()
    {
        using agent_dock::remote_sync::AppendUtf8RingBuffer;

        // 3-byte Chinese characters: "A你好世界" = 1 + 3*4 = 13 bytes; maxBytes=10 -> trims "A你" -> "好世界" (9 bytes)
        std::string buf;
        AppendUtf8RingBuffer(buf, "A\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C", 10);
        Require(buf.size() <= 10, "Chinese ring buffer size <= maxBytes");
        Require(!buf.empty() && (static_cast<unsigned char>(buf[0]) & 0xC0) != 0x80, "Chinese ring buffer no leading continuation byte");
        Require(IsValidUtf8(buf), "Chinese ring buffer is valid UTF-8");
        Require(buf == "\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C", "Chinese ring buffer equals 好世界");

        // 4-byte Emoji: "X😀🎉🚀" = 1 + 4*3 = 13 bytes; maxBytes=10 -> trims "X😀" -> "🎉🚀" (8 bytes)
        std::string emojiBuf;
        AppendUtf8RingBuffer(emojiBuf, "X\xF0\x9F\x98\x80\xF0\x9F\x8E\x89\xF0\x9F\x9A\x80", 10);
        Require(emojiBuf.size() <= 10, "Emoji ring buffer size <= maxBytes");
        Require(!emojiBuf.empty() && (static_cast<unsigned char>(emojiBuf[0]) & 0xC0) != 0x80, "Emoji ring buffer no leading continuation byte");
        Require(IsValidUtf8(emojiBuf), "Emoji ring buffer is valid UTF-8");
        Require(emojiBuf == "\xF0\x9F\x8E\x89\xF0\x9F\x9A\x80", "Emoji ring buffer equals 🎉🚀");

        // Incremental appends
        std::string inc;
        AppendUtf8RingBuffer(inc, "hello ", 8);
        AppendUtf8RingBuffer(inc, "world", 8);
        Require(inc == "lo world", "Incremental ASCII ring buffer");
        std::puts("AppendUtf8RingBuffer=PASS");
    }

    void TestBase64Encode()
    {
        using agent_dock::remote_sync::Base64Encode;

        Require(Base64Encode("") == "", "Base64 empty");
        Require(Base64Encode("f") == "Zg==", "Base64 1 byte");
        Require(Base64Encode("fo") == "Zm8=", "Base64 2 bytes");
        Require(Base64Encode("foo") == "Zm9v", "Base64 3 bytes");
        Require(Base64Encode("foobar") == "Zm9vYmFy", "Base64 6 bytes");
        Require(Base64Encode("\xE4\xBD\xA0\xE5\xA5\xBD") == "5L2g5aW9", "Base64 UTF-8 你好");
        std::puts("Base64Encode=PASS");
    }

    // 校验 WinHTTP 常见错误与未知错误的中文说明。
    // Args: 无。Returns: 无。Raises: 断言失败抛出 std::runtime_error。
    void TestDescribeWinHttpError()
    {
        using agent_dock::remote_sync::DescribeWinHttpError;
        Require(DescribeWinHttpError(12175).starts_with(L"TLS 证书校验失败"), "TLS failure");
        Require(DescribeWinHttpError(12007) == L"域名解析失败", "DNS failure");
        Require(DescribeWinHttpError(12029).starts_with(L"无法连接到服务端"), "Connect failure");
        Require(DescribeWinHttpError(12002) == L"连接超时", "Timeout");
        Require(DescribeWinHttpError(12030) == L"连接被重置或中断", "Reset");
        Require(DescribeWinHttpError(12031) == L"连接被重置或中断", "Aborted");
        Require(DescribeWinHttpError(98765) == L"WinHTTP 错误 98765", "Unknown error");
        std::puts("DescribeWinHttpError=PASS");
    }

    void TestNextReconnectAction()
    {
        using namespace agent_dock::remote_sync;

        const auto replaced = NextReconnectAction(CloseCodeReplaced, 101, 0);
        Require(!replaced.shouldRetry, "CloseCode 4001 must not auto-retry");
        Require(replaced.delayMs == 0, "CloseCode 4001 delayMs == 0");
        Require(replaced.nextState == RemoteSyncState::Replaced, "CloseCode 4001 nextState == Replaced");

        const auto authFailed = NextReconnectAction(0, 401, 0);
        Require(!authFailed.shouldRetry, "HTTP 401 must not auto-retry");
        Require(authFailed.delayMs == 0, "HTTP 401 delayMs == 0");
        Require(authFailed.nextState == RemoteSyncState::AuthFailed, "HTTP 401 nextState == AuthFailed");

        const uint32_t expectedDelays[] = { 1000, 2000, 4000, 8000, 16000, 30000, 30000 };
        for (uint32_t attempt = 0; attempt < 7; ++attempt)
        {
            const auto d = NextReconnectAction(1006, 101, attempt);
            Require(d.shouldRetry, "Ordinary disconnect should retry");
            Require(d.nextState == RemoteSyncState::Reconnecting, "Ordinary disconnect nextState == Reconnecting");
            Require(d.delayMs == expectedDelays[attempt], "Ordinary disconnect exponential backoff");
        }
        std::puts("NextReconnectAction=PASS");
    }

    void TestDockRemoteSyncCrossWindowRouting()
    {
        using namespace agent_dock::remote_sync;

        DockRemoteSync sync{ L"0.1.18" };
        std::wstring w1Session, w2Session;
        std::string w1Input, w2Input;
        int w1Calls = 0, w2Calls = 0;

        sync.RegisterWindow(1, [&](std::wstring sid, std::string data, std::wstring, uint64_t) {
            ++w1Calls;
            w1Session = std::move(sid);
            w1Input = std::move(data);
        });
        sync.RegisterWindow(2, [&](std::wstring sid, std::string data, std::wstring, uint64_t) {
            ++w2Calls;
            w2Session = std::move(sid);
            w2Input = std::move(data);
        });

        RemoteSessionDescriptor s1{ L"s1", L"ws1", L"Workspace1", L"codex", L"Codex", L"Session 1", 120, 36 };
        RemoteSessionDescriptor s2{ L"s2", L"ws2", L"Workspace2", L"claude", L"Claude", L"Session 2", 100, 30 };
        RemoteSessionDescriptor s3{ L"s3", L"ws2", L"Workspace2", L"claude", L"Claude", L"Session 3", 100, 30 };

        sync.UpdateWindowSessions(1, { s1 });
        sync.UpdateWindowSessions(2, { s2, s3 });
        Require(sync.SyncedSessionCount() == 3, "Cross-window aggregated session count == 3");

        Require(sync.DispatchRemoteInputForTest(L"s1", "hello\r"), "Route s1 to window 1");
        Require(w1Calls == 1 && w1Session == L"s1" && w1Input == "hello\r", "Window 1 received s1 input");
        Require(w2Calls == 0, "Window 2 not called for s1");

        Require(sync.DispatchRemoteInputForTest(L"s2", "world\r"), "Route s2 to window 2");
        Require(w2Calls == 1 && w2Session == L"s2" && w2Input == "world\r", "Window 2 received s2 input");
        Require(w1Calls == 1, "Window 1 not called for s2");

        Require(!sync.DispatchRemoteInputForTest(L"unknown-session", "x"), "Unknown session returns false");
        Require(w1Calls == 1 && w2Calls == 1, "Unknown session invokes no callbacks");

        sync.SeedSessionSnapshot(L"s2", 100, 30, "initial output");
        sync.PushSessionOutput(L"s2", "\r\nmore output");

        sync.UnregisterWindow(1);
        Require(sync.SyncedSessionCount() == 2, "After UnregisterWindow(1), count == 2");
        Require(!sync.DispatchRemoteInputForTest(L"s1", "after-close"), "Unregistered window session returns false");
        Require(sync.DispatchRemoteInputForTest(L"s3", "still-alive"), "Remaining window session still routes");
        Require(w2Calls == 2 && w2Session == L"s3" && w2Input == "still-alive", "Window 2 received s3 input");
        std::puts("DockRemoteSyncCrossWindowRouting=PASS");
    }

    void TestDockRemoteSyncConfigureStates()
    {
        using namespace agent_dock::remote_sync;

        Require(!DefaultDeviceName().empty(), "DefaultDeviceName non-empty");

        DockRemoteSync sync{ L"0.1.18" };
        Require(sync.CurrentState() == RemoteSyncState::Disabled, "Initial state is Disabled");
        Require(!sync.SendDesktop(sync.Desktop().epoch, R"({"type":"subscribe"})"), "No offline subscriptions");
        Require(DesktopTarget(L"http://host").empty(), "No insecure desktop credentials");
        Require(!HasDesktopHeader("") && !HasDesktopHeader("bad\n"), "No redirect restriction without a usable desktop header");
        Require(HasDesktopHeader("test"), "Desktop token needs redirect protection");
        const auto moved = TerminalRunId(42, L"first");
        Require(moved == TerminalRunId(42, L"first"), "Transfer retains instance");
        Require(moved != TerminalRunId(42, L"second"), "Reconnect replaces instance");
        Require(moved != TerminalRunId(43, L"first"), "New content replaces instance");
        Require(DesktopTarget(L"https://user@host").empty(), "No inline credentials");
        Require(DesktopTarget(L"https://a/A") != DesktopTarget(L"https://a/a"), "Case sensitive paths");
        Require(DesktopTarget(L"https://a/") == DesktopTarget(L"wss://a/ws/agent"), "Normalized endpoint");

        RemoteSyncState lastCallbackState = RemoteSyncState::Disabled;
        int callbackCount = 0;
        std::wstring lastDetail;
        sync.SetStatusCallback([&](RemoteSyncState st, size_t, std::wstring detail) {
            lastDetail = std::move(detail);
            lastCallbackState = st;
            ++callbackCount;
        });

        agent_dock::DockRemoteSyncSettings badTokenSettings;
        badTokenSettings.enabled = true;
        badTokenSettings.serverUrl = L"https://ymc.pub:8080/dock";
        sync.Configure(badTokenSettings, std::string{});
        Require(sync.CurrentState() == RemoteSyncState::Misconfigured, "Empty token -> Misconfigured");
        Require(lastCallbackState == RemoteSyncState::Misconfigured && callbackCount >= 1, "Status callback notified Misconfigured");
        Require(lastDetail == L"缺少接入密钥", "Missing token detail");
        sync.UpdateWindowSessions(1, {});
        Require(lastDetail == L"缺少接入密钥", "Session refresh retains detail");
        Require(sync.CurrentStatus().detail == lastDetail, "Settings reload retains detail");

        agent_dock::DockRemoteSyncSettings badUrlSettings;
        badUrlSettings.enabled = true;
        badUrlSettings.serverUrl = L"ftp://invalid.host/dock";
        sync.Configure(badUrlSettings, std::string{ "secret-token" });
        Require(sync.CurrentState() == RemoteSyncState::Misconfigured, "Invalid URL -> Misconfigured");
        Require(lastDetail == L"服务端地址无效", "Invalid URL detail");

        agent_dock::DockRemoteSyncSettings disabledSettings;
        disabledSettings.enabled = false;
        disabledSettings.serverUrl = L"https://ymc.pub:8080/dock";
        sync.Configure(disabledSettings, std::string{ "secret-token" });
        Require(sync.CurrentState() == RemoteSyncState::Disabled, "enabled=false -> Disabled");
        Require(lastCallbackState == RemoteSyncState::Disabled, "Status callback notified Disabled");
        Require(lastDetail.empty(), "Disabled clears detail");
        std::puts("DockRemoteSyncConfigureStates=PASS");
    }
}

int main(int argc, char** argv)
{
    using namespace agent_dock::remote_projects;
    Require(!CanReply(true,false,true,true),"wait for snapshot");
    Require(!CanReply(true,true,true,false),"replaced");
    Require(!CanReply(false,true,true,true),"unfocused");
    Require(!CanReply(true,true,false,true),"inactive");
    Require(CanReply(true,true,true,true),"ready");
    DisplayFilter display;
    Require(display.Feed(L"a\033]52;c;QQ") == L"a" && display.Feed(L"==\033") == L"" &&
            display.Feed(L"\\b\033[?25") == L"b" && display.Feed(L"lc") == L"c", "discard split OSC and private CSI");
    Require(display.Feed(L"\033Psecret\033\\\033(Bok") == L"ok", "discard DCS and charset selection");
    Require(display.Feed(L"ok\033[3") == L"ok" && display.Feed(L"1m") == L"\033[31m", "split color");
    Require(display.Feed(L"\033]52;c;QQ==\007\033[6n\x009d").find_first_of(L"\033\007\x009d") == std::wstring::npos, "block terminal side effects");
    const ProjectKey b{ L"s", L"B", L"w" };
    const ProjectKey c{ L"s", L"C", L"w" };
    Require(b != c, "same project on two devices");
    Require(b == ProjectKey{ L"s", L"B", L"w" }, "dedupe");
    using agent_dock::remote_sync::AcceptRun;
    Require(!AcceptRun(L"old", L"new"), "no stale input");
    Require(!AcceptRun(L"", L""), "no legacy grant");
    Require(AcceptRun(L"live", L"live"), "live input");
    try
    {
        const std::filesystem::path fixtureDir = argc > 1
            ? std::filesystem::path{ argv[1] }
            : std::filesystem::temp_directory_path() / L"agent-dock-remote-sync-test";
        std::filesystem::create_directories(fixtureDir);

        using agent_dock::BotAction;
        using agent_dock::DecideBot;
        Require(DecideBot(true,true)==BotAction::Focus,"reuse");
        Require(DecideBot(true,false)==BotAction::Focus,"reuse after settings change");
        Require(DecideBot(false,false)==BotAction::Configure,"select agent");
        Require(DecideBot(false,true)==BotAction::Open,"open configured agent");
        Require(agent_dock::BotOwns(L"bot:default"), "default bot");
        Require(std::string_view{agent_dock::BotWorkspace} == "agent-dock-bot-default", "memory bind workspace");
        std::istringstream jsonPositions{ R"({"positions":[0,7,-1,"7",null,7.5]})" };
        Json::Value parsedPositions;
        Require(Json::parseFromStream(Json::CharReaderBuilder{}, jsonPositions, &parsedPositions, nullptr), "parse positions");
        const auto& positions = parsedPositions["positions"];
        using agent_dock::MatchesBotPosition;
        Require(MatchesBotPosition(positions[0], 0) && MatchesBotPosition(positions[1], 7), "parsed positions match unsigned cursors");
        for (Json::ArrayIndex i = 2; i < positions.size(); ++i)
            Require(!MatchesBotPosition(positions[i], 7), "invalid position rejected");
        Require(!MatchesBotPosition(positions[1], 8), "mismatched position rejected");
        agent_dock::BotActivity blank;
        blank.Stored();
        blank.Entered();
        Require(blank.Idle(), "empty enter is not a submission");
        blank.Pasted(L"question");
        blank.Entered();
        blank.Started();
        blank.Completed(1);
        blank.Stored();
        Require(blank.Idle(), "empty enter before a question cannot leave pending work");
        agent_dock::BotActivity interactive;
        interactive.Stored();
        interactive.Pasted(L"one\ntwo\n");
        interactive.Entered();
        interactive.Entered();
        interactive.Started();
        interactive.Entered();
        interactive.Completed(1);
        interactive.Stored();
        Require(interactive.Idle(), "paste and approval belong to one native turn");
        interactive.Entered();
        interactive.Started();
        interactive.Pasted(L"queued");
        interactive.Entered();
        interactive.Aborted(9);
        interactive.Stored();
        Require(!interactive.Idle(), "abort preserves queued turn");
        interactive.Started();
        interactive.Completed(2);
        interactive.Stored();
        Require(interactive.Idle(), "queued turn drains");
        agent_dock::remote_sync::DesktopMailbox mailbox;
        Require(mailbox.Push(1, "output", "a"), "schedule drain once");
        Require(!mailbox.Push(1, "output", std::string(5000000, 'x')), "large frame coalesced");
        mailbox.Push(1, "session_closed", "closed");
        auto frames = mailbox.Take();
        Require(frames.recover && frames.frames.size() == 1 && frames.frames.front() == "closed", "recover without losing close");
        Require(mailbox.Push(1, "output", "b"), "schedule next drain");
        mailbox.Push(2, "", "");
        frames = mailbox.Take();
        Require(frames.refresh && frames.epoch == 2 && frames.frames.empty(), "revoke supersedes stale output");
        for (size_t i = 0; i < 10000; ++i)
            Require(mailbox.Push(2, "output", "x") == (i == 0), "one pending dispatch per window");
        mailbox.Push(2, "session_closed", "close");
        frames = mailbox.Take();
        Require(frames.recover && frames.frames.size() == 1 && frames.frames.front() == "close", "frame count cap");
        for (size_t i = 0; i <= 256; ++i) mailbox.Push(2, "session_closed", "close");
        Require(mailbox.Take().close, "control exhaustion closes stale views");
        Require(!agent_dock::BotOwns(L"local"), "keep normal project");
        using agent_dock::CanTransfer;
        Require(!CanTransfer(true,true,true,false),"retain old CLI");
        Require(!CanTransfer(false,true,true,true),"still busy");
        Require(CanTransfer(true,true,true,true),"commit switch");
        agent_dock::BotActivity activity;
        activity.Stored();
        Require(activity.Idle(), "observation baseline");
        const auto watermark = activity.Generation();
        activity.Submitted();
        activity.Stored();
        Require(!activity.Idle(), "stale stored after enter");
        activity.Completed(1);
        activity.Stored();
        Require(activity.Idle() && !activity.Unchanged(watermark), "new turn invalidates handoff");
        activity.Submitted();
        activity.Submitted();
        activity.Completed(2);
        activity.Stored();
        Require(!activity.Idle(), "first completion cannot release second submit");
        activity.Completed(2);
        activity.Completed(1);
        activity.Stored();
        Require(!activity.Idle(), "replayed receipts cannot release pending submit");
        activity.Completed(4);
        activity.Stored();
        Require(activity.Idle(), "second distinct completion releases second submit");
        agent_dock::BotTurns turns;
        Json::Value row;
        row["type"] = "event_msg";
        row["payload"]["type"] = "user_message";
        row["payload"]["message"] = "question";
        Require(turns.Accept(row, 1, "codex", "native").isNull() && !turns.Idle(), "await final reply");
        row["payload"]["type"] = "task_complete";
        row["payload"]["last_agent_message"] = "answer";
        Require(turns.Accept(row, 2, "codex", "native")["messages"].size() == 2, "completed codex turn");
        row.clear();
        row["type"] = "user";
        row["uuid"] = "prompt";
        row["sessionId"] = "native";
        row["message"]["content"] = "hello";
        Require(turns.Accept(row, 3, "claude-code", "native").isNull(), "claude prompt");
        row["type"] = "assistant";
        row["message"]["stop_reason"] = "tool_use";
        Require(turns.Accept(row, 4, "claude-code", "native").isNull() && !turns.Idle(), "exclude tools");
        row["uuid"] = "reply";
        row["message"]["stop_reason"] = "end_turn";
        row["message"]["content"] = "world";
        Require(turns.Accept(row, 5, "claude-code", "native")["messages"][1]["text"] == "world" && turns.Idle(), "claude final");
        activity.Submitted();
        row["type"] = "event_msg";
        row["payload"]["type"] = "task_started";
        row["payload"]["turn_id"] = "old";
        turns.Accept(row, 10, "codex", "native");
        row["payload"]["type"] = "turn_aborted";
        turns.Accept(row, 11, "codex", "native");
        Require(turns.Aborted(), "abort matches active turn");
        activity.Aborted(11);
        activity.Stored();
        Require(activity.Idle(), "abort clears pending");
        activity.Submitted();
        activity.Aborted(11);
        activity.Stored();
        Require(!activity.Idle(), "abort replay preserves new submission");
        row["payload"]["type"] = "task_started";
        row["payload"]["turn_id"] = "new";
        turns.Accept(row, 12, "codex", "native");
        row["payload"]["type"] = "turn_aborted";
        row["payload"]["turn_id"] = "old";
        turns.Accept(row, 13, "codex", "native");
        Require(!turns.Aborted() && !turns.Idle(), "old abort cannot interrupt next task");
        row["payload"]["type"] = "user_message";
        row["payload"]["turn_id"] = "new";
        row["payload"]["message"] = "retry";
        turns.Accept(row, 14, "codex", "native");
        row["payload"]["type"] = "task_complete";
        row["payload"]["turn_id"] = "new";
        row["payload"]["last_agent_message"] = "done";
        Require(!turns.Accept(row, 15, "codex", "native").isNull(), "retry stored");
        activity.Completed(5);
        activity.Stored();
        Require(CanTransfer(activity.Idle(), true, true, true), "switch after retry");
        TestDefaultBot(fixtureDir);
        TestSettingsRoundTripAndNoToken(fixtureDir);
        TestLegacySettingsBackwardCompatible(fixtureDir);
        TestNormalizeAgentWsUrl();
        TestEnsureDeviceId();
        TestCredentialsRoundTrip();
        TestAppendUtf8RingBuffer();
        TestBase64Encode();
        TestDescribeWinHttpError();
        TestNextReconnectAction();
        TestDockRemoteSyncCrossWindowRouting();
        TestDockRemoteSyncConfigureStates();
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

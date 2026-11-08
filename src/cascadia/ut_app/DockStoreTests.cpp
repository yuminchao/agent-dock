#include "precomp.h"
#include "../TerminalApp/DockStore.h"
#include "../TerminalApp/DockLifecycle.h"
#include <filesystem>
#include <cwctype>
#include <fstream>
#include <json/json.h>
using namespace WEX::TestExecution;
class DockStoreTests
{
    TEST_CLASS(DockStoreTests);
    TEST_METHOD(LifecycleTransfersAndClosure)
    {
        using namespace agent_dock;
        DockLifecycle lifecycle;
        auto* first = reinterpret_cast<void*>(1);
        auto* second = reinterpret_cast<void*>(2);
        lifecycle.contents.emplace(1, DockContentOwner{ L"agent", first });
        lifecycle.contents.emplace(2, DockContentOwner{ L"agent", first });
        lifecycle.contents.at(1).closed = true;
        VERIFY_IS_FALSE(lifecycle.AllClosed(L"agent"));
        lifecycle.contents.at(2).closed = true;
        VERIFY_IS_TRUE(lifecycle.AllClosed(L"agent"));
        lifecycle.contents.at(1) = { L"agent", second, true, false };
        lifecycle.contents.at(2) = { L"agent", second, true, false };
        VERIFY_IS_TRUE(lifecycle.SessionsForTab(second).contains(L"agent"));
        VERIFY_IS_TRUE(lifecycle.SessionsForTab(first).empty());
        lifecycle.contents.emplace(3, DockContentOwner{ L"terminal", second });
        VERIFY_ARE_EQUAL(size_t{ 2 }, lifecycle.SessionsForTab(second).size());
        VERIFY_IS_TRUE(lifecycle.contents.at(1).session == L"agent");
        lifecycle.ForgetTab(first); // 来源释放不得清空目标接管的内容。
        VERIFY_ARE_EQUAL(size_t{ 2 }, lifecycle.SessionsForTab(second).size());
        lifecycle.ForgetTab(second);
        VERIFY_IS_TRUE(lifecycle.SessionsForTab(second).empty());
        lifecycle.contents.emplace(4, DockContentOwner{ L"new-tab", second }); // 模拟地址复用。
        VERIFY_ARE_EQUAL(size_t{ 1 }, lifecycle.SessionsForTab(second).size());
        VERIFY_IS_TRUE(lifecycle.SessionsForTab(second).contains(L"new-tab"));
        VERIFY_IS_TRUE(lifecycle.contents.at(1).session == L"agent");
    }
    TEST_METHOD(LifecyclePendingSaveRetryAndInterleavedWrites)
    {
        using namespace agent_dock;
        DockStore shared{ L"unused.json" };
        const auto workspace = shared.AddWorkspace(std::filesystem::temp_directory_path().wstring(), L"测试");
        const auto source = shared.AddSession({ L"original", workspace.id, {}, L"来源", {}, SessionState::Running, false });
        DockLifecycle lifecycle;
        lifecycle.pending.emplace(L"split", Session{ L"split", workspace.id, {}, L"移出", {}, SessionState::Running, false });
        lifecycle.contents.emplace(1, DockContentOwner{ source.id, reinterpret_cast<void*>(1) });
        lifecycle.contents.emplace(2, DockContentOwner{ L"split", reinterpret_cast<void*>(2), true });
        VERIFY_THROWS(lifecycle.Commit(shared, [](const auto&) { throw std::runtime_error("disk full"); }), std::runtime_error);
        VERIFY_ARE_EQUAL(size_t{ 1 }, shared.Sessions(workspace.id).size());
        VERIFY_ARE_EQUAL(size_t{ 2 }, lifecycle.Snapshot(shared).Sessions(workspace.id).size());
        VERIFY_IS_TRUE(lifecycle.contents.at(2).session == L"split");
        shared.AddSession({ L"other-window", workspace.id, {}, L"其他窗口", {}, SessionState::Running, false });
        lifecycle.Commit(shared, [](const auto&) {});
        VERIFY_ARE_EQUAL(size_t{ 3 }, shared.Sessions(workspace.id).size());
        VERIFY_IS_TRUE(lifecycle.pending.empty());
        lifecycle.contents.at(2).closed = true;
        lifecycle.Commit(shared, [](const auto&) {});
        const auto snapshot = shared.Sessions(workspace.id);
        const auto closedSplit = std::find_if(snapshot.begin(), snapshot.end(), [](const auto& session) { return session.id == L"split"; });
        VERIFY_IS_TRUE(closedSplit != snapshot.end() && closedSplit->state == SessionState::Exited);
        VERIFY_IS_FALSE(lifecycle.AllClosed(source.id));
        lifecycle.Commit(shared, [](const auto&) {});
        VERIFY_ARE_EQUAL(size_t{ 3 }, shared.Sessions(workspace.id).size());
    }
    TEST_METHOD(LifecycleExplicitCloseAndRetainedExitedSplit)
    {
        using namespace agent_dock;
        DockLifecycle lifecycle;
        auto* tab = reinterpret_cast<void*>(1);
        lifecycle.contents.emplace(1, DockContentOwner{ L"A", tab });
        lifecycle.contents.emplace(2, DockContentOwner{ L"B", tab });
        lifecycle.contents.emplace(3, DockContentOwner{ L"A", tab, false, true });
        // A 的退出 pane 仍在实际树内：移动其运行 pane 必须拆出新来源。
        VERIFY_IS_TRUE(lifecycle.HasRetainedContent(L"A", { 1, 2, 3 }, { 1 }));
        VERIFY_IS_FALSE(lifecycle.HasRetainedContent(L"A", { 1, 2, 3 }, { 1, 3 }));
        VERIFY_IS_FALSE(lifecycle.HasRetainedContent(L"A", { 1, 2 }, { 1 }));
        // 已确认的关闭树可以包含多个来源，不能依赖撤销后的连接事件。
        lifecycle.CloseContents({ 1, 3 });
        VERIFY_IS_TRUE(lifecycle.AllClosed(L"A"));
        VERIFY_IS_FALSE(lifecycle.AllClosed(L"B"));
        VERIFY_IS_TRUE(lifecycle.contents.at(1).closing);
        DockStore store{ L"unused.json" };
        const auto workspace = store.AddWorkspace(std::filesystem::temp_directory_path().wstring(), L"关闭测试");
        store.AddSession({ L"A", workspace.id, {}, L"A", {}, SessionState::Running, false });
        store.AddSession({ L"B", workspace.id, {}, L"B", {}, SessionState::Running, false });
        lifecycle.Commit(store, [](const auto&) {});
        for (const auto& session : store.Sessions(workspace.id))
            VERIFY_IS_TRUE(session.state == (session.id == L"A" ? SessionState::Exited : SessionState::Running));
        lifecycle.contents.at(2).transferring = true;
        lifecycle.CloseContents({ 2 });
        VERIFY_IS_FALSE(lifecycle.AllClosed(L"B"));
        lifecycle.contents.at(2).transferring = false;
        lifecycle.CloseContents({ 2 });
        VERIFY_IS_TRUE(lifecycle.AllClosed(L"B"));
    }
    TEST_METHOD(LoadValidation)
    {
        using namespace agent_dock;
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        wchar_t suffix[39]{};
        VERIFY_IS_TRUE(StringFromGUID2(guid, suffix, ARRAYSIZE(suffix)) != 0);
        const auto root = std::filesystem::temp_directory_path() / suffix;
        std::filesystem::create_directories(root / L"Project");
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const auto state = root / L"state.json";
        DockStore original{ state.wstring() };
        const auto workspace = original.AddWorkspace((root / L"Project").wstring(), L"项目");
        // 各类登记分别具有 ID 命名空间，公开登记允许它们使用相同字符串。
        const auto client = original.AddClient({ workspace.id, workspace.id, L"codex", L"", AgentKind::Codex });
        original.AddSession({ workspace.id, workspace.id, client.id, L"会话", L"native", SessionState::Starting, false });
        original.Save();
        const auto readBytes = [&]() { std::ifstream file{ state, std::ios::binary }; return std::string{std::istreambuf_iterator<char>{file}, {}}; };
        const auto writeBytes = [&](const std::string& bytes) { std::ofstream file{ state, std::ios::binary | std::ios::trunc }; file.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); VERIFY_IS_TRUE(file.good()); };
        const auto valid = readBytes();
        DockStore restored{ state.wstring() };
        VERIFY_IS_TRUE(restored.Clients(workspace.id)[0].id == client.id);
        VERIFY_IS_TRUE(restored.Sessions(workspace.id)[0].state == SessionState::Exited);
        VERIFY_IS_TRUE(valid == readBytes());
        std::filesystem::remove_all(root / L"Project");
        DockStore offline{ state.wstring() };
        VERIFY_IS_TRUE(offline.Workspaces()[0].id == workspace.id);
        VERIFY_IS_TRUE(offline.Sessions(workspace.id)[0].nativeId == L"native");
        Json::Value baseline;
        { std::ifstream file{ state, std::ios::binary }; file >> baseline; }
        std::vector<Json::Value> invalid;
        auto bad = baseline; bad["version"] = 2; invalid.push_back(bad);
        bad = baseline; bad["version"] = 1.0; invalid.push_back(bad);
        bad = baseline; bad["workspaces"].append(bad["workspaces"][0]); invalid.push_back(bad);
        bad = baseline; bad["clients"][0]["workspaceId"] = "missing"; invalid.push_back(bad);
        bad = baseline; bad["clients"][0]["kind"] = 99; invalid.push_back(bad);
        bad = baseline; bad["clients"][0]["kind"] = 0.0; invalid.push_back(bad);
        bad = baseline; bad["clients"][0] = 42; invalid.push_back(bad);
        bad = baseline; bad["sessions"][0].removeMember("name"); invalid.push_back(bad);
        bad = baseline; bad["sessions"][0]["clientId"] = "missing"; invalid.push_back(bad);
        bad = baseline; bad["sessions"][0]["state"] = 9; invalid.push_back(bad);
        bad = baseline; bad["sessions"][0]["state"] = 0.0; invalid.push_back(bad);
        bad = baseline; bad["sessions"][0]["archived"] = true; invalid.push_back(bad);
        bad = baseline; bad["workspaces"][0]["fileId"] = std::string(32, 'z'); invalid.push_back(bad);
        bad = baseline; bad["workspaces"][0]["volume"] = 1.0; invalid.push_back(bad);
        Json::StreamWriterBuilder writer;
        for (const auto& item : invalid)
        {
            const auto bytes = Json::writeString(writer, item);
            writeBytes(bytes);
            VERIFY_THROWS(DockStore{state.wstring()}, std::invalid_argument);
            VERIFY_IS_TRUE(bytes == readBytes());
        }
        for (const auto& bytes : { std::string("{broken"), valid + " garbage", std::string("{\"version\":1,\"version\":1,\"workspaces\":[],\"clients\":[],\"sessions\":[]}"), std::string(1, '\xff') })
        {
            writeBytes(bytes);
            VERIFY_THROWS(DockStore{state.wstring()}, std::invalid_argument);
            VERIFY_IS_TRUE(bytes == readBytes());
        }
        writeBytes(valid);
        {
            wil::unique_handle locked{ CreateFileW(state.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr) };
            VERIFY_IS_TRUE(locked.is_valid());
            VERIFY_THROWS(DockStore{state.wstring()}, wil::ResultException);
        }
        VERIFY_IS_TRUE(valid == readBytes());
        writeBytes(std::string(17 * 1024 * 1024, ' '));
        VERIFY_THROWS(DockStore{state.wstring()}, std::length_error);
        VERIFY_IS_TRUE(DockStore{(root / L"none" / L"missing.json").wstring()}.Workspaces().empty());
    }
    TEST_METHOD(SaveSnapshot)
    {
        using namespace agent_dock;
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        wchar_t suffix[39]{};
        VERIFY_IS_TRUE(StringFromGUID2(guid, suffix, ARRAYSIZE(suffix)) != 0);
        const auto root = std::filesystem::temp_directory_path() / suffix;
        std::filesystem::create_directories(root / L"项目");
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const auto state = root / L"state.json";
        DockStore store{ state.wstring() };
        const auto workspace = store.AddWorkspace((root / L"项目").wstring(), L"中文项目");
        const auto client = store.AddClient({ L"cli", workspace.id, L"C:\\工具\\codex.cmd", L"", AgentKind::Codex });
        store.AddSession({ L"session", workspace.id, client.id, L"会话", L"native-id", SessionState::Exited, true });
        std::filesystem::create_directories(root / L"另一个项目");
        const auto other = store.AddWorkspace((root / L"另一个项目").wstring(), L"另一个");
        store.AddSession({ L"shell", other.id, L"", L"PowerShell", L"", SessionState::Running, false });
        store.Save();
        DockStore reopened{ state.wstring() };
        VERIFY_ARE_EQUAL(size_t{2}, reopened.Workspaces().size());
        VERIFY_IS_TRUE(reopened.Workspaces()[0].id == workspace.id);
        VERIFY_IS_TRUE(reopened.AddWorkspace((root / L"项目").wstring(), L"别名").id == workspace.id);
        VERIFY_IS_TRUE(reopened.Sessions(workspace.id)[0].nativeId == L"native-id");
        VERIFY_IS_TRUE(reopened.Sessions(workspace.id)[0].archived);
        VERIFY_IS_TRUE(reopened.Sessions(other.id)[0].state == SessionState::Exited);
        Json::Value snapshot;
        { std::ifstream input{ state, std::ios::binary }; input >> snapshot; }
        VERIFY_ARE_EQUAL(1, snapshot["version"].asInt());
        VERIFY_ARE_EQUAL(Json::ArrayIndex{2}, snapshot["workspaces"].size());
        VERIFY_IS_TRUE(snapshot["workspaces"][0]["name"].asString() == winrt::to_string(L"中文项目"));
        VERIFY_IS_TRUE(snapshot["workspaces"][0]["id"].asString() == winrt::to_string(workspace.id));
        VERIFY_IS_TRUE(snapshot["workspaces"][0]["path"].asString() == winrt::to_string(workspace.path));
        VERIFY_IS_TRUE(snapshot["workspaces"][0]["volume"].isUInt64());
        VERIFY_IS_TRUE(snapshot["clients"][0]["id"].asString() == "cli");
        VERIFY_IS_TRUE(snapshot["clients"][0]["workspaceId"].asString() == winrt::to_string(workspace.id));
        VERIFY_IS_TRUE(snapshot["clients"][0]["executable"].asString() == winrt::to_string(client.executable));
        VERIFY_IS_TRUE(snapshot["clients"][0]["distribution"].asString().empty());
        VERIFY_ARE_EQUAL(static_cast<int>(AgentKind::Codex), snapshot["clients"][0]["kind"].asInt());
        VERIFY_IS_TRUE(snapshot["sessions"][0]["id"].asString() == "session");
        VERIFY_IS_TRUE(snapshot["sessions"][0]["workspaceId"].asString() == winrt::to_string(workspace.id));
        VERIFY_IS_TRUE(snapshot["sessions"][0]["clientId"].asString() == "cli");
        VERIFY_IS_TRUE(snapshot["sessions"][0]["name"].asString() == winrt::to_string(L"会话"));
        VERIFY_ARE_EQUAL(static_cast<int>(SessionState::Exited), snapshot["sessions"][0]["state"].asInt());
        VERIFY_IS_TRUE(snapshot["sessions"][0]["archived"].asBool());
        VERIFY_IS_TRUE(snapshot["sessions"][0]["nativeId"].asString() == "native-id");
        VERIFY_IS_TRUE(snapshot["sessions"][1]["clientId"].asString().empty());
        VERIFY_ARE_EQUAL(static_cast<int>(SessionState::Running), snapshot["sessions"][1]["state"].asInt());
        VERIFY_ARE_EQUAL(size_t{32}, snapshot["workspaces"][0]["fileId"].asString().size());
        store.RenameWorkspace(workspace.id, L"已更新");
        store.Save();
        const auto readBytes = [&]() { std::ifstream input{ state, std::ios::binary }; return std::string{ std::istreambuf_iterator<char>{input}, {} }; };
        const auto before = readBytes();
        wil::unique_handle locked{ CreateFileW(state.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr) };
        VERIFY_IS_TRUE(locked.is_valid());
        store.RenameWorkspace(workspace.id, L"未保存");
        VERIFY_THROWS(store.Save(), wil::ResultException);
        VERIFY_IS_TRUE(before == readBytes());
        locked.reset();
        VERIFY_IS_TRUE(store.Workspaces()[0].name == L"未保存");
        store.RenameWorkspace(workspace.id, std::wstring(17 * 1024 * 1024, L'x'));
        VERIFY_THROWS(store.Save(), std::length_error);
        VERIFY_IS_TRUE(before == readBytes());
        for (const auto& entry : std::filesystem::directory_iterator(root))
        {
            VERIFY_IS_FALSE(entry.path().extension() == L".tmp");
        }
        DockStore empty{ L"" };
        VERIFY_THROWS(empty.Save(), std::invalid_argument);
        DockStore missing{ (root / L"missing" / L"state.json").wstring() };
        VERIFY_THROWS(missing.Save(), wil::ResultException);
        VERIFY_IS_FALSE(std::filesystem::exists(root / L"missing"));
    }
    TEST_METHOD(WorkspaceChanges)
    {
        using namespace agent_dock;
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        wchar_t suffix[39]{};
        VERIFY_IS_TRUE(StringFromGUID2(guid, suffix, ARRAYSIZE(suffix)) != 0);
        const auto root = std::filesystem::temp_directory_path() / suffix;
        std::filesystem::create_directories(root / L"First");
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        std::filesystem::create_directories(root / L"Second");
        DockStore store{ (root / L"unused.json").wstring() };
        const auto first = store.AddWorkspace((root / L"First").wstring(), L"一");
        const auto second = store.AddWorkspace((root / L"Second").wstring(), L"二");
        const auto client = store.AddClient({ L"first-client", first.id, L"codex", L"", AgentKind::Codex });
        const auto otherClient = store.AddClient({ L"second-client", second.id, L"codex", L"", AgentKind::Codex });
        const auto session = store.AddSession({ L"first-session", first.id, client.id, L"会话", L"native", SessionState::Starting, false });
        const auto otherSession = store.AddSession({ L"second-session", second.id, otherClient.id, L"其他", L"", SessionState::Running, false });
        store.RenameWorkspace(first.id, L"新名称");
        VERIFY_IS_TRUE(store.Workspaces()[0].name == L"新名称");
        VERIFY_IS_TRUE(store.Workspaces()[0].id == first.id && store.Workspaces()[0].path == first.path);
        VERIFY_IS_TRUE(store.AddWorkspace(first.path, L"别名").id == first.id);
        VERIFY_THROWS(store.RenameWorkspace(first.id, L""), std::invalid_argument);
        VERIFY_THROWS(store.RenameWorkspace(L"missing", L"名称"), std::invalid_argument);
        VERIFY_THROWS(store.RemoveWorkspace(L"missing"), std::invalid_argument);
        for (const auto state : { SessionState::Starting, SessionState::Running })
        {
            store.SetState(session.id, state);
            VERIFY_THROWS(store.RemoveWorkspace(first.id), std::logic_error);
            VERIFY_ARE_EQUAL(size_t{2}, store.Workspaces().size());
            VERIFY_IS_TRUE(store.Workspaces()[0].name == L"新名称");
            VERIFY_IS_TRUE(store.Clients(first.id)[0].id == client.id);
            VERIFY_IS_TRUE(store.Sessions(first.id)[0].state == state);
            VERIFY_IS_TRUE(store.Clients(second.id)[0].id == otherClient.id);
            VERIFY_IS_TRUE(store.Sessions(second.id)[0].id == otherSession.id);
        }
        store.SetState(session.id, SessionState::Exited);
        store.Archive(session.id);
        store.AddSession({ L"failed", first.id, client.id, L"失败", L"", SessionState::Failed, true });
        store.RemoveWorkspace(first.id);
        VERIFY_ARE_EQUAL(size_t{1}, store.Workspaces().size());
        VERIFY_IS_TRUE(store.Workspaces()[0].id == second.id);
        VERIFY_THROWS(store.Clients(first.id), std::invalid_argument);
        VERIFY_THROWS(store.Sessions(first.id), std::invalid_argument);
        VERIFY_THROWS(store.RenameSession(session.id, L"旧会话"), std::invalid_argument);
        VERIFY_THROWS(store.RemoveWorkspace(first.id), std::invalid_argument);
        VERIFY_IS_TRUE(std::filesystem::exists(root / L"First"));
        const auto replacement = store.AddWorkspace(first.path, L"重新登记");
        VERIFY_IS_TRUE(replacement.id != first.id);
        VERIFY_IS_TRUE(store.Clients(replacement.id).empty() && store.Sessions(replacement.id).empty());
        store.AddClient({ client.id, replacement.id, L"codex", L"", AgentKind::Codex });
        store.AddSession({ session.id, replacement.id, client.id, L"重用", L"", SessionState::Exited, false });
        VERIFY_IS_TRUE(store.AddWorkspace(second.path, L"别名").id == second.id);
        VERIFY_IS_TRUE(store.Clients(second.id)[0].id == otherClient.id);
        VERIFY_IS_TRUE(store.Sessions(second.id)[0].id == otherSession.id);
        VERIFY_IS_FALSE(std::filesystem::exists(root / L"unused.json"));
    }
    TEST_METHOD(RegisterWorkspace)
    {
        wchar_t temporary[MAX_PATH];
        VERIFY_IS_TRUE(GetTempPathW(MAX_PATH, temporary) != 0);
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        wchar_t suffix[39]{};
        VERIFY_IS_TRUE(StringFromGUID2(guid, suffix, ARRAYSIZE(suffix)) != 0);
        const auto root = std::filesystem::path{ temporary } / suffix;
        std::filesystem::create_directories(root / L"First");
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        std::filesystem::create_directories(root / L"Second");
        const auto directory = (root / L"First").wstring();
        agent_dock::DockStore store{ (root / L"unused.json").wstring() };
        VERIFY_IS_TRUE(store.Workspaces().empty());
        const auto first = store.AddWorkspace(directory, L"目录");
        const auto again = store.AddWorkspace(directory + L"\\.", L"别名");
        VERIFY_IS_TRUE(first.id == again.id);
        auto upper = directory;
        std::transform(upper.begin(), upper.end(), upper.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });
        VERIFY_IS_TRUE(first.id == store.AddWorkspace(upper, L"大小写别名").id);
        VERIFY_ARE_EQUAL(size_t{1}, store.Workspaces().size());
        const auto second = store.AddWorkspace((root / L"Second").wstring(), L"另一目录");
        VERIFY_IS_TRUE(first.id != second.id);
        VERIFY_ARE_EQUAL(size_t{2}, store.Workspaces().size());
        VERIFY_THROWS(store.AddWorkspace(directory, L""), std::invalid_argument);
        VERIFY_THROWS(store.AddWorkspace((root / L"Missing").wstring(), L"不存在"), wil::ResultException);
        VERIFY_IS_FALSE(std::filesystem::exists(root / L"unused.json"));
    }
    TEST_METHOD(RegisterSessions)
    {
        wchar_t temporary[MAX_PATH];
        VERIFY_IS_TRUE(GetTempPathW(MAX_PATH, temporary) != 0);
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        wchar_t suffix[39]{};
        VERIFY_IS_TRUE(StringFromGUID2(guid, suffix, ARRAYSIZE(suffix)) != 0);
        const auto root = std::filesystem::path{ temporary } / suffix;
        std::filesystem::create_directories(root / L"First");
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        std::filesystem::create_directories(root / L"Second");
        agent_dock::DockStore store{ L"unused.json" };
        const auto first = store.AddWorkspace((root / L"First").wstring(), L"一");
        const auto second = store.AddWorkspace((root / L"Second").wstring(), L"二");
        const auto client = store.AddClient({ L"", first.id, L"codex", L"", agent_dock::AgentKind::Codex });
        const auto otherClient = store.AddClient({ L"", second.id, L"codex", L"", agent_dock::AgentKind::Codex });
        VERIFY_IS_TRUE(store.Sessions(first.id).empty());
        agent_dock::Session candidate{ L"", first.id, client.id, L"会话", L"native", agent_dock::SessionState::Starting, false };
        const auto session = store.AddSession(candidate);
        VERIFY_IS_FALSE(session.id.empty());
        VERIFY_IS_TRUE(session.nativeId == L"native");
        candidate.id = L"terminal";
        candidate.clientId.clear();
        candidate.workspaceId = second.id;
        candidate.state = agent_dock::SessionState::Running;
        store.AddSession(candidate);
        candidate.id = session.id;
        VERIFY_THROWS(store.AddSession(candidate), std::invalid_argument);
        candidate.id = L"invalid";
        candidate.workspaceId = first.id;
        candidate.clientId = otherClient.id;
        VERIFY_THROWS(store.AddSession(candidate), std::invalid_argument);
        candidate.clientId = L"missing";
        VERIFY_THROWS(store.AddSession(candidate), std::invalid_argument);
        candidate.clientId.clear();
        candidate.workspaceId = L"missing";
        VERIFY_THROWS(store.AddSession(candidate), std::invalid_argument);
        VERIFY_THROWS(store.Sessions(L"missing"), std::invalid_argument);
        candidate.workspaceId = first.id;
        candidate.name.clear();
        VERIFY_THROWS(store.AddSession(candidate), std::invalid_argument);
        candidate.name = L"名称";
        candidate.state = static_cast<agent_dock::SessionState>(99);
        VERIFY_THROWS(store.AddSession(candidate), std::invalid_argument);
        candidate.archived = true;
        candidate.state = agent_dock::SessionState::Starting;
        VERIFY_THROWS(store.AddSession(candidate), std::invalid_argument);
        candidate.state = agent_dock::SessionState::Running;
        VERIFY_THROWS(store.AddSession(candidate), std::invalid_argument);
        VERIFY_ARE_EQUAL(size_t{1}, store.Sessions(first.id).size());
        VERIFY_ARE_EQUAL(size_t{1}, store.Sessions(second.id).size());
        auto snapshot = store.Sessions(first.id);
        snapshot[0].name = L"修改副本";
        VERIFY_IS_TRUE(store.Sessions(first.id)[0].name == session.name);
        candidate.state = agent_dock::SessionState::Exited;
        store.AddSession(candidate);
        candidate.id = L"failed";
        candidate.state = agent_dock::SessionState::Failed;
        store.AddSession(candidate);
        VERIFY_ARE_EQUAL(size_t{3}, store.Sessions(first.id).size());
        VERIFY_ARE_EQUAL(size_t{1}, store.Sessions(second.id).size());
    }
    TEST_METHOD(SessionLifecycle)
    {
        using namespace agent_dock;
        DockStore store{ L"unused.json" };
        const auto workspace = store.AddWorkspace(std::filesystem::temp_directory_path().wstring(), L"测试");
        const auto session = store.AddSession({ L"session", workspace.id, L"", L"名称", L"native", SessionState::Starting, false });
        store.RenameSession(session.id, L"新名称");
        VERIFY_IS_TRUE(store.Sessions(workspace.id)[0].name == L"新名称");
        VERIFY_THROWS(store.RenameSession(session.id, L""), std::invalid_argument);
        VERIFY_THROWS(store.RenameSession(L"missing", L"名称"), std::invalid_argument);
        VERIFY_THROWS(store.SetState(L"missing", SessionState::Exited), std::invalid_argument);
        VERIFY_THROWS(store.Archive(L"missing"), std::invalid_argument);
        for (const auto state : { SessionState::Starting, SessionState::Running })
        {
            store.SetState(session.id, state);
            VERIFY_THROWS(store.Archive(session.id), std::logic_error);
            VERIFY_IS_FALSE(store.Sessions(workspace.id)[0].archived);
        }
        VERIFY_THROWS(store.SetState(session.id, static_cast<SessionState>(99)), std::invalid_argument);
        VERIFY_IS_TRUE(store.Sessions(workspace.id)[0].state == SessionState::Running);
        store.SetState(session.id, SessionState::Exited);
        store.Archive(session.id);
        store.Archive(session.id);
        for (const auto state : { SessionState::Starting, SessionState::Running })
        {
            VERIFY_THROWS(store.SetState(session.id, state), std::logic_error);
            VERIFY_IS_TRUE(store.Sessions(workspace.id)[0].state == SessionState::Exited);
        }
        store.SetState(session.id, SessionState::Failed);
        store.Archive(session.id);
        const auto updated = store.Sessions(workspace.id)[0];
        VERIFY_IS_TRUE(updated.archived && updated.state == SessionState::Failed);
        VERIFY_IS_TRUE(updated.id == session.id && updated.workspaceId == session.workspaceId);
        VERIFY_IS_TRUE(updated.clientId == session.clientId && updated.nativeId == session.nativeId);
        VERIFY_IS_TRUE(updated.name == L"新名称");
        VERIFY_ARE_EQUAL(size_t{1}, store.Sessions(workspace.id).size());
        VERIFY_IS_TRUE(std::filesystem::exists(std::filesystem::temp_directory_path()));
    }
    TEST_METHOD(RegisterClients)
    {
        wchar_t temporary[MAX_PATH];
        VERIFY_IS_TRUE(GetTempPathW(MAX_PATH, temporary) != 0);
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        wchar_t suffix[39]{};
        VERIFY_IS_TRUE(StringFromGUID2(guid, suffix, ARRAYSIZE(suffix)) != 0);
        const auto root = std::filesystem::path{ temporary } / suffix;
        std::filesystem::create_directories(root / L"First");
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        std::filesystem::create_directories(root / L"Second");
        agent_dock::DockStore store{ L"unused.json" };
        const auto first = store.AddWorkspace((root / L"First").wstring(), L"一");
        const auto second = store.AddWorkspace((root / L"Second").wstring(), L"二");
        VERIFY_IS_TRUE(store.Clients(first.id).empty());
        agent_dock::Client candidate{ L"", first.id, L"codex", L"", agent_dock::AgentKind::Codex };
        const auto client = store.AddClient(candidate);
        VERIFY_IS_FALSE(client.id.empty());
        candidate.id = L"replacement";
        candidate.executable = L"different";
        const auto duplicate = store.AddClient(candidate);
        VERIFY_IS_TRUE(client.id == duplicate.id);
        VERIFY_IS_TRUE(client.executable == duplicate.executable);
        candidate.workspaceId = second.id;
        const auto other = store.AddClient(candidate);
        VERIFY_IS_TRUE(other.id != client.id);
        VERIFY_ARE_EQUAL(size_t{1}, store.Clients(first.id).size());
        VERIFY_ARE_EQUAL(size_t{1}, store.Clients(second.id).size());
        candidate.kind = agent_dock::AgentKind::Pi;
        candidate.id = client.id;
        VERIFY_THROWS(store.AddClient(candidate), std::invalid_argument);
        candidate.id = L"new";
        candidate.workspaceId = L"missing";
        VERIFY_THROWS(store.AddClient(candidate), std::invalid_argument);
        VERIFY_THROWS(store.Clients(L"missing"), std::invalid_argument);
        candidate.workspaceId = first.id;
        candidate.executable.clear();
        VERIFY_THROWS(store.AddClient(candidate), std::invalid_argument);
        candidate.executable = L"pi";
        candidate.kind = static_cast<agent_dock::AgentKind>(99);
        VERIFY_THROWS(store.AddClient(candidate), std::invalid_argument);
        VERIFY_ARE_EQUAL(size_t{1}, store.Clients(first.id).size());
        VERIFY_ARE_EQUAL(size_t{1}, store.Clients(second.id).size());
        VERIFY_ARE_EQUAL(size_t{2}, store.Workspaces().size());
    }
};

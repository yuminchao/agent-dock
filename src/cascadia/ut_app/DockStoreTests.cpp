#include "precomp.h"
#include "../TerminalApp/DockStore.h"
#include "../TerminalApp/DockProjectSessions.h"
#include "../TerminalApp/DockLifecycle.h"
#include "../TerminalApp/DockHistoryLabels.h"
#include "../TerminalApp/DockSearch.h"
#include "../TerminalApp/DockLabels.h"
#include "../TerminalApp/DockSsh.h"
#include <filesystem>
#include <cwctype>
#include <fstream>
#include <json/json.h>
using namespace WEX::TestExecution;
class DockStoreTests
{
    TEST_CLASS(DockStoreTests);
    TEST_METHOD(ProjectDragPersistsGroupOrderAndFolderIdentity)
    {
        using namespace agent_dock;
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const auto path = (root / L"state.json").wstring();
        DockStore store{ path };
        std::vector<Workspace> items;
        for (auto name : { L"a", L"b", L"c", L"d", L"e" })
        {
            std::filesystem::create_directories(root / name);
            items.push_back(store.AddWorkspace((root / name).wstring(), L"same"));
        }
        const auto& a = items[0].id;
        const auto& b = items[1].id;
        const auto& c = items[2].id;
        const auto& d = items[3].id;
        const auto& e = items[4].id;
        store.SetWorkspacePinned(b, true);
        store.SetWorkspacePinned(d, true);
        VERIFY_IS_TRUE(store.Workspaces()[0].id == d);
        VERIFY_THROWS(store.MoveWorkspace(b, a, false, true), std::invalid_argument);
        VERIFY_THROWS(store.MoveWorkspace(a, L"removed", true, false), std::invalid_argument);
        VERIFY_IS_FALSE(store.MoveWorkspace(c, c, false, false));
        VERIFY_IS_FALSE(store.MoveWorkspace(c, a, true, false));
        VERIFY_IS_TRUE(store.MoveWorkspace(d, b, true, true));
        VERIFY_IS_TRUE(store.MoveWorkspace(e, a, false, false));
        VERIFY_IS_TRUE(store.MoveWorkspace(a, c, true, false));
        store.Save();
        DockStore restored{ path };
        const auto order = restored.Workspaces();
        VERIFY_IS_TRUE(order.size() == 5 && order[0].id == b && order[1].id == d &&
                       order[2].id == e && order[3].id == c && order[4].id == a);
        for (const auto& item : items)
            VERIFY_IS_TRUE(restored.AddWorkspace(item.path, L"existing").id == item.id);
        restored.SetWorkspacePinned(b, false);
        restored.SetWorkspacePinned(d, false);
        const auto normal = restored.Workspaces();
        VERIFY_IS_TRUE(normal[0].id == e && normal[1].id == b && normal[2].id == c &&
                       normal[3].id == d && normal[4].id == a);
    }
    TEST_METHOD(ProjectSessionOrderingMixesAgentsWithoutDuplicatePins)
    {
        using namespace agent_dock;
        WorkspaceView ws{ L"workspace", L"demo", L"", {} };
        ws.agents.push_back({ ws.id, L"a", L"Codex", {}, AgentKind::Codex });
        ws.agents.push_back({ ws.id, L"b", L"OpenCode", {}, AgentKind::OpenCode });
        for (uint64_t i = 0; i < 8; ++i)
        {
            auto& agent = ws.agents[i % 2];
            auto& row = agent.sessions.emplace_back();
            row.key = { ws.id, agent.agentId, std::to_wstring(i) };
            row.pinOrder = i < 2 ? i + 1 : 0;
            row.activityTime = 100 + i;
            if (i == 0 || i == 2 || i == 3) row.status.phase = InstancePhase::Running;
        }
        const auto preview = ProjectSessions(ws, 3, {});
        VERIFY_ARE_EQUAL(size_t{ 4 }, preview.hidden);
        std::wstring order;
        for (const auto& row : preview.rows) order += row.session->key.appSessionId;
        VERIFY_IS_TRUE(order == L"10327654");
        VERIFY_ARE_EQUAL(size_t{ 3 }, ProjectSessions(ws, 1, L"5").hidden);
        VERIFY_ARE_EQUAL(size_t{ 0 }, ProjectSessions(ws, 50, {}).hidden);
    }
    TEST_METHOD(SessionPinsPersistIndependentlyAndValidateOwnership)
    {
        using namespace agent_dock;
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directories(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const auto path = (root / L"state.json").wstring();
        DockStore store{ path };
        const auto ws = store.AddWorkspace(root.wstring(), L"project");
        const auto a = store.AddClient({ {}, ws.id, L"cli", {}, AgentKind::Codex });
        const auto b = store.AddClient({ {}, ws.id, L"cli", {}, AgentKind::OpenCode });
        const auto first = store.AddSession({ {}, ws.id, a.id, L"same", L"one", SessionState::Exited, false });
        const auto second = store.AddSession({ {}, ws.id, b.id, L"same", L"two", SessionState::Exited, false });
        VERIFY_THROWS(store.SetSessionPinned(L"other", a.id, first.id, true), std::invalid_argument);
        VERIFY_THROWS(store.SetSessionPinned(ws.id, b.id, first.id, true), std::invalid_argument);
        store.SetSessionPinned(ws.id, a.id, first.id, true);
        store.SetSessionPinned(ws.id, b.id, second.id, true);
        store.SetSessionPinned(ws.id, a.id, first.id, true);
        store.RenameSession(first.id, L"changed");
        store.Save();
        DockStore loaded{ path };
        const auto sessions = loaded.Sessions(ws.id);
        VERIFY_ARE_EQUAL(size_t{ 2 }, sessions.size());
        VERIFY_IS_TRUE(sessions.front().pinOrder == 1 && sessions.back().pinOrder == 2);
        VERIFY_IS_FALSE(loaded.Workspaces().front().pinned);
        loaded.SetSessionPinned(ws.id, a.id, first.id, false);
        loaded.Save();
        const auto saved = DockStore{ path }.Sessions(ws.id);
        VERIFY_IS_TRUE(saved.front().pinOrder == 0 && saved.back().pinOrder == 2);
    }
    TEST_METHOD(SshProfilesPersistAuthenticationAndQuoteIdentityPath)
    {
        using namespace agent_dock::ssh;
        GUID id{};
        VERIFY_SUCCEEDED(CoCreateGuid(&id));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(id).c_str();
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const auto path = root / L"ssh.json";
        const Connection password{ L"Password server", L"example.test", L"operator", L"2222", {}, false };
        const Connection key{ L"Key server", L"2001:db8::1", L"operator", L"22", LR"(C:\SSH Keys\test key)", true };
        Save(path, { password, key });
        const auto saved = Load(path);
        VERIFY_ARE_EQUAL(size_t{ 2 }, saved.size());
        const auto keyCommand = Commandline(LR"(C:\Program Files\OpenSSH\ssh.exe)", saved.at(0));
        VERIFY_IS_TRUE(keyCommand.find(LR"(-i "C:\SSH Keys\test key" -- 2001:db8::1)") != std::wstring::npos);
        VERIFY_IS_TRUE(IsSshCommandline(winrt::hstring{ keyCommand }));
        VERIFY_IS_TRUE(IsSshCommandline(L"SSH.EXE -V"));
        VERIFY_IS_FALSE(IsSshCommandline(L"cmd.exe /c echo ssh.exe"));
        const auto passwordCommand = Commandline(L"ssh.exe", saved.at(1));
        VERIFY_IS_TRUE(passwordCommand.find(L"PreferredAuthentications=password,keyboard-interactive") != std::wstring::npos);
        VERIFY_IS_TRUE(passwordCommand.find(L"-p 2222 -l \"operator\"") != std::wstring::npos);
        auto invalid = password;
        invalid.host = L"-oProxyCommand=anything";
        VERIFY_THROWS(Validate(invalid), std::invalid_argument);
        VERIFY_THROWS(Save(path, { password, password }), std::invalid_argument);
        VERIFY_ARE_EQUAL(size_t{ 2 }, Load(path).size());
    }
    TEST_METHOD(NativeMergeIsAtomicScopedAndRejectsActiveConflict)
    {
        using namespace agent_dock;
        GUID guid{};VERIFY_SUCCEEDED(CoCreateGuid(&guid));auto root=std::filesystem::temp_directory_path()/winrt::to_hstring(guid).c_str();std::filesystem::create_directories(root/L"other");
        auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});DockStore store{(root/L"state.json").wstring()};
        auto w=store.AddWorkspace(root.wstring(),L"w");auto other=store.AddWorkspace((root/L"other").wstring(),L"other");
        auto c=store.AddClient({{},w.id,L"cli",{},AgentKind::Codex});auto c2=store.AddClient({{},w.id,L"cli",{},AgentKind::OpenCode});auto c3=store.AddClient({{},other.id,L"cli",{},AgentKind::Codex});
        auto anchor=store.AddSession({{},w.id,c.id,L"new",{},SessionState::Running,false});
        auto history=store.AddSession({{},w.id,c.id,L"history",L"native",SessionState::Exited,false});
        store.AddSession({{},w.id,c2.id,L"isolated",L"native",SessionState::Running,false});store.AddSession({{},other.id,c3.id,L"isolated",L"native",SessionState::Running,false});
        store.SetSessionPinned(w.id, c.id, history.id, true);
        auto removed=store.MergeNativeSession(anchor.id,w.id,c.id,L"native");VERIFY_ARE_EQUAL(size_t{1},removed.size());VERIFY_IS_TRUE(removed[0]==history.id);
        VERIFY_ARE_EQUAL(uint64_t{ 1 }, store.Sessions(w.id).front().pinOrder);
        VERIFY_ARE_EQUAL(size_t{2},store.Sessions(w.id).size());VERIFY_ARE_EQUAL(size_t{1},store.Sessions(other.id).size());
        auto competing=store.AddSession({{},w.id,c.id,L"second",{},SessionState::Starting,false});
        VERIFY_THROWS(store.MergeNativeSession(competing.id,w.id,c.id,L"native"),std::logic_error);
        VERIFY_IS_TRUE(store.Sessions(w.id).back().nativeId.empty());
        VERIFY_THROWS(store.MergeNativeSession(anchor.id,other.id,c.id,L"native"),std::invalid_argument);
        VERIFY_THROWS(store.MergeNativeSession(anchor.id,w.id,c.id,L"wrong"),std::invalid_argument);
        store.Save();DockStore loaded{(root/L"state.json").wstring()};
        VERIFY_ARE_EQUAL(size_t{3}, store.Sessions(w.id).size());
        VERIFY_ARE_EQUAL(size_t{2}, loaded.Sessions(w.id).size());
    }
    TEST_METHOD(CatalogRestoreRequiresExactArchivedHistoryAndPreservesName)
    {
        using namespace agent_dock;
        GUID guid{};VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root=std::filesystem::temp_directory_path()/winrt::to_hstring(guid).c_str();std::filesystem::create_directories(root);
        const auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        DockStore store{(root/L"state.json").wstring()};auto w=store.AddWorkspace(root.wstring(),L"project");
        auto c=store.AddClient({{},w.id,L"cli",{},AgentKind::Codex});auto s=store.AddSession({{},w.id,c.id,L"real title",L"native",SessionState::Exited,true});
        VERIFY_THROWS(store.RestoreCatalogSession(s.id,L"other",c.id,s.nativeId),std::invalid_argument);
        VERIFY_THROWS(store.RestoreCatalogSession(s.id,w.id,L"other",s.nativeId),std::invalid_argument);
        VERIFY_THROWS(store.RestoreCatalogSession(s.id,w.id,c.id,L"other"),std::invalid_argument);
        store.RestoreCatalogSession(s.id,w.id,c.id,s.nativeId);
        VERIFY_IS_TRUE(store.Sessions(w.id)[0].name==L"real title");VERIFY_IS_TRUE(store.Sessions(w.id)[0].id==s.id);
        VERIFY_THROWS(store.RestoreCatalogSession(s.id,w.id,c.id,s.nativeId),std::logic_error);
        store.SetState(s.id,SessionState::Running);VERIFY_THROWS(store.RestoreCatalogSession(s.id,w.id,c.id,s.nativeId),std::logic_error);
    }
    // 向后兼容：旧版持久化文件中残留的 surface=codexChat 与 memoryReceipt 字段应平滑忽略并加载为普通会话。
    TEST_METHOD(LegacyCodexChatFieldsLoadAsTerminalSession)
    {
        using namespace agent_dock;
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directories(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const auto state = (root / L"state.json").wstring();
        DockStore store{ state };
        const auto workspace = store.AddWorkspace(root.wstring(), L"项目");
        const auto client = store.AddClient({ {}, workspace.id, L"codex", {}, AgentKind::Codex });
        store.AddSession({ {}, workspace.id, client.id, L"终端", L"terminal-id", SessionState::Exited, false });
        store.Save();
        // 往持久化 JSON 中注入旧版 codexChat 与 memoryReceipt 字段模拟历史文件升级。
        {
            std::ifstream input{ state, std::ios::binary };
            Json::Value rootJson;
            Json::CharReaderBuilder reader;
            std::string errs;
            VERIFY_IS_TRUE(Json::parseFromStream(reader, input, &rootJson, &errs));
            rootJson["sessions"][0]["surface"] = "codexChat";
            rootJson["sessions"][0]["memoryReceipt"] = std::string(64, 'a');
            std::ofstream output{ state, std::ios::binary | std::ios::trunc };
            Json::StreamWriterBuilder writer;
            writer["indentation"] = "";
            output << Json::writeString(writer, rootJson);
        }
        DockStore restored{ state };
        const auto sessions = restored.Sessions(workspace.id);
        VERIFY_ARE_EQUAL(size_t{ 1 }, sessions.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"终端" }, sessions.at(0).name);
        VERIFY_ARE_EQUAL(std::wstring{ L"terminal-id" }, sessions.at(0).nativeId);
        restored.Save();
        std::ifstream verifyInput{ state, std::ios::binary };
        std::string savedText{ std::istreambuf_iterator<char>(verifyInput), {} };
        VERIFY_IS_TRUE(savedText.find("codexChat") == std::string::npos);
        VERIFY_IS_TRUE(savedText.find("memoryReceipt") == std::string::npos);
    }
    TEST_METHOD(RenameCommandSanitizesControlCharsAndWhitespace)
    {
        using namespace agent_dock;
        VERIFY_ARE_EQUAL(std::wstring{ L"修复测试" }, SanitizeDockRenameTitle(L"  修复测试\r\n\t "));
        VERIFY_ARE_EQUAL(std::wstring{ L"/rename 修复测试\r" }, BuildDockRenameCommand(L" 修复\r\n测试 "));
        VERIFY_IS_TRUE(BuildDockRenameCommand(L" \t\r\n\u3000").empty());
        VERIFY_ARE_EQUAL(std::wstring{ L"/rename abc\r" }, BuildDockRenameCommand(L"\x01" L"abc\x7f"));
    }
    TEST_METHOD(NativeIdentityPreservesNewSessionNameUntilTitleExists)
    {
        using namespace agent_dock;
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directories(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const auto state = (root / L"state.json").wstring();
        DockStore store{state};
        const auto workspace = store.AddWorkspace(root.wstring(), L"项目");
        const auto client = store.AddClient({{}, workspace.id, L"codex", {}, AgentKind::Codex});
        const auto session = store.AddSession({{}, workspace.id, client.id, DockNewSessionName, {}, SessionState::Running, false});
        const std::wstring nativeId = L"native-session-id";
        store.BindNativeSession(session.id, workspace.id, client.id, nativeId);
        store.RenameSession(session.id, DockSessionTitle(store.Sessions(workspace.id)[0].name, nativeId, nativeId));
        store.Save();
        DockStore reloaded{state};
        VERIFY_IS_TRUE(reloaded.Sessions(workspace.id)[0].name == L"新建会话");
        VERIFY_IS_TRUE(reloaded.Sessions(workspace.id)[0].nativeId == nativeId);
        reloaded.RenameSession(session.id, DockSessionTitle(reloaded.Sessions(workspace.id)[0].name, nativeId, L"CLI 生成的标题"));
        reloaded.Save();
        DockStore titled{state};
        VERIFY_IS_TRUE(titled.Sessions(workspace.id)[0].name == L"CLI 生成的标题");
        VERIFY_IS_TRUE(titled.Sessions(workspace.id)[0].nativeId == nativeId);
    }
    // 删除只移除指定项目的 Agent 及其会话登记，重新添加后获得新的身份。
    // Args: 无。Returns: 验证隔离和持久化。Raises: 文件或断言错误。
    TEST_METHOD(RemoveClientPreservesOtherAgentsAndNativeFiles)
    {
        using namespace agent_dock;
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directories(root / L"other");
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const auto native = root / L"native-session.jsonl";
        { std::ofstream file{native}; file << "native history"; }
        DockStore store{(root / L"state.json").wstring()};
        const auto workspace = store.AddWorkspace(root.wstring(), L"项目");
        const auto other = store.AddWorkspace((root / L"other").wstring(), L"其他项目");
        const auto client = store.AddClient({{}, workspace.id, L"codex", {}, AgentKind::Codex});
        const auto sibling = store.AddClient({{}, workspace.id, L"claude", {}, AgentKind::ClaudeCode});
        const auto foreign = store.AddClient({{}, other.id, L"codex", {}, AgentKind::Codex});
        store.AddSession({L"removed", workspace.id, client.id, L"旧会话", L"native", SessionState::Exited, false});
        store.AddSession({L"retained", workspace.id, sibling.id, L"其他 Agent", {}, SessionState::Exited, false});
        VERIFY_THROWS(store.RemoveClient(other.id, client.id), std::invalid_argument);
        store.RemoveClient(workspace.id, client.id);
        store.Save();
        DockStore reloaded{(root / L"state.json").wstring()};
        VERIFY_ARE_EQUAL(size_t{1}, reloaded.Clients(workspace.id).size());
        VERIFY_IS_TRUE(reloaded.Clients(other.id)[0].id == foreign.id);
        VERIFY_ARE_EQUAL(size_t{1}, reloaded.Sessions(workspace.id).size());
        VERIFY_IS_TRUE(reloaded.Sessions(workspace.id)[0].clientId == sibling.id);
        VERIFY_IS_TRUE(std::filesystem::exists(native));
        const auto added = reloaded.AddClient({{}, workspace.id, L"codex", {}, AgentKind::Codex});
        VERIFY_IS_TRUE(added.id != client.id);
    }
    // 活跃会话禁止删除，失败后仍保留原 Agent 和所有登记。
    // Args: 无。Returns: 验证状态约束。Raises: 文件或断言错误。
    TEST_METHOD(RemoveClientRejectsActiveSessions)
    {
        using namespace agent_dock;
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directories(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        DockStore store{(root / L"state.json").wstring()};
        const auto workspace = store.AddWorkspace(root.wstring(), L"项目");
        const auto client = store.AddClient({{}, workspace.id, L"codex", {}, AgentKind::Codex});
        store.AddSession({L"running", workspace.id, client.id, L"运行", {}, SessionState::Starting, false});
        VERIFY_THROWS(store.RemoveClient(workspace.id, client.id), std::logic_error);
        store.SetState(L"running", SessionState::Running);
        VERIFY_THROWS(store.RemoveClient(workspace.id, client.id), std::logic_error);
        VERIFY_ARE_EQUAL(size_t{1}, store.Clients(workspace.id).size());
        VERIFY_ARE_EQUAL(size_t{1}, store.Sessions(workspace.id).size());
        store.SetState(L"running", SessionState::Failed);
        store.RemoveClient(workspace.id, client.id);
        VERIFY_IS_TRUE(store.Clients(workspace.id).empty());
    }
    // 同名会话跨项目检索时保持身份，归档记录不出现在候选中。
    // Args: 无。Returns: 验证搜索定位、字段匹配和数量上限。Raises: 测试或文件错误。
    TEST_METHOD(SearchPreservesCrossProjectIdentity)
    {
        using namespace agent_dock;
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directories(root / L"ProjectA");
        std::filesystem::create_directories(root / L"ProjectB");
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        DockStore store{(root / L"state.json").wstring()};
        const auto first = store.AddWorkspace((root / L"ProjectA").wstring(), L"同名项目");
        const auto second = store.AddWorkspace((root / L"ProjectB").wstring(), L"同名项目");
        const auto firstClient = store.AddClient({L"first-client", first.id, L"codex", {}, AgentKind::Codex});
        const auto secondClient = store.AddClient({L"second-client", second.id, L"codex", {}, AgentKind::Codex});
        store.AddSession({L"first-session", first.id, firstClient.id, L"共同标题", L"native-first", SessionState::Running, false});
        store.AddSession({L"second-session", second.id, secondClient.id, L"共同标题", L"native-second", SessionState::Exited, false});
        store.AddSession({L"archived", first.id, firstClient.id, L"共同标题", L"native-archived", SessionState::Exited, true});
        const auto hits = SearchDock(store, L"共同标题");
        VERIFY_ARE_EQUAL(size_t{2}, hits.size());
        VERIFY_IS_TRUE(hits[0].workspaceId == first.id && hits[0].sessionId == L"first-session");
        VERIFY_IS_TRUE(hits[1].workspaceId == second.id && hits[1].sessionId == L"second-session");
        VERIFY_ARE_EQUAL(size_t{2}, SearchDock(store, L"CODEX").size());
        VERIFY_ARE_EQUAL(size_t{2}, SearchDock(store, L"pRoJeCtA").size());
        const auto native = SearchDock(store, L"NATIVE-SECOND");
        VERIFY_ARE_EQUAL(size_t{1}, native.size());
        VERIFY_IS_TRUE(native[0].sessionId == L"second-session");
        VERIFY_ARE_EQUAL(size_t{1}, SearchDock(store, L"共同标题", 1).size());
        VERIFY_IS_TRUE(SearchDock(store, L"").empty());
        VERIFY_IS_TRUE(SearchDock(store, L"共同标题", 0).empty());
        VERIFY_IS_TRUE(SearchDock(store, L"不存在的标题").empty());
    }
    // 原视图释放后运行时仍能保存首次原生身份；替换运行时使旧通知失去授权。
    // Args: 无。Returns: 磁盘重载、运行时身份及草稿断言。Raises: 测试或文件错误。
    TEST_METHOD(NativeBindingSurvivesViewReleaseAndRejectsStaleRuntime)
    {
        using namespace agent_dock;
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directories(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const auto path = (root / L"state.json").wstring();
        auto store = std::make_shared<DockStore>(path);
        const auto workspace = store->AddWorkspace(root.wstring(), L"项目");
        const auto client = store->AddClient({L"client", workspace.id, L"codex", L"", AgentKind::Codex});
        const auto session = store->AddSession({L"session", workspace.id, client.id, L"会话", {}, SessionState::Running, false});
        store->Save();
        DockLifecycle lifecycle;
        auto view = std::make_shared<int>(1);
        const std::weak_ptr<int> oldView = view;
        const auto runtime = std::make_shared<int>(2);
        std::map<uint64_t, std::shared_ptr<int>> runtimes{{42, runtime}};
        lifecycle.contents.emplace(42, DockContentOwner{session.id, view.get()});
        // 与生产通知相同：只捕获共享模型、原运行时和固定身份，不拥有视图。
        const auto lateBinding = [&, store, expected = std::weak_ptr<int>{runtime}] {
            return lifecycle.BindNativeSession(*store, runtimes, 42, expected.lock(), session.id,
                workspace.id, client.id, L"native-late", [](const auto& candidate) { candidate.Save(); });
        };
        lifecycle.ForgetTab(view.get()); view.reset(); VERIFY_IS_TRUE(oldView.expired());
        VERIFY_IS_TRUE(lateBinding());
        DockStore restored{path}; VERIFY_IS_TRUE(restored.Sessions(workspace.id)[0].nativeId == L"native-late");
        runtimes.at(42) = std::make_shared<int>(3);
        lifecycle.pending.emplace(L"draft", Session{L"draft", workspace.id, client.id, L"其他草稿", {}, SessionState::Running, false});
        VERIFY_IS_FALSE(lateBinding()); VERIFY_ARE_EQUAL(size_t{1}, lifecycle.pending.size());
        DockStore unchanged{path}; VERIFY_ARE_EQUAL(size_t{1}, unchanged.Sessions(workspace.id).size());
    }

    // 磁盘保存失败保留原生身份及其他草稿，后续提交保留最新共享名称并可重载。
    // Args: 无。Returns: 保存失败、草稿重试与磁盘身份断言。Raises: 测试或文件错误。
    TEST_METHOD(NativeBindingSaveFailureRetainsDraftAndLatestMetadata)
    {
        using namespace agent_dock;
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directories(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const auto state = root / L"state.json";
        DockStore store{state.wstring()};
        const auto workspace = store.AddWorkspace(root.wstring(), L"项目");
        const auto client = store.AddClient({L"client", workspace.id, L"claude", L"", AgentKind::ClaudeCode});
        const auto session = store.AddSession({L"session", workspace.id, client.id, L"旧名称", {}, SessionState::Running, false});
        store.Save();
        DockLifecycle lifecycle;
        lifecycle.pending.emplace(L"draft", Session{L"draft", workspace.id, client.id, L"其他草稿", {}, SessionState::Running, false});
        store.RenameSession(session.id, L"最新名称");
        const auto runtime = std::make_shared<int>(1);
        std::map<uint64_t, std::shared_ptr<int>> runtimes{{42, runtime}};
        // 用真实独占文件句柄阻止原子替换，不模拟 Save 的内部行为。
        wil::unique_handle blocked{CreateFileW(state.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
        VERIFY_IS_TRUE(blocked.is_valid());
        bool failed{};
        try { lifecycle.BindNativeSession(store, runtimes, 42, runtime, session.id, workspace.id, client.id,
            L"native-kept", [](const auto& candidate) { candidate.Save(); }); }
        catch (...) { failed = true; }
        VERIFY_IS_TRUE(failed); VERIFY_IS_TRUE(store.Sessions(workspace.id)[0].nativeId.empty());
        VERIFY_IS_TRUE(lifecycle.HasPending(session.id));
        const auto projected = lifecycle.Snapshot(store);
        for (const auto& row : projected.Sessions(workspace.id)) if (row.id == session.id)
        { VERIFY_IS_TRUE(row.nativeId == L"native-kept"); VERIFY_IS_TRUE(row.name == L"最新名称"); }
        VERIFY_IS_TRUE(lifecycle.pending.contains(L"draft"));
        blocked.reset();
        store.RenameWorkspace(workspace.id, L"其他窗口项目名");
        store.RenameSession(session.id, L"失败后再次重命名");
        store.SetState(session.id, SessionState::Starting);
        lifecycle.Commit(store, [](const auto& candidate) { candidate.Save(); });
        for (const auto& row : store.Sessions(workspace.id)) if (row.id == session.id)
            VERIFY_IS_TRUE(row.state == SessionState::Starting);
        DockStore restored{state.wstring()};
        VERIFY_IS_TRUE(restored.Workspaces()[0].name == L"其他窗口项目名");
        VERIFY_ARE_EQUAL(size_t{2}, restored.Sessions(workspace.id).size());
        for (const auto& row : restored.Sessions(workspace.id)) if (row.id == session.id)
        { VERIFY_IS_TRUE(row.nativeId == L"native-kept"); VERIFY_IS_TRUE(row.name == L"失败后再次重命名"); }
        VERIFY_IS_FALSE(lifecycle.HasPending());

        // 已准入声明不因原运行时退出而失效；重试只保存原应用会话的元数据。
        const auto next = store.AddSession({L"next", workspace.id, client.id, L"新运行时会话", {}, SessionState::Running, false});
        store.Save();
        blocked.reset(CreateFileW(state.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        VERIFY_IS_TRUE(blocked.is_valid()); failed = false;
        try { lifecycle.BindNativeSession(store, runtimes, 42, runtime, next.id, workspace.id, client.id,
            L"retired-native", [](const auto& candidate) { candidate.Save(); }); }
        catch (...) { failed = true; }
        VERIFY_IS_TRUE(failed); blocked.reset();
        runtimes.erase(42);
        store.RenameSession(next.id, L"新代名称");
        store.SetState(next.id, SessionState::Exited);
        lifecycle.Commit(store, [](const auto& candidate) { candidate.Save(); });
        VERIFY_IS_FALSE(lifecycle.HasPending(next.id));
        DockStore retiredReload{state.wstring()};
        for (const auto& row : retiredReload.Sessions(workspace.id)) if (row.id == next.id)
        { VERIFY_IS_TRUE(row.nativeId == L"retired-native"); VERIFY_IS_TRUE(row.name == L"新代名称"); }
        store.RenameSession(next.id, L"关闭后可管理"); store.Archive(next.id); store.Save();
        // 另一个已准入声明被新持久身份取代，成功保存后转为诊断终态，不永久阻断管理。
        const auto conflict = store.AddSession({L"conflict", workspace.id, client.id, L"冲突会话", {}, SessionState::Running, false});
        store.Save(); runtimes.emplace(42, runtime);
        blocked.reset(CreateFileW(state.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        VERIFY_IS_TRUE(blocked.is_valid()); failed = false;
        try { lifecycle.BindNativeSession(store, runtimes, 42, runtime, conflict.id, workspace.id, client.id,
            L"superseded-native", [](const auto& candidate) { candidate.Save(); }); }
        catch (...) { failed = true; }
        VERIFY_IS_TRUE(failed);
        store.BindNativeSession(conflict.id, workspace.id, client.id, L"other-native");
        store.SetState(conflict.id, SessionState::Exited); store.Archive(conflict.id);
        failed = false;
        try { lifecycle.Commit(store, [](const auto& candidate) { candidate.Save(); }); }
        catch (...) { failed = true; }
        VERIFY_IS_TRUE(failed); VERIFY_IS_TRUE(lifecycle.HasPending(conflict.id));
        VERIFY_IS_TRUE(lifecycle.RejectedNativeClaims().empty()); blocked.reset();
        lifecycle.Commit(store, [](const auto& candidate) { candidate.Save(); });
        VERIFY_IS_FALSE(lifecycle.HasPending(conflict.id));
        VERIFY_ARE_EQUAL(size_t{1}, lifecycle.RejectedNativeClaims().size());
        VERIFY_IS_TRUE(lifecycle.RejectedNativeClaims()[0].nativeId == L"superseded-native");
        VERIFY_IS_TRUE(lifecycle.RejectedNativeClaims()[0].reason == DockLifecycle::NativeClaimRejectionReason::Superseded);
        DockStore conflictReload{state.wstring()};
        for (const auto& row : conflictReload.Sessions(workspace.id)) if (row.id == conflict.id)
        { VERIFY_IS_TRUE(row.nativeId == L"other-native"); VERIFY_IS_TRUE(row.archived); }
    }
    // 历史渲染使用模型最新友好名，重命名不改变定位身份或真实数据库引用。
    // Args: 无。Returns: 标签与不可变来源身份断言。Raises: 测试错误。
    TEST_METHOD(HistoryLabelsFollowModelRenameWithoutChangingIdentity)
    {
        using namespace agent_dock;DockStore model{L"unused.json"};const auto workspace=model.AddWorkspace(std::filesystem::temp_directory_path().wstring(),L"Before project");const auto client=model.AddClient({L"c",workspace.id,L"codex",L"",AgentKind::Codex});const auto session=model.AddSession({L"s",workspace.id,client.id,L"Before session",L"native",SessionState::Exited,false});
        Json::Value row;row["id"]=Json::Int64{42};row["workspace_id"]=winrt::to_string(workspace.id);row["client_id"]="c";row["session_id"]="s";row["workspace_name"]="old database label";row["session_name"]="old database label";row["source_ref"]["message_row_id"]=Json::Int64{42};const auto identity=row["source_ref"];
        history_ui::ApplyModelLabels(row,model);VERIFY_IS_TRUE(row["workspace_name"]=="Before project");VERIFY_IS_TRUE(row["session_name"]=="Before session");
        model.RenameWorkspace(workspace.id,L"Renamed project");model.RenameSession(session.id,L"Renamed session");history_ui::ApplyModelLabels(row,model);VERIFY_IS_TRUE(row["workspace_name"]=="Renamed project");VERIFY_IS_TRUE(row["session_name"]=="Renamed session");VERIFY_IS_TRUE(row["source_ref"]==identity);VERIFY_IS_TRUE(row["id"]==42);VERIFY_IS_TRUE(row["session_id"]=="s");
        row["client_id"]="foreign";row["session_name"]="foreign session";history_ui::ApplyModelLabels(row,model);VERIFY_IS_TRUE(row["session_name"]=="foreign session");
    }
    // 旧关闭内容不能把新恢复预留再次投影成 Exited。
    // Args: 无。Returns: 同进程历史关闭分支断言。Raises: 测试错误。
    TEST_METHOD(LifecycleResumeReservationSurvivesClosedContentProjection)
    {
        using namespace agent_dock;
        DockStore shared{L"unused.json"};const auto workspace=shared.AddWorkspace(std::filesystem::temp_directory_path().wstring(),L"fixture");
        const auto client=shared.AddClient({L"client",workspace.id,L"codex",L"",AgentKind::Codex});
        const auto session=shared.AddSession({L"session",workspace.id,client.id,L"kept name",L"native",SessionState::Exited,false});
        DockLifecycle lifecycle;lifecycle.contents.emplace(1,DockContentOwner{session.id,reinterpret_cast<void*>(1),false,true});
        const auto reservation=lifecycle.BeginResume(shared,session);VERIFY_IS_TRUE(reservation.has_value());
        const auto snapshot=lifecycle.Snapshot(shared);
        VERIFY_IS_TRUE(snapshot.Sessions(workspace.id)[0].state==SessionState::Starting);
        VERIFY_IS_TRUE(lifecycle.SessionsForTab(reinterpret_cast<void*>(1)).empty());
    }
    // 保留的旧输出独立于下一代运行时，跨窗口旧回滚不能覆盖新状态。
    // Args: 无。Returns: 退役、重复恢复和代次提交断言。Raises: 测试错误。
    TEST_METHOD(LifecycleResumeRetainsOutputAndRejectsStaleRollback)
    {
        using namespace agent_dock;
        DockStore shared{L"unused.json"};const auto workspace=shared.AddWorkspace(std::filesystem::temp_directory_path().wstring(),L"fixture");const auto client=shared.AddClient({L"client",workspace.id,L"codex",L"",AgentKind::Codex});
        const auto session=shared.AddSession({L"session",workspace.id,client.id,L"original",L"native",SessionState::Exited,false});DockLifecycle lifecycle;
        const auto oldTab=reinterpret_cast<void*>(1);lifecycle.contents.emplace(1,DockContentOwner{session.id,oldTab,false,true});
        const auto first=lifecycle.BeginResume(shared,session);VERIFY_IS_TRUE(first.has_value());VERIFY_IS_TRUE(first->retired.contains(1));VERIFY_IS_TRUE(lifecycle.contents.at(1).tab==oldTab);VERIFY_IS_TRUE(lifecycle.contents.at(1).session.empty());
        VERIFY_IS_FALSE(lifecycle.BeginResume(shared,session).has_value());
        shared.RenameSession(session.id,L"other window name");shared.SetState(session.id,SessionState::Running);
        VERIFY_IS_FALSE(lifecycle.CancelResume(shared,*first));VERIFY_IS_TRUE(shared.Sessions(workspace.id)[0].state==SessionState::Running);VERIFY_IS_TRUE(shared.Sessions(workspace.id)[0].name==L"other window name");
        shared.SetState(session.id,SessionState::Exited);const auto second=lifecycle.BeginResume(shared,session);VERIFY_IS_TRUE(second.has_value());VERIFY_IS_TRUE(second->token!=first->token);
        VERIFY_IS_FALSE(lifecycle.CancelResume(shared,*first));VERIFY_IS_TRUE(lifecycle.OwnsResume(lifecycle.Snapshot(shared),*second));
        lifecycle.contents.emplace(2,DockContentOwner{session.id,reinterpret_cast<void*>(2),false,false});VERIFY_IS_TRUE(lifecycle.CompleteResume(shared,*second));VERIFY_IS_FALSE(lifecycle.CompleteResume(shared,*first));
        VERIFY_IS_TRUE(lifecycle.Snapshot(shared).Sessions(workspace.id)[0].state==SessionState::Running);VERIFY_IS_TRUE(lifecycle.SessionsForTab(oldTab).empty());VERIFY_ARE_EQUAL(size_t{1},lifecycle.SessionsForTab(reinterpret_cast<void*>(2)).size());
        lifecycle.contents.at(2).closed=true;shared.SetState(session.id,SessionState::Exited);const auto third=lifecycle.BeginResume(shared,session);VERIFY_IS_TRUE(third.has_value());shared.RenameSession(session.id,L"kept on rollback");
        VERIFY_IS_TRUE(lifecycle.CancelResume(shared,*third));VERIFY_IS_TRUE(shared.Sessions(workspace.id)[0].state==SessionState::Exited);VERIFY_IS_TRUE(shared.Sessions(workspace.id)[0].name==L"kept on rollback");
    }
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
    // 已有会话的失败保存重试应更新状态，同时保留其他窗口的新名称与身份字段。
    // Args: 无。Returns: 候选与共享模型断言。Raises: 测试断言错误。
    TEST_METHOD(LifecycleExistingPendingRetriesStateWithoutReplacingMetadata)
    {
        using namespace agent_dock;
        DockStore shared{ L"unused.json" };
        const auto workspace = shared.AddWorkspace(std::filesystem::temp_directory_path().wstring(), L"测试");
        const auto session = shared.AddSession({ L"existing", workspace.id, {}, L"原名称", {}, SessionState::Starting, false });
        DockLifecycle lifecycle;
        auto desired = session;
        desired.state = SessionState::Running;
        lifecycle.StagePending(shared, desired);
        shared.RenameSession(session.id, L"其他窗口名称");
        VERIFY_THROWS(lifecycle.Commit(shared, [](const auto&) { throw std::runtime_error("busy"); }), std::runtime_error);
        VERIFY_IS_TRUE(shared.Sessions(workspace.id)[0].state == SessionState::Starting);
        lifecycle.Commit(shared, [](const auto&) {});
        const auto actual = shared.Sessions(workspace.id);
        VERIFY_ARE_EQUAL(size_t{1}, actual.size());
        VERIFY_IS_TRUE(actual[0].state == SessionState::Running);
        VERIFY_IS_TRUE(actual[0].name == L"其他窗口名称");
        VERIFY_IS_FALSE(lifecycle.HasPending());
    }

    // 旧退出草稿不得覆盖已恢复的运行状态，也不得解除其他窗口归档。
    // Args: 无。Returns: 并发状态断言。Raises: 测试断言错误。
    TEST_METHOD(LifecycleExistingPendingPreservesNewerStateAndArchive)
    {
        using namespace agent_dock;
        DockStore shared{ L"unused.json" };
        const auto workspace = shared.AddWorkspace(std::filesystem::temp_directory_path().wstring(), L"测试");
        auto session = shared.AddSession({ L"existing", workspace.id, {}, L"原名称", {}, SessionState::Starting, false });
        DockLifecycle lifecycle;
        session.state = SessionState::Exited;
        lifecycle.StagePending(shared, session);
        shared.SetState(session.id, SessionState::Running);
        lifecycle.Commit(shared, [](const auto&) {});
        VERIFY_IS_TRUE(shared.Sessions(workspace.id)[0].state == SessionState::Running);
        session = shared.Sessions(workspace.id)[0];
        session.state = SessionState::Failed;
        lifecycle.StagePending(shared, session);
        shared.SetState(session.id, SessionState::Exited);
        shared.Archive(session.id);
        lifecycle.Commit(shared, [](const auto&) {});
        VERIFY_IS_TRUE(shared.Sessions(workspace.id)[0].archived);
        VERIFY_IS_TRUE(shared.Sessions(workspace.id)[0].state == SessionState::Exited);
    }

    // 同一内容 ID 的新运行时代次使旧失败草稿失效，重复暂存则替换旧检查器。
    // Args: 无。Returns: 运行时代次及重复暂存断言。Raises: 测试断言错误。
    TEST_METHOD(LifecyclePendingRejectsOwnerGenerationABAAndReplacesGuard)
    {
        using namespace agent_dock;
        DockStore shared{ L"unused.json" };
        const auto workspace = shared.AddWorkspace(std::filesystem::temp_directory_path().wstring(), L"测试");
        auto desired = shared.AddSession({ L"existing", workspace.id, {}, L"原名称", {}, SessionState::Running, false });
        DockLifecycle lifecycle;
        lifecycle.contents.emplace(42, DockContentOwner{desired.id});
        lifecycle.AdvanceContentGeneration(42);
        desired.state = SessionState::Failed;
        lifecycle.StagePending(shared, desired);
        VERIFY_THROWS(lifecycle.Commit(shared, [](const auto&) { throw std::runtime_error("busy"); }), std::runtime_error);
        lifecycle.AdvanceContentGeneration(42);
        VERIFY_IS_TRUE(lifecycle.Snapshot(shared).Sessions(workspace.id)[0].state == SessionState::Running);
        lifecycle.StagePending(shared, desired, [] { return false; });
        VERIFY_IS_TRUE(lifecycle.Snapshot(shared).Sessions(workspace.id)[0].state == SessionState::Running);
        lifecycle.StagePending(shared, desired, [] { return true; });
        lifecycle.Commit(shared, [](const auto&) {});
        VERIFY_IS_TRUE(shared.Sessions(workspace.id)[0].state == SessionState::Failed);
        VERIFY_IS_FALSE(lifecycle.HasPending());
    }

    // 新会话创建重试遇到其他窗口已登记同 ID 时保留最新共享记录。
    // Args: 无。Returns: 名称和归档断言。Raises: 测试断言错误。
    TEST_METHOD(LifecyclePendingCreationDoesNotReplacePublishedSession)
    {
        using namespace agent_dock;
        DockStore shared{ L"unused.json" };
        const auto workspace = shared.AddWorkspace(std::filesystem::temp_directory_path().wstring(), L"测试");
        DockLifecycle lifecycle;
        lifecycle.StagePending(shared, Session{L"new", workspace.id, {}, L"旧草稿", {}, SessionState::Running, false});
        shared.AddSession({L"new", workspace.id, {}, L"已发布", {}, SessionState::Exited, true});
        lifecycle.Commit(shared, [](const auto&) {});
        const auto actual = shared.Sessions(workspace.id);
        VERIFY_ARE_EQUAL(size_t{1}, actual.size());
        VERIFY_IS_TRUE(actual[0].name == L"已发布");
        VERIFY_IS_TRUE(actual[0].archived);
    }

    // 新建身份保留，但首次运行绑定失效不得在重试时虚报 Running。
    // Args: 无。Returns: 失效、关闭证据与新代暂存断言。Raises: 测试断言错误。
    TEST_METHOD(LifecyclePendingCreationSeparatesIdentityFromRuntimeClaim)
    {
        using namespace agent_dock;
        DockStore shared{ L"unused.json" };
        const auto workspace = shared.AddWorkspace(std::filesystem::temp_directory_path().wstring(), L"测试");
        DockLifecycle lifecycle;
        const Session desired{L"new", workspace.id, {}, L"历史身份", {}, SessionState::Running, false};
        lifecycle.contents.emplace(42, DockContentOwner{desired.id});
        lifecycle.AdvanceContentGeneration(42);
        bool current = true;
        lifecycle.StagePending(shared, desired, [&] { return current; });
        VERIFY_THROWS(lifecycle.Commit(shared, [](const auto&) { throw std::runtime_error("busy"); }), std::runtime_error);
        current = false;
        auto snapshot = lifecycle.Snapshot(shared).Sessions(workspace.id);
        VERIFY_ARE_EQUAL(size_t{1}, snapshot.size());
        VERIFY_IS_TRUE(snapshot[0].name == L"历史身份");
        VERIFY_IS_TRUE(snapshot[0].state == SessionState::Failed);
        lifecycle.contents.at(42).closed = true;
        VERIFY_IS_TRUE(lifecycle.Snapshot(shared).Sessions(workspace.id)[0].state == SessionState::Exited);
        lifecycle.contents.erase(42);
        VERIFY_IS_TRUE(lifecycle.Snapshot(shared).Sessions(workspace.id)[0].state == SessionState::Failed);
        lifecycle.contents.emplace(42, DockContentOwner{desired.id});
        lifecycle.AdvanceContentGeneration(42);
        current = true;
        VERIFY_IS_TRUE(lifecycle.Snapshot(shared).Sessions(workspace.id)[0].state == SessionState::Failed);
        lifecycle.StagePending(shared, desired, [&] { return current; });
        lifecycle.Commit(shared, [](const auto&) {});
        VERIFY_IS_TRUE(shared.Sessions(workspace.id)[0].state == SessionState::Running);
        VERIFY_IS_FALSE(lifecycle.HasPending());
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
    TEST_METHOD(ReorderClientsPersistsOrderAndRejectsInvalidSets)
    {
        using namespace agent_dock;
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        const auto cleanup = wil::scope_exit([&] { std::error_code ec; std::filesystem::remove_all(root, ec); });
        std::filesystem::create_directories(root / L"w1");
        std::filesystem::create_directories(root / L"w2");

        const auto statePath = (root / L"state.json").wstring();
        DockStore store{ statePath };
        const auto w1 = store.AddWorkspace((root / L"w1").wstring(), L"w1");
        const auto w2 = store.AddWorkspace((root / L"w2").wstring(), L"w2");
        const auto c1 = store.AddClient({ {}, w1.id, L"codex.exe", {}, AgentKind::Codex });
        const auto c2 = store.AddClient({ {}, w1.id, L"claude.exe", {}, AgentKind::ClaudeCode });
        const auto c3 = store.AddClient({ {}, w1.id, L"agy.exe", {}, AgentKind::Antigravity });
        const auto other = store.AddClient({ {}, w2.id, L"codex.exe", {}, AgentKind::Codex });

        store.ReorderClients(w1.id, { c3.id, c1.id, c2.id });
        store.Save();

        DockStore reloaded{ statePath };
        const auto ordered = reloaded.Clients(w1.id);
        VERIFY_ARE_EQUAL(size_t{ 3 }, ordered.size());
        VERIFY_ARE_EQUAL(c3.id, ordered[0].id);
        VERIFY_ARE_EQUAL(c1.id, ordered[1].id);
        VERIFY_ARE_EQUAL(c2.id, ordered[2].id);
        VERIFY_ARE_EQUAL(size_t{ 1 }, reloaded.Clients(w2.id).size());
        VERIFY_ARE_EQUAL(other.id, reloaded.Clients(w2.id)[0].id);

        VERIFY_THROWS(reloaded.ReorderClients(L"missing", { c1.id }), std::invalid_argument);
        VERIFY_THROWS(reloaded.ReorderClients(w1.id, { c1.id, c2.id }), std::invalid_argument);
        VERIFY_THROWS(reloaded.ReorderClients(w1.id, { c1.id, c1.id, c2.id }), std::invalid_argument);
        VERIFY_THROWS(reloaded.ReorderClients(w1.id, { c1.id, c2.id, other.id }), std::invalid_argument);
        VERIFY_ARE_EQUAL(c3.id, reloaded.Clients(w1.id)[0].id);
    }
};

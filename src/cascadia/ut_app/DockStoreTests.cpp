#include "precomp.h"
#include "../TerminalApp/DockStore.h"
#include <filesystem>
#include <cwctype>
using namespace WEX::TestExecution;
class DockStoreTests
{
    TEST_CLASS(DockStoreTests);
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

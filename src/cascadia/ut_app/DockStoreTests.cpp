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
};

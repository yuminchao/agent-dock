#include "pch.h"
#include "TerminalPage.h"
#include "DockSidebar.h"
#include <filesystem>
#include <shlobj.h>

namespace winrt::TerminalApp::implementation
{
    // 加载用户登记并连接弱引用事件；加载错误仅显示，不保存覆盖原文件。
    // Raises: XAML 初始化错误。
    void TerminalPage::_InitializeDock()
    {
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        sidebar->AddWorkspaceButton().IsEnabled(false);
        sidebar->AddAgentButton().IsEnabled(false);
        sidebar->NewTerminalButton().IsEnabled(false);
        sidebar->WorkspaceList().SelectionChanged([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->_DockWorkspaceSelectionChanged();
            }
        });
        try
        {
            PWSTR profile = nullptr;
            check_hresult(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
            const auto cleanup = wil::scope_exit([&] { CoTaskMemFree(profile); });
            const auto path = std::filesystem::path{ profile } / L".agent-dock" / L"workbench.json";
            std::filesystem::create_directories(path.parent_path());
            _dockStore = std::make_unique<agent_dock::DockStore>(path.wstring());
            _RefreshDock();
        }
        catch (...)
        {
            _dockStore.reset();
            sidebar->WorkspaceList().IsEnabled(false);
            sidebar->StatusText().Text(L"项目登记加载失败；原文件已保留");
        }
    }

    // 刷新登记快照，使用递归保护避免程序选择再次触发刷新。
    void TerminalPage::_RefreshDock()
    {
        if (!_dockStore || _dockRefreshing)
        {
            return;
        }
        _dockRefreshing = true;
        const auto cleanup = wil::scope_exit([&] { _dockRefreshing = false; });
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        const auto list = sidebar->WorkspaceList();
        list.Items().Clear();
        sidebar->AgentTree().RootNodes().Clear();
        const auto workspaces = _dockStore->Workspaces();
        if (_dockActiveWorkspace.empty() && !workspaces.empty())
        {
            _dockActiveWorkspace = workspaces.front().id;
        }
        sidebar->StatusText().Text(L"请选择或添加项目");
        for (const auto& workspace : workspaces)
        {
            Windows::UI::Xaml::Controls::ListViewItem item;
            item.Content(box_value(hstring{ workspace.name }));
            item.Tag(box_value(hstring{ workspace.id }));
            list.Items().Append(item);
            if (workspace.id == _dockActiveWorkspace)
            {
                list.SelectedItem(item);
                sidebar->StatusText().Text(workspace.path);
            }
        }
    }

    // 读取用户选择并刷新工作区对应内容。
    void TerminalPage::_DockWorkspaceSelectionChanged()
    {
        if (_dockRefreshing || !_dockStore)
        {
            return;
        }
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        const auto item = sidebar->WorkspaceList().SelectedItem().try_as<Windows::UI::Xaml::Controls::ListViewItem>();
        _dockActiveWorkspace = item ? std::wstring{ unbox_value<hstring>(item.Tag()) } : std::wstring{};
        _RefreshDock();
    }
}

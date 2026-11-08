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
            sidebar->AddWorkspaceButton().Click([weak = get_weak()](auto&&, auto&&) {
                if (const auto self = weak.get())
                {
                    self->_DockAddWorkspace();
                }
            });
            sidebar->AddWorkspaceButton().IsEnabled(true);
        }
        catch (...)
        {
            _dockStore.reset();
            sidebar->WorkspaceList().IsEnabled(false);
            sidebar->StatusText().Text(L"项目登记加载失败；原文件已保留");
        }
    }

    // 显示登记对话框并先保存候选快照，再发布到侧栏模型。
    // Returns: 异步完成；取消不修改登记，失败显示中文提示。
    safe_void_coroutine TerminalPage::_DockAddWorkspace()
    {
        const auto lifetime = get_strong();
        try
        {
            const auto presenter = _dialogPresenter.get();
            if (!presenter || !_dockStore)
            {
                co_return;
            }
            using namespace Windows::UI::Xaml::Controls;
            TextBox pathBox;
            pathBox.Header(box_value(L"本地项目目录"));
            Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(pathBox, L"DockProjectPath");
            TextBox nameBox;
            nameBox.Header(box_value(L"项目名称（可选）"));
            Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(nameBox, L"DockProjectName");
            StackPanel content;
            content.Children().Append(pathBox);
            content.Children().Append(nameBox);
            ContentDialog dialog;
            dialog.Title(box_value(L"添加项目"));
            dialog.Content(content);
            dialog.PrimaryButtonText(L"添加");
            dialog.CloseButtonText(L"取消");
            if (co_await presenter.ShowDialog(dialog) != ContentDialogResult::Primary)
            {
                co_return;
            }
            const std::wstring path{ pathBox.Text() };
            if (path.empty())
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"添加项目失败：请输入本地项目目录");
                co_return;
            }
            std::wstring name{ nameBox.Text() };
            if (name.empty())
            {
                const auto normalized = std::filesystem::path{ path }.lexically_normal();
                name = normalized.filename().wstring();
                if (name.empty())
                {
                    name = normalized.parent_path().filename().wstring();
                }
                if (name.empty())
                {
                    name = path;
                }
            }
            auto candidate = *_dockStore;
            const auto workspace = candidate.AddWorkspace(path, name);
            candidate.Save();
            *_dockStore = std::move(candidate);
            _dockActiveWorkspace = workspace.id;
            _RefreshDock();
        }
        catch (...)
        {
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"添加项目失败：请确认目录存在、可访问且登记文件可写；原登记已保留");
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

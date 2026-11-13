#include "pch.h"
#include "TerminalPage.h"
#include "DockSidebar.h"
#include "TabHeaderControl.h"
#include "Remoting.h"
#include "DockClientProbe.h"
#include "DockLifecycle.h"
#include "DockHistoryView.h"
#include "DockMemoryView.h"
#include "DockAgentLaunch.h"
#include <filesystem>
#include <shlobj.h>
#include <mutex>
#include <map>
#include "../TerminalSettingsAppAdapterLib/TerminalSettings.h"

namespace winrt::TerminalApp::implementation
{
    namespace
    {
        struct DockDragTicket
        {
            winrt::guid token;
            bool requested{ false };
        };
        std::recursive_mutex dockStateMutex;
        std::shared_ptr<agent_dock::DockStore> dockSharedStore;
        using agent_dock::DockContentOwner;
        agent_dock::DockLifecycle dockLifecycle;
        auto& dockContents = dockLifecycle.contents;
        std::mutex dockDragMutex;
        std::map<uint64_t, DockDragTicket> dockDragTickets;
        std::map<uint64_t, std::shared_ptr<agent_dock::DockAgentLaunch>> dockAgentLaunches;
        std::map<std::wstring,std::pair<uint64_t,uint64_t>> dockLayoutPreparing;
        std::map<std::wstring,std::wstring> dockLayoutAliases;
    }
    // 加载用户登记并连接弱引用事件；加载错误仅显示，不保存覆盖原文件。
    // Raises: XAML 初始化错误。
    void TerminalPage::_InitializeDock()
    {
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());

        sidebar->MemoryButton().Click([weak = get_weak()](auto&&, auto&&) { if (const auto self = weak.get()) self->_DockShowMemory(); });
        sidebar->HistoryButton().Click([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get()) self->_DockShowHistory();
        });
        sidebar->AddWorkspaceButton().IsEnabled(false);
        sidebar->AddAgentButton().IsEnabled(false);
        sidebar->NewTerminalButton().IsEnabled(false);
        sidebar->NativeMenuButton().Click([weak = get_weak()](const auto& sender, auto&&) {
            if (const auto self = weak.get())
            {
                if (self->_newTabButton && self->_newTabButton.Flyout())
                    self->_newTabButton.Flyout().ShowAt(sender.template as<Windows::UI::Xaml::FrameworkElement>());
            }
        });
        // 文件和目录拖入菜单按钮时沿用原生新终端流程，项目尚未登记时也可使用。
        sidebar->NativeMenuButton().AllowDrop(true);
        sidebar->NativeMenuButton().DragOver([](auto&&, const Windows::UI::Xaml::DragEventArgs& args) {
            if (args.DataView().Contains(Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems()))
                args.AcceptedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Copy);
        });
        sidebar->NativeMenuButton().Drop({ get_weak(), &TerminalPage::_NewTerminalByDrop });
        sidebar->WindowLayoutButton().Click([weak = get_weak()](const auto& sender, auto&&) {
            if (const auto self = weak.get())
            {
                if (self->_workspaceFlyout)
                    self->_workspaceFlyout.ShowAt(sender.template as<Windows::UI::Xaml::FrameworkElement>());
            }
        });
        sidebar->WorkspaceList().SelectionChanged([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->_DockWorkspaceSelectionChanged();
            }
        });
        _DockDropTarget(sidebar->AgentTree());
        sidebar->AgentTree().ItemInvoked([weak = get_weak()](auto&&, auto&& args) {
            if (const auto self = weak.get())
                self->_DockSessionInvoked(args.InvokedItem().template try_as<Microsoft::UI::Xaml::Controls::TreeViewNode>());
        });
        // 键盘上下文菜单事件由树项接收，不能仅依赖标题子元素的指针事件。
        sidebar->AgentTree().ContextRequested([weak = get_weak()](auto&&, auto&& args) {
            if (const auto self = weak.get())
            {
                const auto tree = get_self<implementation::DockSidebar>(self->DockNavigation())->AgentTree();
                const auto node = tree.SelectedNode();
                if (!node) return;
                winrt::TerminalApp::Tab target{ nullptr };
                for (const auto& entry : self->_dockNativeNodes)
                    if (entry.first == node) target = entry.second;
                for (const auto& entry : self->_dockSessionNodes)
                    if (entry.first == node)
                        for (const auto& live : self->_dockTabs)
                            if (live.first == entry.second) target = live.second;
                uint32_t index{};
                if (!target || !self->_tabs.IndexOf(target, index))
                {
                    for (const auto& entry : self->_dockSessionNodes)
                        if (entry.first == node)
                        {
                            if (const auto anchor = node.Content().try_as<Windows::UI::Xaml::FrameworkElement>())
                            {
                                self->_DockMetadataMenu(self->_dockActiveWorkspace, entry.second).ShowAt(anchor);
                                args.Handled(true);
                            }
                            break;
                        }
                    return;
                }
                self->_DockSessionInvoked(node);
                const auto anchor = node.Content().try_as<Windows::UI::Xaml::FrameworkElement>();
                if (!anchor) return;
                if (const auto impl = self->_GetTabImpl(target))
                    impl->NavigationHeader(anchor.as<winrt::TerminalApp::TabHeaderControl>());
                for (const auto& entry : self->_dockSessionNodes)
                    if (entry.first == node)
                    {
                        self->_DockMetadataMenu(self->_dockActiveWorkspace, entry.second).ShowAt(anchor);
                        args.Handled(true);
                        return;
                    }
                if (const auto menu = target.TabViewItem().ContextFlyout())
                {
                    menu.ShowAt(anchor);
                    args.Handled(true);
                }
            }
        });
        try
        {
            PWSTR profile = nullptr;
            check_hresult(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
            const auto cleanup = wil::scope_exit([&] { CoTaskMemFree(profile); });
            const auto path = std::filesystem::path{ profile } / L".agent-dock" / L"workbench.json";
            std::filesystem::create_directories(path.parent_path());
            {
                std::lock_guard lock{ dockStateMutex };
                _dockStore = dockSharedStore;
                if (!_dockStore)
                {
                    _dockStore = std::make_shared<agent_dock::DockStore>(path.wstring());
                    dockSharedStore = _dockStore;
                }
            }
            _RefreshDock();
            sidebar->AddWorkspaceButton().Click([weak = get_weak()](auto&&, auto&&) {
                if (const auto self = weak.get())
                {
                    self->_DockAddWorkspace();
                }
            });
            sidebar->AddAgentButton().Click([weak = get_weak()](auto&&, auto&&) {
                if (const auto self = weak.get())
                {
                    self->_DockAddAgent();
                }
            });
            sidebar->NewTerminalButton().Click([weak = get_weak()](auto&&, auto&&) {
                if (const auto self = weak.get()) self->_DockNewTerminal();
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
            std::unique_lock stateLock{ dockStateMutex };
            auto candidate = dockLifecycle.Snapshot(*_dockStore);
            const auto workspace = candidate.AddWorkspace(path, name);
            candidate.Save();
            *_dockStore = std::move(candidate);
            dockLifecycle.AcknowledgeCommittedDrafts(*_dockStore);
            _dockActiveWorkspace = workspace.id;
            stateLock.unlock();
            _RefreshDock();
        }
        catch (...)
        {
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"无法完成添加项目，请检查项目列表和状态文件");
        }
    }

    // 对捕获的身份执行元数据操作；取消及失败不发布候选。
    // Args: workspaceId: 项目；sessionId: 历史会话；remove: 移除或归档。
    // Returns: 异步完成。Raises: 异常显示在侧栏。
    safe_void_coroutine TerminalPage::_DockEditMetadata(std::wstring workspaceId, std::wstring sessionId, bool remove)
    {
        const auto lifetime = get_strong();
        try
        {
            const auto presenter = _dialogPresenter.get();
            const auto initial = _DockSnapshot();
            if (!presenter || !initial) co_return;
            std::wstring name;
            bool found = false;
            if (sessionId.empty())
            {
                for (const auto& workspace : initial->Workspaces())
                    if (workspace.id == workspaceId) { name = workspace.name; found = true; }
            }
            else
                for (const auto& session : initial->Sessions(workspaceId))
                    if (session.id == sessionId && !session.archived) { name = session.name; found = true; }
            if (!found) co_return;
            using namespace Windows::UI::Xaml::Controls;
            TextBox nameBox;
            nameBox.Text(name);
            ContentDialog dialog;
            dialog.Title(box_value(remove ? L"确认移除登记" : L"重命名"));
            if (remove) dialog.Content(box_value(sessionId.empty() ? L"移除项目登记和下属会话列表，磁盘、记忆与聊天历史保留。运行中的会话不会自动结束。" : L"归档后隐藏会话列表项，保留聊天历史。"));
            else dialog.Content(nameBox);
            dialog.PrimaryButtonText(remove ? L"确认" : L"保存");
            dialog.CloseButtonText(L"取消");
            if (co_await presenter.ShowDialog(dialog) != ContentDialogResult::Primary) co_return;
            const std::wstring editedName{ nameBox.Text() };
            std::unique_lock lock{ dockStateMutex };
            if (!_dockStore) co_return;
            auto candidate = dockLifecycle.Snapshot(*_dockStore);
            bool busy = false;
            bool exists = false;
            bool sessionExists = sessionId.empty();
            for (const auto& workspace : candidate.Workspaces()) if (workspace.id == workspaceId) exists = true;
            if (!exists) co_return;
            for (const auto& session : candidate.Sessions(workspaceId))
            {
                if (!sessionId.empty() && session.id != sessionId) continue;
                if (!sessionId.empty() && session.archived) co_return;
                sessionExists = true;
                if (session.state == agent_dock::SessionState::Running || session.state == agent_dock::SessionState::Starting || dockLifecycle.HasPending(session.id)) busy = true;
                for (const auto& [id, owner] : dockContents)
                    if (owner.session == session.id && (owner.tab || owner.transferring) && !owner.closing) busy = true;
            }
            if (!sessionExists) co_return;
            if (busy && (remove || !sessionId.empty()))
            {
                lock.unlock();
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"仍有运行中、启动中或保留的终端窗格；请先通过原生关闭确认结束会话，再管理登记。");
                co_return;
            }
            if (sessionId.empty())
            {
                if (remove) candidate.RemoveWorkspace(workspaceId);
                else candidate.RenameWorkspace(workspaceId, editedName);
            }
            else
            {
                if (remove) candidate.Archive(sessionId);
                else candidate.RenameSession(sessionId, editedName);
            }
            candidate.Save();
            *_dockStore = std::move(candidate);
            dockLifecycle.AcknowledgeCommittedDrafts(*_dockStore);
            lock.unlock();
            if (remove && sessionId.empty() && _dockActiveWorkspace == workspaceId) _dockActiveWorkspace.clear();
            _RefreshDock();
        }
        catch (...)
        {
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"元数据更新失败：目标可能已改变或名称无效；原登记已保留。");
        }
    }

    // 只关闭捕获来源的叶子窗格；每次确认后重查树身份和内容归属。
    // Args: sessionId: 来源会话身份。
    // Returns: 异步完成，取消不关闭窗格。Raises: 异常显示于侧栏。
    safe_void_coroutine TerminalPage::_DockEndSession(std::wstring sessionId)
    {
        const auto lifetime = get_strong();
        try
        {
            for (const auto& binding : _dockTabs)
            {
                uint32_t index{};
                if (binding.first != sessionId || !_tabs.IndexOf(binding.second, index)) continue;
                const auto tab = binding.second;
                const auto impl = _GetTabImpl(tab);
                if (!impl) co_return;
                const auto root = impl->GetRootPane();
                if (!root) co_return;
                std::vector<std::pair<uint32_t, uint64_t>> panes;
                root->WalkTree([&](const auto& pane) {
                    if (const auto control = pane->GetTerminalControl())
                    {
                        const auto paneId = pane->Id();
                        std::lock_guard lock{ dockStateMutex };
                        const auto owner = dockContents.find(control.ContentId());
                        if (paneId && owner != dockContents.end() && owner->second.session == sessionId && !owner->second.transferring)
                            panes.emplace_back(*paneId, control.ContentId());
                    }
                });
                if (panes.empty()) co_return;
                if (_settings.GlobalSettings().ConfirmOnClose() != Microsoft::Terminal::Settings::Model::ConfirmOnClose::Never &&
                    co_await _ShowConfirmCloseDialog(ConfirmCloseDialogKind::MultiplePanes) != Windows::UI::Xaml::Controls::ContentDialogResult::Primary) co_return;
                for (const auto& [paneId, contentId] : panes)
                {
                    // 原生 Pane ID 可复用，必须同时比对 Control 内容身份。
                    const auto currentRoot = impl->GetRootPane();
                    if (!_tabs.IndexOf(tab, index) || !currentRoot) co_return;
                    const auto pane = currentRoot->FindPane(paneId);
                    if (!pane) continue;
                    const auto matches = [&]() {
                        const auto latestRoot = impl->GetRootPane();
                        if (!_tabs.IndexOf(tab, index) || !latestRoot || latestRoot->FindPane(paneId) != pane) return false;
                        const auto control = pane->GetTerminalControl();
                        if (!control || control.ContentId() != contentId) return false;
                        std::lock_guard lock{ dockStateMutex };
                        const auto owner = dockContents.find(contentId);
                        return owner != dockContents.end() && owner->second.session == sessionId &&
                               owner->second.tab == get_abi(tab) && !owner->second.transferring && !owner->second.closing;
                    };
                    if (!matches()) continue;
                    if (pane->ContainsReadOnly())
                    {
                        const auto confirmation = co_await _ShowCloseReadOnlyDialog();
                        if (confirmation != Windows::UI::Xaml::Controls::ContentDialogResult::Primary) co_return;
                        // 确认期间窗格可能被拆分或迁移；只修改仍属于当前来源的同一叶子。
                        if (!matches()) continue;
                        const auto control = pane->GetTerminalControl();
                        if (control.ReadOnly()) control.ToggleReadOnly();
                    }
                    if (matches()) _HandleClosePaneRequested(pane);
                }
                co_return;
            }
        }
        catch (...)
        {
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"结束会话失败；请检查对应终端窗格。");
        }
    }

    // 创建指针和键盘共用的元数据菜单。
    // Args: workspaceId: 项目身份；sessionId: 会话身份，空值表示项目。
    // Returns: 操作菜单。Raises: XAML 创建错误。
    Windows::UI::Xaml::Controls::MenuFlyout TerminalPage::_DockMetadataMenu(std::wstring workspaceId, std::wstring sessionId)
    {
        Windows::UI::Xaml::Controls::MenuFlyout menu;
        bool activeSession=false;
        if(_dockStore)for(const auto& session:_DockSnapshot()->Sessions(workspaceId))if(session.id==sessionId)activeSession=session.state==agent_dock::SessionState::Running||session.state==agent_dock::SessionState::Starting;
        for (const auto& binding : _dockTabs)
        {
            uint32_t index{};
            if (!activeSession || binding.first != sessionId || !_tabs.IndexOf(binding.second, index)) continue;
            Windows::UI::Xaml::Controls::MenuFlyoutItem end;
            end.Text(L"结束此会话…");
            end.Click([weak = get_weak(), sessionId](auto&&, auto&&) {
                if (const auto self = weak.get()) self->_DockEndSession(sessionId);
            });
            menu.Items().Append(end);
            Windows::UI::Xaml::Controls::MenuFlyoutItem native;
            native.Text(L"原生标签菜单（关闭标签及所有窗格）…");
            native.Click([weakTab = make_weak(binding.second)](auto&& sender, auto&&) {
                if (const auto tab = weakTab.get())
                    if (const auto original = tab.TabViewItem().ContextFlyout()) original.ShowAt(sender.template as<Windows::UI::Xaml::FrameworkElement>());
            });
            menu.Items().Append(native);
            return menu;
        }
        if (!sessionId.empty() && _dockStore)
            for (const auto& session : _DockSnapshot()->Sessions(workspaceId))
                if (session.id == sessionId && !session.archived && !session.nativeId.empty() &&
                    session.state != agent_dock::SessionState::Running && session.state != agent_dock::SessionState::Starting)
                {
                    Windows::UI::Xaml::Controls::MenuFlyoutItem resume;
                    resume.Text(L"恢复原生会话");
                    resume.Click([weak = get_weak(), workspaceId, sessionId, clientId = session.clientId](auto&&, auto&&) {
                        if (const auto self = weak.get()) {
                            if (self->_dockActiveWorkspace == workspaceId) self->_DockNewAgentSession(clientId, sessionId);
                        }
                    });
                    menu.Items().Append(resume);
                    break;
                }
        for (const bool remove : { false, true })
        {
            Windows::UI::Xaml::Controls::MenuFlyoutItem action;
            action.Text(remove ? (sessionId.empty() ? L"移除项目登记…" : L"归档历史会话…") : L"重命名…");
            action.Click([weak = get_weak(), workspaceId, sessionId, remove](auto&&, auto&&) {
                if (const auto self = weak.get()) self->_DockEditMetadata(workspaceId, sessionId, remove);
            });
            menu.Items().Append(action);
        }
        return menu;
    }

    // 检测所选工具并原子保存到打开对话框时的项目。
    // Returns: 异步完成；取消无变更，检测或保存失败显示中文原因。
    safe_void_coroutine TerminalPage::_DockAddAgent()
    {
        const auto lifetime = get_strong();
        const auto dispatcher = Dispatcher();
        if (_dockProbeRunning || !_dockStore || _dockActiveWorkspace.empty())
        {
            co_return;
        }
        const auto workspaceId = _dockActiveWorkspace;
        try
        {
            const auto presenter = _dialogPresenter.get();
            if (!presenter) co_return;
            using namespace Windows::UI::Xaml::Controls;
            ComboBox kindBox;
            kindBox.Header(box_value(L"Agent 类型"));
            Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(kindBox, L"DockAgentKind");
            for (const auto name : { L"Codex", L"Claude Code", L"OpenCode", L"dsh" }) kindBox.Items().Append(box_value(name));
            kindBox.SelectedIndex(0);
            TextBox pathBox;
            pathBox.Header(box_value(L"可执行文件绝对路径（可选，留空搜索 PATH）"));
            Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(pathBox, L"DockAgentPath");
            StackPanel content;
            content.Children().Append(kindBox);
            content.Children().Append(pathBox);
            ContentDialog dialog;
            dialog.Title(box_value(L"添加 Agent"));
            dialog.Content(content);
            dialog.PrimaryButtonText(L"检测并添加");
            dialog.CloseButtonText(L"取消");
            if (co_await presenter.ShowDialog(dialog) != ContentDialogResult::Primary) co_return;
            if (_dockProbeRunning) co_return;
            // 显示顺序与磁盘枚举分开；Pi=3 保留，dsh 始终使用持久值 4。
            constexpr agent_dock::AgentKind supportedKinds[]{ agent_dock::AgentKind::Codex, agent_dock::AgentKind::ClaudeCode,
                                                              agent_dock::AgentKind::OpenCode, agent_dock::AgentKind::Dsh };
            const auto selectedKind = kindBox.SelectedIndex();
            if (selectedKind < 0 || selectedKind >= static_cast<int32_t>(ARRAYSIZE(supportedKinds))) co_return;
            const agent_dock::ProbeRequest request{ supportedKinds[selectedKind], std::wstring{ pathBox.Text() }, {} };
            std::wstring pathEnvironment;
            const auto required = GetEnvironmentVariableW(L"PATH", nullptr, 0);
            if (required)
            {
                pathEnvironment.resize(required);
                const auto length = GetEnvironmentVariableW(L"PATH", pathEnvironment.data(), required);
                if (length >= required) throw std::runtime_error("PATH changed");
                pathEnvironment.resize(length);
            }
            _dockProbeRunning = true;
            _RefreshDock();
            co_await winrt::resume_background();
            agent_dock::ProbeResult result;
            try
            {
                result = agent_dock::DockClientProbe{}.Probe(request, pathEnvironment);
            }
            catch (...)
            {
                result.reason = L"客户端检测发生错误";
            }
            try
            {
                co_await winrt::resume_foreground(dispatcher);
            }
            catch (...)
            {
                co_return;
            }
            _dockProbeRunning = false;
            if (!result.available)
            {
                _RefreshDock();
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(hstring{ result.reason });
                co_return;
            }
            std::unique_lock stateLock{ dockStateMutex };
            auto candidate = dockLifecycle.Snapshot(*_dockStore);
            candidate.AddClient({ {}, workspaceId, result.executable, {}, request.kind });
            candidate.Save();
            *_dockStore = std::move(candidate);
            dockLifecycle.AcknowledgeCommittedDrafts(*_dockStore);
            stateLock.unlock();
            _RefreshDock();
        }
        catch (...)
        {
            if (!dispatcher.HasThreadAccess()) co_return;
            _dockProbeRunning = false;
            _RefreshDock();
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"无法完成添加 Agent：请检查原项目是否仍存在、客户端路径及状态文件");
        }
    }
    // 为对话框打开时的项目选择配置并调用原生终端创建流程。
    // Returns: 异步完成；取消无变更，错误在侧栏显示。
    safe_void_coroutine TerminalPage::_DockNewTerminal()
    {
        const auto lifetime = get_strong();
        try
        {
            const auto presenter = _dialogPresenter.get();
            if (!presenter || !_dockStore || _dockActiveWorkspace.empty()) co_return;
            const auto workspaceId = _dockActiveWorkspace;
            std::wstring workspacePath;
            for (const auto& workspace : _DockSnapshot()->Workspaces())
                if (workspace.id == workspaceId) workspacePath = workspace.path;
            if (workspacePath.empty()) co_return;
            using namespace Windows::UI::Xaml::Controls;
            const auto profiles = _settings.ActiveProfiles();
            ComboBox profileBox;
            profileBox.Header(box_value(L"终端配置"));
            Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(profileBox, L"DockTerminalProfile");
            int32_t selected = 0;
            for (uint32_t index = 0; index < profiles.Size(); ++index)
            {
                const auto profile = profiles.GetAt(index);
                profileBox.Items().Append(box_value(profile.Name()));
                if (profile.Guid() == _currentWindowSettings().DefaultProfile()) selected = static_cast<int32_t>(index);
            }
            if (profiles.Size() == 0) co_return;
            profileBox.SelectedIndex(selected);
            ContentDialog dialog;
            dialog.Title(box_value(L"新建终端"));
            dialog.Content(profileBox);
            dialog.PrimaryButtonText(L"打开终端");
            dialog.CloseButtonText(L"取消");
            if (co_await presenter.ShowDialog(dialog) != ContentDialogResult::Primary) co_return;
            if (!_dockStore) co_return;
            bool found = false;
            for (const auto& workspace : _DockSnapshot()->Workspaces())
            {
                if (workspace.id == workspaceId)
                {
                    found = true;
                    workspacePath = workspace.path;
                    break;
                }
            }
            if (!found) throw hresult_error(E_FAIL);
            const auto index = profileBox.SelectedIndex();
            if (index < 0 || static_cast<uint32_t>(index) >= profiles.Size()) co_return;
            const auto selectedProfileId = profiles.GetAt(index).Guid();
            bool profileStillExists = false;
            for (const auto& currentProfile : _settings.ActiveProfiles())
            {
                if (currentProfile.Guid() == selectedProfileId)
                {
                    profileStillExists = true;
                    break;
                }
            }
            if (!profileStillExists)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"所选终端配置已被移除，请重新选择");
                co_return;
            }
            Microsoft::Terminal::Settings::Model::NewTerminalArgs args;
            args.Profile(winrt::to_hstring(selectedProfileId));
            // 将存储使用的 Win32 命名空间路径还原为 shell 可识别的启动目录。
            if (workspacePath.compare(0, 8, LR"(\\?\UNC\)") == 0)
                workspacePath = LR"(\\)" + workspacePath.substr(8);
            else if (workspacePath.compare(0, 4, LR"(\\?\)") == 0)
                workspacePath.erase(0, 4);
            args.StartingDirectory(hstring{ workspacePath });
            winrt::TerminalApp::Tab created{ nullptr };
            const auto openResult = _OpenNewTab(args, &created);
            THROW_IF_FAILED(openResult);
            if (openResult == S_FALSE)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"终端配置不可用，请检查配置后重试");
                co_return;
            }
            if (!created)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"终端请求已交由原生流程处理（提权或其他窗口）");
                co_return;
            }
            try
            {
                std::unique_lock stateLock{ dockStateMutex };
                auto candidate = dockLifecycle.Snapshot(*_dockStore);
                const auto session = candidate.AddSession({ {}, workspaceId, {}, std::wstring{ profiles.GetAt(index).Name() }, {}, agent_dock::SessionState::Running, false });
                candidate.Save();
                *_dockStore = std::move(candidate);
            dockLifecycle.AcknowledgeCommittedDrafts(*_dockStore);
                _dockTabs.emplace_back(session.id, created);
                stateLock.unlock();
                _RefreshDock();
            }
            catch (...)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"终端已打开但会话登记未保存");
            }
        }
        catch (...)
        {
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"无法打开终端，请检查原项目及终端配置");
        }
    }
    // 验证登记工具并在原项目中打开新终端，先保存会话再发布模型。
    // Args: clientId: 当前项目中登记的客户端标识。
    // Returns: 异步完成；检测或保存失败显示中文提示。
    // Raises: 无；异常转换为侧栏状态。
    safe_void_coroutine TerminalPage::_DockNewAgentSession(std::wstring clientId, std::wstring resumeSessionId)
    {
        const auto lifetime = get_strong();
        const auto dispatcher = Dispatcher();
        if (_dockProbeRunning || !_dockStore) co_return;
        const auto workspaceId = _dockActiveWorkspace;
        try
        {
            std::wstring workspacePath,workspaceName;
            for (const auto& workspace : _DockSnapshot()->Workspaces())
                if (workspace.id == workspaceId) {workspacePath = workspace.path;workspaceName=workspace.name;}
            if (workspacePath.empty()) co_return;
            agent_dock::Client client;
            bool found = false;
            for (const auto& entry : _DockSnapshot()->Clients(workspaceId))
                if (entry.id == clientId) { client = entry; found = true; break; }
            if (!found) co_return;
            if (client.kind == agent_dock::AgentKind::Pi)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"Pi 已暂缓支持，已有登记和会话记录保留");
                co_return;
            }
            std::optional<agent_dock::Session> resumedSession;
            std::optional<agent_dock::DockLifecycle::ResumeReservation> resumeReservation;
            bool resumedLive=false;
            auto restoreReservation=wil::scope_exit([&]{
                if(!resumeReservation||resumedLive||!_dockStore)return;
                try{std::unique_lock stateLock{dockStateMutex};auto candidate=dockLifecycle.Snapshot(*_dockStore);
                    if(dockLifecycle.CancelResume(candidate,*resumeReservation)){
                        for(const auto& session:candidate.Sessions(workspaceId))if(session.id==resumeSessionId)dockLifecycle.StagePending(*_dockStore,session);
                        candidate.Save();*_dockStore=std::move(candidate);dockLifecycle.AcknowledgeCommittedDrafts(*_dockStore);
                    }
                }catch(...){LOG_CAUGHT_EXCEPTION();}
                _QueueDockRefresh();
            });
            if (!resumeSessionId.empty())
            {
                for (const auto& session : _DockSnapshot()->Sessions(workspaceId))
                    if (session.id == resumeSessionId && session.clientId == clientId && !session.archived && !session.nativeId.empty() &&
                        session.state != agent_dock::SessionState::Running && session.state != agent_dock::SessionState::Starting) resumedSession = session;
                if (!resumedSession) co_return;
                // 预留包含运行时代次；旧输出解除 Agent 归属，继续保留为普通终端。
                std::unique_lock stateLock{dockStateMutex};
                auto candidate=dockLifecycle.Snapshot(*_dockStore);resumeReservation=dockLifecycle.BeginResume(candidate,*resumedSession);
                if(!resumeReservation)co_return;
                for(const auto id:resumeReservation->retired)
                    {agent_dock::DockManagedContents::Retire(id);if(const auto old=dockAgentLaunches.find(id);old!=dockAgentLaunches.end()){old->second->Stop();dockAgentLaunches.erase(old);}}
                std::erase_if(_dockTabs,[&](const auto& entry){return entry.first==resumeSessionId;});
                for(const auto& session:candidate.Sessions(workspaceId))if(session.id==resumeSessionId)dockLifecycle.StagePending(*_dockStore,session,
                    [reservation=*resumeReservation]{return dockLifecycle.IsResumeCurrent(reservation);});
                try{candidate.Save();*_dockStore=std::move(candidate);dockLifecycle.AcknowledgeCommittedDrafts(*_dockStore);}catch(...){LOG_CAUGHT_EXCEPTION();}
            }
            const agent_dock::ProbeRequest request{ client.kind, client.executable, client.distribution };
            _dockProbeRunning = true;
            _RefreshDock();
            co_await winrt::resume_background();
            agent_dock::ProbeResult result;
            try { result = agent_dock::DockClientProbe{}.Probe(request, {}); }
            catch (...) { result.reason = L"客户端检测发生错误"; }
            co_await winrt::resume_foreground(dispatcher);
            _dockProbeRunning = false;
            _RefreshDock();
            if (!result.available)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(hstring{ result.reason });
                co_return;
            }
            if (!_dockStore) co_return;
            found = false;
            for (const auto& entry : _DockSnapshot()->Clients(workspaceId))
                if (entry.id == clientId && entry.executable == client.executable && entry.distribution == client.distribution && entry.kind == client.kind) found = true;
            bool workspaceFound = false;
            for (const auto& entry : _DockSnapshot()->Workspaces())
                if (entry.id == workspaceId && entry.path == workspacePath) {workspaceFound = true;workspaceName=entry.name;}
            if (!found || !workspaceFound) throw hresult_error(E_FAIL);
            Microsoft::Terminal::Settings::Model::NewTerminalArgs args;
            if (workspacePath.compare(0, 8, LR"(\\?\UNC\)") == 0)
                workspacePath = LR"(\\)" + workspacePath.substr(8);
            else if (workspacePath.compare(0, 4, LR"(\\?\)") == 0) workspacePath.erase(0, 4);
            args.StartingDirectory(hstring{ workspacePath });
            // Agent 只使用本地 ConPTY profile，避免 Azure 等连接忽略本地命令行。
            bool localProfile = false;
            for (const auto& profile : _settings.ActiveProfiles())
            {
                if (!profile.Elevate() && profile.ConnectionType() != Microsoft::Terminal::TerminalConnection::AzureConnection::ConnectionType())
                { args.Profile(winrt::to_hstring(profile.Guid())); localProfile = true; break; }
            }
            if (!localProfile)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"Agent 需要未提权的本地终端配置；请先添加该配置再新建会话");
                co_return;
            }
            args.Elevate(false);
            agent_dock::Workspace boundWorkspace{workspaceId, workspaceName, workspacePath};
            client.executable = result.executable;
            wchar_t module[32768]{};
            const auto moduleLength = GetModuleFileNameW(nullptr, module, ARRAYSIZE(module));
            if (!moduleLength || moduleLength == ARRAYSIZE(module)) throw hresult_error(E_FAIL);
            const auto application = std::filesystem::path{module}.parent_path();
            GUID newSessionId{};
            check_hresult(CoCreateGuid(&newSessionId));
            const std::wstring launchId{winrt::to_hstring(winrt::guid{newSessionId})};
            const std::wstring sessionId = resumedSession ? resumedSession->id : launchId;
            const auto directory = std::filesystem::temp_directory_path() / (L"agent-dock-session-" + launchId);
            co_await winrt::resume_background();
            std::shared_ptr<agent_dock::DockAgentLaunch> runtime;
            std::exception_ptr prepareError;
            try
            {
                PWSTR profile{};
                THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile,0,nullptr,&profile));
                auto cleanup=wil::scope_exit([&]{CoTaskMemFree(profile);});
                const auto checkpoint=std::filesystem::path{profile}/L".agent-dock/history/cursors"/(sessionId+L".json");
                runtime = agent_dock::DockAgentLaunch::Prepare(client, boundWorkspace, application, directory, checkpoint, resumedSession ? std::optional<agent_dock::ResumeRequest>{{resumedSession->nativeId}} : std::nullopt);
            }
            catch (...) { prepareError = std::current_exception(); }
            co_await winrt::resume_foreground(dispatcher);
            if (prepareError) std::rethrow_exception(prepareError);
            bool stillBound = false;
            if (_dockStore)
                for (const auto& entry : _DockSnapshot()->Clients(workspaceId))
                    if (entry.id == clientId && entry.executable == request.explicitPath && entry.kind == client.kind) stillBound = true;
            if (!stillBound) co_return;
            if(resumeReservation){std::unique_lock stateLock{dockStateMutex};if(!dockLifecycle.OwnsResume(dockLifecycle.Snapshot(*_dockStore),*resumeReservation))co_return;}
            runtime->clientVersion=result.version;
            args.Commandline(hstring{runtime->commandline});
            std::wstring sessionDisplayName;
            winrt::TerminalApp::Tab created{ nullptr };
            auto rollbackNewTab=wil::scope_exit([&]{if(resumeReservation&&!resumedLive&&created){try{runtime->Stop();_RemoveTab(created);}catch(...){LOG_CAUGHT_EXCEPTION();}}});
            const auto openResult = _OpenNewTab(args, &created);
            THROW_IF_FAILED(openResult);
            if (openResult == S_FALSE)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"默认终端配置不可用，请先检查终端设置");
                co_return;
            }
            if (!created)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"Agent 请求已交由原生流程处理（提权或其他窗口）");
                co_return;
            }
            const auto impl = _GetTabImpl(created);
            const auto pane = impl ? impl->GetRootPane() : nullptr;
            const auto control = pane ? pane->GetTerminalControl() : Microsoft::Terminal::Control::TermControl{nullptr};
            const auto conpty = control ? control.Connection().try_as<Microsoft::Terminal::TerminalConnection::ConptyConnection>() : nullptr;
            if (!control || !conpty) throw hresult_error(E_FAIL);
            {
                std::unique_lock stateLock{dockStateMutex};
                // 先固定运行时归属，保存失败继续保留草稿和真实终端。
                auto candidate = dockLifecycle.Snapshot(*_dockStore);
                agent_dock::Session session;
                if(resumeReservation){
                    if(!dockLifecycle.OwnsResume(candidate,*resumeReservation))throw hresult_error(E_FAIL);
                    for(const auto& existing:candidate.Sessions(workspaceId))if(existing.id==sessionId)session=existing;
                    session.state=agent_dock::SessionState::Running;
                }else session=candidate.AddSession({sessionId, workspaceId, clientId, std::filesystem::path{client.executable}.filename().wstring(), runtime->nativeSessionId, agent_dock::SessionState::Running, false});
                dockContents[control.ContentId()] = DockContentOwner{session.id, get_abi(created), false, false};
                dockLifecycle.AdvanceContentGeneration(control.ContentId());
                dockAgentLaunches[control.ContentId()] = runtime;
                _dockTabs.emplace_back(session.id, created);
                if(resumeReservation&&!dockLifecycle.CompleteResume(candidate,*resumeReservation))throw hresult_error(E_FAIL);
                dockLifecycle.StagePending(*_dockStore,session,
                    [id=control.ContentId(),expected=std::weak_ptr<agent_dock::DockAgentLaunch>{runtime}]{
                        const auto current=dockAgentLaunches.find(id);const auto admitted=expected.lock();
                        return admitted&&current!=dockAgentLaunches.end()&&current->second==admitted;
                    });sessionDisplayName=session.name;
                resumedLive=true;
                try { candidate.Save(); *_dockStore = std::move(candidate); dockLifecycle.AcknowledgeCommittedDrafts(*_dockStore); }
                catch (...) { LOG_CAUGHT_EXCEPTION(); }
            }
            get_self<TerminalPaneContent>(pane->GetContent().as<TerminalApp::TerminalPaneContent>())->SetManagedRestoreDescriptor(hstring{agent_dock::DockLayoutRestore{workspaceId,clientId,sessionId,workspacePath}.Encode()});
            _DockConfigureAgentCapture(runtime,client,boundWorkspace,sessionId,sessionDisplayName,control);
            _RefreshDock();
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"Agent 已启动；记忆工具仅在真实终端身份绑定成功后可用，完整能力待验证");

        }
        catch (...)
        {
            if (!dispatcher.HasThreadAccess()) co_return;
            _dockProbeRunning = false;
            _RefreshDock();
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"无法新建 Agent 会话，请检查原项目和客户端登记");
        }
    }

    std::shared_ptr<agent_dock::DockLayoutLaunch> TerminalPage::_DockPrepareLayout(const std::shared_ptr<agent_dock::DockStore>& store, const std::wstring& serialized, uint64_t contentId, uint64_t generation)
    {
        const auto descriptor=agent_dock::DockLayoutRestore::Decode(serialized);
        auto result=std::make_shared<agent_dock::DockLayoutLaunch>();
        {
            std::lock_guard lock{dockStateMutex};
            if(!store)throw std::runtime_error{"Agent layout metadata unavailable"};
            const auto& snapshot=*store;
            std::set<std::wstring> active;
            for(const auto& [id,owner]:dockContents)if(agent_dock::DockManagedContents::ActiveConflict(id,owner.closed,contentId,generation)){active.insert(owner.session);for(const auto& [prior,current]:dockLayoutAliases)if(current==owner.session)active.insert(prior);}
            *result=descriptor.Resolve(snapshot,active);
            if(!agent_dock::DockManagedContents::Current(contentId,generation))throw std::runtime_error{"Agent layout preparation cancelled"};
            const auto prior=dockLayoutPreparing.find(descriptor.appSessionId);
            if(prior!=dockLayoutPreparing.end()&&(prior->second.first!=contentId||prior->second.second>=generation))throw std::runtime_error{"Agent layout session already preparing"};
            const auto key=descriptor.appSessionId;dockLayoutPreparing[key]={contentId,generation};
            result->reservation=std::shared_ptr<void>{new std::wstring{key},[contentId,generation](void* value){std::unique_ptr<std::wstring> id{static_cast<std::wstring*>(value)};std::lock_guard releaseLock{dockStateMutex};const auto found=dockLayoutPreparing.find(*id);if(found!=dockLayoutPreparing.end()&&found->second==std::pair{contentId,generation})dockLayoutPreparing.erase(found);}};
            result->sourceSession=result->session;result->contentId=contentId;result->generation=generation;
        }
        if(!std::filesystem::is_directory(result->workspace.path))throw std::runtime_error{"Agent layout workspace directory unavailable"};
        const auto probe=agent_dock::DockClientProbe{}.Probe({result->client.kind,result->client.executable,result->client.distribution},{});
        if(!probe.available)throw std::runtime_error{"Agent layout CLI unavailable"};
        result->client.executable=probe.executable;
        GUID fresh{};check_hresult(CoCreateGuid(&fresh));const std::wstring launchId{winrt::to_hstring(fresh)};
        // 身份尚未产生的旧会话保持历史登记，新启动分配新的应用身份。
        if(result->session.nativeId.empty())result->session.id=agent_dock::DockManagedContents::ReserveSession(contentId,generation,launchId);
        wchar_t module[32768]{};const auto length=GetModuleFileNameW(nullptr,module,ARRAYSIZE(module));
        if(!length||length==ARRAYSIZE(module))throw std::runtime_error{"Agent application directory unavailable"};
        PWSTR profile{};THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile,0,nullptr,&profile));
        auto cleanup=wil::scope_exit([&]{CoTaskMemFree(profile);});
        const auto checkpoint=std::filesystem::path{profile}/L".agent-dock/history/cursors"/(result->session.id+L".json");
        const auto resume=result->session.nativeId.empty()?std::optional<agent_dock::ResumeRequest>{}:std::optional<agent_dock::ResumeRequest>{{result->session.nativeId}};
        result->runtime=agent_dock::DockAgentLaunch::Prepare(result->client,result->workspace,std::filesystem::path{module}.parent_path(),
            std::filesystem::temp_directory_path()/(L"agent-dock-session-"+launchId),checkpoint,resume);
        result->runtime->clientVersion=probe.version;
        result->session.nativeId=result->runtime->nativeSessionId;
        result->descriptor=agent_dock::DockLayoutRestore{result->workspace.id,result->client.id,result->session.id,result->workspace.path}.Encode();
        return result;
    }

    void TerminalPage::_DockSchedulePendingLayout(const Microsoft::Terminal::Settings::Model::NewTerminalArgs& args,
        const Microsoft::Terminal::Control::TermControl& control, const Microsoft::Terminal::Settings::Model::Profile& profile)
    {
        const auto marker=agent_dock::DockManagedContents::Get(control.ContentId());if(!marker||!marker->pending||marker->retired)return;
        if(control.InitialConnectionReady()){_DockRestoreLayoutAsync(args,control,profile);return;}
        auto token=std::make_shared<winrt::event_token>();const auto generation=marker->generation;
        *token=control.InitialConnectionReadyChanged([weak=get_weak(),args,profile,token,generation](const auto& sender,const auto&) {
            sender.InitialConnectionReadyChanged(*token);
            if(const auto self=weak.get();self&&agent_dock::DockManagedContents::Current(sender.ContentId(),generation))self->_DockRestoreLayoutAsync(args,sender,profile);
        });
    }

    void TerminalPage::_DockRestartManaged(const TerminalApp::TerminalPaneContent& content)
    {
        const auto control=content.GetTermControl();const auto id=control.ContentId();
        const auto marker=agent_dock::DockManagedContents::Get(id);if(!marker||marker->retired)return;
        if(!control.InitialConnectionReady())
        {
            const auto expected=control.Connection();const auto generation=marker->generation;
            auto token=std::make_shared<winrt::event_token>();
            *token=control.InitialConnectionReadyChanged([weak=get_weak(),weakContent=make_weak(content),expected,id,generation,token](const auto& sender,const auto&) {
                sender.InitialConnectionReadyChanged(*token);
                if(const auto self=weak.get();self&&agent_dock::DockManagedContents::Current(id,generation)&&sender.Connection()==expected){if(const auto restored=weakContent.get())self->_DockRestartManaged(restored);}
            });
            return;
        }
        try
        {
            const auto descriptor=agent_dock::DockLayoutRestore::Decode(marker->descriptor);
            const auto args=content.GetNewTerminalArgs(BuildStartupKind::Persist).as<Microsoft::Terminal::Settings::Model::NewTerminalArgs>();
            {
                std::lock_guard lock{dockStateMutex};
                for(const auto& [other,owner]:dockContents)if(other!=id&&owner.session==descriptor.appSessionId&&!owner.closed)throw std::runtime_error{"Another pane still owns this Agent session"};
                agent_dock::DockManagedContents::BeginRestart(id,args.SessionId());
                if(const auto runtime=dockAgentLaunches.find(id);runtime!=dockAgentLaunches.end()){runtime->second->Stop();dockAgentLaunches.erase(runtime);}
                if(const auto owner=dockContents.find(id);owner!=dockContents.end()&&owner->second.session==descriptor.appSessionId)owner->second.closed=true;
                if(_dockStore){auto candidate=dockLifecycle.Snapshot(*_dockStore);candidate.SetState(descriptor.appSessionId,agent_dock::SessionState::Exited);
                    for(const auto& session:candidate.Sessions(descriptor.workspaceId))if(session.id==descriptor.appSessionId)dockLifecycle.StagePending(*_dockStore,session);
                    try{candidate.Save();*_dockStore=std::move(candidate);dockLifecycle.AcknowledgeCommittedDrafts(*_dockStore);}catch(...){LOG_CAUGHT_EXCEPTION();}}
            }
            control.HardResetWithoutErase();control.Connection(Microsoft::Terminal::TerminalConnection::EchoConnection{});
            _DockRestoreLayoutAsync(args,control,content.GetProfile());
        }
        catch(...){_DockLifecycleError();}
    }

    safe_void_coroutine TerminalPage::_DockRestoreLayoutAsync(Microsoft::Terminal::Settings::Model::NewTerminalArgs args,
        Microsoft::Terminal::Control::TermControl control, Microsoft::Terminal::Settings::Model::Profile profile)
    {
        const auto weak=get_weak();const auto dispatcher=Dispatcher();
        const auto expected=control.Connection();const auto contentId=control.ContentId();
        const auto initialMarker=agent_dock::DockManagedContents::Get(contentId);if(!initialMarker||initialMarker->retired)co_return;
        const auto generation=initialMarker->generation;
        const auto snapshot=_DockSnapshot();const std::wstring serialized{args.DockRestoreDescriptor()};
        std::shared_ptr<agent_dock::DockLayoutLaunch> launch;std::wstring error;
        co_await winrt::resume_background();
        try{launch=_DockPrepareLayout(snapshot,serialized,contentId,generation);}
        catch(const std::exception& failure){error=L"Agent layout restore failed: "+std::wstring{winrt::to_hstring(failure.what())};}
        catch(...){error=L"Agent 布局恢复失败：登记或启动配置不可用";}
        co_await winrt::resume_foreground(dispatcher);
        const auto self=weak.get();
        const auto marker=agent_dock::DockManagedContents::Get(contentId);
        if(!self||!marker||marker->retired||marker->generation!=generation||marker->descriptor!=serialized||control.ContentId()!=contentId||control.Connection()!=expected)co_return;
        if(launch)
        {
            try
            {
                if(profile.ConnectionType()==Microsoft::Terminal::TerminalConnection::AzureConnection::ConnectionType())throw std::runtime_error{"Agent layout needs local ConPTY"};
                args.Commandline(launch->runtime->commandline);args.Elevate(false);
                auto settings=Microsoft::Terminal::Settings::TerminalSettings::CreateWithNewTerminalArgs(self->_settings,self->_currentWindowSettings(),args);
                auto connection=self->_CreateConnectionFromSettings(profile,*settings.DefaultSettings(),args.SessionId()!=winrt::guid{});
                control.Connection(connection);
                self->_DockBindLayout(launch,control);
                connection.Start();self->_RefreshDock();co_return;
            }
            catch(...)
            {
                launch->runtime->Stop();control.Connection(expected);
                agent_dock::DockManagedContents::Set(contentId,serialized,args.SessionId());
                error=L"Agent 布局恢复失败：内容绑定不可用";
            }
        }
        const hstring text{error};expected.WriteInput({reinterpret_cast<const char16_t*>(text.c_str()),text.size()});
    }

    void TerminalPage::_DockBindLayout(const std::shared_ptr<agent_dock::DockLayoutLaunch>& launch, const Microsoft::Terminal::Control::TermControl& control)
    {
        if(!control.Connection().try_as<Microsoft::Terminal::TerminalConnection::ConptyConnection>())throw std::runtime_error{"Agent layout needs local ConPTY"};
        {
            std::lock_guard lock{dockStateMutex};
            if(!_dockStore)throw std::runtime_error{"Agent layout metadata unavailable"};
            auto candidate=dockLifecycle.Snapshot(*_dockStore);
            bool workspaceFound{},clientFound{},sourceFound{};
            for(const auto& row:candidate.Workspaces())if(row.id==launch->workspace.id&&std::filesystem::equivalent(row.path,launch->workspace.path))workspaceFound=true;
            if(workspaceFound){
                for(const auto& row:candidate.Clients(launch->workspace.id))if(row.id==launch->client.id&&row.kind==launch->client.kind&&row.distribution==launch->client.distribution&&std::filesystem::equivalent(row.executable,launch->client.executable))clientFound=true;
                for(const auto& row:candidate.Sessions(launch->workspace.id))if(row.id==launch->sourceSession.id&&row.clientId==launch->client.id&&row.nativeId==launch->sourceSession.nativeId&&!row.archived)sourceFound=true;
            }
            if(!workspaceFound||!clientFound||!sourceFound)throw std::runtime_error{"Agent layout metadata changed while preparing"};
            bool exists{};for(const auto& row:candidate.Sessions(launch->workspace.id))if(row.id==launch->session.id)exists=true;
            for(auto& [id,owner]:dockContents)if(owner.session==launch->sourceSession.id&&owner.closed){agent_dock::DockManagedContents::Retire(id);owner.session.clear();}
            if(exists){
                for(const auto& [id,owner]:dockContents)if(owner.session==launch->session.id&&agent_dock::DockManagedContents::ActiveConflict(id,owner.closed,launch->contentId,launch->generation))throw std::runtime_error{"Agent layout session already active"};
                for(auto& [id,owner]:dockContents)if(owner.session==launch->session.id){agent_dock::DockManagedContents::Retire(id);owner.session.clear();}
                candidate.SetState(launch->session.id,agent_dock::SessionState::Running);
            }else{auto session=launch->session;session.state=agent_dock::SessionState::Running;candidate.AddSession(session);}
            dockLayoutAliases[launch->sourceSession.id]=launch->session.id;
            dockContents[control.ContentId()]={launch->session.id,nullptr,false,false};
            dockLifecycle.AdvanceContentGeneration(control.ContentId());
            dockAgentLaunches[control.ContentId()]=launch->runtime;
            launch->session.state=agent_dock::SessionState::Running;
            dockLifecycle.StagePending(*_dockStore,launch->session,
                [id=control.ContentId(),expected=std::weak_ptr<agent_dock::DockAgentLaunch>{launch->runtime}]{
                    const auto current=dockAgentLaunches.find(id);const auto admitted=expected.lock();
                    return admitted&&current!=dockAgentLaunches.end()&&current->second==admitted;
                });
            try{candidate.Save();*_dockStore=std::move(candidate);dockLifecycle.AcknowledgeCommittedDrafts(*_dockStore);}catch(...){LOG_CAUGHT_EXCEPTION();}
        }
        agent_dock::DockManagedContents::Set(control.ContentId(),launch->descriptor);
        try{_DockConfigureAgentCapture(launch->runtime,launch->client,launch->workspace,launch->session.id,launch->session.name,control);}
        catch(...)
        {
            launch->runtime->Stop();
            std::lock_guard lock{dockStateMutex};
            dockAgentLaunches.erase(control.ContentId());dockContents.erase(control.ContentId());
            agent_dock::DockManagedContents::Erase(control.ContentId());
            auto candidate=dockLifecycle.Snapshot(*_dockStore);candidate.SetState(launch->session.id,agent_dock::SessionState::Failed);
            dockLifecycle.StagePending(*_dockStore,agent_dock::Session{launch->session.id,launch->workspace.id,launch->client.id,launch->session.name,launch->session.nativeId,agent_dock::SessionState::Failed,false});
            try{candidate.Save();*_dockStore=std::move(candidate);dockLifecycle.AcknowledgeCommittedDrafts(*_dockStore);}catch(...){LOG_CAUGHT_EXCEPTION();}
            throw;
        }
    }

    // 配置运行时采集，原生身份提交独立于来源窗口生命周期。
    // Args: runtime: 当前内容运行时；client/boundWorkspace: 来源绑定；sessionId/sessionDisplayName: 会话身份及名称；control: 实际终端。
    // Returns: 无。Raises: 队列不可用、连接类型错误或采集配置错误。
    void TerminalPage::_DockConfigureAgentCapture(const std::shared_ptr<agent_dock::DockAgentLaunch>& runtime,
        const agent_dock::Client& client, const agent_dock::Workspace& boundWorkspace, const std::wstring& sessionId,
        const std::wstring& sessionDisplayName, const Microsoft::Terminal::Control::TermControl& control)
    {
        const auto dispatcher=Dispatcher();
        // 数据提交使用进程 UI 队列；窗口来源仅负责可选状态通知。
        const auto modelDispatcher = Windows::System::DispatcherQueue::GetForCurrentThread();
        THROW_HR_IF(E_UNEXPECTED, !modelDispatcher);
        const auto store = _dockStore;
        const auto workspaceId=boundWorkspace.id;
        const auto clientId=client.id;
        const auto conpty=control.Connection().as<Microsoft::Terminal::TerminalConnection::ConptyConnection>();
            runtime->ConfigureCapture(client, boundWorkspace, sessionId, std::to_wstring(control.ContentId()), {},
                [store, modelDispatcher, workspaceId, clientId, sessionId, contentId = control.ContentId(),
                 expected = std::weak_ptr<agent_dock::DockAgentLaunch>{runtime}](const std::string& nativeId) {
                    const bool queued = modelDispatcher.TryEnqueue(
                        [store, workspaceId, clientId, sessionId, contentId, expected, nativeId] {
                            const auto runtime = expected.lock();
                            if (!store || !runtime) return;
                            try
                            {
                                std::unique_lock lock{dockStateMutex};
                                dockLifecycle.BindNativeSession(*store, dockAgentLaunches, contentId, runtime,
                                    sessionId, workspaceId, clientId, winrt::to_hstring(nativeId).c_str(),
                                    [](const auto& candidate) { candidate.Save(); });
                            }
                            catch (...) { LOG_CAUGHT_EXCEPTION(); }
                        });
                    // 队列退役代表尚未保存，不能把失败解释为已绑定或回退到来源窗口。
                    LOG_HR_IF(E_ABORT, !queued);
                }, [weak = get_weak(), dispatcher, sessionId](const std::string& status) {
                    dispatcher.RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal, [weak, sessionId, status] {
                        if (const auto self = weak.get())
                        {
                            std::wstring text;
                            if (status == "OpeningAvailable") text = L"开场摘要与索引已提供";
                            else if (status == "OpeningDisabledOrUnavailable") text = L"开场记忆未提供（开关关闭或服务不可用）";
                            else if (status == "SourceOpened") text = L"结构化来源已绑定";
                            else if (status == "HistorySavedQuotedUnknown") text = L"聊天已保存；引用分类未知，不作为用户事实提炼";
                            else if (status == "HistoryDisabledQuotedUnknown") text = L"历史录制已关闭；来源的引用分类未知";
                            else if (status == "NativeBindingMismatch") text = L"采集已拒绝：来源会话或目录不匹配";
                            else if (status == "PriorToAttachment") text = L"未导入接入前的消息";
                            else if (status == "MissingSourceOpening") text = L"等待客户端建立新会话来源";
                            else if (status == "SourceBound") text = L"来源会话已绑定，等待完整消息";
                            else if (status == "ResumeSourceReady") text = L"已恢复会话，从当前记录开始采集；开场记忆不会自动更新";
                            else if (status == "ResumeSourceUnavailable") text = L"已恢复终端，但缺少可验证来源，当前聊天未录制";
                            else if (status == "CapturePending") text = L"采集暂未确认，正在重试原消息；终端可继续使用";
                            else if (status == "CaptureExcluded") text = L"本条消息已排除；聊天录制可能已关闭";
                            else if (status == "CaptureRevoked") text = L"采集权限已失效，旧消息不会重新授权写入";
                            else if (status == "CaptureCapacity") text = L"采集容量已满，当前新消息未录制；终端仍可继续使用";
                            else if (status == "CaptureRejected") text = L"本条采集已拒绝，未确认写入";
                            else if (status == "PendingIntegration") text = L"客户端结构化接线仍待验证，尚未录制聊天";
                            else if (status == "MemoryUnavailable") text = L"记忆采集暂不可用，聊天历史独立处理";
                            else if (status == "MemoryUnknownReceipt") text = L"记忆接收结果未知，正在核对原来源；聊天历史独立处理";
                            else if (status == "MemoryNotDelivered") text = L"记忆输入未投递，旧输入不会重新授权；聊天历史独立处理";
                            else if (status == "HistoryNotDelivered") text = L"聊天输入未投递，旧输入不会重新授权；记忆独立处理";
                            else if (status == "MemoryAdmissionResolved") text = L"记忆来源资格已核对；整理结果请查看记忆页";
                            else if (status == "HistoryRegisterFailed" || status == "HistoryWriteFailed" || status == "HistoryUnavailable") text = L"历史服务写入失败，可继续使用终端";
                            else if (status == "TranscriptUnavailable") text = L"结构化来源文件暂不可读取，开场记忆独立提供";
                            else if (status == "CursorCapacity") text = L"来源跟踪容量已满，采集已停止";
                            else text = L"客户端事件格式尚未支持，未采集该消息";
                            get_self<implementation::DockSidebar>(self->DockNavigation())->StatusText().Text(L"会话 " + sessionId.substr(0, 8) + L"：" + text);
                        }
                    });
                }, {}, sessionDisplayName);
            runtime->Bind([conpty] { return conpty.RootProcessHandle(); }, winrt::to_string(workspaceId));
    }

    // 刷新登记快照，使用递归保护避免程序选择再次触发刷新。
    void TerminalPage::_RefreshDock()
    {
        _DockRebindTabs();
        std::shared_ptr<agent_dock::DockStore> snapshot;
        {
            std::lock_guard lock{ dockStateMutex };
            if (_dockStore)
            {
                if (dockLifecycle.HasPending())
                {
                    try { dockLifecycle.Commit(*_dockStore, [](const auto& candidate) { candidate.Save(); }); }
                    catch (...) { LOG_CAUGHT_EXCEPTION(); }
                }
                snapshot = std::make_shared<agent_dock::DockStore>(dockLifecycle.Snapshot(*_dockStore));
            }
        }
        if (!snapshot || _dockRefreshing)
        {
            return;
        }
        _dockRefreshing = true;
        const auto cleanup = wil::scope_exit([&] { _dockRefreshing = false; });
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        const auto list = sidebar->WorkspaceList();
        _DockClearTitleSubscriptions();
        list.Items().Clear();
        sidebar->AgentTree().RootNodes().Clear();
        _dockSessionNodes.clear();
        _dockNativeNodes.clear();
        const auto workspaces = snapshot->Workspaces();
        if (_dockActiveWorkspace.empty() && !workspaces.empty())
        {
            _dockActiveWorkspace = workspaces.front().id;
        }
        bool activeFound = false;
        sidebar->StatusText().Text(L"请选择或添加项目");
        for (const auto& workspace : workspaces)
        {
            Windows::UI::Xaml::Controls::ListViewItem item;
            item.Content(box_value(hstring{ workspace.name }));
            item.Tag(box_value(hstring{ workspace.id }));
            const auto menu = _DockMetadataMenu(workspace.id, {});
            item.ContextFlyout(menu);
            item.ContextRequested([menu](auto&& sender, auto&& args) {
                menu.ShowAt(sender.template as<Windows::UI::Xaml::FrameworkElement>());
                args.Handled(true);
            });
            list.Items().Append(item);
            if (workspace.id == _dockActiveWorkspace)
            {
                activeFound = true;
                list.SelectedItem(item);
                sidebar->StatusText().Text(workspace.path);
            }
        }
        sidebar->AddAgentButton().IsEnabled(activeFound && !_dockProbeRunning);
        sidebar->NewTerminalButton().IsEnabled(activeFound);
        if (activeFound)
        {
            auto orderedSessions = snapshot->Sessions(_dockActiveWorkspace);
            // 仅交换活会话占用的槽位，历史位置与持久身份保持稳定。
            std::vector<size_t> liveSlots;
            std::vector<std::pair<uint32_t, size_t>> liveOrder;
            for (size_t i = 0; i < orderedSessions.size(); ++i)
            {
                for (const auto& binding : _dockTabs)
                {
                    uint32_t index{};
                    if (binding.first == orderedSessions[i].id && _tabs.IndexOf(binding.second, index))
                    {
                        liveSlots.push_back(i);
                        liveOrder.emplace_back(index, i);
                        break;
                    }
                }
            }
            std::sort(liveOrder.begin(), liveOrder.end());
            const auto originalSessions = orderedSessions;
            for (size_t i = 0; i < liveSlots.size(); ++i) orderedSessions[liveSlots[i]] = originalSessions[liveOrder[i].second];
            const auto sessionState = [&](const agent_dock::Session& session) -> hstring {
                std::wstring state;
                switch (session.state)
                {
                case agent_dock::SessionState::Starting: state = L"启动中"; break;
                case agent_dock::SessionState::Running: state = L"运行中"; break;
                case agent_dock::SessionState::Exited: state = L"已退出"; break;
                case agent_dock::SessionState::Failed: state = L"启动失败"; break;
                }
                std::lock_guard lock{ dockStateMutex };
                if (dockLifecycle.HasPending(session.id)) state += L" · 登记未保存";
                return hstring{state};
            };
            Microsoft::UI::Xaml::Controls::TreeViewNode terminals;
            terminals.Content(box_value(L"终端"));
            terminals.IsExpanded(true);
            for (const auto& session : orderedSessions)
            {
                if (session.archived || !session.clientId.empty()) continue;
                Microsoft::UI::Xaml::Controls::TreeViewNode node;
                winrt::TerminalApp::Tab live{nullptr};
                for (const auto& binding : _dockTabs) if (binding.first == session.id) live = binding.second;
                node.Content(_DockTabLabel(hstring{live ? session.name : session.name + L" · " + std::wstring{sessionState(session)}}, live, sessionState(session)));
                    if (!live)
                    {
                        const auto label = node.Content().as<Windows::UI::Xaml::FrameworkElement>();
                        const auto menu = _DockMetadataMenu(_dockActiveWorkspace, session.id);
                        label.ContextFlyout(menu);
                        label.ContextRequested([menu](auto&& sender, auto&& args) {
                            menu.ShowAt(sender.template as<Windows::UI::Xaml::FrameworkElement>());
                            args.Handled(true);
                        });
                    }
                terminals.Children().Append(node);
                _dockSessionNodes.emplace_back(node, session.id);
            }
            if (terminals.Children().Size()) sidebar->AgentTree().RootNodes().Append(terminals);
            for (const auto& client : snapshot->Clients(_dockActiveWorkspace))
            {
                const wchar_t* name = L"Agent";
                switch (client.kind)
                {
                case agent_dock::AgentKind::Codex: name = L"Codex"; break;
                case agent_dock::AgentKind::ClaudeCode: name = L"Claude Code"; break;
                case agent_dock::AgentKind::OpenCode: name = L"OpenCode"; break;
                case agent_dock::AgentKind::Pi: name = L"Pi（暂缓支持）"; break;
                case agent_dock::AgentKind::Dsh: name = L"dsh"; break;
                }
                Microsoft::UI::Xaml::Controls::TreeViewNode node;
                Windows::UI::Xaml::Controls::StackPanel header;
                header.Orientation(Windows::UI::Xaml::Controls::Orientation::Horizontal);
                Windows::UI::Xaml::Controls::TextBlock label;
                label.Text(name);
                header.Children().Append(label);
                Windows::UI::Xaml::Controls::Button add;
                add.Content(box_value(L"＋"));
                add.IsEnabled(!_dockProbeRunning && client.kind != agent_dock::AgentKind::Pi);
                Windows::UI::Xaml::Automation::AutomationProperties::SetName(add, hstring{ std::wstring{ name } + L"新建会话" });
                Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(add, L"DockNewAgentSession");
                add.Click([weak = get_weak(), clientId = client.id](auto&&, auto&&) {
                    if (const auto self = weak.get()) self->_DockNewAgentSession(clientId);
                });
                header.Children().Append(add);
                node.Content(header);
                node.IsExpanded(true);
                for (const auto& session : orderedSessions)
                {
                    if (session.archived || session.clientId != client.id) continue;
                    Microsoft::UI::Xaml::Controls::TreeViewNode child;
                    winrt::TerminalApp::Tab live{nullptr};
                    for (const auto& binding : _dockTabs) if (binding.first == session.id) live = binding.second;
                    child.Content(_DockTabLabel(hstring{live ? session.name : session.name + L" · " + std::wstring{sessionState(session)}}, live, sessionState(session)));
                    if (!live)
                    {
                        const auto label = child.Content().as<Windows::UI::Xaml::FrameworkElement>();
                        const auto menu = _DockMetadataMenu(_dockActiveWorkspace, session.id);
                        label.ContextFlyout(menu);
                        label.ContextRequested([menu](auto&& sender, auto&& args) {
                            menu.ShowAt(sender.template as<Windows::UI::Xaml::FrameworkElement>());
                            args.Handled(true);
                        });
                    }
                    node.Children().Append(child);
                    _dockSessionNodes.emplace_back(child, session.id);
                }
                sidebar->AgentTree().RootNodes().Append(node);
            }
        }
        Microsoft::UI::Xaml::Controls::TreeViewNode others;
        others.Content(box_value(L"其他终端"));
        others.IsExpanded(true);
        for (const auto& tab : _tabs)
        {
            if (std::any_of(_dockTabs.begin(), _dockTabs.end(), [&](const auto& entry) { return entry.second == tab; })) continue;
            Microsoft::UI::Xaml::Controls::TreeViewNode node;
            node.Content(_DockTabLabel(tab.Title(), tab));
            others.Children().Append(node);
            _dockNativeNodes.emplace_back(node, tab);
        }
        if (others.Children().Size()) sidebar->AgentTree().RootNodes().Append(others);
        // 首次加载登记时原生 TabView 尚未初始化，不能调用其 noexcept 读取器。
        if (_tabView)
        {
            _DockSyncSelectedTab(_GetFocusedTab(), false);
        }
    }

    // 将当前原生标签投影为树选择，不调用 FocusTab 或改变终端焦点。
    // Args: tab: 当前标签（可空）；followWorkspace: 原生选择事件；forceWorkspace: 显式揭示所在项目。
    // Returns: 无。
    // Raises: 不抛出；视图错误仅记录日志。
    bool TerminalPage::_DockRevealNavigationHeader(const winrt::TerminalApp::Tab& tab) noexcept
    {
        try
        {
            _DockSyncSelectedTab(tab, true, true);
            const auto tree = get_self<implementation::DockSidebar>(DockNavigation())->AgentTree();
            const auto node = tree.SelectedNode();
            if (!node) return false;
            for (auto parent = node.Parent(); parent; parent = parent.Parent()) parent.IsExpanded(true);
            if (const auto header = node.Content().try_as<winrt::TerminalApp::TabHeaderControl>())
            {
                if (const auto impl = _GetTabImpl(tab)) impl->NavigationHeader(header);
                header.StartBringIntoView();
                Dispatcher().RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal, [weak = make_weak(header)] {
                    if (const auto visible = weak.get()) visible.StartBringIntoView();
                });
                return true;
            }
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
        return false;
    }

    void TerminalPage::_DockSyncSelectedTab(const winrt::TerminalApp::Tab& tab, bool followWorkspace, bool forceWorkspace) noexcept
    {
        try
        {
            if (!_dockStore) return;

            std::wstring sessionId;
            for (const auto& binding : _dockTabs)
            {
                if (binding.second == tab)
                {
                    sessionId = binding.first;
                    break;
                }
            }
            if (const auto impl = _GetTabImpl(tab))
            {
                if (const auto pane = impl->GetActivePane())
                {
                    if (const auto control = pane->GetTerminalControl())
                    {
                        std::lock_guard lock{ dockStateMutex };
                        if (const auto found = dockContents.find(control.ContentId()); found != dockContents.end()) sessionId = found->second.session;
                    }
                }
            }
            const auto selectionChanged = _dockLastSelectedTab.get() != tab || _dockLastSelectedSession != sessionId;
            if (followWorkspace)
            {
                _dockLastSelectedTab = tab ? make_weak(tab) : winrt::weak_ref<winrt::TerminalApp::Tab>{};
                _dockLastSelectedSession = sessionId;
            }
            if (followWorkspace && (selectionChanged || forceWorkspace) && !sessionId.empty())
            {
                for (const auto& workspace : _DockSnapshot()->Workspaces())
                {
                    for (const auto& session : _DockSnapshot()->Sessions(workspace.id))
                    {
                        if (session.id == sessionId && _dockActiveWorkspace != workspace.id)
                        {
                            _dockActiveWorkspace = workspace.id;
                            _RefreshDock();
                            return;
                        }
                    }
                }
            }

            Microsoft::UI::Xaml::Controls::TreeViewNode selected{ nullptr };
            if (tab)
            {
                for (const auto& entry : _dockSessionNodes)
                    if (entry.second == sessionId) selected = entry.first;
                for (const auto& entry : _dockNativeNodes)
                    if (entry.second == tab) selected = entry.first;
            }
            get_self<implementation::DockSidebar>(DockNavigation())->AgentTree().SelectedNode(selected);
            if (selected)
                if (const auto header = selected.Content().try_as<winrt::TerminalApp::TabHeaderControl>())
                    if (const auto impl = _GetTabImpl(tab)) impl->NavigationHeader(header);
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }

    // 排队刷新失败仅记录日志，不能从关闭清理器抛出异常。
    // Raises: 不抛出；调度和视图错误不阻断原生标签操作。
    void TerminalPage::_QueueDockRefresh() noexcept
    {
        try
        {
            Dispatcher().RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal, [weak = get_weak()] {
                try { if (const auto self = weak.get()) self->_RefreshDock(); }
                catch (...) { LOG_CAUGHT_EXCEPTION(); }
            });
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }

    // 为原生传输协议补充只在本进程登记的随机凭证。
    // Args: data: 拖动数据；tab: 本窗口标签。Returns: 无。Raises: WinRT 错误。
    void TerminalPage::_DockBeginDrag(const Windows::ApplicationModel::DataTransfer::DataPackage& data, const winrt::TerminalApp::Tab& tab)
    {
        GUID token{};
        check_hresult(CoCreateGuid(&token));
        const auto id = _WindowProperties.WindowId();
        {
            std::lock_guard lock{ dockDragMutex };
            dockDragTickets.insert_or_assign(id, DockDragTicket{ winrt::guid{ token } });
        }
        _stashed.draggedTab = _GetTabImpl(tab);
        data.Properties().Insert(L"windowId", box_value(id));
        data.Properties().Insert(L"pid", box_value<uint32_t>(GetCurrentProcessId()));
        data.Properties().Insert(L"agentDockDrag", box_value(winrt::guid{ token }));
        data.RequestedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Move);
    }

    // 验证活跃随机凭证，拒绝外进程、伪造类型和已消费的数据包。
    // Args: data: 数据视图；request: 消费凭证。Returns: 来源窗口或空。Raises: 不抛出。
    std::optional<uint64_t> TerminalPage::_DockValidateDrag(const Windows::ApplicationModel::DataTransfer::DataPackageView& data, bool request) noexcept
    {
        try
        {
            if (!_tabDragDropEnabled()) return std::nullopt;
            const auto props = data.Properties();
            if (unbox_value<uint32_t>(props.Lookup(L"pid")) != GetCurrentProcessId()) return std::nullopt;
            const auto source = unbox_value<uint64_t>(props.Lookup(L"windowId"));
            const auto token = unbox_value<winrt::guid>(props.Lookup(L"agentDockDrag"));
            std::lock_guard lock{ dockDragMutex };
            const auto found = dockDragTickets.find(source);
            if (found == dockDragTickets.end() || found->second.token != token || found->second.requested) return std::nullopt;
            if (request) found->second.requested = true;
            return source;
        }
        catch (...) { return std::nullopt; }
    }

    // 完成侧栏拖动；异步接收请求由原生发送流程释放暂存标签。
    // Args: 无。Returns: 无。Raises: 不抛出。
    void TerminalPage::_DockCompleteDrag() noexcept
    {
        try
        {
            bool requested = false;
            {
                std::lock_guard lock{ dockDragMutex };
                const auto found = dockDragTickets.find(_WindowProperties.WindowId());
                if (found != dockDragTickets.end())
                {
                    requested = found->second.requested;
                    dockDragTickets.erase(found);
                }
            }
            if (!requested) _stashed.draggedTab = nullptr;
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }

    // 自定义放置同时更新两个标签集合，不再留下原生完成事件的待处理重排。
    // Args: from: 当前序号；to: 目标序号。Returns: 无。Raises: WinRT 错误。
    void TerminalPage::_DockMoveTab(uint32_t from, int32_t to)
    {
        const auto wasRearranging = _rearranging;
        const auto wasMoving = _dockMovingTab;
        const auto tab = _tabs.GetAt(from);
        {
            _rearranging = true;
            _dockMovingTab = true;
            const auto cleanup = wil::scope_exit([&] {
                _rearranging = wasRearranging;
                _dockMovingTab = wasMoving;
                _rearrangeFrom = std::nullopt;
                _rearrangeTo = std::nullopt;
            });
            _TryMoveTab(from, to);
            // 原地放置也必须同步选中项；原生移动帮助方法在序号不变时不设置选择。
            _tabView.SelectedItem(tab.TabViewItem());
        }
        // 集合修改期间抑制选择回调，两个集合一致后再更新内容与焦点。
        _UpdatedSelectedTab(tab);
    }

    // 接收侧栏放置，仅改变原生标签序号或调用原生跨窗口内容迁移。
    // Args: target: 放置元素；tab: 目标标签或末尾。Returns: 无。Raises: WinRT 错误。
    void TerminalPage::_DockDropTarget(const Windows::UI::Xaml::FrameworkElement& target, const winrt::TerminalApp::Tab& tab)
    {
        target.AllowDrop(true);
        target.DragOver([weak = get_weak()](auto&&, const Windows::UI::Xaml::DragEventArgs& args) {
            if (const auto self = weak.get())
            {
                if (self->_DockValidateDrag(args.DataView(), false))
                {
                    args.AcceptedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Move);
                    args.Handled(true);
                }
            }
        });
        target.Drop([weak = get_weak(), weakTab = tab ? make_weak(tab) : winrt::weak_ref<winrt::TerminalApp::Tab>{}, hasTab = !!tab](auto&&, const Windows::UI::Xaml::DragEventArgs& args) {
            try
            {
                const auto self = weak.get();
                if (!self) return;
                uint32_t index = self->_tabs.Size();
                if (hasTab)
                {
                    const auto live = weakTab.get();
                    if (!live || !self->_tabs.IndexOf(live, index)) return;
                }
                const auto source = self->_DockValidateDrag(args.DataView(), false);
                if (!source) return;
                if (*source == self->_WindowProperties.WindowId())
                {
                    uint32_t from{};
                    if (!self->_stashed.draggedTab || !self->_tabs.IndexOf(*self->_stashed.draggedTab, from)) return;
                    if (!self->_DockValidateDrag(args.DataView(), true)) return;
                    self->_DockMoveTab(from, gsl::narrow_cast<int32_t>(index));
                    self->_stashed.draggedTab = nullptr;
                    self->_QueueDockRefresh();
                }
                else
                {
                    if (!self->_DockValidateDrag(args.DataView(), true)) return;
                    const auto request = winrt::make_self<RequestReceiveContentArgs>(*source, self->_WindowProperties.WindowId(), index);
                    self->RequestReceiveContent.raise(*self, *request);
                }
                args.AcceptedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Move);
                args.Handled(true);
            }
            catch (...) { LOG_CAUGHT_EXCEPTION(); }
        });
    }

    // 标签仅持有原生 Tab 的弱引用，菜单继续调用既有关闭、复制和移动动作。
    // Args: title: 显示名称；tab: 活标签或历史记录的空引用；state: 来源会话状态。
    // Returns: 带可访问名称的菜单锚点。
    // Raises: Windows Runtime 或资源分配错误。
    Windows::UI::Xaml::FrameworkElement TerminalPage::_DockTabLabel(const hstring& title, const winrt::TerminalApp::Tab& tab, const hstring& state)
    {
        Windows::UI::Xaml::FrameworkElement label{ nullptr };
        winrt::TerminalApp::TabHeaderControl header{ nullptr };
        if (tab)
        {
            header = winrt::TerminalApp::TabHeaderControl{};
            header.NavigationMode(true);
            header.Title(tab.Title());
            header.NavigationState(state);
            header.Width(210);
            header.RenamerMaxWidth(125);
            if (tab.TabViewItem().IconSource())
                header.NavigationIcon(Microsoft::Terminal::UI::IconPathConverter::IconWUX(tab.Icon()));
            header.TabStatus(tab.TabStatus());
            if (const auto impl = _GetTabImpl(tab))
            {
                impl->NavigationHeader(header);
                impl->RevealNavigationHeader = [weak = get_weak(), weakTab = make_weak(tab)] {
                    if (const auto self = weak.get())
                        if (const auto live = weakTab.get()) return self->_DockRevealNavigationHeader(live);
                    return false;
                };
            }
            label = header;
        }
        else
        {
            Windows::UI::Xaml::Controls::TextBlock text;
            text.Text(title);
            label = text;
        }
        const auto displayTitle = tab ? tab.Title() : title;
        Windows::UI::Xaml::Automation::AutomationProperties::SetName(label, displayTitle);
        if (tab)
        {
            label.CanDrag(true);
            _DockDropTarget(label, tab);
            label.DragStarting([weak = get_weak(), weakTab = make_weak(tab)](auto&&, const Windows::UI::Xaml::DragStartingEventArgs& args) {
                try
                {
                    if (const auto self = weak.get())
                    {
                        if (const auto live = weakTab.get())
                        {
                            uint32_t index{};
                            if (self->_tabDragDropEnabled() && self->_tabs.IndexOf(live, index))
                            {
                                self->_DockBeginDrag(args.Data(), live);
                                return;
                            }
                        }
                    }
                }
                catch (...) { LOG_CAUGHT_EXCEPTION(); }
                args.Cancel(true);
            });
            label.DropCompleted([weak = get_weak()](auto&&, auto&&) {
                if (const auto self = weak.get()) self->_DockCompleteDrag();
            });
            const auto token = tab.PropertyChanged([weakLabel = make_weak(label), weakTab = make_weak(tab)](auto&&, const Windows::UI::Xaml::Data::PropertyChangedEventArgs& args) {
                try
                {
                    if (!args.PropertyName().empty() && args.PropertyName() != L"Title" && args.PropertyName() != L"Icon") return;
                    if (const auto target = weakLabel.get())
                    {
                        if (const auto live = weakTab.get())
                        {
                            const auto currentTitle = live.Title();
                            const auto nativeHeader = target.as<winrt::TerminalApp::TabHeaderControl>();
                            nativeHeader.Title(currentTitle);
                            if (const auto impl = _GetTabImpl(live))
                                nativeHeader.NavigationIcon(impl->NavigationIcon());
                            else
                                nativeHeader.NavigationIcon(live.TabViewItem().IconSource() ? Microsoft::Terminal::UI::IconPathConverter::IconWUX(live.Icon()) : nullptr);
                            Windows::UI::Xaml::Automation::AutomationProperties::SetName(target, currentTitle);
                        }
                    }
                }
                catch (...) { LOG_CAUGHT_EXCEPTION(); }
            });
            try { _dockTitleTokens.emplace_back(make_weak(tab), token); }
            catch (...) { tab.PropertyChanged(token); throw; }
            label.ContextRequested([weak = get_weak(), weakTab = make_weak(tab)](auto&& sender, auto&& args) {
                if (const auto self = weak.get())
                {
                    if (const auto live = weakTab.get())
                    {
                        uint32_t index{};
                        if (self->_tabs.IndexOf(live, index))
                        {
                            const auto anchor = sender.template as<Windows::UI::Xaml::FrameworkElement>();
                            for (const auto& entry : self->_dockSessionNodes)
                                if (entry.first.Content() == anchor) { self->_DockSessionInvoked(entry.first); break; }
                            for (const auto& entry : self->_dockNativeNodes)
                                if (entry.first.Content() == anchor) { self->_DockSessionInvoked(entry.first); break; }
                            if (const auto impl = self->_GetTabImpl(live))
                                impl->NavigationHeader(anchor.as<winrt::TerminalApp::TabHeaderControl>());
                            for (const auto& entry : self->_dockSessionNodes)
                                if (entry.first.Content() == anchor)
                                {
                                    self->_DockMetadataMenu(self->_dockActiveWorkspace, entry.second).ShowAt(anchor);
                                    args.Handled(true);
                                    return;
                                }
                            if (const auto menu = live.TabViewItem().ContextFlyout())
                            {
                                menu.ShowAt(sender.template as<Windows::UI::Xaml::FrameworkElement>());
                                args.Handled(true);
                            }
                        }
                    }
                }
            });
        }
        return label;
    }

    // 撤销全部或指定标签的标题订阅，各项失败独立记录。
    // Args: tab: 待移除标签；空值表示全部订阅。
    // Returns: 无。
    // Raises: 不抛出；失效对象及 COM 错误仅记录日志。
    void TerminalPage::_DockClearTitleSubscriptions(const winrt::TerminalApp::Tab& tab) noexcept
    {
        std::erase_if(_dockTitleTokens, [&](const auto& entry) {
            try
            {
                const auto live = entry.first.get();
                if (tab && live && get_abi(live) != get_abi(tab)) return false;
                if (live) live.PropertyChanged(entry.second);
            }
            catch (...) { LOG_CAUGHT_EXCEPTION(); }
            return true;
        });
    }
    // 获取一致的登记快照，调用方可在不持锁时显示界面。
    // Args: 无。Returns: 登记快照；未初始化时为空。Raises: 内存分配错误。
    std::shared_ptr<agent_dock::DockStore> TerminalPage::_DockSnapshot() const
    {
        std::lock_guard lock{ dockStateMutex };
        return _dockStore ? std::make_shared<agent_dock::DockStore>(dockLifecycle.Snapshot(*_dockStore)) : nullptr;
    }

    // 将实际内容身份投影回窗口标签，迁移不创建新进程。
    // Args: 无。Returns: 无。Raises: 不抛出。
    void TerminalPage::_DockRebindTabs() noexcept
    {
        try
        {
            std::lock_guard lock{ dockStateMutex };
            for (const auto& tab : _tabs)
            {
                const auto impl = _GetTabImpl(tab);
                if (!impl || !impl->GetRootPane()) continue;
                std::wstring session;
                const bool retiredTab=std::any_of(dockContents.begin(),dockContents.end(),[&](const auto& entry){return entry.second.tab==get_abi(tab)&&entry.second.session.empty();});
                if(!retiredTab)for (const auto& binding : _dockTabs)
                    if (binding.second == tab) { session = binding.first; break; }
                std::set<std::wstring> owners;
                impl->GetRootPane()->WalkTree([&](const auto& pane) {
                    if (const auto control = pane->GetTerminalControl())
                    {
                        const auto id = control.ContentId();
                        auto found = dockContents.find(id);
                        if (found != dockContents.end())
                        {
                            if (found->second.transferring && found->second.tab == get_abi(tab)) return;
                            found->second.tab = get_abi(tab);
                            if(found->second.session.empty())return;
                            found->second.transferring = false;
                            if (!found->second.closing) found->second.closed = pane->IsConnectionClosed();
                            owners.insert(found->second.session);
                            if (session.empty()) session = found->second.session;
                        }
                        else if (!session.empty() && !agent_dock::DockManagedContents::Get(id))
                        {
                            dockContents.emplace(id, DockContentOwner{ session, get_abi(tab), false, pane->IsConnectionClosed() });
                            owners.insert(session);
                        }
                    }
                });
                std::erase_if(_dockTabs, [&](const auto& entry) { return entry.second == tab && !owners.contains(entry.first); });
                for (const auto& owner : owners)
                    if (std::none_of(_dockTabs.begin(), _dockTabs.end(), [&](const auto& entry) { return entry.second == tab && entry.first == owner; }))
                        _dockTabs.emplace_back(owner, tab);
            }
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }

    // 在原生拆离前记录内容归属；部分迁移生成独立普通终端记录。
    // Args: tab: 来源标签；pane: 迁移树。Returns: 无。Raises: 不抛出。
    void TerminalPage::_DockPrepareTransfer(const winrt::TerminalApp::Tab& tab, const std::shared_ptr<Pane>& pane) noexcept
    {
        try
        {
            std::lock_guard lock{ dockStateMutex };
            _DockRebindTabs();
            if (!pane || !_dockStore) return;
            std::wstring session;
            for (const auto& binding : _dockTabs)
                if (binding.second == tab) { session = binding.first; break; }
            if (session.empty()) return;
            std::set<uint64_t> moving;
            pane->WalkTree([&](const auto& node) {
                if (const auto control = node->GetTerminalControl()) moving.insert(control.ContentId());
            });
            std::set<uint64_t> actual;
            if (const auto impl = _GetTabImpl(tab); impl && impl->GetRootPane())
                impl->GetRootPane()->WalkTree([&](const auto& node) {
                    if (const auto control = node->GetTerminalControl()) actual.insert(control.ContentId());
                });
            std::map<std::wstring, std::wstring> splitSessions;
            for (const auto id : moving)
            {
                const auto found = dockContents.find(id);
                if (found == dockContents.end()) continue;
                const auto originalId = found->second.session;
                const bool partial = dockLifecycle.HasRetainedContent(originalId, actual, moving);
                if (!partial || splitSessions.contains(originalId)) continue;
                const auto snapshot = dockLifecycle.Snapshot(*_dockStore);
                for (const auto& workspace : snapshot.Workspaces())
                    for (const auto& original : snapshot.Sessions(workspace.id))
                        if (original.id == originalId)
                        {
                            GUID guid{};
                            check_hresult(CoCreateGuid(&guid));
                            const std::wstring newId{ winrt::to_hstring(winrt::guid{ guid }) };
                            dockLifecycle.pending.emplace(newId, agent_dock::Session{ newId, workspace.id, {}, L"移出终端（来源：" + original.name + L"）", {}, agent_dock::SessionState::Running, false });
                            splitSessions.emplace(originalId, newId);
                        }
            }
            for (const auto id : moving)
            {
                if (auto found = dockContents.find(id); found != dockContents.end())
                {
                    if (const auto split = splitSessions.find(found->second.session); split != splitSessions.end()) found->second.session = split->second;
                    found->second.transferring = true;
                }
            }
            if (dockLifecycle.HasPending())
                dockLifecycle.Commit(*_dockStore, [](const auto& candidate) { candidate.Save(); });

        }
        catch (...) { _DockLifecycleError(); }
    }

    // 确认关闭后、销毁内容前记录精确关闭树，保存失败不阻断原生关闭。
    // Args: pane: 即将关闭的面板树。Returns: 无。Raises: 不抛出。
    void TerminalPage::_DockClosePane(const std::shared_ptr<Pane>& pane) noexcept
    {
        try
        {
            std::lock_guard lock{ dockStateMutex };
            if (!_dockStore || !pane) return;
            _DockRebindTabs();
            std::set<uint64_t> ids;
            pane->WalkTree([&](const auto& node) {
                if (const auto control = node->GetTerminalControl()) ids.insert(control.ContentId());
            });
            for (const auto id : ids)
                if (const auto owner = dockContents.find(id); owner != dockContents.end() && !owner->second.transferring)
                    if (const auto agent = dockAgentLaunches.find(id); agent != dockAgentLaunches.end()) { agent->second->Stop(); dockAgentLaunches.erase(agent); }
            for(const auto id:ids)if(const auto owner=dockContents.find(id);owner==dockContents.end()||!owner->second.transferring)agent_dock::DockManagedContents::Erase(id);
            dockLifecycle.CloseContents(ids);
            dockLifecycle.Commit(*_dockStore, [](const auto& candidate) { candidate.Save(); });
            _QueueDockRefresh();
        }
        catch (...) { _DockLifecycleError(); }
    }

    // 显示状态写入失败且不阻断原生操作。
    // Args: 无。Returns: 无。Raises: 不抛出。
    void TerminalPage::_DockLifecycleError() noexcept
    {
        try { get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"会话状态未保存；原生关闭或转移继续执行"); }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }

    // 累计全部内容状态，任一面板退出不会提前结束会话。
    // Args: contentId: 内容身份；closed: 真实关闭状态。Returns: 无。Raises: 不抛出。
    void TerminalPage::_DockContentState(uint64_t contentId, bool closed) noexcept
    {
        try
        {
            std::lock_guard lock{ dockStateMutex };
            if (closed)
                if (const auto agent = dockAgentLaunches.find(contentId); agent != dockAgentLaunches.end()) { agent->second->Stop(); dockAgentLaunches.erase(agent); }
            _DockRebindTabs();
            const auto found = dockContents.find(contentId);
            if (!_dockStore || found == dockContents.end() || found->second.session.empty()) return;
            found->second.closed = closed || found->second.closing;
            const auto session = found->second.session;
            const bool allClosed = dockLifecycle.AllClosed(session);
            auto candidate = dockLifecycle.Snapshot(*_dockStore);
            candidate.SetState(session, allClosed ? agent_dock::SessionState::Exited : agent_dock::SessionState::Running);
            candidate.Save();
            *_dockStore = std::move(candidate);
            dockLifecycle.AcknowledgeCommittedDrafts(*_dockStore);
            _QueueDockRefresh();
        }
        catch (...) { _DockLifecycleError(); }
    }

    // 关闭内容记录；迁移仅释放本窗绑定并保留会话。
    // Args: tab: 移除的标签。Returns: 无。Raises: 不抛出。
    void TerminalPage::_DockForgetTab(const winrt::TerminalApp::Tab& tab) noexcept
    {
        _DockClearTitleSubscriptions(tab);
        try
        {
            std::lock_guard lock{ dockStateMutex };
            for (const auto& binding : _dockTabs)
            {
                if (binding.second != tab || !_dockStore) continue;
                for (auto& entry : dockContents)
                    if (entry.second.tab == get_abi(tab) && !entry.second.transferring) entry.second.closed = true;
                const bool allClosed = dockLifecycle.AllClosed(binding.first);
                if (allClosed)
                {
                    auto candidate = dockLifecycle.Snapshot(*_dockStore);
                    candidate.SetState(binding.first, agent_dock::SessionState::Exited);
                    candidate.Save();
                    *_dockStore = std::move(candidate);
            dockLifecycle.AcknowledgeCommittedDrafts(*_dockStore);
                }
            }
        }
        catch (...) { _DockLifecycleError(); }
        // 清理借用身份，防止原生 Tab 地址复用后关联旧内容；已由目标接管的指针不匹配。
        {
            std::lock_guard lock{ dockStateMutex };
            for(const auto& [id,owner]:dockContents)if(owner.tab==get_abi(tab)&&!owner.transferring)agent_dock::DockManagedContents::Erase(id);
            dockLifecycle.ForgetTab(get_abi(tab));
        }
        try
        {
            std::erase_if(_dockNativeNodes, [&](const auto& entry) { return get_abi(entry.second) == get_abi(tab); });
            std::erase_if(_dockTabs, [&](const auto& entry) { return get_abi(entry.second) == get_abi(tab); });
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }

    // 激活当前窗口仍存在的终端，历史记录仅显示退出提示。
    // Args: node: 用户调用的树节点。
    void TerminalPage::_DockSessionInvoked(const Microsoft::UI::Xaml::Controls::TreeViewNode& node)
    {
        if (_dockRefreshing) return;
        for (const auto& entry : _dockNativeNodes)
        {
            uint32_t index{};
            if (entry.first == node && _tabs.IndexOf(entry.second, index))
            {
                FocusTab(entry.second);
                if (const auto header = node.Content().try_as<winrt::TerminalApp::TabHeaderControl>())
                    if (const auto impl = _GetTabImpl(entry.second)) impl->NavigationHeader(header);
                return;
            }
        }
        for (const auto& entry : _dockSessionNodes)
        {
            if (entry.first != node) continue;
            for (const auto& live : _dockTabs)
            {
                uint32_t index = 0;
                if (live.first == entry.second && _tabs.IndexOf(live.second, index))
                {
                    const auto target = live.second;
                    const auto targetSession = entry.second;
                    FocusTab(target);
                    if (const auto impl = _GetTabImpl(target))
                    {
                        std::optional<uint32_t> paneId;
                        impl->GetRootPane()->WalkTree([&](const auto& pane) {
                            if (const auto control = pane->GetTerminalControl())
                            {
                                std::lock_guard lock{ dockStateMutex };
                                const auto owner = dockContents.find(control.ContentId());
                                if (!paneId && owner != dockContents.end() && owner->second.session == targetSession) paneId = pane->Id();
                            }
                        });
                        if (paneId) impl->FocusPane(*paneId);
                    }
                    _DockSyncSelectedTab(target, true);
                    if (const auto header = node.Content().try_as<winrt::TerminalApp::TabHeaderControl>())
                        if (const auto impl = _GetTabImpl(target)) impl->NavigationHeader(header);
                    return;
                }
            }
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"会话已退出，暂未重新启动");
            return;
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

namespace winrt::TerminalApp::implementation
{
    // 显示原生聊天历史；服务请求全部位于工作线程。
    // Args: 无。 Returns: 对话框异步完成。 Raises: 错误显示于侧栏。
    safe_void_coroutine TerminalPage::_DockShowHistory()
    {
        const auto lifetime = get_strong();
        try
        {
            const auto presenter = _dialogPresenter.get();
            if (!presenter) co_return;
            std::vector<std::pair<std::string, std::wstring>> clients;
            if (const auto snapshot = _DockSnapshot())
                for (const auto& workspace : snapshot->Workspaces())
                    for (const auto& client : snapshot->Clients(workspace.id))
                        clients.emplace_back(to_string(hstring{ client.id }), workspace.name + L" / " + std::filesystem::path{ client.executable }.filename().wstring());
            const auto view = agent_dock::history_ui::View::Create(to_string(hstring{ _dockActiveWorkspace }), clients,
                [weak = get_weak()](const auto& workspace, const auto& session) {
                    if (const auto self = weak.get()) return self->_DockLocateHistorySession(to_hstring(workspace), to_hstring(session));
                    return false;
                },[model=std::weak_ptr<agent_dock::DockStore>{_dockStore}](Json::Value& row){
                    if(const auto store=model.lock()){std::lock_guard lock{dockStateMutex};agent_dock::history_ui::ApplyModelLabels(row,dockLifecycle.Snapshot(*store));}
                });
            co_await presenter.ShowDialog(view->dialog);
            view->closed = true;
            ++view->generation;
        }
        catch (...) { get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"聊天历史界面不可用，请重试"); }
    }
    // 仅定位本窗口真实绑定及其窗格，不恢复或重新创建会话。
    // Args: workspace: 历史项目身份；session: 会话身份。 Returns: 是否定位成功。 Raises: 无。
    bool TerminalPage::_DockLocateHistorySession(const hstring& workspace, const hstring& session) noexcept
    {
        try
        {
            for (const auto& live : _dockTabs)
            {
                uint32_t index{};
                if (live.first != std::wstring{ session } || !_tabs.IndexOf(live.second, index)) continue;
                const auto impl = _GetTabImpl(live.second);
                if (!impl) return false;
                std::optional<uint32_t> paneId;
                impl->GetRootPane()->WalkTree([&](const auto& pane) {
                    if (const auto control = pane->GetTerminalControl())
                    {
                        std::lock_guard lock{ dockStateMutex };
                        const auto owner = dockContents.find(control.ContentId());
                        if (!paneId && owner != dockContents.end() && owner->second.session == std::wstring{ session }) paneId = pane->Id();
                    }
                });
                if (!paneId) return false;
                _dockActiveWorkspace = workspace;
                _RefreshDock();
                FocusTab(live.second);
                impl->FocusPane(*paneId);
                _DockSyncSelectedTab(live.second, true, true);
                return true;
            }
        }
        catch (...) {}
        return false;
    }
}
namespace winrt::TerminalApp::implementation
{
    // 显示原生长期记忆管理；关闭后撤销已有能力，不启动新服务。
    // Args: 无。 Returns: 异步完成。 Raises: 错误显示于侧栏。
    safe_void_coroutine TerminalPage::_DockShowMemory()
    {
        const auto lifetime = get_strong();
        std::shared_ptr<agent_dock::memory_ui::View> view;
        try
        {
            const auto presenter = _dialogPresenter.get();
            if (!presenter || !_hostingHwnd) co_return;
            view = agent_dock::memory_ui::View::Create(to_string(hstring{_dockActiveWorkspace}), *_hostingHwnd);
            co_await presenter.ShowDialog(view->dialog);
        }
        catch (...) { get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"记忆管理界面不可用，请重试"); }
        if (view) agent_dock::memory_ui::View::Close(view);
    }
}

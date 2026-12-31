// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
#include "pch.h"
#include "DockSidebar.h"
#include "DockRemoteSyncCredentials.h"
#include "DockTreeView.h"
#include "DockAgentExtensionsView.h"
#include "DockSidebarLayout.h"
#include "DockSidebar.g.cpp"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <json/json.h>
#include <shellapi.h>
#include <shlobj.h>
namespace winrt::TerminalApp::implementation
{
    namespace
    {
        // 读取旧版注册表中的更新代理字符串用于首次迁移到 settings.json。
        std::wstring ReadLegacyUpdateProxy()
        {
            wchar_t savedProxy[96]{};
            DWORD savedBytes = sizeof(savedProxy);
            if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\AgentDock", L"UpdateProxy", RRF_RT_REG_SZ,
                             nullptr, savedProxy, &savedBytes) == ERROR_SUCCESS)
            {
                return std::wstring{ savedProxy };
            }
            return {};
        }

        Windows::UI::Xaml::ElementTheme ThemeFromSetting(std::wstring_view name)
        {
            if (name == L"light") return Windows::UI::Xaml::ElementTheme::Light;
            if (name == L"dark") return Windows::UI::Xaml::ElementTheme::Dark;
            return Windows::UI::Xaml::ElementTheme::Default;
        }

        // 定位适用于安装版和便携版的当前用户侧栏配置文件。
        // Returns: 用户目录内的 JSON 配置路径。 Raises: 用户目录查询失败。
        std::filesystem::path SidebarWidthPath()
        {
            wchar_t root[32768]{};
            const auto length = GetEnvironmentVariableW(L"AGENT_DOCK_UI_PREFS_ROOT", root, ARRAYSIZE(root));
            if (length > 0 && length < ARRAYSIZE(root) && std::filesystem::path{ root }.is_absolute()) return std::filesystem::path{ root } / L"sidebar-width.json";
            PWSTR profile{};
            THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
            const auto release = wil::scope_exit([&] { CoTaskMemFree(profile); });
            return std::filesystem::path{ profile } / L".agent-dock" / L"sidebar-width.json";
        }
    }

    void DockSidebar::SelectTheme(Windows::UI::Xaml::ElementTheme theme)
    {
        if(theme!=Windows::UI::Xaml::ElementTheme::Light && theme!=Windows::UI::Xaml::ElementTheme::Dark)return;
        SettingsDialog().RequestedTheme(theme);
        const bool changed=_preferredTheme!=theme;
        _preferredTheme=theme;
        _settings.appearance.theme = theme == Windows::UI::Xaml::ElementTheme::Light ? L"light" : L"dark";
        if(changed && !_syncingSettingsUi)
        {
            try
            {
                const auto path = agent_dock::SettingsPath();
                agent_dock::EditSettings(path, [&](auto& current) { current.appearance.theme = _settings.appearance.theme; });
            } catch(...) { }
        }
        _syncingSettingsUi = true;
        DarkThemeButton().IsChecked(theme==Windows::UI::Xaml::ElementTheme::Dark);
        LightThemeButton().IsChecked(theme==Windows::UI::Xaml::ElementTheme::Light);
        _syncingSettingsUi = false;
        if(changed && ThemeSelectionChanged)ThemeSelectionChanged(theme);
    }

    void DockSidebar::SetSessionPreviewLimit(uint32_t limit)
    {
        const auto clamped = std::clamp(limit, agent_dock::MinSessionPreviewLimit, agent_dock::MaxSessionPreviewLimit);
        const bool changed = _settings.appearance.sessionPreviewLimit != clamped;
        _settings.appearance.sessionPreviewLimit = clamped;
        _syncingSettingsUi = true;
        SessionPreviewLimitBox().Value(static_cast<double>(clamped));
        _syncingSettingsUi = false;
        if (changed)
        {
            try
            {
                const auto path = agent_dock::SettingsPath();
                agent_dock::EditSettings(path, [&](auto& current) { current.appearance.sessionPreviewLimit = clamped; });
            } catch(...) { }
            if (SessionPreviewLimitChanged) SessionPreviewLimitChanged(clamped);
            if (SettingsChanged) SettingsChanged(_settings);
        }
    }

    void DockSidebar::SetStartupBehavior(std::wstring behavior)
    {
        const std::wstring normalized = behavior == L"restoreActiveSessions" ? L"restoreActiveSessions" : L"home";
        const bool changed = _settings.startup.behavior != normalized;
        _settings.startup.behavior = normalized;
        _syncingSettingsUi = true;
        StartupBehaviorBox().SelectedIndex(normalized == L"restoreActiveSessions" ? 1 : 0);
        _syncingSettingsUi = false;
        if (changed)
        {
            try
            {
                const auto path = agent_dock::SettingsPath();
                agent_dock::EditSettings(path, [&](auto& current) { current.startup.behavior = normalized; });
            } catch(...) { }
            if (SettingsChanged) SettingsChanged(_settings);
        }
    }

    namespace
    {
        namespace rp = agent_dock::remote_projects;
        namespace rs = agent_dock::remote_sync;
        namespace ui = Windows::UI::Xaml::Controls;
        struct RemoteDirectory
        {
            std::wstring server, message;
            rp::Catalog data;
        };

        // 根据当前服务器及授权状态取得目录。Returns: 断线时只返回状态和安全地址。
        RemoteDirectory ReadRemote(DockSidebar& sidebar)
        {
            RemoteDirectory result;
            const auto& config = sidebar.Settings().remoteSync;
            if (!rs::DesktopTarget(config.serverUrl).empty())
                result.server = *rs::NormalizeAgentWsUrl(config.serverUrl);
            const auto sync = sidebar.RemoteService.lock();
            const auto state = sync ? sync->Desktop() : rs::DesktopStatus{};
            if (!config.enabled) result.message = L"同步已关闭";
            else if (result.server.empty()) result.message = L"请配置安全的同步服务器";
            else if (state.server != result.server || state.state == rs::DesktopState::Offline) result.message = L"连接中断";
            else if (state.state == rs::DesktopState::Unsupported) result.message = L"当前服务器不支持远程项目";
            else if (state.state == rs::DesktopState::Unauthorized) result.message = L"需要授权";
            else if (state.catalog.empty()) result.message = L"正在获取目录";
            else result.data = rp::Discover(result.server, config.deviceId, state.catalog);
            return result;
        }

        // 找到项目树内部列表。Returns: 模板未加载时返回空。
        ui::ListView RemoteList(const Windows::UI::Xaml::DependencyObject& root)
        {
            using Windows::UI::Xaml::Media::VisualTreeHelper;
            if (auto list = root.try_as<ui::ListView>()) return list;
            for (int i = 0; i < VisualTreeHelper::GetChildrenCount(root); ++i)
                if (auto child = RemoteList(VisualTreeHelper::GetChild(root, i))) return child;
            return nullptr;
        }

        // 创建无边框侧栏行，样式与本地项目树及导航项一致。Args: indent 为层级缩进。Returns: 已加入容器的按钮。
        ui::Button RemoteRow(const ui::Panel& panel, const std::wstring& text, double indent)
        {
            using namespace Windows::UI::Xaml;
            ui::Button button;
            button.Content(box_value(hstring{ text }));
            button.HorizontalAlignment(HorizontalAlignment::Stretch);
            button.HorizontalContentAlignment(HorizontalAlignment::Left);
            button.VerticalContentAlignment(VerticalAlignment::Center);
            button.Height(28);
            button.MinHeight(28);
            button.BorderThickness(Thickness{ 0, 0, 0, 0 });
            button.CornerRadius(CornerRadius{ 4, 4, 4, 4 });
            button.Padding(Thickness{ indent, 0, 6, 0 });
            button.Background(Media::SolidColorBrush{ Windows::UI::Colors::Transparent() });
            ui::ToolTipService::SetToolTip(button, box_value(hstring{ text }));
            panel.Children().Append(button);
            return button;
        }

        // 创建与本地项目树一致的 Segoe MDL2 折叠箭头。
        ui::FontIcon RemoteChevronIcon(bool expanded)
        {
            using namespace Windows::UI::Xaml;
            ui::FontIcon icon;
            icon.FontFamily(Media::FontFamily{ L"Segoe MDL2 Assets" });
            icon.FontSize(10);
            icon.Width(12);
            icon.Height(12);
            icon.Glyph(expanded ? L"\xE70D" : L"\xE76C");
            icon.VerticalAlignment(VerticalAlignment::Center);
            icon.Opacity(0.75);
            return icon;
        }

        // 大小写不敏感匹配远程会话的 Agent 类型。
        std::optional<agent_dock::AgentKind> ResolveRemoteAgentKind(std::wstring name)
        {
            for (auto& ch : name) ch = static_cast<wchar_t>(::towlower(ch));
            using agent_dock::AgentKind;
            if (name == L"codex") return AgentKind::Codex;
            if (name == L"claude code" || name == L"claude-code" || name == L"claude") return AgentKind::ClaudeCode;
            if (name == L"opencode") return AgentKind::OpenCode;
            if (name == L"antigravity" || name == L"agy") return AgentKind::Antigravity;
            if (name == L"pi") return AgentKind::Pi;
            if (name == L"dsh" || name == L"deepseek harness") return AgentKind::Dsh;
            return std::nullopt;
        }
    }

    // 保存时不触发同步服务重新连接。Returns: 写入失败时保留原状态。
    bool DockSidebar::SaveRemoteProjects(rp::References refs)
    {
        try
        {
            const auto path = agent_dock::SettingsPath();
            bool conflict{};
            {
                agent_dock::SettingsGuard guard;
                auto settings = agent_dock::ParseSettingsFile(path);
                conflict = settings.remoteProjects != _settings.remoteProjects || settings.remoteSync.serverUrl != _settings.remoteSync.serverUrl;
                if (!conflict)
                {
                    settings.remoteProjects = std::move(refs);
                    agent_dock::SaveSettings(path, settings);
                    _settings.remoteProjects = std::move(settings.remoteProjects);
                }
            }
            if (conflict)
            {
                ReloadSettingsFromDisk(true);
                return false;
            }
            RefreshRemoteProjects();
            return true;
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); return false; }
    }

    // 用项目树页脚共享滚动区域，远端条目不进入本地树节点集合。
    void DockSidebar::RefreshRemoteProjects()
    {
        const auto list = RemoteList(AgentTree());
        if (!list) return;
        ui::ScrollViewer::SetVerticalScrollMode(list, ui::ScrollMode::Enabled);
        ui::ScrollViewer::SetVerticalScrollBarVisibility(list, ui::ScrollBarVisibility::Auto);
        auto directory = ReadRemote(*this);
        auto refs = _settings.remoteProjects;
        rp::Names machines;
        std::map<std::wstring, rp::Names> workspaces;
        std::map<std::pair<uint64_t, std::wstring>, std::map<uint64_t, rp::ProjectKey>> groups;
        for (auto& [key, ref] : refs)
        {
            const auto& [server, device, project] = key;
            if (server != directory.server || device == _settings.remoteSync.deviceId) continue;
            if (directory.data.devices.contains(device)) ref.deviceName = directory.data.devices.at(device);
            if (directory.data.sessions.contains(key)) ref.workspaceName = directory.data.projects.at(device).at(project);
            machines[device] = ref.deviceName;
            workspaces[device][project] = ref.workspaceName;
            groups[{ ref.machineOrder, device }][ref.order] = key;
        }
        if (refs != _settings.remoteProjects && SaveRemoteProjects(refs)) return;
        ui::StackPanel footer;
        footer.Spacing(1);
        const auto weak = get_weak();
        for (const auto& [group, projects] : groups)
        {
            const auto device = group.second;
            const auto expanded = refs.at(projects.begin()->second).machineExpanded;
            const auto machine = rp::Label(machines, device);
            auto status = directory.message;
            if (status.empty() && !directory.data.devices.contains(device)) status = L"离线";
            ui::Border divider;
            divider.Height(1);
            divider.Margin({ 2, 8, 2, 4 });
            divider.Opacity(0.16);
            divider.Background(Windows::UI::Xaml::Media::SolidColorBrush{ Windows::UI::Colors::Gray() });
            footer.Children().Append(divider);
            ui::Grid header;
            footer.Children().Append(header);
            auto toggle = RemoteRow(header, machine + (status.empty() ? L"" : L"  " + status), 6);
            toggle.Margin({ 0, 0, 30, 0 });
            {
                ui::StackPanel content;
                content.Orientation(ui::Orientation::Horizontal);
                content.Spacing(6);
                content.Children().Append(RemoteChevronIcon(expanded));
                ui::TextBlock nameText;
                nameText.Text(machine);
                nameText.VerticalAlignment(Windows::UI::Xaml::VerticalAlignment::Center);
                nameText.TextTrimming(Windows::UI::Xaml::TextTrimming::CharacterEllipsis);
                content.Children().Append(nameText);
                if (!status.empty())
                {
                    ui::TextBlock statusText;
                    statusText.Text(status);
                    statusText.FontSize(11);
                    statusText.Opacity(0.6);
                    statusText.VerticalAlignment(Windows::UI::Xaml::VerticalAlignment::Center);
                    content.Children().Append(statusText);
                }
                toggle.Content(content);
            }
            toggle.Click([weak, device, server = directory.server, expanded](auto&&, auto&&) {
                if (auto self = weak.get())
                {
                    auto next = self->_settings.remoteProjects;
                    for (auto& [key, ref] : next)
                        if (std::get<0>(key) == server && std::get<1>(key) == device) ref.machineExpanded = !expanded;
                    self->SaveRemoteProjects(std::move(next));
                }
            });
            ui::Button more;
            more.Width(28);
            more.Height(28);
            more.MinWidth(28);
            more.MinHeight(28);
            more.Padding({ 0, 0, 0, 0 });
            more.BorderThickness({ 0, 0, 0, 0 });
            more.CornerRadius({ 4, 4, 4, 4 });
            more.Background(Windows::UI::Xaml::Media::SolidColorBrush{ Windows::UI::Colors::Transparent() });
            more.HorizontalAlignment(Windows::UI::Xaml::HorizontalAlignment::Right);
            more.VerticalAlignment(Windows::UI::Xaml::VerticalAlignment::Center);
            ui::FontIcon moreIcon;
            moreIcon.FontFamily(Windows::UI::Xaml::Media::FontFamily{ L"Segoe MDL2 Assets" });
            moreIcon.Glyph(L"\xE712");
            moreIcon.FontSize(13);
            more.Content(moreIcon);
            ui::ToolTipService::SetToolTip(more, box_value(L"远程机器操作"));
            header.Children().Append(more);
            ui::MenuFlyout menu;
            ui::MenuFlyoutItem add;
            add.Text(L"添加远程项目");
            add.Click([weak, device](auto&&, auto&&) { if (auto self = weak.get()) self->PickRemoteProjects(device); });
            menu.Items().Append(add);
            more.Flyout(menu);
            if (!expanded) continue;
            for (const auto& [order, projectKey] : projects)
            {
                const auto key = projectKey;
                const auto project = rp::Label(workspaces.at(device), std::get<2>(key));
                const auto open = refs.at(key).expanded;
                auto row = RemoteRow(footer, project, 14);
                {
                    ui::StackPanel content;
                    content.Orientation(ui::Orientation::Horizontal);
                    content.Spacing(6);
                    content.Children().Append(RemoteChevronIcon(open));
                    const auto folder = agent_dock::CreateDockFolderIcon();
                    folder.VerticalAlignment(Windows::UI::Xaml::VerticalAlignment::Center);
                    content.Children().Append(folder);
                    ui::TextBlock nameText;
                    nameText.Text(project);
                    nameText.VerticalAlignment(Windows::UI::Xaml::VerticalAlignment::Center);
                    nameText.TextTrimming(Windows::UI::Xaml::TextTrimming::CharacterEllipsis);
                    content.Children().Append(nameText);
                    row.Content(content);
                }
                row.Click([weak, key](auto&&, auto&&) {
                    if (auto self = weak.get())
                    {
                        auto next = self->_settings.remoteProjects;
                        if (!next.contains(key)) return;
                        next.at(key).expanded = !next.at(key).expanded;
                        self->SaveRemoteProjects(std::move(next));
                    }
                });
                ui::MenuFlyout removeMenu;
                ui::MenuFlyoutItem remove;
                remove.Text(L"从本机移除");
                remove.Click([weak, key, machine](auto&&, auto&&) {
                    if (auto self = weak.get())
                    {
                        ui::Flyout confirm;
                        ui::StackPanel body;
                        ui::TextBlock message;
                        message.Text(L"将关闭本机的远程视图，" + machine + L"上的会话会继续运行");
                        message.TextWrapping(Windows::UI::Xaml::TextWrapping::Wrap);
                        body.Children().Append(message);
                        auto accept = RemoteRow(body, L"确认移除", 8);
                        accept.Click([weak, key, message, popup = make_weak(confirm)](auto&&, auto&&) {
                            if (auto owner = weak.get())
                            {
                                auto next = owner->_settings.remoteProjects;
                                if (next.erase(key) && !owner->SaveRemoteProjects(std::move(next)))
                                    return message.Text(L"移除失败，设置可能已变更。请重试。");
                                if (owner->RemoveRemoteViews) owner->RemoveRemoteViews(key);
                                if (auto flyout = popup.get()) flyout.Hide();
                            }
                        });
                        confirm.Content(body);
                        confirm.ShowAt(self->WorkspaceHeading());
                    }
                });
                removeMenu.Items().Append(remove);
                row.ContextFlyout(removeMenu);
                if (!open || !status.empty()) continue;
                const auto& sessions = directory.data.sessions[key];
                if (sessions.empty()) RemoteRow(footer, L"暂无运行中的会话", 36).IsEnabled(false);
                for (const auto& session : sessions)
                {
                    const auto title = machine + L" / " + project + L" / " + session.name;
                    const bool isSelected = _activeRemoteSession.has_value() &&
                        std::get<0>(*_activeRemoteSession) == session.key &&
                        std::get<1>(*_activeRemoteSession) == session.id &&
                        std::get<2>(*_activeRemoteSession) == session.runId;
                    ui::Grid itemHost;
                    footer.Children().Append(itemHost);
                    auto button = RemoteRow(itemHost, session.name, 36);
                    if (isSelected)
                    {
                        Windows::UI::Xaml::Media::Brush selectedBrush{ nullptr };
                        try
                        {
                            if (Windows::UI::Xaml::Application::Current().Resources().HasKey(box_value(L"SystemControlHighlightListAccentLowBrush")))
                            {
                                selectedBrush = Windows::UI::Xaml::Application::Current().Resources().Lookup(box_value(L"SystemControlHighlightListAccentLowBrush")).as<Windows::UI::Xaml::Media::Brush>();
                            }
                        }
                        catch (...) {}
                        if (!selectedBrush)
                        {
                            selectedBrush = Windows::UI::Xaml::Media::SolidColorBrush{ Windows::UI::ColorHelper::FromArgb(44, 0, 120, 212) };
                        }
                        button.Background(selectedBrush);
                        button.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
                        ui::Border indicator;
                        indicator.HorizontalAlignment(Windows::UI::Xaml::HorizontalAlignment::Left);
                        indicator.VerticalAlignment(Windows::UI::Xaml::VerticalAlignment::Center);
                        indicator.Width(3);
                        indicator.Height(16);
                        indicator.CornerRadius({ 2, 2, 2, 2 });
                        indicator.Margin({ 2, 0, 0, 0 });
                        indicator.IsHitTestVisible(false);
                        try
                        {
                            indicator.Background(Windows::UI::Xaml::Application::Current().Resources().Lookup(box_value(L"SystemControlHighlightAccentBrush")).as<Windows::UI::Xaml::Media::Brush>());
                        }
                        catch (...)
                        {
                            indicator.Background(Windows::UI::Xaml::Media::SolidColorBrush{ Windows::UI::ColorHelper::FromArgb(255, 0, 120, 212) });
                        }
                        itemHost.Children().Append(indicator);
                    }
                    if (const auto kind = ResolveRemoteAgentKind(session.agent))
                    {
                        ui::StackPanel content;
                        content.Orientation(ui::Orientation::Horizontal);
                        content.Spacing(6);
                        const auto icon = agent_dock::CreateDockRecentSessionAgentIcon(*kind);
                        icon.VerticalAlignment(Windows::UI::Xaml::VerticalAlignment::Center);
                        content.Children().Append(icon);
                        ui::TextBlock name;
                        name.Text(session.name);
                        name.VerticalAlignment(Windows::UI::Xaml::VerticalAlignment::Center);
                        name.TextTrimming(Windows::UI::Xaml::TextTrimming::CharacterEllipsis);
                        content.Children().Append(name);
                        button.Content(content);
                    }
                    else
                    {
                        ui::TextBlock name;
                        name.Text(session.agent + L"  " + session.name);
                        name.VerticalAlignment(Windows::UI::Xaml::VerticalAlignment::Center);
                        name.TextTrimming(Windows::UI::Xaml::TextTrimming::CharacterEllipsis);
                        button.Content(name);
                    }
                    button.Click([weak, target = session, title](auto&&, auto&&) {
                        const auto self = weak.get();
                        if (!self || !self->OpenRemoteSession || !self->_settings.remoteProjects.contains(target.key)) return;
                        auto current = ReadRemote(*self);
                        for (const auto& live : current.data.sessions[target.key])
                            if (live.id == target.id && live.runId == target.runId)
                            {
                                self->SetActiveRemoteSession(live);
                                return self->OpenRemoteSession(live, title);
                            }
                    });
                }
            }
        }
        list.Footer(footer);
    }

    // 选择机器和多个项目，确认前重新取得完整目录。
    void DockSidebar::PickRemoteProjects(std::wstring device)
    {
        const auto directory = ReadRemote(*this);
        const auto weak = get_weak();
        ui::Flyout flyout;
        ui::StackPanel body;
        body.Width(300);
        body.Spacing(8);
        ui::TextBlock title;
        title.Text(L"添加远程项目");
        title.FontSize(18);
        body.Children().Append(title);
        ui::ComboBox machines;
        machines.HorizontalAlignment(Windows::UI::Xaml::HorizontalAlignment::Stretch);
        body.Children().Append(machines);
        ui::ScrollViewer scroll;
        scroll.MaxHeight(280);
        ui::StackPanel choices;
        scroll.Content(choices);
        body.Children().Append(scroll);
        ui::TextBlock note;
        note.TextWrapping(Windows::UI::Xaml::TextWrapping::Wrap);
        body.Children().Append(note);
        const auto popup = make_weak(flyout);
        auto refresh = RemoteRow(body, L"刷新", 8);
        refresh.Click([weak, popup, machines](auto&&, auto&&) {
            if (auto self = weak.get())
            {
                const auto item = machines.SelectedItem().try_as<ui::ComboBoxItem>();
                if (auto current = popup.get()) current.Hide();
                self->PickRemoteProjects(item ? std::wstring{ unbox_value<hstring>(item.Tag()) } : std::wstring{});
            }
        });
        if (!directory.message.empty())
        {
            note.Text(directory.message);
            auto settings = RemoteRow(body, L"前往远程同步设置", 8);
            settings.Click([weak, popup](auto&&, auto&&) {
                if (auto current = popup.get()) current.Hide();
                if (auto self = weak.get(); self && self->RemoteSettingsRequested) self->RemoteSettingsRequested();
            });
        }
        else
        {
            using Selection = std::vector<std::pair<rp::ProjectKey, ui::CheckBox>>;
            auto boxes = std::make_shared<Selection>();
            const auto save = RemoteRow(body, L"确认添加", 8);
            save.IsEnabled(false);
            save.Click([weak, boxes, popup, note](auto&&, auto&&) {
                auto self = weak.get();
                if (!self) return;
                auto next = self->_settings.remoteProjects;
                const auto latest = ReadRemote(*self);
                bool valid = true, checked = false;
                for (const auto& [key, box] : *boxes)
                {
                    if (!box.IsEnabled() || !box.IsChecked().Value()) continue;
                    checked = true;
                    if (!rp::Add(next, latest.data, key)) valid = false;
                }
                if (!checked) return note.Text(L"请选择项目");
                if (next != self->_settings.remoteProjects && !self->SaveRemoteProjects(std::move(next))) return note.Text(L"保存失败，请刷新后重试");
                if (!valid)
                {
                    for (const auto& [key, box] : *boxes)
                    {
                        if (!box.IsEnabled() || !self->_settings.remoteProjects.contains(key)) continue;
                        box.IsChecked(false);
                        box.IsEnabled(false);
                        box.Content(box_value(unbox_value<hstring>(box.Content()) + L"  已添加"));
                    }
                    return note.Text(L"部分项目已失效，请刷新。仍有效的项目已添加。");
                }
                if (auto current = popup.get()) current.Hide();
            });
            machines.SelectionChanged([weak, choices, boxes, note, save, directory](const auto& sender, auto&&) {
                const auto self = weak.get();
                const auto item = sender.template as<ui::ComboBox>().SelectedItem().template try_as<ui::ComboBoxItem>();
                if (!self || !item) return;
                const std::wstring id{ unbox_value<hstring>(item.Tag()) };
                boxes->clear();
                choices.Children().Clear();
                bool available{};
                if (directory.data.projects.contains(id))
                {
                    const auto& names = directory.data.projects.at(id);
                    for (const auto& [workspace, name] : names)
                    {
                        rp::ProjectKey key{ directory.server, id, workspace };
                        const bool added = self->_settings.remoteProjects.contains(key);
                        ui::CheckBox box;
                        box.Content(box_value(hstring{ rp::Label(names, workspace) + (added ? L"  已添加" : L"") }));
                        box.IsEnabled(!added);
                        choices.Children().Append(box);
                        boxes->emplace_back(key, box);
                        available |= !added;
                    }
                }
                save.IsEnabled(available);
                note.Text(available ? L"" : L"这台机器暂无可添加的运行中项目");
            });
            int selected{};
            for (const auto& [id, name] : directory.data.devices)
            {
                ui::ComboBoxItem item;
                item.Content(box_value(hstring{ rp::Label(directory.data.devices, id) }));
                item.Tag(box_value(hstring{ id }));
                if (device == id) selected = static_cast<int>(machines.Items().Size());
                machines.Items().Append(item);
            }
            if (directory.data.devices.empty()) note.Text(L"暂无可用的远程机器（请确认对端设备已在线并在「远程同步」中开启“允许其他已授权设备查看并回复本机终端”）");
            else machines.SelectedIndex(selected);
        }
        flyout.Content(body);
        flyout.ShowAt(WorkspaceHeading());
    }

    void DockSidebar::UpdateSettings(const std::function<void(agent_dock::DockSettings&)>& mutate)
    {
        if (!mutate) return;
        const auto path = agent_dock::SettingsPath();
        const auto candidate = agent_dock::EditSettings(path, mutate);
        _ApplyLoadedSettings(candidate, true);
    }

    void DockSidebar::_ApplyLoadedSettings(const agent_dock::DockSettings& next, bool notify)
    {
        const auto previousTheme = _preferredTheme;
        const auto previousLimit = _settings.appearance.sessionPreviewLimit;
        _settings = next;
        if (notify) RefreshRemoteProjects();
        const auto nextTheme = ThemeFromSetting(_settings.appearance.theme);
        _preferredTheme = nextTheme;
        _syncingSettingsUi = true;
        if (nextTheme != Windows::UI::Xaml::ElementTheme::Default)
            SettingsDialog().RequestedTheme(nextTheme);
        DarkThemeButton().IsChecked(nextTheme == Windows::UI::Xaml::ElementTheme::Dark);
        LightThemeButton().IsChecked(nextTheme == Windows::UI::Xaml::ElementTheme::Light);
        SessionPreviewLimitBox().Value(static_cast<double>(_settings.appearance.sessionPreviewLimit));
        StartupBehaviorBox().SelectedIndex(_settings.startup.behavior == L"restoreActiveSessions" ? 1 : 0);
        bool hasRemoteToken = false;
        try { hasRemoteToken = agent_dock::remote_sync::HasToken(); } catch (...) { }
        SyncRemoteSyncFields(_settings.remoteSync, hasRemoteToken);
        _syncingSettingsUi = false;
        if (notify)
        {
            if (nextTheme != previousTheme && nextTheme != Windows::UI::Xaml::ElementTheme::Default && ThemeSelectionChanged)
                ThemeSelectionChanged(nextTheme);
            if (_settings.appearance.sessionPreviewLimit != previousLimit && SessionPreviewLimitChanged)
                SessionPreviewLimitChanged(_settings.appearance.sessionPreviewLimit);
            if (SettingsChanged) SettingsChanged(_settings);
        }
    }

    void DockSidebar::SelectSettingsNav(const winrt::Windows::UI::Xaml::Controls::Button& active)
    {
        using namespace Windows::UI::Xaml;
        using namespace Windows::UI::Xaml::Controls;
        Media::Brush selectedBrush{ nullptr };
        try
        {
            if (Resources().HasKey(box_value(L"DockSettingsNavSelectedBrush")))
            {
                selectedBrush = Resources().Lookup(box_value(L"DockSettingsNavSelectedBrush")).as<Media::Brush>();
            }
        }
        catch (...) {}
        if (!selectedBrush)
        {
            selectedBrush = Media::SolidColorBrush{ Windows::UI::ColorHelper::FromArgb(28, 128, 128, 128) };
        }
        const auto transparent = Media::SolidColorBrush{ Windows::UI::Colors::Transparent() };
        for (const auto& btn : { AppearanceButton(), UpdateButton(), MemoryButton(), AgentExtensionsButton(),
                                 HistoryButton(), SshSettingsButton(), RemoteSyncButton(), NativeMenuButton() })
        {
            const bool isSelected = active && btn == active;
            btn.Background(isSelected ? selectedBrush : transparent);
            btn.FontWeight(isSelected ? Windows::UI::Text::FontWeights::SemiBold() : Windows::UI::Text::FontWeights::Normal());
            if (const auto sp = btn.Content().try_as<StackPanel>(); sp && sp.Children().Size() > 0)
            {
                if (const auto indicator = sp.Children().GetAt(0).try_as<Border>())
                {
                    indicator.Visibility(isSelected ? Visibility::Visible : Visibility::Collapsed);
                }
            }
        }
    }

    void DockSidebar::SetTopNavSelection(TopNavItem active)
    {
        using namespace Windows::UI::Xaml;
        Media::Brush selectedBrush{ nullptr };
        try
        {
            if (Application::Current().Resources().HasKey(box_value(L"SystemControlHighlightListAccentLowBrush")))
            {
                selectedBrush = Application::Current().Resources().Lookup(box_value(L"SystemControlHighlightListAccentLowBrush")).as<Media::Brush>();
            }
        }
        catch (...) {}
        if (!selectedBrush)
        {
            selectedBrush = Media::SolidColorBrush{ Windows::UI::ColorHelper::FromArgb(44, 0, 120, 212) };
        }
        const auto transparent = Media::SolidColorBrush{ Windows::UI::Colors::Transparent() };
        const auto apply = [&](const Controls::Button& btn, const Controls::Border& ind, bool selected) {
            btn.Background(selected ? selectedBrush : transparent);
            btn.FontWeight(selected ? Windows::UI::Text::FontWeights::SemiBold() : Windows::UI::Text::FontWeights::Normal());
            ind.Visibility(selected ? Visibility::Visible : Visibility::Collapsed);
        };
        apply(HomeButton(), HomeSelectedIndicator(), active == TopNavItem::Home);
        apply(BotButton(), BotSelectedIndicator(), active == TopNavItem::Bot);
        apply(AutomationButton(), AutomationSelectedIndicator(), active == TopNavItem::Automation);
    }

    void DockSidebar::SetHomeSelected(bool selected)
    {
        SetTopNavSelection(selected ? TopNavItem::Home : TopNavItem::None);
    }

    void DockSidebar::SetActiveRemoteSession(const agent_dock::remote_projects::Session& session)
    {
        const auto next = std::make_tuple(session.key, session.id, session.runId);
        if (_activeRemoteSession == next) return;
        _activeRemoteSession = next;
        SetTopNavSelection(TopNavItem::None);
        RefreshRemoteProjects();
    }

    void DockSidebar::ClearActiveRemoteSession()
    {
        if (!_activeRemoteSession.has_value()) return;
        _activeRemoteSession.reset();
        RefreshRemoteProjects();
    }

    void DockSidebar::ShowRemoteSyncPanel()
    {
        SettingsContent().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
        SshSettingsPanel().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
        TerminalToolsPanel().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
        RemoteSyncPanel().Visibility(Windows::UI::Xaml::Visibility::Visible);
        SelectSettingsNav(RemoteSyncButton());
        SettingsScroll().ChangeView(nullptr, 0.0, nullptr, true);
    }

    void DockSidebar::HideRemoteSyncPanel()
    {
        RemoteSyncPanel().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
    }

    void DockSidebar::SyncRemoteSyncFields(const agent_dock::DockRemoteSyncSettings& settings, bool hasToken)
    {
        RemoteSyncToggle().IsOn(settings.enabled);
        RemoteSyncUrlBox().Text(hstring{ settings.serverUrl });
        RemoteSyncDeviceNameBox().Text(hstring{ settings.deviceName });
        RemoteSyncTokenBox().Password(L"");
        AllowDesktopBox().IsChecked(settings.allowDesktop);
        RemoteSyncAutoUploadLogsBox().IsChecked(settings.autoUploadLogs);
        RemoteSyncTokenBox().PlaceholderText(
            hasToken ? L"已保存密钥（留空保持不变）" : L"输入与服务端 AGENT_SYNC_TOKEN 一致的密钥");
        RemoteSyncClearTokenButton().IsEnabled(hasToken);
    }

    std::wstring DockSidebar::FormatRemoteSyncStatus(agent_dock::remote_sync::RemoteSyncState state, size_t syncedSessions)
    {
        using agent_dock::remote_sync::RemoteSyncState;
        switch (state)
        {
        case RemoteSyncState::Disabled:
            return L"状态：未启用";
        case RemoteSyncState::Misconfigured:
            return L"状态：配置不完整（请填写服务端地址和接入密钥）";
        case RemoteSyncState::Connecting:
            return L"状态：连接中...";
        case RemoteSyncState::Connected:
            return L"状态：已连接（已同步 " + std::to_wstring(syncedSessions) + L" 个活跃会话）";
        case RemoteSyncState::AuthFailed:
            return L"状态：鉴权失败（请检查接入密钥）";
        case RemoteSyncState::Replaced:
            return L"状态：已被另一实例接管（点击「重新连接」可接回）";
        case RemoteSyncState::Reconnecting:
            return L"状态：连接断开，重连中...";
        default:
            return L"状态：未启用";
        }
    }

    // 按同步状态显示会话数及最近的连接故障说明。
    // Args: state 为状态，syncedSessions 为同步会话数，detail 为故障说明。
    // Returns: 无。Raises: 控件访问失败时抛出 hresult_error。
    void DockSidebar::UpdateRemoteSyncStatus(agent_dock::remote_sync::RemoteSyncState state, size_t syncedSessions, const std::wstring& detail)
    {
        using agent_dock::remote_sync::RemoteSyncState;
        auto text = FormatRemoteSyncStatus(state, syncedSessions);
        if (!detail.empty())
        {
            if (state == RemoteSyncState::Misconfigured)
                text = L"状态：配置不完整";
            else if (state == RemoteSyncState::Reconnecting)
                text = L"状态：连接断开，重连中";
            text += L"（" + detail + L"）";
        }
        RemoteSyncStatusText().Text(hstring{ text });
        RemoteSyncAutoUploadLogsBox().IsEnabled(state == RemoteSyncState::Connected);
    }

    bool DockSidebar::ReloadSettingsFromDisk(bool reportError)
    {
        try
        {
            const auto path = agent_dock::SettingsPath();
            std::error_code ec;
            if (!std::filesystem::exists(path, ec)) return false;
            const auto mtime = std::filesystem::last_write_time(path, ec);
            if (!ec && _hasSettingsWriteTime && mtime == _lastSettingsWriteTime) return true;
            const auto parsed = agent_dock::ParseSettingsFile(path);
            if (!ec) { _lastSettingsWriteTime = mtime; _hasSettingsWriteTime = true; }
            _ApplyLoadedSettings(parsed, true);
            return true;
        }
        catch (...)
        {
            if (reportError) StatusText().Text(L"配置文件格式有误，已保留当前生效设置");
            return false;
        }
    }

    void DockSidebar::_StartSettingsWatcher()
    {
        _StopSettingsWatcher();
        try
        {
            const auto dir = agent_dock::SettingsPath().parent_path();
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            _settingsWatchStop.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            if (!_settingsWatchStop) return;
            const auto stopEvent = _settingsWatchStop.get();
            const auto dispatcher = Dispatcher();
            const auto weak = get_weak();
            _settingsWatchThread = std::thread([dir, stopEvent, dispatcher, weak]() {
                const auto change = FindFirstChangeNotificationW(
                    dir.c_str(), FALSE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
                if (change == INVALID_HANDLE_VALUE) return;
                const auto closeChange = wil::scope_exit([&] { FindCloseChangeNotification(change); });
                HANDLE handles[2]{ stopEvent, change };
                while (true)
                {
                    const auto waited = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
                    if (waited != WAIT_OBJECT_0 + 1) break;
                    // 防抖 200ms，等待外部编辑器完成原子写入。
                    if (WaitForSingleObject(stopEvent, 200) == WAIT_OBJECT_0) break;
                    if (!FindNextChangeNotification(change)) break;
                    if (dispatcher)
                    {
                        dispatcher.RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal, [weak]() {
                            if (const auto self = weak.get()) self->ReloadSettingsFromDisk(true);
                        });
                    }
                }
            });
        }
        catch (...) { }
    }

    void DockSidebar::_StopSettingsWatcher()
    {
        if (_settingsWatchStop) SetEvent(_settingsWatchStop.get());
        if (_settingsWatchThread.joinable()) _settingsWatchThread.join();
        _settingsWatchStop.reset();
    }

    // 加载原生侧栏 XAML；交互和模型由宿主接入。
    // Raises: Windows Runtime 或 XAML 初始化错误。
    DockSidebar::DockSidebar()
    {
        InitializeComponent();
        AgentTree().Loaded([weak = get_weak()](auto&&, auto&&) { if (auto self = weak.get()) self->RefreshRemoteProjects(); });
        AddRemoteProject().Click([weak = get_weak()](auto&&, auto&&) { if (auto self = weak.get()) self->PickRemoteProjects(); });
        const auto search = GlobalSearchBox();
        // Popup 使用独立的可视树，直接同步结果列表与搜索栏的宽度。
        const auto syncSearchWidth = [weak = winrt::make_weak(search)] {
            using namespace Windows::UI::Xaml;
            const auto control = weak.get();
            if (!control || control.ActualWidth() <= 0 || !Media::VisualTreeHelper::GetChildrenCount(control)) return;
            const auto root = Media::VisualTreeHelper::GetChild(control, 0).try_as<FrameworkElement>();
            if (root)
                if (const auto list = root.FindName(L"SuggestionsList").try_as<Controls::ListView>())
                    list.Width(control.ActualWidth());
        };
        search.Loaded([syncSearchWidth](auto&&, auto&&) { syncSearchWidth(); });
        search.SizeChanged([syncSearchWidth](auto&&, auto&&) { syncSearchWidth(); });
        agent_dock::InitializeDockTreeContent(AgentTree());
        const auto statusText = StatusText();
        const auto syncStatusVisibility = [weak = winrt::make_weak(statusText)] {
            if (const auto live = weak.get())
            {
                live.Visibility(live.Text().empty() ? Windows::UI::Xaml::Visibility::Collapsed : Windows::UI::Xaml::Visibility::Visible);
            }
        };
        syncStatusVisibility();
        statusText.RegisterPropertyChangedCallback(
            Windows::UI::Xaml::Controls::TextBlock::TextProperty(),
            [syncStatusVisibility](const Windows::UI::Xaml::DependencyObject&, const Windows::UI::Xaml::DependencyProperty&) {
                syncStatusVisibility();
            });
        try
        {
            std::ifstream input{ SidebarWidthPath().parent_path() / L"sidebar-projects.json" };
            Json::Value value;
            Json::CharReaderBuilder reader;
            if (input && Json::parseFromStream(reader, input, &value, nullptr) && value.isObject())
                for (const auto& key : value.getMemberNames())
                    if (value[key].isBool()) ProjectExpansion.emplace(winrt::to_hstring(key).c_str(), value[key].asBool());
        }
        catch (...) { }
        try
        {
            const auto settingsPath = agent_dock::SettingsPath();
            const auto loaded = agent_dock::LoadOrInitializeSettings(settingsPath, settingsPath.parent_path(), ReadLegacyUpdateProxy());
            std::error_code ec;
            const auto mtime = std::filesystem::last_write_time(settingsPath, ec);
            if (!ec) { _lastSettingsWriteTime = mtime; _hasSettingsWriteTime = true; }
            _ApplyLoadedSettings(loaded, false);
        } catch(...) { }
        DarkThemeButton().Checked([weak=get_weak()](auto&&,auto&&){if(auto self=weak.get(); self && !self->_syncingSettingsUi)self->SelectTheme(Windows::UI::Xaml::ElementTheme::Dark);});
        LightThemeButton().Checked([weak=get_weak()](auto&&,auto&&){if(auto self=weak.get(); self && !self->_syncingSettingsUi)self->SelectTheme(Windows::UI::Xaml::ElementTheme::Light);});
        SessionPreviewLimitBox().ValueChanged([weak=get_weak()](auto&&, const Microsoft::UI::Xaml::Controls::NumberBoxValueChangedEventArgs& args) {
            if (auto self = weak.get(); self && !self->_syncingSettingsUi && std::isfinite(args.NewValue()))
                self->SetSessionPreviewLimit(static_cast<uint32_t>(std::llround(args.NewValue())));
        });
        StartupBehaviorBox().SelectionChanged([weak=get_weak()](auto&&, auto&&) {
            if (auto self = weak.get(); self && !self->_syncingSettingsUi)
                self->SetStartupBehavior(self->StartupBehaviorBox().SelectedIndex() == 1 ? L"restoreActiveSessions" : L"home");
        });
        OpenSettingsFileButton().Click([weak=get_weak()](auto&&, auto&&) {
            if (auto self = weak.get())
            {
                try
                {
                    const auto path = agent_dock::SettingsPath();
                    agent_dock::SettingsGuard guard;
                    if (!std::filesystem::exists(path)) agent_dock::SaveSettings(path, self->_settings);
                    ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                }
                catch (...) { self->StatusText().Text(L"无法打开配置文件"); }
            }
        });
        RemoteSyncButton().Click([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->ShowRemoteSyncPanel();
            }
        });
        SshSettingsButton().Click([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->HideRemoteSyncPanel();
                self->TerminalToolsPanel().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
                self->SelectSettingsNav(self->SshSettingsButton());
                self->SettingsScroll().ChangeView(nullptr, 0.0, nullptr, true);
            }
        });
        NativeMenuButton().Click([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->HideRemoteSyncPanel();
                self->SshSettingsPanel().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
                self->SettingsContent().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
                self->TerminalToolsPanel().Visibility(Windows::UI::Xaml::Visibility::Visible);
                self->SelectSettingsNav(self->NativeMenuButton());
                self->SettingsScroll().ChangeView(nullptr, 0.0, nullptr, true);
            }
        });
        AgentExtensionsButton().Click([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->SettingsContent().Content(agent_dock::extensions::CreateView(self->ExtensionProject));
                self->SettingsScroll().ChangeView(nullptr, 0.0, nullptr, true);
            }
        });
        for (const auto& button : { AppearanceButton(), MemoryButton(), AgentExtensionsButton(), HistoryButton(), UpdateButton() })
        {
            button.Click([weak = get_weak(), button](auto&&, auto&&) {
                if (const auto self = weak.get())
                {
                    self->HideRemoteSyncPanel();
                    self->SshSettingsPanel().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
                    self->TerminalToolsPanel().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
                    self->SettingsContent().Visibility(Windows::UI::Xaml::Visibility::Visible);
                    self->SelectSettingsNav(button);
                    self->SettingsScroll().ChangeView(nullptr, 0.0, nullptr, true);
                }
            });
        }
        SelectSettingsNav(AppearanceButton());
        const auto weak = get_weak();
        try
        {
            std::ifstream input{ SidebarWidthPath() };
            Json::Value value;
            Json::CharReaderBuilder reader;
            if (input && Json::parseFromStream(reader, input, &value, nullptr) && value["width"].isNumeric())
            {
                const auto width = value["width"].asDouble();
                if (std::isfinite(width))
                {
                    _preferredWidth = std::clamp(width, 220.0, 520.0);
                }
            }
        }
        catch (...)
        {
            // 配置缺失或损坏时保留默认宽度。
        }
        Width(_preferredWidth);
        Loaded([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->_StartSettingsWatcher();
                if (const auto host = self->Parent().try_as<Windows::UI::Xaml::FrameworkElement>())
                {
                    self->_ClampWidth(host.ActualWidth());
                    self->_hostSizeChangedRevoker = host.SizeChanged(auto_revoke, [weak](auto&&, const Windows::UI::Xaml::SizeChangedEventArgs& args) {
                        if (const auto sidebar = weak.get())
                        {
                            sidebar->_ClampWidth(args.NewSize().Width);
                        }
                    });
                }
            }
        });
        Unloaded([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->_StopSettingsWatcher();
                self->_hostSizeChangedRevoker.revoke();
            }
        });
        SidebarResizeThumb().PointerEntered([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                if (const auto window = Windows::UI::Core::CoreWindow::GetForCurrentThread())
                {
                    self->_previousCursor = window.PointerCursor();
                    window.PointerCursor(Windows::UI::Core::CoreCursor{ Windows::UI::Core::CoreCursorType::SizeWestEast, 0 });
                }
            }
        });
        SidebarResizeThumb().PointerExited([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                if (const auto window = Windows::UI::Core::CoreWindow::GetForCurrentThread())
                {
                    window.PointerCursor(self->_previousCursor);
                }
            }
        });
        SidebarResizeThumb().KeyDown([weak = get_weak()](auto&&, const Windows::UI::Xaml::Input::KeyRoutedEventArgs& args) {
            const auto key = args.Key();
            if (key != Windows::System::VirtualKey::Left && key != Windows::System::VirtualKey::Right)
            {
                return;
            }
            if (const auto self = weak.get())
            {
                self->_preferredWidth = std::clamp(self->Width() + (key == Windows::System::VirtualKey::Left ? -10.0 : 10.0), 220.0, 520.0);
                self->_ClampWidth(self->_availableWidth);
                self->_SaveWidth();
                args.Handled(true);
            }
        });
        SidebarResizeThumb().DragDelta([weak = get_weak()](auto&&, const Windows::UI::Xaml::Controls::Primitives::DragDeltaEventArgs& args) {
            if (const auto self = weak.get())
            {
                self->_preferredWidth = std::clamp(self->Width() + args.HorizontalChange(), 220.0, 520.0);
                self->_ClampWidth(self->_availableWidth);
            }
        });
        SidebarResizeThumb().DragCompleted([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->_SaveWidth();
            }
        });
    }

    void DockSidebar::_ClampWidth(const double availableWidth)
    {
        _availableWidth = availableWidth;
        const auto maximum = availableWidth > 0 ? std::clamp(availableWidth - 320.0, 220.0, 520.0) : 520.0;
        Width(std::clamp(_preferredWidth, 220.0, maximum));
    }

    void DockSidebar::_SaveProjectExpansion(const std::wstring& workspaceId, bool expanded) noexcept
    {
        try
        {
            const auto target = SidebarWidthPath().parent_path() / L"sidebar-projects.json";
            std::filesystem::create_directories(target.parent_path());
            GUID id{};
            THROW_IF_FAILED(CoCreateGuid(&id));
            wchar_t suffix[40]{};
            StringFromGUID2(id, suffix, ARRAYSIZE(suffix));
            auto temporary = target; temporary += suffix; temporary += L".tmp";
            const auto cleanup = wil::scope_exit([&] { std::error_code error; std::filesystem::remove(temporary, error); });
            Json::Value value;
            {
                std::ifstream input{ target };
                Json::CharReaderBuilder reader;
                if (!input || !Json::parseFromStream(reader, input, &value, nullptr) || !value.isObject())
                    value = Json::Value{ Json::objectValue };
            }
            value[winrt::to_string(workspaceId)] = expanded;
            Json::StreamWriterBuilder writer;
            {
                std::ofstream output{ temporary, std::ios::binary | std::ios::trunc };
                output.exceptions(std::ios::badbit | std::ios::failbit);
                output << Json::writeString(writer, value);
                output.close();
            }
            THROW_IF_WIN32_BOOL_FALSE(MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
        }
        catch (...) { }
    }

    void DockSidebar::_SaveWidth() noexcept
    {
        try
        {
            const auto target = SidebarWidthPath();
            std::filesystem::create_directories(target.parent_path());
            auto temporary = target;
            temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
            const auto cleanup = wil::scope_exit([&] {
                std::error_code error;
                std::filesystem::remove(temporary, error);
            });
            Json::Value value;
            value["width"] = _preferredWidth;
            Json::StreamWriterBuilder writer;
            {
                std::ofstream output{ temporary, std::ios::binary | std::ios::trunc };
                output.exceptions(std::ios::badbit | std::ios::failbit);
                output << Json::writeString(writer, value);
                output.close();
            }
            THROW_IF_WIN32_BOOL_FALSE(MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
        }
        catch (...)
        {
            // 配置不可写时保留当前交互状态，不中断终端。
        }
    }
}

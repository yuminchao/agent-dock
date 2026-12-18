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
                agent_dock::SaveSettings(path, _settings);
                std::error_code ec;
                const auto mtime = std::filesystem::last_write_time(path, ec);
                if (!ec) { _lastSettingsWriteTime = mtime; _hasSettingsWriteTime = true; }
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
                agent_dock::SaveSettings(path, _settings);
                std::error_code ec;
                const auto mtime = std::filesystem::last_write_time(path, ec);
                if (!ec) { _lastSettingsWriteTime = mtime; _hasSettingsWriteTime = true; }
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
                agent_dock::SaveSettings(path, _settings);
                std::error_code ec;
                const auto mtime = std::filesystem::last_write_time(path, ec);
                if (!ec) { _lastSettingsWriteTime = mtime; _hasSettingsWriteTime = true; }
            } catch(...) { }
            if (SettingsChanged) SettingsChanged(_settings);
        }
    }

    void DockSidebar::UpdateSettings(const std::function<void(agent_dock::DockSettings&)>& mutate)
    {
        if (!mutate) return;
        auto candidate = _settings;
        mutate(candidate);
        const auto path = agent_dock::SettingsPath();
        agent_dock::SaveSettings(path, candidate);
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(path, ec);
        if (!ec) { _lastSettingsWriteTime = mtime; _hasSettingsWriteTime = true; }
        _ApplyLoadedSettings(candidate, true);
    }

    void DockSidebar::_ApplyLoadedSettings(const agent_dock::DockSettings& next, bool notify)
    {
        const auto previousTheme = _preferredTheme;
        const auto previousLimit = _settings.appearance.sessionPreviewLimit;
        _settings = next;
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

    void DockSidebar::ShowRemoteSyncPanel()
    {
        SettingsContent().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
        SshSettingsPanel().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
        RemoteSyncPanel().Visibility(Windows::UI::Xaml::Visibility::Visible);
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
        // 保留宿主命名入口，隐藏按钮不参与布局。
        NewTerminalButton().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
        try
        {
            std::ifstream input{ SidebarWidthPath().parent_path() / L"sidebar-split.json" };
            Json::Value value;
            Json::CharReaderBuilder reader;
            if (input && Json::parseFromStream(reader, input, &value, nullptr) && value["ratio"].isNumeric())
            {
                const auto ratio = value["ratio"].asDouble();
                if (std::isfinite(ratio) && ratio >= 0 && ratio <= 1)
                {
                    _preferredRatio = ratio;
                    _ratioInitialized = true;
                }
            }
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
            }
        });
        AgentExtensionsButton().Click([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->SettingsContent().Content(agent_dock::extensions::CreateView(self->ExtensionProject));
                self->SettingsScroll().ChangeView(nullptr, 0.0, nullptr, true);
            }
        });
        for (const auto& button : { AppearanceButton(), MemoryButton(), AgentExtensionsButton(), HistoryButton(),
                                    UpdateButton(), NativeMenuButton(), WindowLayoutButton() })
        {
            button.Click([weak = get_weak()](auto&&, auto&&) {
                if (const auto self = weak.get())
                {
                    self->HideRemoteSyncPanel();
                    self->SshSettingsPanel().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
                    self->SettingsContent().Visibility(Windows::UI::Xaml::Visibility::Visible);
                }
            });
        }
        const auto weak = get_weak();
        SplitArea().SizeChanged([weak](auto&&, auto&&) { if (const auto self = weak.get()) self->_LayoutSplit(); });
        AgentHeading().SizeChanged([weak](auto&&, auto&&) { if (const auto self = weak.get()) self->_LayoutSplit(); });
        SidebarSplitThumb().DragStarted([weak](auto&&, auto&&) { if (const auto self = weak.get()) self->_BeginSplit(); });
        SidebarSplitThumb().DragDelta([weak](auto&&, const Windows::UI::Xaml::Controls::Primitives::DragDeltaEventArgs& args) { if (const auto self = weak.get()) self->_DragSplit(args.VerticalChange()); });
        SidebarSplitThumb().DragCompleted([weak](auto&&, const Windows::UI::Xaml::Controls::Primitives::DragCompletedEventArgs& args) { if (const auto self = weak.get()) self->_EndSplit(args.Canceled()); });
        SidebarSplitThumb().KeyDown([weak](auto&&, const Windows::UI::Xaml::Input::KeyRoutedEventArgs& args) { if (const auto self = weak.get()) if (self->_KeySplit(args.Key())) args.Handled(true); });
        SidebarSplitThumb().PointerEntered([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                if (const auto window = Windows::UI::Core::CoreWindow::GetForCurrentThread())
                {
                    self->_splitPreviousCursor = window.PointerCursor();
                    window.PointerCursor(Windows::UI::Core::CoreCursor{ Windows::UI::Core::CoreCursorType::SizeNorthSouth, 0 });
                }
                else self->_splitPreviousNativeCursor = ::SetCursor(::LoadCursorW(nullptr, IDC_SIZENS));
            }
        });
        SidebarSplitThumb().PointerExited([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                if (const auto window = Windows::UI::Core::CoreWindow::GetForCurrentThread()) window.PointerCursor(self->_splitPreviousCursor);
                else ::SetCursor(self->_splitPreviousNativeCursor);
            }
        });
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
                self->_EndSplit(true);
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

    void DockSidebar::_LayoutSplit()
    {
        const auto margin = AgentHeading().Margin();
        _splitAvailable = std::max(0.0, SplitArea().ActualHeight() - AgentHeading().ActualHeight() - margin.Top - margin.Bottom - 6.0);
        if (!_ratioInitialized && _splitAvailable > 0)
        {
            _preferredRatio = std::clamp(180.0 / _splitAvailable, 0.0, 1.0);
            _ratioInitialized = true;
        }
        const auto split = agent_dock::CalculateSidebarSplit(_splitAvailable, _preferredRatio);
        ProjectRow().Height(Windows::UI::Xaml::GridLengthHelper::FromPixels(split.projectHeight));
    }

    void DockSidebar::_BeginSplit()
    {
        _dragStartRatio = _preferredRatio;
        _splitDragging = true;
    }

    void DockSidebar::_DragSplit(const double delta)
    {
        if (!_splitDragging || _splitAvailable <= 0 || !std::isfinite(delta)) return;
        const auto split = agent_dock::CalculateSidebarSplit(_splitAvailable, _preferredRatio);
        _preferredRatio = std::clamp((split.projectHeight + delta) / _splitAvailable, 0.0, 1.0);
        _LayoutSplit();
    }

    void DockSidebar::_EndSplit(const bool canceled)
    {
        if (!_splitDragging) return;
        _splitDragging = false;
        if (canceled) { _preferredRatio = _dragStartRatio; _LayoutSplit(); }
        else _SaveSplit();
    }

    bool DockSidebar::_KeySplit(const Windows::System::VirtualKey key)
    {
        using Windows::System::VirtualKey;
        if (key != VirtualKey::Up && key != VirtualKey::Down && key != VirtualKey::Home && key != VirtualKey::End) return false;
        if (_splitAvailable <= 0) return true;
        _BeginSplit();
        if (key == VirtualKey::Home || key == VirtualKey::End)
        {
            _preferredRatio = key == VirtualKey::Home ? 0.0 : 1.0;
            _LayoutSplit();
        }
        else _DragSplit(key == VirtualKey::Up ? -10.0 : 10.0);
        _EndSplit(false);
        return true;
    }

    void DockSidebar::_SaveSplit() noexcept
    {
        try
        {
            const auto target = SidebarWidthPath().parent_path() / L"sidebar-split.json";
            std::filesystem::create_directories(target.parent_path());
            GUID id{};
            THROW_IF_FAILED(CoCreateGuid(&id));
            wchar_t suffix[40]{};
            StringFromGUID2(id, suffix, ARRAYSIZE(suffix));
            auto temporary = target; temporary += suffix; temporary += L".tmp";
            const auto cleanup = wil::scope_exit([&] { std::error_code error; std::filesystem::remove(temporary, error); });
            Json::Value value; value["ratio"] = _preferredRatio;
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

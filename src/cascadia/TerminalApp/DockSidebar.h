// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
#pragma once
#include "winrt/Microsoft.UI.Xaml.Controls.h"
#include "winrt/Windows.UI.Core.h"
#include "DockSidebar.g.h"
#include "DockSettings.h"
#include "DockRemoteSync.h"
#include <atomic>
#include <filesystem>
#include <functional>
#include <thread>
namespace TerminalAppLocalTests { class TabTests; }
namespace winrt::TerminalApp::implementation
{
    struct DockSidebar : DockSidebarT<DockSidebar>
    {
        // 初始化原生侧栏视图及其命名控件。
        // Returns: 控件可供宿主绑定项目、客户端及会话。
        // Raises: Windows Runtime 或 XAML 初始化错误。
        DockSidebar();

        // 读取或应用独立外观偏好；选择立即通知窗口，保存失败保留内存状态。
        // Args: theme 为黑色或白色。Returns: 当前偏好。Raises: XAML 错误。
        winrt::Windows::UI::Xaml::ElementTheme PreferredTheme() const { return _preferredTheme; }
        void SelectTheme(winrt::Windows::UI::Xaml::ElementTheme theme);
        std::function<void(winrt::Windows::UI::Xaml::ElementTheme)> ThemeSelectionChanged;

        // 读取或更新统一设置（外观、会话默认折叠条数、更新代理、SSH 配置）。
        const agent_dock::DockSettings& Settings() const { return _settings; }
        uint32_t SessionPreviewLimit() const { return _settings.appearance.sessionPreviewLimit; }
        void SetSessionPreviewLimit(uint32_t limit);
        std::wstring StartupBehavior() const { return _settings.startup.behavior; }
        void SetStartupBehavior(std::wstring behavior);
        void UpdateSettings(const std::function<void(agent_dock::DockSettings&)>& mutate);
        bool ReloadSettingsFromDisk(bool reportError);
        // 切换「设置与工具」右侧面板至远程同步页，并隐藏其余面板。
        void ShowRemoteSyncPanel();
        // 隐藏远程同步面板。
        void HideRemoteSyncPanel();
        // 将远程同步配置和密钥存在状态同步至表单控件（不回显明文密钥）。
        void SyncRemoteSyncFields(const agent_dock::DockRemoteSyncSettings& settings, bool hasToken);
        // 根据远程同步状态更新中文状态提示文本。
        void UpdateRemoteSyncStatus(agent_dock::remote_sync::RemoteSyncState state, size_t syncedSessions, const std::wstring& detail = {});
        static std::wstring FormatRemoteSyncStatus(agent_dock::remote_sync::RemoteSyncState state, size_t syncedSessions);
        std::function<void(uint32_t)> SessionPreviewLimitChanged;
        std::filesystem::path ExtensionProject;
        std::function<void(const agent_dock::DockSettings&)> SettingsChanged;
    private:
        void _ApplyLoadedSettings(const agent_dock::DockSettings& next, bool notify);
        void _StartSettingsWatcher();
        void _StopSettingsWatcher();
        agent_dock::DockSettings _settings;
        bool _syncingSettingsUi{};
        std::filesystem::file_time_type _lastSettingsWriteTime{};
        bool _hasSettingsWriteTime{};
        wil::unique_handle _settingsWatchStop;
        std::thread _settingsWatchThread;
        winrt::Windows::UI::Xaml::ElementTheme _preferredTheme{winrt::Windows::UI::Xaml::ElementTheme::Default};
        friend class TerminalAppLocalTests::TabTests;
        // 重算上下区域，仅首次有效布局推导 180 DIP 偏好。Args: 无。Returns: 无。Raises: XAML 错误。
        void _LayoutSplit();
        // 处理生产拖动及取消，取消恢复拖动前比例。Args: delta/canceled 为交互参数。Returns: 无。Raises: XAML 错误。
        void _BeginSplit();
        void _DragSplit(double delta);
        void _EndSplit(bool canceled);
        // 处理分隔条键盘调整。Args: key 为按键。Returns: 是否处理。Raises: XAML 错误。
        bool _KeySplit(winrt::Windows::System::VirtualKey key);
        // 原子写入独立比例配置。Args: 无。Returns: 无。Raises: 无，存储失败保留内存偏好。
        void _SaveSplit() noexcept;
        double _preferredRatio{ .3 };
        double _splitAvailable{};
        double _dragStartRatio{};
        bool _ratioInitialized{};
        bool _splitDragging{};
        winrt::Windows::UI::Core::CoreCursor _splitPreviousCursor{ nullptr };
        HCURSOR _splitPreviousNativeCursor{};

        // 根据宿主可用空间限制侧栏宽度，保留至少 320 像素终端区域。
        // Args: availableWidth: 宿主的实际宽度。
        void _ClampWidth(double availableWidth);

        // 将用户选择的侧栏宽度原子保存到用户目录，兼容便携版；忽略存储错误。
        void _SaveWidth() noexcept;

        double _preferredWidth{ 260.0 };
        double _availableWidth{ 0.0 };
        winrt::Windows::UI::Core::CoreCursor _previousCursor{ nullptr };
        winrt::Windows::UI::Xaml::FrameworkElement::SizeChanged_revoker _hostSizeChangedRevoker;
    };
}
namespace winrt::TerminalApp::factory_implementation
{
    BASIC_FACTORY(DockSidebar);
}

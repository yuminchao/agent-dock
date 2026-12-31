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
        std::map<std::wstring, bool> ProjectExpansion;
        void SetProjectExpanded(const std::wstring& id, bool expanded)
        {
            ProjectExpansion[id] = expanded;
            _SaveProjectExpansion(id, expanded);
        }
        void SetSessionPreviewLimit(uint32_t limit);
        std::wstring StartupBehavior() const { return _settings.startup.behavior; }
        void SetStartupBehavior(std::wstring behavior);
        void UpdateSettings(const std::function<void(agent_dock::DockSettings&)>& mutate);
        bool ReloadSettingsFromDisk(bool reportError);
        // 切换「设置与工具」右侧面板至远程同步页，并隐藏其余面板。
        // 在 UI 线程重读远程目录并更新分组。
        void RefreshRemoteProjects();
        // 打开宿主选择浮层。Args: device 为预选机器。
        void PickRemoteProjects(std::wstring device = {});
        // 保存引用并刷新侧栏。Returns: 写入成功返回 true。
        bool SaveRemoteProjects(agent_dock::remote_projects::References refs);
        std::weak_ptr<agent_dock::remote_sync::DockRemoteSync> RemoteService;
        std::function<void()> RemoteSettingsRequested;
        std::function<void(const agent_dock::remote_projects::Session&, const std::wstring&)> OpenRemoteSession;
        std::function<void(const agent_dock::remote_projects::ProjectKey&)> RemoveRemoteViews;
        std::function<void(uint64_t, const std::string&)> RemoteFrame;
        void ShowRemoteSyncPanel();
        // 隐藏远程同步面板。
        void HideRemoteSyncPanel();
        // 高亮左侧设置导航当前选中项及 3px 主题色指示条。
        void SelectSettingsNav(const winrt::Windows::UI::Xaml::Controls::Button& active);
        enum class TopNavItem { None, Home, Bot, Automation };
        // 统一同步侧栏顶级三项（「首页」「我的助手」「自动化」）的互斥选中高亮与 3px 主题色指示条。
        void SetTopNavSelection(TopNavItem active);
        // 兼容接口：同步「首页」选中态。
        void SetHomeSelected(bool selected);
        // 设置或清除侧栏当前激活的远程会话选中态并刷新远程列表。
        void SetActiveRemoteSession(const agent_dock::remote_projects::Session& session);
        void ClearActiveRemoteSession();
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
        // 获取或保存项目展开偏好。Args: id 为项目身份，expanded 为目标状态。Returns: 无。Raises: 存储失败保留内存值。
        void _SaveProjectExpansion(const std::wstring& id, bool expanded) noexcept;

        // 根据宿主可用空间限制侧栏宽度，保留至少 320 像素终端区域。
        // Args: availableWidth: 宿主的实际宽度。
        void _ClampWidth(double availableWidth);

        // 将用户选择的侧栏宽度原子保存到用户目录，兼容便携版；忽略存储错误。
        void _SaveWidth() noexcept;

        double _preferredWidth{ 260.0 };
        double _availableWidth{ 0.0 };
        std::optional<std::tuple<agent_dock::remote_projects::ProjectKey, std::wstring, std::wstring>> _activeRemoteSession;
        winrt::Windows::UI::Core::CoreCursor _previousCursor{ nullptr };
        winrt::Windows::UI::Xaml::FrameworkElement::SizeChanged_revoker _hostSizeChangedRevoker;
    };
}
namespace winrt::TerminalApp::factory_implementation
{
    BASIC_FACTORY(DockSidebar);
}

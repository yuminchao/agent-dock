// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
#include "pch.h"
#include "DockSidebar.h"
#include "DockTreeView.h"
#include "DockSidebarLayout.h"
#include "DockSidebar.g.cpp"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <json/json.h>
#include <shlobj.h>
namespace winrt::TerminalApp::implementation
{
    namespace
    {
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
        if(changed)
        {
            try
            {
                const auto path=SidebarWidthPath().parent_path()/L"appearance.json";
                std::filesystem::create_directories(path.parent_path());
                const auto temporary=path.wstring()+L".tmp";
                Json::Value value;value["theme"]=theme==Windows::UI::Xaml::ElementTheme::Light?"light":"dark";
                {std::ofstream output{temporary};output<<value;if(!output)throw std::runtime_error{"appearance write"};}
                THROW_IF_WIN32_BOOL_FALSE(MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH));
            } catch(...) { }
        }
        DarkThemeButton().IsChecked(theme==Windows::UI::Xaml::ElementTheme::Dark);
        LightThemeButton().IsChecked(theme==Windows::UI::Xaml::ElementTheme::Light);
        if(changed && ThemeSelectionChanged)ThemeSelectionChanged(theme);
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
        const auto reveal = [](const Windows::UI::Xaml::Controls::Grid& heading, const Windows::UI::Xaml::Controls::Button& button) {
            const auto hovered = std::make_shared<bool>(false);
            const auto update = [button, hovered] {
                const bool visible = *hovered || button.FocusState() != Windows::UI::Xaml::FocusState::Unfocused;
                button.Opacity(visible ? 1.0 : 0.0);
                button.IsHitTestVisible(visible);
            };
            button.Opacity(0); button.IsHitTestVisible(false);
            heading.PointerEntered([hovered, update](auto&&, auto&&) { *hovered = true; update(); });
            heading.PointerExited([hovered, update](auto&&, auto&&) { *hovered = false; update(); });
            button.GotFocus([update](auto&&, auto&&) { update(); });
            button.LostFocus([update](auto&&, auto&&) { update(); });
        };
        reveal(WorkspaceHeading(), AddWorkspaceButton());
        reveal(AgentHeading(), AddAgentButton());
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
            std::ifstream input{SidebarWidthPath().parent_path()/L"appearance.json"};
            Json::Value value; Json::CharReaderBuilder reader;
            if(input && Json::parseFromStream(reader,input,&value,nullptr) && value["theme"].isString())
            {
                if(value["theme"].asString()=="light") _preferredTheme=Windows::UI::Xaml::ElementTheme::Light;
                else if(value["theme"].asString()=="dark") _preferredTheme=Windows::UI::Xaml::ElementTheme::Dark;
            }
        } catch(...) { }
        if(_preferredTheme!=Windows::UI::Xaml::ElementTheme::Default)
            SettingsDialog().RequestedTheme(_preferredTheme);
        DarkThemeButton().IsChecked(_preferredTheme==Windows::UI::Xaml::ElementTheme::Dark);
        LightThemeButton().IsChecked(_preferredTheme==Windows::UI::Xaml::ElementTheme::Light);
        DarkThemeButton().Checked([weak=get_weak()](auto&&,auto&&){if(auto self=weak.get())self->SelectTheme(Windows::UI::Xaml::ElementTheme::Dark);});
        LightThemeButton().Checked([weak=get_weak()](auto&&,auto&&){if(auto self=weak.get())self->SelectTheme(Windows::UI::Xaml::ElementTheme::Light);});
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

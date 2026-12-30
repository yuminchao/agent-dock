#pragma once
#include "DockSessionState.h"
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Markup.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>
#include <winrt/Windows.UI.Xaml.Media.Animation.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Windows.UI.Core.h>
#include <chrono>
#include <algorithm>
#include <vector>
#include <memory>
#include <functional>

namespace agent_dock
{
    struct DockIconAnimation;
    struct DockIconHost
    {
        bool visible{true};
        std::vector<std::weak_ptr<DockIconAnimation>> animations;
        // 接收真实窗口可见性通知。Args: value: 宿主是否可见。Returns: 无。Raises: WinRT 错误。
        void SetVisible(bool value);
    };
    // 图标独占动画资源；卸载撤销外部事件，控件事件只持有弱控件引用。
    struct DockIconAnimation : std::enable_shared_from_this<DockIconAnimation>
    {
        winrt::weak_ref<winrt::Windows::UI::Xaml::Controls::Grid> icon;
        winrt::Windows::UI::Xaml::Media::Animation::Storyboard storyboard{nullptr};
        winrt::Windows::UI::Xaml::XamlRoot root{nullptr};
        winrt::Windows::UI::ViewManagement::UISettings settings;
        winrt::event_token rootToken{}, settingsToken{};
        std::function<bool()> animationsEnabled;
        std::shared_ptr<DockIconHost> host;
        bool loaded{}, running{};
        // 根据真实宿主可见性和系统偏好切换动画。Args: 无。Returns: 无。Raises: WinRT 错误。
        void Refresh()
        {
            auto view=icon.get();
            if(!view || view.Visibility()!=winrt::Windows::UI::Xaml::Visibility::Visible || !view.IsLoaded()) { Stop(); return; }
            const auto currentRoot=view.XamlRoot();
            bool visible=currentRoot && currentRoot.IsHostVisible() && (!host || host->visible);
            if(visible)
            {
                auto element=view.as<winrt::Windows::UI::Xaml::DependencyObject>();
                while(element)
                {
                    if(auto ui=element.try_as<winrt::Windows::UI::Xaml::UIElement>(); ui && ui.Visibility()!=winrt::Windows::UI::Xaml::Visibility::Visible) visible=false;
                    if(auto viewport=element.try_as<winrt::Windows::UI::Xaml::Controls::ScrollViewer>())
                    {
                        const auto bounds=view.TransformToVisual(viewport).TransformBounds({0,0,24,24});
                        visible=visible && bounds.Y+24>0 && bounds.Y<viewport.ActualHeight() && bounds.X+24>0 && bounds.X<viewport.ActualWidth();
                    }
                    element=winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetParent(element);
                }
                const auto bounds=view.TransformToVisual(currentRoot.Content()).TransformBounds({0,0,24,24});
                visible=visible && bounds.Y+24>0 && bounds.Y<currentRoot.Size().Height && bounds.X+24>0 && bounds.X<currentRoot.Size().Width;
            }
            if(!visible) { Stop(); return; }
            if(!loaded) { Load(); return; }
            const bool next=animationsEnabled ? animationsEnabled() : settings.AnimationsEnabled();
            if(next==running) return;
            running=next;
            if(next)
            {
            using namespace winrt::Windows::UI::Xaml;
            storyboard=Media::Animation::Storyboard{};
            Media::Animation::DoubleAnimation rotation;
            rotation.From(0.0);rotation.To(360.0);rotation.Duration(DurationHelper::FromTimeSpan(std::chrono::milliseconds(1100)));
            rotation.RepeatBehavior(Media::Animation::RepeatBehaviorHelper::Forever());
            Media::Animation::Storyboard::SetTarget(rotation,view.Children().GetAt(0).as<FrameworkElement>().RenderTransform());
            Media::Animation::Storyboard::SetTargetProperty(rotation,L"Angle");
            storyboard.Children().Append(rotation);
                storyboard.Begin();
            }
            else { storyboard.Stop(); storyboard=nullptr; }
        }
        // 撤销系统和宿主订阅并停止动画。Args: 无。Returns: 无。Raises: 无。
        void Stop() noexcept
        {
            try {
                if(storyboard) storyboard.Stop();
                storyboard=nullptr;
                running=false; loaded=false;
                if(root && rootToken.value) root.Changed(rootToken);
                if(settingsToken.value) settings.AnimationsEnabledChanged(settingsToken);
                rootToken={};settingsToken={};root=nullptr;
            } catch(...) {}
        }
        ~DockIconAnimation(){Stop();}
        // 注册当前宿主通知。Args: 无。Returns: 无。Raises: WinRT 错误。
        void Load()
        {
            Stop(); auto view=icon.get(); if(!view) return;
            root=view.XamlRoot();loaded=true;
            const auto weak=weak_from_this();
            rootToken=root.Changed([weak](auto&&,auto&&){if(auto self=weak.lock()) self->Refresh();});
            settingsToken=settings.AnimationsEnabledChanged([weak](auto&&,auto&&){
                if(auto self=weak.lock()) if(auto view=self->icon.get()) view.Dispatcher().RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Normal,[weak]{if(auto current=weak.lock()) current->Refresh();});
            });
            Refresh();
        }
    };

    inline void DockIconHost::SetVisible(bool value)
    {
        visible=value;
        std::erase_if(animations,[](const auto& entry){return entry.expired();});
        for(const auto& entry:animations) if(auto animation=entry.lock()) animation->Refresh();
    }

    // 从可信快照生成固定24 DIP槽及16 DIP形状，不从输出或焦点推断工作状态。
    // Args: session: 只读状态；preference: 可选系统偏好读取替身。Returns: 实际图标。Raises: XAML/WinRT 错误。
    inline winrt::Windows::UI::Xaml::Controls::Grid CreateDockSessionIcon(const SessionView& session, std::function<bool()> preference={}, std::shared_ptr<DockIconHost> host={})
    {
        using namespace winrt::Windows::UI::Xaml;
        const auto kind=ProjectIcon(session.status);
        std::wstring text, shape, color;
        switch(kind)
        {
        case SessionIcon::Inactive: text=session.status.phase==InstancePhase::Exited?L"已退出，点击恢复":L"未启动，点击打开";color=L"#808080";shape=LR"(<Ellipse Width="12" Height="12" StrokeThickness="2" Stroke="{ThemeResource StatusBrush}" />)";break;
        case SessionIcon::Starting: text=L"启动中";color=L"#6486A3";shape=LR"(<Ellipse Width="12" Height="12" StrokeThickness="2" StrokeDashArray="1,2" Stroke="{ThemeResource StatusBrush}" />)";break;
        case SessionIcon::Active: text=L"运行中";color=L"#249447";shape=LR"(<Ellipse Width="12" Height="12" Fill="{ThemeResource StatusBrush}" />)";break;
        case SessionIcon::Busy: text=L"工作中";color=L"#238AE6";shape=LR"(<Ellipse Width="12" Height="12" StrokeThickness="3" StrokeDashArray="3,2" Stroke="{ThemeResource StatusBrush}" />)";break;
        case SessionIcon::Closing: text=L"关闭中";color=L"#808080";shape=LR"(<Rectangle Width="12" Height="12" RadiusX="2" RadiusY="2" StrokeThickness="2" Stroke="{ThemeResource StatusBrush}" />)";break;
        case SessionIcon::Error: text=L"会话错误";color=L"#D73B3B";shape=LR"(<Path Width="12" Height="12" Stretch="Fill" Data="M 8,1 L 15,15 L 1,15 Z M 8,5 L 8,10 M 8,12 L 8,13" StrokeThickness="1.5" Stroke="{ThemeResource StatusBrush}" />)";break;
        }
        if(session.status.pendingPersistence) text+=L"；状态尚未保存";
        if(session.sourceError) text+=L"；"+session.sourceError->message;
        if(session.operationError) text+=L"；"+session.operationError->message;
        const std::wstring xaml=LR"(<Grid xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" Width="24" Height="24"><Grid.Resources><ResourceDictionary><ResourceDictionary.ThemeDictionaries><ResourceDictionary x:Key="Default"><SolidColorBrush x:Key="StatusBrush" Color=")"+color+LR"(" /></ResourceDictionary><ResourceDictionary x:Key="Light"><SolidColorBrush x:Key="StatusBrush" Color=")"+color+LR"(" /></ResourceDictionary><ResourceDictionary x:Key="HighContrast"><SolidColorBrush x:Key="StatusBrush" Color="{ThemeResource SystemColorWindowTextColor}" /></ResourceDictionary></ResourceDictionary.ThemeDictionaries></ResourceDictionary></Grid.Resources><Grid x:Name="StatusShape" Width="12" Height="12" RenderTransformOrigin="0.5,0.5"><Grid.RenderTransform><RotateTransform /></Grid.RenderTransform>)"+shape+L"</Grid></Grid>";
        const auto icon=Markup::XamlReader::Load(xaml).as<Controls::Grid>();
        Automation::AutomationProperties::SetName(icon,text);
        Controls::ToolTipService::SetToolTip(icon,winrt::box_value(text));
        if(kind==SessionIcon::Starting || kind==SessionIcon::Busy)
        {
            auto animation=std::make_shared<DockIconAnimation>();animation->icon=winrt::make_weak(icon);animation->animationsEnabled=std::move(preference);animation->host=host;
            if(host) { std::erase_if(host->animations,[](const auto& entry){return entry.expired();}); host->animations.push_back(animation); }
            icon.Loaded([animation](auto&&,auto&&){animation->Refresh();});
            icon.Unloaded([animation](auto&&,auto&&){animation->Stop();});
            icon.EffectiveViewportChanged([animation](auto&&,auto&&){animation->Refresh();});
            icon.RegisterPropertyChangedCallback(UIElement::VisibilityProperty(),
                [weak = std::weak_ptr<DockIconAnimation>{animation}](const DependencyObject&, const DependencyProperty&) {
                    if (const auto live = weak.lock()) live->Refresh();
                });
        }
        return icon;
    }

    // 创建用于样式 1 的 16x24 固定前导 Loading 槽位（外层常驻占位不挤动后续图标，内层 12x12 旋转环按需显隐并自动启停动画）。
    // Args: host 为共享动画宿主；active 控制内层旋转环初始可见与动画状态。Returns: 固定宽度的前导 Loading 槽位容器。Raises: XAML/WinRT 错误。
    inline winrt::Windows::UI::Xaml::Controls::Grid CreateDockSessionLoadingBadge(std::shared_ptr<DockIconHost> host = {}, bool active = false)
    {
        using namespace winrt::Windows::UI::Xaml;
        const auto slot = Markup::XamlReader::Load(LR"(
            <Grid xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
                  xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
                  Width="16" Height="24" IsHitTestVisible="False"
                  AutomationProperties.AutomationId="DockSessionBusyLoading">
                <Grid.Resources>
                    <ResourceDictionary>
                        <ResourceDictionary.ThemeDictionaries>
                            <ResourceDictionary x:Key="Default">
                                <SolidColorBrush x:Key="BusyBrush" Color="#FFFFFFFF" />
                                <SolidColorBrush x:Key="BusyTrackBrush" Color="#33FFFFFF" />
                            </ResourceDictionary>
                            <ResourceDictionary x:Key="Light">
                                <SolidColorBrush x:Key="BusyBrush" Color="#FF333333" />
                                <SolidColorBrush x:Key="BusyTrackBrush" Color="#26000000" />
                            </ResourceDictionary>
                            <ResourceDictionary x:Key="HighContrast">
                                <SolidColorBrush x:Key="BusyBrush" Color="{ThemeResource SystemColorWindowTextColor}" />
                                <SolidColorBrush x:Key="BusyTrackBrush" Color="Transparent" />
                            </ResourceDictionary>
                        </ResourceDictionary.ThemeDictionaries>
                    </ResourceDictionary>
                </Grid.Resources>
                <Grid Width="12" Height="12" HorizontalAlignment="Center" VerticalAlignment="Center"
                      AutomationProperties.AutomationId="DockSessionBusySpinner"
                      AutomationProperties.Name="工作中">
                    <Grid Width="13" Height="13" HorizontalAlignment="Center" VerticalAlignment="Center" RenderTransformOrigin="0.5,0.5">
                        <Grid.RenderTransform><RotateTransform /></Grid.RenderTransform>
                        <Viewbox Width="13" Height="13" Stretch="Uniform" IsHitTestVisible="False">
                            <Canvas Width="1024" Height="1024">
                                <Path
                                      Data="M876.864 782.592c3.264 0 6.272-3.2 6.272-6.656 0-3.456-3.008-6.592-6.272-6.592-3.264 0-6.272 3.2-6.272 6.592 0 3.456 3.008 6.656 6.272 6.656z m-140.544 153.344c2.304 2.432 5.568 3.84 8.768 3.84a12.16 12.16 0 0 0 8.832-3.84 13.76 13.76 0 0 0 0-18.56 12.224 12.224 0 0 0-8.832-3.84 12.16 12.16 0 0 0-8.768 3.84 13.696 13.696 0 0 0 0 18.56zM552.32 1018.24c3.456 3.648 8.32 5.76 13.184 5.76a18.368 18.368 0 0 0 13.184-5.76 20.608 20.608 0 0 0 0-27.968 18.368 18.368 0 0 0-13.184-5.824 18.368 18.368 0 0 0-13.184 5.76 20.608 20.608 0 0 0 0 28.032z m-198.336-5.76c4.608 4.8 11.072 7.68 17.6 7.68a24.448 24.448 0 0 0 17.536-7.68 27.456 27.456 0 0 0 0-37.248 24.448 24.448 0 0 0-17.536-7.68 24.448 24.448 0 0 0-17.6 7.68 27.52 27.52 0 0 0 0 37.184z m-175.68-91.84c5.76 6.08 13.824 9.6 21.952 9.6a30.592 30.592 0 0 0 22.016-9.6 34.368 34.368 0 0 0 0-46.592 30.592 30.592 0 0 0-22.016-9.6 30.592 30.592 0 0 0-21.952 9.6 34.368 34.368 0 0 0 0 46.592z m-121.152-159.36c6.912 7.36 16.64 11.648 26.368 11.648a36.736 36.736 0 0 0 26.432-11.584 41.28 41.28 0 0 0 0-55.936 36.736 36.736 0 0 0-26.432-11.584 36.8 36.8 0 0 0-26.368 11.52 41.28 41.28 0 0 0 0 56zM12.736 564.672a42.88 42.88 0 0 0 30.784 13.44 42.88 42.88 0 0 0 30.784-13.44 48.128 48.128 0 0 0 0-65.216 42.88 42.88 0 0 0-30.72-13.44 42.88 42.88 0 0 0-30.848 13.44 48.128 48.128 0 0 0 0 65.216z m39.808-195.392a48.96 48.96 0 0 0 35.2 15.36 48.96 48.96 0 0 0 35.2-15.36 54.976 54.976 0 0 0 0-74.56 48.96 48.96 0 0 0-35.2-15.424 48.96 48.96 0 0 0-35.2 15.424 54.976 54.976 0 0 0 0 74.56zM168.32 212.48c10.368 11.008 24.96 17.408 39.68 17.408 14.592 0 29.184-6.4 39.552-17.408a61.888 61.888 0 0 0 0-83.84 55.104 55.104 0 0 0-39.616-17.408c-14.656 0-29.248 6.4-39.616 17.408a61.888 61.888 0 0 0 0 83.84zM337.344 124.8c11.52 12.16 27.712 19.264 43.968 19.264 16.256 0 32.448-7.04 43.968-19.264a68.672 68.672 0 0 0 0-93.184 61.248 61.248 0 0 0-43.968-19.264 61.248 61.248 0 0 0-43.968 19.264 68.736 68.736 0 0 0 0 93.184z m189.632-1.088c12.672 13.44 30.528 21.248 48.448 21.248s35.712-7.808 48.384-21.248a75.584 75.584 0 0 0 0-102.464A67.392 67.392 0 0 0 575.36 0c-17.92 0-35.776 7.808-48.448 21.248a75.584 75.584 0 0 0 0 102.464z m173.824 86.592c13.824 14.592 33.28 23.104 52.736 23.104 19.584 0 39.04-8.512 52.8-23.104a82.432 82.432 0 0 0 0-111.744 73.472 73.472 0 0 0-52.8-23.168c-19.52 0-38.912 8.512-52.736 23.168a82.432 82.432 0 0 0 0 111.744z m124.032 158.528c14.976 15.872 36.032 25.088 57.216 25.088 21.12 0 42.24-9.216 57.152-25.088a89.344 89.344 0 0 0 0-121.088 79.616 79.616 0 0 0-57.152-25.088c-21.184 0-42.24 9.216-57.216 25.088a89.344 89.344 0 0 0 0 121.088z m50.432 204.032c16.128 17.088 38.784 27.008 61.632 27.008 22.784 0 45.44-9.92 61.568-27.008a96.256 96.256 0 0 0 0-130.432 85.76 85.76 0 0 0-61.568-27.072c-22.848 0-45.44 9.984-61.632 27.072a96.192 96.192 0 0 0 0 130.432z" />
                            </Canvas>
                        </Viewbox>
                    </Grid>
                </Grid>
            </Grid>)").as<Controls::Grid>();
        const auto spinner = slot.Children().GetAt(0).as<Controls::Grid>();
        spinner.Visibility(active ? Visibility::Visible : Visibility::Collapsed);
        const auto syncLoadingBrush = [](const FrameworkElement& host) {
            const auto grid = host.try_as<Controls::Grid>();
            if (!grid || grid.Children().Size() == 0) return;
            const auto inner = grid.Children().GetAt(0).try_as<Controls::Grid>();
            if (!inner || inner.Children().Size() == 0) return;
            const auto rotor = inner.Children().GetAt(0).try_as<Controls::Grid>();
            if (!rotor || rotor.Children().Size() == 0) return;
            const auto vb = rotor.Children().GetAt(0).try_as<Controls::Viewbox>();
            if (!vb) return;
            const auto canvas = vb.Child().try_as<Controls::Canvas>();
            if (!canvas) return;
            winrt::Windows::UI::Color color{ 0xFF, 0xFF, 0xFF, 0xFF };
            bool highContrast = false;
            try
            {
                highContrast = winrt::Windows::UI::ViewManagement::AccessibilitySettings{}.HighContrast();
                if (highContrast)
                {
                    color = winrt::Windows::UI::ViewManagement::UISettings{}.GetColorValue(
                        winrt::Windows::UI::ViewManagement::UIColorType::Foreground);
                }
            }
            catch (...) {}
            if (!highContrast)
            {
                const bool light = host.ActualTheme() == ElementTheme::Light;
                color = light
                    ? winrt::Windows::UI::Color{ 0xFF, 0x33, 0x33, 0x33 }
                    : winrt::Windows::UI::Color{ 0xFF, 0xFF, 0xFF, 0xFF };
            }
            const Media::SolidColorBrush brush{ color };
            for (const auto& child : canvas.Children())
            {
                if (const auto path = child.try_as<Shapes::Path>()) path.Fill(brush);
            }
        };
        syncLoadingBrush(slot);
        slot.Loaded([syncLoadingBrush](const winrt::Windows::Foundation::IInspectable& sender, auto&&) {
            if (const auto live = sender.try_as<FrameworkElement>()) syncLoadingBrush(live);
        });
        slot.ActualThemeChanged([syncLoadingBrush](const FrameworkElement& sender, auto&&) {
            syncLoadingBrush(sender);
        });
        auto animation = std::make_shared<DockIconAnimation>();
        animation->icon = winrt::make_weak(spinner);
        animation->host = std::move(host);
        if (animation->host)
        {
            std::erase_if(animation->host->animations, [](const auto& entry) { return entry.expired(); });
            animation->host->animations.push_back(animation);
        }
        spinner.Loaded([animation](auto&&, auto&&) { animation->Refresh(); });
        spinner.Unloaded([animation](auto&&, auto&&) { animation->Stop(); });
        spinner.EffectiveViewportChanged([animation](auto&&, auto&&) { animation->Refresh(); });
        spinner.RegisterPropertyChangedCallback(UIElement::VisibilityProperty(),
            [weak = std::weak_ptr<DockIconAnimation>{animation}](const DependencyObject&, const DependencyProperty&) {
                if (const auto live = weak.lock()) live->Refresh();
            });
        return slot;
    }

    // 替换生产导航标题的整个前导区域，并为活跃会话在右侧挂载悬停可见的快速关闭按钮。
    // Args: header: 实际标题；session: 只读状态；host: 共享动画宿主；onClose: 可选关闭回调；leadingIcon: 可选自定义前导图标；busy: 是否显示样式 1 前导 Loading 指示器。
    // Returns: 无。Raises: WinRT 错误。
    inline void SetDockSessionHeader(const winrt::Windows::UI::Xaml::Controls::UserControl& header, const SessionView& session, std::shared_ptr<DockIconHost> host = {}, std::function<void()> onClose = {}, winrt::Windows::UI::Xaml::FrameworkElement leadingIcon = nullptr, bool busy = false)
    {
        using namespace winrt::Windows::UI::Xaml;
        const auto grid = header.Content().as<Controls::Grid>();
        const auto left = grid.Children().GetAt(0).as<Controls::StackPanel>();
        left.Children().Clear();
        if (leadingIcon)
        {
            left.Children().Append(CreateDockSessionLoadingBadge(std::move(host), busy));
            left.Children().Append(leadingIcon);
        }
        else
        {
            left.Children().Append(CreateDockSessionIcon(session, {}, std::move(host)).as<FrameworkElement>());
        }
        const auto icon = leadingIcon ? leadingIcon : left.Children().GetAt(0).as<FrameworkElement>();
        header.BorderThickness({ 2, 0, 0, 0 });
        const std::wstring iconLabel{ Automation::AutomationProperties::GetName(icon) };
        std::wstring headerLabel = iconLabel.empty() ? session.name : (session.name + L"，" + iconLabel);
        if (busy) headerLabel += L"，工作中";
        Automation::AutomationProperties::SetName(header, headerLabel);
        Controls::ToolTipService::SetToolTip(header, Controls::ToolTipService::GetToolTip(icon));
        const bool showClose = onClose &&
            (session.status.phase == InstancePhase::Running ||
             session.status.phase == InstancePhase::Opening ||
             session.status.phase == InstancePhase::Closing);
        if (showClose)
        {
            const auto closeCol = grid.ColumnDefinitions().Size();
            Controls::ColumnDefinition column;
            column.Width(GridLengthHelper::FromPixels(24));
            grid.ColumnDefinitions().Append(column);
            const auto closeButton = Markup::XamlReader::Load(LR"(
                <Button xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
                        Width="24" Height="24" MinWidth="24" MinHeight="24" Padding="0" BorderThickness="0"
                        Background="Transparent" CornerRadius="4" HorizontalAlignment="Right" VerticalAlignment="Center"
                        HorizontalContentAlignment="Center" VerticalContentAlignment="Center"
                        Opacity="0" IsHitTestVisible="False"
                        AutomationProperties.AutomationId="DockSessionCloseButton"
                        AutomationProperties.Name="结束此会话">
                    <Viewbox Width="16" Height="16" HorizontalAlignment="Center" VerticalAlignment="Center" FlowDirection="LeftToRight" IsHitTestVisible="False">
                        <Canvas Width="1024" Height="1024">
                            <Canvas.RenderTransform><CompositeTransform ScaleX="0.875" ScaleY="0.875" TranslateX="64" TranslateY="64"/></Canvas.RenderTransform>
                            <Path Data="F1 M572.330667 512l265.130666-265.130667a42.666667 42.666667 0 1 0-60.330666-60.330666L512 451.669333 246.869333 186.538667a42.666667 42.666667 0 1 0-60.330666 60.330666L451.669333 512 186.538667 777.130667a42.666667 42.666667 0 1 0 60.330666 60.330666L512 572.330667l265.130667 265.130666a42.666667 42.666667 0 1 0 60.330666-60.330666L572.330667 512z"/>
                        </Canvas>
                    </Viewbox>
                </Button>)").as<Controls::Button>();
            Controls::ToolTipService::SetToolTip(closeButton, winrt::box_value(L"结束此会话"));
            closeButton.IsEnabled(session.status.phase != InstancePhase::Closing);
            const auto syncCloseBrush = [](const Controls::Button& btn) {
                const auto vb = btn.Content().try_as<Controls::Viewbox>();
                if (!vb) return;
                const auto canvas = vb.Child().try_as<Controls::Canvas>();
                if (!canvas) return;
                winrt::Windows::UI::Color color{ 0xFF, 0xF2, 0xF2, 0xF2 };
                bool highContrast = false;
                try
                {
                    highContrast = winrt::Windows::UI::ViewManagement::AccessibilitySettings{}.HighContrast();
                    if (highContrast)
                    {
                        color = winrt::Windows::UI::ViewManagement::UISettings{}.GetColorValue(
                            winrt::Windows::UI::ViewManagement::UIColorType::Foreground);
                    }
                }
                catch (...) {}
                if (!highContrast)
                {
                    const bool light = btn.ActualTheme() == ElementTheme::Light;
                    color = light
                        ? winrt::Windows::UI::Color{ 0xFF, 0x1A, 0x1A, 0x1A }
                        : winrt::Windows::UI::Color{ 0xFF, 0xF2, 0xF2, 0xF2 };
                }
                const Media::SolidColorBrush brush{ color };
                for (const auto& child : canvas.Children())
                {
                    if (const auto path = child.try_as<Shapes::Path>()) path.Fill(brush);
                }
            };
            syncCloseBrush(closeButton);
            closeButton.Loaded([syncCloseBrush](const winrt::Windows::Foundation::IInspectable& sender, auto&&) {
                if (const auto live = sender.try_as<Controls::Button>()) syncCloseBrush(live);
            });
            closeButton.ActualThemeChanged([syncCloseBrush](const FrameworkElement& sender, auto&&) {
                if (const auto live = sender.try_as<Controls::Button>()) syncCloseBrush(live);
            });
            const auto setVisible = [weakButton = winrt::make_weak(closeButton)](bool visible) {
                if (const auto button = weakButton.get())
                {
                    button.Opacity(visible ? 1.0 : 0.0);
                    button.IsHitTestVisible(visible);
                }
            };
            header.PointerEntered([setVisible](auto&&, auto&&) { setVisible(true); });
            header.PointerExited([setVisible](auto&&, auto&&) { setVisible(false); });
            closeButton.GotFocus([setVisible](auto&&, auto&&) { setVisible(true); });
            closeButton.LostFocus([setVisible](auto&&, auto&&) { setVisible(false); });
            closeButton.PointerPressed([](auto&&, const Input::PointerRoutedEventArgs& args) { args.Handled(true); });
            closeButton.Click([onClose = std::move(onClose)](auto&&, auto&&) { onClose(); });
            Controls::Grid::SetColumn(closeButton, static_cast<int>(closeCol));
            grid.Children().Append(closeButton);
        }
    }
}

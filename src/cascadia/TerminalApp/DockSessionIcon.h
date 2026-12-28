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
                    <Grid Width="12" Height="12" HorizontalAlignment="Center" VerticalAlignment="Center" RenderTransformOrigin="0.5,0.5">
                        <Grid.RenderTransform><RotateTransform /></Grid.RenderTransform>
                        <Ellipse Width="12" Height="12" StrokeThickness="1.8" Stroke="{ThemeResource BusyTrackBrush}" />
                        <Path Width="12" Height="12" StrokeThickness="1.8" Stroke="{ThemeResource BusyBrush}"
                              StrokeStartLineCap="Round" StrokeEndLineCap="Round"
                              Data="M 6,1 A 5,5 0 1 1 1,6" />
                    </Grid>
                </Grid>
            </Grid>)").as<Controls::Grid>();
        const auto spinner = slot.Children().GetAt(0).as<Controls::Grid>();
        spinner.Visibility(active ? Visibility::Visible : Visibility::Collapsed);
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
                            <Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="F1 M572.330667 512l265.130666-265.130667a42.666667 42.666667 0 1 0-60.330666-60.330666L512 451.669333 246.869333 186.538667a42.666667 42.666667 0 1 0-60.330666 60.330666L451.669333 512 186.538667 777.130667a42.666667 42.666667 0 1 0 60.330666 60.330666L512 572.330667l265.130667 265.130666a42.666667 42.666667 0 1 0 60.330666-60.330666L572.330667 512z"/>
                        </Canvas>
                    </Viewbox>
                </Button>)").as<Controls::Button>();
            Controls::ToolTipService::SetToolTip(closeButton, winrt::box_value(L"结束此会话"));
            closeButton.IsEnabled(session.status.phase != InstancePhase::Closing);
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

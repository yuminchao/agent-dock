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
            const auto currentRoot=view ? view.XamlRoot() : winrt::Windows::UI::Xaml::XamlRoot{nullptr};
            bool visible=view && view.IsLoaded() && currentRoot && currentRoot.IsHostVisible() && (!host || host->visible);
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
            rotation.From(0.0);rotation.To(360.0);rotation.Duration(DurationHelper::FromTimeSpan(std::chrono::seconds(2)));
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
            icon.Loaded([animation](auto&&,auto&&){animation->Load();});
            icon.Unloaded([animation](auto&&,auto&&){animation->Stop();});
            icon.LayoutUpdated([animation](auto&&,auto&&){animation->Refresh();});
            icon.EffectiveViewportChanged([animation](auto&&,auto&&){animation->Refresh();});
        }
        return icon;
    }

    // 替换生产导航标题的整个前导区域，原生标题/重命名控件保持同一实例。
    // Args: header: 实际标题；session: 只读状态。Returns: 无。Raises: WinRT 错误。
    inline void SetDockSessionHeader(const winrt::Windows::UI::Xaml::Controls::UserControl& header,const SessionView& session, std::shared_ptr<DockIconHost> host={})
    {
        using namespace winrt::Windows::UI::Xaml;
        const auto grid=header.Content().as<Controls::Grid>();
        const auto left=grid.Children().GetAt(0).as<Controls::StackPanel>();
        left.Children().Clear();
        auto icon=CreateDockSessionIcon(session,{},std::move(host));left.Children().Append(icon);
        header.BorderThickness({2,0,0,0});
        Automation::AutomationProperties::SetName(header,session.name+L"，"+std::wstring{Automation::AutomationProperties::GetName(icon)});
        Controls::ToolTipService::SetToolTip(header,Controls::ToolTipService::GetToolTip(icon));
    }
}

#pragma once
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Markup.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <functional>
#include <algorithm>
#include <memory>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>
#include <winrt/Windows.UI.Xaml.Data.h>
#include <winrt/Windows.UI.Xaml.Interop.h>
#include <winrt/Windows.System.h>
#include "DockLabels.h"

namespace agent_dock
{
    // 识别使用文件夹标题的分组行。
    // Args: content 为树节点内容。Returns: 是否为文件夹分组。Raises: WinRT 错误。
    inline bool IsDockFolderHeader(const winrt::Windows::Foundation::IInspectable& content)
    {
        using namespace winrt::Windows::UI::Xaml;
        const auto row = content.try_as<Controls::Grid>();
        return row && Automation::AutomationProperties::GetAutomationId(row) == L"DockFolderHeader";
    }
    // 将原生层级缩进压缩为每层 12 DIP，保留模板的选择和焦点布局。
    // Args: value 为原生缩进。Returns: 紧凑缩进。Raises: WinRT 类型错误。
    struct DockIndentConverter : winrt::implements<DockIndentConverter,winrt::Windows::UI::Xaml::Data::IValueConverter>
    {
        winrt::Windows::Foundation::IInspectable Convert(const winrt::Windows::Foundation::IInspectable& value,const winrt::Windows::UI::Xaml::Interop::TypeName&,const winrt::Windows::Foundation::IInspectable& parameter,const winrt::hstring&)
        {
            auto padding=winrt::unbox_value<winrt::Windows::UI::Xaml::Thickness>(value);padding.Left*=12.0/16.0;if(parameter && winrt::unbox_value<bool>(parameter))padding.Left=(std::max)(0.0,padding.Left-8.0);return winrt::box_value(padding);
        }
        winrt::Windows::Foundation::IInspectable ConvertBack(const winrt::Windows::Foundation::IInspectable&,const winrt::Windows::UI::Xaml::Interop::TypeName&,const winrt::Windows::Foundation::IInspectable&,const winrt::hstring&){return winrt::Windows::UI::Xaml::DependencyProperty::UnsetValue();}
    };

    // 在树项外层绘制选中态。Args: item: 已实现的树项；selected: 是否选中。Returns: 无。Raises: XAML 错误。
    inline void PaintDockSessionRow(const winrt::Microsoft::UI::Xaml::Controls::TreeViewItem& item, bool selected)
    {
        using namespace winrt::Windows::UI::Xaml;
        if (!item || !Media::VisualTreeHelper::GetChildrenCount(item)) return;
        const auto root = Media::VisualTreeHelper::GetChild(item, 0).try_as<Controls::Grid>();
        if (!root) return;
        Controls::Grid highlight{ nullptr };
        const auto children = root.Children();
        if (children.Size() && Automation::AutomationProperties::GetAutomationId(children.GetAt(0)) == L"DockSessionRowHighlight")
            highlight = children.GetAt(0).try_as<Controls::Grid>();
        if (!highlight && selected)
        {
            highlight = Markup::XamlReader::Load(LR"(
                <Grid xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
                      AutomationProperties.AutomationId="DockSessionRowHighlight" IsHitTestVisible="False"
                      Background="{ThemeResource SystemControlHighlightListAccentLowBrush}">
                    <Border Width="2" HorizontalAlignment="Left" AutomationProperties.AutomationId="DockSelectionBar"
                            Background="{ThemeResource SystemControlHighlightAccentBrush}" />
                </Grid>)").as<Controls::Grid>();
            Controls::Grid::SetRowSpan(highlight, (std::max)(1, static_cast<int32_t>(root.RowDefinitions().Size())));
            Controls::Grid::SetColumnSpan(highlight, (std::max)(1, static_cast<int32_t>(root.ColumnDefinitions().Size())));
            children.InsertAt(0, highlight);
        }
        if (highlight)
        {
            const auto visibility = selected ? Visibility::Visible : Visibility::Collapsed;
            if (highlight.Visibility() != visibility) highlight.Visibility(visibility);
        }
    }

    // 从树控件的当前容器映射填充行内容，避免回收时沿用前一行的数据上下文。
    // Args: tree: 使用 RootNodes 的侧栏树。Returns: 无。Raises: XAML 模板解析或 WinRT 错误。
    inline void InitializeDockTreeContent(const winrt::Microsoft::UI::Xaml::Controls::TreeView& tree)
    {
        // 原生外层保留间距；内层 Padding 被模板当作 Margin，保持零以免重复挤压 24 DIP 标题。
        tree.Resources().Insert(winrt::box_value(L"TreeViewItemPresenterMargin"),winrt::box_value(winrt::Windows::UI::Xaml::Thickness{0,0,0,0}));
        tree.Resources().Insert(winrt::box_value(L"TreeViewItemPresenterPadding"),winrt::box_value(winrt::Windows::UI::Xaml::Thickness{0,2,0,2}));
        tree.SelectionMode(winrt::Microsoft::UI::Xaml::Controls::TreeViewSelectionMode::None);
        tree.CanDragItems(false);
        tree.CanReorderItems(false);
        tree.ItemTemplate(winrt::Windows::UI::Xaml::Markup::XamlReader::Load(
            LR"(<DataTemplate xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"><ContentControl Tag="DockTreeRowContent" HorizontalAlignment="Stretch" HorizontalContentAlignment="Stretch" IsTabStop="False" /></DataTemplate>)")
            .as<winrt::Windows::UI::Xaml::DataTemplate>());
            // 行移动时先从旧容器卸下内容，再挂到当前容器，避免同一 XAML 对象同时有两个父项。
            tree.LayoutUpdated([weak=winrt::make_weak(tree)](auto&&,auto&&) {
                if(const auto live=weak.get())
                {
                    using namespace winrt::Windows::UI::Xaml;
                    using winrt::Windows::Foundation::IInspectable;
                    std::vector<std::pair<Controls::ContentControl, IInspectable>> changedRows;
                    const auto findRow = [](auto&& self, const DependencyObject& element) -> Controls::ContentControl {
                        if (const auto host = element.try_as<Controls::ContentControl>(); host &&
                            winrt::unbox_value_or<winrt::hstring>(host.Tag(), L"") == L"DockTreeRowContent")
                            return host;
                        for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(element); ++i)
                            if (const auto host = self(self, Media::VisualTreeHelper::GetChild(element, i))) return host;
                        return nullptr;
                    };
                    std::function<void(DependencyObject)> visit=[&](DependencyObject element) {
                        if(const auto item=element.try_as<winrt::Microsoft::UI::Xaml::Controls::TreeViewItem>())
                        {
                            const auto node = live.NodeFromContainer(item);
                            const auto value = node ? node.Content() : nullptr;
                            if (const auto host = findRow(findRow, item); host && host.Content() != value)
                                changedRows.emplace_back(host, value);
                            const auto content = value.try_as<DependencyObject>();
                            PaintDockSessionRow(item, content && Automation::AutomationProperties::GetItemStatus(content) == L"已选中");
                            if(Media::VisualTreeHelper::GetChildrenCount(item))
                            {
                                const auto root=Media::VisualTreeHelper::GetChild(item,0).try_as<FrameworkElement>();
                                if(const auto grid=root?root.FindName(L"MultiSelectGrid").try_as<Controls::Grid>():nullptr)
                                {
                                    if(!node)return;
                                    const bool folderHeader=IsDockFolderHeader(node.Content());
                                    const bool expandable=node.HasChildren() || node.HasUnrealizedChildren();
                                    const int32_t kind=(folderHeader?1:node.Depth()>0?2:3)+(expandable?4:0);
                                    if(grid.Tag() && winrt::unbox_value<int32_t>(grid.Tag())==kind)return;
                                    Data::Binding binding;binding.ConverterParameter(winrt::box_value(!folderHeader && node.Depth()>0));binding.Source(item.TreeViewItemTemplateSettings());binding.Path(PropertyPath{L"Indentation"});binding.Converter(winrt::make<DockIndentConverter>());
                                    grid.SetBinding(Controls::Grid::PaddingProperty(),binding);grid.Tag(winrt::box_value(kind));
                                    if(const auto chevron=root.FindName(L"ExpandCollapseChevron").try_as<Controls::Grid>())
                                    {
                                        chevron.Padding({2,0,2,0});
                                        if(folderHeader){chevron.Width(0);chevron.Padding({0,0,0,0});chevron.Opacity(0);}
                                        else {chevron.ClearValue(FrameworkElement::WidthProperty());chevron.Opacity(expandable?1:0);}
                                    }
                                }
                            }
                        }
                        for(int i=0;i<Media::VisualTreeHelper::GetChildrenCount(element);++i)visit(Media::VisualTreeHelper::GetChild(element,i));
                    };visit(live);
                    for (const auto& [host, value] : changedRows) host.Content(nullptr);
                    for (const auto& [host, value] : changedRows) host.Content(value);
                }
            });
        tree.ItemContainerStyle(winrt::Windows::UI::Xaml::Markup::XamlReader::Load(
            LR"(<Style xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" xmlns:mux="using:Microsoft.UI.Xaml.Controls" TargetType="mux:TreeViewItem"><Setter Property="HorizontalContentAlignment" Value="Stretch" /><Setter Property="MinHeight" Value="28" /><Setter Property="Height" Value="28" /><Setter Property="Padding" Value="0" /><Setter Property="Margin" Value="0" /></Style>)")
            .as<winrt::Windows::UI::Xaml::Style>());
    }

    // 创建项目和终端分组共用的文件夹图标。
    // Args: 无。Returns: 文件夹视图。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::Viewbox CreateDockFolderIcon()
    {
        using namespace winrt::Windows::UI::Xaml;
        return Markup::XamlReader::Load(LR"(<Viewbox xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="16" Height="16" HorizontalAlignment="Left" IsHitTestVisible="False"><Canvas Width="1024" Height="1024"><Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M895.8 592.1a32.2 32.1 0 1 0 64.4 0 32.2 32.1 0 1 0-64.4 0Z"/><Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M928 687.9c-17.8 0-32.2 14.4-32.2 32.1v80.7c0 35.3-28.7 64-64 64H192.5c-35.3 0-64-28.7-64-64V225c0-35.3 28.7-64 64-64H415l82.7 143.3c6.6 11.4 19.2 17.2 31.5 15.8h302.5c35.3 0 64 28.7 64 64v80c0 17.7 14.4 32.1 32.2 32.1s32.2-14.4 32.2-32.1c0-0.8 0-1.6-0.1-2.4v-77.5C960 329 925.1 282 876.1 264v-1c0-68.2-55.8-124-124-124H476.2l-14.8-25.7c-7.4-12.9-18-16.2-27.3-16l-0.1-0.1H192.1c-70.7 0-128 57.3-128 128v574.1c0 70.7 57.3 128 128 128h640c70.7 0 128-57.3 128-128v-76.9c0.1-0.8 0.1-1.6 0.1-2.4 0-17.7-14.4-32.1-32.2-32.1zM747.1 202.8c31.6 0 58 23.2 63.1 53.4H543.9l-30.8-53.4h234z"/></Canvas></Viewbox>)").as<Controls::Viewbox>();
    }

    // 根据上传 SVG 的路径创建适配主题的 Agent 聊天图标。
    // Args: 无。Returns: 聊天图标视图。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::Viewbox CreateDockChatIcon()
    {
        using namespace winrt::Windows::UI::Xaml;
        return Markup::XamlReader::Load(LR"(<Viewbox xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="16" Height="16" HorizontalAlignment="Left" IsHitTestVisible="False"><Canvas Width="1024" Height="1024"><Canvas.RenderTransform><CompositeTransform ScaleX="0.875" ScaleY="0.875" TranslateX="64" TranslateY="64"/></Canvas.RenderTransform><Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M381.7 985.3c-10.2 0-20.4-3.9-28.3-11.7-15.6-15.6-15.6-40.9 0-56.5L496 774.5c39-39 90.9-60.5 146.1-60.5h136.2c91.4 0 165.7-74.3 165.8-165.7V284.4c0-91.4-74.4-165.8-165.8-165.8H245.7c-91.4 0-165.8 74.4-165.8 165.8v263.9c0 91.4 74.4 165.7 165.8 165.7h74.4c22.1 0 40 17.9 40 40s-17.9 40-40 40h-74.4C110.2 793.9 0 683.7 0 548.3V284.4C0 148.9 110.2 38.7 245.7 38.7h532.6c135.5 0 245.7 110.2 245.7 245.7v263.9C1024 683.8 913.8 794 778.3 794H642.2c-33.8 0-65.7 13.2-89.6 37.1L410 973.6c-7.8 7.8-18 11.7-28.3 11.7z"/><Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M322.965 425.019m-50.6 0a50.6 50.6 0 1 0 101.2 0 50.6 50.6 0 1 0-101.2 0Z"/><Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M512.065 425.019m-50.6 0a50.6 50.6 0 1 0 101.2 0 50.6 50.6 0 1 0-101.2 0Z"/><Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M701.165 425.019m-50.6 0a50.6 50.6 0 1 0 101.2 0 50.6 50.6 0 1 0-101.2 0Z"/></Canvas></Viewbox>)").as<Controls::Viewbox>();
    }

    // 使用提供的编辑 SVG 路径创建随主题配色的按钮图标。
    // Args: 无。Returns: 编辑图标。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::Viewbox CreateDockEditIcon()
    {
        using namespace winrt::Windows::UI::Xaml;
        return Markup::XamlReader::Load(LR"(<Viewbox xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="16" Height="16" HorizontalAlignment="Center" VerticalAlignment="Center" IsHitTestVisible="False"><Canvas Width="1024" Height="1024"><Canvas.RenderTransform><CompositeTransform ScaleX="0.875" ScaleY="0.875" TranslateX="64" TranslateY="64"/></Canvas.RenderTransform><Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M894.077526 903.008784c0 31.839794-25.471835 57.311629-63.679588 57.311629L123.554516 960.320412C91.714722 960.320412 66.242887 934.848577 66.242887 903.008784L66.242887 196.165361c0-31.839794 25.471835-63.679588 57.311629-63.679588L639.359175 132.485773 639.359175 68.806186 123.554516 68.806186C59.874928 68.806186 2.563299 126.117815 2.563299 196.165361l0 706.843422C2.563299 966.688371 59.874928 1024 123.554516 1024L830.397938 1024c70.047546 0 127.359175-57.311629 127.359175-120.991216L957.757113 387.204124l-63.679588 0L894.077526 903.008784z"/><Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M1002.332825 68.806186l-44.575711-44.575711C938.653237 5.126598 925.917319-7.609319 913.181402 5.126598L894.077526 30.598433 995.964866 132.485773l19.103876-19.103876C1027.80466 94.278021 1015.068742 81.542103 1002.332825 68.806186z"/><Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M378.272866 540.035134 365.536948 552.771052 333.697155 692.866144 467.424289 661.026351 480.160206 641.922474 964.125072 164.325567 855.869773 62.438227Z"/></Canvas></Viewbox>)").as<Controls::Viewbox>();
    }

    // 使用用户提供的终端 SVG 创建与文件夹等尺寸、等占位的主题图标。
    // Args: 无。Returns: 终端图标。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::Viewbox CreateDockTerminalIcon()
    {
        using namespace winrt::Windows::UI::Xaml;
        return Markup::XamlReader::Load(LR"(<Viewbox xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="16" Height="16" HorizontalAlignment="Left" IsHitTestVisible="False" AutomationProperties.AutomationId="DockTerminalSvg"><Canvas Width="1024" Height="1024"><Canvas.RenderTransform><CompositeTransform ScaleX="0.875" ScaleY="0.875" TranslateX="64" TranslateY="64"/></Canvas.RenderTransform><Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M992 832h-960C14.933333 832 0 817.066667 0 800v-704C0 78.933333 14.933333 64 32 64h960c17.066667 0 32 14.933333 32 32v704c0 17.066667-14.933333 32-32 32zM64 768h896V128H64v640zM864 960h-704c-17.066667 0-32-14.933333-32-32S142.933333 896 160 896h704c17.066667 0 32 14.933333 32 32s-14.933333 32-32 32z"/><Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M661.333333 452.266667c-17.066667-6.4-23.466667 0-14.933333 14.933333L746.666667 686.933333c6.4 17.066667 17.066667 14.933333 19.2-2.133333l19.2-91.733333 91.733333-19.2c17.066667-4.266667 19.2-12.8 2.133333-19.2L661.333333 452.266667z"/></Canvas></Viewbox>)").as<Controls::Viewbox>();
    }

    inline constexpr wchar_t DockPinPath[] = L"M215.210667 465.92l243.968 170.88 209.066666 146.346667a277.376 277.376 0 0 0 7.978667-267.861334l-11.733333-22.912 182.741333-260.992-174.762667-122.368-182.741333 260.992-25.514667-3.157333a277.376 277.376 0 0 0-249.002666 99.114667z m219.52 205.824l-232.533334 332.032a21.333333 21.333333 0 1 1-34.901333-24.448L399.786667 647.253333l-297.088-208.042666a21.333333 21.333333 0 1 1 24.448-34.944l53.034666 37.12a320.042667 320.042667 0 0 1 289.365334-116.906667l167.978666-239.957333-52.394666-36.693334a21.333333 21.333333 0 0 1 24.448-34.986666l349.525333 244.736a21.333333 21.333333 0 1 1-24.490667 34.986666l-52.437333-36.736-167.978667 239.914667a320.042667 320.042667 0 0 1-10.922666 311.893333l52.992 37.12a21.333333 21.333333 0 1 1-24.448 34.986667l-297.088-208.042667z";

    // 从用户提供的 SVG 创建菜单图标。Returns: 继承菜单前景色的图标。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::PathIcon CreateDockPinMenuIcon()
    {
        using namespace winrt::Windows::UI::Xaml;
        return Markup::XamlReader::Load(std::wstring{ LR"(<PathIcon xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="16" Height="16" FlowDirection="LeftToRight" Data=")"} + DockPinPath + LR"("/>)").as<Controls::PathIcon>();
    }

    // 在现有列后追加右对齐的固定图标。Args: row: 项目行。Raises: XAML 或 WinRT 错误。
    inline void AppendDockWorkspacePin(const winrt::Windows::UI::Xaml::Controls::Grid& row)
    {
        using namespace winrt::Windows::UI::Xaml;
        using namespace winrt::Windows::UI::Xaml::Controls;
        const auto column = row.ColumnDefinitions().Size();
        ColumnDefinition pinColumn;
        pinColumn.Width(GridLengthHelper::FromPixels(24));
        row.ColumnDefinitions().Append(pinColumn);
        const auto pin = Markup::XamlReader::Load(
            std::wstring{ LR"(<Viewbox xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="14" Height="14" FlowDirection="LeftToRight"><Canvas Width="1024" Height="1024"><Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data=")" }
            + DockPinPath + LR"("/></Canvas></Viewbox>)").as<Viewbox>();
        pin.HorizontalAlignment(HorizontalAlignment::Right);
        pin.VerticalAlignment(VerticalAlignment::Center);
        pin.IsHitTestVisible(false);
        Automation::AutomationProperties::SetAutomationId(pin, L"DockWorkspacePin");
        Grid::SetColumn(pin, static_cast<int>(column));
        row.Children().Append(pin);
    }

    enum class DockHeaderIcon { Folder, Terminal, Chat };

    // 创建分组标题，保持相同的图标占位和文字对齐。
    // Args: name 为显示名称，icon 为图标类型，pinned 控制是否显示固定图标。
    // Returns: 图标与单行标题。Raises: XAML 或 WinRT 错误。
    inline winrt::Windows::UI::Xaml::Controls::Grid CreateDockFolderHeader(const winrt::hstring& name, DockHeaderIcon icon, bool pinned = false)
    {
        using namespace winrt::Windows::UI::Xaml;
        using namespace winrt::Windows::UI::Xaml::Controls;
        Grid row;
        Automation::AutomationProperties::SetAutomationId(row, L"DockFolderHeader");
        Automation::AutomationProperties::SetName(row, name);
        ColumnDefinition folderColumn;
        folderColumn.Width(GridLengthHelper::FromPixels(20));
        row.ColumnDefinitions().Append(folderColumn);
        row.ColumnDefinitions().Append(ColumnDefinition{});
        switch (icon)
        {
        case DockHeaderIcon::Folder: row.Children().Append(CreateDockFolderIcon()); break;
        case DockHeaderIcon::Terminal: row.Children().Append(CreateDockTerminalIcon()); break;
        case DockHeaderIcon::Chat: row.Children().Append(CreateDockChatIcon()); break;
        }
        TextBlock title;
        title.Text(name);
        title.TextWrapping(TextWrapping::NoWrap);
        title.TextTrimming(TextTrimming::CharacterEllipsis);
        title.MaxLines(1);
        title.VerticalAlignment(VerticalAlignment::Center);
        Grid::SetColumn(title, 1);
        row.Children().Append(title);
        if (pinned)
        {
            AppendDockWorkspacePin(row);
        }
        return row;
    }

    // 创建 Agent 行，悬停或聚焦新建会话按钮时显示右侧编辑图标。
    // Args: client: 行对应的 Agent 及项目身份；enabled: 是否允许新建；addSession: 接收固定项目和 Agent 身份的新建操作。
    // Returns: 可作为节点内容的行。Raises: XAML 模板或 WinRT 错误。
    inline winrt::Windows::UI::Xaml::Controls::Grid CreateDockAgentHeader(const Client& client, bool enabled,
                                                                       std::function<void(std::wstring, std::wstring)> addSession)
    {
        using namespace winrt::Windows::UI::Xaml;
        using namespace winrt::Windows::UI::Xaml::Controls;
        const winrt::hstring name{DockAgentName(client.kind)};
        Grid row;
        Automation::AutomationProperties::SetAutomationId(row, L"DockFolderHeader");
        Automation::AutomationProperties::SetName(row, name);
        row.HorizontalAlignment(HorizontalAlignment::Stretch);
        row.Background(Media::SolidColorBrush{ winrt::Windows::UI::Colors::Transparent() });
        ColumnDefinition titleColumn;
        titleColumn.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
        ColumnDefinition plusColumn;
        plusColumn.Width(GridLengthHelper::FromPixels(28));
        ColumnDefinition folderColumn;folderColumn.Width(GridLengthHelper::FromPixels(20));
        row.ColumnDefinitions().Append(folderColumn);
        row.ColumnDefinitions().Append(titleColumn);
        row.ColumnDefinitions().Append(plusColumn);
        const auto title = Markup::XamlReader::Load(LR"(<TextBlock xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
            Foreground="{ThemeResource SystemControlForegroundBaseHighBrush}" />)").as<TextBlock>();
        title.Text(name);
        title.TextWrapping(TextWrapping::NoWrap);
        title.TextTrimming(TextTrimming::CharacterEllipsis);
        title.MaxLines(1);
        title.VerticalAlignment(VerticalAlignment::Center);
        Grid::SetColumn(title,1);
        row.Children().Append(title);
        HyperlinkButton add;
        const auto edit = CreateDockEditIcon();
        add.Content(edit);
        add.Width(28);
        add.Height(28);
        add.Padding({0, 0, 0, 0});
        add.BorderThickness({0, 0, 0, 0});
        add.HorizontalAlignment(HorizontalAlignment::Right);
        add.VerticalAlignment(VerticalAlignment::Center);
        add.IsEnabled(enabled);
        add.Opacity(0);
        add.IsHitTestVisible(false);
        const auto hovering = std::make_shared<bool>(false);
        const auto updateEdit = [weak = winrt::make_weak(add), hovering] {
            if (const auto button = weak.get())
            {
                const auto show = *hovering || button.FocusState() == FocusState::Keyboard;
                button.Opacity(show ? (button.IsEnabled() ? 1.0 : 0.4) : 0.0);
                button.IsHitTestVisible(show);
            }
        };
        row.PointerEntered([hovering, updateEdit](auto&&, auto&&) {
            *hovering = true;
            updateEdit();
        });
        row.PointerExited([hovering, updateEdit](auto&&, auto&&) {
            *hovering = false;
            updateEdit();
        });
        row.Unloaded([hovering, updateEdit](auto&&, auto&&) {
            *hovering = false;
            updateEdit();
        });
        add.GotFocus([updateEdit](auto&&, auto&&) { updateEdit(); });
        add.LostFocus([updateEdit](auto&&, auto&&) { updateEdit(); });
        add.IsEnabledChanged([updateEdit](auto&&, auto&&) { updateEdit(); });
        add.Template(Markup::XamlReader::Load(
            LR"(<ControlTemplate xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" TargetType="HyperlinkButton"><Grid Background="Transparent"><ContentPresenter Content="{TemplateBinding Content}" Foreground="{TemplateBinding Foreground}" HorizontalAlignment="Center" VerticalAlignment="Center" /></Grid></ControlTemplate>)")
            .as<ControlTemplate>());
        Automation::AutomationProperties::SetName(add, name + L"新建会话");
        Automation::AutomationProperties::SetAutomationId(add, L"DockNewAgentSession");
        ToolTipService::SetToolTip(add, winrt::box_value(L"新建会话"));
        add.Click([workspaceId = client.workspaceId, clientId = client.id, addSession = std::move(addSession)](auto&&, auto&&) {
            addSession(workspaceId, clientId);
        });
        Grid::SetColumn(add, 1);
        row.Children().Append(add);
        const auto chat = CreateDockChatIcon();
        chat.VerticalAlignment(VerticalAlignment::Center);
        row.Children().Append(chat);
        // 标题的实际前景色随容器主题更新，两个 SVG 共用该颜色。
        for (const auto& icon : { chat, edit })
            for (const auto& element : icon.Child().as<Canvas>().Children())
            {
                Data::Binding foreground;
                foreground.Source(title);
                foreground.Path(PropertyPath{ L"Foreground" });
                element.as<Shapes::Path>().SetBinding(Shapes::Shape::FillProperty(), foreground);
            }
        return row;
    }

    // 为有会话的 Agent 标题添加常驻展开按钮，图标随树节点状态更新。
    // Args: row 为 Agent 标题，node 为对应树节点。Returns: 无。Raises: XAML 错误。
    inline void AppendDockAgentSessionToggle(const winrt::Windows::UI::Xaml::Controls::Grid& row,
                                             const winrt::Microsoft::UI::Xaml::Controls::TreeViewNode& node)
    {
        using namespace winrt::Windows::UI::Xaml;
        using namespace winrt::Windows::UI::Xaml::Controls;
        if (row.Children().Size() != 3 || !row.Children().GetAt(1).try_as<HyperlinkButton>()) return;

        const auto button = Markup::XamlReader::Load(LR"(
            <Button xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
                    Width="28" Height="28" Padding="0" BorderThickness="0" Background="Transparent"
                    HorizontalAlignment="Right" VerticalAlignment="Center"
                    AutomationProperties.AutomationId="DockAgentSessionToggle">
                <FontIcon FontFamily="Segoe MDL2 Assets" FontSize="12"
                          Foreground="{ThemeResource SystemControlForegroundBaseHighBrush}" />
            </Button>)").as<Button>();
        const auto title = row.Children().GetAt(0).as<TextBlock>();
        Data::Binding foreground;
        foreground.Source(title);
        foreground.Path(PropertyPath{ L"Foreground" });
        button.Content().as<FontIcon>().SetBinding(IconElement::ForegroundProperty(), foreground);
        Grid::SetColumn(button, 2);
        row.Children().Append(button);

        const auto update = [weak = winrt::make_weak(button)](bool expanded) {
            if (const auto live = weak.get())
            {
                live.Content().as<FontIcon>().Glyph(expanded ? L"\uE70D" : L"\uE76C");
                const winrt::hstring label{ expanded ? L"收起会话" : L"展开会话" };
                Automation::AutomationProperties::SetName(live, label);
                ToolTipService::SetToolTip(live, winrt::box_value(label));
            }
        };
        update(node.IsExpanded());
        node.RegisterPropertyChangedCallback(winrt::Microsoft::UI::Xaml::Controls::TreeViewNode::IsExpandedProperty(),
            [update](const DependencyObject& sender, const DependencyProperty&) {
                update(sender.as<winrt::Microsoft::UI::Xaml::Controls::TreeViewNode>().IsExpanded());
            });
        title.Margin({ 0, 0, 28, 0 });
        const auto updateAvailability = [button = winrt::make_weak(button), row = winrt::make_weak(row)](bool hasChildren) {
            if (const auto live = button.get()) live.Visibility(hasChildren ? Visibility::Visible : Visibility::Collapsed);
            if (const auto live = row.get()) live.ColumnDefinitions().GetAt(2).Width(GridLengthHelper::FromPixels(hasChildren ? 28 : 0));
        };
        updateAvailability(node.HasChildren());
        node.RegisterPropertyChangedCallback(winrt::Microsoft::UI::Xaml::Controls::TreeViewNode::HasChildrenProperty(),
            [updateAvailability](const DependencyObject& sender, const DependencyProperty&) {
                updateAvailability(sender.as<winrt::Microsoft::UI::Xaml::Controls::TreeViewNode>().HasChildren());
            });
        button.Click([weak = winrt::make_weak(node)](auto&&, auto&&) {
            if (const auto live = weak.get()) live.IsExpanded(!live.IsExpanded());
        });
    }

    // 创建占满列表宽度的展开或收起按钮。
    // Args: expanded: 会话是否已展开。Returns: 使用对应方向图标的按钮。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::Button CreateDockExpandSessionsButton(bool expanded)
    {
        using namespace winrt::Windows::UI::Xaml;
        using namespace winrt::Windows::UI::Xaml::Controls;
        const auto button = Markup::XamlReader::Load(LR"(
            <Button xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
                    Height="24" Padding="0" BorderThickness="0" Background="{ThemeResource SystemControlHighlightListLowBrush}"
                    HorizontalAlignment="Stretch" HorizontalContentAlignment="Center" VerticalContentAlignment="Center"
                    AutomationProperties.AutomationId="DockExpandSessions">
                <Viewbox Width="14" Height="14" IsHitTestVisible="False">
                    <Canvas Width="1024" Height="1024">
                        <Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M512 461.54l-360.6-360.66000001a45.66 45.66 0 0 0-64.5-0.95999999 45.66 45.66 0 0 0 0.90000001 64.5L478.93999999 555.74a46.8 46.8 0 0 0 16.32000001 10.44c1.98 0.84 4.2 0.84000001 6.3 1.38 3.42 0.72 6.84 1.86 10.44 1.86000001s6.96-1.08 10.44-1.86000001c2.04-0.54 4.32-0.54 6.3-1.38a46.2 46.2 0 0 0 16.32000001-10.44l391.19999999-391.26a45.6 45.6 0 0 0 0.96-64.5 45.6 45.6 0 0 0-64.44 0.96L512 461.54z" />
                        <Path Fill="{ThemeResource SystemControlForegroundBaseHighBrush}" Data="M512 829.09999999l-360.6-360.65999999a45.66 45.66 0 0 0-64.5-0.96 45.6 45.6 0 0 0 0.84 64.56L478.88 923.24a46.8 46.8 0 0 0 16.32000001 10.44c1.98 0.84 4.2 0.84000001 6.35999999 1.32 3.42 0.78 6.84 1.92 10.44 1.92s6.96-1.14 10.38-1.92c2.1-0.54 4.32-0.54 6.36-1.32a46.2 46.2 0 0 0 16.32-10.44l391.13999999-391.2a45.6 45.6 0 0 0 1.02000001-64.56 45.66 45.66 0 0 0-64.50000001 0.9L512 829.09999999z" />
                    </Canvas>
                </Viewbox>
            </Button>)").as<Button>();
        const winrt::hstring label{ expanded ? L"收起会话" : L"展开全部会话" };
        Automation::AutomationProperties::SetName(button, label);
        ToolTipService::SetToolTip(button, winrt::box_value(label));
        if (expanded)
        {
            const auto icon = button.Content().as<Viewbox>();
            Media::RotateTransform rotation;
            rotation.Angle(180);
            icon.RenderTransformOrigin({ 0.5f, 0.5f });
            icon.RenderTransform(rotation);
        }
        return button;
    }

    // 在树项处理按键前处理 Agent，方向导航不会调用会话激活。
    // Args: tree: 实际树；isAgent: 稳定节点类型判断。Returns: 无。Raises: WinRT 错误。
    inline void ConfigureDockAgentKeyboard(const winrt::Microsoft::UI::Xaml::Controls::TreeView& tree,
        std::function<bool(const winrt::Microsoft::UI::Xaml::Controls::TreeViewNode&)> isAgent)
    {
        const auto contextKeyHandled = std::make_shared<bool>(false);
        tree.PreviewKeyUp([contextKeyHandled](auto&&, const winrt::Windows::UI::Xaml::Input::KeyRoutedEventArgs& args) {
            if (args.Key() == winrt::Windows::System::VirtualKey::F10 && *contextKeyHandled) { *contextKeyHandled = false; args.Handled(true); }
        });
        tree.PreviewKeyDown([contextKeyHandled, weak = winrt::make_weak(tree), isAgent = std::move(isAgent)](auto&&, const winrt::Windows::UI::Xaml::Input::KeyRoutedEventArgs& args) {
            using namespace winrt;
            using namespace winrt::Windows::UI::Xaml;
            if (const auto current = weak.get())
            {
                auto focused = Input::FocusManager::GetFocusedElement(current.XamlRoot()).try_as<DependencyObject>();
                if (focused && focused.try_as<Controls::Primitives::ButtonBase>()) return;
                winrt::Microsoft::UI::Xaml::Controls::TreeViewItem item{nullptr};
                while (focused && !item) { item = focused.try_as<winrt::Microsoft::UI::Xaml::Controls::TreeViewItem>(); focused = Media::VisualTreeHelper::GetParent(focused); }
                if (!item) return;
                const auto node = current.NodeFromContainer(item);
                if (!isAgent(node)) return;
                using winrt::Windows::System::VirtualKey;
                // WinUI 已从 Shift+F10 产生 ContextRequested；只消费按键，避免宿主再打开系统菜单。
                if (args.Key() == VirtualKey::F10 && (::GetKeyState(VK_SHIFT) & 0x8000)) *contextKeyHandled = true;
                else if (args.Key() == VirtualKey::Left) node.IsExpanded(false);
                else if (args.Key() == VirtualKey::Right) node.IsExpanded(true);
                else if (args.Key() == VirtualKey::Enter || args.Key() == VirtualKey::Space) node.IsExpanded(!node.IsExpanded());
                else return;
                args.Handled(true);
            }
        });
    }

    // 在旧节点仍属于树时解除选择，避免 WinUI 清理已经脱离视图的选择事件。
    // Args: tree: UI 线程中的侧栏树。Returns: 空树且无选中节点。Raises: WinRT 控件错误。
    inline void ResetDockTree(const winrt::Microsoft::UI::Xaml::Controls::TreeView& tree)
    {
        tree.SelectedNodes().Clear();
        tree.RootNodes().Clear();
    }

    // 只在目标改变时更新选择，避免重复解除和注册同一节点的选择事件。
    // Args: tree: 当前树；node: 当前树中的目标或空值。Returns: 无。Raises: WinRT 控件错误。
    inline void SelectDockTreeNode(const winrt::Microsoft::UI::Xaml::Controls::TreeView& tree,
                                   const winrt::Microsoft::UI::Xaml::Controls::TreeViewNode& node)
    {
        if (tree.SelectedNode() != node) tree.SelectedNode(node);
    }
}


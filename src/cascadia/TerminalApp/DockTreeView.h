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
#include <optional>
#include <string_view>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>
#include <winrt/Windows.UI.Xaml.Data.h>
#include <winrt/Windows.UI.Xaml.Interop.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Windows.System.h>
#include "DockLabels.h"
#include "DockTreeScrollMetrics.h"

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
    // 识别带有固定前导 Loading 槽位（16 DIP）的会话行，用于复用原本由隐藏展开箭头占用的 16 DIP 缩进，避免叠加缩进。
    // Args: content 为树节点内容。Returns: 是否包含前导 Loading 槽位。Raises: WinRT 错误。
    inline bool HasDockLeadingLoadingSlot(const winrt::Windows::Foundation::IInspectable& content)
    {
        using namespace winrt::Windows::UI::Xaml;
        const auto header = content.try_as<Controls::UserControl>();
        const auto grid = header ? header.Content().try_as<Controls::Grid>() : nullptr;
        const auto left = grid && grid.Children().Size() ? grid.Children().GetAt(0).try_as<Controls::StackPanel>() : nullptr;
        const auto first = left && left.Children().Size() ? left.Children().GetAt(0).try_as<DependencyObject>() : nullptr;
        return first && Automation::AutomationProperties::GetAutomationId(first) == L"DockSessionBusyLoading";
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

    // 查找单个 TreeViewItem 内部的 DockTreeRowContent 宿主控件。
    // Args: item 为已实现的树项容器。Returns: 内容宿主或空。Raises: WinRT 错误。
    inline winrt::Windows::UI::Xaml::Controls::ContentControl FindDockTreeRowHost(const winrt::Windows::UI::Xaml::DependencyObject& element)
    {
        using namespace winrt::Windows::UI::Xaml;
        if (!element) return nullptr;
        if (const auto host = element.try_as<Controls::ContentControl>(); host &&
            winrt::unbox_value_or<winrt::hstring>(host.Tag(), L"") == L"DockTreeRowContent")
            return host;
        for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(element); ++i)
            if (const auto host = FindDockTreeRowHost(Media::VisualTreeHelper::GetChild(element, i))) return host;
        return nullptr;
    }

    // 同步单个已实现 TreeViewItem 容器的内容宿主、选中态、紧凑缩进与展开箭头宽度，避免全树遍历。
    // Args: tree 为侧栏树；item 为目标容器；node 为对应节点。Returns: 无。Raises: WinRT 错误。
    inline void SyncDockTreeItemContainer(const winrt::Microsoft::UI::Xaml::Controls::TreeView& tree,
                                          const winrt::Microsoft::UI::Xaml::Controls::TreeViewItem& item,
                                          const winrt::Microsoft::UI::Xaml::Controls::TreeViewNode& node)
    {
        using namespace winrt::Windows::UI::Xaml;
        if (!tree || !item) return;
        const auto value = node ? node.Content() : nullptr;
        if (const auto host = FindDockTreeRowHost(item); host && host.Content() != value)
        {
            if (const auto fe = value.try_as<FrameworkElement>())
            {
                if (const auto oldParent = fe.Parent().try_as<Controls::ContentControl>(); oldParent && oldParent != host)
                {
                    oldParent.Content(nullptr);
                }
            }
            host.Content(value);
        }
        const auto content = value.try_as<DependencyObject>();
        PaintDockSessionRow(item, content && Automation::AutomationProperties::GetItemStatus(content) == L"已选中");
        if (Media::VisualTreeHelper::GetChildrenCount(item))
        {
            const auto root = Media::VisualTreeHelper::GetChild(item, 0).try_as<FrameworkElement>();
            if (const auto grid = root ? root.FindName(L"MultiSelectGrid").try_as<Controls::Grid>() : nullptr)
            {
                if (!node) return;
                const bool folderHeader = IsDockFolderHeader(node.Content());
                const bool leadingLoading = !folderHeader && HasDockLeadingLoadingSlot(node.Content());
                const bool expandable = node.HasChildren() || node.HasUnrealizedChildren();
                const int32_t kind = (folderHeader ? 1 : node.Depth() > 0 ? 2 : 3) + (expandable ? 4 : 0) + (leadingLoading ? 8 : 0);
                if (grid.Tag() && winrt::unbox_value<int32_t>(grid.Tag()) == kind) return;
                Data::Binding binding;
                binding.ConverterParameter(winrt::box_value(!folderHeader && node.Depth() > 0));
                binding.Source(item.TreeViewItemTemplateSettings());
                binding.Path(PropertyPath{ L"Indentation" });
                binding.Converter(winrt::make<DockIndentConverter>());
                grid.SetBinding(Controls::Grid::PaddingProperty(), binding);
                grid.Tag(winrt::box_value(kind));
                if (const auto chevron = root.FindName(L"ExpandCollapseChevron").try_as<Controls::Grid>())
                {
                    chevron.Padding({ 2, 0, 2, 0 });
                    if (folderHeader || leadingLoading)
                    {
                        chevron.Width(0);
                        chevron.Padding({ 0, 0, 0, 0 });
                        chevron.Opacity(0);
                    }
                    else
                    {
                        chevron.ClearValue(FrameworkElement::WidthProperty());
                        chevron.Opacity(expandable ? 1 : 0);
                    }
                }
            }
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
        const auto wired = std::make_shared<bool>(false);
        const auto wireInternalList = [wired](const winrt::Microsoft::UI::Xaml::Controls::TreeView& live) {
            if (*wired || !live) return;
            using namespace winrt::Windows::UI::Xaml;
            std::function<Controls::ListViewBase(const DependencyObject&)> findList = [&](const DependencyObject& el) -> Controls::ListViewBase {
                if (const auto lv = el.try_as<Controls::ListViewBase>()) return lv;
                for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(el); ++i)
                    if (const auto found = findList(Media::VisualTreeHelper::GetChild(el, i))) return found;
                return nullptr;
            };
            std::function<Controls::ScrollViewer(const DependencyObject&)> findScroll = [&](const DependencyObject& el) -> Controls::ScrollViewer {
                if (const auto sv = el.try_as<Controls::ScrollViewer>()) return sv;
                for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(el); ++i)
                    if (const auto found = findScroll(Media::VisualTreeHelper::GetChild(el, i))) return found;
                return nullptr;
            };
            std::function<Controls::ScrollContentPresenter(const DependencyObject&)> findPresenter = [&](const DependencyObject& el) -> Controls::ScrollContentPresenter {
                if (const auto p = el.try_as<Controls::ScrollContentPresenter>()) return p;
                for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(el); ++i)
                    if (const auto found = findPresenter(Media::VisualTreeHelper::GetChild(el, i))) return found;
                return nullptr;
            };
            const auto list = findList(live);
            const auto sv = list ? findScroll(list) : findScroll(live);
            const auto presenter = sv ? findPresenter(sv) : nullptr;
            if (!list || !sv || !presenter) return;
            *wired = true;

            // 1. 绑定纵向滚动条动态右侧避让（14 DIP）。
            const auto applyScrollPadding = [weakSv = winrt::make_weak(sv), weakPresenter = winrt::make_weak(presenter)] {
                const auto curSv = weakSv.get();
                const auto curPresenter = weakPresenter.get();
                if (!curSv || !curPresenter) return;
                const bool visible = curSv.ComputedVerticalScrollBarVisibility() == Visibility::Visible;
                const double targetRight = ComputeDockTreeRightPadding(visible);
                auto pad = curPresenter.Padding();
                if (ShouldUpdateDockTreeRightPadding(pad.Right, targetRight))
                {
                    pad.Right = targetRight;
                    curPresenter.Padding(pad);
                }
            };
            applyScrollPadding();
            sv.RegisterPropertyChangedCallback(
                Controls::ScrollViewer::ComputedVerticalScrollBarVisibilityProperty(),
                [applyScrollPadding](const DependencyObject&, const DependencyProperty&) { applyScrollPadding(); });

            // 2. 用 ContainerContentChanging 精确替代全局 LayoutUpdated 全树遍历。
            list.ContainerContentChanging([weakTree = winrt::make_weak(live)](const Controls::ListViewBase&, const Controls::ContainerContentChangingEventArgs& args) {
                const auto curTree = weakTree.get();
                const auto item = args.ItemContainer().try_as<winrt::Microsoft::UI::Xaml::Controls::TreeViewItem>();
                if (!curTree || !item) return;
                if (args.InRecycleQueue())
                {
                    if (const auto host = FindDockTreeRowHost(item)) host.Content(nullptr);
                    return;
                }
                const auto node = curTree.NodeFromContainer(item);
                SyncDockTreeItemContainer(curTree, item, node);
            });

            // 3. 对绑定前已实现的可见容器补同步一次。
            std::function<void(const DependencyObject&)> syncInitial = [&](const DependencyObject& el) {
                if (const auto item = el.try_as<winrt::Microsoft::UI::Xaml::Controls::TreeViewItem>())
                {
                    SyncDockTreeItemContainer(live, item, live.NodeFromContainer(item));
                    return;
                }
                for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(el); ++i)
                    syncInitial(Media::VisualTreeHelper::GetChild(el, i));
            };
            syncInitial(list);
        };
        tree.Loaded([weak = winrt::make_weak(tree), wireInternalList](auto&&, auto&&) {
            if (const auto live = weak.get()) wireInternalList(live);
        });
        tree.SizeChanged([weak = winrt::make_weak(tree), wireInternalList](auto&&, auto&&) {
            if (const auto live = weak.get()) wireInternalList(live);
        });
        tree.ItemContainerStyle(winrt::Windows::UI::Xaml::Markup::XamlReader::Load(
            LR"(<Style xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" xmlns:mux="using:Microsoft.UI.Xaml.Controls" TargetType="mux:TreeViewItem"><Setter Property="HorizontalContentAlignment" Value="Stretch" /><Setter Property="MinHeight" Value="28" /><Setter Property="Height" Value="28" /><Setter Property="Padding" Value="0" /><Setter Property="Margin" Value="0" /></Style>)")
            .as<winrt::Windows::UI::Xaml::Style>());
    }

    inline constexpr wchar_t DockClosePath[] =
        L"F1 M572.330667 512l265.130666-265.130667a42.666667 42.666667 0 1 0-60.330666-60.330666L512 451.669333 246.869333 186.538667a42.666667 42.666667 0 1 0-60.330666 60.330666L451.669333 512 186.538667 777.130667a42.666667 42.666667 0 1 0 60.330666 60.330666L512 572.330667l265.130667 265.130666a42.666667 42.666667 0 1 0 60.330666-60.330666L572.330667 512z";

    // 为通过 XamlReader::Load 离线构建的矢量 Viewbox 挂接 Loaded 与 ActualThemeChanged 主题同步，
    // 彻底避免 {ThemeResource} 在浅色系统主题 + 深色皮肤下于 hover/复用时回写黑色无法恢复。
    // Args: viewbox 为内含 Canvas/Path 的单色矢量图标容器。Returns: 原 viewbox 引用。Raises: WinRT 错误。
    inline winrt::Windows::UI::Xaml::Controls::Viewbox BindDockSvgViewboxTheme(const winrt::Windows::UI::Xaml::Controls::Viewbox& viewbox)
    {
        using namespace winrt::Windows::UI::Xaml;
        const auto sync = [](const Controls::Viewbox& live) {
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
                const bool light = live.ActualTheme() == ElementTheme::Light;
                color = light
                    ? winrt::Windows::UI::Color{ 0xFF, 0x1A, 0x1A, 0x1A }
                    : winrt::Windows::UI::Color{ 0xFF, 0xF2, 0xF2, 0xF2 };
            }
            const Media::SolidColorBrush brush{ color };
            if (const auto canvas = live.Child().try_as<Controls::Canvas>())
            {
                for (const auto& child : canvas.Children())
                {
                    if (const auto path = child.try_as<Shapes::Path>())
                    {
                        path.Fill(brush);
                    }
                }
            }
        };
        sync(viewbox);
        viewbox.Loaded([sync](const winrt::Windows::Foundation::IInspectable& sender, auto&&) {
            if (const auto live = sender.try_as<Controls::Viewbox>()) sync(live);
        });
        viewbox.ActualThemeChanged([sync](const FrameworkElement& sender, auto&&) {
            if (const auto live = sender.try_as<Controls::Viewbox>()) sync(live);
        });
        return viewbox;
    }

    // 创建统一尺寸（16x16 Viewbox，1024x1024 Canvas，0.875 居中缩放，净视觉 14x14 DIP）的界面 SVG 图标。
    // Args: pathData 为 1024x1024 坐标系路径；automationId 为可选自动化标识。
    // Returns: 标准 16x16 Viewbox 图标。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::Viewbox CreateDockStandardSvgIcon(std::wstring_view pathData, std::wstring_view automationId = {})
    {
        using namespace winrt::Windows::UI::Xaml;
        std::wstring xaml{ LR"(<Viewbox xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="16" Height="16" HorizontalAlignment="Center" VerticalAlignment="Center" FlowDirection="LeftToRight" IsHitTestVisible="False")" };
        if (!automationId.empty())
        {
            xaml += L" AutomationProperties.AutomationId=\"";
            xaml += automationId;
            xaml += L"\"";
        }
        xaml += LR"(><Canvas Width="1024" Height="1024"><Canvas.RenderTransform><CompositeTransform ScaleX="0.875" ScaleY="0.875" TranslateX="64" TranslateY="64"/></Canvas.RenderTransform><Path Data=")";
        xaml += pathData;
        xaml += LR"("/></Canvas></Viewbox>)";
        return BindDockSvgViewboxTheme(Markup::XamlReader::Load(xaml).as<Controls::Viewbox>());
    }

    // 创建项目和终端分组共用的文件夹图标。
    // Args: 无。Returns: 文件夹视图。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::Viewbox CreateDockFolderIcon()
    {
        using namespace winrt::Windows::UI::Xaml;
        return BindDockSvgViewboxTheme(Markup::XamlReader::Load(LR"(<Viewbox xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="16" Height="16" HorizontalAlignment="Left" IsHitTestVisible="False"><Canvas Width="1024" Height="1024"><Canvas.RenderTransform><CompositeTransform ScaleX="0.875" ScaleY="0.875" TranslateX="64" TranslateY="64"/></Canvas.RenderTransform><Path Data="M895.8 592.1a32.2 32.1 0 1 0 64.4 0 32.2 32.1 0 1 0-64.4 0Z"/><Path Data="M928 687.9c-17.8 0-32.2 14.4-32.2 32.1v80.7c0 35.3-28.7 64-64 64H192.5c-35.3 0-64-28.7-64-64V225c0-35.3 28.7-64 64-64H415l82.7 143.3c6.6 11.4 19.2 17.2 31.5 15.8h302.5c35.3 0 64 28.7 64 64v80c0 17.7 14.4 32.1 32.2 32.1s32.2-14.4 32.2-32.1c0-0.8 0-1.6-0.1-2.4v-77.5C960 329 925.1 282 876.1 264v-1c0-68.2-55.8-124-124-124H476.2l-14.8-25.7c-7.4-12.9-18-16.2-27.3-16l-0.1-0.1H192.1c-70.7 0-128 57.3-128 128v574.1c0 70.7 57.3 128 128 128h640c70.7 0 128-57.3 128-128v-76.9c0.1-0.8 0.1-1.6 0.1-2.4 0-17.7-14.4-32.1-32.2-32.1zM747.1 202.8c31.6 0 58 23.2 63.1 53.4H543.9l-30.8-53.4h234z"/></Canvas></Viewbox>)").as<Controls::Viewbox>());
    }

    // 根据上传 SVG 的路径创建适配主题的 Agent 聊天图标。
    // Args: 无。Returns: 聊天图标视图。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::Viewbox CreateDockChatIcon()
    {
        using namespace winrt::Windows::UI::Xaml;
        return BindDockSvgViewboxTheme(Markup::XamlReader::Load(LR"(<Viewbox xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="16" Height="16" HorizontalAlignment="Left" IsHitTestVisible="False"><Canvas Width="1024" Height="1024"><Canvas.RenderTransform><CompositeTransform ScaleX="0.875" ScaleY="0.875" TranslateX="64" TranslateY="64"/></Canvas.RenderTransform><Path Data="M381.7 985.3c-10.2 0-20.4-3.9-28.3-11.7-15.6-15.6-15.6-40.9 0-56.5L496 774.5c39-39 90.9-60.5 146.1-60.5h136.2c91.4 0 165.7-74.3 165.8-165.7V284.4c0-91.4-74.4-165.8-165.8-165.8H245.7c-91.4 0-165.8 74.4-165.8 165.8v263.9c0 91.4 74.4 165.7 165.8 165.7h74.4c22.1 0 40 17.9 40 40s-17.9 40-40 40h-74.4C110.2 793.9 0 683.7 0 548.3V284.4C0 148.9 110.2 38.7 245.7 38.7h532.6c135.5 0 245.7 110.2 245.7 245.7v263.9C1024 683.8 913.8 794 778.3 794H642.2c-33.8 0-65.7 13.2-89.6 37.1L410 973.6c-7.8 7.8-18 11.7-28.3 11.7z"/><Path Data="M322.965 425.019m-50.6 0a50.6 50.6 0 1 0 101.2 0 50.6 50.6 0 1 0-101.2 0Z"/><Path Data="M512.065 425.019m-50.6 0a50.6 50.6 0 1 0 101.2 0 50.6 50.6 0 1 0-101.2 0Z"/><Path Data="M701.165 425.019m-50.6 0a50.6 50.6 0 1 0 101.2 0 50.6 50.6 0 1 0-101.2 0Z"/></Canvas></Viewbox>)").as<Controls::Viewbox>());
    }

    // 使用提供的编辑 SVG 路径创建随主题配色的按钮图标。
    // Args: 无。Returns: 编辑图标。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::Viewbox CreateDockEditIcon()
    {
        using namespace winrt::Windows::UI::Xaml;
        return BindDockSvgViewboxTheme(Markup::XamlReader::Load(LR"(<Viewbox xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="16" Height="16" HorizontalAlignment="Center" VerticalAlignment="Center" IsHitTestVisible="False"><Canvas Width="1024" Height="1024"><Canvas.RenderTransform><CompositeTransform ScaleX="0.875" ScaleY="0.875" TranslateX="64" TranslateY="64"/></Canvas.RenderTransform><Path Data="M894.077526 903.008784c0 31.839794-25.471835 57.311629-63.679588 57.311629L123.554516 960.320412C91.714722 960.320412 66.242887 934.848577 66.242887 903.008784L66.242887 196.165361c0-31.839794 25.471835-63.679588 57.311629-63.679588L639.359175 132.485773 639.359175 68.806186 123.554516 68.806186C59.874928 68.806186 2.563299 126.117815 2.563299 196.165361l0 706.843422C2.563299 966.688371 59.874928 1024 123.554516 1024L830.397938 1024c70.047546 0 127.359175-57.311629 127.359175-120.991216L957.757113 387.204124l-63.679588 0L894.077526 903.008784z"/><Path Data="M1002.332825 68.806186l-44.575711-44.575711C938.653237 5.126598 925.917319-7.609319 913.181402 5.126598L894.077526 30.598433 995.964866 132.485773l19.103876-19.103876C1027.80466 94.278021 1015.068742 81.542103 1002.332825 68.806186z"/><Path Data="M378.272866 540.035134 365.536948 552.771052 333.697155 692.866144 467.424289 661.026351 480.160206 641.922474 964.125072 164.325567 855.869773 62.438227Z"/></Canvas></Viewbox>)").as<Controls::Viewbox>());
    }

    // 使用用户提供的终端 SVG 创建与文件夹等尺寸、等占位的主题图标。
    // Args: 无。Returns: 终端图标。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::Viewbox CreateDockTerminalIcon()
    {
        using namespace winrt::Windows::UI::Xaml;
        return BindDockSvgViewboxTheme(Markup::XamlReader::Load(LR"(<Viewbox xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="16" Height="16" HorizontalAlignment="Left" IsHitTestVisible="False" AutomationProperties.AutomationId="DockTerminalSvg"><Canvas Width="1024" Height="1024"><Canvas.RenderTransform><CompositeTransform ScaleX="0.875" ScaleY="0.875" TranslateX="64" TranslateY="64"/></Canvas.RenderTransform><Path Data="M992 832h-960C14.933333 832 0 817.066667 0 800v-704C0 78.933333 14.933333 64 32 64h960c17.066667 0 32 14.933333 32 32v704c0 17.066667-14.933333 32-32 32zM64 768h896V128H64v640zM864 960h-704c-17.066667 0-32-14.933333-32-32S142.933333 896 160 896h704c17.066667 0 32 14.933333 32 32s-14.933333 32-32 32z"/><Path Data="M661.333333 452.266667c-17.066667-6.4-23.466667 0-14.933333 14.933333L746.666667 686.933333c6.4 17.066667 17.066667 14.933333 19.2-2.133333l19.2-91.733333 91.733333-19.2c17.066667-4.266667 19.2-12.8 2.133333-19.2L661.333333 452.266667z"/></Canvas></Viewbox>)").as<Controls::Viewbox>());
    }

    inline constexpr wchar_t DockPinPath[] = L"M215.210667 465.92l243.968 170.88 209.066666 146.346667a277.376 277.376 0 0 0 7.978667-267.861334l-11.733333-22.912 182.741333-260.992-174.762667-122.368-182.741333 260.992-25.514667-3.157333a277.376 277.376 0 0 0-249.002666 99.114667z m219.52 205.824l-232.533334 332.032a21.333333 21.333333 0 1 1-34.901333-24.448L399.786667 647.253333l-297.088-208.042666a21.333333 21.333333 0 1 1 24.448-34.944l53.034666 37.12a320.042667 320.042667 0 0 1 289.365334-116.906667l167.978666-239.957333-52.394666-36.693334a21.333333 21.333333 0 0 1 24.448-34.986666l349.525333 244.736a21.333333 21.333333 0 1 1-24.490667 34.986666l-52.437333-36.736-167.978667 239.914667a320.042667 320.042667 0 0 1-10.922666 311.893333l52.992 37.12a21.333333 21.333333 0 1 1-24.448 34.986667l-297.088-208.042667z";

    // 按给定路径与可选前景色创建 16x16 菜单 PathIcon，自动将 1024x1024 SVG 坐标缩放至 16x16 DIP。
    // Args: pathData 为 XAML Path Markup 路径（1024x1024 坐标系）；foreground 为空时继承菜单主题前景色，非空时固定为指定十六进制色值。
    // Returns: 创建好的菜单 PathIcon。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::PathIcon CreateDockMenuPathIcon(std::wstring_view pathData, std::wstring_view foreground = {})
    {
        using namespace winrt::Windows::UI::Xaml;
        std::wstring xaml{ LR"(<PathIcon xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="16" Height="16" FlowDirection="LeftToRight")" };
        if (!foreground.empty())
        {
            xaml += L" Foreground=\"";
            xaml += foreground;
            xaml += L"\"";
        }
        xaml += L" Data=\"";
        xaml += pathData;
        xaml += LR"("/>)";
        auto icon = Markup::XamlReader::Load(xaml).as<Controls::PathIcon>();
        if (const auto data = icon.Data())
        {
            Media::ScaleTransform scale;
            scale.ScaleX(16.0 / 1024.0);
            scale.ScaleY(16.0 / 1024.0);
            data.Transform(scale);
        }
        return icon;
    }

    // 从用户提供的 SVG 创建菜单图标。Returns: 继承菜单前景色的图标。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::PathIcon CreateDockPinMenuIcon()
    {
        return CreateDockMenuPathIcon(DockPinPath);
    }

    inline constexpr wchar_t DockTerminalMenuPath[] =
        L"F1 M950.857143 219.428571v585.142858H73.142857V219.428571h877.714286z m73.142857-73.142857H0v731.428572h1024V146.285714z "
        L"M548.571429 585.142857v73.142857h329.142857v-73.142857z "
        L"M210.285714 339.748571l-51.931428 51.931429L279.04 512l-120.685714 120.32 51.931428 51.931429 171.885715-172.251429z";

    inline constexpr wchar_t DockSshMenuPath[] =
        L"F1 M607.934 417.857c-6.18-6.178-12.766-11.747-19.554-16.91l-0.012 0.011c-6.986-6.72-16.472-10.857-26.93-10.857-21.465 0-38.865 17.4-38.865 38.864a38.697 38.697 0 0 0 9.072 24.947h-0.001a39.02 39.02 0 0 0 9.59 8.256c3.665 3.022 7.262 5.998 10.625 9.361l3.204 3.205c40.28 40.23 28.255 109.54-12.025 149.82l-171.88 171.83c-40.279 40.23-105.762 40.23-146.042 0l-3.23-3.232c-40.281-40.278-40.281-105.81 0-145.99l75.936-75.91c9.742-7.734 15.997-19.67 15.997-33.073 0-23.313-18.899-42.211-42.212-42.211a42.01 42.01 0 0 0-23.725 7.297c-0.021-0.045-0.044-0.088-0.066-0.134l-0.81 0.757a42.455 42.455 0 0 0-8.026 7.51l-78.913 73.842c-74.178 74.23-74.178 195.633 0 269.759l3.204 3.203c74.179 74.127 195.53 74.127 269.708 0l171.83-171.88c74.075-74.175 80.356-191.185 6.281-265.312l-3.156-3.153z "
        L"M855.62 165.804l-3.204-3.204c-74.178-74.178-195.529-74.178-269.707 0l-171.83 171.88c-74.178 74.178-78.263 181.296-4.085 255.523l3.153 3.104c3.369 3.368 6.866 6.543 10.435 9.589a36.872 36.872 0 0 0 8.993 7.31l0.077 0.062 0.012-0.01a36.508 36.508 0 0 0 18.258 4.87c20.263 0 36.69-16.428 36.69-36.69 0-5.719-1.31-11.132-3.646-15.958-4.85-10.89-13.93-17.52-20.21-23.802l-3.154-3.103c-40.278-40.278-24.983-98.796 15.295-139.074l171.931-171.83c40.18-40.281 105.685-40.281 145.966 0l3.206 3.152c40.279 40.282 40.279 105.839 0 146.068l-75.687 75.738c-10.297 7.629-16.974 19.865-16.974 33.663 0 23.123 18.746 41.87 41.87 41.87a41.668 41.668 0 0 0 21.946-6.211c0.048 0.082 0.093 0.157 0.14 0.24l1.175-1.083a42.09 42.09 0 0 0 9.529-8.793l79.766-73.603c74.233-74.177 74.233-195.53 0.055-269.708z";

    inline constexpr wchar_t DockAgentCodexPath[] =
        L"F1 M950.676002 419.057175a255.346807 255.346807 0 0 0-22.014863-209.48251 257.949339 257.949339 0 0 0-277.74565-123.72694A258.759964 258.759964 0 0 0 212.538139 178.386943a255.346807 255.346807 0 0 0-170.572521 123.726941 257.949339 257.949339 0 0 0 31.699696 302.789689 255.133485 255.133485 0 0 0 21.758876 209.525175 258.162662 258.162662 0 0 0 277.958972 123.726941A255.346807 255.346807 0 0 0 565.757223 1023.996587a258.375984 258.375984 0 0 0 246.259276-179.446729 255.560129 255.560129 0 0 0 170.529856-123.726941 258.375984 258.375984 0 0 0-31.870353-301.765742zM565.757223 957.013381a190.966133 190.966133 0 0 1-122.702994-44.371041l6.015689-3.455821 203.893466-117.668587a33.918248 33.918248 0 0 0 16.724469-29.054499v-287.430483l86.182214 49.832092a3.029177 3.029177 0 0 1 1.621249 2.218552v238.195693a192.160738 192.160738 0 0 1-191.734093 191.734094zM153.618516 780.979809a190.710147 190.710147 0 0 1-22.825487-128.590689l6.058354 3.626479 204.064123 117.711252a32.8943 32.8943 0 0 0 33.278281 0l249.288453-143.736574v99.493526a3.413157 3.413157 0 0 1-1.407927 2.645197L415.578315 851.205514a191.990081 191.990081 0 0 1-261.959799-70.225705zM99.861294 336.928085a191.350114 191.350114 0 0 1 100.944118-84.176984V494.957254a32.680978 32.680978 0 0 0 16.553811 28.841176l248.093849 143.139272-86.182214 49.832092a3.242499 3.242499 0 0 1-3.029177 0l-206.069353-118.863193A192.160738 192.160738 0 0 1 99.861294 335.904138z m708.102081 164.471503l-248.861809-144.504534L645.070458 307.23362a3.242499 3.242499 0 0 1 3.029177 0l206.069353 119.076514a191.734094 191.734094 0 0 1-28.841177 345.795467v-242.248817a33.704925 33.704925 0 0 0-17.364436-28.457196z m85.75557-128.97467l-6.01569-3.626479-203.680143-118.692534a33.107623 33.107623 0 0 0-33.491603 0L401.456378 393.842478V294.306288a2.815855 2.815855 0 0 1 1.194605-2.602533l206.069353-118.905856a191.990081 191.990081 0 0 1 284.998609 198.816394z m-539.278804 176.417552l-86.182214-49.661434a3.413157 3.413157 0 0 1-1.62125-2.431875V259.236099a191.990081 191.990081 0 0 1 314.65041-147.320388l-6.058354 3.413157-203.850801 117.668587a33.918248 33.918248 0 0 0-16.767134 29.054499z m46.802915-100.901454l111.012931-63.996693 111.226253 63.996693v127.950723l-110.799609 63.996693-111.226253-63.996693z";

    inline constexpr wchar_t DockAgentDeepSeekPath[] =
        L"F1 M550.4 486.4c0-8.533333 4.266667-12.8 12.8-12.8h4.266667c4.266667 0 4.266667 4.266667 4.266666 4.266667s4.266667 4.266667 4.266667 8.533333v4.266667s0 4.266667-4.266667 4.266666c0 0-4.266667 0-4.266666 4.266667h-4.266667-4.266667s-4.266667 0-4.266666-4.266667c0 0 0-4.266667-4.266667-4.266666v-4.266667z "
        L"M994.133333 196.266667c-8.533333-4.266667-12.8 4.266667-21.333333 8.533333l-4.266667 4.266667c-12.8 17.066667-34.133333 25.6-55.466666 25.6-34.133333 0-59.733333 8.533333-85.333334 34.133333-4.266667-29.866667-21.333333-51.2-51.2-64-12.8-4.266667-29.866667-12.8-38.4-25.6-8.533333-8.533333-8.533333-21.333333-12.8-29.866667 0-4.266667 0-12.8-8.533333-12.8s-12.8 4.266667-12.8 12.8c-12.8 21.333333-21.333333 46.933333-17.066667 72.533334 0 59.733333 25.6 106.666667 72.533334 136.533333 4.266667 4.266667 8.533333 8.533333 4.266666 12.8-4.266667 12.8-8.533333 21.333333-8.533333 34.133333-4.266667 8.533333-4.266667 8.533333-12.8 4.266667-25.6-12.8-51.2-29.866667-68.266667-46.933333-34.133333-34.133333-64-72.533333-102.4-102.4-8.533333-8.533333-17.066667-12.8-25.6-21.333334-46.933333-34.133333 0-64 8.533334-68.266666 12.8-4.266667 4.266667-17.066667-29.866667-17.066667-34.133333 0-68.266667 12.8-106.666667 29.866667-8.533333 0-12.8 0-21.333333 4.266666-38.4-8.533333-76.8-8.533333-115.2-4.266666-76.8 8.533333-136.533333 42.666667-179.2 106.666666-51.2 76.8-64 157.866667-51.2 247.466667 17.066667 93.866667 64 170.666667 132.266667 230.4 72.533333 64 157.866667 93.866667 256 85.333333 59.733333-4.266667 123.733333-12.8 200.533333-76.8 17.066667 8.533333 38.4 12.8 72.533333 17.066667 25.6 4.266667 51.2 0 68.266667-4.266667 29.866667-4.266667 25.6-34.133333 17.066667-38.4-85.333333-42.666667-68.266667-25.6-85.333334-38.4 42.666667-51.2 110.933333-106.666667 136.533334-285.866666v-34.133334c0-8.533333 4.266667-8.533333 12.8-8.533333 21.333333-4.266667 42.666667-8.533333 59.733333-21.333333 55.466667-29.866667 76.8-81.066667 85.333333-145.066667 0-8.533333 0-17.066667-12.8-21.333333zM507.733333 746.666667c-85.333333-68.266667-123.733333-89.6-140.8-89.6-17.066667 0-12.8 21.333333-8.533333 29.866666 4.266667 12.8 8.533333 21.333333 12.8 29.866667 4.266667 8.533333 8.533333 17.066667-4.266667 25.6-25.6 17.066667-72.533333-4.266667-76.8-8.533333-55.466667-34.133333-98.133333-76.8-132.266666-136.533334-29.866667-51.2-46.933333-110.933333-46.933334-174.933333 0-17.066667 4.266667-21.333333 17.066667-25.6 21.333333-4.266667 42.666667-4.266667 59.733333 0 85.333333 12.8 157.866667 51.2 217.6 115.2 34.133333 34.133333 59.733333 76.8 89.6 119.466667 29.866667 42.666667 59.733333 85.333333 98.133334 119.466666 12.8 12.8 25.6 21.333333 34.133333 25.6-29.866667 0-81.066667 0-119.466667-29.866666z m166.4-196.266667c-8.533333 4.266667-17.066667 4.266667-25.6 4.266667-12.8 0-25.6-4.266667-29.866666-8.533334-12.8-8.533333-17.066667-12.8-21.333334-29.866666v-25.6c4.266667-12.8 0-21.333333-8.533333-29.866667-8.533333-4.266667-17.066667-8.533333-25.6-8.533333-4.266667 0-8.533333 0-8.533333-4.266667 0 0-4.266667 0-4.266667-4.266667v-4.266666-4.266667-4.266667c0-4.266667 8.533333-8.533333 8.533333-8.533333 12.8-8.533333 29.866667-4.266667 46.933334 0 12.8 4.266667 25.6 17.066667 38.4 29.866667 17.066667 17.066667 17.066667 25.6 25.6 38.4 8.533333 12.8 12.8 21.333333 17.066666 34.133333 0 12.8-4.266667 21.333333-12.8 25.6z";

    inline constexpr wchar_t DockAgentAntigravityPath[] =
        L"F1 M928.043 964.565c57.173 42.88 142.933 14.293 64.341 -64.341C756.48 671.573 806.571 42.667 513.579 42.667 220.587 42.667 270.592 671.573 34.773 900.267c-85.76 85.717 7.125 107.136 64.299 64.256 221.525 -150.059 207.232 -414.464 414.507 -414.464 207.232 0 192.939 264.405 414.464 414.507z";

    inline constexpr wchar_t DockAgentClaudePath[] =
        L"F1 M229.0688 665.4464l183.1424-102.7072 3.1232-8.9088-3.1232-4.9664h-8.9088l-30.6688-1.8432-104.704-2.816-90.7776-3.7888-87.9104-4.7104-22.1696-4.7104-20.7872-27.3408 2.1504-13.6704 18.6368-12.4416 26.624 2.304 58.9824 3.9936 88.3712 6.144 64.1024 3.7888 95.0272 9.8816h15.104l2.1504-6.0928-5.2224-3.7888-3.9936-3.7888-91.4944-61.952-99.0208-65.4848-51.8144-37.7344-28.1088-19.0464-14.1312-17.92-6.144-39.1168 25.4464-28.0064 34.2016 2.304 8.7552 2.3552 34.6624 26.624 74.0352 57.2928L391.2704 380.416l14.1824 11.776 5.632-3.9936 0.7168-2.816-6.3488-10.6496-52.5824-94.9248-56.1152-96.6144-24.9856-40.0384-6.6048-24.0128c-2.5088-9.216-3.8912-18.7392-4.0448-28.2624l29.0304-39.3216 16.0256-5.2224 38.656 5.2224 16.2816 14.1312 24.064 54.8864 38.8608 86.4768L484.352 324.608l17.7152 34.8672 9.4208 32.3072 3.5328 9.8816h6.144v-5.6832l4.9664-66.2016 9.216-81.3056 8.9088-104.5504 3.1232-29.4912 14.592-35.328 28.9792-19.0976 22.6816 10.8544 18.6368 26.5728-2.6112 17.2032-11.1104 71.8336-21.7088 112.64-14.1312 75.3664h8.2432l9.4208-9.3696 38.1952-50.688 64.1024-80.0768 28.3136-31.7952 32.9728-35.072 21.248-16.7424h40.0896l29.4912 43.8272-13.2096 45.2608-41.2672 52.2752-34.2016 44.288-49.0496 65.9456-30.6688 52.7872 2.816 4.2496 7.2704-0.768 110.7968-23.5008 59.8528-10.8544 71.424-12.2368 32.3072 15.0528 3.5328 15.3088-12.7488 31.3344-76.3904 18.8416-89.6 17.92-133.4272 31.5392-1.6384 1.1776 1.8944 2.3552 60.1088 5.6832 25.7024 1.3824h62.9248l117.1968 8.7552 30.6688 20.2752 18.3808 24.7808-3.072 18.8416-47.1552 24.064-63.6416-15.104-148.5824-35.328-50.8928-12.7488h-7.0656v4.2496l42.3936 41.4208 77.824 70.2464 97.3312 90.4192 4.9152 22.4256-12.4928 17.664-13.2096-1.8944-85.5552-64.3072-33.024-28.9792-74.752-62.8736h-4.9664v6.6048l17.2032 25.1904 90.9824 136.6016 4.7104 41.8816-6.6048 13.7216-23.6032 8.2432-25.9072-4.7104-53.2992-74.7008-54.8864-84.0704-44.3392-75.4176-5.4272 3.1232-26.1632 281.4976-12.2368 14.336-28.2624 10.8544-23.552-17.8688-12.4928-28.9792 12.4928-57.2928 15.104-74.6496 12.2368-59.392 11.1104-73.728 6.6048-24.5248-0.4608-1.6384-5.4272 0.7168-55.6544 76.3392-84.5824 114.2784-66.9696 71.5776-16.0768 6.3488-27.8016-14.336 2.6112-25.7024 15.5648-22.8352 92.672-117.8112 55.8592-73.0112 36.096-42.1376-0.256-6.144h-2.1504l-246.1184 159.6928-43.8272 5.6832-18.8928-17.7152 2.3552-28.928 8.96-9.4208 74.0352-50.8928-0.256 0.256z";

    inline constexpr wchar_t DockAgentOpenCodePath[] =
        L"F1 M1024 512l-241.365333 241.365333-60.330667-60.330666L903.338667 512l-181.034667-181.034667 60.330667-60.330666L1024 512zM120.661333 512l181.034667 181.034667-60.330667 60.330666L0 512l241.365333-241.365333L301.653333 330.965333 120.661333 512z m296.96 384H326.826667l279.552-768h90.794666L417.621333 896z";

    inline constexpr wchar_t DockAgentPiPath[] =
        L"F1 M888.758857 652.434286H914.285714c0 110.994286-69.741714 254.902857-190.537143 254.902857-96.914286 0-156.452571-98.816-156.452571-211.529143 0-150.857143 15.286857-319.049143 27.209143-440.429714H436.297143C429.494857 390.582857 451.657143 914.285714 271.36 914.285714c-79.945143 0-113.993143-50.285714-113.993143-110.994285 0-19.053714 15.323429-32.914286 39.131429-39.862858 69.741714-22.528 141.165714-58.953143 161.609143-508.050285-96.950857 0-161.609143 10.386286-221.147429 98.816H109.714286C167.533714 189.476571 242.395429 109.714286 422.692571 109.714286H909.165714v145.664h-202.386285C699.977143 303.908571 689.737143 407.954286 689.737143 512c0 58.953143 0 123.099429 10.24 166.473143 10.203429 43.337143 32.292571 84.955429 83.346286 84.955428 37.412571 0 83.346286-15.616 105.435428-110.994285z";

    // 创建侧栏“新建终端”菜单图标。Returns: 继承菜单前景色的终端图标。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::PathIcon CreateDockTerminalMenuIcon()
    {
        return CreateDockMenuPathIcon(DockTerminalMenuPath);
    }

    // 创建侧栏“连接 SSH”菜单图标。Returns: 继承菜单前景色的 SSH 图标。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::PathIcon CreateDockSshMenuIcon()
    {
        return CreateDockMenuPathIcon(DockSshMenuPath);
    }

    struct DockAgentIconSpec
    {
        std::wstring_view pathData;
        std::wstring_view brandColor;
        bool multicolorGradient{ false };
    };

    // 按 Agent 类型查找内置品牌 SVG 路径与品牌原色。
    // Args: kind 为 Agent 类型。Returns: 匹配到的图标元数据，未知类型返回空。Raises: 无。
    inline std::optional<DockAgentIconSpec> FindDockAgentIconSpec(AgentKind kind) noexcept
    {
        switch (kind)
        {
        case AgentKind::Codex: return DockAgentIconSpec{ DockAgentCodexPath, L"#10A37F" };
        case AgentKind::Dsh: return DockAgentIconSpec{ DockAgentDeepSeekPath, L"#4D6BFE" };
        case AgentKind::Antigravity: return DockAgentIconSpec{ DockAgentAntigravityPath, L"#3186FF", true };
        case AgentKind::ClaudeCode: return DockAgentIconSpec{ DockAgentClaudePath, L"#D97757" };
        case AgentKind::OpenCode: return DockAgentIconSpec{ DockAgentOpenCodePath, L"#6E7681" };
        case AgentKind::Pi: return DockAgentIconSpec{ DockAgentPiPath, L"#3E4D70" };
        default: return std::nullopt;
        }
    }

    // 按 Agent 类型创建保留品牌原色的菜单图标（支持多色渐变品牌，高对比度下保留系统前景色）。
    // Args: kind 为 Agent 类型。Returns: 对应品牌的 PathIcon。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::PathIcon CreateDockAgentMenuIcon(AgentKind kind)
    {
        using namespace winrt::Windows::UI::Xaml;
        if (const auto spec = FindDockAgentIconSpec(kind))
        {
            bool highContrast = false;
            try { highContrast = winrt::Windows::UI::ViewManagement::AccessibilitySettings{}.HighContrast(); }
            catch (...) {}
            if (highContrast)
            {
                return CreateDockMenuPathIcon(spec->pathData);
            }
            if (spec->multicolorGradient)
            {
                auto icon = CreateDockMenuPathIcon(spec->pathData);
                Media::LinearGradientBrush brush;
                brush.StartPoint({ 0.25, 0.0 });
                brush.EndPoint({ 0.75, 1.0 });
                const auto addStop = [&](double offset, uint8_t r, uint8_t g, uint8_t b) {
                    Media::GradientStop stop;
                    stop.Offset(offset);
                    stop.Color(winrt::Windows::UI::Color{ 0xFF, r, g, b });
                    brush.GradientStops().Append(stop);
                };
                addStop(0.00, 0xFB, 0xBC, 0x04);
                addStop(0.26, 0xFC, 0x41, 0x3D);
                addStop(0.56, 0x00, 0xB9, 0x5C);
                addStop(0.82, 0x31, 0x86, 0xFF);
                addStop(1.00, 0x31, 0x86, 0xFF);
                icon.Foreground(brush);
                return icon;
            }
            return CreateDockMenuPathIcon(spec->pathData, spec->brandColor);
        }
        return CreateDockMenuPathIcon(DockTerminalMenuPath);
    }

    // 按 Agent 类型创建保留品牌原色的侧栏分组图标，高对比度下回退为系统前景色。
    // Args: kind 为 Agent 类型。Returns: 16x16 Viewbox 图标，未知类型回退通用聊天图标。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::Viewbox CreateDockAgentHeaderIcon(AgentKind kind)
    {
        using namespace winrt::Windows::UI::Xaml;
        const auto spec = FindDockAgentIconSpec(kind);
        if (!spec)
        {
            return CreateDockChatIcon();
        }
        const auto appendBrandBrush = [&](std::wstring& out) {
            if (spec->multicolorGradient)
            {
                out += LR"(<LinearGradientBrush x:Key="AgentBrandBrush" StartPoint="0.35,0.0" EndPoint="0.55,1.0"><GradientStop Color="#FBBC04" Offset="0.00"/><GradientStop Color="#FC413D" Offset="0.22"/><GradientStop Color="#3186FF" Offset="0.48"/><GradientStop Color="#3186FF" Offset="1.00"/></LinearGradientBrush><LinearGradientBrush x:Key="AgentBrandAccentBrush" StartPoint="0.05,0.32" EndPoint="0.58,0.62"><GradientStop Color="#D900B95C" Offset="0.00"/><GradientStop Color="#6600B95C" Offset="0.45"/><GradientStop Color="#0000B95C" Offset="1.00"/></LinearGradientBrush>)";
            }
            else
            {
                out += LR"(<SolidColorBrush x:Key="AgentBrandBrush" Color=")";
                out += spec->brandColor;
                out += LR"(" />)";
            }
        };
        std::wstring xaml{
            LR"(<Viewbox xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" Width="16" Height="16" HorizontalAlignment="Left" VerticalAlignment="Center" IsHitTestVisible="False" AutomationProperties.AutomationId="DockAgentSvg"><Viewbox.Resources><ResourceDictionary><ResourceDictionary.ThemeDictionaries><ResourceDictionary x:Key="Default">)"
        };
        appendBrandBrush(xaml);
        xaml += LR"(</ResourceDictionary><ResourceDictionary x:Key="Light">)";
        appendBrandBrush(xaml);
        xaml += LR"(</ResourceDictionary><ResourceDictionary x:Key="HighContrast"><SolidColorBrush x:Key="AgentBrandBrush" Color="{ThemeResource SystemColorWindowTextColor}" />)";
        if (spec->multicolorGradient)
        {
            xaml += LR"(<SolidColorBrush x:Key="AgentBrandAccentBrush" Color="Transparent" />)";
        }
        xaml += LR"(</ResourceDictionary></ResourceDictionary.ThemeDictionaries></ResourceDictionary></Viewbox.Resources><Canvas Width="1024" Height="1024"><Canvas.RenderTransform><CompositeTransform ScaleX="0.875" ScaleY="0.875" TranslateX="64" TranslateY="64"/></Canvas.RenderTransform><Path Fill="{ThemeResource AgentBrandBrush}" Data=")";
        xaml += spec->pathData;
        xaml += LR"("/>)";
        if (spec->multicolorGradient)
        {
            xaml += LR"(<Path Fill="{ThemeResource AgentBrandAccentBrush}" Data=")";
            xaml += spec->pathData;
            xaml += LR"("/>)";
        }
        xaml += LR"(</Canvas></Viewbox>)";
        return Markup::XamlReader::Load(xaml).as<Controls::Viewbox>();
    }

    // 创建用于「最近活跃会话」行头的 24x24 Agent 品牌图标槽（内置 16x16 居中品牌 SVG，不含状态文本与动画）。
    // Args: kind 为 Agent 类型。Returns: 24x24 居中图标槽。Raises: XAML 解析或 WinRT 错误。
    inline winrt::Windows::UI::Xaml::Controls::Grid CreateDockRecentSessionAgentIcon(AgentKind kind)
    {
        using namespace winrt::Windows::UI::Xaml;
        using namespace winrt::Windows::UI::Xaml::Controls;
        Grid slot;
        slot.Width(24);
        slot.Height(24);
        const auto icon = CreateDockAgentHeaderIcon(kind);
        icon.HorizontalAlignment(HorizontalAlignment::Center);
        icon.VerticalAlignment(VerticalAlignment::Center);
        slot.Children().Append(icon);
        const winrt::hstring label{ DockAgentName(kind) };
        Automation::AutomationProperties::SetName(slot, label);
        ToolTipService::SetToolTip(slot, winrt::box_value(label));
        return slot;
    }

    // 在图标栏叠加主题色图钉，不改变标题位置或拦截输入。
    // Args: slot 为文件夹或品牌图标容器，folder 标明文件夹的左对齐布局。Returns: 无。Raises: XAML 加载错误。
    inline void AppendDockPin(const winrt::Windows::UI::Xaml::Controls::Grid& slot, bool folder)
    {
        using namespace winrt::Windows::UI::Xaml;
        const auto pin = Markup::XamlReader::Load(LR"(<Path xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
            Width="9" Height="9" Stretch="Uniform" IsHitTestVisible="False"
            Fill="{ThemeResource SystemControlHighlightAccentBrush}" Stroke="{ThemeResource SystemControlBackgroundAltHighBrush}"
            StrokeThickness="0.7" Data="M85 400 Q173 276 452 311 L604 100 L555 65 Q530 40 565 6 L983 296 Q973 339 937 326 L898 299 L746 510 Q852 745 750 868 L467 673 L117 1020 L361 600 Z"/>)").as<FrameworkElement>();
        pin.HorizontalAlignment(HorizontalAlignment::Left);
        pin.VerticalAlignment(VerticalAlignment::Center);
        pin.Margin({ folder ? 8.0 : 12.0, 8, 0, 0 });
        Automation::AutomationProperties::SetAutomationId(pin, folder ? L"DockWorkspacePin" : L"DockSessionPin");
        slot.Children().Append(pin);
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
            AppendDockPin(row, true);
        }
        // 阻止 TreeViewItem 默认双击再次反转 IsExpanded，确保每次点击只由 ItemInvoked 切换一次。
        row.DoubleTapped([](auto&&, const Input::DoubleTappedRoutedEventArgs& args) { args.Handled(true); });
        return row;
    }

    // 创建 Agent 分组标题行，仅包含图标、名称与后续挂载的展开按钮，不再展示 hover 编辑图标。
    // Args: client: 行对应的 Agent 及项目身份。
    // Returns: 可作为节点内容的行。Raises: XAML 模板或 WinRT 错误。
    inline winrt::Windows::UI::Xaml::Controls::Grid CreateDockAgentHeader(const Client& client)
    {
        using namespace winrt::Windows::UI::Xaml;
        using namespace winrt::Windows::UI::Xaml::Controls;
        const winrt::hstring name{DockAgentName(client.kind)};
        Grid row;
        Automation::AutomationProperties::SetAutomationId(row, L"DockFolderHeader");
        Automation::AutomationProperties::SetName(row, name);
        row.Tag(winrt::box_value(L"DockAgentHeader"));
        row.HorizontalAlignment(HorizontalAlignment::Stretch);
        row.Background(Media::SolidColorBrush{ winrt::Windows::UI::Colors::Transparent() });
        ColumnDefinition titleColumn;
        titleColumn.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
        ColumnDefinition toggleColumn;
        toggleColumn.Width(GridLengthHelper::FromPixels(28));
        ColumnDefinition folderColumn;
        folderColumn.Width(GridLengthHelper::FromPixels(20));
        row.ColumnDefinitions().Append(folderColumn);
        row.ColumnDefinitions().Append(titleColumn);
        row.ColumnDefinitions().Append(toggleColumn);
        TextBlock title;
        title.Text(name);
        title.TextWrapping(TextWrapping::NoWrap);
        title.TextTrimming(TextTrimming::CharacterEllipsis);
        title.MaxLines(1);
        title.VerticalAlignment(VerticalAlignment::Center);
        Grid::SetColumn(title, 1);
        row.Children().Append(title);
        const auto icon = CreateDockAgentHeaderIcon(client.kind);
        icon.VerticalAlignment(VerticalAlignment::Center);
        row.Children().Append(icon);
        // 仅在未知 Agent 回退通用聊天图标时随标题前景色联动，品牌图标保留原色并在高对比度下由主题字典回退。
        if (!FindDockAgentIconSpec(client.kind))
        {
            for (const auto& element : icon.Child().as<Canvas>().Children())
            {
                Data::Binding foreground;
                foreground.Source(title);
                foreground.Path(PropertyPath{ L"Foreground" });
                element.as<Shapes::Path>().SetBinding(Shapes::Shape::FillProperty(), foreground);
            }
        }
        // 阻止 TreeViewItem 默认双击再次反转 IsExpanded，确保快速连续点击不会互相抵消。
        row.DoubleTapped([](auto&&, const Input::DoubleTappedRoutedEventArgs& args) { args.Handled(true); });
        return row;
    }

    // 为有会话的 Agent 标题添加常驻展开按钮，图标随树节点状态更新。
    // Args: row 为 Agent 标题，node 为对应树节点。Returns: 无。Raises: XAML 错误。
    inline void AppendDockAgentSessionToggle(const winrt::Windows::UI::Xaml::Controls::Grid& row,
                                             const winrt::Microsoft::UI::Xaml::Controls::TreeViewNode& node)
    {
        using namespace winrt::Windows::UI::Xaml;
        using namespace winrt::Windows::UI::Xaml::Controls;
        if (winrt::unbox_value_or<winrt::hstring>(row.Tag(), L"") != L"DockAgentHeader" || row.Children().Size() != 2) return;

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

    // 创建透明无底色、左对齐弱化小字的展开或收起按钮，避免整行灰底色块喧宾夺主。
    // Args: expanded: 会话是否已展开；hiddenCount: 收起状态下隐藏的会话数量。Returns: 弱化样式按钮。Raises: XAML 解析错误。
    inline winrt::Windows::UI::Xaml::Controls::Button CreateDockExpandSessionsButton(bool expanded, size_t hiddenCount = 0)
    {
        using namespace winrt::Windows::UI::Xaml;
        using namespace winrt::Windows::UI::Xaml::Controls;
        const auto button = Markup::XamlReader::Load(LR"(
            <Button xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
                    Height="24" Padding="6,0,6,0" BorderThickness="0" CornerRadius="4"
                    Background="Transparent"
                    HorizontalAlignment="Stretch" HorizontalContentAlignment="Left" VerticalContentAlignment="Center"
                    AutomationProperties.AutomationId="DockExpandSessions">
                <StackPanel Orientation="Horizontal" Spacing="6" VerticalAlignment="Center" Opacity="0.72" IsHitTestVisible="False">
                    <FontIcon FontFamily="Segoe MDL2 Assets" FontSize="10" VerticalAlignment="Center" />
                    <TextBlock FontSize="11.5" VerticalAlignment="Center" />
                </StackPanel>
            </Button>)").as<Button>();
        const auto panel = button.Content().as<StackPanel>();
        const auto arrow = panel.Children().GetAt(0).as<FontIcon>();
        const auto text = panel.Children().GetAt(1).as<TextBlock>();
        const auto syncTheme = [weakArrow = winrt::make_weak(arrow), weakText = winrt::make_weak(text)](const FrameworkElement& host) {
            try
            {
                if (winrt::Windows::UI::ViewManagement::AccessibilitySettings{}.HighContrast()) return;
            }
            catch (...) {}
            const bool light = host.ActualTheme() == ElementTheme::Light;
            const Media::SolidColorBrush brush{ light
                ? winrt::Windows::UI::Color{ 0xFF, 0x1A, 0x1A, 0x1A }
                : winrt::Windows::UI::Color{ 0xFF, 0xF2, 0xF2, 0xF2 } };
            if (const auto liveArrow = weakArrow.get()) liveArrow.Foreground(brush);
            if (const auto liveText = weakText.get()) liveText.Foreground(brush);
        };
        button.Loaded([syncTheme](const winrt::Windows::Foundation::IInspectable& sender, auto&&) {
            if (const auto live = sender.try_as<FrameworkElement>()) syncTheme(live);
        });
        button.ActualThemeChanged([syncTheme](const FrameworkElement& sender, auto&&) {
            syncTheme(sender);
        });
        arrow.Glyph(expanded ? L"\uE70E" : L"\uE70D");
        const std::wstring displayText = expanded
            ? L"收起"
            : (hiddenCount > 0 ? (L"展开更多 (" + std::to_wstring(hiddenCount) + L")") : L"展开全部");
        text.Text(winrt::hstring{ displayText });
        const winrt::hstring label{ expanded
            ? L"收起会话"
            : (hiddenCount > 0 ? (L"展开更多（还有 " + std::to_wstring(hiddenCount) + L" 条）") : L"展开全部会话") };
        Automation::AutomationProperties::SetName(button, label);
        ToolTipService::SetToolTip(button, winrt::box_value(label));
        const auto setHighlight = [weakPanel = winrt::make_weak(panel)](bool active) {
            if (const auto live = weakPanel.get())
            {
                live.Opacity(active ? 1.0 : 0.72);
            }
        };
        button.PointerEntered([setHighlight](auto&&, auto&&) { setHighlight(true); });
        button.PointerExited([setHighlight](auto&&, auto&&) { setHighlight(false); });
        button.GotFocus([setHighlight](auto&&, auto&&) { setHighlight(true); });
        button.LostFocus([setHighlight](auto&&, auto&&) { setHighlight(false); });
        return button;
    }

    // 在树项处理按键前处理 Agent，方向导航不会调用会话激活。
    // Args: tree: 实际树；isAgent: 稳定节点类型判断。Returns: 无。Raises: WinRT 错误。
    inline void ConfigureDockAgentKeyboard(const winrt::Microsoft::UI::Xaml::Controls::TreeView& tree,
        std::function<bool(const winrt::Microsoft::UI::Xaml::Controls::TreeViewNode&)> isAgent,
        std::function<void(const winrt::Microsoft::UI::Xaml::Controls::TreeViewNode&)> toggle = {})
    {
        const auto contextKeyHandled = std::make_shared<bool>(false);
        tree.PreviewKeyUp([contextKeyHandled](auto&&, const winrt::Windows::UI::Xaml::Input::KeyRoutedEventArgs& args) {
            if (args.Key() == winrt::Windows::System::VirtualKey::F10 && *contextKeyHandled) { *contextKeyHandled = false; args.Handled(true); }
        });
        tree.PreviewKeyDown([contextKeyHandled, weak = winrt::make_weak(tree), isAgent = std::move(isAgent), toggle = std::move(toggle)](auto&&, const winrt::Windows::UI::Xaml::Input::KeyRoutedEventArgs& args) {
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
                else if (args.Key() == VirtualKey::Left || args.Key() == VirtualKey::Right ||
                         args.Key() == VirtualKey::Enter || args.Key() == VirtualKey::Space)
                {
                    if ((args.Key() == VirtualKey::Left && !node.IsExpanded()) ||
                        (args.Key() == VirtualKey::Right && node.IsExpanded())) return;
                    if (toggle) toggle(node);
                    else node.IsExpanded(!node.IsExpanded());
                }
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


#ifndef DOCK_PRESENTER_STANDALONE
#include "pch.h"
#else
#include <windows.h>
#undef GetCurrentTime
#endif
#include <algorithm>
#ifdef DOCK_PRESENTER_STANDALONE
#include <cstdio>
#endif
#include "DockSidebarPresenter.h"
#include <winrt/Windows.UI.Xaml.Media.h>

namespace agent_dock
{
    void DockSidebarPresenter::Begin()
    {
        _stagedKeyByAbi.clear();
        _stagedKeys.clear();
    }
    void DockSidebarPresenter::Stage(std::wstring key, const Node& node)
    {
        if (node)
        {
            _stagedKeyByAbi[winrt::get_abi(node)] = key;
        }
        _stagedKeys.insert(std::move(key));
    }
    DockSidebarPresenter::Node DockSidebarPresenter::Resolve(const Node& node) const
    {
        if (!node) return nullptr;
        if (const auto found = _stagedKeyByAbi.find(winrt::get_abi(node)); found != _stagedKeyByAbi.end())
        {
            if (const auto resolved = _nodes.find(found->second); resolved != _nodes.end())
                return resolved->second;
        }
        return nullptr;
    }
    // 按目标顺序调整集合，仅在成员确实变化时移除，调用方已清除原生选择。
    // Args: target/desired: 实际集合与目标。Returns: 无。Raises: WinRT 错误。
    void DockSidebarPresenter::_FocusBeforeRemove(const Node& node)
    {
        if (!_tree || !_tree.XamlRoot()) return;
        const auto container = _tree.ContainerFromNode(node);
        if (!container) return;
        auto focus = winrt::Windows::UI::Xaml::Input::FocusManager::GetFocusedElement(_tree.XamlRoot()).try_as<winrt::Windows::UI::Xaml::DependencyObject>();
        while (focus)
        {
            if (focus == container) { _tree.Focus(winrt::Windows::UI::Xaml::FocusState::Programmatic); return; }
            focus = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetParent(focus);
        }
    }
    void DockSidebarPresenter::_Sync(const winrt::Windows::Foundation::Collections::IVector<Node>& target, const std::vector<Node>& desired)
    {
        for (uint32_t i = 0; i < desired.size(); ++i)
        {
            if (i < target.Size() && target.GetAt(i) == desired[i]) continue;
            uint32_t existing{};
            if (target.IndexOf(desired[i], existing)) { _FocusBeforeRemove(target.GetAt(existing)); target.RemoveAt(existing); }
            target.InsertAt(i, desired[i]);
        }
        // WinUI TreeViewNodeVector.RemoveAtEnd 会误删索引 1；显式索引避免删错节点及最后一项越界。
        // 见 microsoft/microsoft-ui-xaml#10239；RemoveAt 不改变保留节点的展开状态。
        while (target.Size() > desired.size())
        {
            const auto index=target.Size()-1;
            _FocusBeforeRemove(target.GetAt(index));
            target.RemoveAt(index);
        }
    }
    // 递归复用稳定节点，更新内容与子级。Args: candidate: 候选。Returns: 实际节点。Raises: WinRT 错误。
    DockSidebarPresenter::Node DockSidebarPresenter::_Apply(const Node& candidate)
    {
        std::wstring key;
        if (const auto it = _stagedKeyByAbi.find(winrt::get_abi(candidate)); it != _stagedKeyByAbi.end())
        {
            key = it->second;
        }
        const auto found = _nodes.find(key);
        Node node = found == _nodes.end() ? Node{} : found->second;
        const bool project = key.starts_with(L"project/") && IsDockFolderHeader(candidate.Content());
        if (!project && found == _nodes.end()) node.IsExpanded(_expanded.contains(key) ? _expanded.at(key) : candidate.IsExpanded());
        bool contentChanged = false;
        if (node.Content() != candidate.Content())
        {
            const auto previousHeader = node.Content().try_as<winrt::Windows::UI::Xaml::Controls::Grid>();
            const auto nextHeader = candidate.Content().try_as<winrt::Windows::UI::Xaml::Controls::Grid>();
            if (!project && IsDockFolderHeader(previousHeader) && IsDockFolderHeader(nextHeader) &&
                winrt::Windows::UI::Xaml::Automation::AutomationProperties::GetName(previousHeader) ==
                    winrt::Windows::UI::Xaml::Automation::AutomationProperties::GetName(nextHeader) &&
                (previousHeader.Children().Size() == nextHeader.Children().Size() ||
                 (previousHeader.Children().Size() == 3 && nextHeader.Children().Size() == 2 &&
                  winrt::Windows::UI::Xaml::Automation::AutomationProperties::GetAutomationId(previousHeader.Children().GetAt(2)) == L"DockAgentSessionToggle")))
            {
            }
            else
            {
                node.Content(candidate.Content());
                contentChanged = true;
            }
        }
        std::vector<Node> children;
        for (const auto& child : candidate.Children()) children.push_back(_Apply(child));
        const bool hadChildren = node.HasChildren() || node.HasUnrealizedChildren();
        _Sync(node.Children(), children);
        if (project)
        {
            node.HasUnrealizedChildren(children.empty());
            node.IsExpanded(candidate.IsExpanded());
        }
        const bool hasChildrenNow = node.HasChildren() || node.HasUnrealizedChildren();
        if (const auto header = node.Content().try_as<winrt::Windows::UI::Xaml::Controls::Grid>(); IsDockFolderHeader(header))
            AppendDockAgentSessionToggle(header, node);
        if (_tree && (contentChanged || hadChildren != hasChildrenNow))
        {
            if (const auto container = _tree.ContainerFromNode(node).try_as<winrt::Microsoft::UI::Xaml::Controls::TreeViewItem>())
            {
                SyncDockTreeItemContainer(_tree, container, node);
            }
        }
        _nodes[key] = node;
        return node;
    }
    void DockSidebarPresenter::Render(const Tree& tree, const std::vector<Node>& roots)
    {
        _tree = tree;
        tree.SelectedNodes().Clear();
        tree.SelectionMode(winrt::Microsoft::UI::Xaml::Controls::TreeViewSelectionMode::None);
        for (const auto& [key, node] : _nodes) _expanded[key] = node.IsExpanded();
        std::vector<Node> desired;
        for (const auto& root : roots) desired.push_back(_Apply(root));
        _Sync(tree.RootNodes(), desired);
        std::erase_if(_nodes, [&](const auto& entry) {
            return !_stagedKeys.contains(entry.first);
        });
    }
    void DockSidebarPresenter::Select(const Node& node)
    {
        using namespace winrt::Windows::UI::Xaml;
        const auto paint = [&](const Node& value, bool selected) {
            if (!value) return;
            if (const auto control = value.Content().try_as<Controls::Control>())
                Automation::AutomationProperties::SetItemStatus(control, selected ? L"已选中" : L"");
            if (_tree)
                PaintDockSessionRow(_tree.ContainerFromNode(value).try_as<winrt::Microsoft::UI::Xaml::Controls::TreeViewItem>(), selected);
        };
        paint(_selected, false);
        if (_selected != node && node)
        {
            for (auto parent = node.Parent(); parent; parent = parent.Parent()) parent.IsExpanded(true);
            if (const auto element = node.Content().try_as<FrameworkElement>()) element.StartBringIntoView();
        }
        _selected = node;
        paint(_selected, true);
    }
    void DockSidebarPresenter::ToggleAgent(const Node& node) { if (node) node.IsExpanded(!node.IsExpanded()); }
}

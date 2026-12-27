#pragma once
#include "DockTreeView.h"
#include "DockSessionIcon.h"
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace agent_dock
{
    // 只维护控件身份和交互状态；所有业务意图由页面传入的回调处理。
    class DockSidebarPresenter
    {
    public:
        std::shared_ptr<DockIconHost> IconHost = std::make_shared<DockIconHost>();
        using Node = winrt::Microsoft::UI::Xaml::Controls::TreeViewNode;
        using Tree = winrt::Microsoft::UI::Xaml::Controls::TreeView;
        // 开始只读快照投影。Args: 无。Returns: 无。Raises: 无。
        void Begin();
        // 登记候选内容及稳定身份。Args: key/node: 完整来源键和候选节点。Returns: 无。Raises: 分配失败。
        void Stage(std::wstring key, const Node& node);
        // 增量应用候选树，保留展开与控件身份。Args: tree/roots: 实际树与候选根。Returns: 无。Raises: WinRT 错误。
        void Render(const Tree& tree, const std::vector<Node>& roots);
        // 返回候选节点对应的稳定控件。Args: node: 候选。Returns: 稳定节点。Raises: 身份未登记。
        Node Resolve(const Node& node) const;
        // 绘制业务选择，不设置原生选择。Args: node: 会话节点或空。Returns: 无。Raises: WinRT 错误。
        void Select(const Node& node);
        // 返回业务选中节点。Args: 无。Returns: 会话节点或空。Raises: 无。
        Node SelectedNode() const { return _selected; }
        // 仅切换组展开。Args: node: Agent 组。Returns: 无。Raises: WinRT 错误。
        static void ToggleAgent(const Node& node);
    private:
        Node _selected{nullptr};
        Tree _tree{nullptr};
        std::map<std::wstring, Node> _nodes;
        std::map<std::wstring, bool> _expanded;
        std::unordered_map<void*, std::wstring> _stagedKeyByAbi;
        std::unordered_set<std::wstring> _stagedKeys;
        // 复用递归节点。Args: candidate: 本轮内容。Returns: 稳定节点。Raises: WinRT 错误。
        Node _Apply(const Node& candidate);
        // 删除含键盘焦点的行前交还树控件焦点。Args: node: 待移除节点。Returns: 无。Raises: WinRT 错误。
        void _FocusBeforeRemove(const Node& node);
        // 调整已清除原生选择的集合。Args: target/desired: 实际及目标集合。Returns: 无。Raises: WinRT 错误。
        void _Sync(const winrt::Windows::Foundation::Collections::IVector<Node>& target, const std::vector<Node>& desired);
    };
}

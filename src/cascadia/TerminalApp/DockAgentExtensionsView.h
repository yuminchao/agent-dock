#pragma once
#include "DockAgentExtensions.h"
#include "DockTreeView.h"
#include <shlobj.h>

namespace agent_dock::extensions
{
    using namespace winrt::Windows::UI::Xaml::Controls;

    // 创建可折行的主题文本。Args: value 为内容，size 为字号。Returns: 文本控件。Raises: XAML 错误。
    inline TextBlock Label(const std::wstring& value, double size = 14)
    {
        TextBlock text;
        text.Text(value);
        text.FontSize(size);
        text.TextWrapping(winrt::Windows::UI::Xaml::TextWrapping::Wrap);
        return text;
    }

    struct View
    {
        fs::path project;
        Catalog catalog;
        AgentKind selected{ AgentKind::Codex };
        StackPanel tabs, rows;
        Button refresh;
        TextBox search;
        TextBlock status;

        // 过滤名称和描述。Args: 无。Returns: 更新当前列表。Raises: XAML 错误。
        void Render()
        {
            rows.Children().Clear();
            if (catalog.empty()) return;
            const auto& inventory = catalog.at(selected);
            status.Text(inventory.incomplete ? L"部分配置无法读取，已显示其余结果。" : L"");
            const auto query = search.Text();
            for (const auto* list : { &inventory.servers, &inventory.skills })
            {
                const bool servers = list == &inventory.servers;
                const auto heading = Label(servers ? L"MCP 工具" : L"Skills", 18);
                rows.Children().Append(heading);
                if (servers) rows.Children().Append(Label(L"Agent Dock 在会话启动时注入 agent_dock_memory，此处仅统计配置文件中的服务。", 12));
                size_t matches = 0;
                for (const auto& item : *list)
                {
                    if (!query.empty() && FindStringOrdinal(FIND_FROMSTART, (item.name + L" " + item.detail).c_str(), -1, query.c_str(), -1, TRUE) < 0)
                        continue;
                    ++matches;
                    rows.Children().Append(Label(item.name + L"  ·  " + item.source, 15));
                    if (!item.detail.empty())
                    {
                        auto detail = Label(item.detail, 13);
                        detail.MaxLines(2);
                        detail.Opacity(0.75);
                        rows.Children().Append(detail);
                    }
                }
                heading.Text(std::wstring(servers ? L"MCP 工具" : L"Skills") + L"（" + std::to_wstring(matches) + L"）");
                if (!matches) rows.Children().Append(Label(query.empty() ? L"暂无配置" : L"没有匹配项"));
            }
        }

        // 在后台扫描并回到原窗口线程。Args: weak 为面板状态弱引用。Returns: 异步更新。Raises: 异常在界面内处理。
        static winrt::fire_and_forget Reload(std::weak_ptr<View> weak)
        {
            try
            {
                winrt::apartment_context ui;
                fs::path projectPath;
                {
                    auto view = weak.lock();
                    if (!view || !view->refresh.IsEnabled()) co_return;
                    view->refresh.IsEnabled(false);
                    view->status.Text(L"正在扫描…");
                    projectPath = view->project;
                }
                co_await winrt::resume_background();
                Catalog result;
                try
                {
                    wil::unique_cotaskmem_string profile;
                    THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile, KF_FLAG_DONT_VERIFY, nullptr, profile.put()));
                    result = Scan(profile.get(), projectPath);
                }
                catch (...) { result.clear(); }
                co_await ui;
                const auto view = weak.lock();
                if (!view) co_return;
                view->refresh.IsEnabled(true);
                if (result.empty())
                {
                    view->status.Text(L"扫描失败，请刷新重试。");
                    co_return;
                }
                view->catalog = std::move(result);
                view->tabs.Children().Clear();
                for (const auto& [kind, inventory] : view->catalog)
                {
                    Button button;
                    StackPanel panel;
                    StackPanel title;
                    title.Orientation(Orientation::Horizontal);
                    title.Spacing(6);
                    title.Children().Append(CreateDockAgentHeaderIcon(kind));
                    title.Children().Append(Label(DockAgentName(kind)));
                    panel.Children().Append(title);
                    panel.Children().Append(Label(std::to_wstring(inventory.skills.size()) + L" Skills · " + std::to_wstring(inventory.servers.size()) + L" MCP", 12));
                    button.Content(panel);
                    button.IsEnabled(kind != view->selected);
                    button.Click([weak, agent = kind](auto&& sender, auto&&) {
                        if (auto current = weak.lock())
                        {
                            current->selected = agent;
                            for (const auto& child : current->tabs.Children())
                                child.as<Button>().IsEnabled(child != sender.template as<winrt::Windows::UI::Xaml::UIElement>());
                            current->Render();
                        }
                    });
                    view->tabs.Children().Append(button);
                }
                view->Render();
            }
            catch (...) { /* 窗口可能在后台扫描期间关闭。 */ }
        }
    };

    // 构造设置浮层中的扩展页。Args: project 为当前项目路径。Returns: 页面根节点。Raises: XAML 错误。
    inline StackPanel CreateView(const fs::path& project)
    {
        StackPanel root, header;
        root.Spacing(10);
        root.MaxWidth(870);
        root.HorizontalAlignment(winrt::Windows::UI::Xaml::HorizontalAlignment::Left);
        auto state = std::make_shared<View>();
        state->project = project;
        header.Orientation(Orientation::Horizontal);
        header.Spacing(12);
        header.Children().Append(Label(L"Agent 扩展", 24));
        state->refresh.Content(winrt::box_value(L"刷新"));
        header.Children().Append(state->refresh);
        root.Children().Append(header);
        root.Children().Append(Label(project.empty() ? L"全局配置" : L"全局 + 当前项目：" + project.filename().wstring()));
        state->tabs.Orientation(Orientation::Horizontal);
        state->tabs.Spacing(6);
        root.Children().Append(state->tabs);
        state->search.PlaceholderText(L"搜索名称或描述");
        state->search.IsSpellCheckEnabled(false);
        root.Children().Append(state->search);
        root.Children().Append(state->status);
        state->rows.Spacing(7);
        root.Children().Append(state->rows);
        const std::weak_ptr<View> weak = state;
        state->refresh.Click([weak](auto&&, auto&&) { View::Reload(weak); });
        state->search.TextChanged([weak](auto&&, auto&&) {
            if (auto view = weak.lock()) view->Render();
        });
        root.Loaded([state](auto&&, auto&&) { View::Reload(state); });
        return root;
    }
}

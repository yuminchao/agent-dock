#pragma once
#include "DockHistoryRuntime.h"
#include "DockHistoryQuery.h"
#include "DockHistoryFilters.h"
#include "DockHistoryPages.h"
#include "DockHistoryLabels.h"
#include <filesystem>
#include <shlobj.h>

namespace agent_dock::history_ui
{
    using namespace winrt;
    using namespace winrt::Windows::UI::Xaml;
    using namespace winrt::Windows::UI::Xaml::Controls;

    struct View : std::enable_shared_from_this<View>
    {
        ContentDialog dialog;
        TextBox query, role, fromTime, toTime;
        winrt::Microsoft::UI::Xaml::Controls::TreeView sessions;
        Button browse, moreSessions, allSessions;
        TextBlock sessionLabel;
        unsigned sessionOffset{};
        std::vector<std::pair<winrt::Microsoft::UI::Xaml::Controls::TreeViewNode, Json::Value>> sessionNodes;
        std::string sessionFilter, confirmSession;
        uint64_t queryGeneration{}, confirmGeneration{};
        ComboBox scope;
        ComboBox client;
        ToggleSwitch recording;
        Button search, previous, next, locate, remove, confirm, cancel;
        std::shared_ptr<HistoryQueryCancellation> activeQuery;
        TextBlock status, details;
        ListView results;
        std::vector<Json::Value> hits;
        std::vector<std::string> clients;
        std::string workspace;
        SearchPages pages;
        Json::Value selected;

        uint64_t generation{};
        std::atomic<bool> closed{};
        bool busy{}, updating{}, confirming{}, statusKnown{};
        std::function<bool(const std::string&, const std::string&)> focus;
        std::function<void(Json::Value&)> names;

        // 使用纯文本控件，服务正文永不参与标记或终端解释。
        // Args: text: 原始文本。 Returns: 可换行控件。 Raises: XAML 错误。
        static TextBlock Text(const hstring& text)
        {
            TextBlock block;
            block.Text(text);
            block.TextWrapping(TextWrapping::Wrap);
            block.IsTextSelectionEnabled(true);
            return block;
        }
        // 创建带可访问名称的按钮。
        // Args: label: 按钮文本。 Returns: 按钮。 Raises: XAML 错误。
        static Button Action(const wchar_t* label)
        {
            Button button;
            button.Content(box_value(label));
            return button;
        }
        // 更新操作可用状态；关闭对话框始终可用。
        // Args: value: 是否请求中。 Returns: 无。 Raises: XAML 错误。
        void Busy(bool value)
        {
            busy = value;
            cancel.IsEnabled(value && activeQuery && !activeQuery->IsCancelled());
            search.IsEnabled(!value);
            previous.IsEnabled(!value && pages.CanMove(false));
            next.IsEnabled(!value && pages.CanMove(true));
            allSessions.IsEnabled(!value);
            scope.IsEnabled(!value);
            client.IsEnabled(!value);
            query.IsEnabled(!value);
            role.IsEnabled(!value); fromTime.IsEnabled(!value); toTime.IsEnabled(!value);
            browse.IsEnabled(!value); moreSessions.IsEnabled(!value && sessionNodes.size() == 20); sessions.IsEnabled(!value);
            recording.IsEnabled(!value && statusKnown);
            results.IsEnabled(!value);
            locate.IsEnabled(!value && !selected.isNull());
            remove.IsEnabled(!value && !selected.isNull());
            confirm.IsEnabled(!value && confirming);
        }
        // 清除过期命中、上下文和精确删除确认，保留用户过滤输入。
        // Args: 无。 Returns: 无。 Raises: XAML 错误。
        void Invalidate()
        {
            ++queryGeneration; ++generation; pages.Invalidate();
            confirming = false; confirmSession.clear(); selected = Json::Value{};
            confirm.Visibility(Visibility::Collapsed); hits.clear();
            results.Items().Clear(); details.Text(L"");
            Busy(false);
        }
        // 从真实服务分页读取会话摘要，范围必须由用户明确授权。
        // Args: reset: 是否重置页码。 Returns: 无。 Raises: 无。
        void Browse(bool reset)
        {
            if (closed || busy) return;
            if (workspace.empty() && scope.SelectedIndex() != 1) { status.Text(L"请明确选择全部项目"); return; }
            if (reset) { sessionOffset = 0; sessionFilter.clear(); sessionLabel.Text(L"当前会话：全部会话"); Invalidate(); }
            Json::Value p{ Json::objectValue }; p["offset"] = sessionOffset; p["limit"] = 20;
            if (scope.SelectedIndex() != 1) p["workspace_id"] = workspace;
            const auto index = client.SelectedIndex(); if (index > 0) p["client_id"] = clients.at(index - 1);
            Run(shared_from_this(), "refresh_sessions", p);
        }
        // 从当前控件快照建立一次查询；翻页复用该快照。
        // Args: reset: 是否开始新查询。 Returns: 无。 Raises: 无（错误显示在状态中）。
        void Search(bool reset)
        {
            if (closed || busy) return;
            try
            {
                if (!reset) return;
                ++queryGeneration;
                const auto index = client.SelectedIndex();
                auto searchParams = history_ui::Search(to_string(query.Text()), workspace, scope.SelectedIndex() == 1,
                    index > 0 ? clients.at(index - 1) : std::string{}, 0);
                Filters(searchParams, to_string(role.Text()), to_string(fromTime.Text()), to_string(toTime.Text()));
                if (!sessionFilter.empty()) searchParams["session_id"] = sessionFilter;
                const auto request = pages.Begin(std::move(searchParams));
                selected = Json::Value{};
                hits.clear();
                results.Items().Clear();
                confirming = false;
                confirm.Visibility(Visibility::Collapsed);
                details.Text(L"");
                Run(shared_from_this(), "refresh_search", request);
            }
            catch (...) { status.Text(L"请检查范围及本地起止时间（YYYY-MM-DD HH:MM，起始不能晚于结束）"); Busy(false); }
        }
        // 只根据当前成功请求快照生成分页，不读取或复用失效意图。
        // Args: forward: 是否下一页。 Returns: 无。 Raises: XAML 错误。
        void Page(bool forward)
        {
            if (closed || busy) return;
            const auto request = pages.Move(forward);
            if (!request) return;
            selected = Json::Value{}; confirming = false; confirmSession.clear();
            confirm.Visibility(Visibility::Collapsed); hits.clear(); results.Items().Clear(); details.Text(L"");
            Run(shared_from_this(), "refresh_search", *request);
        }
        // 后台请求完成后回到 UI，过期与已关闭视图不再写入。
        // Args: self: 业务期间生命周期；method: 操作；params: 参数快照。
        // Returns: 异步完成。 Raises: 无（错误转换为可重试状态）。
        static safe_void_coroutine Run(std::shared_ptr<View> self, std::string method, Json::Value params)
        {
            if (self->closed || self->busy) co_return;
            const auto dispatcher = self->dialog.Dispatcher();
            const auto generation = ++self->generation;
            const auto cancellable = method == "refresh_search" || method == "refresh_sessions" || method == "context";
            auto cancellation = cancellable ? HistoryQueryCancellation::Create() : nullptr;
            if (cancellable && !cancellation) { self->status.Text(L"无法创建查询取消事件，请重试"); co_return; }
            self->activeQuery = cancellation;
            self->Busy(true);
            self->status.Text(L"正在读取本地历史…");
            HistoryHostResult response;
            std::optional<bool> enabled;
            co_await resume_background();
            try { {
                if (method == "refresh_search" || method == "refresh_sessions") {
                    response = Exchange("status", Json::Value{ Json::objectValue }, cancellation);
                    if (response.ok() && response.response["result"]["enabled"].isBool()) {
                        enabled = response.response["result"]["enabled"].asBool();
                        response = Exchange(method == "refresh_search" ? "search" : "list_sessions", std::move(params), cancellation);
                    }
                } else response = Exchange(method, std::move(params), cancellation);
            } }
            catch (...) { response = { HistoryHostError::Unavailable, {}, L"历史服务无法启动或数据目录不可用，请重试" }; }
            if (cancellation) cancellation->Complete();
            co_await resume_foreground(dispatcher);
            if (self->closed || generation != self->generation) co_return;
            if (self->activeQuery == cancellation) self->activeQuery.reset();
            try
            {
                if (enabled) { self->updating = true; self->recording.IsOn(*enabled); self->updating = false; self->statusKnown = true; }
                self->Busy(false);
                if (!response.ok())
                {
                    if (method == "set_recording") { self->statusKnown = false; self->Busy(false); }
                    if (response.error == HistoryHostError::Cancelled) { self->pages.Invalidate(); self->Busy(false); self->status.Text(L"查询已取消"); co_return; }
                    self->status.Text(response.error == HistoryHostError::Timeout ? L"历史服务超时，结果未知，请刷新确认（不要直接重复删除）" : response.message.empty() ? L"历史服务不可用，请重试" : hstring{ response.message });
                    co_return;
                }
                if (response.response.isMember("error"))
                {
                    if (method == "set_recording") { self->statusKnown = false; self->Busy(false); }
                    const auto& error = response.response["error"];
                    if (error["code"] == "Cancelled") { self->pages.Invalidate(); self->Busy(false); self->status.Text(L"查询已取消"); co_return; }
                    self->status.Text(error["code"].asString() == "Timeout" ? L"历史请求超时，结果未知，请刷新确认（不要直接重复删除）" :
                        to_hstring(error["code"].asString() + ": " + error["message"].asString()));
                    co_return;
                }
                const auto& result = response.response["result"];
                if (method == "refresh_search")
                {
                    if (!result["hits"].isArray() || result["hits"].size() > 20) throw std::invalid_argument("hits");
                    std::vector<Json::Value> parsed;
                    for (const auto& hit : result["hits"]) { RowId(hit);auto display=hit;if(self->names)self->names(display);parsed.push_back(std::move(display)); }
                    self->hits = std::move(parsed);
                    self->pages.Complete(static_cast<unsigned>(self->hits.size()));
                    self->results.Items().Clear();
                    for (const auto& hit : self->hits)
                    {
                        auto label = hit["workspace_name"].asString() + " / " + hit["agent_kind"].asString() + " / " + hit["session_name"].asString() +
                            "\n本地时间: " + DisplayTime(hit["occurred_at_ms"].asInt64()) + "\n" + hit["snippet"].asString();
                        self->results.Items().Append(Text(to_hstring(label)));
                    }
                    self->status.Text(self->hits.empty() ? L"尚无已采集消息／未找到匹配记录。请检查会话采集状态和录制开关。" :
                        hstring{ L"第 " + std::to_wstring(self->pages.Offset() / 20 + 1) + L" 页；每页 20 条。翻页期间新记录可能改变排序。" });
                }
                else if (method == "refresh_sessions")
                {
                    if (!result["sessions"].isArray() || result["sessions"].size() > 20) throw std::invalid_argument("sessions");
                    std::vector<Json::Value> rows;
                    for (const auto& row : result["sessions"]) {
                        for (auto key : { "id", "workspace_id", "workspace_name", "client_id", "agent_kind", "session_name" })
                            if (!row[key].isString()) throw std::invalid_argument("session field");
                        if ((!row["native_session_id"].isNull() && !row["native_session_id"].isString()) || (row["message_count"].type() != Json::uintValue && row["message_count"].type() != Json::intValue) || !row["message_count"].isUInt64() ||
                            (!row["last_message_at"].isNull() && row["last_message_at"].type() != Json::intValue && row["last_message_at"].type() != Json::uintValue) || (!row["last_message_at"].isNull() && !row["last_message_at"].isInt64())) throw std::invalid_argument("session count/time");
                        auto display=row;if(self->names)self->names(display);rows.push_back(std::move(display));
                    }
                    self->sessions.RootNodes().Clear(); self->sessionNodes.clear();
                    std::map<std::string, winrt::Microsoft::UI::Xaml::Controls::TreeViewNode> projects, agents;
                    for (const auto& row : rows) {
                        const auto project = row["workspace_id"].asString(); const auto agent = project + "/" + row["client_id"].asString();
                        if (!projects.contains(project)) { winrt::Microsoft::UI::Xaml::Controls::TreeViewNode node; node.Content(box_value(to_hstring(row["workspace_name"].asString()))); node.IsExpanded(true); projects[project] = node; self->sessions.RootNodes().Append(node); }
                        if (!agents.contains(agent)) { winrt::Microsoft::UI::Xaml::Controls::TreeViewNode node; node.Content(box_value(to_hstring(row["agent_kind"].asString()))); node.IsExpanded(true); agents[agent] = node; projects[project].Children().Append(node); }
                        winrt::Microsoft::UI::Xaml::Controls::TreeViewNode node;
                        node.Content(box_value(to_hstring(row["session_name"].asString() + " (" + std::to_string(row["message_count"].asUInt64()) + " 条消息)")));
                        agents[agent].Children().Append(node); self->sessionNodes.emplace_back(node, row);
                    }
                    self->status.Text(rows.empty() ? L"此页暂无已登记历史会话。" : L"项目 → Agent → 会话；本页最多 20 个会话，选择会话搜索其消息。");
                    self->moreSessions.IsEnabled(rows.size() == 20);
                }
                else if (method == "context")
                {
                    if (!result["messages"].isArray()) throw std::invalid_argument("messages");
                    std::string text;
                    for (const auto& message : result["messages"])
                    {
                        for (auto key : { "role", "text", "workspace_id", "client_id", "session_id", "pane_id", "native_session_id" })
                            if (!message[key].isString()) throw std::invalid_argument("message");
                        if (!message["occurred_at_ms"].isInt64()) throw std::invalid_argument("time");
                        auto display=message;if(self->names)self->names(display);
                        text += "[" + message["role"].asString() + "] 本地时间: " + DisplayTime(message["occurred_at_ms"].asInt64()) +
                            "\n来源: " + (display["workspace_name"].isString()?display["workspace_name"].asString():message["workspace_id"].asString()) + " / " + message["client_id"].asString() + " / " + (display["session_name"].isString()?display["session_name"].asString():message["session_id"].asString()) +
                            " / pane=" + message["pane_id"].asString() + " / native=" + message["native_session_id"].asString() + "\n" + message["text"].asString() + "\n";
                        if (!message["content_blocks"].isNull()) text += message["content_blocks"].toStyledString() + "\n";
                        text += "\n";
                    }
                    self->details.Text(text.empty() ? L"该消息已清除。" : to_hstring(text));
                    self->status.Text(L"上下文仅显示同来源消息（前后各 5 条）。");
                }
                else if (method == "status" || method == "set_recording")
                {
                    if (!result["enabled"].isBool()) throw std::invalid_argument("enabled");
                    self->statusKnown = true; self->updating = true;
                    self->recording.IsOn(result["enabled"].asBool());
                    self->updating = false;
                    self->status.Text(L"录制设置已读取；关闭录制仍可搜索和删除历史。重新开启不补采。");
                    if (method == "status") self->Search(true);
                }
                else if (method == "delete_session")
                {
                    if (!result["deleted"].isBool() || !result["deleted"].asBool()) throw std::invalid_argument("deleted");
                    self->Search(true);
                }
                self->Busy(self->busy);
            }
            catch (...) { self->updating = false; self->status.Text(L"历史服务响应无效，请刷新确认操作结果。"); self->Busy(false); }
        }
        // 构建只读搜索与结构化上下文视图，所有事件弱持有状态。
        // Args: current: 当前项目；options: 客户端过滤选项；focusSession: 本窗口定位回调。
        // Returns: 对话框状态。 Raises: XAML 错误。
        static std::shared_ptr<View> Create(std::string current, const std::vector<std::pair<std::string, std::wstring>>& options,
            std::function<bool(const std::string&, const std::string&)> focusSession, std::function<void(Json::Value&)> names = {})
        {
            auto self = std::make_shared<View>();
            self->workspace = std::move(current);
            self->focus = std::move(focusSession);
            self->names = std::move(names);
            self->dialog.Title(box_value(L"聊天历史"));
            self->dialog.CloseButtonText(L"关闭");
            self->dialog.MaxWidth(1000);
            StackPanel content;
            content.Width(760);
            content.Spacing(8);
            self->query.PlaceholderText(L"字面搜索（最多 256 字符；空查询浏览已采集消息）");
            self->query.MaxLength(256);
            self->role.PlaceholderText(L"角色过滤（留空为全部；如 user、assistant）");
            self->fromTime.PlaceholderText(L"起始本地时间 YYYY-MM-DD HH:MM（可选）");
            self->toTime.PlaceholderText(L"结束本地时间 YYYY-MM-DD HH:MM（可选）");
            self->browse = Action(L"浏览会话／刷新"); self->moreSessions = Action(L"下一页会话");
            self->sessions.Height(130);
            self->allSessions = Action(L"全部会话"); self->sessionLabel = Text(L"当前会话：全部会话");
            self->scope.Items().Append(box_value(L"当前项目"));
            self->scope.Items().Append(box_value(L"全部项目"));
            self->scope.SelectedIndex(0);
            self->client.Items().Append(box_value(L"全部 Agent"));
            self->client.SelectedIndex(0);
            for (const auto& [id, label] : options) { self->clients.push_back(id); self->client.Items().Append(box_value(hstring{ label })); }
            self->recording.Header(box_value(L"记录聊天历史（独立于长期记忆）"));
            self->recording.IsEnabled(false);
            self->search = Action(L"搜索／重试");
            self->cancel = Action(L"取消查询");
            self->cancel.Click([weak = std::weak_ptr<View>{self}](auto&&, auto&&) { if (auto s = weak.lock(); s && s->busy && s->activeQuery) { s->activeQuery->Cancel(); s->cancel.IsEnabled(false); s->status.Text(L"正在取消…"); } });
            self->previous = Action(L"上一页"); self->next = Action(L"下一页");
            self->locate = Action(L"定位当前窗口会话"); self->remove = Action(L"删除选中会话历史");
            self->confirm = Action(L"确认删除聊天历史（长期记忆不受影响）");
            self->confirm.Visibility(Visibility::Collapsed);
            self->results.Height(190);
            self->results.SelectionMode(ListViewSelectionMode::Single);
            self->details = Text(L""); self->status = Text(L"");
            ScrollViewer context;
            context.Height(220); context.Content(self->details);
            context.HorizontalScrollBarVisibility(ScrollBarVisibility::Disabled);
            for (const auto& control : { self->scope.as<UIElement>(), self->client.as<UIElement>(), self->query.as<UIElement>(), self->role.as<UIElement>(), self->fromTime.as<UIElement>(), self->toTime.as<UIElement>(), self->recording.as<UIElement>() }) content.Children().Append(control);
            StackPanel actions; actions.Orientation(Orientation::Horizontal); actions.Spacing(8);
            for (const auto& button : { self->search, self->previous, self->next, self->cancel }) actions.Children().Append(button);
            content.Children().Append(self->sessionLabel); content.Children().Append(self->allSessions); content.Children().Append(self->browse); content.Children().Append(self->moreSessions); content.Children().Append(self->sessions);
            content.Children().Append(actions); content.Children().Append(self->status); content.Children().Append(self->results);
            StackPanel selectionActions; selectionActions.Orientation(Orientation::Horizontal); selectionActions.Spacing(8);
            selectionActions.Children().Append(self->locate); selectionActions.Children().Append(self->remove);
            content.Children().Append(selectionActions); content.Children().Append(self->confirm); content.Children().Append(context);
            content.Children().Append(Text(L"删除只清除本地聊天历史，不删除长期记忆、CLI 原始文件或会话登记。"));
            ScrollViewer outer; outer.MaxHeight(780); outer.Content(content);
            outer.HorizontalScrollBarVisibility(ScrollBarVisibility::Disabled);
            self->dialog.Content(outer);
            const std::weak_ptr<View> weak = self;
            self->search.Click([weak](auto&&, auto&&) { if (auto s = weak.lock()) { s->Search(true); } });
            self->query.TextChanged([weak](auto&&, auto&&) { if (auto s = weak.lock()) s->Invalidate(); });
            for (const auto& box : { self->role, self->fromTime, self->toTime }) box.TextChanged([weak](auto&&, auto&&) { if (auto s = weak.lock()) s->Invalidate(); });
            self->scope.SelectionChanged([weak](auto&&, auto&&) { if (auto s = weak.lock()) { s->sessionFilter.clear(); s->sessionLabel.Text(L"当前会话：全部会话"); s->sessions.RootNodes().Clear(); s->sessionNodes.clear(); s->Invalidate(); } });
            self->client.SelectionChanged([weak](auto&&, auto&&) { if (auto s = weak.lock()) { s->sessionFilter.clear(); s->sessionLabel.Text(L"当前会话：全部会话"); s->sessions.RootNodes().Clear(); s->sessionNodes.clear(); s->Invalidate(); } });
            self->browse.Click([weak](auto&&, auto&&) { if (auto s = weak.lock()) s->Browse(true); });
            self->moreSessions.Click([weak](auto&&, auto&&) { if (auto s = weak.lock()) { s->sessionOffset += 20; s->Browse(false); } });
            self->sessions.ItemInvoked([weak](auto&&, const winrt::Microsoft::UI::Xaml::Controls::TreeViewItemInvokedEventArgs& args) {
                if (auto s = weak.lock()) for (const auto& [node, row] : s->sessionNodes) if (node == args.InvokedItem().try_as<winrt::Microsoft::UI::Xaml::Controls::TreeViewNode>()) {
                    s->Invalidate(); s->sessionFilter = row["id"].asString(); s->sessionLabel.Text(to_hstring("当前会话：" + row["workspace_name"].asString() + " / " + row["agent_kind"].asString() + " / " + row["session_name"].asString() + " [" + s->sessionFilter + "]（关键字、角色和时间继续限定此会话）")); s->Search(true); break;
                }
            });
            self->allSessions.Click([weak](auto&&, auto&&) { if (auto s = weak.lock()) { s->sessionFilter.clear(); s->sessionLabel.Text(L"当前会话：全部会话"); s->Invalidate(); s->Search(true); } });
            self->previous.Click([weak](auto&&, auto&&) { if (auto s = weak.lock()) s->Page(false); });
            self->next.Click([weak](auto&&, auto&&) { if (auto s = weak.lock()) s->Page(true); });
            self->recording.Toggled([weak](auto&&, auto&&) { if (auto s = weak.lock(); s && !s->updating && !s->busy && !s->closed) { Json::Value p; p["enabled"] = s->recording.IsOn(); Run(s, "set_recording", p); } });
            self->results.SelectionChanged([weak](auto&&, auto&&) {
                if (auto s = weak.lock(); s && !s->busy && !s->closed)
                {
                    const auto index = s->results.SelectedIndex();
                    if (index < 0 || static_cast<size_t>(index) >= s->hits.size()) return;
                    s->selected = s->hits[index];
                    s->confirming = false; s->confirmSession.clear(); s->details.Text(L""); s->confirm.Visibility(Visibility::Collapsed);
                    Json::Value p; p["message_row_id"] = RowId(s->selected); p["before"] = 5; p["after"] = 5;
                    Run(s, "context", p);
                }
            });
            self->locate.Click([weak](auto&&, auto&&) { if (auto s = weak.lock(); s && !s->selected.isNull()) {
                if (s->focus(s->selected["workspace_id"].asString(), s->selected["session_id"].asString())) s->dialog.Hide();
                else s->status.Text(L"当前窗口没有该运行会话；可能已退出或在其他窗口。历史仍可阅读，不会自动恢复会话。");
            } });
            self->remove.Click([weak](auto&&, auto&&) { if (auto s = weak.lock()) { s->confirming = true; s->confirmSession = s->selected["session_id"].asString(); s->confirmGeneration = s->queryGeneration;
                s->confirm.Content(box_value(to_hstring("确认删除：" + s->selected["workspace_name"].asString() + " / " + s->selected["agent_kind"].asString() + " / " + s->selected["session_name"].asString() + " [" + s->confirmSession + "]（长期记忆不受影响）")));
                s->confirm.Visibility(Visibility::Visible); s->Busy(false); } });
            self->confirm.Click([weak](auto&&, auto&&) { if (auto s = weak.lock(); s && s->confirming && !s->selected.isNull() && s->confirmGeneration == s->queryGeneration && s->confirmSession == s->selected["session_id"].asString()) {
                s->confirming = false;
                s->confirm.Visibility(Visibility::Collapsed);
                Json::Value p; p["session_id"] = s->selected["session_id"]; Run(s, "delete_session", p);
            } });
            self->dialog.Opened([weak](auto&&, auto&&) { if (auto s = weak.lock()) Run(s, "status", Json::Value{ Json::objectValue }); });
            self->dialog.Closed([weak](auto&&, auto&&) { if (auto s = weak.lock()) { s->closed = true; ++s->generation; if (s->activeQuery) s->activeQuery->Cancel(); } });
            self->Busy(false);
            return self;
        }
    };
}

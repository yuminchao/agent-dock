#include "pch.h"
#include "DockRemoteView.h"
#include <winrt/Windows.Security.Cryptography.h>

namespace agent_dock::remote_projects
{
    using namespace winrt;
    namespace Windows = winrt::Windows;
    namespace Microsoft = winrt::Microsoft;
    using namespace Windows::UI::Xaml;
    using namespace Windows::UI::Xaml::Controls;
    using namespace Microsoft::Terminal::TerminalConnection;
    using namespace Microsoft::Terminal::Control;
    using namespace remote_sync;

    // 控件连接只接收绘制文本。自动应答、焦点事件和控件输入一律终止于此。
    struct DisplayConnection : implements<DisplayConnection, ITerminalConnection>
    {
        void Initialize(Windows::Foundation::Collections::ValueSet const&) noexcept {}
        void Start() noexcept {}
        void Close() noexcept {}
        void Resize(uint32_t, uint32_t) noexcept {}
        void WriteInput(array_view<const char16_t>) noexcept {}
        guid SessionId() const noexcept { return {}; }
        ConnectionState State() const noexcept { return ConnectionState::Connected; }
        til::event<TerminalOutputHandler> TerminalOutput;
        til::typed_event<ITerminalConnection, Windows::Foundation::IInspectable> StateChanged;
    };

    struct View
    {
        Session target;
        std::shared_ptr<DockRemoteSync::Ticket> ticket;
        Grid panel;
        Border statusBanner;
        TextBlock status;
        TextBox reply;
        Grid screen;
        TermControl terminal{ nullptr };
        com_ptr<DisplayConnection> connection;
        uint64_t epoch{};
        std::wstring subscription;
        bool pending{}, ready{}, replaced{};
        DisplayFilter filter;
        std::string tail;
        std::wstring deferred;
        bool initialized{}, focusRequested{ true };

        // 更新异常/连接中状态提示条：正常连接时自动隐藏以保持沉浸式终端体验。
        void SetBanner(const wchar_t* reason)
        {
            const bool show = reason && *reason != L'\0';
            status.Text(show ? reason : L"");
            statusBanner.Visibility(show ? Visibility::Visible : Visibility::Collapsed);
        }

        // 逐帧解码并保留不完整的 UTF-8 尾部。Args: encoded 为服务器 Base64 数据。
        void Output(const std::wstring& encoded)
        {
            using Windows::Security::Cryptography::CryptographicBuffer;
            if (encoded.empty()) return;
            com_array<uint8_t> bytes;
            CryptographicBuffer::CopyToByteArray(CryptographicBuffer::DecodeFromBase64String(encoded), bytes);
            tail.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            auto end = tail.size();
            for (size_t n = 1; n <= 3 && n <= end; ++n)
            {
                const auto lead = static_cast<unsigned char>(tail[end - n]);
                if ((lead & 192) == 128) continue;
                if (lead >= 194 && n < (lead < 224 ? 2u : lead < 240 ? 3u : 4u)) end -= n;
                break;
            }
            const auto text = filter.Feed(to_hstring(std::string_view{ tail }.substr(0, end)));
            tail.erase(0, end);
            deferred += text;
            if (deferred.size() > 2 * 1024 * 1024)
            {
                deferred.clear();
                throw std::length_error{ "remote display backlog" };
            }
            Flush();
        }

        // 终端初始化完成后按到达顺序写入快照及后续输出。
        void Flush()
        {
            if (!initialized || deferred.empty()) return;
            connection->TerminalOutput.raise(array_view<const char16_t>{ reinterpret_cast<const char16_t*>(deferred.data()), static_cast<uint32_t>(deferred.size()) });
            deferred.clear();
        }
    };

    struct RemoteWindow : std::enable_shared_from_this<RemoteWindow>
    {
        weak_ref<Grid> host;
        IControlSettings settings{ nullptr };
        std::shared_ptr<DockRemoteSync> sync;
        std::vector<std::shared_ptr<View>> views;

        // 发送单次请求。Args: view 为目标，type 为操作，data 为明确提交的输入。Returns: 是否入队。
        bool Send(const View& view, const char* type, std::wstring_view data = {})
        {
            Json::Value frame;
            frame["type"] = type;
            if (view.subscription.empty())
            {
                frame["deviceId"] = to_string(std::get<1>(view.target.key));
                frame["workspaceId"] = to_string(std::get<2>(view.target.key));
                frame["sessionId"] = to_string(view.target.id);
                frame["runId"] = to_string(view.target.runId);
            }
            else frame["subscriptionId"] = to_string(view.subscription);
            if (!data.empty()) frame["data"] = to_string(data);
            return sync->SendDesktop(view.epoch, Json::writeString(Json::StreamWriterBuilder{}, frame), view.ticket);
        }

        // 回收网络线程已接收但界面尚未处理的订阅。Args: view 为原视图。
        void ReleaseTicket(View& view)
        {
            if (auto ticket = std::exchange(view.ticket, nullptr))
            {
                std::lock_guard guard{ ticket->mutex };
                view.subscription = to_hstring(ticket->subscription);
                ticket->failed = true;
            }
            if (!view.subscription.empty()) Send(view, "unsubscribe");
            view.subscription.clear();
        }

        // 失效时清空草稿并解绑。Args: view 为目标，reason 为状态。
        void Stop(View& view, const wchar_t* reason)
        {
            view.ready = view.pending = false;
            view.reply.Text(L"");
            view.reply.IsEnabled(false);
            view.SetBanner(reason);
            ReleaseTicket(view);
        }

        // 释放本机控件和订阅。Args: view 为关闭的视图。
        void Close(View& view)
        {
            Stop(view, L"");
            if (view.terminal) view.terminal.Close();
            uint32_t index{};
            if (auto root = host.get(); root && root.Children().IndexOf(view.panel, index))
                root.Children().RemoveAt(index);
            std::erase_if(views, [&](const auto& item) { return item.get() == &view; });
        }

        ~RemoteWindow()
        {
            for (auto& view : views)
                try { ReleaseTicket(*view); } catch (...) {}
        }

        // 复核在线目录。Args: view 为当前视图，state 为连接状态，catalog 为同代号全量目录。
        void Refresh(View& view, const DesktopStatus& state, const Catalog& catalog)
        {
            const auto& target = view.target;
            if (state.epoch != view.epoch)
            {
                Stop(view, L"连接中断");
                view.epoch = state.epoch;
            }
            const auto link = sync->CurrentStatus().state;
            if (state.server != std::get<0>(target.key) || state.state == DesktopState::Unauthorized ||
                state.state == DesktopState::Unsupported || link == RemoteSyncState::Disabled || link == RemoteSyncState::AuthFailed)
            {
                Close(view);
                return;
            }
            if (state.state != DesktopState::Ready || state.catalog.empty())
                return Stop(view, L"连接中断");
            if (!catalog.devices.contains(std::get<1>(target.key))) return Stop(view, L"设备离线");
            if (const auto it = catalog.sessions.find(target.key); it != catalog.sessions.end())
            {
                for (const auto& item : it->second)
                {
                    if (item.id != target.id) continue;
                    if (item.runId != target.runId || view.replaced)
                    {
                        view.replaced = true;
                        return Stop(view, L"运行实例已更换，请重新打开");
                    }
                    if (!view.pending && view.subscription.empty())
                    {
                        view.ticket = std::make_shared<DockRemoteSync::Ticket>();
                        view.pending = Send(view, "subscribe");
                        view.SetBanner(view.pending ? L"正在连接远程会话..." : L"订阅失败");
                    }
                    return;
                }
            }
            Stop(view, L"会话已结束");
        }
    };

    static std::mutex windowsMutex;
    static std::vector<std::pair<Windows::UI::Core::CoreDispatcher, std::weak_ptr<RemoteWindow>>> windows;

    std::shared_ptr<RemoteWindow> CreateViews(Grid host, IControlSettings settings, std::shared_ptr<DockRemoteSync> sync)
    {
        auto window = std::make_shared<RemoteWindow>();
        window->host = make_weak(host);
        window->settings = settings;
        window->sync = std::move(sync);
        std::lock_guard lock{ windowsMutex };
        std::erase_if(windows, [](const auto& entry) { return entry.second.expired(); });
        windows.emplace_back(host.Dispatcher(), window);
        return window;
    }

    void RemoveViews(const ProjectKey& key)
    {
        std::lock_guard lock{ windowsMutex };
        for (const auto& [dispatcher, weak] : windows)
        {
            if (weak.expired()) continue;
            dispatcher.RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal, [weak, key] {
                if (auto window = weak.lock())
                    for (auto& view : std::vector{ window->views })
                        if (view->target.key == key) window->Close(*view);
            });
        }
    }

    void HideViews(RemoteWindow& window)
    {
        for (auto& view : window.views)
        {
            view->focusRequested = false;
            view->panel.Visibility(Visibility::Collapsed);
        }
    }

    void OpenView(RemoteWindow& window, const Session& session, const std::wstring& /*title*/)
    {
        std::shared_ptr<View> selected;
        HideViews(window);
        for (auto& view : window.views)
        {
            if (view->target.key == session.key && view->target.id == session.id && view->target.runId == session.runId)
                selected = view;
            else view->panel.Visibility(Visibility::Collapsed);
        }
        if (selected)
        {
            selected->panel.Visibility(Visibility::Visible);
            selected->focusRequested = !selected->reply.Focus(FocusState::Programmatic);
            Receive(window, window.sync->Desktop().epoch, {});
            return;
        }
        auto view = std::make_shared<View>();
        view->target = session;
        window.views.push_back(view);
        auto panel = view->panel;
        Grid::SetRow(panel, 2);
        const auto bgColor = window.settings.DefaultBackground();
        panel.Background(Media::SolidColorBrush{ Windows::UI::ColorHelper::FromArgb(255, bgColor.R, bgColor.G, bgColor.B) });
        for (auto unit : { GridUnitType::Auto, GridUnitType::Star, GridUnitType::Auto })
        {
            RowDefinition row;
            row.Height({ 1, unit });
            panel.RowDefinitions().Append(row);
        }
        view->status.VerticalAlignment(VerticalAlignment::Center);
        view->status.FontSize(12);
        view->status.Opacity(0.85);
        view->status.TextTrimming(TextTrimming::CharacterEllipsis);
        view->statusBanner.Padding({ 12, 5, 12, 5 });
        view->statusBanner.Background(Media::SolidColorBrush{ Windows::UI::ColorHelper::FromArgb(32, 255, 255, 255) });
        view->statusBanner.Child(view->status);
        view->statusBanner.Visibility(Visibility::Collapsed);
        Grid::SetRow(view->statusBanner, 0);
        panel.Children().Append(view->statusBanner);
        Grid::SetRow(view->screen, 1);
        view->screen.HorizontalAlignment(HorizontalAlignment::Stretch);
        view->screen.VerticalAlignment(VerticalAlignment::Stretch);
        panel.Children().Append(view->screen);
        Grid::SetRow(view->reply, 2);
        view->reply.IsEnabled(false);
        view->reply.PlaceholderText(L"回复远程会话（Enter 发送，Shift+Enter 换行）");
        view->reply.AcceptsReturn(true);
        view->reply.MaxHeight(160);
        view->reply.Margin({ 8, 6, 8, 8 });
        panel.Children().Append(view->reply);
        const auto weak = window.weak_from_this();
        const std::weak_ptr<View> target = view;
        view->reply.PreviewKeyDown([weak, target](auto&&, const Input::KeyRoutedEventArgs& args) {
            auto owner = weak.lock();
            auto item = target.lock();
            if (!owner || !item) return;
            using Windows::System::VirtualKey;
            const auto pressed = [](VirtualKey key) {
                return ::GetKeyState(static_cast<int>(key)) < 0;
            };
            std::wstring data;
            switch (args.Key())
            {
            case VirtualKey::Enter:
                if (pressed(VirtualKey::Shift)) return;
                data = std::wstring{ item->reply.Text() } + L"\r";
                break;
            case VirtualKey::Up: data = L"\033[A"; break;
            case VirtualKey::Down: data = L"\033[B"; break;
            case VirtualKey::Right: data = L"\033[C"; break;
            case VirtualKey::Left: data = L"\033[D"; break;
            case VirtualKey::Escape: data = L"\033"; break;
            case VirtualKey::C:
                if (!pressed(VirtualKey::Control) || item->reply.SelectionLength()) return;
                data = L"\003";
                break;
            default: return;
            }
            args.Handled(true);
            const auto state = owner->sync->Desktop();
            const auto catalog = Discover(state.server, {}, state.catalog);
            owner->Refresh(*item, state, catalog);
            if (!CanReply(item->reply.FocusState() != FocusState::Unfocused && item->panel.Visibility() == Visibility::Visible,
                          item->ready, state.state == DesktopState::Ready, !item->replaced)) return;
            if (!owner->Send(*item, "desktop_input", data)) item->SetBanner(L"发送失败");
            else if (args.Key() == VirtualKey::Enter) item->reply.Text(L"");
        });
        window.host.get().Children().Append(panel);
        Receive(window, window.sync->Desktop().epoch, {});
    }

    // 仅恢复仍持有票据的视图，关闭通知已清除的票据不会复用。
    void RecoverViews(RemoteWindow& window, bool close)
    {
        const auto state = window.sync->Desktop();
        const auto catalog = Discover(state.server, {}, state.catalog);
        for (auto& view : std::vector{window.views})
        {
            if (close) window.Close(*view);
            else if (view->ticket)
            {
                window.Stop(*view, L"重新请求快照");
                window.Refresh(*view, state, catalog);
            }
        }
    }

    void Receive(RemoteWindow& window, uint64_t epoch, const std::string& frame)
    {
        if (window.views.empty()) return;
        Json::Value row;
        std::istringstream input{ frame };
        if (!frame.empty() && !Json::parseFromStream(Json::CharReaderBuilder{}, input, &row, nullptr)) return;
        const auto type = Field(row, "type");
        if (frame.empty() || type == L"desktop_catalog")
        {
            const auto state = window.sync->Desktop();
            const auto catalog = Discover(state.server, {}, state.catalog);
            for (auto& view : std::vector{ window.views }) window.Refresh(*view, state, catalog);
            return;
        }
        const auto id = Field(row, "subscriptionId");
        for (auto& ptr : window.views)
        {
            auto& view = *ptr;
            const auto& session = view.target;
            if (view.epoch != epoch) continue;
            if (!view.ticket) continue;
            {
                std::lock_guard guard{ view.ticket->mutex };
                if (view.ticket->subscription != to_string(id) || (id.empty() && !view.ticket->failed)) continue;
            }
            const bool matches = Field(row, "deviceId") == std::get<1>(session.key) &&
                Field(row, "workspaceId") == std::get<2>(session.key) &&
                Field(row, "sessionId") == session.id && Field(row, "runId") == session.runId;
            if (type == L"desktop_error" && view.pending && matches)
                return window.Stop(view, L"订阅失败");
            if (id.empty()) continue;
            if (type == L"session_closed") return window.Stop(view, L"会话已结束");
            try
            {
                if (type == L"snapshot" && matches && (view.pending || id == view.subscription))
                {
                    view.subscription = id;
                    view.pending = false;
                    view.ready = false;
                    view.filter = {};
                    view.tail.clear();
                    view.deferred.clear();
                    view.initialized = false;
                    view.focusRequested |= view.reply.FocusState() != FocusState::Unfocused;
                    view.reply.IsEnabled(false);
                    const int cols = row["cols"].asInt();
                    const int rows = row["rows"].asInt();
                    if (cols < 1 || rows < 1 || cols > 4096 || rows > 4096 || !row["data"].isString())
                        return window.Stop(view, L"快照无效");
                    if (view.terminal) view.terminal.Close();
                    view.screen.Children().Clear();
                    view.connection = make_self<DisplayConnection>();
                    view.terminal = TermControl{ window.settings, nullptr, view.connection.as<ITerminalConnection>() };
                    view.terminal.HorizontalAlignment(HorizontalAlignment::Stretch);
                    view.terminal.VerticalAlignment(VerticalAlignment::Stretch);
                    view.terminal.IsHitTestVisible(false);
                    view.Output(Field(row, "data"));
                    view.terminal.Initialized([weak = std::weak_ptr<View>{ ptr }, id](const TermControl& sender, auto&&) {
                        auto current = weak.lock();
                        if (!current || current->terminal != sender || current->subscription != id) return;
                        current->initialized = true;
                        current->Flush();
                        current->ready = true;
                        current->SetBanner(L"");
                        current->reply.IsEnabled(true);
                        if (std::exchange(current->focusRequested, false) && current->panel.Visibility() == Visibility::Visible)
                            current->reply.Focus(FocusState::Programmatic);
                    });
                    view.screen.Children().Append(view.terminal);
                    return;
                }
                if (view.subscription != id) continue;
                if (type == L"output") view.Output(Field(row, "data"));
                if (type == L"desktop_error") view.SetBanner(L"发送失败");
            }
            catch (const std::length_error&)
            {
                window.Stop(view, L"重新请求快照");
                const auto state = window.sync->Desktop();
                window.Refresh(view, state, Discover(state.server, {}, state.catalog));
                return;
            }
            catch (...) { window.Stop(view, L"远程数据无效"); }
        }
    }
}

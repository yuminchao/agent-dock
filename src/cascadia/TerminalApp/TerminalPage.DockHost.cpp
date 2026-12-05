#include "pch.h"
#include "TerminalPage.h"
#include "DockSidebar.h"
#include "../TerminalSettingsAppAdapterLib/TerminalSettings.h"

namespace winrt::TerminalApp::implementation
{
    void TerminalPage::_DockEnsureWorkbench()
    {
        if (_dockWorkbenchSubscription || !WindowProperties().WindowId()) return;
        if (!_dockWorkbench) _dockWorkbench = agent_dock::DockWorkbenchServices::Shared();
        _DockRegisterHost(_dockWorkbench->Router(), _dockWorkbench->Host());
        _dockWorkbenchSnapshot.modelPhase = agent_dock::WorkbenchModelPhase::Loading;
        const auto dispatcher = make_weak(Windows::System::DispatcherQueue::GetForCurrentThread());
        _dockWorkbenchSubscription = _dockWorkbench->Subscribe(WindowProperties().WindowId(),
            [dispatcher](auto action) { if (auto queue = dispatcher.get()) queue.TryEnqueue([action] { action(); }); },
            [weak = get_weak()](auto snapshot) { if (auto self = weak.get()) { self->_dockWorkbenchSnapshot = std::move(snapshot); self->_RefreshDock(); } });
        if (_activated) _dockWorkbench->SetCurrentWindow(WindowProperties().WindowId());
    }

    void TerminalPage::_DockRegisterHost(const std::shared_ptr<agent_dock::DockPageTerminalBackend>& router,
        std::weak_ptr<agent_dock::DockTerminalHost> host)
    {
        _dockTerminalHost = std::move(host);
        _dockTerminalRouter = router;
        const auto window = WindowProperties().WindowId();
        auto endpoint = std::shared_ptr<agent_dock::DockPageTerminalBackend::Endpoint>(
            new agent_dock::DockPageTerminalBackend::Endpoint{},
            [router = std::weak_ptr<agent_dock::DockPageTerminalBackend>{router}, window](agent_dock::DockPageTerminalBackend::Endpoint* value) {
                if (const auto active = router.lock()) active->Unregister(window);
                delete value;
            });
        const auto weak = get_weak();
        const auto dispatcher = make_weak(Windows::System::DispatcherQueue::GetForCurrentThread());
        endpoint->dispatch = [dispatcher](auto action) { const auto queue = dispatcher.get(); return queue && queue.TryEnqueue([action] { action(); }); };
        endpoint->open = [weak](auto request, auto plan, auto context, auto done) {
            const auto self = weak.get();
            if (!self) { done(std::nullopt); return; }
            try { done(self->_DockHostOpen(request, plan, context)); }
            catch (...) { done(std::nullopt); }
        };
        endpoint->focus = [weak](auto native, auto done) {
            const auto self = weak.get();
            if (!self) { done(false); return; }
            const auto identity = std::static_pointer_cast<agent_dock::PageTerminalIdentity>(native.holder);
            const auto found = self->_dockHostTabs.find(identity->contentId);
            uint32_t index{};
            if (found == self->_dockHostTabs.end() || !self->_tabs.IndexOf(found->second, index)) { done(false); return; }
            const auto impl = self->_GetTabImpl(found->second);
            const auto root = impl ? impl->GetRootPane() : nullptr;
            std::shared_ptr<Pane> pane;
            if (root) root->WalkTree([&](const auto& candidate) {
                const auto terminal = candidate->GetTerminalControl();
                if (terminal && terminal.ContentId() == identity->contentId) pane = candidate;
            });
            const auto control = pane ? pane->GetTerminalControl() : Microsoft::Terminal::Control::TermControl{nullptr};
            if (!control || !self->_SelectTab(index) || !root->FocusPane(pane)) { done(false); return; }
            // 只有显式宿主聚焦请求唤起实际 owner；观察焦点事实不经过此路径。
            self->SummonWindowByIdRequested.raise(*self, winrt::make<SummonWindowByIdRequestedArgs>(self->WindowProperties().WindowId()));
            done(control.Focus(Windows::UI::Xaml::FocusState::Programmatic));
        };
        endpoint->close = [weak](auto native, auto done) {
            if (const auto self = weak.get()) self->_DockHostClose(native, done);
            else done(false);
        };
        endpoint->transfer = [weak](auto native, uint64_t target, const std::wstring& placement, auto done) {
            const auto self = weak.get();
            if (!self) { done(false); return; }
            const auto identity = std::static_pointer_cast<agent_dock::PageTerminalIdentity>(native.holder);
            const auto found = self->_dockHostTabs.find(identity->contentId);
            uint32_t index{};
            if (found == self->_dockHostTabs.end() || !self->_tabs.IndexOf(found->second, index)) { done(false); return; }
            const auto tab = self->_GetTabImpl(found->second);
            const auto root = tab ? tab->GetRootPane() : nullptr;
            std::shared_ptr<Pane> pane;
            if (root) root->WalkTree([&](const auto& candidate) {
                const auto control = candidate->GetTerminalControl();
                if (control && control.ContentId() == identity->contentId) pane = candidate;
            });
            if (!pane || pane->IsConnectionClosed() || (placement == L"wholeTab" && tab->GetLeafPaneCount() != 1)) { done(false); return; }
            const auto router = self->_dockTerminalRouter.lock();
            if (!router) { done(false); return; }
            const auto connection = pane->GetTerminalControl().Connection().try_as<Microsoft::Terminal::TerminalConnection::ConptyConnection>();
            if (!connection) { done(false); return; }
            if (placement != L"wholeTab" && (!self->_SelectTab(index) || !root->FocusPane(pane))) { done(false); return; }
            const auto wasSending = self->_dockHostSending;
            self->_dockHostSending = true;
            const auto sending = wil::scope_exit([&] { self->_dockHostSending = wasSending; });
            // 同步固定来源，移动的序列化参数只引用现存 content，不创建连接。
            if (placement == L"wholeTab")
            {
                auto actions = tab->BuildStartupActions(BuildStartupKind::Content);
                self->_dockHostTransferActions[identity->contentId].actions = actions;
                self->_DetachTabFromWindow(tab);
                self->_RemoveTab(*tab);
                self->_MoveContent(std::move(actions), winrt::to_hstring(target), UINT32_MAX);
            }
            else
            {
                auto actions = pane->BuildStartupActions(0, 1, BuildStartupKind::MovePane);
                self->_dockHostTransferActions[identity->contentId].actions = actions.args;
                self->_DetachPaneFromWindow(pane);
                tab->DetachPane();
                agent_dock::DockPageTerminalOwnership::Erase(identity->contentId, self->_dockHostTabs, self->_dockHostInstances, self->_dockHostPurposes);
                self->_MoveContent(std::move(actions.args), winrt::to_hstring(target), UINT32_MAX);
            }
            agent_dock::DockPageTerminalOwnership::Erase(identity->contentId, self->_dockHostTabs, self->_dockHostInstances, self->_dockHostPurposes);
            done(true);
        };
        endpoint->settle = [weak](auto native, bool restore, auto done) {
            if (const auto self = weak.get())
            {
                const auto identity = std::static_pointer_cast<agent_dock::PageTerminalIdentity>(native.holder);
                const auto it = self->_dockHostTransferActions.find(identity->contentId);
                if (it != self->_dockHostTransferActions.end())
                {
                    auto departure = std::move(it->second);
                    self->_dockHostTransferActions.erase(it);
                    if (restore && departure.detached) self->AttachContent(winrt::single_threaded_vector<Microsoft::Terminal::Settings::Model::ActionAndArgs>(std::move(departure.actions)), UINT32_MAX);
                }
            }
            done();
        };
        endpoint->rollbackIncoming = [weak](uint64_t content) {
            const auto self = weak.get();
            return !self || self->_DockRollbackIncoming(content);
        };
        endpoint->startDeadline = [router = std::weak_ptr<agent_dock::DockPageTerminalBackend>{router}](uint64_t content, uint64_t ticket) {
            _DockTransferTimeout(router, content, ticket);
        };
        _dockHostEndpoint = endpoint;
        router->Register(WindowProperties().WindowId(), endpoint);
    }

    void TerminalPage::_DockTrackNativeDeparture(const std::shared_ptr<Pane>& pane)
    {
        const auto router = _dockTerminalRouter.lock();
        if (!router || _dockHostSending) return;
        std::vector<uint64_t> registered;
        bool committed = false;
        const auto undo = wil::scope_exit([&] {
            if (!committed) for (const auto id : registered) router->TransferFailed(id);
        });
        pane->WalkTree([&](const auto& leaf) {
            const auto control = leaf->GetTerminalControl();
            if (!control) return;
            const auto id = control.ContentId();
            const auto instance = _dockHostInstances.find(id);
            if (instance == _dockHostInstances.end()) return;
            if (router->IsTransferring(id)) throw winrt::hresult_illegal_method_call();
            auto identity = std::make_shared<agent_dock::PageTerminalIdentity>();
            identity->contentId = id;
            identity->instance = instance->second;
            identity->purpose = _dockHostPurposes.at(id);
            auto actions = leaf->BuildStartupActions(0, 1, BuildStartupKind::MovePane);
            _dockHostTransferActions[id].actions = std::move(actions.args);
            const auto source = WindowProperties().WindowId();
            if (!router->BeginNativeTransfer(identity, source, [host = _dockTerminalHost, instance = identity->instance, source](uint64_t target) {
                if (const auto active = host.lock()) active->ObserveTransferred(instance, source, target);
            }))
            {
                _dockHostTransferActions.erase(id);
                throw winrt::hresult_illegal_method_call();
            }
            registered.push_back(id);
        });
        committed = true;
    }

    bool TerminalPage::_DockRollbackIncoming(uint64_t content)
    {
        const auto previous = _dockHostRollbackContent;
        _dockHostRollbackContent = content;
        const auto reset = wil::scope_exit([&] { _dockHostRollbackContent = previous; });
        winrt::com_ptr<Tab> target;
        std::shared_ptr<Pane> incoming;
        for (const auto& tab : _tabs)
        {
            const auto impl = _GetTabImpl(tab);
            if (!impl || !impl->GetRootPane()) continue;
            impl->GetRootPane()->WalkTree([&](const auto& pane) {
                const auto control = pane->GetTerminalControl();
                if (control && control.ContentId() == content) { target = impl; incoming = pane; }
            });
        }
        if (!incoming) return true;
        if (!target->GetRootPane()->FocusPane(incoming)) return false;
        const auto terminalContent = incoming->GetContent().as<TerminalApp::TerminalPaneContent>();
        const auto contentImpl = get_self<TerminalPaneContent>(terminalContent);
        _manager.Detach(incoming->GetTerminalControl());
        contentImpl->MarkDetached();
        agent_dock::DockPageTerminalOwnership::Erase(content, _dockHostTabs, _dockHostInstances, _dockHostPurposes);
        const auto detached = target->DetachPane();
        return detached != nullptr;
    }

    safe_void_coroutine TerminalPage::_DockAbandonTransfer(winrt::agile_ref<Microsoft::Terminal::TerminalConnection::ConptyConnection> connection,
        std::weak_ptr<agent_dock::DockTerminalHost> host, std::weak_ptr<agent_dock::DockPageTerminalBackend> router, agent_dock::InstanceKey instance, std::function<void()> done)
    {
        co_await winrt::resume_background();
        const auto complete = wil::scope_exit([&] { done(); });
        try
        {
            connection.get().Close();
            if (const auto active = host.lock()) active->TransferAbandoned(instance);
            if (const auto active = router.lock()) active->OwnedClosed(instance);
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }

    safe_void_coroutine TerminalPage::_DockTransferTimeout(std::weak_ptr<agent_dock::DockPageTerminalBackend> router, uint64_t content, uint64_t ticket)
    {
        co_await winrt::resume_after(std::chrono::seconds{15});
        if (const auto active = router.lock()) active->TransferFailed(content, ticket);
    }

    safe_void_coroutine TerminalPage::_DockHostClose(agent_dock::NativeTerminal native, std::function<void(bool)> done)
    {
        try
        {
        const auto strong = get_strong();
        const auto identity = std::static_pointer_cast<agent_dock::PageTerminalIdentity>(native.holder);
        const auto found = _dockHostTabs.find(identity->contentId);
        if (found == _dockHostTabs.end()) { done(false); co_return; }
        const auto tab = found->second;
        const auto impl = _GetTabImpl(tab);
        const auto root = impl ? impl->GetRootPane() : nullptr;
        std::shared_ptr<Pane> pane;
        if (root) root->WalkTree([&](const auto& candidate) {
            const auto terminal = candidate->GetTerminalControl();
            if (terminal && terminal.ContentId() == identity->contentId) pane = candidate;
        });
        if (!pane) { done(false); co_return; }
        bool closed = false;
        if (impl->GetLeafPaneCount() == 1)
        {
            co_await _HandleCloseTabRequested(tab);
            uint32_t index{};
            closed = !_tabs.IndexOf(tab, index);
        }
        else closed = co_await _CloseTargetPane(impl, pane);
            if (closed)
            {
                if (const auto host = _dockTerminalHost.lock()) host->Exited(identity->instance);
                if (const auto router = _dockTerminalRouter.lock()) router->OwnedClosed(identity->instance);
            }
            done(closed);
        }
        catch (...) { done(false); }
    }

    std::optional<agent_dock::NativeTerminal> TerminalPage::_DockHostOpen(
        const agent_dock::TerminalOpenRequest& request, const agent_dock::ConsumedPlan& plan,
        const std::shared_ptr<const agent_dock::TerminalContext>& context)
    {
        Microsoft::Terminal::Settings::Model::NewTerminalArgs args;
        bool local = false;
        Microsoft::Terminal::Settings::Model::Profile launchProfile{nullptr};
        for (const auto& profile : _settings.ActiveProfiles())
        {
            if (!profile.Elevate() && profile.ConnectionType() != Microsoft::Terminal::TerminalConnection::AzureConnection::ConnectionType())
            {
                args.Profile(winrt::to_hstring(profile.Guid()));
                launchProfile = profile;
                local = true;
                break;
            }
        }
        if (!local) return std::nullopt;
        args.Elevate(false);
        args.StartingDirectory(context->workspace.path);
        const auto quote = agent_dock::DockAgentLaunch::Quote;
        args.Commandline(quote(plan.nodePath) + L" " + quote(plan.runnerPath) + L" --plan " + quote(plan.planPath) + L" --id " + quote(plan.launchPlanId));
        winrt::TerminalApp::Tab created{nullptr};
        bool committed = false;
        std::shared_ptr<Pane> reusedPane;
        Microsoft::Terminal::TerminalConnection::ITerminalConnection oldConnection{nullptr};
        std::optional<agent_dock::DockManagedContents::Entry> oldMarker;
        for (const auto& tab : _tabs) {
            const auto impl = _GetTabImpl(tab);
            if (!impl || !impl->GetRootPane()) continue;
            impl->GetRootPane()->WalkTree([&](const auto& pane) {
                if (reusedPane) return;
                const auto control = pane->GetTerminalControl();
                if (!control || _dockHostInstances.contains(control.ContentId())) return;
                const auto marker = agent_dock::DockManagedContents::Get(control.ContentId());
                if (!marker || marker->retired || !marker->pending || !marker->deferred) return;
                const auto descriptor = agent_dock::DockLayoutRestore::Decode(marker->descriptor);
                if (request.session && descriptor.workspaceId == request.session->workspaceId && descriptor.clientId == request.session->agentId &&
                    descriptor.appSessionId == request.session->appSessionId) {
                    reusedPane = pane; created = tab; oldConnection = control.Connection(); oldMarker = marker;
                }
            });
        }
        std::optional<uint64_t> attached;
        const auto rollback = wil::scope_exit([&] {
            if (!committed)
            {
                if (attached)
                {
                    agent_dock::DockPageTerminalOwnership::Erase(*attached, _dockHostTabs, _dockHostInstances, _dockHostPurposes);
                }
                try { context->launch->Stop(); } catch (...) { LOG_CAUGHT_EXCEPTION(); }
                try {
                    if (reusedPane) {
                        const auto control = reusedPane->GetTerminalControl();
                        control.Connection(oldConnection);
                        agent_dock::DockManagedContents::SetDeferred(control.ContentId(), oldMarker->descriptor, oldMarker->bufferSessionId);
                    } else if (created) _RemoveTab(created);
                } catch (...) { LOG_CAUGHT_EXCEPTION(); }
            }
        });
        const auto previous = _dockHostOpening;
        const auto previousBackground = _dockOpeningInBackground;
        _dockHostOpening = request;
        _dockOpeningInBackground = request.operation.foregroundRequested && !_DockWantsSession(request.operation);
        const auto pending = wil::scope_exit([&] {
            _dockHostOpening = previous;
            _dockOpeningInBackground = previousBackground;
        });
        if (reusedPane) {
            // 原生 restart 连接替换保留同一控件、窗格和缓冲，不创建第二个标签。
            args.SessionId(oldMarker->bufferSessionId);
            const auto settings = Microsoft::Terminal::Settings::TerminalSettings::CreateWithNewTerminalArgs(_settings, _currentWindowSettings(), args);
            const auto replacement = _CreateConnectionFromSettings(launchProfile, *settings.DefaultSettings(), args.SessionId() != winrt::guid{});
            const auto control = reusedPane->GetTerminalControl();
            agent_dock::DockManagedContents::Set(control.ContentId(), oldMarker->descriptor, oldMarker->bufferSessionId);
            control.HardResetWithoutErase();
            control.Connection(replacement);
            replacement.Start();
            if (!_dockOpeningInBackground)
            {
                FocusTab(created);
                if (const auto impl = _GetTabImpl(created)) impl->GetRootPane()->FocusPane(reusedPane);
            }
        } else {
            const auto opened = _OpenNewTab(args, &created);
            THROW_IF_FAILED(opened);
            if (opened == S_FALSE || !created) return std::nullopt;
        }
        const auto impl = _GetTabImpl(created);
        const auto pane = reusedPane ? reusedPane : (impl ? impl->GetRootPane() : nullptr);
        const auto control = pane ? pane->GetTerminalControl() : Microsoft::Terminal::Control::TermControl{nullptr};
        const auto connection = control ? control.Connection().try_as<Microsoft::Terminal::TerminalConnection::ConptyConnection>() : nullptr;
        if (!connection || pane->IsConnectionClosed()) return std::nullopt;
        const auto& callbacks = context->callbacks;
        context->launch->ConfigureCapture(context->client, context->workspace, context->operation.target.appSessionId,
            std::to_wstring(control.ContentId()), callbacks.memory, callbacks.nativeBound, callbacks.status, callbacks.history, {}, callbacks.metadata);
        context->launch->Bind([connection] { return connection.RootProcessHandle(); }, winrt::to_string(context->workspace.id));
        attached = control.ContentId();
        agent_dock::DockPageTerminalOwnership::Attach(control.ContentId(), _dockHostTabs, _dockHostInstances, _dockHostPurposes,
            created, request.instance, request.purpose);
        if (pane->IsConnectionClosed())
        {
            _dockHostInstances.erase(control.ContentId());
            _dockHostPurposes.erase(control.ContentId());
            _dockHostTabs.erase(control.ContentId());
            return std::nullopt;
        }
        auto identity = std::make_shared<agent_dock::PageTerminalIdentity>();
        identity->contentId = control.ContentId();
        identity->instance = request.instance;
        identity->purpose = request.purpose;
        std::optional<agent_dock::NativeTerminal> result{agent_dock::NativeTerminal{std::to_wstring(control.ContentId()), std::move(identity)}};
        if (request.purpose == agent_dock::TerminalPurpose::AgentSession) _DockAttachResumeControl(control);
        committed = true;
        // 工厂创建期间抑制焦点反馈；提交后只回报仍然实际聚焦的原生内容。
        if (!_dockOpeningInBackground)
            Windows::System::DispatcherQueue::GetForCurrentThread().TryEnqueue([weak = get_weak()] {
                if (const auto self = weak.get()) self->_DockSyncSelectedTab(self->_GetFocusedTab(), true);
            });
        return result;
    }
}

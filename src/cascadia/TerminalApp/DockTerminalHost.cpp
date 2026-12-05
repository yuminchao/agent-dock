#include "pch.h"
#include "DockTerminalHost.h"
#include <AgentDockLog.h>
#include <set>

namespace agent_dock
{
    namespace
    {
        const wchar_t* EventLabel(HostEventKind kind) noexcept
        {
            switch (kind)
            {
            case HostEventKind::Opened: return L"opened";
            case HostEventKind::Focused: return L"focused";
            case HostEventKind::FocusAcknowledged: return L"focus-acknowledged";
            case HostEventKind::Exited: return L"exited";
            case HostEventKind::OpenFailed: return L"open-failed";
            case HostEventKind::Transferred: return L"transferred";
            case HostEventKind::CloseCancelled: return L"close-cancelled";
            case HostEventKind::OperationFailed: return L"operation-failed";
            default: return L"unknown";
            }
        }
        auto Key(const InstanceKey& key) { return std::make_pair(key.id, key.generation); }
        bool Same(const SessionKey& a, const SessionKey& b) { return a.workspaceId == b.workspaceId && a.agentId == b.agentId && a.appSessionId == b.appSessionId; }
    }
    struct DockTerminalHost::State : std::enable_shared_from_this<State>
    {
        struct Entry
        {
            TerminalOpenRequest request;
            InstancePhase phase{ InstancePhase::Opening };
            CancelToken cancel;
            std::optional<NativeTerminal> native;
            bool consumed{}, completed{}, movementPending{};
            uint64_t movementToken{}, closeToken{};
            std::wstring closeOperationId;
            NativeStartup startup{ NativeStartup::NotAttempted };
            std::function<void()> cancelFocus;
            std::set<std::wstring> nativeIds;
            std::optional<OperationError> error;
        };
        Consumer consume;
        std::function<void(std::wstring)> discard;
        TerminalBackend backend;
        CliScheduler queue;
        std::recursive_mutex mutex;
        std::map<std::pair<std::wstring, uint64_t>, std::shared_ptr<Entry>> entries;
        std::map<uint64_t, std::shared_ptr<std::function<void(HostEvent)>>> subscribers;
        uint64_t sequence{}, nextSubscriber{}, focusRevision{};
        std::map<uint64_t, std::pair<std::wstring, uint64_t>> focused;

        // 串行发布固定身份事件。Args: entry 为实例，kind 为事件。Returns: 无。Raises: 调度异常。
        void Emit(const std::shared_ptr<Entry>& entry, HostEventKind kind, const std::wstring& operationId = {})
        {
            HostEvent event{ kind, entry->request.instance, ++sequence, entry->request.operation.operationId };
            if (!operationId.empty()) event.operationId = operationId;
            event.ownerWindowId = entry->request.ownerWindowId;
            event.startup = entry->startup;
            if (kind == HostEventKind::OpenFailed) event.error = OperationError{ L"TerminalOpenFailed", L"host", L"终端创建失败或已取消", false };
            if (kind == HostEventKind::OperationFailed || kind == HostEventKind::OpenFailed) if (entry->error) event.error = entry->error;
            diagnostics::Log(event.error ? diagnostics::Level::Error : kind == HostEventKind::CloseCancelled ? diagnostics::Level::Warn : diagnostics::Level::Debug,
                "terminal", "host-event", L"kind=" + std::wstring{EventLabel(kind)} + L" operation=" + event.operationId + L" instance=" + entry->request.instance.id + L" generation=" + std::to_wstring(entry->request.instance.generation) + L" window=" + std::to_wstring(entry->request.ownerWindowId) + L" session=" + entry->request.operation.target.appSessionId + (event.error ? L" code=" + event.error->code : L""));
            for (const auto& [id, callback] : subscribers)
            {
                (void)id;
                std::weak_ptr<std::function<void(HostEvent)>> weak = callback;
                queue([weak, event] { if (auto target = weak.lock()) (*target)(event); });
            }
        }
        // 终结被关闭、退出或迁移取代的 Focus；回调令牌防止晚结果再次完成。
        // Args: entry 为精确实例。Returns: 无。Raises: 调度异常。
        void CancelFocus(const std::shared_ptr<Entry>& entry)
        {
            auto cancel = std::move(entry->cancelFocus);
            entry->cancelFocus = {};
            if (cancel) cancel();
        }
        // 清理已停止实例的登记资源。Args: entry 为固定实例。Returns: 无。Raises: 清理异常。
        void Finish(const std::shared_ptr<Entry>& entry, HostEventKind kind)
        {
            CancelFocus(entry);
            entry->phase = kind == HostEventKind::OpenFailed ? InstancePhase::Failed : InstancePhase::Exited;
            entry->movementPending = false;
            ++entry->movementToken;
            ++entry->closeToken;
            entry->native.reset();
            try { discard(entry->request.launchPlanId); } catch (...) { entry->error = OperationError{ L"CleanupFailed", L"cleanup", L"计划清理失败，可重试", true }; }
            Emit(entry, kind);
        }
        // 发布可恢复的原生适配器错误。Args: entry 为拥有者，stage 为调用阶段。Returns: 无。Raises: 调度异常。
        void BackendError(const std::shared_ptr<Entry>& entry, const std::wstring& stage, const std::wstring& operation = {})
        {
            entry->error = OperationError{ L"BackendException", stage, L"原生适配器调用失败", true };
            Emit(entry, HostEventKind::OperationFailed, operation);
        }
        // 异步聚焦且仅接受当前操作结果。Args: entry 为实例，operation 为本次操作。Returns: 是否接受。Raises: 调度异常。
        bool FocusNative(const std::shared_ptr<Entry>& entry, const std::wstring& operation)
        {
            if (entry->movementPending) return false;
            entry->movementPending = true;
            const auto token = ++entry->movementToken;
            const auto focusRevision = this->focusRevision;
            auto done = std::make_shared<bool>(false);
            auto state = shared_from_this();
            entry->cancelFocus = [weakState=weak_from_this(), weakEntry=std::weak_ptr<Entry>{entry}, done, token, operation] {
                const auto self=weakState.lock(); const auto target=weakEntry.lock();
                if (!self || !target || *done) return;
                *done=true;
                if (target->movementToken==token) { ++target->movementToken; target->movementPending=false; }
                target->error=OperationError{L"Superseded",L"focus",L"聚焦操作被关闭、退出或迁移取代",false};
                self->Emit(target,HostEventKind::OperationFailed,operation);
            };
            try { backend.focus(*entry->native, entry->request.ownerWindowId, [state, entry, token, done, operation, focusRevision](bool ok) {
                std::lock_guard guard(state->mutex);
                if (*done || token != entry->movementToken || (entry->phase != InstancePhase::Running && entry->phase != InstancePhase::Closing)) return;
                *done = true;
                entry->cancelFocus = {};
                entry->movementPending = false;
                if (ok && entry->phase == InstancePhase::Running)
                {
                    if (state->focusRevision == focusRevision)
                    {
                        const auto window = entry->request.ownerWindowId;
                        const auto key = Key(entry->request.instance);
                        if (!state->focused.contains(window) || state->focused.at(window) != key)
                        {
                            state->focused[window] = key;
                            ++state->focusRevision;
                            state->Emit(entry, HostEventKind::Focused);
                        }
                    }
                    state->Emit(entry, HostEventKind::FocusAcknowledged, operation);
                }
                else state->BackendError(entry, L"focus", operation);
            }); } catch (...) { if (!*done) { *done = true; entry->cancelFocus = {}; entry->movementPending = false; BackendError(entry, L"focus", operation); } return false; }
            return true;
        }
        // 为每次关闭创建独立完成令牌。Args: entry 为实例。Returns: 无。Raises: 调度异常。
        void CloseNative(const std::shared_ptr<Entry>& entry)
        {
            const auto token = ++entry->closeToken;
            auto done = std::make_shared<bool>(false);
            entry->phase = InstancePhase::Closing;
            CancelFocus(entry);
            auto state = shared_from_this();
            try { backend.close(*entry->native, [state, entry, token, done](bool closed) {
                std::lock_guard guard(state->mutex);
                if (*done || token != entry->closeToken || entry->phase != InstancePhase::Closing) return;
                *done = true;
                if (closed) state->Finish(entry, HostEventKind::Exited);
                else { entry->phase = InstancePhase::Running; state->Emit(entry, HostEventKind::CloseCancelled, entry->closeOperationId); }
            }); } catch (...) { if (!*done) { *done = true; entry->phase = InstancePhase::Running; BackendError(entry, L"close", entry->closeOperationId); } }
        }

    };

    DockTerminalHost::DockTerminalHost(std::shared_ptr<DockCliRuntime> runtime, TerminalBackend backend, CliScheduler queue) :
        DockTerminalHost([runtime](auto id, auto operation, auto instance, auto cancel, auto callback) { runtime->ConsumePlan(std::move(id), std::move(operation), std::move(instance), cancel, std::move(callback)); },
                         [runtime](auto id) { runtime->DiscardPlan(id); }, std::move(backend), std::move(queue)) {}

    DockTerminalHost::DockTerminalHost(Consumer consume, std::function<void(std::wstring)> discard, TerminalBackend backend, CliScheduler queue) : _state(std::make_shared<State>())
    {
        _state->consume = std::move(consume);
        _state->discard = std::move(discard);
        _state->backend = std::move(backend);
        _state->queue = std::move(queue);
    }

    bool DockTerminalHost::Open(TerminalOpenRequest request)
    {
        auto state = _state;
        std::lock_guard lock(state->mutex);
        if (request.instance.id.empty() || request.operation.operationId.empty() || request.launchPlanId.empty() ||
            (request.purpose == TerminalPurpose::AgentSession && (!request.session || !Same(*request.session, request.operation.target)))) return false;
        const auto key = Key(request.instance);
        if (const auto found = state->entries.find(key); found != state->entries.end())
        {
            const auto& entry = found->second;
            const auto& original = entry->request;
            if (original.purpose != request.purpose ||
                original.operation.originWindowId != request.operation.originWindowId || !Same(original.operation.target, request.operation.target) ||
                original.launchPlanId != request.launchPlanId || original.ownerWindowId != request.ownerWindowId) return false;
            if (entry->phase == InstancePhase::Running)
            {
                return state->FocusNative(entry, request.operation.operationId);
            }
            return entry->phase == InstancePhase::Opening || entry->phase == InstancePhase::Running;
        }
        auto entry = std::make_shared<State::Entry>();
        entry->request = std::move(request);
        state->entries.emplace(key, entry);
        state->consume(entry->request.launchPlanId, entry->request.operation, entry->request.instance, entry->cancel,
            [state, entry](ConsumedPlan plan) {
                std::lock_guard guard(state->mutex);
                if (entry->consumed) return;
                entry->consumed = true;
                entry->error = plan.error;
                if (!plan.ok || entry->cancel.IsCancelled()) { state->Finish(entry, HostEventKind::OpenFailed); return; }
                entry->startup = NativeStartup::Attempted;
                try { state->backend.open(entry->request, std::move(plan), [state, entry](std::optional<NativeTerminal> native) {
                    std::lock_guard completionGuard(state->mutex);
                    if (entry->completed)
                    {
                        if (native && entry->nativeIds.insert(native->terminalId).second)
                        {
                            auto orphan = std::make_shared<NativeTerminal>(std::move(*native));
                            try { state->backend.close(*orphan, [orphan](bool) {}); }
                            catch (...) { state->BackendError(entry, L"late-close"); }
                        }
                        return;
                    }
                    entry->completed = true;
                    if (!native) { state->Finish(entry, HostEventKind::OpenFailed); return; }
                    entry->startup = NativeStartup::Confirmed;
                    entry->nativeIds.insert(native->terminalId);
                    if (entry->cancel.IsCancelled())
                    {
                        entry->native = std::move(native);
                        state->CloseNative(entry);
                        return;
                    }
                    entry->native = std::move(native);
                    entry->phase = InstancePhase::Running;
                    state->Emit(entry, HostEventKind::Opened);
                }); } catch (...) {
                    if (!entry->completed) { entry->completed = true; entry->error = OperationError{ L"BackendException", L"open", L"原生创建失败", true }; state->Finish(entry, HostEventKind::OpenFailed); }
                    else state->BackendError(entry, L"open");
                }
            });
        return true;
    }

    DockTerminalHost::~DockTerminalHost()
    {
        std::lock_guard lock(_state->mutex);
        _state->subscribers.clear();
        for (const auto& [key, entry] : _state->entries)
        {
            (void)key;
            try { Close(entry->request.instance); } catch (...) { }
        }
    }

    bool DockTerminalHost::Focus(const InstanceKey& instance, OperationContext operation)
    {
        std::lock_guard lock(_state->mutex);
        const auto found = _state->entries.find(Key(instance));
        if (found == _state->entries.end() || found->second->phase != InstancePhase::Running ||
            operation.operationId.empty() || !Same(found->second->request.operation.target, operation.target)) return false;
        auto entry = found->second;
        return _state->FocusNative(entry, operation.operationId);
    }

    void DockTerminalHost::ObserveFocused(const InstanceKey& instance, uint64_t actualWindow)
    {
        std::lock_guard lock(_state->mutex);
        const auto key = Key(instance);
        const auto found = _state->entries.find(key);
        if (found == _state->entries.end() || found->second->phase != InstancePhase::Running || found->second->request.ownerWindowId != actualWindow) return;
        const auto previous = _state->focused.find(actualWindow);
        if (previous != _state->focused.end() && previous->second == key) return;
        ++_state->focusRevision;
        _state->focused[actualWindow] = key;
        _state->Emit(found->second, HostEventKind::Focused);
    }
    void DockTerminalHost::ObserveTransferred(const InstanceKey& instance, uint64_t source, uint64_t target)
    {
        std::lock_guard lock(_state->mutex);
        const auto found = _state->entries.find(Key(instance));
        if (found == _state->entries.end()) return;
        const auto entry = found->second;
        if ((entry->phase != InstancePhase::Running && entry->phase != InstancePhase::Closing) || entry->request.ownerWindowId != source || source == target) return;
        _state->CancelFocus(entry);
        ++entry->movementToken;
        entry->movementPending = false;
        entry->request.ownerWindowId = target;
        ++_state->focusRevision;
        _state->focused.erase(source);
        _state->Emit(entry, HostEventKind::Transferred);
    }

    void DockTerminalHost::ObserveFocusCleared(uint64_t window)
    {
        std::lock_guard lock(_state->mutex);
        ++_state->focusRevision;
        _state->focused.erase(window);
    }

    void DockTerminalHost::Close(const InstanceKey& instance, std::optional<OperationContext> operation)
    {
        auto state = _state;
        std::lock_guard lock(state->mutex);
        const auto found = state->entries.find(Key(instance));
        if (found == state->entries.end()) return;
        auto entry = found->second;
        if (operation && (operation->operationId.empty() || !operation->originWindowId ||
            !Same(operation->target, entry->request.operation.target))) return;
        if (entry->phase != InstancePhase::Opening && entry->phase != InstancePhase::Running) return;
        if (entry->phase == InstancePhase::Opening && entry->cancel.IsCancelled()) return;
        entry->closeOperationId = operation ? operation->operationId : entry->request.operation.operationId;
        if (entry->phase == InstancePhase::Opening) { entry->cancel.Cancel(); return; }
        state->CloseNative(entry);
    }
    void DockTerminalHost::Exited(const InstanceKey& instance)
    {
        std::lock_guard lock(_state->mutex);
        const auto found = _state->entries.find(Key(instance));
        if (found != _state->entries.end() && found->second->native) _state->Finish(found->second, HostEventKind::Exited);
    }
    void DockTerminalHost::TransferAbandoned(const InstanceKey& instance)
    {
        std::lock_guard lock(_state->mutex);
        const auto found = _state->entries.find(Key(instance));
        if (found == _state->entries.end() || !found->second->native) return;
        found->second->error = OperationError{L"TransferAbandoned", L"transfer", L"迁移失败，终端已结束，可恢复会话", true};
        _state->Emit(found->second, HostEventKind::OperationFailed);
        _state->Finish(found->second, HostEventKind::Exited);
    }

    bool DockTerminalHost::Transfer(const InstanceKey& instance, uint64_t window, std::wstring placement)
    {
        std::lock_guard lock(_state->mutex);
        const auto found = _state->entries.find(Key(instance));
        if (found == _state->entries.end() || found->second->phase != InstancePhase::Running) return false;
        auto entry = found->second;
        if (entry->movementPending) return false;
            entry->movementPending = true;
            const auto token = ++entry->movementToken;
        auto done = std::make_shared<bool>(false);
        auto state = _state;
        try { state->backend.transfer(*entry->native, window, placement, [state, entry, token, done, window, placement](bool ok) {
            std::lock_guard guard(state->mutex);
            if (*done || token != entry->movementToken || (entry->phase != InstancePhase::Running && entry->phase != InstancePhase::Closing)) return;
            *done = true;
            entry->movementPending = false;
            if (!ok) { state->BackendError(entry, L"transfer"); return; }
            entry->request.ownerWindowId = window;
            entry->request.placement = placement;
            state->Emit(entry, HostEventKind::Transferred);
        }); } catch (...) { if (!*done) { *done = true; entry->movementPending = false; state->BackendError(entry, L"transfer"); } return false; }
        return true;
    }
    std::function<void()> DockTerminalHost::Subscribe(std::function<void(HostEvent)> callback)
    {
        std::lock_guard lock(_state->mutex);
        const auto id = ++_state->nextSubscriber;
        _state->subscribers[id] = std::make_shared<std::function<void(HostEvent)>>(std::move(callback));
        std::weak_ptr<State> weak = _state;
        return [weak, id] { if (auto state = weak.lock()) { std::lock_guard guard(state->mutex); state->subscribers.erase(id); } };
    }
    bool DockTerminalHost::RetryCleanup(const InstanceKey& instance)
    {
        std::lock_guard lock(_state->mutex);
        const auto found = _state->entries.find(Key(instance));
        if (found == _state->entries.end() || (found->second->phase != InstancePhase::Failed && found->second->phase != InstancePhase::Exited)) return false;
        try { _state->discard(found->second->request.launchPlanId); return true; }
        catch (...) { _state->BackendError(found->second, L"cleanup"); return false; }
    }
}

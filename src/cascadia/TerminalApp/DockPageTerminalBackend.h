#pragma once
#include "DockTerminalHost.h"
#include "DockTerminalContext.h"
#include <atomic>

namespace agent_dock
{
    // 此对象可以在 MTA 释放；不得加入 XAML 或页面强引用。
    struct PageTerminalIdentity
    {
        uint64_t contentId{};
        InstanceKey instance;
        TerminalPurpose purpose{TerminalPurpose::AgentSession};
    };

    class DockPageTerminalBackend : public std::enable_shared_from_this<DockPageTerminalBackend>
    {
    public:
        struct Endpoint
        {
            // 调度器必须在窗口关闭或拒绝排队时返回 false。
            std::function<bool(std::function<void()>)> dispatch;
            std::function<void(TerminalOpenRequest, ConsumedPlan, std::shared_ptr<const TerminalContext>, std::function<void(std::optional<NativeTerminal>)>)> open;
            std::function<void(NativeTerminal, std::function<void(bool)>)> focus, close;
            std::function<void(NativeTerminal, uint64_t, std::wstring, std::function<void(bool)>)> transfer;
            std::function<void(NativeTerminal, bool, std::function<void()>)> settle;
            std::function<void(uint64_t, uint64_t)> startDeadline;
            std::function<bool(uint64_t)> rollbackIncoming;
        };

        explicit DockPageTerminalBackend(std::shared_ptr<DockTerminalContextRegistry> registry) : _registry(std::move(registry)) {}
        // 只在真实连接关闭后退休精确上下文。Args: instance 为关闭代次。Returns: 是否退休。Raises: Stop 异常。
        bool OwnedClosed(const InstanceKey& instance) { return _registry->Retire(instance); }

        // 注册页面弱端点。Args: window 为窗口身份，endpoint 为 UI 端点。Returns: 无。Raises: 分配异常。
        void Register(uint64_t window, std::weak_ptr<Endpoint> endpoint)
        {
            std::lock_guard lock{_gate};
            _windows[window] = std::move(endpoint);
        }

        // 解除窗口端点。Args: window 为关闭窗口。Returns: 无。Raises: 无。
        void Unregister(uint64_t window)
        {
            std::vector<uint64_t> cancelled;
            {
                std::lock_guard lock{_gate};
                _windows.erase(window);
                for (const auto& [id, pending] : _pending)
                    if (pending.target == window || (pending.source == window && !pending.cleanup)) cancelled.push_back(id);
            }
            for (const auto id : cancelled) TransferFailed(id);
        }
        // 查询窗口端点是否仍登记且存活。Args: window 为窗口身份。Returns: 是否可接收新意图。Raises: 无。
        bool IsRegistered(uint64_t window)
        {
            std::lock_guard lock{_gate};const auto found=_windows.find(window);
            return found!=_windows.end() && !found->second.expired();
        }

        // 生成宿主异步适配器。Args: 无。Returns: 后端函数表。Raises: 分配异常。
        TerminalBackend AsBackend()
        {
            const auto self = shared_from_this();
            TerminalBackend result;
            result.open = [self](auto request, auto plan, auto done) {
                done = Once(std::move(done));
                std::shared_ptr<const TerminalContext> context;
                try { context = self->_registry->Apply(plan); }
                catch (...) { done(std::nullopt); return; }
                const auto owner = self->_registry->Owner(request.instance);
                if (!owner) { done(std::nullopt); return; }
                self->Dispatch(*owner, [request, plan, context, done](auto endpoint) {
                    if (!endpoint || !endpoint->open) { done(std::nullopt); return; }
                    endpoint->open(request, plan, context, done);
                });
            };
            result.focus = [self](const auto& native, uint64_t, auto done) { self->Operate(native, false, done); };
            result.close = [self](const auto& native, auto done) { self->Operate(native, true, done); };
            result.transfer = [self](const auto& native, uint64_t next, const auto& placement, auto done) {
                done = Once(std::move(done));
                const auto identity = std::static_pointer_cast<PageTerminalIdentity>(native.holder);
                const auto owner = identity ? self->_registry->Owner(identity->instance) : std::nullopt;
                if (!owner) { done(false); return; }
                if (*owner == next) { done(true); return; }
                bool admitted = false;
                uint64_t ticket{};
                std::shared_ptr<Endpoint> source;
                {
                    std::lock_guard lock{self->_gate};
                    const auto origin = self->_windows.find(*owner);
                    if (origin != self->_windows.end()) source = origin->second.lock();
                    const auto target = self->_windows.find(next);
                    if (source && !self->_terminating.contains(identity->contentId) && target != self->_windows.end() && !target->second.expired())
                        {
                        ticket = ++self->_nextTicket;
                        admitted = self->_pending.emplace(identity->contentId, Pending{identity, *owner, next, done, ticket}).second;
                        self->_managed.insert(identity->contentId);
                    }
                }
                if (!admitted) { done(false); return; }
                try { if (source->startDeadline) source->startDeadline(identity->contentId, ticket); }
                catch (...) { self->TransferFailed(identity->contentId, ticket); return; }
                self->Dispatch(next, [self, native, identity, owner, next, placement, ticket](auto target) {
                    if (!target) { self->TransferFailed(identity->contentId, ticket); return; }
                    self->Dispatch(*owner, [self, native, identity, next, placement, ticket](auto endpoint) {
                        if (!self->PendingFor(identity->contentId, next) || self->TransferTicket(identity->contentId) != ticket) return;
                        if (!endpoint || !endpoint->transfer) { self->TransferFailed(identity->contentId, ticket); return; }
                        endpoint->transfer(native, next, placement, [self, identity, ticket](bool sent) {
                            if (!sent) self->TransferFailed(identity->contentId, ticket);
                        });
                    });
                });
            };
            return result;
        }
        // 原生菜单/拖拽在拆离前登记来源；目标交由原生窗口解析后认领。Args: identity/source/done 为来源及实际接收事实。Returns: ticket 或零。Raises: 分配异常。
        uint64_t BeginNativeTransfer(std::shared_ptr<PageTerminalIdentity> identity, uint64_t source, std::function<void(uint64_t)> done)
        {
            std::shared_ptr<Endpoint> endpoint;
            uint64_t ticket{};
            {
                std::lock_guard lock{_gate};
                const auto owner = _registry->Owner(identity->instance);
                const auto origin = _windows.find(source);
                if (!owner || *owner != source || origin == _windows.end() || !(endpoint = origin->second.lock()) || _pending.contains(identity->contentId) || _terminating.contains(identity->contentId)) return 0;
                ticket = ++_nextTicket;
                Pending pending{identity, source, 0, [](bool) {}, ticket};
                pending.nativeDone = std::move(done);
                _pending.emplace(identity->contentId, std::move(pending));
                _managed.insert(identity->contentId);
            }
            try { if (endpoint->startDeadline) endpoint->startDeadline(identity->contentId, ticket); }
            catch (...) { TransferFailed(identity->contentId, ticket); return 0; }
            return ticket;
        }
        // 查询真实接收端待接管身份。Args: content/window 为精确内容和目标窗口。Returns: 稳定身份或空。Raises: 无。
        std::shared_ptr<const PageTerminalIdentity> PendingFor(uint64_t content, uint64_t window)
        {
            std::lock_guard lock{_gate};
            const auto it = _pending.find(content);
            return it != _pending.end() && it->second.target == window ? it->second.identity : nullptr;
        }
        // 判断拆离内容是否由宿主管理迁移。Args: content 为内容身份。Returns: 是否待接收。Raises: 无。
        bool IsTransferring(uint64_t content)
        {
            std::lock_guard lock{_gate};
            return _pending.contains(content);
        }
        // 取得当前迁移代次，迟到超时不能撤销后续迁移。Args: content 为内容身份。Returns: 代次。Raises: 无。
        uint64_t TransferTicket(uint64_t content)
        {
            std::lock_guard lock{_gate};
            const auto it = _pending.find(content);
            return it == _pending.end() ? 0 : it->second.ticket;
        }
        // 记录无需 XAML 的最终清理动作。Args: content/cleanup 为内容和连接清理。Returns: 无。Raises: 分配异常。
        void Departing(uint64_t content, std::function<void(std::function<void()>)> cleanup)
        {
            std::lock_guard lock{_gate};
            if (const auto it = _pending.find(content); it != _pending.end()) it->second.cleanup = std::move(cleanup);
        }
        // 接收失败退出同步接收区，允许回挂。Args: content/window 为接收身份。Returns: 无。Raises: 回调异常。
        void AttachFailed(uint64_t content, uint64_t window)
        {
            uint64_t ticket{};
            {
                std::lock_guard lock{_gate};
                const auto it = _pending.find(content);
                if (it == _pending.end() || it->second.target != window || !it->second.receiving) return;
                ticket = it->second.ticket;
            }
            const auto self = shared_from_this();
            Dispatch(window, [self, content, window, ticket](auto endpoint) {
                {
                    std::lock_guard lock{self->_gate};
                    const auto it = self->_pending.find(content);
                    if (it == self->_pending.end() || it->second.ticket != ticket || !it->second.receiving) return;
                }
                // 回滚自身失败时不能回源产生第二绑定；只终结本次真实连接。
                bool detached = false;
                try { detached = endpoint && endpoint->rollbackIncoming && endpoint->rollbackIncoming(content); }
                catch (...) { detached = false; }
                if (!detached) { self->FinishFailed(content, ticket); return; }
                {
                    std::lock_guard lock{self->_gate};
                    const auto it = self->_pending.find(content);
                    if (it == self->_pending.end() || it->second.ticket != ticket || it->second.target != window) return;
                    it->second.receiving = false;
                }
                self->TransferFailed(content, ticket);
            });
        }
        // 接收动作开始后禁止超时撤销；取消后的迟到动作拒绝附加。Args: content/window 为接收请求。Returns: 是否准许。Raises: 无。
        bool BeginAttach(uint64_t content, uint64_t window)
        {
            std::lock_guard lock{_gate};
            if (!_managed.contains(content)) return true;
            const auto it = _pending.find(content);
            if (it == _pending.end()) return false;
            if (it->second.target == 0 && it->second.nativeDone)
            {
                const auto endpoint = _windows.find(window);
                if (endpoint == _windows.end() || endpoint->second.expired()) return false;
                it->second.target = window;
            }
            if (it->second.target != window) return false;
            it->second.receiving = true;
            return true;
        }
        // 仅在目标 UI 三表挂接成功后提交 owner。Args: content/window 为接收事实。Returns: 是否挂接。Raises: 回调异常。
        bool AttachConfirmed(uint64_t content, uint64_t window)
        {
            std::optional<Pending> pending;
            bool attached = false;
            {
                std::lock_guard lock{_gate};
                const auto it = _pending.find(content);
                if (it == _pending.end() || it->second.target != window) return false;
                pending = std::move(it->second);
                _pending.erase(it);
                attached = _registry->TransferOwner(pending->identity->instance, pending->source, window);
            }
            pending->done(attached && !pending->reverting);
            if (attached && !pending->reverting && pending->nativeDone) pending->nativeDone(window);
            if (!pending->reverting)
                Dispatch(pending->source, [identity = pending->identity](auto endpoint) {
                    if (endpoint && endpoint->settle) endpoint->settle(NativeTerminal{std::to_wstring(identity->contentId), identity}, false, [] {});
                });
            return attached;
        }
        // 失败时通过源 UI 回挂原 content，完成后才报告失败。Args: content 为内容身份。Returns: 无。Raises: 回调异常。
        void TransferFailed(uint64_t content, uint64_t ticket = 0)
        {
            std::shared_ptr<PageTerminalIdentity> identity;
            uint64_t source{};
            {
                std::lock_guard lock{_gate};
                const auto it = _pending.find(content);
                if (it == _pending.end() || (ticket && ticket != it->second.ticket) || it->second.receiving || it->second.reverting) return;
                identity = it->second.identity;
                source = it->second.source;
                it->second.target = source;
                it->second.reverting = true;
            }
            const auto self = shared_from_this();
            const auto currentTicket = TransferTicket(content);
            auto finish = [self, content, currentTicket] { self->FinishFailed(content, currentTicket); };
            Dispatch(source, [identity, finish](auto endpoint) {
                if (endpoint && endpoint->settle) endpoint->settle(NativeTerminal{std::to_wstring(identity->contentId), identity}, true, finish);
                else finish();
            });
        }
        // 不可恢复时在实际连接关闭后完成失败，旧回调不能触及新迁移。Args: content/ticket 为精确迁移。Returns: 无。Raises: 清理异常。
        void FinishFailed(uint64_t content, uint64_t ticket, std::function<void(std::function<void()>)> fallback = {})
        {
            std::function<void(bool)> done;
            std::function<void(std::function<void()>)> cleanup;
            {
                std::lock_guard lock{_gate};
                const auto it = _pending.find(content);
                if (it == _pending.end() || it->second.ticket != ticket) return;
                done = std::move(it->second.done);
                cleanup = it->second.cleanup ? std::move(it->second.cleanup) : std::move(fallback);
                if (cleanup) _terminating.insert(content);
                _pending.erase(it);
            }
            auto completed = [done] { done(false); };
            if (cleanup) cleanup(completed);
            else completed();
        }
    private:
        // 跨线程完成门；重复回调和失败后的迟到执行只允许一次完成。Args: done 为完成函数。Returns: 受保护函数。Raises: 分配异常。
        template<typename T>
        static std::function<void(T)> Once(std::function<void(T)> done)
        {
            auto completed = std::make_shared<std::atomic<bool>>(false);
            return [completed, done = std::move(done)](T value) {
                if (!completed->exchange(true)) done(std::move(value));
            };
        }
        // 在执行时再次核验弱页面，保证已销毁窗口不会调用页面。Args: window/action 为目标与工作。Returns: 无。Raises: 调度器异常。
        void Dispatch(uint64_t window, std::function<void(std::shared_ptr<Endpoint>)> action)
        {
            std::weak_ptr<Endpoint> weak;
            { std::lock_guard lock{_gate}; const auto it = _windows.find(window); if (it != _windows.end()) weak = it->second; }
            const auto invoked = std::make_shared<std::atomic<bool>>(false);
            auto execute = [weak, action, invoked](bool admitted) noexcept {
                if (invoked->exchange(true)) return;
                try { action(admitted ? weak.lock() : nullptr); }
                catch (...) { try { action(nullptr); } catch (...) {} }
            };
            try
            {
                const auto endpoint = weak.lock();
                if (!endpoint || !endpoint->dispatch || !endpoint->dispatch([execute] { execute(true); })) execute(false);
            }
            catch (...) { execute(false); }
        }

        // 按当前 owner 操作同一 content。Args: native/close/done 为身份、动作及完成回调。Returns: 无。Raises: 调度异常。
        void Operate(NativeTerminal native, bool close, std::function<void(bool)> done)
        {
            done = Once(std::move(done));
            const auto identity = std::static_pointer_cast<PageTerminalIdentity>(native.holder);
            const auto owner = identity ? _registry->Owner(identity->instance) : std::nullopt;
            if (!owner) { done(false); return; }
            Dispatch(*owner, [native, close, done](auto endpoint) {
                if (!endpoint) { done(false); return; }
                const auto& operation = close ? endpoint->close : endpoint->focus;
                if (!operation) { done(false); return; }
                operation(native, done);
            });
        }
        struct Pending
        {
            std::shared_ptr<PageTerminalIdentity> identity;
            uint64_t source{}, target{};
            std::function<void(bool)> done;
            uint64_t ticket{};
            bool receiving{}, reverting{};
            std::function<void(std::function<void()>)> cleanup;
            std::function<void(uint64_t)> nativeDone;
        };
        uint64_t _nextTicket{};
        std::set<uint64_t> _managed, _terminating;
        std::map<uint64_t, Pending> _pending;
        std::shared_ptr<DockTerminalContextRegistry> _registry;
        std::mutex _gate;
        std::map<uint64_t, std::weak_ptr<Endpoint>> _windows;
    };
}

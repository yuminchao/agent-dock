#include "precomp.h"
#include "../TerminalApp/DockTerminalHost.h"
using namespace agent_dock;
namespace
{
    struct Fixture
    {
        int consumes{}, opens{}, focuses{}, closes{}, discards{}, transfers{};
        std::function<void(ConsumedPlan)> consumed;
        std::function<void(std::optional<NativeTerminal>)> opened;
        std::function<void(bool)> closed;
        std::vector<std::function<void()>> events;
        bool pauseMovement{};
        std::function<void(bool)> focused, transferred;
        bool throwOpen{}, throwFocus{}, throwClose{}, throwTransfer{}, throwDiscard{};
        TerminalOpenRequest request;
        std::shared_ptr<int> holder = std::make_shared<int>(1);
        DockTerminalHost host;
        Fixture() : host(
            [this](auto, auto, auto, auto, auto callback) { ++consumes; consumed = callback; },
            [this](auto) { ++discards; if (throwDiscard) throw std::runtime_error("cleanup"); },
            TerminalBackend{
                [this](auto r, auto, auto callback) { ++opens; if (throwOpen) throw std::runtime_error("open"); VERIFY_IS_TRUE(r.purpose == request.purpose); VERIFY_IS_TRUE(r.instance.id == request.instance.id); opened = callback; },
                [this](auto&, auto, auto callback) { ++focuses; if (throwFocus) throw std::runtime_error("focus"); focused = callback; if (!pauseMovement) callback(true); },
                [this](auto&, auto callback) { ++closes; if (throwClose) throw std::runtime_error("close"); closed = callback; },
                [this](auto&, auto, auto&, auto callback) { ++transfers; if (throwTransfer) throw std::runtime_error("transfer"); transferred = callback; if (!pauseMovement) callback(true); } },
            [this](auto callback) { events.push_back(callback); })
        {
            request.session = SessionKey{ L"w", L"a", L"s" };
            request.instance = { L"i", 1 };
            request.operation = { L"op", *request.session, 4 };
            request.launchPlanId = L"plan";
            request.ownerWindowId = 4;
        }
        void Consume() { ConsumedPlan plan; plan.ok = true; consumed(plan); }
        void Run() { VERIFY_IS_TRUE(host.Open(request)); Consume(); opened(NativeTerminal{ L"terminal", holder }); }
    };
}
namespace TerminalAppLocalTests
{
    class DockTerminalHostTests
    {
        TEST_CLASS(DockTerminalHostTests);
        // 显式关闭身份隔离取消与重试，旧回调不得完成新关闭。Returns: 无。Raises: 断言失败。
        TEST_METHOD(ExplicitCloseOperationPreservesIdentityAndGeneration)
        {
            Fixture f; std::vector<HostEvent> received;
            auto release=f.host.Subscribe([&](auto e){received.push_back(e);});
            f.Run();
            auto operation=f.request.operation;operation.operationId=L"close-one";
            auto wrong=operation;wrong.target.appSessionId=L"foreign";
            f.host.Close(f.request.instance,wrong);VERIFY_ARE_EQUAL(0,f.closes);
            f.host.Close({f.request.instance.id,0},operation);VERIFY_ARE_EQUAL(0,f.closes);
            f.host.Close(f.request.instance,operation);auto first=f.closed;first(false);
            operation.operationId=L"close-two";f.host.Close(f.request.instance,operation);
            auto second=f.closed;first(true);VERIFY_ARE_EQUAL(0,f.discards);
            second(true);second(true);VERIFY_ARE_EQUAL(1,f.discards);
            for(auto& event:f.events)event();
            VERIFY_ARE_EQUAL(size_t{3},received.size());
            VERIFY_IS_TRUE(received[1].kind==HostEventKind::CloseCancelled);
            VERIFY_IS_TRUE(received[1].operationId==L"close-one");
            VERIFY_IS_TRUE(received[0].sequence<received[1].sequence && received[1].sequence<received[2].sequence);
            VERIFY_IS_TRUE(received[2].kind==HostEventKind::Exited);
        }
        // 仅真实调用与完成证据推进启动知识，消费前取消保持未尝试。Returns: 无。Raises: 断言失败。
        TEST_METHOD(StartupFactsDistinguishUnattemptedUncertainAndConfirmed)
        {
            for(int mode=0;mode<4;++mode)
            {
                Fixture f;std::vector<HostEvent> received;
                auto release=f.host.Subscribe([&](auto event){received.push_back(event);});
                f.throwOpen=mode==3;f.host.Open(f.request);
                if(mode==0)f.host.Close(f.request.instance);
                f.Consume();
                if(mode==1){f.host.Close(f.request.instance);f.opened(NativeTerminal{L"late",f.holder});f.closed(true);}
                if(mode==2)f.opened(std::nullopt);
                for(auto& event:f.events)event();
                VERIFY_ARE_EQUAL(size_t{1},received.size());
                const auto expected=mode==0?NativeStartup::NotAttempted:mode==1?NativeStartup::Confirmed:NativeStartup::Attempted;
                VERIFY_IS_TRUE(received[0].startup==expected);
                VERIFY_ARE_EQUAL(mode==0?0:1,f.opens);
            }
        }
        // 关闭、退出、原生迁移必须主动终结已接纳 Focus，晚回调不再发事实或确认。
        // Returns: 无。Raises: 断言失败。
        TEST_METHOD(SupersededFocusCompletesOnceWithoutWaitingForBackend)
        {
            for(int mode=0;mode<3;++mode)
            {
                Fixture f;f.Run();f.events.clear();f.pauseMovement=true;
                std::vector<HostEvent> received;
                auto release=f.host.Subscribe([&](auto event){received.push_back(event);});
                auto operation=f.request.operation;operation.operationId=L"pending-focus";
                VERIFY_IS_TRUE(f.host.Focus(f.request.instance,operation));
                if(mode==0)f.host.Close(f.request.instance);
                if(mode==1)f.host.Exited(f.request.instance);
                if(mode==2)f.host.ObserveTransferred(f.request.instance,4,8);
                auto before=f.events.size();f.focused(true);f.focused(false);VERIFY_ARE_EQUAL(before,f.events.size());
                for(auto& event:f.events)event();
                int completions=0;
                for(const auto& event:received)
                {
                    VERIFY_IS_TRUE(event.kind!=HostEventKind::Focused && event.kind!=HostEventKind::FocusAcknowledged);
                    if(event.operationId==L"pending-focus")
                    {
                        ++completions;VERIFY_IS_TRUE(event.kind==HostEventKind::OperationFailed);
                        VERIFY_IS_TRUE(event.error->code==L"Superseded");
                    }
                }
                VERIFY_ARE_EQUAL(1,completions);
            }
        }
        TEST_METHOD(OpeningMergesAndRunningFocuses)
        {
            Fixture f; f.host.Open(f.request); f.host.Open(f.request);
            VERIFY_ARE_EQUAL(1, f.consumes); f.Consume();
            f.opened(NativeTerminal{ L"t", std::make_shared<int>(1) });
            f.host.Open(f.request); VERIFY_ARE_EQUAL(1, f.opens); VERIFY_ARE_EQUAL(1, f.focuses);
        }
        TEST_METHOD(CancelBeforeConsumeDoesNotOpen)
        {
            Fixture f; f.host.Open(f.request); f.host.Close(f.request.instance); f.Consume();
            VERIFY_ARE_EQUAL(0, f.opens); VERIFY_ARE_EQUAL(1, f.discards);
        }
        TEST_METHOD(LateOpenOnlyClosesOwnObject)
        {
            Fixture f; f.host.Open(f.request); f.Consume(); f.host.Close(f.request.instance);
            f.opened(NativeTerminal{ L"t", std::make_shared<int>(1) });
            VERIFY_ARE_EQUAL(1, f.closes); VERIFY_ARE_EQUAL(0, f.discards);
            f.closed(true); VERIFY_ARE_EQUAL(1, f.discards);
        }
        TEST_METHOD(CloseCancellationAndTransferKeepNative)
        {
            Fixture f; f.Run(); f.host.Close(f.request.instance); f.closed(false);
            VERIFY_IS_TRUE(f.host.Transfer(f.request.instance, 8, L"right"));
            VERIFY_ARE_EQUAL(1, f.opens); VERIFY_ARE_EQUAL(0, f.discards);
            f.host.Exited({ L"i", 0 }); VERIFY_ARE_EQUAL(0, f.discards);
        }
        TEST_METHOD(ReleasedSubscriptionSuppressesQueuedDelivery)
        {
            Fixture f; int count = 0; auto release = f.host.Subscribe([&](auto) { ++count; });
            f.Run(); release(); for (auto& event : f.events) event(); VERIFY_ARE_EQUAL(0, count);
        }
        TEST_METHOD(IdentityMismatchDoesNotConsume)
        {
            Fixture f; f.host.Open(f.request);
            auto wrong = f.request; wrong.operation.originWindowId = 9; VERIFY_IS_FALSE(f.host.Open(wrong));
            wrong = f.request; wrong.purpose = TerminalPurpose::NativeTerminal; VERIFY_IS_FALSE(f.host.Open(wrong));
            VERIFY_ARE_EQUAL(1, f.consumes);
        }
        TEST_METHOD(EventSequenceUsesSpecifiedQueue)
        {
            Fixture f; std::vector<uint64_t> sequence; auto release = f.host.Subscribe([&](auto event) { sequence.push_back(event.sequence); });
            f.Run(); f.host.Open(f.request); VERIFY_IS_TRUE(sequence.empty());
            for (auto& event : f.events) event(); VERIFY_ARE_EQUAL(size_t{3}, sequence.size());
            VERIFY_IS_TRUE(sequence[0] < sequence[1]);
        }
        TEST_METHOD(FailedConsumeNeverCreatesNative)
        {
            Fixture f; f.host.Open(f.request); f.consumed(ConsumedPlan{});
            VERIFY_ARE_EQUAL(0, f.opens); VERIFY_ARE_EQUAL(1, f.discards);
        }
        TEST_METHOD(NewFocusOperationUsesOriginalOwnerAndTransferPublishesTarget)
        {
            Fixture f; std::vector<HostEvent> received; auto release = f.host.Subscribe([&](auto event) { received.push_back(event); });
            f.Run(); auto operation = f.request.operation; operation.operationId = L"activate"; operation.originWindowId = 99;
            VERIFY_IS_TRUE(f.host.Focus(f.request.instance, operation));
            VERIFY_IS_TRUE(f.host.Transfer(f.request.instance, 8, L"right"));
            for (auto& event : f.events) event();
            VERIFY_ARE_EQUAL(uint64_t{4}, received[1].ownerWindowId);
            VERIFY_IS_TRUE(received[1].kind == HostEventKind::Focused);
            VERIFY_IS_TRUE(received[2].kind == HostEventKind::FocusAcknowledged);
            VERIFY_IS_TRUE(received[2].operationId == L"activate");
            VERIFY_ARE_EQUAL(uint64_t{8}, received[3].ownerWindowId);
            VERIFY_ARE_EQUAL(1, f.consumes); VERIFY_ARE_EQUAL(1, f.opens);
        }
        TEST_METHOD(DestroyedHostCancelsPendingConsumptionSafely)
        {
            std::function<void(ConsumedPlan)> consume; int opens = 0, cleanup = 0, deliveries = 0;
            std::vector<std::function<void()>> queue;
            TerminalBackend backend; backend.open = [&](auto, auto, auto) { ++opens; };
            auto host = std::make_unique<DockTerminalHost>(
                [&](auto, auto, auto, auto, auto callback) { consume = callback; },
                [&](auto) { ++cleanup; }, backend, [&](auto callback) { queue.push_back(callback); });
            Fixture source; auto release = host->Subscribe([&](auto) { ++deliveries; });
            VERIFY_IS_TRUE(host->Open(source.request)); host.reset();
            ConsumedPlan plan; plan.ok = true; consume(plan); release();
            for (auto& event : queue) event();
            VERIFY_ARE_EQUAL(0, opens); VERIFY_ARE_EQUAL(1, cleanup); VERIFY_ARE_EQUAL(0, deliveries);
        }
        TEST_METHOD(LateTerminalIdsAreClosedOnce)
        {
            Fixture f; f.Run(); auto late = NativeTerminal{ L"late", std::make_shared<int>(2) };
            f.opened(late); f.opened(late); VERIFY_ARE_EQUAL(1, f.closes);
            f.opened(NativeTerminal{ L"other", late.holder }); VERIFY_ARE_EQUAL(2, f.closes);
        }
        TEST_METHOD(ConsumedErrorIsPreserved)
        {
            Fixture f; std::vector<HostEvent> received; auto release = f.host.Subscribe([&](auto event) { received.push_back(event); });
            f.host.Open(f.request); ConsumedPlan plan; plan.error = OperationError{ L"inspect", L"consume", L"detail", true }; f.consumed(plan);
            for (auto& event : f.events) event(); VERIFY_IS_TRUE(received[0].error->code == L"inspect");
            VERIFY_IS_TRUE(received[0].error->stage == L"consume" && received[0].error->message == L"detail" && received[0].error->retryable);
            VERIFY_IS_TRUE(received[0].operationId == L"op" && received[0].instance.generation == 1 && received[0].ownerWindowId == 4);
        }
        TEST_METHOD(BackendExceptionsPreserveRecoverableOwnership)
        {
            Fixture f; std::vector<HostEvent> received; auto release = f.host.Subscribe([&](auto event) { received.push_back(event); }); f.Run(); f.throwFocus = true; VERIFY_IS_FALSE(f.host.Focus(f.request.instance, f.request.operation));
            f.throwTransfer = true; VERIFY_IS_FALSE(f.host.Transfer(f.request.instance, 9, L"x"));
            f.throwClose = true; f.host.Close(f.request.instance); f.throwClose = false; f.host.Close(f.request.instance);
            VERIFY_ARE_EQUAL(2, f.closes); f.closed(true); VERIFY_ARE_EQUAL(1, f.discards);
            for (auto& event : f.events) event();
            VERIFY_IS_TRUE(received[1].error->stage == L"focus"); VERIFY_IS_TRUE(received[2].error->stage == L"transfer"); VERIFY_IS_TRUE(received[3].error->stage == L"close");
            VERIFY_IS_TRUE(received[1].instance.id == f.request.instance.id); VERIFY_ARE_EQUAL(uint64_t{4}, received[1].ownerWindowId);
            Fixture failing; failing.throwOpen = true; failing.host.Open(failing.request); failing.Consume(); VERIFY_ARE_EQUAL(1, failing.discards);
        }
        TEST_METHOD(CleanupRetryUsesOnlyStoppedRegisteredInstance)
        {
            Fixture f; f.Run(); VERIFY_IS_FALSE(f.host.RetryCleanup(f.request.instance));
            f.throwDiscard = true; f.host.Close(f.request.instance); f.closed(true); VERIFY_ARE_EQUAL(1, f.discards);
            f.throwDiscard = false; VERIFY_IS_TRUE(f.host.RetryCleanup(f.request.instance));
            VERIFY_IS_FALSE(f.host.RetryCleanup({ L"unknown", 1 })); VERIFY_ARE_EQUAL(2, f.discards);
            VERIFY_ARE_EQUAL(1, f.opens); VERIFY_ARE_EQUAL(1, f.consumes);
        }
        TEST_METHOD(OldCloseCompletionCannotFinishNewClose)
        {
            Fixture f; f.Run(); f.host.Close(f.request.instance); auto first = f.closed;
            first(false); f.host.Close(f.request.instance); auto second = f.closed;
            first(true); first(false); VERIFY_ARE_EQUAL(0, f.discards);
            second(true); VERIFY_ARE_EQUAL(1, f.discards);
        }
        TEST_METHOD(AsyncMovementCommitsOnlyCurrentNativeCompletion)
        {
            Fixture f; std::vector<HostEvent> received; auto release = f.host.Subscribe([&](auto event) { received.push_back(event); });
            f.Run(); f.events.clear(); f.pauseMovement = true;
            auto operation = f.request.operation; operation.operationId = L"focus-other-window"; operation.originWindowId = 99;
            VERIFY_IS_TRUE(f.host.Focus(f.request.instance, operation)); VERIFY_IS_TRUE(f.events.empty());
            auto focus = f.focused; focus(true); focus(true); VERIFY_ARE_EQUAL(size_t{2}, f.events.size());
            for (auto& event : f.events) event(); VERIFY_ARE_EQUAL(uint64_t{4}, received.back().ownerWindowId); f.events.clear();
            VERIFY_IS_TRUE(f.host.Transfer(f.request.instance, 8, L"right")); VERIFY_IS_TRUE(f.events.empty());
            auto failed = f.transferred; failed(false); failed(true);
            for (auto& event : f.events) event(); VERIFY_IS_TRUE(received.back().kind == HostEventKind::OperationFailed);
            VERIFY_ARE_EQUAL(uint64_t{4}, received.back().ownerWindowId); f.events.clear();
            f.host.Transfer(f.request.instance, 8, L"right"); auto moved = f.transferred; moved(true); moved(false);
            for (auto& event : f.events) event(); VERIFY_IS_TRUE(received.back().kind == HostEventKind::Transferred);
            VERIFY_ARE_EQUAL(uint64_t{8}, received.back().ownerWindowId); f.events.clear();
            f.host.Transfer(f.request.instance, 10, L"late"); auto late = f.transferred;
            f.host.Focus(f.request.instance, operation); auto lateFocus = f.focused;
            f.host.Close(f.request.instance); f.closed(true); auto size = f.events.size(); late(true); lateFocus(true);
            VERIFY_ARE_EQUAL(size, f.events.size());
        }
        TEST_METHOD(NativeFactsDeduplicateAndCommandAcknowledgesWithoutStealingFocus)
        {
            Fixture f; f.Run(); f.events.clear(); f.pauseMovement = true;
            std::vector<HostEvent> received;
            auto release = f.host.Subscribe([&](auto event) { received.push_back(event); });
            auto drain = [&] { auto queue = std::move(f.events); f.events.clear(); for (auto& event : queue) event(); };
            f.host.ObserveFocused(f.request.instance, 99); drain(); VERIFY_IS_TRUE(received.empty());
            f.host.Focus(f.request.instance, f.request.operation);
            f.host.ObserveFocused(f.request.instance, 4);
            f.host.ObserveFocused(f.request.instance, 4); drain();
            VERIFY_ARE_EQUAL(size_t{1}, received.size());
            VERIFY_IS_TRUE(received.back().kind == HostEventKind::Focused);
            f.host.ObserveFocusCleared(4);
            f.focused(true); f.focused(true); drain();
            VERIFY_ARE_EQUAL(size_t{2}, received.size());
            VERIFY_IS_TRUE(received.back().kind == HostEventKind::FocusAcknowledged);
            auto next = f.request.operation; next.operationId = L"next-focus";
            f.host.Focus(f.request.instance, next); f.focused(true); drain();
            VERIFY_ARE_EQUAL(size_t{4}, received.size());
            VERIFY_IS_TRUE(received[2].kind == HostEventKind::Focused);
            VERIFY_IS_TRUE(received.back().operationId == L"next-focus");
            f.host.ObserveFocusCleared(4); f.host.ObserveFocused(f.request.instance, 4); drain();
            VERIFY_ARE_EQUAL(size_t{5}, received.size());
            VERIFY_ARE_EQUAL(2, f.focuses);
        }
        TEST_METHOD(TransferCompletionSurvivesCancelledClose)
        {
            for (int timing = 0; timing < 4; ++timing)
            {
                Fixture f; std::vector<HostEvent> received; auto release = f.host.Subscribe([&](auto event) { received.push_back(event); });
                f.Run(); f.pauseMovement = true; f.host.Transfer(f.request.instance, 8, L"right"); auto transfer = f.transferred;
                f.host.Close(f.request.instance);
                if (timing == 0) { transfer(true); f.closed(false); }
                if (timing == 1) { f.closed(false); transfer(true); }
                if (timing == 2) { f.closed(true); transfer(true); }
                if (timing == 3) { transfer(false); f.closed(false); }
                transfer(true); transfer(false);
                for (auto& event : f.events) event();
                int moved = 0; for (const auto& event : received) if (event.kind == HostEventKind::Transferred) ++moved;
                VERIFY_ARE_EQUAL(timing < 2 ? 1 : 0, moved);
                if (timing < 2) { VERIFY_ARE_EQUAL(uint64_t{8}, received.back().ownerWindowId); }
                if (timing == 3) VERIFY_ARE_EQUAL(uint64_t{4}, received.back().ownerWindowId);
                VERIFY_ARE_EQUAL(1, f.opens); VERIFY_ARE_EQUAL(1, f.consumes);
            }
        }
        TEST_METHOD(NativeTransferFactsPreserveOwnerAndRejectLateDuplicates)
        {
            Fixture f; std::vector<HostEvent> received; auto release = f.host.Subscribe([&](auto event) { received.push_back(event); });
            f.Run();
            f.host.ObserveTransferred(f.request.instance, 4, 8);
            f.host.ObserveTransferred(f.request.instance, 4, 8);
            f.host.ObserveTransferred(f.request.instance, 4, 9);
            f.host.Close(f.request.instance);
            f.host.ObserveTransferred(f.request.instance, 8, 9);
            f.closed(false);
            f.host.Exited(f.request.instance);
            f.host.ObserveTransferred(f.request.instance, 9, 10);
            for (auto& event : f.events) event();
            int moved{};
            for (const auto& event : received) if (event.kind == HostEventKind::Transferred) ++moved;
            VERIFY_ARE_EQUAL(2, moved);
            VERIFY_ARE_EQUAL(uint64_t{9}, received.back().ownerWindowId);
            VERIFY_ARE_EQUAL(1, f.opens); VERIFY_ARE_EQUAL(1, f.consumes);
        }
        TEST_METHOD(AbandonedTransferReportsRecoverableDiagnosticAndDoesNotRevive)
        {
            Fixture f; std::vector<HostEvent> received; auto release = f.host.Subscribe([&](auto event) { received.push_back(event); });
            f.Run(); f.host.TransferAbandoned(f.request.instance); f.host.TransferAbandoned(f.request.instance);
            f.host.ObserveTransferred(f.request.instance, 4, 8);
            for (auto& event : f.events) event();
            int failed{}, exited{}, moved{};
            for (const auto& event : received)
            {
                if (event.kind == HostEventKind::OperationFailed) { ++failed; VERIFY_IS_TRUE(event.error->code == L"TransferAbandoned"); }
                if (event.kind == HostEventKind::Exited) ++exited;
                if (event.kind == HostEventKind::Transferred) ++moved;
            }
            VERIFY_ARE_EQUAL(1, failed); VERIFY_ARE_EQUAL(1, exited); VERIFY_ARE_EQUAL(0, moved);
            VERIFY_ARE_EQUAL(1, f.opens);
        }
        TEST_METHOD(DuplicateBackendCompletionIsIdempotent)
        {
            Fixture f; int count = 0; auto release = f.host.Subscribe([&](auto) { ++count; }); f.Run(); f.opened(NativeTerminal{ L"terminal", f.holder });
            VERIFY_ARE_EQUAL(0, f.closes);
            for (auto& event : f.events) event(); VERIFY_ARE_EQUAL(1, count);
            f.host.Close(f.request.instance); f.closed(true); f.closed(true);
            VERIFY_ARE_EQUAL(1, f.discards);
        }
    };
}

#include "precomp.h"
#include "../TerminalApp/DockTerminalContext.h"
#include "../TerminalApp/DockPageTerminalBackend.h"
#include "../TerminalApp/DockPageTerminalOwnership.h"
#include "../TerminalApp/DockLayoutRestore.h"
using namespace agent_dock;
namespace TerminalAppLocalTests
{
    class DockTerminalContextTests
    {
        TEST_CLASS(DockTerminalContextTests);
        TEST_METHOD(DetachedSourceClosePreservesReceiverDescriptorAndNeverReadsControl)
        {
            for (const auto id : {uint64_t{0}, uint64_t{42}})
            {
                // wholeTab Shutdown 与失败 Pane.Close 都经过相同包装器关闭入口。
                for (int path = 0; path != 2; ++path)
                {
                    bool detached{};
                    int reads{}, sourceCloses{};
                    auto getter = [&] { if (detached) throw std::runtime_error("detached identity"); ++reads; return id; };
                    DockPaneContentOwnership source{getter()};
                    DockManagedContents::Set(id, L"source");
                    auto cleanup = wil::scope_exit([&] { DockManagedContents::Erase(id); });
                    detached = true;
                    source.Detached();
                    DockManagedContents::Set(id, L"receiver");
                    auto erase = [&](uint64_t content) { DockManagedContents::Erase(content); };
                    source.Close(erase, [&] { ++sourceCloses; });
                    source.Close(erase, [&] { ++sourceCloses; });
                    VERIFY_ARE_EQUAL(1, reads);
                    VERIFY_ARE_EQUAL(1, sourceCloses);
                    const auto descriptor = DockManagedContents::Get(id);
                    VERIFY_IS_TRUE(descriptor.has_value());
                    if (descriptor) VERIFY_IS_TRUE(descriptor->descriptor == L"receiver");
                    DockPaneContentOwnership receiver{id};
                    receiver.Close(erase, [] {});
                    VERIFY_IS_FALSE(DockManagedContents::Get(id).has_value());
                }
            }
        }
        TEST_METHOD(DetachCachesAllIdentityBeforeControlBecomesUnreadable)
        {
            bool detached{}, committed{}, failed{};
            int reads{};
            auto getter = [&] { if (detached) throw std::runtime_error("detached control getter"); ++reads; return 42; };
            bool escaped{};
            try
            {
                DockPageTerminalOwnership::DetachPrepared(
                    [&] { return std::make_tuple(getter(), getter(), getter()); },
                    [&] { detached = true; },
                    [&](const auto& cached) { VERIFY_ARE_EQUAL(42, std::get<0>(cached)); committed = true; },
                    [&](const auto&) { failed = true; });
            }
            catch (...) { escaped = true; }
            VERIFY_IS_FALSE(escaped);
            VERIFY_ARE_EQUAL(3, reads);
            VERIFY_IS_TRUE(detached && committed && !failed);
        }

        TEST_METHOD(DetachedRegistrationFailureUsesPreparedOwnCleanup)
        {
            bool detached{};
            int ownClosed{}, unrelatedClosed{}, reads{};
            struct Prepared { int content; std::function<void()> close; };
            bool escaped{};
            try
            {
                DockPageTerminalOwnership::DetachPrepared(
                    [&] { VERIFY_IS_FALSE(detached); ++reads; return Prepared{42, [&] { ++ownClosed; }}; },
                    [&] { detached = true; },
                    [&](const Prepared& cached) { VERIFY_IS_TRUE(detached); VERIFY_ARE_EQUAL(42, cached.content); throw std::runtime_error("cleanup registration"); },
                    [&](Prepared& cached) { VERIFY_IS_TRUE(detached); cached.close(); });
            }
            catch (...) { escaped = true; }
            VERIFY_IS_TRUE(escaped);
            VERIFY_ARE_EQUAL(1, reads);
            VERIFY_ARE_EQUAL(1, ownClosed);
            VERIFY_ARE_EQUAL(0, unrelatedClosed);
        }

        TEST_METHOD(SourceForgetClearsEveryMappingAndPreservesPending)
        {
            std::map<uint64_t, int> tabs{{1, 10}, {2, 10}, {3, 20}}, instances = tabs, purposes = tabs;
            std::set<uint64_t> pending{1, 2};
            int retired{};
            DockPageTerminalOwnership::ForgetTab(10, tabs, instances, purposes, [&](uint64_t id) { if (!pending.contains(id)) ++retired; });
            VERIFY_ARE_EQUAL(size_t{1}, tabs.size());
            VERIFY_ARE_EQUAL(size_t{1}, instances.size());
            VERIFY_ARE_EQUAL(size_t{1}, purposes.size());
            VERIFY_IS_TRUE(tabs.contains(3));
            VERIFY_ARE_EQUAL(0, retired);
        }
        TEST_METHOD(PageOwnershipInsertionFailureRollsBackOnlyOwnContent)
        {
            struct FailingMap : std::map<uint64_t, int>
            {
                void emplace(uint64_t, const int&) { throw std::runtime_error("insert"); }
            };
            std::map<uint64_t, int> tabs{{7, 7}}, instances{{7, 7}};
            FailingMap purposes;
            purposes[7] = 7;
            bool failed{};
            try { DockPageTerminalOwnership::Attach(8, tabs, instances, purposes, 8, 8, 8); }
            catch (...) { failed = true; }
            VERIFY_IS_TRUE(failed);
            VERIFY_ARE_EQUAL(size_t{1}, tabs.size());
            VERIFY_ARE_EQUAL(size_t{1}, instances.size());
            VERIFY_ARE_EQUAL(size_t{1}, purposes.size());
            DockPageTerminalOwnership::Erase(7, tabs, instances, purposes);
            VERIFY_IS_TRUE(tabs.empty() && instances.empty() && purposes.empty());
        }
        TEST_METHOD(TransferWaitsForRealAttachment)
        {
            auto registry = std::make_shared<DockTerminalContextRegistry>();
            const auto parent = std::filesystem::temp_directory_path() / (L"dock-transfer-" + std::to_wstring(GetTickCount64()));
            std::filesystem::create_directories(parent);
            auto cleanup = wil::scope_exit([&] { registry->Retire({L"i", 1}); std::filesystem::remove_all(parent); });
            OperationContext operation{L"op", {L"w", L"a", L"s"}, 11};
            registry->Allocate(Client{L"a", L"w", L"client.exe", L"", AgentKind::Codex}, Workspace{L"w", L"project", parent.wstring()}, operation, {L"i", 1}, parent / L"resources", parent / L"cursor");
            auto router = std::make_shared<DockPageTerminalBackend>(registry);
            auto source = std::make_shared<DockPageTerminalBackend::Endpoint>();
            auto target = std::make_shared<DockPageTerminalBackend::Endpoint>();
            source->dispatch = target->dispatch = [](auto work) { work(); return true; };
            auto identity = std::make_shared<PageTerminalIdentity>(); identity->instance = {L"i", 1}; identity->contentId = 42;
            NativeTerminal native{L"42", identity};
            int sends{}, completions{};
            source->transfer = [&](auto sent, auto window, auto, auto done) {
                VERIFY_IS_TRUE(sent.holder == native.holder);
                VERIFY_ARE_EQUAL(uint64_t{22}, window);
                ++sends; done(true);
            };
            router->Register(11, source); router->Register(22, target);
            router->AsBackend().transfer(native, 22, L"wholeTab", [&](bool) { ++completions; });
            VERIFY_ARE_EQUAL(1, sends);
            VERIFY_ARE_EQUAL(0, completions);
            VERIFY_ARE_EQUAL(uint64_t{11}, *registry->Owner(identity->instance));
            const auto context = registry->Find(identity->instance);
            const auto ticket = router->TransferTicket(42);
            VERIFY_IS_TRUE(router->PendingFor(42, 22) == identity);
            VERIFY_IS_FALSE(router->AttachConfirmed(42, 33));
            VERIFY_IS_TRUE(router->BeginAttach(42, 22));
            VERIFY_IS_TRUE(router->AttachConfirmed(42, 22));
            VERIFY_ARE_EQUAL(1, completions);
            VERIFY_ARE_EQUAL(uint64_t{22}, *registry->Owner(identity->instance));
            VERIFY_IS_TRUE(registry->Find(identity->instance) == context);
            VERIFY_IS_FALSE(router->AttachConfirmed(42, 22));
            VERIFY_IS_FALSE(router->BeginAttach(42, 22));
            router->TransferFailed(42, ticket);
            VERIFY_ARE_EQUAL(1, completions);
            target->transfer = [](auto, auto, auto, auto done) { done(true); };
            router->AsBackend().transfer(native, 11, L"pane", [&](bool ok) { VERIFY_IS_TRUE(ok); ++completions; });
            router->TransferFailed(42, ticket);
            VERIFY_IS_TRUE(router->PendingFor(42, 11) != nullptr);
            VERIFY_IS_TRUE(router->AttachConfirmed(42, 11));
            VERIFY_ARE_EQUAL(2, completions);
            // 原生 windowName/new/-1 由原生层解析；被动来源 Rebind 不得认领。
            int nativeFacts{};
            VERIFY_IS_TRUE(router->BeginNativeTransfer(identity, 11, [&](uint64_t actual) { VERIFY_ARE_EQUAL(uint64_t{22}, actual); ++nativeFacts; }) != 0);
            VERIFY_IS_FALSE(router->PendingFor(42, 11) != nullptr);
            VERIFY_IS_FALSE(router->PendingFor(42, 22) != nullptr);
            VERIFY_IS_FALSE(router->AttachConfirmed(42, 11));
            VERIFY_IS_TRUE(router->BeginAttach(42, 22));
            VERIFY_IS_TRUE(router->AttachConfirmed(42, 22));
            VERIFY_ARE_EQUAL(1, nativeFacts);
            VERIFY_IS_FALSE(router->BeginAttach(42, 22));
            VERIFY_IS_FALSE(router->AttachConfirmed(42, 22));
            // 首次原生移动的新托管内容也必须经过相同协议。
            const auto freshIdentity = std::make_shared<PageTerminalIdentity>(*identity);
            freshIdentity->contentId = 43;
            VERIFY_IS_TRUE(router->BeginNativeTransfer(freshIdentity, 22, [&](uint64_t actual) { VERIFY_ARE_EQUAL(uint64_t{11}, actual); ++nativeFacts; }) != 0);
            VERIFY_IS_TRUE(router->BeginAttach(43, 11));
            VERIFY_IS_TRUE(router->AttachConfirmed(43, 11));
            VERIFY_ARE_EQUAL(2, nativeFacts);
            VERIFY_IS_TRUE(registry->Find(identity->instance) == context);
        }
        TEST_METHOD(TransferCancellationRestoresAndRejectsLateTarget)
        {
            auto registry = std::make_shared<DockTerminalContextRegistry>();
            const auto parent = std::filesystem::temp_directory_path() / (L"dock-transfer-cancel-" + std::to_wstring(GetTickCount64()));
            std::filesystem::create_directories(parent);
            auto cleanup = wil::scope_exit([&] { registry->Retire({L"i", 1}); std::filesystem::remove_all(parent); });
            OperationContext operation{L"op", {L"w", L"a", L"s"}, 11};
            registry->Allocate(Client{L"a", L"w", L"client.exe", L"", AgentKind::Codex}, Workspace{L"w", L"project", parent.wstring()}, operation, {L"i", 1}, parent / L"resources", parent / L"cursor");
            auto router = std::make_shared<DockPageTerminalBackend>(registry);
            auto source = std::make_shared<DockPageTerminalBackend::Endpoint>();
            auto target = std::make_shared<DockPageTerminalBackend::Endpoint>();
            source->dispatch = target->dispatch = [](auto work) { work(); return true; };
            auto identity = std::make_shared<PageTerminalIdentity>(); identity->instance = {L"i", 1}; identity->contentId = 42;
            NativeTerminal native{L"42", identity};
            int completions{}, restored{}, closed{};
            std::function<void(bool)> late;
            source->transfer = [&](auto, auto, auto, auto done) { late = done; router->Departing(42, [&](auto complete) { ++closed; registry->Retire(identity->instance); complete(); }); done(true); };
            bool targetAttached = true;
            target->rollbackIncoming = [&](uint64_t id) { VERIFY_ARE_EQUAL(uint64_t{42}, id); targetAttached = false; return true; };
            source->settle = [&](auto sent, bool restore, auto done) {
                VERIFY_IS_FALSE(targetAttached);
                VERIFY_IS_TRUE(sent.holder == identity);
                if (restore)
                {
                    ++restored;
                    VERIFY_IS_FALSE(router->BeginAttach(42, 22));
                    VERIFY_IS_TRUE(router->BeginAttach(42, 11));
                    VERIFY_IS_TRUE(router->AttachConfirmed(42, 11));
                }
                done();
            };
            router->Register(11, source); router->Register(22, target);
            router->AsBackend().transfer(native, 22, L"wholeTab", [&](bool ok) { VERIFY_IS_FALSE(ok); ++completions; });
            router->BeginAttach(42, 22);
            router->AttachFailed(42, 22);
            late(false); late(true);
            VERIFY_ARE_EQUAL(1, completions); VERIFY_ARE_EQUAL(1, restored); VERIFY_ARE_EQUAL(0, closed);
            VERIFY_ARE_EQUAL(uint64_t{11}, *registry->Owner(identity->instance));
            router->Register(22, target);
            const auto restore = source->settle;
            source->settle = [](auto, auto, auto done) { done(); };
            target->dispatch = [](auto) { return false; };
            router->AsBackend().transfer(native, 22, L"wholeTab", [&](bool ok) { VERIFY_IS_FALSE(ok); ++completions; });
            VERIFY_ARE_EQUAL(2, completions); VERIFY_ARE_EQUAL(0, closed);
            VERIFY_ARE_EQUAL(uint64_t{11}, *registry->Owner(identity->instance));
            source->settle = restore;
            target->dispatch = [](auto work) { work(); return true; };
            uint64_t deadline{};
            source->startDeadline = [&](uint64_t content, uint64_t ticket) { VERIFY_ARE_EQUAL(uint64_t{42}, content); deadline = ticket; };
            router->AsBackend().transfer(native, 22, L"wholeTab", [&](bool ok) { VERIFY_IS_FALSE(ok); ++completions; });
            router->TransferFailed(42, deadline);
            VERIFY_ARE_EQUAL(3, completions); VERIFY_ARE_EQUAL(2, restored); VERIFY_ARE_EQUAL(0, closed);
            VERIFY_IS_FALSE(router->BeginAttach(42, 22));
            router->AsBackend().transfer(native, 22, L"wholeTab", [&](bool ok) { VERIFY_IS_FALSE(ok); ++completions; });
            router->Unregister(11); source.reset();
            router->Unregister(22);
            late(false); late(false);
            VERIFY_ARE_EQUAL(4, completions); VERIFY_ARE_EQUAL(1, closed);
            VERIFY_IS_FALSE(registry->Find(identity->instance) != nullptr);
        }
        TEST_METHOD(SecondRollbackFailureClosesOnlyOwnConnectionBeforeCompletion)
        {
            auto registry = std::make_shared<DockTerminalContextRegistry>();
            const auto parent = std::filesystem::temp_directory_path() / (L"dock-double-rollback-" + std::to_wstring(GetTickCount64()));
            std::filesystem::create_directories(parent);
            auto cleanup = wil::scope_exit([&] { registry->Retire({L"i", 1}); std::filesystem::remove_all(parent); });
            OperationContext operation{L"op", {L"w", L"a", L"s"}, 11};
            registry->Allocate(Client{L"a", L"w", L"client.exe", L"", AgentKind::Codex}, Workspace{L"w", L"project", parent.wstring()}, operation, {L"i", 1}, parent / L"resources", parent / L"cursor");
            auto router = std::make_shared<DockPageTerminalBackend>(registry);
            auto source = std::make_shared<DockPageTerminalBackend::Endpoint>();
            auto target = std::make_shared<DockPageTerminalBackend::Endpoint>();
            source->dispatch = target->dispatch = [](auto work) { work(); return true; };
            auto identity = std::make_shared<PageTerminalIdentity>(); identity->instance = {L"i", 1}; identity->contentId = 42;
            NativeTerminal native{L"42", identity};
            int restored{}, closeCalls{}, completions{};
            std::function<void()> closed;
            source->transfer = [&](auto, auto, auto, auto done) {
                router->Departing(42, [&](auto complete) { ++closeCalls; closed = complete; }); done(true);
            };
            source->settle = [&](auto, bool restore, auto done) { if (restore) ++restored; done(); };
            target->rollbackIncoming = [](uint64_t) -> bool { throw std::runtime_error("second rollback failed"); };
            router->Register(11, source); router->Register(22, target);
            router->AsBackend().transfer(native, 22, L"wholeTab", [&](bool ok) { VERIFY_IS_FALSE(ok); ++completions; });
            VERIFY_IS_TRUE(router->BeginAttach(42, 22));
            router->AttachFailed(42, 22); router->AttachFailed(42, 22); router->TransferFailed(42);
            VERIFY_ARE_EQUAL(0, restored); VERIFY_ARE_EQUAL(1, closeCalls); VERIFY_ARE_EQUAL(0, completions);
            VERIFY_ARE_EQUAL(uint64_t{0}, router->BeginNativeTransfer(identity, 11, [](uint64_t) {}));
            VERIFY_IS_FALSE(router->BeginAttach(42, 11));
            registry->Retire(identity->instance); closed(); closed();
            VERIFY_ARE_EQUAL(1, completions);
            VERIFY_IS_FALSE(router->AttachConfirmed(42, 22));
            VERIFY_IS_FALSE(registry->Owner(identity->instance).has_value());
        }
        TEST_METHOD(PageRouterDeferredThrowCompletesOnce)
        {
            auto registry = std::make_shared<DockTerminalContextRegistry>();
            const auto parent = std::filesystem::temp_directory_path() / (L"dock-router-throw-" + std::to_wstring(GetTickCount64()));
            std::filesystem::create_directories(parent);
            auto cleanup = wil::scope_exit([&] { registry->Retire({L"i", 1}); std::filesystem::remove_all(parent); });
            OperationContext operation{L"op", {L"w", L"a", L"s"}, 11};
            registry->Allocate(Client{L"a", L"w", L"client.exe", L"", AgentKind::Codex}, Workspace{L"w", L"project", parent.wstring()}, operation, {L"i", 1}, parent / L"resources", parent / L"cursor");
            auto router = std::make_shared<DockPageTerminalBackend>(registry);
            auto endpoint = std::make_shared<DockPageTerminalBackend::Endpoint>();
            std::function<void()> queued;
            endpoint->dispatch = [&](auto action) { queued = action; return true; };
            endpoint->focus = [](auto, auto) { throw std::runtime_error("UI focus"); };
            router->Register(11, endpoint);
            auto identity = std::make_shared<PageTerminalIdentity>(); identity->instance = {L"i", 1};
            NativeTerminal native{L"1", identity};
            int completions{};
            router->AsBackend().focus(native, 11, [&](bool ok) { VERIFY_IS_FALSE(ok); ++completions; });
            bool escaped{};
            try { queued(); queued(); } catch (...) { escaped = true; }
            VERIFY_IS_FALSE(escaped);
            VERIFY_ARE_EQUAL(1, completions);
            endpoint->dispatch = [&](auto action) { queued = action; return false; };
            int calls{};
            endpoint->focus = [&](auto, auto done) { ++calls; done(true); done(true); };
            completions = 0;
            router->AsBackend().focus(native, 11, [&](bool ok) { VERIFY_IS_FALSE(ok); ++completions; });
            queued();
            VERIFY_ARE_EQUAL(1, completions);
            VERIFY_ARE_EQUAL(0, calls);
            endpoint->dispatch = [&](auto action) { queued = action; return true; };
            completions = 0;
            router->AsBackend().focus(native, 11, [&](bool ok) { VERIFY_IS_TRUE(ok); ++completions; });
            queued(); queued();
            VERIFY_ARE_EQUAL(1, completions);
            VERIFY_ARE_EQUAL(1, calls);
        }
        TEST_METHOD(PageRouterDefersAndRejectsVanishedWindow)
        {
            auto registry = std::make_shared<DockTerminalContextRegistry>();
            const auto parent = std::filesystem::temp_directory_path() / (L"dock-router-" + std::to_wstring(GetTickCount64()));
            std::filesystem::create_directories(parent);
            auto cleanup = wil::scope_exit([&] { registry->Retire({L"i", 1}); std::filesystem::remove_all(parent); });
            OperationContext operation{L"op", {L"w", L"a", L"s"}, 11};
            registry->Allocate(Client{L"a", L"w", L"client.exe", L"", AgentKind::Codex}, Workspace{L"w", L"project", parent.wstring()}, operation, {L"i", 1}, parent / L"resources", parent / L"cursor");
            auto router = std::make_shared<DockPageTerminalBackend>(registry);
            auto endpoint = std::make_shared<DockPageTerminalBackend::Endpoint>();
            std::function<void()> queued;
            endpoint->dispatch = [&](auto action) { queued = action; return true; };
            bool called = false;
            endpoint->open = [&](auto, auto, auto, auto done) { called = true; done(std::nullopt); };
            router->Register(11, endpoint);
            TerminalOpenRequest request; request.instance = {L"i", 1};
            ConsumedPlan plan; plan.ok = true; plan.instance = request.instance; plan.operation = operation;
            plan.launchPlanId = L"plan"; plan.planPath = (parent / L"resources" / L"launch-plan.json").wstring();
            plan.expectedNativeSessionId = L"native";
            plan.version = L"1";
            bool completed = false;
            router->AsBackend().open(request, plan, [&](auto native) { VERIFY_IS_FALSE(native.has_value()); completed = true; });
            VERIFY_IS_FALSE(completed);
            endpoint.reset();
            queued();
            VERIFY_IS_TRUE(completed);
            VERIFY_IS_FALSE(called);
        }
        TEST_METHOD(SourceAndOwnerRemainIndependent)
        {
            const auto parent = std::filesystem::temp_directory_path() / (L"dock-context-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
            std::filesystem::create_directories(parent);
            auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(parent); });
            DockTerminalContextRegistry registry;
            Client client{L"a", L"w", L"client.exe", L"", AgentKind::Codex};
            Workspace workspace{L"w", L"project", parent.wstring()};
            OperationContext operation{L"op", {L"w", L"a", L"s"}, 11};
            InstanceKey instance{L"instance", 1};
            const auto dto = registry.Allocate(client, workspace, operation, instance, parent / L"resources", parent / L"cursor");
            VERIFY_IS_TRUE(dto.hostIntegration.hostPid == GetCurrentProcessId());
            VERIFY_IS_TRUE(dto.resourceDirectory == (parent / L"resources").wstring());
            auto context = registry.Find(instance);
            const auto repeated = registry.Allocate(client, workspace, operation, instance, parent / L"resources", parent / L"cursor");
            VERIFY_IS_TRUE(repeated.hostIntegration.eventPipe == dto.hostIntegration.eventPipe);
            VERIFY_IS_TRUE(registry.Find(instance) == context);
            workspace.path = L"changed";
            VERIFY_IS_TRUE(context->workspace.path == parent.wstring());
            VERIFY_IS_TRUE(registry.TransferOwner(instance, 11, 22));
            VERIFY_IS_TRUE(*registry.Owner(instance) == 22);
            VERIFY_IS_TRUE(context->operation.originWindowId == 11);
            VERIFY_IS_FALSE(registry.TransferOwner(instance, 11, 33));
            VERIFY_IS_TRUE(registry.Find(instance) == context);
            ConsumedPlan plan;
            plan.ok = true; plan.instance = instance; plan.operation = operation;
            plan.version = L"1.0"; plan.launchPlanId = L"plan";
            plan.planPath = (parent / L"resources" / L"launch-plan.json").wstring();
            plan.expectedNativeSessionId = L"native";
            auto wrong = plan; wrong.operation.originWindowId = 22;
            bool mismatch{};
            try { registry.Apply(wrong); } catch (const std::invalid_argument&) { mismatch = true; }
            VERIFY_IS_TRUE(mismatch);
            VERIFY_IS_TRUE(registry.Apply(plan) == context);
            VERIFY_IS_TRUE(context->launch->nativeSessionId == L"native");
            VERIFY_IS_TRUE(context->launch->clientVersion == L"1.0");
            bool duplicate{};
            try { registry.Allocate(client, context->workspace, operation, instance, parent / L"unrelated", parent / L"cursor"); }
            catch (const std::invalid_argument&) { duplicate = true; }
            VERIFY_IS_TRUE(duplicate);
            VERIFY_IS_FALSE(std::filesystem::exists(parent / L"unrelated"));
            VERIFY_IS_TRUE(registry.Retire(instance));
            VERIFY_IS_FALSE(registry.Find(instance) != nullptr);
            VERIFY_IS_FALSE(registry.Retire(instance));
            ConsumedPlan late; late.instance = instance;
            bool rejected{};
            try { registry.Apply(late); } catch (const std::invalid_argument&) { rejected = true; }
            VERIFY_IS_TRUE(rejected);
        }
        TEST_METHOD(RetirementAndCallbacksAreIsolated)
        {
            const auto parent = std::filesystem::temp_directory_path() / (L"dock-context-clean-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
            std::filesystem::create_directories(parent);
            auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(parent); });
            DockTerminalContextRegistry registry;
            Client client{L"a", L"w", L"client.exe", L"", AgentKind::Codex};
            Workspace workspace{L"w", L"project", parent.wstring()};
            OperationContext operation{L"op", {L"w", L"a", L"s"}, 1};
            InstanceKey first{L"i", 1}, second{L"i", 2};
            int native{}, status{}, memory{}, history{}, metadata{};
            TerminalCaptureCallbacks callbacks;
            callbacks.nativeBound = [&](const auto&) { ++native; };
            callbacks.status = [&](const auto&) { ++status; };
            callbacks.memory = [&](const auto&) { ++memory; };
            callbacks.metadata = [&](const auto&) { ++metadata; };
            callbacks.history = [&](const auto&, auto) { ++history; return HistoryHostResult{}; };
            registry.Allocate(client, workspace, operation, first, parent / L"first", parent / L"cursor1", callbacks);
            registry.Allocate(client, workspace, operation, second, parent / L"second", parent / L"cursor2");
            auto context = registry.Find(first);
            context->callbacks.nativeBound("native"); context->callbacks.status("status");
            context->callbacks.memory(CapturedEvent{}); context->callbacks.metadata(DockSourceMetadata{});
            context->callbacks.history("session", Json::Value{});
            VERIFY_IS_TRUE(native == 1 && status == 1 && memory == 1 && history == 1 && metadata == 1);
            VERIFY_IS_TRUE(registry.Find(first)->launch != registry.Find(second)->launch);
            VERIFY_IS_FALSE(registry.Find({L"i", 3}) != nullptr);
            auto wrong = operation; wrong.target.workspaceId = L"other";
            bool rejected{};
            try { registry.Allocate(client, workspace, wrong, first, parent / L"first", parent / L"cursor1"); }
            catch (const std::invalid_argument&) { rejected = true; }
            VERIFY_IS_TRUE(rejected);
            std::ofstream(parent / L"second" / L"sentinel") << "keep";
            VERIFY_IS_TRUE(registry.Retire(first));
            VERIFY_IS_TRUE(std::filesystem::exists(parent / L"first"));
            context.reset();
            VERIFY_IS_FALSE(std::filesystem::exists(parent / L"first"));
            VERIFY_IS_TRUE(registry.Find(second) != nullptr);
            VERIFY_IS_TRUE(registry.Retire(second));
            VERIFY_IS_TRUE(std::filesystem::exists(parent / L"second" / L"sentinel"));
        }
    };
}

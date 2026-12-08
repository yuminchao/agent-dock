#include "precomp.h"
#include "../TerminalApp/DockCliRuntime.h"
#include "../TerminalApp/DockAgentLaunch.h"
#include "../TerminalApp/DockCodexChatHost.h"
#include <json/json.h>
using namespace agent_dock;
namespace TerminalAppLocalTests
{
    class DockCliRuntimeTests
    {
        TEST_CLASS(DockCliRuntimeTests);
        static CliScheduler Inline()
        {
            return [](auto task) { task(); };
        }
        static std::wstring IntegrationRoot()
        {
            wchar_t value[32768]{};
            const auto size = GetEnvironmentVariableW(L"AGENT_DOCK_CLI_TEST_RUNTIME", value, 32768);
            return size && size < 32768 ? std::wstring{ value, size } : std::wstring{};
        }
        TEST_METHOD(RealProcessSeparatesLargeUtf8StdinAndStderr)
        {
            const auto root = IntegrationRoot();
            if (root.empty())
            {
                WEX::Logging::Log::Comment(L"SKIP: AGENT_DOCK_CLI_TEST_RUNTIME 未设置");
                return;
            }
            CliProcessRequest request{ root + L"/runtime/node/node.exe", root + L"/cli-runtime/tests/fixtures/echo-stdin.mjs", root, {}, 5000 };
            request.input = std::string(100000, 'x') + "中文 \" %PATH% ` $()";
            const auto reply = RunCliProcess(request, {});
            VERIFY_IS_TRUE(reply.started);
            VERIFY_IS_FALSE(reply.timedOut);
            VERIFY_IS_FALSE(reply.truncated);
            VERIFY_ARE_EQUAL(uint32_t{ 0 }, reply.exitCode);
            VERIFY_ARE_EQUAL(request.input, reply.standardOutput);
            VERIFY_ARE_EQUAL(std::string{ "separate diagnostic" }, reply.standardError);
        }
        TEST_METHOD(RealProcessTimeoutUnblocksBackpressuredStdin)
        {
            const auto root = IntegrationRoot();
            if (root.empty())
            {
                WEX::Logging::Log::Comment(L"SKIP: AGENT_DOCK_CLI_TEST_RUNTIME 未设置");
                return;
            }
            CliProcessRequest request{ root + L"/runtime/node/node.exe", root + L"/cli-runtime/tests/fixtures/wait.mjs", root, std::string(200000, 'x'), 100 };
            const auto started = GetTickCount64();
            const auto reply = RunCliProcess(request, {});
            VERIFY_IS_TRUE(reply.started);
            VERIFY_IS_TRUE(reply.timedOut);
            VERIFY_IS_TRUE(GetTickCount64() - started < 3000);
        }
        TEST_METHOD(RealProcessExchangesFramesBeforeInputCloses)
        {
            const auto root = IntegrationRoot();
            if (root.empty())
            {
                WEX::Logging::Log::Comment(L"SKIP: AGENT_DOCK_CLI_TEST_RUNTIME 未设置");
                return;
            }
            CliProcessRequest request{ root + L"/runtime/node/node.exe", root + L"/cli-runtime/tests/fixtures/chat-stdio.mjs", root, "first\n", 5000 };
            std::atomic_uint received{};
            bool verifiedDriver{};
            bool sentSecond{};
            request.nextInput = [&]() -> std::optional<std::string> {
                if (received < 2)
                {
                    if (received == 1 && !sentSecond)
                    {
                        sentSecond = true;
                        return "second\n";
                    }
                    return std::string{};
                }
                return std::nullopt;
            };
            std::string responses;
            request.onOutput = [&](HANDLE driver, std::string_view frame) {
                verifiedDriver = GetProcessId(driver) != 0;
                responses.append(frame);
                responses.push_back('\n');
                received++;
            };
            const auto reply = RunCliProcess(request, {});
            VERIFY_IS_TRUE(verifiedDriver);
            VERIFY_IS_FALSE(reply.timedOut);
            VERIFY_ARE_EQUAL(uint32_t{ 0 }, reply.exitCode);
            VERIFY_ARE_EQUAL(std::string{ "FIRST\nSECOND\n" }, responses);
        }
        TEST_METHOD(ChatHostRoutesDriverErrorsAndStops)
        {
            const auto root = IntegrationRoot();
            if (root.empty())
            {
                WEX::Logging::Log::Comment(L"SKIP: AGENT_DOCK_CLI_TEST_RUNTIME 未设置");
                return;
            }
            DockCodexChatHost host;
            DockCodexChatMemory memory{ {}, "workspace", {}, [] { return false; }, {} };
            Json::Value command;
            command["id"] = 1;
            command["method"] = "interrupt";
            command["params"] = Json::Value{ Json::objectValue };
            VERIFY_IS_TRUE(host.Send(command));
            Json::Value received;
            const auto stop = CreateThreadpoolTimer([](PTP_CALLBACK_INSTANCE, void* context, PTP_TIMER) noexcept {
                static_cast<DockCodexChatHost*>(context)->Stop();
            }, &host, nullptr);
            VERIFY_IS_NOT_NULL(stop);
            if (!stop) return;
            const auto cleanup = wil::scope_exit([&] {
                SetThreadpoolTimer(stop, nullptr, 0, 0);
                WaitForThreadpoolTimerCallbacks(stop, TRUE);
                CloseThreadpoolTimer(stop);
            });
            ULARGE_INTEGER relative{};
            relative.QuadPart = static_cast<ULONGLONG>(-50'000'000LL);
            FILETIME due{ relative.LowPart, relative.HighPart };
            SetThreadpoolTimer(stop, &due, 0, 0);
            const auto reply = host.Run(root, root, memory, [&](auto message) {
                received = std::move(message);
                host.Stop();
            });
            VERIFY_IS_TRUE(reply.started);
            VERIFY_ARE_EQUAL(1, received["id"].asInt());
            VERIFY_ARE_EQUAL(std::string{ "CodexChatNotOpen" }, received["error"]["code"].asString());
        }
        static Json::Value Read(const CliProcessRequest& request)
        {
            Json::CharReaderBuilder builder;
            std::unique_ptr<Json::CharReader> reader{ builder.newCharReader() };
            Json::Value value;
            std::string errors;
            VERIFY_IS_TRUE(reader->parse(request.input.data(), request.input.data() + request.input.size(), &value, &errors));
            return value;
        }
        static CliProcessReply Reply(Json::Value value)
        {
            CliProcessReply reply;
            reply.started = true;
            Json::StreamWriterBuilder writer;
            reply.standardOutput = Json::writeString(writer, value);
            return reply;
        }
        TEST_METHOD(TimeoutCompletesOnce)
        {
            int count{};
            DockCliRuntime runtime{ L"E:/runtime", [](const auto&, const auto&) { CliProcessReply r; r.timedOut = true; return r; }, Inline(), Inline() };
            runtime.Probe({}, {}, [&](auto reply) { ++count; VERIFY_IS_FALSE(reply.ok); VERIFY_ARE_EQUAL(std::wstring{L"Timeout"},reply.error->code); });
            VERIFY_ARE_EQUAL(1, count);
        }
        TEST_METHOD(LastPageWithErrorsPreservesValidatedEntries)
        {
            for (int mode = 0; mode < 4; ++mode)
            {
                DockCliRuntime runtime{ L"E:/runtime", [mode](const auto& process, const auto&) {
                    auto wire = Read(process);
                    wire.removeMember("client");
                    wire["ok"] = true;
                    auto& page = wire["result"];
                    page["complete"] = mode == 2;
                    page["sourceRevision"] = "revision";
                    auto& entry = page["entries"][0];
                    entry["nativeId"] = "native";
                    entry["title"] = "title";
                    entry["projectPath"] = "E:/project";
                    entry["isSubagent"] = false;
                    page["errors"] = Json::arrayValue;
                    if (mode == 0)
                    {
                        auto& error = page["errors"][0];
                        error["code"] = "InvalidMetadata";
                        error["stage"] = "list-sessions";
                        error["message"] = "metadata invalid";
                        error["retryable"] = false;
                    }
                    if (mode == 2) page["nextCursor"] = "next";
                    return Reply(wire);
                }, Inline(), Inline() };
                CatalogRequest request;
                request.workspaceId = L"w";
                request.agentId = L"a";
                request.projectPath = L"E:/project";
                if (mode == 3) request.sourceRevision = L"old";
                runtime.ListSessions(request, {}, [mode](auto page) {
                    VERIFY_ARE_EQUAL(mode == 0, page.ok);
                    VERIFY_IS_FALSE(page.complete);
                    VERIFY_ARE_EQUAL(mode == 0 ? size_t{1} : size_t{0}, page.entries.size());
                    VERIFY_IS_FALSE(page.errors.empty());
                });
            }
        }
        TEST_METHOD(TruncationNeverParsesPartialSuccess)
        {
            DockCliRuntime runtime{ L"E:/runtime", [](const auto&, const auto&) { CliProcessReply r; r.truncated = true; return r; }, Inline(), Inline() };
            runtime.Probe({}, {}, [](auto reply) { VERIFY_IS_FALSE(reply.ok); VERIFY_ARE_EQUAL(std::wstring{L"OutputLimitExceeded"},reply.error->code); });
        }
        TEST_METHOD(WrongRequestIdentityRejected)
        {
            DockCliRuntime runtime{ L"E:/runtime", [](const auto& request, const auto&) {
                                       auto value = Read(request);
                                       value.removeMember("client");
                                       value["ok"] = true;
                                       value["requestId"] = "wrong";
                                       value["result"] = Json::objectValue;
                                       return Reply(value);
                                   },
                                    Inline(),
                                    Inline() };
            runtime.Probe({}, {}, [](auto reply) { VERIFY_IS_FALSE(reply.ok); VERIFY_ARE_EQUAL(std::wstring{L"InvalidResponse"},reply.error->code); });
        }
        TEST_METHOD(CancelledLateResultCompletesOnce)
        {
            std::vector<std::function<void()>> queue;
            auto schedule = [&](auto task) { queue.push_back(std::move(task)); };
            int count{};
            CancelToken cancel;
            DockCliRuntime runtime{ L"E:/runtime", [](const auto&, const auto&) { return CliProcessReply{}; }, Inline(), schedule };
            runtime.Probe({}, cancel, [&](auto reply) { ++count; VERIFY_ARE_EQUAL(std::wstring{L"Cancelled"},reply.error->code); });
            VERIFY_ARE_EQUAL(0, count);
            cancel.Cancel();
            queue.front()();
            VERIFY_ARE_EQUAL(1, count);
        }
        TEST_METHOD(ResumeWireCarriesExactIdentityAndGeneration)
        {
            PrepareRequest request;
            request.client.kind = AgentKind::Codex;
            request.operation = { L"op", { L"w", L"a", L"s" } };
            request.instance = { L"i", 3 };
            request.mode = PrepareMode::Resume;
            request.nativeId = L"native";
            request.projectPath = L"E:/project";
            request.privateResourceDirectory = L"E:/private/i";
            DockCliRuntime runtime{ L"E:/runtime", [](const auto& process, const auto&) {
                                       auto wire = Read(process);
                                       VERIFY_ARE_EQUAL(std::string{ "native" }, wire["session"]["nativeSessionId"].asString());
                                       VERIFY_ARE_EQUAL(uint64_t{ 3 }, wire["instance"]["generation"].asUInt64());
                                       wire.removeMember("client");
                                       wire.removeMember("privateResourceDirectory");
                                       wire["ok"] = true;
                                       wire["result"]["launchPlanId"] = "plan";
                                       wire["result"]["configuredPath"] = "";
                                       wire["result"]["resolvedExecutable"] = "E:/codex.exe";
                                       wire["result"]["version"] = "1";
                                       return Reply(wire);
                                   },
                                    Inline(),
                                    Inline() };
            runtime.Prepare(request, {}, [](auto reply) { VERIFY_IS_TRUE(reply.ok); VERIFY_ARE_EQUAL(std::wstring{L"plan"},*reply.launchPlanId); });
        }
        TEST_METHOD(DuplicateKeysAndExtraJsonRejected)
        {
            for (const auto text : { "{\"ok\":true,\"ok\":false}", "{} {}", "{\"ok\":true,}" })
            {
                DockCliRuntime runtime{ L"E:/runtime", [text](const auto&, const auto&) { CliProcessReply r; r.started = true; r.standardOutput = text; return r; }, Inline(), Inline() };
                runtime.Probe({}, {}, [](auto reply) { VERIFY_IS_FALSE(reply.ok); VERIFY_ARE_EQUAL(std::wstring{L"InvalidResponse"},reply.error->code); });
            }
        }
        TEST_METHOD(CancelAtAdapterCompletionReleasesOwnedPlanExactlyOnce)
        {
            CancelToken cancel;
            int cleanup{}, callbacks{};
            PrepareRequest request;
            request.operation = { L"op", { L"w", L"a", L"s" } };
            request.instance = { L"i", 3 };
            request.projectPath = L"E:/project";
            request.privateResourceDirectory = L"E:/private/i";
            request.hostIntegration = CliHostIntegration{ 1234, LR"(\\.\pipe\agent-dock-event-fixture)", LR"(\\.\pipe\agent-dock-memory-fixture)" };
            DockCliRuntime runtime{ L"E:/runtime", [&](const auto& process, const auto&) {
                                       auto wire = Read(process);
                                       const auto cleanupRequest = wire["operation"].asString() == "cleanup-plan";
                                       if (cleanupRequest)
                                           VERIFY_IS_FALSE(wire.isMember("hostIntegration"));
                                       else
                                       {
                                           VERIFY_ARE_EQUAL(uint32_t{ 1234 }, wire["hostIntegration"]["hostPid"].asUInt());
                                           VERIFY_ARE_EQUAL(winrt::to_string(request.hostIntegration->eventPipe), wire["hostIntegration"]["eventPipe"].asString());
                                           VERIFY_ARE_EQUAL(winrt::to_string(request.hostIntegration->memoryPipe), wire["hostIntegration"]["memoryPipe"].asString());
                                       }
                                       wire.removeMember("hostIntegration");
                                       if (cleanupRequest)
                                           VERIFY_ARE_EQUAL(std::string{ "E:/private/i" }, wire["privateResourceDirectory"].asString());
                                       wire.removeMember("client");
                                       wire.removeMember("privateResourceDirectory");
                                       wire["ok"] = true;
                                       if (cleanupRequest)
                                       {
                                           ++cleanup;
                                           VERIFY_ARE_EQUAL(std::string{ "i" }, wire["instance"]["id"].asString());
                                           VERIFY_ARE_EQUAL(uint64_t{ 3 }, wire["instance"]["generation"].asUInt64());
                                           VERIFY_ARE_EQUAL(std::string{ "s" }, wire["session"]["appSessionId"].asString());
                                           VERIFY_ARE_EQUAL(std::string{ "w" }, wire["scope"]["workspaceId"].asString());
                                           VERIFY_ARE_EQUAL(std::string{ "owned" }, wire["launchPlanId"].asString());
                                           wire.removeMember("launchPlanId");
                                           wire["result"] = Json::objectValue;
                                       }
                                       else
                                       {
                                           wire["result"]["launchPlanId"] = "owned";
                                           wire["result"]["configuredPath"] = "";
                                           wire["result"]["resolvedExecutable"] = "E:/codex.exe";
                                           wire["result"]["version"] = "1";
                                           cancel.Cancel();
                                       }
                                       return Reply(wire);
                                   },
                                    Inline(),
                                    Inline() };
            runtime.Prepare(request, cancel, [&](auto reply) {
                ++callbacks;
                VERIFY_IS_FALSE(reply.ok);
                VERIFY_IS_FALSE(reply.launchPlanId.has_value());
                VERIFY_ARE_EQUAL(std::wstring{ L"Cancelled" }, reply.error->code);
            });
            VERIFY_ARE_EQUAL(1, callbacks);
            VERIFY_ARE_EQUAL(1, cleanup);
            runtime.DiscardPlan(L"unknown");
            runtime.DiscardPlan(L"owned");
            VERIFY_ARE_EQUAL(1, cleanup);
        }
        TEST_METHOD(HostIntegrationRejectsInvalidAndDoesNotLeakAcrossRequests)
        {
            int calls{};
            bool expectHost{};
            DockCliRuntime runtime{ L"E:/runtime", [&](const auto& process, const auto&) {
                auto wire = Read(process);
                ++calls;
                VERIFY_ARE_EQUAL(expectHost, wire.isMember("hostIntegration"));
                if (expectHost)
                    VERIFY_ARE_EQUAL(uint32_t{ 1234 }, wire["hostIntegration"]["hostPid"].asUInt());
                wire.removeMember("client");
                wire.removeMember("privateResourceDirectory");
                wire.removeMember("hostIntegration");
                wire["ok"] = true;
                wire["result"]["launchPlanId"] = std::to_string(calls);
                wire["result"]["configuredPath"] = "";
                wire["result"]["resolvedExecutable"] = "E:/codex.exe";
                wire["result"]["version"] = "1";
                return Reply(wire);
            }, Inline(), Inline() };
            PrepareRequest request;
            request.operation = { L"op", { L"w", L"a", L"s" } };
            request.instance = { L"i", 3 };
            request.projectPath = L"E:/project";
            request.privateResourceDirectory = L"E:/private/i";
            request.hostIntegration = CliHostIntegration{ 0, LR"(\\.\pipe\agent-dock-event-fixture)", {} };
            runtime.Prepare(request, {}, [](auto reply) { VERIFY_IS_FALSE(reply.ok); });
            request.hostIntegration->hostPid = 1234;
            for (const auto pipe : { L"\\\\remote\\pipe\\agent-dock-event", L"bad", L"\\\\.\\pipe\\agent-dock-event\n" })
            {
                request.hostIntegration->eventPipe = pipe;
                runtime.Prepare(request, {}, [](auto reply) { VERIFY_IS_FALSE(reply.ok); });
            }
            VERIFY_ARE_EQUAL(0, calls);
            request.hostIntegration->eventPipe = LR"(\\.\pipe\agent-dock-event-fixture)";
            expectHost = true;
            runtime.Prepare(request, {}, [](auto reply) { VERIFY_IS_TRUE(reply.ok); });
            expectHost = false;
            request.hostIntegration.reset();
            runtime.Prepare(request, {}, [](auto reply) { VERIFY_IS_TRUE(reply.ok); });
            VERIFY_ARE_EQUAL(2, calls);
        }
        TEST_METHOD(InstallationPlanHasTypedBootstrapScopeAndStrictPayload)
        {
            for (const int mismatch : { 0, 1, 2, 3, 4, 5, 6, 7 })
            {
                CancelToken cancel;
                DockCliRuntime runtime{ L"E:/runtime", [mismatch](const auto& process, const auto&) {
                                           auto wire = Read(process);
                                           VERIFY_ARE_EQUAL(std::string{ "installation-plan" }, wire["operation"].asString());
                                           VERIFY_IS_FALSE(wire.isMember("session"));
                                           VERIFY_IS_FALSE(wire.isMember("instance"));
                                           wire.removeMember("client");
                                           wire["ok"] = true;
                                           wire["result"]["launchPlanId"] = "installation";
                                           auto& strategy = wire["result"]["strategy"];
                                           strategy["title"] = "Install";
                                           strategy["officialSource"] = "https://developers.openai.com/codex/cli/";
                                           strategy["scope"] = "user";
                                           strategy["prerequisites"] = Json::Value{ Json::arrayValue };
                                           strategy["steps"][0]["tool"] = "manual";
                                           strategy["steps"][0]["argv"] = Json::Value{ Json::arrayValue };
                                           strategy["steps"][0]["description"] = "Read official instructions";
                                           if (mismatch == 1)
                                               wire["scope"]["workspaceId"] = "other";
                                           if (mismatch == 2)
                                               wire["result"].removeMember("strategy");
                                           if (mismatch == 3)
                                               strategy["steps"][0]["tool"] = "shell";
                                           if (mismatch == 4)
                                               strategy["scope"] = "system";
                                           if (mismatch == 6)
                                               strategy["officialSource"] = "https://:";
                                           if (mismatch == 7)
                                               strategy["officialSource"] = "https://[invalid";
                                           return Reply(wire);
                                       },
                                        Inline(),
                                        [cancel, mismatch](auto task) { if (mismatch == 5) cancel.Cancel(); task(); } };
                runtime.InstallationPlan({ {}, L"w", L"a", L"E:/project" }, cancel, [mismatch](auto reply) {
                    VERIFY_ARE_EQUAL(mismatch == 0, reply.ok);
                    if (mismatch)
                    {
                        VERIFY_IS_FALSE(reply.strategy.has_value());
                        VERIFY_ARE_EQUAL(std::wstring{ mismatch == 5 ? L"Cancelled" : L"InvalidResponse" }, reply.error->code);
                    }
                    else
                    {
                        VERIFY_ARE_EQUAL(std::wstring{ L"installation" }, *reply.launchPlanId);
                        VERIFY_ARE_EQUAL(std::wstring{ L"manual" }, reply.strategy->steps[0].tool);
                        VERIFY_ARE_EQUAL(std::wstring{ L"user" }, reply.strategy->scope);
                    }
                });
            }
        }
        TEST_METHOD(RealInspectorConsumesPendingGeneratedAndExactResume)
        {
            const auto root = IntegrationRoot();
            VERIFY_IS_FALSE(root.empty());
            for (const int mode : { 0, 1, 2 })
            {
                wchar_t temp[MAX_PATH]{};
                VERIFY_IS_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
                const auto directory = std::wstring{ temp } + L"dock-inspect-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(mode);
                VERIFY_IS_TRUE(CreateDirectoryW(directory.c_str(), nullptr));
                PrepareRequest request;
                request.client.kind = mode == 0 ? AgentKind::Codex : AgentKind::ClaudeCode;
                request.operation = { L"real-op", { L"w", L"a", L"s" }, 77 };
                request.instance = { L"i", 1 };
                request.projectPath = directory;
                request.privateResourceDirectory = directory + L"/private";
                auto capture = DockAgentLaunch::AllocateForScript(request.privateResourceDirectory, std::filesystem::path(directory) / L"cache/cursor.json", request.operation, request.instance);
                request.hostIntegration = capture->ScriptHostIntegration();
                if (mode == 2) { request.mode = PrepareMode::Resume; request.nativeId = L"11111111-2222-4333-8444-555555555555"; }
                DockCliRuntime runtime{ root, [](const auto& process, const auto& cancel) {
                    auto actual = process;
                    const auto wire = Read(process);
                    if (process.script.ends_with(L"driver.mjs") && wire["operation"].asString().starts_with("prepare-"))
                        actual.script = process.workingDirectory + L"/cli-runtime/tests/fixtures/prepare-owned-plan.mjs";
                    return RunCliProcess(actual, cancel);
                }, Inline(), Inline() };
                std::wstring id;
                runtime.Prepare(request, {}, [&](auto reply) { VERIFY_IS_TRUE(reply.ok); id = *reply.launchPlanId; });
                runtime.ConsumePlan(id, request.operation, request.instance, {}, [mode, capture](auto reply) {
                    capture->ApplyScriptPlan(reply);
                    VERIFY_IS_TRUE(capture->clientVersion == L"fixture");
                    VERIFY_IS_TRUE(reply.ok);
                    VERIFY_IS_TRUE(reply.version == L"fixture");
                    VERIFY_ARE_EQUAL(mode == 0, reply.expectedNativeSessionId.empty());
                    VERIFY_ARE_EQUAL(mode == 1, reply.nativeIdentityOrigin == L"generated");
                });
                capture->Stop();
                runtime.DiscardPlan(id);
            }
        }
        TEST_METHOD(ConsumePlanReservesIdentityAndCleanupRetainsFailedOwnership)
        {
            int inspections{}, cleanups{};
            PrepareRequest request;
            request.operation = { L"op", { L"w", L"a", L"s" }, 42 };
            request.instance = { L"i", 3 };
            request.projectPath = L"E:/project";
            request.privateResourceDirectory = L"E:/private/i";
            DockCliRuntime runtime{ L"E:/runtime", [&](const auto& process, const auto&) {
                auto wire = Read(process);
                if (process.script.ends_with(L"plan-inspect.mjs"))
                {
                    ++inspections;
                    Json::Value value;
                    for (const auto key : { "scope", "session", "instance", "launchPlanId" }) value[key] = wire[key];
                    value["version"] = "1";
                value["operationId"] = wire["requestId"];
                    value["mode"] = "new";
                    return Reply(value);
                }
                if (wire["operation"].asString() == "cleanup-plan" && ++cleanups == 1)
                    return CliProcessReply{};
                const auto cleanup = wire["operation"].asString() == "cleanup-plan";
                wire.removeMember("client");
                wire.removeMember("privateResourceDirectory");
                wire.removeMember("launchPlanId");
                wire["ok"] = true;
                wire["result"] = Json::objectValue;
                if (!cleanup)
                {
                    wire["result"]["launchPlanId"] = "owned";
                    wire["result"]["configuredPath"] = "";
                    wire["result"]["resolvedExecutable"] = "E:/codex.exe";
                    wire["result"]["version"] = "1";
                }
                return Reply(wire);
            }, Inline(), Inline() };
            runtime.Prepare(request, {}, [](auto reply) { VERIFY_IS_TRUE(reply.ok); });
            auto wrong = request.operation;
            wrong.originWindowId = 43;
            runtime.ConsumePlan(L"owned", wrong, request.instance, {}, [](auto reply) { VERIFY_IS_FALSE(reply.ok); });
            runtime.ConsumePlan(L"unknown", request.operation, request.instance, {}, [](auto reply) { VERIFY_IS_FALSE(reply.ok); });
            wrong = request.operation;
            wrong.operationId = L"other";
            runtime.ConsumePlan(L"owned", wrong, request.instance, {}, [](auto reply) { VERIFY_IS_FALSE(reply.ok); });
            auto stale = request.instance;
            ++stale.generation;
            runtime.ConsumePlan(L"owned", request.operation, stale, {}, [](auto reply) { VERIFY_IS_FALSE(reply.ok); });
            VERIFY_ARE_EQUAL(0, inspections);
            runtime.ConsumePlan(L"owned", request.operation, request.instance, {}, [](auto reply) {
                VERIFY_IS_TRUE(reply.ok);
                VERIFY_IS_TRUE(reply.expectedNativeSessionId.empty());
                VERIFY_ARE_EQUAL(std::wstring{ L"E:/runtime/cli-runtime/runner.mjs" }, reply.runnerPath);
            });
            runtime.ConsumePlan(L"owned", request.operation, request.instance, {}, [](auto reply) { VERIFY_IS_FALSE(reply.ok); });
            VERIFY_ARE_EQUAL(1, inspections);
            runtime.DiscardPlan(L"owned");
            runtime.DiscardPlan(L"owned");
            runtime.DiscardPlan(L"owned");
            VERIFY_ARE_EQUAL(2, cleanups);
        }
        // 构造可检查计划的协议夹具，不执行真实客户端。
        // Args: process 为生产运行时请求，shape 为 inspect 身份字段变体。
        // Returns: prepare 或 inspect 的受控响应。
        static CliProcessReply InspectFixture(const CliProcessRequest& process, int shape)
        {
            auto wire = Read(process);
            if (process.script.ends_with(L"plan-inspect.mjs"))
            {
                Json::Value value;
                for (const auto key : { "scope", "session", "instance", "launchPlanId" }) value[key] = wire[key];
                value["version"] = "1";
                value["operationId"] = wire["requestId"];
                value["mode"] = wire["operation"].asString() == "prepare-resume" ? "resume" : "new";
                if (shape == 1 || shape == 3 || shape == 4 || shape >= 5) value["expectedNativeSessionId"] = "native";
                if (shape == 2 || shape == 3 || shape == 4 || shape == 6) value["nativeIdentityOrigin"] = "generated";
                if (shape == 4) value["mode"] = "resume";
                if (shape == 7) value["expectedNativeSessionId"] = "wrong";
                return Reply(value);
            }
            wire.removeMember("client");
            wire.removeMember("privateResourceDirectory");
            wire["ok"] = true;
            wire["result"]["launchPlanId"] = "owned";
            wire["result"]["configuredPath"] = "";
            wire["result"]["resolvedExecutable"] = "E:/codex.exe";
            wire["result"]["version"] = "1";
            return Reply(wire);
        }
        static PrepareRequest InspectRequest()
        {
            PrepareRequest request;
            request.operation = { L"op", { L"w", L"a", L"s" }, 42 };
            request.instance = { L"i", 3 };
            request.projectPath = L"E:/project";
            request.privateResourceDirectory = L"E:/private/i";
            return request;
        }
        TEST_METHOD(ConsumePlanStrictOptionalIdentityContract)
        {
            for (const int shape : { 0, 1, 2, 3, 4, 5, 6, 7 })
            {
                auto request = InspectRequest();
                if (shape >= 5) { request.mode = PrepareMode::Resume; request.nativeId = L"native"; }
                DockCliRuntime runtime{ L"E:/runtime", [shape](const auto& process, const auto&) { return InspectFixture(process, shape); }, Inline(), Inline() };
                runtime.Prepare(request, {}, [](auto reply) { VERIFY_IS_TRUE(reply.ok); });
                int callbacks{};
                runtime.ConsumePlan(L"owned", request.operation, request.instance, {}, [&](auto reply) {
                    ++callbacks;
                    VERIFY_ARE_EQUAL(shape == 0 || shape == 3 || shape == 5, reply.ok);
                    if (!reply.ok) VERIFY_ARE_EQUAL(std::wstring{ L"InvalidResponse" }, reply.error->code);
                });
                VERIFY_ARE_EQUAL(1, callbacks);
            }
        }
        TEST_METHOD(ConsumePlanLateCancellationAndDestroyedRuntimeAreSafe)
        {
            for (const bool cancelBeforeResult : { false, true })
            {
                std::vector<std::function<void()>> workers, results;
                auto worker = [&](auto task) { workers.push_back(std::move(task)); };
                auto result = [&](auto task) { results.push_back(std::move(task)); };
                auto drain = [](auto& queue) {
                    auto tasks = std::move(queue);
                    queue.clear();
                    for (auto& task : tasks) task();
                };
                auto runtime = std::make_unique<DockCliRuntime>(L"E:/runtime", [](const auto& process, const auto&) { return InspectFixture(process, 0); }, worker, result);
                const auto request = InspectRequest();
                runtime->Prepare(request, {}, [](auto reply) { VERIFY_IS_TRUE(reply.ok); });
                drain(workers);
                drain(results);
                CancelToken cancel;
                int callbacks{};
                runtime->ConsumePlan(L"owned", request.operation, request.instance, cancel, [&](auto reply) {
                    ++callbacks;
                    VERIFY_ARE_EQUAL(!cancelBeforeResult, reply.ok);
                    if (cancelBeforeResult) VERIFY_ARE_EQUAL(std::wstring{ L"Cancelled" }, reply.error->code);
                });
                // 销毁外层对象后才执行消费 worker，再暂停成功结果交付。
                runtime.reset();
                VERIFY_ARE_EQUAL(0, callbacks);
                drain(workers);
                VERIFY_ARE_EQUAL(size_t{ 1 }, results.size());
                if (cancelBeforeResult) cancel.Cancel();
                VERIFY_ARE_EQUAL(0, callbacks);
                drain(results);
                drain(workers);
                drain(results);
                VERIFY_ARE_EQUAL(1, callbacks);
            }
        }
        TEST_METHOD(ScopeMismatchAndUnknownPropertiesRejected)
        {
            for (const bool changeScope : { false, true })
            {
                DockCliRuntime runtime{ L"E:/runtime", [changeScope](const auto& process, const auto&) {
                                           auto value = Read(process);
                                           value.removeMember("client");
                                           value["ok"] = false;
                                           value["error"]["code"] = "UnsupportedClient";
                                           value["error"]["stage"] = "driver";
                                           value["error"]["message"] = "unsupported";
                                           value["error"]["retryable"] = false;
                                           if (changeScope)
                                               value["scope"]["agentId"] = "other";
                                           else
                                               value["unknown"] = true;
                                           return Reply(value);
                                       },
                                        Inline(),
                                        Inline() };
                runtime.Probe({}, {}, [](auto reply) { VERIFY_IS_FALSE(reply.ok); VERIFY_ARE_EQUAL(std::wstring{L"InvalidResponse"},reply.error->code); });
            }
        }
        TEST_METHOD(RunCliProcessAllowsEmptyScriptWithArguments)
        {
            wchar_t system[MAX_PATH]{};
            const auto length = GetSystemDirectoryW(system, ARRAYSIZE(system));
            VERIFY_IS_TRUE(length > 0 && length < ARRAYSIZE(system));
            const auto powershell = std::filesystem::path{ system } / L"WindowsPowerShell/v1.0/powershell.exe";
            const CliProcessRequest request{
                powershell.wstring(), L"", {}, {}, 15000, std::nullopt,
                { L"-NoProfile", L"-NonInteractive", L"-Command", L"[Console]::Out.Write('update-ok')" }
            };
            const auto reply = RunCliProcess(request, {});
            VERIFY_IS_TRUE(reply.started);
            VERIFY_IS_FALSE(reply.timedOut);
            VERIFY_ARE_EQUAL(uint32_t{ 0 }, reply.exitCode);
            VERIFY_ARE_EQUAL(std::string{ "update-ok" }, reply.standardOutput);
        }
        TEST_METHOD(RunCliProcessRejectsRelativeExecutableOrNonEmptyRelativeScript)
        {
            wchar_t system[MAX_PATH]{};
            const auto length = GetSystemDirectoryW(system, ARRAYSIZE(system));
            VERIFY_IS_TRUE(length > 0 && length < ARRAYSIZE(system));
            const auto powershell = std::filesystem::path{ system } / L"WindowsPowerShell/v1.0/powershell.exe";
            {
                const CliProcessRequest request{ powershell.wstring(), L"-NoProfile", {}, {}, 5000 };
                const auto reply = RunCliProcess(request, {});
                VERIFY_IS_FALSE(reply.started);
                VERIFY_ARE_EQUAL(static_cast<uint32_t>(ERROR_INVALID_PARAMETER), reply.error);
            }
            {
                const CliProcessRequest request{ L"powershell.exe", L"", {}, {}, 5000, std::nullopt, { L"-NoProfile" } };
                const auto reply = RunCliProcess(request, {});
                VERIFY_IS_FALSE(reply.started);
                VERIFY_ARE_EQUAL(static_cast<uint32_t>(ERROR_INVALID_PARAMETER), reply.error);
            }
        }
    };
}


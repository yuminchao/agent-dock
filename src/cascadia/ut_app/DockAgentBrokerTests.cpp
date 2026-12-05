#include "precomp.h"
#include "DockLegacyTestLaunch.h"
#include <tuple>
#include "../TerminalApp/DockAgentBroker.h"
#include "../TerminalApp/DockCodexChatMemory.h"
#include "../TerminalApp/DockAgentLaunch.h"
#include "../TerminalApp/DockClientProbe.h"
#include "../TerminalApp/DockCliRuntime.h"
#include <filesystem>
#include <fstream>
#include <future>
using namespace WEX::TestExecution;
class DockAgentBrokerTests
{
    TEST_CLASS(DockAgentBrokerTests);
    TEST_METHOD(ChatMemoryReadsOnlyItsBoundProject)
    {
        using namespace agent_dock;
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto data = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directories(data);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(data); });
        const auto service = std::filesystem::current_path() / L"src/agent-dock/memory-service/target/release";
        auto host = std::make_shared<DockMemoryHost>();
        VERIFY_IS_TRUE(host->Start(service.wstring(), data.wstring()).ok());
        const auto write = [&](const std::string& project, const char* content) {
            auto binding = host->Bind(project, MemoryActor::User);
            VERIFY_IS_TRUE(binding.result.ok());
            const auto release = wil::scope_exit([&] { host->Release(binding.channel); });
            Json::Value request;
            request["id"] = project;
            request["method"] = "memory.write";
            request["params"]["scope"] = "project";
            request["params"]["name"] = "MEMORY.md";
            request["params"]["expected"] = 0;
            request["params"]["content"] = content;
            VERIFY_IS_TRUE(host->Call(binding.channel, request).response.isMember("result"));
        };
        write("chat-project-a", "CHAT_ISOLATION_A");
        write("chat-project-b", "CHAT_ISOLATION_B");
        DockCodexChatMemory first{ host, "chat-project-a", {}, [] { return true; }, {} };
        DockCodexChatMemory second{ host, "chat-project-b", {}, [] { return true; }, {} };
        Json::Value request;
        request["id"] = 1;
        request["method"] = "readMemory";
        auto readFirst = std::async(std::launch::async, [&] { return first.Reply(nullptr, request); });
        auto readSecond = std::async(std::launch::async, [&] { return second.Reply(nullptr, request); });
        const auto firstReply = readFirst.get();
        const auto secondReply = readSecond.get();
        VERIFY_IS_FALSE(firstReply.isMember("error"));
        VERIFY_IS_FALSE(secondReply.isMember("error"));
        VERIFY_IS_TRUE(firstReply["result"]["opening"]["project_summary"].asString().find("CHAT_ISOLATION_A") != std::string::npos);
        VERIFY_IS_TRUE(firstReply["result"]["opening"]["project_summary"].asString().find("CHAT_ISOLATION_B") == std::string::npos);
        VERIFY_IS_TRUE(secondReply["result"]["opening"]["project_summary"].asString().find("CHAT_ISOLATION_B") != std::string::npos);
        VERIFY_IS_TRUE(secondReply["result"]["opening"]["project_summary"].asString().find("CHAT_ISOLATION_A") == std::string::npos);

        wchar_t runtimeValue[32768]{};
        const auto runtimeLength = GetEnvironmentVariableW(L"AGENT_DOCK_CLI_TEST_RUNTIME", runtimeValue, ARRAYSIZE(runtimeValue));
        if (!runtimeLength || runtimeLength >= ARRAYSIZE(runtimeValue)) return;
        const std::filesystem::path runtime{ runtimeValue };
        const auto fixture = std::filesystem::current_path() / L"src/agent-dock/cli-runtime/tests/fixtures/chat-memory-app-server.mjs";
        const auto readThroughCodex = [&](const char* project) {
            const auto working = data / winrt::to_hstring(project).c_str();
            std::filesystem::create_directories(working);
            DockCodexChatMemory memory{ host, project, runtime / L"agent-dock-mcp.exe", [] { return true; }, {} };
            CliProcessRequest process{ (runtime / L"runtime/node/node.exe").wstring(), fixture.wstring(), working.wstring(), {}, 30000 };
            std::promise<std::string> reply;
            auto queued = reply.get_future();
            process.nextInput = [&]() -> std::optional<std::string> {
                if (!queued.valid()) return std::nullopt;
                if (queued.wait_for(std::chrono::milliseconds{ 0 }) != std::future_status::ready) return std::string{};
                return queued.get();
            };
            Json::Value toolResult;
            process.onOutput = [&](HANDLE driver, std::string_view frame) {
                Json::Reader reader;
                Json::Value message;
                if (!reader.parse(std::string{ frame }, message)) throw std::runtime_error("Invalid Chat fixture frame");
                if (message["event"] == "hostRequest")
                {
                    Json::Value response;
                    response["params"] = memory.Reply(driver, message["payload"]);
                    Json::StreamWriterBuilder writer;
                    writer["indentation"] = "";
                    reply.set_value(Json::writeString(writer, response) + '\n');
                }
                else
                {
                    toolResult = std::move(message);
                }
            };
            const auto result = RunCliProcess(process, {});
            if (!result.started || result.timedOut || result.error || result.exitCode || !toolResult["result"].isObject())
                throw std::runtime_error("Codex memory tool failed: " + toolResult["error"].asString());
            return toolResult.toStyledString();
        };
        auto toolFirst = std::async(std::launch::async, [&] { return readThroughCodex("chat-project-a"); });
        auto toolSecond = std::async(std::launch::async, [&] { return readThroughCodex("chat-project-b"); });
        const auto firstToolResult = toolFirst.get();
        const auto secondToolResult = toolSecond.get();
        VERIFY_IS_TRUE(firstToolResult.find("CHAT_ISOLATION_A") != std::string::npos);
        VERIFY_IS_TRUE(firstToolResult.find("CHAT_ISOLATION_B") == std::string::npos);
        VERIFY_IS_TRUE(secondToolResult.find("CHAT_ISOLATION_B") != std::string::npos);
        VERIFY_IS_TRUE(secondToolResult.find("CHAT_ISOLATION_A") == std::string::npos);
    }
    TEST_METHOD(ChatMemoryDisabledAvoidsOpeningAndRejectsInvalidReceipt)
    {
        using namespace agent_dock;
        std::wstring thread;
        DockCodexChatMemory memory{ {}, "workspace", {}, [] { return false; },
                                    [&](const auto& id, const auto&) { thread = id; } };
        Json::Value request;
        request["id"] = 2;
        request["method"] = "readMemory";
        const auto read = memory.Reply(nullptr, request);
        VERIFY_IS_FALSE(read["result"]["enabled"].asBool());
        VERIFY_IS_FALSE(read.isMember("error"));
        request["method"] = "saveMemory";
        request["params"]["threadId"] = "thread";
        request["params"]["fingerprint"] = "invalid";
        VERIFY_IS_TRUE(memory.Reply(nullptr, request).isMember("error"));
        VERIFY_IS_TRUE(thread.empty());
        request["params"]["fingerprint"] = "disabled";
        VERIFY_IS_FALSE(memory.Reply(nullptr, request).isMember("error"));
        VERIFY_IS_TRUE(thread == L"thread");
    }
    TEST_METHOD(ChatBindingRejectsUnrelatedProcessBeforeOpeningMemory)
    {
        using namespace agent_dock;
        DockAgentBroker broker;
        const auto rejected = broker.StartForChild({}, "workspace", GetCurrentProcess(), GetCurrentProcessId());
        VERIFY_IS_FALSE(rejected.ok());
        VERIFY_IS_TRUE(rejected.error == HistoryHostError::Unauthorized);
        VERIFY_IS_TRUE(broker.PipeName().empty());
    }
    TEST_METHOD(ScriptUnpreparedCancellationReclaimsOnlyEmptyOwnedDirectory)
    {
        using namespace agent_dock;
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directory(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const OperationContext operation{L"op", {L"w", L"a", L"s"}, 42};
        auto launch = DockAgentLaunch::AllocateForScript(root / L"private", root / L"cursor.json", operation, {L"i", 3});
        launch->Stop(); launch->Stop(); launch.reset();
        VERIFY_IS_FALSE(std::filesystem::exists(root / L"private"));
        auto abandoned = DockAgentLaunch::AllocateForScript(root / L"private", root / L"cursor.json", operation, {L"i", 4});
        abandoned.reset();
        VERIFY_IS_FALSE(std::filesystem::exists(root / L"private"));
    }
    TEST_METHOD(ScriptAllocationOwnsEndpointsNotManifestResources)
    {
        using namespace agent_dock;
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directory(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const OperationContext operation{L"op", {L"w", L"a", L"s"}, 42};
        auto launch = DockAgentLaunch::AllocateForScript(root / L"private", root / L"cache/cursor.json", operation, {L"i", 3});
        VERIFY_IS_TRUE(std::filesystem::is_empty(root / L"private"));
        VERIFY_IS_TRUE(launch->commandline.empty());
        const auto host = launch->ScriptHostIntegration();
        VERIFY_ARE_EQUAL(GetCurrentProcessId(), host.hostPid);
        VERIFY_IS_TRUE(host.eventPipe.starts_with(LR"(\\.\pipe\agent-dock-)"));
        VERIFY_IS_TRUE(host.memoryPipe != host.eventPipe);
        DWORD needed{}; GetFileSecurityW((root / L"private").c_str(), DACL_SECURITY_INFORMATION, nullptr, 0, &needed);
        std::vector<BYTE> descriptor(needed);
        VERIFY_IS_TRUE(GetFileSecurityW((root / L"private").c_str(), DACL_SECURITY_INFORMATION, descriptor.data(), needed, &needed));
        SECURITY_DESCRIPTOR_CONTROL control{}; DWORD revision{};
        VERIFY_IS_TRUE(GetSecurityDescriptorControl(descriptor.data(), &control, &revision));
        VERIFY_IS_TRUE((control & SE_DACL_PROTECTED) != 0);
        { std::ofstream sentinel{root / L"private/sentinel"}; sentinel << "keep"; }
        launch->Stop(); launch->Stop(); launch.reset();
        VERIFY_IS_TRUE(std::filesystem::exists(root / L"private/sentinel"));
        bool rejected{};
        try { DockAgentLaunch::AllocateForScript(root / L"private", root / L"cache/cursor.json", operation, {L"i", 3}); }
        catch (...) { rejected = true; }
        VERIFY_IS_TRUE(rejected && std::filesystem::exists(root / L"private/sentinel"));
    }
    TEST_METHOD(ScriptPlanRejectsForeignGenerationAndPreservesExpectedIdentity)
    {
        using namespace agent_dock;
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directory(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        const OperationContext operation{L"op", {L"w", L"a", L"s"}, 42};
        auto launch = DockAgentLaunch::AllocateForScript(root / L"private", root / L"cursor.json", operation, {L"i", 3});
        ConsumedPlan plan; plan.ok = true; plan.operation = operation; plan.instance = {L"i", 4};
        plan.launchPlanId = L"plan"; plan.planPath = (root / L"private/launch-plan.json").wstring();
        plan.version = L"verified-version"; plan.expectedNativeSessionId = L"expected"; plan.nativeIdentityOrigin = L"generated";
        bool rejected{}; try { launch->ApplyScriptPlan(plan); } catch (...) { rejected = true; }
        VERIFY_IS_TRUE(rejected);
        plan.instance.generation = 3; launch->ApplyScriptPlan(plan);
        VERIFY_IS_TRUE(launch->nativeSessionId == L"expected" && launch->clientVersion == L"verified-version");
        VERIFY_IS_TRUE(launch->_cursorFile == root / L"cursor.json");
        Client client; client.id = L"a"; client.kind = AgentKind::ClaudeCode;
        launch->ConfigureCapture(client, {L"w", L"workspace", root.wstring()}, L"s", L"pane");
        VERIFY_IS_TRUE(launch->_capture != nullptr);
        launch->Stop();
    }
    // 验证生产进程适配器与真实 Codex 只读探测、计划准备和所有权清理的契约。
    // Args: 显式 SMOKE_SHIM/RUNTIME 环境变量。Returns: 跨层断言。Raises: 文件或测试错误。
    TEST_METHOD(LocalCodexScriptRuntimeContract)
    {
        using namespace agent_dock;
        wchar_t shim[32768]{}, application[32768]{};
        if (!GetEnvironmentVariableW(L"AGENT_DOCK_CODEX_SMOKE_SHIM", shim, ARRAYSIZE(shim)) ||
            !GetEnvironmentVariableW(L"AGENT_DOCK_CODEX_SMOKE_RUNTIME", application, ARRAYSIZE(application)))
        { WEX::Logging::Log::Result(WEX::Logging::TestResults::Skipped, L"需要显式启用本机 Codex 脚本契约验证"); return; }
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directories(root / L"project");
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        { std::ofstream sentinel{root / L"project/sentinel"}; sentinel << "preserved"; }
        const auto inlineScheduler = [](std::function<void()> work) { work(); };
        DockCliRuntime runtime{application, inlineScheduler, inlineScheduler};
        ProbeReply probe; bool probed{};
        runtime.Probe({AgentKind::Codex, shim}, {}, [&](ProbeReply value) { probe = std::move(value); probed = true; });
        VERIFY_IS_TRUE(probed && probe.ok);
        VERIFY_IS_TRUE(probe.version == L"0.157.1");
        VERIFY_IS_TRUE(probe.configuredPath == shim);
        VERIFY_IS_TRUE(std::filesystem::path{probe.resolvedExecutable}.extension() == L".exe");
        VERIFY_IS_TRUE(probe.capabilities.newSession && probe.capabilities.resumeExact && probe.capabilities.listSessions);
        PrepareRequest request;
        request.client = {AgentKind::Codex, shim};
        request.operation = {L"contract-operation", {L"contract-workspace", L"contract-agent", L"contract-session"}};
        request.instance = {L"contract-instance", 1};
        request.projectPath = (root / L"project").wstring();
        request.privateResourceDirectory = (root / L"owned").wstring();
        request.mode = PrepareMode::New;
        request.hostIntegration = CliHostIntegration{GetCurrentProcessId(), LR"(\\.\pipe\agent-dock-event-fixture)", {}};
        PrepareReply reply; bool prepared{};
        runtime.Prepare(request, {}, [&](PrepareReply value) { reply = std::move(value); prepared = true; });
        if (reply.error) WEX::Logging::Log::Comment((reply.error->code + L": " + reply.error->message).c_str());
        VERIFY_IS_TRUE(prepared && reply.ok && reply.launchPlanId.has_value());
        VERIFY_IS_TRUE(reply.operationId == request.operation.operationId);
        VERIFY_IS_TRUE(reply.session.appSessionId == request.operation.target.appSessionId);
        VERIFY_IS_TRUE(reply.instance.id == request.instance.id && reply.instance.generation == 1);
        Json::Value plan, manifest;
        { std::ifstream input{root / L"owned/launch-plan.json"}; VERIFY_IS_TRUE(input.good()); input >> plan; }
        { std::ifstream input{root / L"owned/owned-resources.json"}; VERIFY_IS_TRUE(input.good()); input >> manifest; }
        VERIFY_IS_TRUE(plan["launchPlanId"] == winrt::to_string(*reply.launchPlanId));
        VERIFY_IS_TRUE(plan["mode"] == "new");
        VERIFY_IS_TRUE(plan["scope"]["workspaceId"] == "contract-workspace");
        VERIFY_IS_TRUE(manifest["owner"]["client"]["configuredPath"] == winrt::to_string(shim));
        VERIFY_IS_TRUE(plan["resolvedExecutable"] == winrt::to_string(probe.resolvedExecutable));
        VERIFY_ARE_EQUAL(Json::ArrayIndex{1}, plan["allowedEnvironmentChanges"].size());
        VERIFY_IS_TRUE(plan["allowedEnvironmentChanges"]["AGENT_DOCK_EVENT_PIPE"] == winrt::to_string(request.hostIntegration->eventPipe));
        runtime.DiscardPlan(*reply.launchPlanId);
        VERIFY_IS_FALSE(std::filesystem::exists(root / L"owned"));
        VERIFY_IS_TRUE(std::filesystem::exists(root / L"project/sentinel"));
    }
    // 显式启用的本机启动准备验证，不连接模型、不运行交互会话、不修改用户配置。
    // Args: AGENT_DOCK_CODEX_SMOKE_SHIM/RUNTIME: 本机 npm 入口与完整运行目录。
    // Returns: 验证原始批处理失败及原生目标启动准备成功。Raises: 测试或文件错误。
    TEST_METHOD(LocalCodexNpmLaunchPreparation)
    {
        using namespace agent_dock;
        wchar_t shim[32768]{}, application[32768]{};
        if (!GetEnvironmentVariableW(L"AGENT_DOCK_CODEX_SMOKE_SHIM", shim, ARRAYSIZE(shim)) ||
            !GetEnvironmentVariableW(L"AGENT_DOCK_CODEX_SMOKE_RUNTIME", application, ARRAYSIZE(application)))
        { WEX::Logging::Log::Result(WEX::Logging::TestResults::Skipped, L"需要显式启用本机 Codex 启动准备验证"); return; }
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        std::filesystem::create_directories(root);
        const auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(root); });
        Workspace workspace{L"project", L"项目", root.wstring()};
        Client client{L"codex", workspace.id, shim, {}, AgentKind::Codex};
        bool batchRejected = false;
        try { auto original = DockLegacyTestLaunch::Prepare(client, workspace, application, root / L"batch"); }
        catch (const std::invalid_argument& error) { batchRejected = std::string{error.what()} == "Batch arguments require native executable"; }
        VERIFY_IS_TRUE(batchRejected);
        const auto probe = DockClientProbe{}.Probe({AgentKind::Codex, shim, {}}, {});
        VERIFY_IS_TRUE(probe.available);
        VERIFY_IS_TRUE(std::filesystem::path{probe.executable}.extension() == L".exe");
        client.executable = probe.executable;
        const auto launch = DockLegacyTestLaunch::Prepare(client, workspace, application, root / L"native");
        VERIFY_IS_TRUE(launch != nullptr);
        VERIFY_IS_TRUE(launch->launch.executable == probe.executable);
        VERIFY_IS_FALSE(launch->commandline.empty());
        VERIFY_IS_TRUE(std::filesystem::exists(root / L"native/launch.ps1"));
    }
    // 使用真实 HistoryHost 注入一次提交前 Busy，验证来源 cursor 与 UI 名称。
    // Args: transient: 是否制造第一次提交 Busy。Returns: 断言结果。Raises: 测试断言或文件系统错误。
    static void CaptureDeliveryFixture(bool transient,bool deleteMidBatch=false,bool releaseBusy=false,bool stopAfterCapture=false)
    {
        auto source=std::filesystem::current_path();
        while(!std::filesystem::exists(source/L"src/agent-dock/history-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        const auto root=std::filesystem::temp_directory_path()/(L"capture-retry-"+std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(root/L"history");auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        auto host=std::make_shared<agent_dock::DockHistoryHost>();
        VERIFY_IS_TRUE(host->Start((source/L"src/agent-dock/history-service/target/release/history-service.exe").wstring(),(root/L"history").wstring()).ok());
        uint64_t sequence{};bool first=true,deleted=false;unsigned releaseAttempts{};std::string originalTicket;std::function<void()> stopNow;
        const auto exchange=[&](const std::string& method,Json::Value params){
            if(transient&&(method=="ingest"||method=="ingest_captured")&&first){first=false;return agent_dock::HistoryHostResult{agent_dock::HistoryHostError::Busy,{},L"fixture busy"};}
            if(method=="release_capture"&&releaseBusy&&++releaseAttempts==1)return agent_dock::HistoryHostResult{agent_dock::HistoryHostError::Busy,{},L"fixture release busy"};
            Json::Value request;request["request_id"]=std::to_string(++sequence);request["method"]=method;request["params"]=std::move(params);auto result=host->Request(request);
            if(method=="capture_session"&&result.response["result"]["ticket"].isString()){originalTicket=result.response["result"]["ticket"].asString();if(stopAfterCapture&&stopNow)stopNow();}
            if(deleteMidBatch&&!deleted&&method=="ingest_captured"&&result.response["result"]["outcome"]=="Saved")
            {Json::Value remove;remove["request_id"]=std::to_string(++sequence);remove["method"]="delete_session";remove["params"]["session_id"]="s";deleted=host->Request(remove).response["result"]["deleted"]==true;}
            return result;
        };
        Json::Value rows;{std::ifstream input{source/L"src/agent-dock/adapters/claude-code/fixtures/transcript-messages.json"};input>>rows;}
        const auto native=rows[0]["sessionId"].asString();const auto path=root/(std::wstring{winrt::to_hstring(native).c_str()}+L".jsonl");
        {std::ofstream output{path};}
        Json::Value registration;registration["workspace_id"]="w";registration["workspace_name"]="Human workspace";registration["client_id"]="c";registration["agent_kind"]="claude-code";
        registration["session_id"]="s";registration["session_name"]="Human session";registration["native_session_id"]=native;
        VERIFY_IS_TRUE(exchange("register",registration).response["result"]["registered"]==true);
        agent_dock::EventBindings binding{"w","c","s","p",native,"unused","unused",1,1};
        agent_dock::DockStructuredCapture capture{binding,agent_dock::AgentKind::ClaudeCode,root.wstring(),{},{},1,[]{return Json::Value{};},{},root/L"cursor.json",exchange};
        stopNow=[&]{capture.Stop();};
        Json::Value frame;frame["protocol"]="agent-dock-claude-hook-v2";frame["event_id"]="00000000-0000-4000-8000-000000000001";
        frame["event"]["hook_event_name"]="SessionStart";frame["event"]["session_id"]=native;frame["event"]["cwd"]=winrt::to_string(root.wstring());frame["event"]["transcript_path"]=winrt::to_string(path.wstring());
        capture.Receive(frame,1);
        auto row=rows[0];row["cwd"]=winrt::to_string(root.wstring());Json::StreamWriterBuilder writer;writer["indentation"]="";
        {std::ofstream output{path,std::ios::app};output<<Json::writeString(writer,row)<<'\n';}
        if(deleteMidBatch){auto second=rows[1];second["cwd"]=winrt::to_string(root.wstring());std::ofstream output{path,std::ios::app};output<<Json::writeString(writer,second)<<'\n';}
        frame["event"]["hook_event_name"]="Stop";const auto firstReceipt=capture.Receive(frame,1);
        VERIFY_ARE_EQUAL(Json::ArrayIndex{stopAfterCapture?0u:deleteMidBatch?2u:1u},firstReceipt["receipts"].size());
        if(transient){const auto retry=capture.Receive(frame,1);VERIFY_ARE_EQUAL(Json::ArrayIndex{1},retry["receipts"].size());VERIFY_IS_TRUE(retry["receipts"][0]["history"]["result"]["outcome"]=="Saved");}
        if(deleteMidBatch){VERIFY_IS_TRUE(deleted);VERIFY_IS_TRUE(firstReceipt["receipts"][1]["history"]["error"]["code"]=="Stale");Json::Value query;query["session_id"]="s";VERIFY_ARE_EQUAL(Json::ArrayIndex{0},exchange("messages",query).response["result"]["messages"].size());}
        if(releaseBusy){if(stopAfterCapture)VERIFY_IS_TRUE(capture.FlushPending());else capture.Receive(frame,1);VERIFY_ARE_EQUAL(2u,releaseAttempts);Json::Value query;query["ticket"]=originalTicket;VERIFY_IS_TRUE(exchange("release_capture",query).response["error"]["code"]=="Stale");}
        const auto listed=exchange("list_sessions",Json::Value{Json::objectValue});
        VERIFY_IS_TRUE(listed.response["result"]["sessions"][0]["workspace_name"]=="Human workspace");
        VERIFY_IS_TRUE(listed.response["result"]["sessions"][0]["session_name"]=="Human session");
        host->Stop();
    }
    TEST_METHOD(SourcePreservesHumanHistoryNames) { CaptureDeliveryFixture(false); }
    TEST_METHOD(SourceRetriesTransientWithoutSkippingCursor) { CaptureDeliveryFixture(true); }
    TEST_METHOD(SourceBatchKeepsOriginalDeleteGeneration) { CaptureDeliveryFixture(false,true); }
    TEST_METHOD(SourceRetriesCaptureReleaseWithoutLeakingSlot) { CaptureDeliveryFixture(false,false,true); }
    TEST_METHOD(SourceStopAfterCaptureRetainsBusyReleaseToken) { CaptureDeliveryFixture(false,false,true,true); }
    // 析构后台在真实服务仍运行且 Busy 超过旧期限后，仍须归还原票。
    // Args: 无。Returns: 析构延迟、原票、实际释放及无新读取断言。Raises: 测试或文件系统错误。
    TEST_METHOD(TranscriptDestructorRetainsHistoryTicketPastBusyDeadline)
    {
        using namespace agent_dock;
        auto source=std::filesystem::current_path();while(!std::filesystem::exists(source/L"src/agent-dock/history-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        const auto directory=std::filesystem::temp_directory_path()/(L"transcript-destructor-"+std::to_wstring(GetTickCount64()));std::filesystem::create_directories(directory/L"history");auto cleanup=wil::scope_exit([&]{std::error_code error;std::filesystem::remove_all(directory,error);});
        auto host=std::make_shared<DockHistoryHost>();VERIFY_IS_TRUE(host->Start((source/L"src/agent-dock/history-service/target/release/history-service.exe").wstring(),(directory/L"history").wstring()).ok());
        struct State {std::atomic<uint64_t> sequence{};std::atomic<unsigned> captures{},ingests{},releases{};std::string token;ULONGLONG busyUntil{};wil::unique_handle released{CreateEventW(nullptr,TRUE,FALSE,nullptr)};};
        auto state=std::make_shared<State>();state->busyUntil=GetTickCount64()+16000;
        auto exchange=[host,state](const std::string& method,Json::Value params){
            if(method=="release_capture"){
                ++state->releases;VERIFY_IS_TRUE(params["ticket"]==state->token);
                if(GetTickCount64()<state->busyUntil)return HistoryHostResult{HistoryHostError::Busy,{},L"fixture busy"};
            }
            Json::Value request;request["request_id"]=std::to_string(++state->sequence);request["method"]=method;request["params"]=std::move(params);auto result=host->Request(request);
            if(method=="capture_session"){++state->captures;state->token=result.response["result"]["ticket"].asString();}
            if(method=="ingest_captured")++state->ingests;
            if(method=="release_capture"&&result.ok()&&result.response["result"]["released"]==true)SetEvent(state->released.get());
            return result;
        };
        Json::Value rows;{std::ifstream file{source/L"src/agent-dock/adapters/claude-code/fixtures/transcript-messages.json"};file>>rows;}const auto native=rows[0]["sessionId"].asString();const auto path=directory/(std::wstring{winrt::to_hstring(native).c_str()}+L".jsonl");{std::ofstream file{path};}
        auto sinks=std::make_unique<DockTranscriptSinks>(EventBindings{"w","c","s","p",native},AgentKind::ClaudeCode,directory.wstring(),directory/L"cursor.json",exchange,std::function<void(const std::string&)>{},std::function<void(const CapturedEvent&)>{});sinks->_ownedCleanupForTest=exchange;sinks->Attach(path);
        rows[0]["cwd"]=winrt::to_string(directory.wstring());Json::StreamWriterBuilder writer;writer["indentation"]="";{std::ofstream file{path,std::ios::app};file<<Json::writeString(writer,rows[0])<<'\n';}sinks->Pump(path,1);
        VERIFY_ARE_EQUAL(1u,state->captures.load());VERIFY_ARE_EQUAL(1u,state->ingests.load());VERIFY_IS_FALSE(state->token.empty());
        const auto before=GetTickCount64();sinks.reset();VERIFY_IS_TRUE(GetTickCount64()-before<500);
        {std::ofstream file{path,std::ios::app};file<<Json::writeString(writer,rows[1])<<'\n';}
        VERIFY_ARE_EQUAL(DWORD{WAIT_OBJECT_0},WaitForSingleObject(state->released.get(),22000));VERIFY_IS_TRUE(state->releases.load()>1);VERIFY_ARE_EQUAL(1u,state->captures.load());VERIFY_ARE_EQUAL(1u,state->ingests.load());
        Json::Value request;request["request_id"]=std::to_string(++state->sequence);request["method"]="release_capture";request["params"]["ticket"]=state->token;VERIFY_IS_TRUE(host->Request(request).response["error"]["code"]=="Stale");host->Stop();
    }
    // 首次采集直接从启动描述取得友好名，不依赖预先手工 register。
    // Args: 无。Returns: 真实 History 首次登记名称断言。Raises: 测试或文件系统错误。
    TEST_METHOD(SourceLaunchDescriptorRegistersFriendlyNames)
    {
        using namespace agent_dock;
        auto source=std::filesystem::current_path();while(!std::filesystem::exists(source/L"src/agent-dock/history-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        const auto directory=std::filesystem::temp_directory_path()/(L"source-labels-"+std::to_wstring(GetTickCount64()));std::filesystem::create_directories(directory/L"history");auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(directory);});
        auto history=std::make_shared<DockHistoryHost>();VERIFY_IS_TRUE(history->Start((source/L"src/agent-dock/history-service/target/release/history-service.exe").wstring(),(directory/L"history").wstring()).ok());auto seq=std::make_shared<std::atomic<uint64_t>>(0);
        auto exchange=[history,seq](const std::string& method,Json::Value params){Json::Value request;request["request_id"]=std::to_string(++*seq);request["method"]=method;request["params"]=std::move(params);return history->Request(request);};
        Workspace workspace{L"w",L"Friendly project",directory.wstring()};Client client{L"c",workspace.id,(directory/L"claude.exe").wstring(),L"fixture",AgentKind::ClaudeCode};auto runtime=DockLegacyTestLaunch::Prepare(client,workspace,directory,directory/L"launch");runtime->ConfigureCapture(client,workspace,L"s",L"p",{},{},{},exchange,L"Friendly session");
        const auto native=winrt::to_string(runtime->nativeSessionId);const auto path=directory/(runtime->nativeSessionId+L".jsonl");{std::ofstream file{path};}
        Json::Value frame;frame["protocol"]="agent-dock-claude-hook-v2";frame["event_id"]="opening";frame["event"]["hook_event_name"]="SessionStart";frame["event"]["session_id"]=native;frame["event"]["cwd"]=winrt::to_string(workspace.path);frame["event"]["transcript_path"]=winrt::to_string(path.wstring());runtime->_capture->Receive(frame,GetCurrentProcessId());
        Json::Value rows;{std::ifstream file{source/L"src/agent-dock/adapters/claude-code/fixtures/transcript-messages.json"};file>>rows;}rows[0]["sessionId"]=native;rows[0]["cwd"]=winrt::to_string(workspace.path);Json::StreamWriterBuilder writer;writer["indentation"]="";{std::ofstream file{path,std::ios::app};file<<Json::writeString(writer,rows[0])<<'\n';}
        frame["event"]["hook_event_name"]="Stop";runtime->_capture->Receive(frame,GetCurrentProcessId());
        const auto sessions=exchange("list_sessions",Json::Value{Json::objectValue}).response["result"]["sessions"];VERIFY_ARE_EQUAL(Json::ArrayIndex{1},sessions.size());VERIFY_IS_TRUE(sessions[0]["workspace_name"]=="Friendly project");VERIFY_IS_TRUE(sessions[0]["session_name"]=="Friendly session");
        Json::Value renamed;renamed["workspace_id"]="w";renamed["workspace_name"]="Saved project rename";renamed["client_id"]="c";renamed["agent_kind"]="claude-code";renamed["session_id"]="s";renamed["session_name"]="Saved session rename";renamed["native_session_id"]=native;VERIFY_IS_TRUE(exchange("register",renamed).ok());
        rows[0]["uuid"]="00000000-0000-4000-8000-000000000002";{std::ofstream file{path,std::ios::app};file<<Json::writeString(writer,rows[0])<<'\n';}runtime->_capture->Receive(frame,GetCurrentProcessId());
        const auto renamedRows=exchange("list_sessions",Json::Value{Json::objectValue}).response["result"]["sessions"];VERIFY_IS_TRUE(renamedRows[0]["workspace_name"]=="Saved project rename");VERIFY_IS_TRUE(renamedRows[0]["session_name"]=="Saved session rename");
        runtime->Stop();history->Stop();
    }
    // 根在 capture RPC 期间正常退出时，不再读取正文，释放 Busy 保留原票重试。
    // Args: 无。Returns: 持有根句柄的读取围栏与原 token 断言。Raises: 测试或文件系统错误。
    TEST_METHOD(SourceRootExitDuringCaptureDoesNotReadBody)
    {
        using namespace agent_dock;
        auto source=std::filesystem::current_path();while(!std::filesystem::exists(source/L"src/agent-dock/history-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        const auto directory=std::filesystem::temp_directory_path()/(L"source-root-fence-"+std::to_wstring(GetTickCount64()));std::filesystem::create_directory(directory);auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(directory);});
        const auto quit=directory/L"quit.txt",script=directory/L"root.ps1";DockLegacyTestLaunch::Write(script,"param([string]$EndpointFile,[string]$OutputFile)\r\nwhile(!(Test-Path -LiteralPath $EndpointFile)){Start-Sleep -Milliseconds 25}\r\nexit 0\r\n");
        auto root=Launch(script,quit,directory/L"unused",false);VERIFY_IS_TRUE(static_cast<bool>(root));
        unsigned writes{},releases{};auto history=[&](const std::string& method,Json::Value params){Json::Value result;
            if(method=="capture_session"){DockLegacyTestLaunch::Write(quit,"quit");VERIFY_ARE_EQUAL(DWORD{WAIT_OBJECT_0},WaitForSingleObject(root.get(),5000));result["result"]["ticket"]="original";}
            if(method=="ingest_captured"){++writes;result["result"]["outcome"]="Saved";result["result"]["source_ref"]["message_row_id"]=Json::Int64{1};}
            if(method=="release_capture"){VERIFY_IS_TRUE(params["ticket"]=="original");if(++releases==1)return HistoryHostResult{HistoryHostError::Busy,{},L"busy"};result["result"]["released"]=true;}
            return HistoryHostResult{HistoryHostError::None,result,{}};};
        Json::Value rows;{std::ifstream file{source/L"src/agent-dock/adapters/claude-code/fixtures/transcript-messages.json"};file>>rows;}const auto native=rows[0]["sessionId"].asString();const auto path=directory/(std::wstring{winrt::to_hstring(native).c_str()}+L".jsonl");{std::ofstream file{path};}
        DockStructuredCapture capture{{"w","c","s","p",native},AgentKind::ClaudeCode,directory.wstring(),{},{},1,[]{return Json::Value{};},{},directory/L"cursor.json",history};capture.UseRootProcess(root.get());
        Json::Value frame;frame["protocol"]="agent-dock-claude-hook-v2";frame["event_id"]="opening";frame["event"]["hook_event_name"]="SessionStart";frame["event"]["session_id"]=native;frame["event"]["cwd"]=winrt::to_string(directory.wstring());frame["event"]["transcript_path"]=winrt::to_string(path.wstring());capture.Receive(frame,GetCurrentProcessId());
        rows[0]["cwd"]=winrt::to_string(directory.wstring());Json::StreamWriterBuilder writer;writer["indentation"]="";{std::ofstream file{path,std::ios::app};file<<Json::writeString(writer,rows[0])<<'\n';}
        frame["event"]["hook_event_name"]="Stop";capture.Receive(frame,GetCurrentProcessId());VERIFY_ARE_EQUAL(0u,writes);VERIFY_ARE_EQUAL(1u,releases);VERIFY_IS_TRUE(capture.FlushPending());VERIFY_ARE_EQUAL(2u,releases);
        Json::Value checkpoint;{std::ifstream file{directory/L"cursor.json"};file>>checkpoint;}VERIFY_IS_TRUE(checkpoint["offset"].asUInt64()==0);
    }
    // 启动独立 PowerShell fixture；脚本只访问随机临时目录，不读取用户配置。
    // Args: script/endpoint/output: fixture 路径；child: 是否再创建后代。 Returns: 根进程句柄。 Raises: 无。
    static wil::unique_handle Launch(const std::filesystem::path& script, const std::filesystem::path& endpoint, const std::filesystem::path& output, bool child)
    {
        auto command = L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" + script.wstring() + L"\" -EndpointFile \"" + endpoint.wstring() + L"\" -OutputFile \"" + output.wstring() + L"\"" + (child ? L" -LaunchChild" : L"");
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info)) return {};
        CloseHandle(info.hThread);
        return wil::unique_handle{info.hProcess};
    }
    // 阻塞真实候选端点到提交之间的后台步骤，验证 Page 所用 Stop 不等待且迟到端点已撤销。
    // Args: 无。 Returns: 断言结果。 Raises: 测试断言或文件系统错误。
    TEST_METHOD(ControllerStopDuringLateBinding)
    {
        auto source = std::filesystem::current_path();
        while (!std::filesystem::exists(source / L"src/agent-dock/memory-service/Cargo.toml") && source != source.parent_path()) source = source.parent_path();
        const auto directory = std::filesystem::temp_directory_path() / (L"controller-cancel-" + std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(directory / L"memory");
        auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(directory); });
        auto host = std::make_shared<agent_dock::DockMemoryHost>();
        VERIFY_IS_TRUE(host->Start((source / L"src/agent-dock/memory-service/target/release").wstring(), (directory / L"memory").wstring()).ok());
        const auto endpoint = directory / L"root.pipe", output = directory / L"root.json";
        auto root = Launch(source / L"src/cascadia/ut_app/DockAgentBrokerClient.ps1", endpoint, output, false);
        VERIFY_IS_TRUE(static_cast<bool>(root));
        auto runtime = std::make_shared<agent_dock::DockAgentLaunch>();
        runtime->_pipe = agent_dock::DockAgentBroker::NewPipeName();
        wil::unique_handle entered{CreateEventW(nullptr, TRUE, FALSE, nullptr)}, resume{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        runtime->_afterStartForTest = [&] { SetEvent(entered.get()); WaitForSingleObject(resume.get(), 15000); };
        std::thread background([&] { runtime->StartBroker(host, "controller-project", root.get()); });
        auto join = wil::scope_exit([&] { SetEvent(resume.get()); background.join(); });
        VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(entered.get(), 15000));
        const auto stoppedAt = GetTickCount64(); runtime->Stop();
        VERIFY_IS_TRUE(GetTickCount64() - stoppedAt < 500);
        // 后台仍被挡住；真实根此时发请求也不能收到已关闭会话的成功响应。
        { std::ofstream stream{endpoint}; stream << winrt::to_string(runtime->_pipe); }
        VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(root.get(), 15000));
        std::ifstream stream{output}; const std::string response{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}}; stream.close();
        VERIFY_IS_TRUE(response == "DENIED");
        SetEvent(resume.get()); background.join(); join.release();
        VERIFY_IS_FALSE(runtime->ready);
        VERIFY_IS_FALSE(static_cast<bool>(runtime->_broker));
        host->Stop();
    }
    // 将真实临时 Store、根后代 source 接收器和正式 Claude CLI 的本地模型请求串联验证。
    // Args: 无。 Returns: 双摘要/索引注入及关闭断言。 Raises: 测试断言或文件系统错误。
    TEST_METHOD(RealClaudeOpeningUsesTemporaryStore)
    {
        auto source = std::filesystem::current_path();
        while (!std::filesystem::exists(source / L"src/agent-dock/memory-service/Cargo.toml") && source != source.parent_path()) source = source.parent_path();
        wchar_t roaming[32768]{};
        const auto roamingLength = GetEnvironmentVariableW(L"APPDATA",roaming,ARRAYSIZE(roaming));
        const auto installedCli = std::filesystem::path{roaming} / L"npm/node_modules/@anthropic-ai/claude-code/bin/claude.exe";
        if (!roamingLength || roamingLength >= ARRAYSIZE(roaming) || !std::filesystem::is_regular_file(installedCli))
        {
            WEX::Logging::Log::Result(WEX::Logging::TestResults::Skipped,L"未安装正式 Claude CLI，真实 source 验证需单独运行");
            return;
        }
        const auto directory = std::filesystem::temp_directory_path() / (L"real-claude-source-" + std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(directory / L"app/adapters");
        std::filesystem::create_directory(directory / L"memory");
        WEX::Logging::Log::Comment((L"Claude isolated raw logs: "+directory.wstring()).c_str());
        std::filesystem::copy(source / L"src/agent-dock/adapters/claude-code", directory / L"app/adapters/claude-code", std::filesystem::copy_options::recursive);
        std::filesystem::copy(source / L"src/agent-dock/adapters/common", directory / L"app/adapters/common", std::filesystem::copy_options::recursive);
        const auto cli=directory/L"app/claude.exe";std::filesystem::copy_file(installedCli,cli);
        auto host = std::make_shared<agent_dock::DockMemoryHost>();
        VERIFY_IS_TRUE(host->Start((source / L"src/agent-dock/memory-service/target/release").wstring(), (directory / L"memory").wstring()).ok());
        std::filesystem::create_directory(directory/L"history");
        auto history=std::make_shared<agent_dock::DockHistoryHost>();
        VERIFY_IS_TRUE(history->Start((source/L"src/agent-dock/history-service/target/release/history-service.exe").wstring(),(directory/L"history").wstring()).ok());
        auto historySequence=std::make_shared<std::atomic<uint64_t>>(0);
        const auto exchange=[history,historySequence](const std::string& method,Json::Value params){
            Json::Value request;request["request_id"]="fixture-"+std::to_string(++*historySequence);request["method"]=method;request["params"]=std::move(params);
            return history->Request(request);
        };
        auto user = host->Bind("native-opening-project", agent_dock::MemoryActor::User).channel;
        for (const auto& [scope, name, content] : std::vector<std::tuple<std::string,std::string,std::string>>{
            {"personal","MEMORY.md","NATIVE_PERSONAL_SUMMARY"}, {"project","MEMORY.md","NATIVE_PROJECT_SUMMARY"},
            {"project","notes/topic.md","---\ndescription: NATIVE_TOPIC_INDEX\n---\nNATIVE_TOPIC_BODY_PRIVATE"}})
        {
            Json::Value request; request["id"] = name; request["method"] = "memory.write";
            request["params"]["scope"] = scope; request["params"]["name"] = name;
            request["params"]["expected"] = 0; request["params"]["content"] = content;
            VERIFY_IS_TRUE(host->Call(user, request).response.isMember("result"));
        }
        wchar_t node[32768]{};
        VERIFY_IS_TRUE(SearchPathW(nullptr,L"node.exe",nullptr,ARRAYSIZE(node),node,nullptr) > 0);
        const auto portFile = directory / L"port.txt", seenFile = directory / L"seen.json";
        const auto mockScript = directory / L"mock.ps1";
        agent_dock::DockLegacyTestLaunch::Write(mockScript, winrt::to_string(L"param([string]$EndpointFile,[string]$OutputFile)\r\n& " + agent_dock::DockLegacyTestLaunch::Ps(node) + L" " +
            agent_dock::DockLegacyTestLaunch::Ps((source / L"src/cascadia/ut_app/DockClaudeMockProvider.cjs").wstring()) + L" " + agent_dock::DockLegacyTestLaunch::Ps(portFile.wstring()) + L" " + agent_dock::DockLegacyTestLaunch::Ps(seenFile.wstring())));
        auto provider = Launch(mockScript, portFile, seenFile, false);
        VERIFY_IS_TRUE(static_cast<bool>(provider));
        for (unsigned retry=0; retry<200 && !std::filesystem::exists(portFile); ++retry) Sleep(25);
        std::ifstream portStream{portFile}; std::string port; portStream >> port;
        VERIFY_IS_FALSE(port.empty());
        for (const bool enabled : {true, false})
        {
            Json::Value toggle; toggle["id"]="toggle"; toggle["method"]="memory.set_enabled"; toggle["params"]["enabled"]=enabled;
            VERIFY_IS_TRUE(host->Call(user,toggle).response.isMember("result"));
            agent_dock::Workspace workspace{L"native-opening-project",L"fixture",directory.wstring()};
            agent_dock::Client client{L"c",workspace.id,cli.wstring(),L"",agent_dock::AgentKind::ClaudeCode};
            auto runtime = agent_dock::DockLegacyTestLaunch::Prepare(client,workspace,directory/L"app",directory/(enabled?L"on":L"off"));
            runtime->ConfigureCapture(client,workspace,enabled?L"on-session":L"off-session",L"pane",{},{},[](const std::string& status){WEX::Logging::Log::Comment(winrt::to_hstring(status).c_str());},exchange);
            const auto privatePlugin = std::filesystem::path{runtime->launch.args[3]};
            const auto endpoint=directory/(enabled?L"on.pipe":L"off.pipe"), output=directory/(enabled?L"on.txt":L"off.txt");
            const auto script=directory/(enabled?L"on.ps1":L"off.ps1");
            const auto ps=agent_dock::DockLegacyTestLaunch::Ps;
            std::wstring body=L"param([string]$EndpointFile,[string]$OutputFile)\r\n$ErrorActionPreference='Stop'\r\ntrap { [IO.File]::WriteAllText($OutputFile+'.root-error',($_ | Out-String)); exit 1 }\r\n";
            body+=L"while (!(Test-Path -LiteralPath $EndpointFile)) { Start-Sleep -Milliseconds 25 }\r\n";
            body+=L"Get-ChildItem Env: | Where-Object { $_.Name -match '(?i)API.?KEY|TOKEN|SECRET|AUTH' } | ForEach-Object { Remove-Item -LiteralPath ('Env:'+$_.Name) }\r\n";
            body+=L"$env:AGENT_DOCK_EVENT_PIPE=[IO.File]::ReadAllText($EndpointFile)\r\n";
            body+=L"$env:USERPROFILE="+ps((directory/(enabled?L"home-on":L"home-off")).wstring())+L"\r\n$env:CLAUDE_CONFIG_DIR=$env:USERPROFILE+'\\config'\r\n";
            body+=std::wstring{L"$env:ANTHROPIC_API_KEY='fixture-local-only'\r\n$env:ANTHROPIC_BASE_URL='http://127.0.0.1:"}+winrt::to_hstring(port).c_str()+L"'\r\n";
            body+=L"$env:APPDATA=$env:USERPROFILE+'\\AppData\\Roaming'\r\n$env:LOCALAPPDATA=$env:USERPROFILE+'\\AppData\\Local'\r\n$env:CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC='1'\r\n$env:DISABLE_AUTOUPDATER='1'\r\n$env:DISABLE_UPDATES='1'\r\nRemove-Item Env:FORCE_AUTOUPDATE_PLUGINS -ErrorAction SilentlyContinue\r\n";
            body+=L"function Get-FixtureHash([string]$path) { $stream=[IO.File]::OpenRead($path); $hash=[Security.Cryptography.SHA256]::Create(); try { [BitConverter]::ToString($hash.ComputeHash($stream)) } finally { $stream.Dispose(); $hash.Dispose() } }\r\n";
            body+=L"$fixtureSourceHash=Get-FixtureHash "+ps(installedCli.wstring())+L"\r\nif($fixtureSourceHash -ne (Get-FixtureHash "+ps(cli.wstring())+L")){throw 'Pinned CLI copy mismatch'}\r\n";
            body+=L"Remove-Item Env:ANTHROPIC_AUTH_TOKEN,Env:CLAUDE_CODE_OAUTH_TOKEN,Env:CLAUDE_CODE_USE_BEDROCK,Env:CLAUDE_CODE_USE_VERTEX -ErrorAction SilentlyContinue\r\n";
            std::wstring arguments;
            for(const auto& arg : std::vector<std::wstring>{L"-p",L"Synthetic opening probe",L"--plugin-dir",privatePlugin.wstring(),L"--session-id",runtime->nativeSessionId,
                L"--setting-sources",L"",L"--strict-mcp-config",L"--mcp-config",L"{\"mcpServers\":{}}",L"--tools",L""})
                arguments+=L" "+agent_dock::DockAgentLaunch::Quote(arg);
            body+=L"$p=New-Object System.Diagnostics.ProcessStartInfo\r\n$p.UseShellExecute=$false\r\n$p.RedirectStandardOutput=$true\r\n$p.RedirectStandardError=$true\r\n$p.CreateNoWindow=$true\r\n";
            body+=L"$p.FileName="+ps(cli.wstring())+L"\r\n$p.Arguments="+ps(arguments)+L"\r\n$p.WorkingDirectory="+ps(directory.wstring())+L"\r\n";
            body+=L"$child=[Diagnostics.Process]::Start($p)\r\n[IO.File]::WriteAllText($OutputFile,$child.StandardOutput.ReadToEnd())\r\n[IO.File]::WriteAllText($OutputFile+'.err',$child.StandardError.ReadToEnd())\r\n$child.WaitForExit()\r\nif($fixtureSourceHash -ne (Get-FixtureHash "+ps(installedCli.wstring())+L")){throw 'Installed CLI source changed'}\r\nexit $child.ExitCode\r\n";
            agent_dock::DockLegacyTestLaunch::Write(script,winrt::to_string(body));
            auto root=Launch(script,endpoint,output,false); VERIFY_IS_TRUE(static_cast<bool>(root));
            runtime->StartBroker(host,"native-opening-project",root.get());
            {std::ofstream file{endpoint};file<<winrt::to_string(runtime->_capturePipe);}
            VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0),WaitForSingleObject(root.get(),15000));
            DWORD code{}; VERIFY_IS_TRUE(GetExitCodeProcess(root.get(),&code)); if(code){for(const auto* suffix:{L".err",L".root-error"}){std::ifstream file{output.wstring()+suffix};std::string message{std::istreambuf_iterator<char>{file},{}};WEX::Logging::Log::Comment(winrt::to_hstring(message.substr(0,3000)).c_str());}} VERIFY_ARE_EQUAL(DWORD{0},code);
            Json::Value seen; {std::ifstream file{seenFile};file>>seen;}
            VERIFY_IS_TRUE(seen["personal"]==enabled); VERIFY_IS_TRUE(seen["project"]==enabled); VERIFY_IS_TRUE(seen["index"]==enabled);
            VERIFY_IS_TRUE(seen["topicBody"]==false);
            Json::Value query;query["session_id"]=enabled?"on-session":"off-session";
            const auto recorded=exchange("messages",query);
            VERIFY_IS_TRUE(recorded.ok());
            const auto& messages=recorded.response["result"]["messages"];
            VERIFY_ARE_EQUAL(Json::ArrayIndex{2},messages.size());
            VERIFY_IS_TRUE(messages[0]["role"]=="user");VERIFY_IS_TRUE(messages[1]["role"]=="assistant");
            VERIFY_IS_TRUE(messages[0]["native_session_id"]==winrt::to_string(runtime->nativeSessionId));
            VERIFY_IS_TRUE(messages[0]["message_id"].asString().size()==36);
            VERIFY_IS_TRUE(messages[1]["text"]=="LOCAL_REPLY");
            runtime->Stop();
        }
        host->Stop();history->Stop();
        VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0),WaitForSingleObject(provider.get(),22000));
    }
    // 真实 ConPTY 仅通过原生逐项审查批准隔离 hook，双服务保存当前用户/助手边界。
    // Args: 无。Returns: 原生 CLI、loopback 与服务收据断言。Raises: 测试或文件系统错误。
    TEST_METHOD(RealCodexConptyUsesNativeTrustAndCapturedServices)
    {
        using namespace agent_dock;
        auto source=std::filesystem::current_path();while(!std::filesystem::exists(source/L"src/agent-dock/memory-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        wchar_t roaming[32768]{},node[32768]{};VERIFY_IS_TRUE(GetEnvironmentVariableW(L"APPDATA",roaming,ARRAYSIZE(roaming))>0);VERIFY_IS_TRUE(SearchPathW(nullptr,L"node.exe",nullptr,ARRAYSIZE(node),node,nullptr)>0);
        wchar_t fixtureCli[32768]{};
        const auto fixtureLength = GetEnvironmentVariableW(L"AGENT_DOCK_CODEX_FIXTURE_EXE", fixtureCli, ARRAYSIZE(fixtureCli));
        const auto installedCli = fixtureLength && fixtureLength < ARRAYSIZE(fixtureCli) ?
            std::filesystem::path{ fixtureCli } :
            std::filesystem::path{ roaming } / L"npm/node_modules/@openai/codex/node_modules/@openai/codex-win32-x64/vendor/x86_64-pc-windows-msvc/bin/codex.exe";
        VERIFY_IS_TRUE(std::filesystem::is_regular_file(installedCli));
        const auto directory=std::filesystem::temp_directory_path()/(L"codex-native-conpty-"+std::to_wstring(GetTickCount64()));
        for(const auto* part:{L"app/adapters",L"memory",L"history",L"workspace"})std::filesystem::create_directories(directory/part);
        const auto cli=directory/L"app/codex.exe";std::filesystem::copy_file(installedCli,cli);
        std::filesystem::copy(source/L"src/agent-dock/adapters/codex",directory/L"app/adapters/codex",std::filesystem::copy_options::recursive);
        std::filesystem::copy(source/L"src/agent-dock/adapters/common",directory/L"app/adapters/common",std::filesystem::copy_options::recursive);
        const auto tracedHook=directory/L"app/adapters/codex/hook-mcp.mjs";std::string hookCode;{std::ifstream file{tracedHook};hookCode.assign(std::istreambuf_iterator<char>{file},{});}
        std::filesystem::copy(source/L"src/agent-dock/cli-runtime", directory/L"app/cli-runtime", std::filesystem::copy_options::recursive);
        const std::string forwardNeedle="async function forward(event,requestId){";const auto forwardAt=hookCode.find(forwardNeedle);VERIFY_IS_TRUE(forwardAt!=std::string::npos);
        hookCode.insert(forwardAt+forwardNeedle.size(),"await import('node:fs/promises').then(fs=>fs.appendFile(new URL('./fixture-native-hooks.jsonl',import.meta.url),JSON.stringify(event)+'\\n')); ");DockLegacyTestLaunch::Write(tracedHook,hookCode);

        std::filesystem::copy_file(source/L"src/agent-dock/mcp-bridge/target/release/agent-dock-mcp.exe",directory/L"app/agent-dock-mcp.exe");
        auto memory=std::make_shared<DockMemoryHost>();auto history=std::make_shared<DockHistoryHost>();
        VERIFY_IS_TRUE(memory->Start((source/L"src/agent-dock/memory-service/target/release").wstring(),(directory/L"memory").wstring()).ok());
        VERIFY_IS_TRUE(history->Start((source/L"src/agent-dock/history-service/target/release/history-service.exe").wstring(),(directory/L"history").wstring()).ok());
        auto sequence=std::make_shared<std::atomic<uint64_t>>(0);
        auto exchange=[history,sequence](const std::string& method,Json::Value params){Json::Value q;q["request_id"]=std::to_string(++*sequence);q["method"]=method;q["params"]=std::move(params);return history->Request(q);};
        auto user=memory->Bind("conpty-workspace",MemoryActor::User).channel;
        for(const auto& [scope,name,text]:std::vector<std::tuple<std::string,std::string,std::string>>{{"personal","MEMORY.md","NATIVE_PERSONAL_SUMMARY"},{"project","MEMORY.md","NATIVE_PROJECT_SUMMARY"},{"project","notes/topic.md","---\ndescription: NATIVE_TOPIC_INDEX\n---\nNATIVE_TOPIC_BODY_PRIVATE"}}){
            Json::Value q;q["id"]=name;q["method"]="memory.write";q["params"]["scope"]=scope;q["params"]["name"]=name;q["params"]["expected"]=0;q["params"]["content"]=text;VERIFY_IS_TRUE(memory->Call(user,q).response.isMember("result"));
        }
        Workspace workspace{L"conpty-workspace",L"fixture",(directory/L"workspace").wstring()};Client client{L"c",workspace.id,cli.wstring(),L"fixture",AgentKind::Codex};
        auto run=[&](const std::wstring& phase,bool enabled,bool provision,const std::wstring& session,const std::wstring& pane,const std::optional<ResumeRequest>& resume,unsigned expectedTotal){
        Json::Value toggle;toggle["id"]="toggle";toggle["method"]="memory.set_enabled";toggle["params"]["enabled"]=enabled;
        auto toggled=memory->Call(user,toggle);const auto toggleUntil=GetTickCount64()+2000;unsigned busyRetries{};
        while((toggled.error==HistoryHostError::Busy||toggled.response["error"]["code"]=="Busy")&&GetTickCount64()<toggleUntil)
        {++busyRetries;Sleep(10);toggled=memory->Call(user,toggle);}
        if(busyRetries)WEX::Logging::Log::Comment((L"Memory toggle waited for original cleanup: "+std::to_wstring(busyRetries)).c_str());
        if(!toggled.response.isMember("result"))WEX::Logging::Log::Comment(winrt::to_hstring(Json::writeString(Json::StreamWriterBuilder{},toggled.response)).c_str());
        VERIFY_IS_TRUE(toggled.response.isMember("result"));
        auto runtime=DockLegacyTestLaunch::Prepare(client,workspace,directory/L"app",directory/(phase+L"-launch"),directory/(session+L"-cursor.json"),resume);
        const auto endpoint=directory/(phase+L"-endpoint.txt"),output=directory/(phase+L"-result.json"),nativeReady=directory/(phase+L"-native.txt"),capturedReady=directory/(phase+L"-captured.txt");
        runtime->ConfigureCapture(client,workspace,session,pane,
            [capturedReady](const CapturedEvent& event){if(event.historyEvent["role"]=="assistant")DockLegacyTestLaunch::Write(capturedReady,event.historyEvent["message_id"].asString());},
            [nativeReady](const std::string& id){DockLegacyTestLaunch::Write(nativeReady,id);},[statusPath=directory/(phase+L"-status.txt")](const std::string& status){DockLegacyTestLaunch::Write(statusPath,status);},exchange);
        Json::Value config;config["executable"]=winrt::to_string(cli.wstring());config["installedSource"]=winrt::to_string(installedCli.wstring());config["cwd"]=winrt::to_string(workspace.path);config["home"]=winrt::to_string((directory/L"home").wstring());config["endpointFile"]=winrt::to_string(endpoint.wstring());config["nativeReadyFile"]=winrt::to_string(nativeReady.wstring());config["capturedReadyFile"]=winrt::to_string(capturedReady.wstring());config["resultFile"]=winrt::to_string(output.wstring());config["provisionTrust"]=provision;config["prompt"]="SYNTHETIC_CONPTY_"+winrt::to_string(phase);config["args"]=Json::Value{Json::arrayValue};for(const auto& arg:runtime->launch.args)config["args"].append(winrt::to_string(arg));
        Json::StreamWriterBuilder writer;writer["indentation"]="";const auto configPath=directory/(phase+L"-worker.json");DockLegacyTestLaunch::Write(configPath,Json::writeString(writer,config));
        const auto script=directory/(phase+L"-worker.ps1");const auto ps=DockLegacyTestLaunch::Ps;
        DockLegacyTestLaunch::Write(script,winrt::to_string(L"param([string]$EndpointFile,[string]$OutputFile)\r\nGet-ChildItem Env: | Where-Object { $_.Name -match '(?i)API.?KEY|TOKEN|SECRET|AUTH' } | ForEach-Object { Remove-Item -LiteralPath ('Env:'+$_.Name) }\r\n& "+ps(node)+L" "+ps((source/L"src/cascadia/ut_app/DockCodexConptyWorker.mjs").wstring())+L" "+ps(configPath.wstring())+L"\r\nexit $LASTEXITCODE\r\n"));
        auto root=Launch(script,endpoint,output,false);VERIFY_IS_TRUE(static_cast<bool>(root));runtime->StartBroker(memory,"conpty-workspace",root.get());{std::ofstream file{endpoint};file<<winrt::to_string(runtime->_capturePipe);}
        const auto until=GetTickCount64()+120000;
        while(WaitForSingleObject(root.get(),20)==WAIT_TIMEOUT&&GetTickCount64()<until)runtime->_capture->Poll();
        VERIFY_ARE_EQUAL(DWORD{WAIT_OBJECT_0},WaitForSingleObject(root.get(),0));DWORD code{};GetExitCodeProcess(root.get(),&code);VERIFY_ARE_EQUAL(DWORD{0},code);
        VERIFY_IS_TRUE(runtime->_capture->FlushPending());
        Json::Value result;{std::ifstream file{output};file>>result;}VERIFY_IS_TRUE(result["nativeConpty"]==true);VERIFY_IS_TRUE(result["trustViaNativeUi"]==provision);VERIFY_IS_TRUE(result["sourceSha256"]==result["copiedSha256"]);VERIFY_IS_TRUE(result["sourceUnchangedAfterRun"]==true);
        Json::Value mainRequests{Json::arrayValue};for(const auto& request:result["requests"]){if(request["mainTurn"]==true)mainRequests.append(request);VERIFY_IS_TRUE(request["topicBody"]==false);}VERIFY_ARE_EQUAL(Json::ArrayIndex{1},mainRequests.size());
        const auto& seen=mainRequests[0];VERIFY_IS_TRUE(seen["personal"]==enabled);VERIFY_IS_TRUE(seen["project"]==enabled);VERIFY_IS_TRUE(seen["index"]==enabled);VERIFY_IS_TRUE(seen["topicBody"]==false);
        Json::Value query;query["session_id"]=winrt::to_string(session);const auto messages=exchange("messages",query).response["result"]["messages"];VERIFY_ARE_EQUAL(static_cast<Json::ArrayIndex>(expectedTotal),messages.size());
        std::string native;{std::ifstream file{nativeReady};file>>native;}VERIFY_IS_FALSE(native.empty());
        if(resume)VERIFY_ARE_EQUAL(winrt::to_string(resume->nativeId),native);
        unsigned currentPane{};bool currentUser{},currentAssistant{};
        for(const auto& message:messages){VERIFY_IS_TRUE(message["native_session_id"]==native);VERIFY_IS_FALSE(message["message_id"].asString().empty());
            if(message["pane_id"]==winrt::to_string(pane)){++currentPane;currentUser|=message["role"]=="user"&&message["text"]==config["prompt"];currentAssistant|=message["role"]=="assistant"&&message["text"]=="CONPTY_LOCAL_REPLY";}
        }
        VERIFY_ARE_EQUAL(2u,currentPane);VERIFY_IS_TRUE(currentUser);VERIFY_IS_TRUE(currentAssistant);
        runtime->Stop();return std::wstring{winrt::to_hstring(native).c_str()};
        };
        const auto initial=run(L"on",true,true,L"conpty-session",L"on-pane",{},2);
        const auto off=run(L"off",false,false,L"off-session",L"off-pane",{},2);VERIFY_IS_TRUE(initial!=off);
        const auto resumed=run(L"resume",true,false,L"conpty-session",L"resumed-pane",ResumeRequest{initial},4);VERIFY_ARE_EQUAL(initial,resumed);
        history->Stop();memory->Stop();WEX::Logging::Log::Comment((L"Codex ConPTY raw logs: "+directory.wstring()).c_str());
    }
    TEST_METHOD(CaptureEndpointWithoutMemoryService)
    {
        auto source = std::filesystem::current_path();
        while (!std::filesystem::exists(source / L"src/cascadia/ut_app/DockAgentBrokerClient.ps1") && source != source.parent_path()) source = source.parent_path();
        const auto directory = std::filesystem::temp_directory_path() / (L"capture-endpoint-" + std::to_wstring(GetTickCount64()));
        std::filesystem::create_directory(directory);
        auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(directory); });
        for (const bool child : {false, true})
        {
            const auto endpoint = directory / (child ? L"child.pipe" : L"root.pipe");
            const auto output = directory / (child ? L"child.json" : L"root.json");
            auto root = Launch(source / L"src/cascadia/ut_app/DockAgentBrokerClient.ps1", endpoint, output, child);
            VERIFY_IS_TRUE(static_cast<bool>(root));
            agent_dock::DockAgentBroker broker;
            std::atomic<DWORD> peer{};
            VERIFY_IS_TRUE(broker.Start({}, "fixed-project", root.get(), {}, {}, [&](const Json::Value&, DWORD pid) {
                peer = pid; Json::Value response; response["captured"] = true; return response;
            }).ok());
            { std::ofstream stream{endpoint}; stream << winrt::to_string(broker.PipeName()); }
            VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(root.get(), 20000));
            std::ifstream stream{output}; Json::Value response; stream >> response;
            VERIFY_IS_TRUE(response["captured"] == true);
            VERIFY_IS_TRUE(peer.load() != 0);
            if (!child) VERIFY_ARE_EQUAL(GetProcessId(root.get()), peer.load());
            broker.Stop();
        }
    }
    TEST_METHOD(RealRootAndChildAuthorization)
    {
        auto source = std::filesystem::current_path();
        while (!std::filesystem::exists(source / L"src/agent-dock/memory-service/Cargo.toml") && source != source.parent_path()) source = source.parent_path();
        const auto service = source / L"src/agent-dock/memory-service/target/release";
        VERIFY_IS_TRUE(std::filesystem::exists(service / L"memory-service.exe"));
        wchar_t temp[MAX_PATH]{}; GetTempPathW(MAX_PATH, temp);
        const auto directory = std::filesystem::path(temp) / (L"broker-native-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(directory / L"memory");
        auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(directory); });
        auto host = std::make_shared<agent_dock::DockMemoryHost>();
        VERIFY_IS_TRUE(host->Start(service.wstring(), (directory / L"memory").wstring()).ok());
        auto user = host->Bind("broker-project", agent_dock::MemoryActor::User).channel;
        VERIFY_IS_TRUE(static_cast<bool>(user));
        const auto fixture = source / L"src/cascadia/ut_app/DockAgentBrokerClient.ps1";
        for (bool child : {false, true})
        {
            Json::Value toggle;
            toggle["id"] = "toggle";
            toggle["method"] = "memory.set_enabled";
            toggle["params"]["enabled"] = !child;
            VERIFY_IS_TRUE(host->Call(user, toggle).response.isMember("result"));
            const auto endpoint = directory / (child ? L"child.pipe" : L"root.pipe");
            const auto output = directory / (child ? L"child.json" : L"root.json");
            auto root = Launch(fixture, endpoint, output, child);
            VERIFY_IS_TRUE(static_cast<bool>(root));
            agent_dock::DockAgentBroker broker;
            VERIFY_IS_TRUE(broker.Start(host, "broker-project", root.get()).ok());
            {
                std::ofstream stream{endpoint};
                const auto name = broker.PipeName();
                stream << winrt::to_string(name);
            }
            VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(root.get(), 20000));
            std::ifstream stream{output};
            const std::string response{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
            Json::Value parsed; Json::Reader reader;
            VERIFY_IS_TRUE(reader.parse(response, parsed));
            if (child) VERIFY_IS_TRUE(parsed["error"]["code"] == "Disabled");
            else VERIFY_IS_TRUE(parsed.isMember("result"));
            // 根已退出，后续连接必须在有界期限内失败；不会结束其他普通终端。
            Sleep(100);
            wil::unique_handle pipe{CreateFileW(broker.PipeName().c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
            VERIFY_IS_TRUE(pipe.get() == INVALID_HANDLE_VALUE);
            broker.Stop();
        }
        // 精确暂停在响应序列化之后、实际发起写入之前，证明 Stop 后不会发旧成功帧。
        {
            Json::Value toggle;
            toggle["id"] = "enabled";
            toggle["method"] = "memory.set_enabled";
            toggle["params"]["enabled"] = true;
            VERIFY_IS_TRUE(host->Call(user, toggle).response.isMember("result"));
            const auto endpoint = directory / L"barrier.pipe";
            const auto output = directory / L"barrier.json";
            auto root = Launch(fixture, endpoint, output, false);
            VERIFY_IS_TRUE(static_cast<bool>(root));
            auto entered = std::make_shared<wil::unique_handle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            auto resume = std::make_shared<wil::unique_handle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            agent_dock::DockAgentBroker broker;
            broker._beforeWriteForTest = [entered, resume] {
                SetEvent(entered->get());
                WaitForSingleObject(resume->get(), 15000);
            };
            VERIFY_IS_TRUE(broker.Start(host, "broker-project", root.get()).ok());
            { std::ofstream stream{endpoint}; const auto name = broker.PipeName(); stream << winrt::to_string(name); }
            VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(entered->get(), 15000));
            const auto before = GetTickCount64();
            broker.Stop();
            VERIFY_IS_TRUE(GetTickCount64() - before < 500);
            SetEvent(resume->get());
            VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(root.get(), 15000));
            std::ifstream stream{output};
            const std::string result{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
            VERIFY_IS_TRUE(result == "DENIED");
        }
        // 测试进程为可信根；另一个独立根的子进程不能冒充已绑定根。
        const auto endpoint = directory / L"sibling.pipe";
        const auto output = directory / L"sibling.json";
        auto unrelatedRoot = Launch(fixture, directory / L"never.pipe", directory / L"never.json", false);
        VERIFY_IS_TRUE(static_cast<bool>(unrelatedRoot));
        agent_dock::DockAgentBroker broker;
        VERIFY_IS_TRUE(broker.Start(host, "broker-project", unrelatedRoot.get()).ok());
        {
            std::ofstream stream{endpoint}; const auto name = broker.PipeName(); stream << winrt::to_string(name);
        }
        auto sibling = Launch(fixture, endpoint, output, false);
        VERIFY_IS_TRUE(static_cast<bool>(sibling));
        VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(sibling.get(), 15000));
        std::ifstream rejected{output};
        const std::string denied{std::istreambuf_iterator<char>{rejected}, std::istreambuf_iterator<char>{}};
        VERIFY_IS_TRUE(denied == "DENIED");
        const auto stoppedAt = GetTickCount64();
        broker.Stop();
        VERIFY_IS_TRUE(GetTickCount64() - stoppedAt < 500);
        VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_TIMEOUT), WaitForSingleObject(unrelatedRoot.get(), 0));
        // fixture 自行按 15 秒 deadline 退出，无需终止普通终端。
        VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(unrelatedRoot.get(), 18000));
        host->Stop();
    }
};

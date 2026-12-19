#include "precomp.h"
#include "../TerminalApp/DockMemoryHost.h"
#include "../TerminalApp/DockStructuredCapture.h"
#include "../TerminalApp/DockMemoryModelRecovery.h"
#include <filesystem>
using namespace WEX::TestExecution;
class DockMemoryHostTests
{
    TEST_CLASS(DockMemoryHostTests);
    // Memory Busy 与未知回执不能阻挡 History；原 batch 只读确认不重新捕获。
    // Args: 无。Returns: 真实服务断言。Raises: 测试或文件系统错误。
    TEST_METHOD(SnapshotMemoryBusyAndUnknownDoNotBlockHistory)
    {
        using namespace agent_dock;
        auto source=std::filesystem::current_path();while(!std::filesystem::exists(source/L"src/agent-dock/memory-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        const auto root=std::filesystem::temp_directory_path()/(L"snapshot-unknown-"+std::to_wstring(GetTickCount64()));std::filesystem::create_directory(root);auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        auto host=std::make_shared<DockMemoryHost>();VERIFY_IS_TRUE(host->Start((source/L"src/agent-dock/memory-service/target/release").wstring(),root.wstring()).ok());
        auto organizer=host->Bind("w",MemoryActor::Organizer).channel;VERIFY_IS_TRUE(static_cast<bool>(organizer));
        unsigned submissions{},queries{},writes{},grants{},historyReleases{};
        host->_capturedFaultForTest=[&](const Json::Value&)->std::optional<HistoryHostResult>{++submissions;return HistoryHostResult{submissions==1?HistoryHostError::Busy:HistoryHostError::Timeout,{},L"injected"};};
        host->_receiptReadForTest=[&]{++queries;};
        auto history=[&](const std::string& method,Json::Value){Json::Value r;if(method=="capture_session"){++grants;r["result"]["ticket"]="original";}if(method=="ingest_captured"){++writes;r["result"]["outcome"]="Saved";r["result"]["source_ref"]["message_row_id"]=Json::Int64{1};}if(method=="release_capture"){++historyReleases;r["result"]["released"]=true;}return HistoryHostResult{HistoryHostError::None,r,{}};};
        DockSnapshotAdmission admission{{"w","c","s","p","native"},AgentKind::Dsh,host,organizer,history};
        CapturedEvent e;e.sourceProtocol="test";e.sourceEventId="event";auto& row=e.historyEvent;
        row["workspace_id"]="w";row["client_id"]="c";row["session_id"]="s";row["pane_id"]="p";row["native_session_id"]="native";row["message_id"]="message";row["revision"]=1;row["role"]="user";row["text"]="quoted fixture";row["occurred_at_ms"]=Json::Int64{std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()};row["quoted_or_pasted"]=true;
        auto ticket=admission.BeginFrame();
        VERIFY_IS_TRUE(admission.Submit(ticket,{e})["capture_outcome"]=="Retry");VERIFY_ARE_EQUAL(1u,writes);VERIFY_ARE_EQUAL(1u,historyReleases);
        VERIFY_IS_TRUE(admission.Submit(ticket,{e})["capture_outcome"]=="Accepted");VERIFY_ARE_EQUAL(1u,writes);
        VERIFY_IS_TRUE(admission.Submit(ticket,{e})["capture_outcome"]=="Accepted");VERIFY_ARE_EQUAL(2u,submissions);VERIFY_ARE_EQUAL(0u,queries);VERIFY_ARE_EQUAL(1u,grants);VERIFY_ARE_EQUAL(1u,writes);VERIFY_IS_FALSE(admission.HasUnknown());
        ticket.reset();admission.FlushReleases();
        e.sourceEventId="qualified-event";row["message_id"]="qualified-message";row["quoted_or_pasted"]=false;
        auto qualified=admission.BeginFrame();
        VERIFY_IS_TRUE(admission.Submit(qualified,{e})["capture_outcome"]=="Retry");
        const auto attempts=submissions;
        VERIFY_IS_TRUE(admission.Submit(qualified,{e})["capture_outcome"]=="Retry");
        VERIFY_ARE_EQUAL(attempts,submissions);VERIFY_ARE_EQUAL(1u,queries);VERIFY_ARE_EQUAL(2u,grants);VERIFY_ARE_EQUAL(2u,writes);VERIFY_IS_TRUE(admission.HasUnknown());
        e.sourceEventId="capture-busy";row["message_id"]="capture-busy-message";row["quoted_or_pasted"]=true;
        std::shared_ptr<SourceFrameTicket> captureBusy;
        {std::unique_lock lock{host->_requests};captureBusy=admission.BeginFrame();}
        VERIFY_IS_TRUE(admission.Submit(captureBusy,{e})["capture_outcome"]=="Accepted");
        VERIFY_ARE_EQUAL(attempts,submissions);VERIFY_ARE_EQUAL(1u,queries);VERIFY_ARE_EQUAL(3u,grants);VERIFY_ARE_EQUAL(3u,writes);
        e.sourceEventId="capture-busy-qualified";row["message_id"]="capture-busy-qualified-message";row["quoted_or_pasted"]=false;
        std::shared_ptr<SourceFrameTicket> neverSubmitted;
        {std::unique_lock lock{host->_requests};neverSubmitted=admission.BeginFrame();}
        const auto gap=admission.Submit(neverSubmitted,{e});VERIFY_IS_TRUE(gap["capture_outcome"]=="Accepted");VERIFY_IS_TRUE(gap["memory_admission"]=="NotDelivered");
        VERIFY_ARE_EQUAL(attempts,submissions);VERIFY_ARE_EQUAL(1u,queries);VERIFY_ARE_EQUAL(4u,grants);VERIFY_ARE_EQUAL(4u,writes);
        host->Stop();
    }
    // 无票且本地确定排除的帧无需服务恢复，关闭后不保留 self 或正文。
    // Args: 无。Returns: 本地 Busy、真实服务停机与对象寿命断言。Raises: 测试或文件系统错误。
    TEST_METHOD(CaptureLocalBusyQuotedServiceUnavailableClosesPromptly)
    {
        using namespace agent_dock;
        auto source=std::filesystem::current_path();while(!std::filesystem::exists(source/L"src/agent-dock/memory-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        const auto root=std::filesystem::temp_directory_path()/(L"capture-local-busy-"+std::to_wstring(GetTickCount64()));std::filesystem::create_directory(root);auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        auto host=std::make_shared<DockMemoryHost>();VERIFY_IS_TRUE(host->Start((source/L"src/agent-dock/memory-service/target/release").wstring(),root.wstring()).ok());
        auto channel=host->Bind("w",MemoryActor::Organizer).channel;VERIFY_IS_TRUE(static_cast<bool>(channel));
        auto writes=std::make_shared<std::atomic<unsigned>>(0);
        auto history=[writes](const std::string& method,Json::Value){Json::Value r;if(method=="capture_session")r["result"]["ticket"]="original";if(method=="ingest_captured"){++*writes;r["result"]["outcome"]="Saved";r["result"]["source_ref"]["message_row_id"]=Json::Int64{1};}if(method=="release_capture")r["result"]["released"]=true;return HistoryHostResult{HistoryHostError::None,r,{}};};
        const std::string native="ses_e3561b902ffeEYtcsEsl9FHGcE";auto capture=std::make_shared<DockStructuredCapture>(EventBindings{"w","c","s","p",native},AgentKind::OpenCode,root.wstring(),std::function<void(const CapturedEvent&)>{},std::function<void(const std::string&)>{},1,std::function<Json::Value()>{},std::function<void(const std::string&)>{},std::filesystem::path{},history);
        capture->UseMemory(host,channel);
        Json::Value opening;opening["protocol"]="agent-dock-opencode-plugin-v1";opening["event_id"]="opening";opening["event"]["source_version"]="1.17.11";opening["event"]["native_event"]["type"]="session.bound";auto& info=opening["event"]["native_event"]["properties"]["info"];info["id"]=native;info["version"]="1.17.11";info["directory"]=winrt::to_string(root.wstring());info["time"]["created"]=1;
        VERIFY_IS_FALSE(capture->Receive(opening,1).isMember("capture_error"));
        std::shared_ptr<SourceFrameTicket> ticket;{std::unique_lock lock{host->_requests};ticket=capture->BeginFrame(1);}host->Stop();
        Json::Value frame;frame["protocol"]="agent-dock-opencode-plugin-v1";frame["event_id"]="message";auto& event=frame["event"];event["source_version"]="1.17.11";event["native_event"]["type"]="message.updated";event["native_event"]["properties"]["info"]["id"]="msg";event["native_event"]["properties"]["info"]["sessionID"]=native;
        auto& message=event["message"];message["info"]["id"]="msg";message["info"]["sessionID"]=native;message["info"]["role"]="user";message["info"]["time"]["created"]=Json::Int64{100};Json::Value part;part["id"]="part";part["sessionID"]=native;part["messageID"]="msg";part["type"]="text";part["text"]="quoted fixture";message["parts"].append(part);
        const auto receipt=capture->Receive(frame,1,ticket);VERIFY_IS_TRUE(receipt["capture_outcome"]=="Accepted");VERIFY_IS_TRUE(receipt["memory_admission"]=="Excluded");VERIFY_ARE_EQUAL(1u,writes->load());
        std::weak_ptr<DockStructuredCapture> weak=capture;capture->Stop();capture.reset();ticket.reset();
        const auto until=GetTickCount64()+500;while(!weak.expired()&&GetTickCount64()<until)Sleep(5);VERIFY_IS_TRUE(weak.expired());
    }
    // 传输未知不能确认 Memory cursor；只读证明排除后再推进，History 故障不阻断该流程。
    // Args: 无。Returns: 真实服务及注入传输故障断言。Raises: 测试断言或文件系统错误。
    TEST_METHOD(UnknownCaptureWaitsForReadOnlyAdmissionReceipt)
    {
        auto source=std::filesystem::current_path();while(!std::filesystem::exists(source/L"src/agent-dock/memory-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        const auto root=std::filesystem::temp_directory_path()/(L"memory-unknown-"+std::to_wstring(GetTickCount64()));std::filesystem::create_directory(root);
        auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        auto host=std::make_shared<agent_dock::DockMemoryHost>();VERIFY_IS_TRUE(host->Start((source/L"src/agent-dock/memory-service/target/release").wstring(),root.wstring()).ok());
        auto organizer=host->Bind("w",agent_dock::MemoryActor::Organizer).channel;VERIFY_IS_TRUE(static_cast<bool>(organizer));
        unsigned submissions{},queries{};
        host->_capturedFaultForTest=[&](const Json::Value&)->std::optional<agent_dock::HistoryHostResult>{++submissions;return agent_dock::HistoryHostResult{agent_dock::HistoryHostError::Timeout,{},L"injected unknown reply"};};
        host->_receiptReadForTest=[&]{++queries;};
        Json::Value rows;{std::ifstream input{source/L"src/agent-dock/adapters/claude-code/fixtures/transcript-messages.json"};input>>rows;}
        const auto native=rows[0]["sessionId"].asString();const auto file=root/(std::wstring{winrt::to_hstring(native).c_str()}+L".jsonl");{std::ofstream output{file};}
        agent_dock::EventBindings binding{"w","c","s","p",native,"unused","unused",1,1};
        agent_dock::DockStructuredCapture capture{binding,agent_dock::AgentKind::ClaudeCode,root.wstring(),{},{},1,[]{return Json::Value{};},{},root/L"cursor.json",
            [](const std::string&,Json::Value){return agent_dock::HistoryHostResult{agent_dock::HistoryHostError::Unavailable,{},L"history unavailable"};}};
        capture.UseMemory(host,organizer);Json::Value frame;frame["protocol"]="agent-dock-claude-hook-v2";frame["event_id"]="00000000-0000-4000-8000-000000000001";
        frame["event"]["hook_event_name"]="SessionStart";frame["event"]["session_id"]=native;frame["event"]["cwd"]=winrt::to_string(root.wstring());frame["event"]["transcript_path"]=winrt::to_string(file.wstring());capture.Receive(frame,1);
        auto row=rows[0];row["cwd"]=winrt::to_string(root.wstring());Json::StreamWriterBuilder writer;writer["indentation"]="";{std::ofstream output{file,std::ios::app};output<<Json::writeString(writer,row)<<'\n';}
        frame["event"]["hook_event_name"]="Stop";capture.Receive(frame,1);
        Json::Value cursor;{std::ifstream input{root/L"cursor.json.memory.json"};input>>cursor;}VERIFY_IS_TRUE(cursor["offset"].asUInt64()==0);VERIFY_ARE_EQUAL(1u,submissions);VERIFY_ARE_EQUAL(0u,queries);
        capture.Receive(frame,1);{std::ifstream input{root/L"cursor.json.memory.json"};input>>cursor;}
        VERIFY_IS_TRUE(cursor["offset"].asUInt64()>0);VERIFY_ARE_EQUAL(1u,submissions);VERIFY_ARE_EQUAL(1u,queries);
        host->Stop();
    }
    TEST_METHOD(ModelAcknowledgementRejectsDispatcherDelayEpochChange)
    {
        std::mutex gate;
        uint64_t epoch=8;
        bool unknown=true, reviewed=true;
        // 后台在代7读到相同配置，排队等前台期间另一视图已重启到代8。
        VERIFY_IS_FALSE(agent_dock::memory_ui::ApplyModelReview(gate,epoch,7,7,true,true,unknown,reviewed));
        VERIFY_IS_TRUE(unknown);
        VERIFY_IS_FALSE(reviewed);
        // 新代第一次读回即使配置相同，也必须展示后重新明确确认。
        VERIFY_IS_TRUE(agent_dock::memory_ui::ApplyModelReview(gate,epoch,8,7,true,true,unknown,reviewed));
        VERIFY_IS_TRUE(unknown);
        VERIFY_IS_TRUE(reviewed);
        VERIFY_IS_TRUE(agent_dock::memory_ui::ApplyModelReview(gate,epoch,8,8,true,true,unknown,reviewed));
        VERIFY_IS_FALSE(unknown);
        VERIFY_IS_FALSE(reviewed);
    }
    TEST_METHOD(RealMemoryCapabilities)
    {
        auto root = std::filesystem::current_path();
        while (!std::filesystem::exists(root / L"src/agent-dock/memory-service/Cargo.toml") && root != root.parent_path()) root = root.parent_path();
        const auto app = root / L"src/agent-dock/memory-service/target/release";
        VERIFY_IS_TRUE(std::filesystem::exists(app / L"memory-service.exe"));
        wchar_t temp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, temp);
        const auto directory = std::filesystem::path(temp) / (L"memory native " + std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(directory);
        auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(directory); });
        agent_dock::DockMemoryHost host;
        VERIFY_IS_TRUE(host.Start(app.wstring(), directory.wstring()).ok());
        auto user = host.Bind("project-one", agent_dock::MemoryActor::User).channel;
        auto agent = host.Bind("project-one", agent_dock::MemoryActor::Agent).channel;
        auto other = host.Bind("project-two", agent_dock::MemoryActor::Agent).channel;
        auto organizer = host.Bind("project-one", agent_dock::MemoryActor::Organizer).channel;
        VERIFY_IS_TRUE(user && agent && other && organizer);
        // 可信 source 必须携带读前原票；只读收据不授予重投权限，也不声称笔记已保存。
        Json::Value sourceEvent;sourceEvent["message_id"]="fixture-native-source";sourceEvent["role"]="User";sourceEvent["text"]="Synthetic trusted source only";
        sourceEvent["quoted_or_pasted"]=true;sourceEvent["verified_personal_preference"]=false;
        Json::Value plain{Json::arrayValue};plain.append(sourceEvent);
        VERIFY_IS_FALSE(host.SourceReceipts(agent,plain).ok());
        auto capturedSource=host.Capture(organizer).ticket;VERIFY_IS_TRUE(static_cast<bool>(capturedSource));
        Json::Value sourceBatch{Json::arrayValue},entry;entry["event"]=sourceEvent;
        entry["source_time_ms"]=Json::UInt64{static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count())};sourceBatch.append(entry);
        auto sourceReceipt=host.IngestVerifiedCaptured(capturedSource,sourceBatch);VERIFY_IS_TRUE(sourceReceipt.ok());
        VERIFY_IS_TRUE(sourceReceipt.response["results"][0]["accepted"]==false);
        VERIFY_IS_TRUE(host.SourceReceipts(organizer,plain).response["results"][0]["status"]=="Excluded");
        VERIFY_IS_FALSE(host.IngestVerifiedCaptured(capturedSource,sourceBatch).ok());
        auto discarded=host.Capture(organizer).ticket;VERIFY_IS_TRUE(static_cast<bool>(discarded));
        VERIFY_IS_TRUE(host.ReleaseCapture(discarded).response["released"]==true);
        VERIFY_IS_FALSE(host.IngestVerifiedCaptured(discarded,sourceBatch).ok());
        // 管理方法只能由本实例 User 能力调用，绝不使用真实云端或用户密钥。
        VERIFY_IS_FALSE(host.GetModelSettings(agent).ok());
        VERIFY_IS_FALSE(host.ConfigureModel(agent,"http://127.0.0.1:9/v1","fixture-model","",false).ok());
        auto settings = host.GetModelSettings(user);
        VERIFY_IS_TRUE(settings.ok());
        VERIFY_IS_TRUE(settings.response["error"]["code"] == "IndependentModelRemoved");
        VERIFY_IS_FALSE(settings.response.isMember("key"));
        auto consent = host.ConfigureModel(user,"https://model.invalid/v1","fixture-model","",false);
        VERIFY_IS_TRUE(consent.ok());
        VERIFY_IS_TRUE(consent.response["error"]["code"] == "IndependentModelRemoved");
        auto configured = host.ConfigureModel(user,"http://127.0.0.1:9/v1","fixture-model","",false);
        VERIFY_IS_TRUE(configured.ok());
        VERIFY_IS_TRUE(configured.response["error"]["code"] == "IndependentModelRemoved");
        VERIFY_IS_FALSE(configured.response.isMember("key"));
        const auto organizerStatus = host.OrganizerStatus(user);
        VERIFY_IS_TRUE(organizerStatus.ok());
        VERIFY_IS_TRUE(organizerStatus.response["paused_reason"] == "agent_managed");
        VERIFY_IS_TRUE(organizerStatus.response["independent_model"] == false);
        Json::Reader parser;
        Json::Value request;
        // 说明设置只能由可信 User 修改；Agent 通过规范读取文案但不能提升权限。
        Json::Value instructionRequest;
        VERIFY_IS_TRUE(parser.parse(R"({"id":"instructions","method":"memory.instructions.get","params":{}})", instructionRequest));
        const auto initialized = host.Call(user, instructionRequest);
        VERIFY_IS_TRUE(initialized.ok());
        VERIFY_IS_FALSE(initialized.response["result"]["content"].asString().empty());
        VERIFY_IS_TRUE(host.Call(agent, instructionRequest).response["error"]["code"] == "Forbidden");
        instructionRequest["method"] = "memory.instructions.set";
        instructionRequest["params"]["content"] = "Native custom memory instructions";
        VERIFY_IS_TRUE(host.Call(agent, instructionRequest).response["error"]["code"] == "Forbidden");
        const auto savedInstructions = host.Call(user, instructionRequest);
        VERIFY_IS_TRUE(savedInstructions.ok());
        VERIFY_IS_TRUE(savedInstructions.response["result"]["content"] == "Native custom memory instructions");
        instructionRequest["params"]["content"] = "";
        VERIFY_IS_TRUE(host.Call(user, instructionRequest).response.isMember("error"));
        instructionRequest["method"] = "memory.contract"; instructionRequest["params"] = Json::Value{Json::objectValue};
        const auto contract = host.Call(agent, instructionRequest);
        VERIFY_IS_TRUE(contract.ok());
        VERIFY_IS_TRUE(contract.response["result"]["instructions"] == "Native custom memory instructions");
        VERIFY_IS_TRUE(contract.response["result"]["version"] == "20261125.1");
        // 无效草稿不创建文件或推进版本；修复后写入，并拒绝旧版本覆盖。
        Json::Value edit;
        VERIFY_IS_TRUE(parser.parse(R"({"id":"edit","method":"memory.edit","params":{"scope":"project","name":"notes/repair.md","action":"write","expected_version":0,"content":"missing description"}})", edit));
        const auto invalid = host.Call(agent, edit);
        VERIFY_IS_TRUE(invalid.ok());
        VERIFY_IS_TRUE(invalid.response["error"]["code"] == "MissingDescription");
        VERIFY_IS_TRUE(invalid.response["error"]["operation_id"].isString());
        Json::Value raw;
        VERIFY_IS_TRUE(parser.parse(R"({"id":"raw","method":"memory.read_raw","params":{"scope":"project","name":"notes/repair.md"}})", raw));
        VERIFY_IS_TRUE(host.Call(agent, raw).response["result"]["version"].asUInt64() == 0);
        edit["params"]["content"] = "---\ndescription: repair fixture\n---\nValid body";
        const auto repaired = host.Call(agent, edit);
        VERIFY_IS_TRUE(repaired.ok());
        VERIFY_IS_TRUE(repaired.response["result"]["version"].asUInt64() > 0);
        VERIFY_IS_TRUE(repaired.response["result"]["operation_id"].isString());
        VERIFY_IS_TRUE(host.Call(agent, edit).response["error"]["code"] == "Conflict");
        VERIFY_IS_TRUE(host.Call(agent, raw).response["result"]["content"] == edit["params"]["content"]);
        edit["params"]["action"] = "delete";
        edit["params"]["expected_version"] = repaired.response["result"]["version"];
        edit["params"].removeMember("content");
        VERIFY_IS_TRUE(host.Call(agent, edit).response["result"]["deleted"] == true);
        VERIFY_IS_TRUE(parser.parse(R"({"id":"write","method":"memory.write","params":{"scope":"project","name":"notes/native.md","expected":0,"content":"---\ndescription: native test\n---\nNative memory body\n"}})", request));
        auto written = host.Call(agent, request);
        VERIFY_IS_TRUE(written.ok());
        VERIFY_IS_TRUE(written.response.isMember("result"));
        request["id"] = 12;
        request["method"] = "memory.read";
        request["params"].removeMember("expected");
        request["params"].removeMember("content");
        auto read = host.Call(agent, request);
        VERIFY_IS_TRUE(read.ok());
        VERIFY_IS_TRUE(read.response["id"] == request["id"]);
        VERIFY_IS_TRUE(read.response["result"]["content"].asString().find("Native memory body") != std::string::npos);
        VERIFY_IS_TRUE(host.Call(other, request).response["result"]["content"] == "");
        Json::Value opening;
        VERIFY_IS_TRUE(parser.parse(R"({"id":"opening","method":"memory.opening","params":{}})", opening));
        auto opened = host.Call(agent, opening);
        VERIFY_IS_TRUE(opened.ok());
        VERIFY_ARE_EQUAL(Json::ArrayIndex{1}, opened.response["result"]["notes"].size());
        VERIFY_IS_TRUE(opened.response["result"]["notes"][0]["description"] == "native test");
        const auto snapshot = host.PrepareOpening(agent, "codex", "native-session");
        VERIFY_IS_TRUE(snapshot.ok());
        VERIFY_IS_TRUE(snapshot.response["result"]["notes"][0]["description"] == "native test");
        VERIFY_IS_FALSE(snapshot.response["result"].isMember("batch_id"));
        VERIFY_IS_FALSE(snapshot.response["result"].isMember("upper"));
        VERIFY_IS_FALSE(host.PrepareOpening(agent, "codex", "").ok());
        const auto prompt = host.PrepareOpening(agent, "claude", "native-session", "turn-1");
        VERIFY_IS_TRUE(prompt.ok());
        const auto receipt = prompt.response["result"]["receipt"].asString();
        VERIFY_IS_TRUE(host.PrepareOpening(agent, "claude", "native-session", "turn-1").response["result"]["receipt"] == receipt);
        const auto parallel = host.PrepareOpening(agent, "claude", "native-session", "parallel");
        VERIFY_IS_TRUE(parallel.response["result"]["receipt"].isString());
        VERIFY_IS_FALSE(host.PrepareOpening(agent, "claude", "", "turn-2").ok());
        VERIFY_IS_FALSE(host.Receipt(other, receipt));
        VERIFY_IS_FALSE(host.Receipt(agent, "wrong"));
        VERIFY_IS_TRUE(host.Receipt(agent, receipt));
        VERIFY_IS_FALSE(host.Receipt(agent, parallel.response["result"]["receipt"].asString()));
        VERIFY_IS_FALSE(host.Receipt(agent, receipt));
        const auto unchanged = host.PrepareOpening(agent, "claude", "native-session", "turn-2");
        VERIFY_IS_TRUE(unchanged.response["result"]["reminder"].isString());
        VERIFY_IS_FALSE(unchanged.response["result"].isMember("receipt"));
        VERIFY_ARE_EQUAL(Json::ArrayIndex{0}, host.Call(other, opening).response["result"]["notes"].size());
        auto injected = request;
        injected["actor"] = "User";
        auto rejected = host.Call(agent, injected);
        VERIFY_IS_TRUE(rejected.ok());
        VERIFY_IS_TRUE(rejected.response["id"].isNull());
        VERIFY_IS_TRUE(rejected.response["error"]["code"] == "InvalidRequest");
        Json::Value budget;
        VERIFY_IS_TRUE(parser.parse(R"({"id":"budget","method":"memory.write","params":{"scope":"personal","name":"MEMORY.md","expected":0,"content":""}})", budget));
        budget["params"]["content"] = std::string(50000, 'x');
        auto oversized = host.Call(user, budget);
        VERIFY_IS_TRUE(oversized.ok());
        VERIFY_IS_TRUE(oversized.response["error"]["code"] == "OverBudget");
        VERIFY_IS_TRUE(oversized.response["error"]["details"]["draft"] == budget["params"]["content"]);
        VERIFY_IS_TRUE(oversized.response["error"]["details"]["measured"].asUInt64() > oversized.response["error"]["details"]["budget"].asUInt64());
        auto ticket = host.Capture(organizer).ticket;
        VERIFY_IS_TRUE(static_cast<bool>(ticket));
        VERIFY_IS_FALSE(static_cast<bool>(host.Capture(agent).ticket));
        Json::Value toggle;
        VERIFY_IS_TRUE(parser.parse(R"({"id":"off","method":"memory.set_enabled","params":{"enabled":false}})", toggle));
        VERIFY_IS_TRUE(host.Call(user, toggle).response["result"]["enabled"] == false);
        VERIFY_IS_TRUE(host.Call(agent, request).response["error"]["code"] == "Disabled");
        VERIFY_IS_TRUE(host.Call(user, request).response.isMember("result"));
        toggle["params"]["enabled"] = true;
        VERIFY_IS_TRUE(host.Call(user, toggle).response["result"]["enabled"] == true);
        auto stale = host.CallCaptured(ticket, request);
        VERIFY_IS_TRUE(stale.ok());
        VERIFY_IS_TRUE(stale.response["error"]["code"] == "Disabled");
        VERIFY_IS_FALSE(host.CallCaptured(ticket, request).ok());
        agent_dock::DockMemoryHost foreign;
        auto currentTicket = host.Capture(organizer).ticket;
        VERIFY_IS_FALSE(foreign.CallCaptured(currentTicket, request).ok());
        VERIFY_IS_TRUE(host.CallCaptured(currentTicket, request).response.isMember("result"));
        VERIFY_IS_FALSE(host.CallCaptured(currentTicket, request).ok());
        auto releasedTicket = host.Capture(organizer).ticket;
        VERIFY_IS_TRUE(host.Release(organizer).response["released"] == true);
        VERIFY_IS_FALSE(host.CallCaptured(releasedTicket, request).ok());
        VERIFY_IS_TRUE(host.Release(agent).response["released"] == true);
        VERIFY_IS_FALSE(host.Call(agent, request).ok());
        auto restartTicket = host.Capture(host.Bind("project-one", agent_dock::MemoryActor::Organizer).channel).ticket;
        host.Stop();
        VERIFY_IS_TRUE(host.Start(app.wstring(), directory.wstring()).ok());
        VERIFY_IS_FALSE(host.Call(user, request).ok());
        VERIFY_IS_FALSE(host.CallCaptured(restartTicket, request).ok());
        auto fresh = host.Bind("project-one", agent_dock::MemoryActor::Agent).channel;
        VERIFY_IS_TRUE(host.Call(fresh, request).response.isMember("result"));
        VERIFY_IS_FALSE(foreign.Call(fresh, request).ok());
        host.Stop();
    }
};

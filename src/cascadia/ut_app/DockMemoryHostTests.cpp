#include "precomp.h"
#include "../TerminalApp/DockMemoryHost.h"
#include "../TerminalApp/DockStructuredCapture.h"
#include "../TerminalApp/DockMemoryModelRecovery.h"
#include <filesystem>
using namespace WEX::TestExecution;
class DockMemoryHostTests
{
    TEST_CLASS(DockMemoryHostTests);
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
        VERIFY_IS_TRUE(settings.response["has_key"] == false);
        VERIFY_IS_FALSE(settings.response.isMember("key"));
        auto consent = host.ConfigureModel(user,"https://model.invalid/v1","fixture-model","",false);
        VERIFY_IS_TRUE(consent.ok());
        VERIFY_IS_TRUE(consent.response.isMember("error"));
        auto configured = host.ConfigureModel(user,"http://127.0.0.1:9/v1","fixture-model","",false);
        VERIFY_IS_TRUE(configured.ok());
        VERIFY_IS_TRUE(configured.response["endpoint"] == "http://127.0.0.1:9/v1");
        VERIFY_IS_TRUE(configured.response["model"] == "fixture-model");
        VERIFY_IS_TRUE(configured.response["allow_cloud"] == false);
        VERIFY_IS_TRUE(configured.response["has_key"] == false);
        VERIFY_IS_FALSE(configured.response.isMember("key"));
        VERIFY_IS_TRUE(host.OrganizerStatus(user).response["paused_reason"].isString());
        Json::Reader parser;
        Json::Value request;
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

#include "precomp.h"
#include "../TerminalApp/DockMemoryHost.h"
#include "../TerminalApp/DockMemoryModelRecovery.h"
#include <filesystem>
using namespace WEX::TestExecution;
class DockMemoryHostTests
{
    TEST_CLASS(DockMemoryHostTests);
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

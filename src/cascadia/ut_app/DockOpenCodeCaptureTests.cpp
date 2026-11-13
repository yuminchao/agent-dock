#include "precomp.h"
#include "../TerminalApp/DockAdapters/OpenCodeAdapter.h"
#include "../TerminalApp/DockStructuredCapture.h"
#include "../TerminalApp/DockAgentLaunch.h"
#include <filesystem>
#include <fstream>
using namespace agent_dock;
class DockOpenCodeCaptureTests
{
    TEST_CLASS(DockOpenCodeCaptureTests);
    // 加载隔离真实 CLI 的公开事件与 SDK 快照，不读取用户会话。
    // Args: 无。Returns: 固定版本事件数组。Raises: 文件读取或断言失败。
    static Json::Value Frames()
    {
        auto source=std::filesystem::current_path();
        while(!std::filesystem::exists(source/L"src/agent-dock/adapters/opencode/fixtures/official-local-mock-events.json")&&source!=source.parent_path())source=source.parent_path();
        std::ifstream input{source/L"src/agent-dock/adapters/opencode/fixtures/official-local-mock-events.json"};
        Json::Value fixture;input>>fixture;return fixture["frames"];
    }
    // 用真实服务验证公开接收器，fixture仅将时间改为本轮接入后，保持SDK消息结构。
    // Args: 无。Returns: 断言。Raises: 服务、文件系统或测试错误。
    TEST_METHOD(PublicReceiverRetriesOriginalSnapshotIntoRealHistory)
    {
        auto source=std::filesystem::current_path();while(!std::filesystem::exists(source/L"src/agent-dock/history-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        const auto root=std::filesystem::temp_directory_path()/(L"opencode-capture-"+std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(root);auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        auto host=std::make_shared<DockHistoryHost>();VERIFY_IS_TRUE(host->Start((source/L"src/agent-dock/history-service/target/release/history-service.exe").wstring(),root.wstring()).ok());
        uint64_t seq{};bool busy=true;std::string original;
        auto exchange=[&](const std::string& method,Json::Value params){
            if(method=="ingest_captured"&&busy){busy=false;original=params["ticket"].asString();return HistoryHostResult{HistoryHostError::Busy,{},L"fixture busy"};}
            if(method=="ingest_captured")VERIFY_ARE_EQUAL(original,params["ticket"].asString());
            Json::Value request;request["request_id"]=std::to_string(++seq);request["method"]=method;request["params"]=std::move(params);return host->Request(request);
        };
        Json::Value frame;for(const auto& candidate:Frames())if(candidate["event"]["message"]["info"]["role"]=="user"&&!candidate["event"]["message"]["parts"].empty()){frame=candidate;break;}
        const auto native=frame["event"]["message"]["info"]["sessionID"].asString();
        EventBindings binding{"w","c","s","p",native,"unused",{},1,1};
        DockStructuredCapture capture{binding,AgentKind::OpenCode,root.wstring(),{},{},1,{},{},{},exchange};
        // 明确预绑定恢复metadata不导入旧正文。
        Json::Value opening;opening["protocol"]="agent-dock-opencode-plugin-v1";opening["event_id"]="opening";opening["event"]["source_version"]="1.17.11";opening["event"]["request"]="opening";
        auto& info=opening["event"]["native_event"]["properties"]["info"];opening["event"]["native_event"]["type"]="session.bound";
        info["id"]=native;info["version"]="1.17.11";info["directory"]=winrt::to_string(root.wstring());info["time"]["created"]=1;
        const auto bound=capture.Receive(opening,GetCurrentProcessId());VERIFY_IS_FALSE(bound.isMember("capture_error"));
        auto ticket=capture.BeginFrame();
        const auto now=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();frame["event"]["message"]["info"]["time"]["created"]=Json::Int64{now};
        VERIFY_IS_TRUE(capture.Receive(frame,GetCurrentProcessId(),ticket)["capture_outcome"]=="Retry");
        VERIFY_IS_TRUE(capture.Receive(frame,GetCurrentProcessId(),ticket)["capture_outcome"]=="Accepted");
        Json::Value query;query["session_id"]="s";const auto messages=exchange("messages",query).response["result"]["messages"];VERIFY_ARE_EQUAL(Json::ArrayIndex{1},messages.size());
        VERIFY_IS_TRUE(messages[0]["message_id"]==frame["event"]["message"]["info"]["id"]);
        capture.Stop();VERIFY_IS_TRUE(capture.Receive(frame,GetCurrentProcessId(),ticket).isMember("capture_error"));host->Stop();
    }
    TEST_METHOD(RealSdkSnapshotsPreserveNativeIdentityRolesToolsAndFinalText)
    {
        OpenCodeAdapter adapter;bool user{},assistant{},tool{},delta{},finalText{};uint64_t revision{};
        for(const auto& frame:Frames())
        {
            const auto& event=frame["event"];if(!event.isMember("message"))continue;
            EventBindings binding{"workspace","client","session","pane",event["message"]["info"]["sessionID"].asString(),frame["event_id"].asString(),{},++revision,1};
            const auto parsed=adapter.ParseEvent(Json::writeString(Json::StreamWriterBuilder{},event),binding);
            if(event["message"]["parts"].empty()){VERIFY_IS_FALSE(parsed.has_value());continue;}
            VERIFY_IS_TRUE(parsed.has_value());if(!parsed)continue;
            VERIFY_IS_TRUE((*parsed)["message_id"]==event["message"]["info"]["id"]);
            VERIFY_IS_TRUE((*parsed)["content_blocks"]==event["message"]["parts"]);
            VERIFY_IS_TRUE((*parsed)["workspace_id"]=="workspace");
            user|=(*parsed)["role"]=="user";assistant|=(*parsed)["role"]=="assistant";
            delta|=event["native_event"]["type"]=="message.part.delta";
            finalText|=(*parsed)["is_final"]==true&&(*parsed)["text"].asString().find("LOCAL_ASSISTANT_OK")!=std::string::npos;
            for(const auto& part:(*parsed)["content_blocks"])tool|=part["type"]=="tool"&&part["state"]["status"]=="completed";
            auto forged=event;forged["message"]["info"]["sessionID"]="other";
            VERIFY_IS_FALSE(adapter.ParseEvent(Json::writeString(Json::StreamWriterBuilder{},forged),binding).has_value());
            forged=event;forged["source_version"]="next";
            VERIFY_IS_FALSE(adapter.ParseEvent(Json::writeString(Json::StreamWriterBuilder{},forged),binding).has_value());
            forged=event;forged["message"]["info"]["time"]["created"]=-1;
            VERIFY_IS_FALSE(adapter.ParseEvent(Json::writeString(Json::StreamWriterBuilder{},forged),binding).has_value());
            forged=event;forged["message"]["info"]["time"]["created"]=1.5;
            VERIFY_IS_FALSE(adapter.ParseEvent(Json::writeString(Json::StreamWriterBuilder{},forged),binding).has_value());
        }
        VERIFY_IS_TRUE(user&&assistant&&tool&&delta&&finalText);
    }

    // 固定副本经官方 ConPTY 直接连接公共 Broker；每格使用真实临时双服务。
    // Args: 无。Returns: 四开关与精确恢复无重放断言。Raises: 隔离、进程或服务失败。
    TEST_METHOD(OfficialConptyDualServiceSwitchMatrixAndMetadataResume)
    {
        auto source=std::filesystem::current_path();
        while(!std::filesystem::exists(source/L"src/agent-dock/history-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        const std::filesystem::path deps{L"C:/Users/NUC/.codex/deps/agent-dock-dsh-tui/deepseek-harness-5329bef04d71e003ce07dd978d84dc2c4ab0795b/node_modules/.pnpm"};
        const auto pty=deps/L"node-pty@1.1.0_patch_hash=7_101a28b17db9b9156cf314f57eaa9c18/node_modules/node-pty";
        const auto headless=deps/L"@xterm+headless@5.5.0/node_modules/@xterm/headless";
        wchar_t node[32768]{};VERIFY_IS_TRUE(SearchPathW(nullptr,L"node.exe",nullptr,ARRAYSIZE(node),node,nullptr)>0);
        for(const bool memoryOn:{true,false})for(const bool historyOn:{true,false})
        {
            const auto directory=std::filesystem::temp_directory_path()/(L"opencode-native-matrix-"+std::to_wstring(GetTickCount64()));
            std::filesystem::create_directories(directory/L"isolated/work");std::filesystem::create_directories(directory/L"history");std::filesystem::create_directories(directory/L"memory");
            auto history=std::make_shared<DockHistoryHost>();auto memory=std::make_shared<DockMemoryHost>();
            VERIFY_IS_TRUE(history->Start((source/L"src/agent-dock/history-service/target/release/history-service.exe").wstring(),(directory/L"history").wstring()).ok());
            VERIFY_IS_TRUE(memory->Start((source/L"src/agent-dock/memory-service/target/release").wstring(),(directory/L"memory").wstring()).ok());
            auto stopServices=wil::scope_exit([&]{history->Stop();memory->Stop();});
            const auto user=memory->Bind("opencode-workspace",MemoryActor::User).channel;
            const auto organizer=memory->Bind("opencode-workspace",MemoryActor::Organizer).channel;
            const auto agent=memory->Bind("opencode-workspace",MemoryActor::Agent).channel;
            for(const auto& scope:{"personal","project"})
            {
                Json::Value write;write["id"]=scope;write["method"]="memory.write";write["params"]["scope"]=scope;write["params"]["name"]="MEMORY.md";write["params"]["expected"]=0;write["params"]["content"]=std::string{"OPENCODE_REAL_"}+scope+winrt::to_string(L" 中文🙂");
                VERIFY_IS_TRUE(memory->Call(user,write).response.isMember("result"));
            }
            Json::Value topic;topic["id"]="topic";topic["method"]="memory.write";topic["params"]["scope"]="project";topic["params"]["name"]="fixture-topic.md";topic["params"]["expected"]=0;topic["params"]["content"]=winrt::to_string(L"---\ndescription: OPENCODE_DESCRIPTION_ONLY 索引🚀\n---\nOPENCODE_PRIVATE_TOPIC_BODY");
            VERIFY_IS_TRUE(memory->Call(user,topic).response.isMember("result"));
            const auto opening=[&]{Json::Value request;request["id"]="opening";request["method"]="memory.opening";request["params"]=Json::Value{Json::objectValue};return memory->Call(agent,request).response["result"];};
            Json::Value toggle;toggle["id"]="toggle";toggle["method"]="memory.set_enabled";toggle["params"]["enabled"]=memoryOn;
            VERIFY_IS_TRUE(memory->Call(user,toggle).response["result"]["enabled"]==memoryOn);
            uint64_t sequence{};std::mutex gate;
            const auto exchange=[&](const std::string& method,Json::Value params){std::lock_guard lock{gate};Json::Value request;request["request_id"]=std::to_string(++sequence);request["method"]=method;request["params"]=std::move(params);return history->Request(request);};
            Json::Value settings;settings["enabled"]=historyOn;VERIFY_IS_TRUE(exchange("set_recording",settings).ok());
            std::string native;Json::ArrayIndex freshRows{};
            for(const bool resume:{false,true})
            {
                const std::wstring phase=resume?L"resume":L"fresh";
                const auto endpointFile=directory/(phase+L"-endpoint.txt"),observer=directory/(phase+L"-observer.json"),output=directory/(phase+L"-result.json");
                EventBindings binding{"opencode-workspace","opencode-client","opencode-session",resume?"resume-pane":"fresh-pane",resume?native:""};
                auto capture=std::make_shared<DockStructuredCapture>(binding,AgentKind::OpenCode,(directory/L"isolated/work").wstring(),std::function<void(const CapturedEvent&)>{},[&](const std::string& id){native=id;},0,opening,std::function<void(const std::string&)>{},directory/L"cursor",exchange);
                capture->UseMemory(memory,organizer);
                auto command=DockAgentLaunch::Quote(node)+L" "+DockAgentLaunch::Quote((source/L"src/cascadia/ut_app/DockOpenCodeCapturedWorker.mjs").wstring());
                for(const auto& arg:{source,pty,output,headless,directory/L"isolated",endpointFile,observer})command+=L" "+DockAgentLaunch::Quote(arg.wstring());
                if(resume)command+=L" "+DockAgentLaunch::Quote(winrt::to_hstring(native).c_str());
                STARTUPINFOW startup{sizeof(startup)};PROCESS_INFORMATION info{};
                VERIFY_IS_TRUE(CreateProcessW(nullptr,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,source.c_str(),&startup,&info));CloseHandle(info.hThread);wil::unique_handle root{info.hProcess};
                auto stopChild=wil::scope_exit([&]{if(WaitForSingleObject(root.get(),0)==WAIT_TIMEOUT)TerminateProcess(root.get(),1);});
                capture->UseRootProcess(root.get());DockAgentBroker broker;const auto endpoint=DockAgentBroker::NewPipeName();Json::Value observed{Json::arrayValue};
                VERIFY_IS_TRUE(broker.Start({},"opencode-workspace",root.get(),endpoint,{},{},[capture](DWORD pid){return capture->BeginFrame(pid);},[&](const Json::Value& frame,DWORD pid,std::shared_ptr<SourceFrameTicket> ticket){
                    auto response=capture->Receive(frame,pid,std::move(ticket));Json::Value row;row["frame"]=frame;row["response"]=response;row["peer_pid"]=Json::UInt{pid};observed.append(row);
                    {std::ofstream file{observer};file<<observed;}return response;
                }).ok());
                {std::ofstream file{endpointFile};file<<winrt::to_string(endpoint);}
                VERIFY_ARE_EQUAL(DWORD{WAIT_OBJECT_0},WaitForSingleObject(root.get(),140000));DWORD exit{};GetExitCodeProcess(root.get(),&exit);VERIFY_ARE_EQUAL(DWORD{0},exit);
                capture->FlushPending();broker.Stop();capture->Stop();
                Json::Value result;{std::ifstream file{output};file>>result;}
                VERIFY_IS_TRUE(result["installationUnchanged"]==true);VERIFY_IS_TRUE(result["failure"].isNull());VERIFY_IS_FALSE(native.empty());
                VERIFY_IS_TRUE(result["runs"][0]["reason"]==(resume?"restored":"completed"));
                bool modelTurn{};
                for(const auto& request:result["requests"])
                {
                    const auto all=Json::writeString(Json::StreamWriterBuilder{},request);
                    VERIFY_IS_TRUE(all.find("OPENCODE_PRIVATE_TOPIC_BODY")==std::string::npos);
                    bool promptSeen{};std::string system;
                    for(const auto& message:request["messages"]){if(message["role"]=="user"&&Json::writeString(Json::StreamWriterBuilder{},message).find(result["prompt"].asString())!=std::string::npos)promptSeen=true;if(message["role"]=="system")system+=message["content"].isString()?message["content"].asString():Json::writeString(Json::StreamWriterBuilder{},message["content"]);}
                    if(!promptSeen)continue;modelTurn=true;
                    for(const auto& marker:{"OPENCODE_REAL_personal","OPENCODE_REAL_project","OPENCODE_DESCRIPTION_ONLY"})VERIFY_IS_TRUE((system.find(marker)!=std::string::npos)==memoryOn);
                    for(const auto& marker:{L"OPENCODE_REAL_personal 中文🙂",L"OPENCODE_REAL_project 中文🙂",L"OPENCODE_DESCRIPTION_ONLY 索引🚀"})VERIFY_IS_TRUE((system.find(winrt::to_string(marker))!=std::string::npos)==memoryOn);
                }
                if(!resume)VERIFY_IS_TRUE(modelTurn);else VERIFY_IS_TRUE(result["requests"].empty());
                bool userSeen{},assistantSeen{},bound{};
                for(const auto& row:observed){
                    const auto& frame=row["frame"];const auto& response=row["response"];const auto& message=frame["event"]["message"];
                    bound|=response["source_opened"]==true;
                    if(resume)VERIFY_IS_FALSE(frame["event"].isMember("message"));
                    if(message.isObject()&&response["capture_outcome"]=="Accepted"){
                        VERIFY_IS_TRUE(response["history_admission"]==(historyOn?"Saved":"Disabled"));
                        VERIFY_IS_FALSE(response["memory_admission"]=="NotDelivered"||response["memory_admission"]=="UnknownReceipt");
                        userSeen|=message["info"]["role"]=="user";assistantSeen|=message["info"]["role"]=="assistant"&&message["info"]["time"].isMember("completed");
                    }
                }
                VERIFY_IS_TRUE(bound);if(!resume)VERIFY_IS_TRUE(userSeen&&assistantSeen);
                Json::Value query;query["session_id"]="opencode-session";const auto messages=exchange("messages",query).response["result"]["messages"];
                if(!resume){freshRows=messages.size();VERIFY_ARE_EQUAL(historyOn?Json::ArrayIndex{2}:Json::ArrayIndex{0},freshRows);}
                else VERIFY_ARE_EQUAL(freshRows,messages.size());
                for(const auto& message:messages){VERIFY_IS_TRUE(message["native_session_id"]==native);VERIFY_IS_FALSE(message["message_id"].asString().empty());}
            }
            WEX::Logging::Log::Comment((L"OpenCode matrix evidence: "+directory.wstring()).c_str());
        }
    }
};

#include "precomp.h"
#include "../TerminalApp/DockAdapters/DshSourceParser.h"
#include "../TerminalApp/DockAgentLaunch.h"
#include <fstream>
using namespace agent_dock;
class DockDshCaptureTests
{
    TEST_CLASS(DockDshCaptureTests);
    // 构造官方完整消息契约，使用固定原生身份而非屏幕文本推断。
    // Args: role: 消息角色。Returns: 正式事件。Raises: 分配失败。
    static Json::Value Event(const std::string& role)
    {
        Json::Value input;
        input["source_version"]="0.0.1";input["source_revision"]="5329bef04d71e003ce07dd978d84dc2c4ab0795b";input["session"]["id"]="main-session-native";
        auto& native=input["native_event"];native["seq"]=Json::UInt64{7};native["time"]=Json::Int64{12345};
        native["type"]=role=="user"?"user/message":role=="tool"?"tool/result":"assistant/message";
        auto& message=role=="user"?native["data"]:native["data"]["message"];
        message["id"]="native-message";message["role"]=role=="tool"?"user":role;
        message["source"]["kind"]=role=="assistant"?"model":role;
        Json::Value block;block["type"]="text";block["text"]="same text";
        if(role=="tool")
        {
            message["source"]["callId"]="native-call";
            Json::Value result;result["type"]="tool-result";result["toolCallId"]="native-call";result["isError"]=false;result["content"].append(block);block=std::move(result);
        }
        message["content"].append(block);return input;
    }
    static EventBindings Binding(){return {"workspace-a","client","session","pane","main-session-native","dsh:main-session-native:7"};}
    TEST_METHOD(NativeRoleIdentityAndEvidence)
    {
        for(const auto& role:{"user","assistant","tool"})
        {
            const auto input=Event(role);const auto events=ParseDshCapturedSource(input,Binding(),42,15000);
            VERIFY_ARE_EQUAL(size_t{1},events.size());const auto& captured=events.front();
            VERIFY_IS_TRUE(captured.historyEvent["role"]==role);VERIFY_IS_TRUE(captured.historyEvent["text"]=="same text");
            VERIFY_IS_TRUE(captured.historyEvent["message_id"]=="native-message");VERIFY_IS_TRUE(captured.historyEvent["revision"].asUInt64()==8);
            VERIFY_IS_TRUE(captured.historyEvent["occurred_at_ms"].asInt64()==12345);VERIFY_IS_TRUE(captured.peerPid==42);
            VERIFY_IS_TRUE(captured.nativeEventId.empty());VERIFY_IS_TRUE(captured.sourceEvidence["native_seq"].asUInt64()==7);
            VERIFY_IS_TRUE(captured.sourceEvidence["native_source"]==(role==std::string{"user"}?input["native_event"]["data"]["source"]:input["native_event"]["data"]["message"]["source"]));
        }
    }
    TEST_METHOD(RejectsIdentityVersionAndPartialEvents)
    {
        auto input=Event("assistant");auto binding=Binding();binding.nativeSessionId="foreign-session";
        VERIFY_IS_TRUE(ParseDshCapturedSource(input,binding,42,15000).empty());
        binding=Binding();binding.eventId="fabricated-event";VERIFY_IS_TRUE(ParseDshCapturedSource(input,binding,42,15000).empty());
        input["source_revision"]="other-revision";VERIFY_IS_TRUE(ParseDshCapturedSource(input,Binding(),42,15000).empty());
        for(const auto& type:{"assistant/chunk","tool/call","request/header"})
        {
            input=Event("assistant");input["native_event"]["type"]=type;VERIFY_IS_TRUE(ParseDshCapturedSource(input,Binding(),42,15000).empty());
        }
        input=Event("tool");input["native_event"]["data"]["message"]["content"][0]["toolCallId"]="different-call";
        VERIFY_IS_TRUE(ParseDshCapturedSource(input,Binding(),42,15000).empty());
    }
    // 真正启动固定官方 ConPTY，与临时双服务和根后代管道联合；不访问个人客户端目录。
    // Args: 无。Returns: 完整角色、原生身份及开场摘要断言。Raises: 文件系统或测试失败。
    TEST_METHOD(OfficialConptyUsesRealCapturedServices)
    {
        auto source=std::filesystem::current_path();
        while(!std::filesystem::exists(source/L"src/agent-dock/history-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        const std::filesystem::path official{L"C:/Users/NUC/.codex/deps/agent-dock-dsh-tui/deepseek-harness-5329bef04d71e003ce07dd978d84dc2c4ab0795b"};
        VERIFY_IS_TRUE(std::filesystem::exists(official/L"apps/cli/tests/pty-harness.ts"));
        const auto directory=std::filesystem::temp_directory_path()/(L"dsh-native-captured-"+std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(directory/L"workspace");std::filesystem::create_directories(directory/L"history");std::filesystem::create_directories(directory/L"memory");
        auto history=std::make_shared<DockHistoryHost>();auto memory=std::make_shared<DockMemoryHost>();
        VERIFY_IS_TRUE(history->Start((source/L"src/agent-dock/history-service/target/release/history-service.exe").wstring(),(directory/L"history").wstring()).ok());
        VERIFY_IS_TRUE(memory->Start((source/L"src/agent-dock/memory-service/target/release").wstring(),(directory/L"memory").wstring()).ok());
        const auto user=memory->Bind("dsh-workspace",MemoryActor::User).channel;
        for(const auto& scope:{"personal","project"})
        {
            Json::Value write;write["id"]=scope;write["method"]="memory.write";write["params"]["scope"]=scope;write["params"]["name"]="MEMORY.md";write["params"]["expected"]=0;write["params"]["content"]=std::string{"DSH_REAL_"}+scope;
            VERIFY_IS_TRUE(memory->Call(user,write).response.isMember("result"));
        }
        const auto agent=memory->Bind("dsh-workspace",MemoryActor::Agent).channel;
        const auto organizer=memory->Bind("dsh-workspace",MemoryActor::Organizer).channel;
        uint64_t sequence{};std::mutex gate;
        const auto exchange=[&](const std::string& method,Json::Value params){std::lock_guard lock{gate};Json::Value request;request["request_id"]=std::to_string(++sequence);request["method"]=method;request["params"]=std::move(params);return history->Request(request);};
        EventBindings binding{"dsh-workspace","dsh-client","dsh-session","dsh-pane"};
        std::string native;
        const auto opening=[&]{Json::Value request;request["id"]="opening";request["method"]="memory.opening";request["params"]=Json::Value{Json::objectValue};return memory->Call(agent,request).response["result"];};
        const auto registration=[&](const std::string& id){native=id;Json::Value params;params["workspace_id"]="dsh-workspace";params["workspace_name"]="DSH temporary";params["client_id"]="dsh-client";params["agent_kind"]="dsh";params["session_id"]="dsh-session";params["session_name"]="DSH ConPTY";params["native_session_id"]=id;exchange("register",params);};
        auto capture=std::make_shared<DockStructuredCapture>(binding,AgentKind::Dsh,(directory/L"workspace").wstring(),std::function<void(const CapturedEvent&)>{},registration,0,opening,std::function<void(const std::string&)>{},directory/L"cursor",exchange);
        capture->UseMemory(memory,organizer);
        wchar_t node[32768]{};VERIFY_IS_TRUE(SearchPathW(nullptr,L"node.exe",nullptr,ARRAYSIZE(node),node,nullptr)>0);
        const auto endpointFile=directory/L"endpoint.txt",resultFile=directory/L"result.json";
        auto command=DockAgentLaunch::Quote(node)+L" --import ./node_modules/tsx/dist/loader.mjs "+DockAgentLaunch::Quote((source/L"src/agent-dock/adapters/dsh/tui-captured-worker.mjs").wstring());
        for(const auto& arg:{official,directory/L"workspace",endpointFile,resultFile})command+=L" "+DockAgentLaunch::Quote(arg.wstring());
        STARTUPINFOW startup{sizeof(startup)};PROCESS_INFORMATION info{};
        VERIFY_IS_TRUE(CreateProcessW(nullptr,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,official.c_str(),&startup,&info));CloseHandle(info.hThread);wil::unique_handle root{info.hProcess};
        auto stopChild=wil::scope_exit([&]{if(WaitForSingleObject(root.get(),0)==WAIT_TIMEOUT)TerminateProcess(root.get(),1);});
        capture->UseRoot(GetProcessId(root.get()));
        const auto endpoint=DockAgentBroker::NewPipeName();DockAgentBroker broker;
        Json::Value received{Json::arrayValue};
        VERIFY_IS_TRUE(broker.Start({},"dsh-workspace",root.get(),endpoint,{},{},[capture](DWORD pid){return capture->BeginFrame(pid);},[capture,&received](const Json::Value& frame,DWORD pid,std::shared_ptr<SourceFrameTicket> ticket){if(frame["event"]["native_event"].isObject()){Json::Value row;row["session"]=frame["event"]["session"];row["event"]=frame["event"]["native_event"];received.append(std::move(row));}return capture->Receive(frame,pid,std::move(ticket));}).ok());
        {std::ofstream file{endpointFile};file<<winrt::to_string(endpoint);}
        VERIFY_ARE_EQUAL(DWORD{WAIT_OBJECT_0},WaitForSingleObject(root.get(),90000));DWORD exit{};GetExitCodeProcess(root.get(),&exit);VERIFY_ARE_EQUAL(DWORD{0},exit);
        capture->FlushPending();broker.Stop();
        Json::Value result;{std::ifstream file{resultFile};file>>result;}
        result["events"]=received;{std::ofstream file{directory/L"official-events.json"};file<<received;}
        bool injected=false;for(const auto& row:result["events"])if(row["event"]["type"]=="request/header"){const auto text=row["event"]["data"]["header"]["system"].asString();injected=text.find("DSH_REAL_personal")!=std::string::npos&&text.find("DSH_REAL_project")!=std::string::npos;break;}
        VERIFY_IS_TRUE(injected);VERIFY_IS_FALSE(native.empty());
        Json::Value query;query["session_id"]="dsh-session";const auto messages=exchange("messages",query).response["result"]["messages"];
        bool userSeen=false,assistantSeen=false,toolSeen=false;
        for(const auto& message:messages){VERIFY_IS_TRUE(message["native_session_id"]==native);VERIFY_IS_FALSE(message["message_id"].asString().empty());userSeen|=message["role"]=="user";assistantSeen|=message["role"]=="assistant";toolSeen|=message["role"]=="tool";}
        size_t complete{};
        for(const auto& row:result["events"])
        {
            const auto& event=row["event"];const auto type=event["type"].asString();
            if(type!="user/message"&&type!="assistant/message"&&type!="tool/result")continue;
            const auto& original=type=="user/message"?event["data"]:event["data"]["message"];
            if(type=="user/message"&&original["source"]["kind"]!="user")
            {
                // 系统插件附加的 runtime context 不能成为用户事实或聊天消息。
                for(const auto& message:messages)VERIFY_IS_FALSE(message["message_id"]==original["id"]);
                continue;
            }
            bool matched=false;for(const auto& message:messages)if(message["message_id"]==original["id"]){matched=true;VERIFY_IS_TRUE(message["revision"].asUInt64()==event["seq"].asUInt64()+1);VERIFY_IS_TRUE(message["occurred_at_ms"]==event["time"]);break;}
            VERIFY_IS_TRUE(matched);++complete;
        }
        VERIFY_ARE_EQUAL(complete,static_cast<size_t>(messages.size()));
        VERIFY_IS_TRUE(userSeen&&assistantSeen&&toolSeen);capture->Stop();history->Stop();memory->Stop();
        WEX::Logging::Log::Comment((L"DSH raw logs: "+directory.wstring()).c_str());
    }
};

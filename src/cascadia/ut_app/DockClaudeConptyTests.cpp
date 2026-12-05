#include "precomp.h"
#include "DockLegacyTestLaunch.h"
#include <tuple>
#include <filesystem>
#include <fstream>
#include "../TerminalApp/DockAgentBroker.h"
#include "../TerminalApp/DockAgentLaunch.h"
using namespace WEX::TestExecution;
class DockClaudeConptyTests
{
    TEST_CLASS(DockClaudeConptyTests);
    // 启动 fixture 所有的根进程，供内核后代身份验证使用。
    // Args: script/endpoint/output: 自有文件；child: 是否附加子进程标志。
    // Returns: 根进程句柄。Raises: 无，创建失败返回空句柄。
    static wil::unique_handle Launch(const std::filesystem::path& script, const std::filesystem::path& endpoint, const std::filesystem::path& output, bool child)
    {
        auto command = L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" + script.wstring() + L"\" -EndpointFile \"" + endpoint.wstring() + L"\" -OutputFile \"" + output.wstring() + L"\"" + (child ? L" -LaunchChild" : L"");
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info)) return {};
        CloseHandle(info.hThread);
        return wil::unique_handle{info.hProcess};
    }
    // 使用固定副本、正式插件、真实双 Host 验证新建与精确恢复。
    // Args: 无。Returns: 当前 turn 与 UUID 断言。Raises: 测试断言或文件错误。
    TEST_METHOD(RealClaudeConptyCreatesAndResumesNativeSession)
    {
        using namespace agent_dock;
        auto source=std::filesystem::current_path();while(!std::filesystem::exists(source/L"src/agent-dock/memory-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        wchar_t roaming[32768]{},node[32768]{};VERIFY_IS_TRUE(GetEnvironmentVariableW(L"APPDATA",roaming,ARRAYSIZE(roaming))>0);VERIFY_IS_TRUE(SearchPathW(nullptr,L"node.exe",nullptr,ARRAYSIZE(node),node,nullptr)>0);
        const auto installedCli=std::filesystem::path{roaming}/L"npm/node_modules/@anthropic-ai/claude-code/bin/claude.exe";
        VERIFY_IS_TRUE(std::filesystem::is_regular_file(installedCli));
        const auto directory=std::filesystem::temp_directory_path()/(L"claude-native-conpty-"+std::to_wstring(GetTickCount64()));
        for(const auto* part:{L"app/adapters",L"memory",L"history",L"workspace"})std::filesystem::create_directories(directory/part);
        WEX::Logging::Log::Comment((L"Claude ConPTY raw logs: "+directory.wstring()).c_str());
        const auto cli=directory/L"app/claude.exe";std::filesystem::copy_file(installedCli,cli);
        std::filesystem::copy(source/L"src/agent-dock/adapters/claude-code",directory/L"app/adapters/claude-code",std::filesystem::copy_options::recursive);
        std::filesystem::copy(source/L"src/agent-dock/adapters/common",directory/L"app/adapters/common",std::filesystem::copy_options::recursive);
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
        Workspace workspace{L"conpty-workspace",L"fixture",(directory/L"workspace").wstring()};Client client{L"c",workspace.id,cli.wstring(),L"fixture",AgentKind::ClaudeCode};
        auto run=[&](const std::wstring& phase,bool enabled,const std::wstring& session,const std::wstring& pane,const std::optional<ResumeRequest>& resume,unsigned expectedTotal){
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
            [nativeReady,capturedReady](const CapturedEvent& event){
                // 原生 ID 来自宿主已验证的结构化消息，不能以预期 UUID 生成就绪凭证。
                DockLegacyTestLaunch::Write(nativeReady,event.nativeSessionId);
                if(event.historyEvent["role"]=="assistant")DockLegacyTestLaunch::Write(capturedReady,event.historyEvent["message_id"].asString());
            },
            {},[statusPath=directory/(phase+L"-status.txt")](const std::string& status){DockLegacyTestLaunch::Write(statusPath,status);},exchange);
        Json::Value config;config["executable"]=winrt::to_string(cli.wstring());config["installedSource"]=winrt::to_string(installedCli.wstring());config["cwd"]=winrt::to_string(workspace.path);config["home"]=winrt::to_string((directory/L"home").wstring());config["endpointFile"]=winrt::to_string(endpoint.wstring());config["nativeReadyFile"]=winrt::to_string(nativeReady.wstring());config["capturedReadyFile"]=winrt::to_string(capturedReady.wstring());config["resultFile"]=winrt::to_string(output.wstring());config["prompt"]="SYNTHETIC_CONPTY_"+winrt::to_string(phase);config["args"]=Json::Value{Json::arrayValue};for(const auto& arg:runtime->launch.args)config["args"].append(winrt::to_string(arg));
        Json::StreamWriterBuilder writer;writer["indentation"]="";const auto configPath=directory/(phase+L"-worker.json");DockLegacyTestLaunch::Write(configPath,Json::writeString(writer,config));
        const auto script=directory/(phase+L"-worker.ps1");const auto ps=DockLegacyTestLaunch::Ps;
        DockLegacyTestLaunch::Write(script,winrt::to_string(L"param([string]$EndpointFile,[string]$OutputFile)\r\nGet-ChildItem Env: | Where-Object { $_.Name -match '(?i)API.?KEY|TOKEN|SECRET|AUTH|PROXY|^NODE_OPTIONS$' } | ForEach-Object { Remove-Item -LiteralPath ('Env:'+$_.Name) }\r\n& "+ps(node)+L" "+ps((source/L"src/cascadia/ut_app/DockClaudeConptyWorker.mjs").wstring())+L" "+ps(configPath.wstring())+L"\r\nexit $LASTEXITCODE\r\n"));
        auto root=Launch(script,endpoint,output,false);VERIFY_IS_TRUE(static_cast<bool>(root));runtime->StartBroker(memory,"conpty-workspace",root.get());{std::ofstream file{endpoint};file<<winrt::to_string(runtime->_capturePipe);}
        const auto until=GetTickCount64()+120000;
        while(WaitForSingleObject(root.get(),20)==WAIT_TIMEOUT&&GetTickCount64()<until)runtime->_capture->Poll();
        VERIFY_ARE_EQUAL(DWORD{WAIT_OBJECT_0},WaitForSingleObject(root.get(),0));DWORD code{};GetExitCodeProcess(root.get(),&code);VERIFY_ARE_EQUAL(DWORD{0},code);
        VERIFY_IS_TRUE(runtime->_capture->FlushPending());
        Json::Value result;{std::ifstream file{output};file>>result;}VERIFY_IS_TRUE(result["nativeConpty"]==true);VERIFY_IS_TRUE(result["sourceSha256"]==result["copiedSha256"]);VERIFY_IS_TRUE(result["sourceUnchangedAfterRun"]==true);
        Json::Value mainRequests{Json::arrayValue};for(const auto& request:result["requests"]){if(!enabled){VERIFY_IS_TRUE(request["personal"]==false);VERIFY_IS_TRUE(request["project"]==false);VERIFY_IS_TRUE(request["index"]==false);}if(request["containsFixturePrompt"]==true)VERIFY_IS_TRUE(request["mainTurn"].asBool()!=request["titleRequest"].asBool());if(request["mainTurn"]==true)mainRequests.append(request);VERIFY_IS_TRUE(request["topicBody"]==false);}VERIFY_ARE_EQUAL(Json::ArrayIndex{1},mainRequests.size());
        const auto& seen=mainRequests[0];VERIFY_IS_TRUE(seen["personal"]==enabled);VERIFY_IS_TRUE(seen["project"]==enabled);VERIFY_IS_TRUE(seen["index"]==enabled);VERIFY_IS_TRUE(seen["topicBody"]==false);
        Json::Value query;query["session_id"]=winrt::to_string(session);const auto messages=exchange("messages",query).response["result"]["messages"];VERIFY_ARE_EQUAL(static_cast<Json::ArrayIndex>(expectedTotal),messages.size());
        std::string native;{std::ifstream file{nativeReady};file>>native;}VERIFY_IS_FALSE(native.empty());
        VERIFY_ARE_EQUAL(winrt::to_string(runtime->nativeSessionId),native);
        if(resume)VERIFY_ARE_EQUAL(winrt::to_string(resume->nativeId),native);
        unsigned currentPane{};bool currentUser{},currentAssistant{};
        for(const auto& message:messages){VERIFY_IS_TRUE(message["native_session_id"]==native);VERIFY_IS_FALSE(message["message_id"].asString().empty());
            if(message["pane_id"]==winrt::to_string(pane)){++currentPane;currentUser|=message["role"]=="user"&&message["text"]==config["prompt"];currentAssistant|=message["role"]=="assistant"&&message["text"]=="CLAUDE_CONPTY_LOCAL_REPLY";}
        }
        VERIFY_ARE_EQUAL(2u,currentPane);VERIFY_IS_TRUE(currentUser);VERIFY_IS_TRUE(currentAssistant);
        runtime->Stop();return std::wstring{winrt::to_hstring(native).c_str()};
        };
        const auto initial=run(L"on",true,L"conpty-session",L"on-pane",{},2);
        const auto off=run(L"off",false,L"off-session",L"off-pane",{},2);VERIFY_IS_TRUE(initial!=off);
        const auto resumed=run(L"resume",true,L"conpty-session",L"resumed-pane",ResumeRequest{initial},4);VERIFY_ARE_EQUAL(initial,resumed);
        history->Stop();memory->Stop();WEX::Logging::Log::Comment((L"Claude ConPTY raw logs: "+directory.wstring()).c_str());
    }
    // 经真实 Claude 与正式 MCP 链路按需读取 lesson 和 ADR 正文。
    // Args: 无。Returns: 当前 turn 与 UUID 断言。Raises: 测试断言或文件错误。
    TEST_METHOD(RealClaudeReadsLessonAndAdrThroughMcp)
    {
        using namespace agent_dock;
        auto source=std::filesystem::current_path();while(!std::filesystem::exists(source/L"src/agent-dock/memory-service/Cargo.toml")&&source!=source.parent_path())source=source.parent_path();
        wchar_t roaming[32768]{},node[32768]{};VERIFY_IS_TRUE(GetEnvironmentVariableW(L"APPDATA",roaming,ARRAYSIZE(roaming))>0);VERIFY_IS_TRUE(SearchPathW(nullptr,L"node.exe",nullptr,ARRAYSIZE(node),node,nullptr)>0);
        const auto installedCli=std::filesystem::path{roaming}/L"npm/node_modules/@anthropic-ai/claude-code/bin/claude.exe";
        VERIFY_IS_TRUE(std::filesystem::is_regular_file(installedCli));
        const auto directory=std::filesystem::temp_directory_path()/(L"claude-native-conpty-"+std::to_wstring(GetTickCount64()));
        for(const auto* part:{L"app/adapters",L"memory",L"history",L"workspace"})std::filesystem::create_directories(directory/part);
        WEX::Logging::Log::Comment((L"Claude ConPTY raw logs: "+directory.wstring()).c_str());
        const auto cli=directory/L"app/claude.exe";std::filesystem::copy_file(installedCli,cli);
        std::filesystem::copy(source/L"src/agent-dock/adapters/claude-code",directory/L"app/adapters/claude-code",std::filesystem::copy_options::recursive);
        std::filesystem::copy(source/L"src/agent-dock/adapters/common",directory/L"app/adapters/common",std::filesystem::copy_options::recursive);
        std::filesystem::copy_file(source/L"src/agent-dock/mcp-bridge/target/release/agent-dock-mcp.exe",directory/L"app/agent-dock-mcp.exe");
        auto memory=std::make_shared<DockMemoryHost>();auto history=std::make_shared<DockHistoryHost>();
        VERIFY_IS_TRUE(memory->Start((source/L"src/agent-dock/memory-service/target/release").wstring(),(directory/L"memory").wstring()).ok());
        VERIFY_IS_TRUE(history->Start((source/L"src/agent-dock/history-service/target/release/history-service.exe").wstring(),(directory/L"history").wstring()).ok());
        auto sequence=std::make_shared<std::atomic<uint64_t>>(0);
        auto exchange=[history,sequence](const std::string& method,Json::Value params){Json::Value q;q["request_id"]=std::to_string(++*sequence);q["method"]=method;q["params"]=std::move(params);return history->Request(q);};
        auto user=memory->Bind("conpty-workspace",MemoryActor::User).channel;
        for(const auto& [scope,name,text]:std::vector<std::tuple<std::string,std::string,std::string>>{{"personal","MEMORY.md","NATIVE_PERSONAL_SUMMARY"},{"project","MEMORY.md","NATIVE_PROJECT_SUMMARY"},{"project","lesson.md","---\ndescription: NATIVE_TOPIC_INDEX\n---\nTOOLS_LESSON_BODY_PRIVATE"},{"project","adr/0001-fixture.md","---\ndescription: NATIVE_ADR_INDEX\nstatus: proposed\n---\nTOOLS_ADR_BODY_PRIVATE"}}){
            Json::Value q;q["id"]=name;q["method"]="memory.write";q["params"]["scope"]=scope;q["params"]["name"]=name;q["params"]["expected"]=0;q["params"]["content"]=text;VERIFY_IS_TRUE(memory->Call(user,q).response.isMember("result"));
        }
        Workspace workspace{L"conpty-workspace",L"fixture",(directory/L"workspace").wstring()};Client client{L"c",workspace.id,cli.wstring(),L"fixture",AgentKind::ClaudeCode};
        auto run=[&](const std::wstring& phase,bool enabled,const std::wstring& session,const std::wstring& pane,const std::optional<ResumeRequest>& resume,unsigned expectedTotal){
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
            [nativeReady,capturedReady](const CapturedEvent& event){
                // 原生 ID 来自宿主已验证的结构化消息，不能以预期 UUID 生成就绪凭证。
                DockLegacyTestLaunch::Write(nativeReady,event.nativeSessionId);
                if(event.historyEvent["role"]=="assistant")DockLegacyTestLaunch::Write(capturedReady,event.historyEvent["message_id"].asString());
            },
            {},[statusPath=directory/(phase+L"-status.txt")](const std::string& status){DockLegacyTestLaunch::Write(statusPath,status);},exchange);
        Json::Value config;config["executable"]=winrt::to_string(cli.wstring());config["installedSource"]=winrt::to_string(installedCli.wstring());config["cwd"]=winrt::to_string(workspace.path);config["home"]=winrt::to_string((directory/L"home").wstring());config["endpointFile"]=winrt::to_string(endpoint.wstring());config["nativeReadyFile"]=winrt::to_string(nativeReady.wstring());config["capturedReadyFile"]=winrt::to_string(capturedReady.wstring());config["resultFile"]=winrt::to_string(output.wstring());config["prompt"]="SYNTHETIC_CONPTY_"+winrt::to_string(phase);config["args"]=Json::Value{Json::arrayValue};for(const auto& arg:runtime->launch.args)config["args"].append(winrt::to_string(arg));
        Json::StreamWriterBuilder writer;writer["indentation"]="";const auto configPath=directory/(phase+L"-worker.json");DockLegacyTestLaunch::Write(configPath,Json::writeString(writer,config));
        const auto script=directory/(phase+L"-worker.ps1");const auto ps=DockLegacyTestLaunch::Ps;
        DockLegacyTestLaunch::Write(script,winrt::to_string(L"param([string]$EndpointFile,[string]$OutputFile)\r\nGet-ChildItem Env: | Where-Object { $_.Name -match '(?i)API.?KEY|TOKEN|SECRET|AUTH|PROXY|^NODE_OPTIONS$' } | ForEach-Object { Remove-Item -LiteralPath ('Env:'+$_.Name) }\r\n& "+ps(node)+L" "+ps((source/L"src/cascadia/ut_app/DockClaudeMemoryToolsWorker.mjs").wstring())+L" "+ps(configPath.wstring())+L"\r\nexit $LASTEXITCODE\r\n"));
        auto root=Launch(script,endpoint,output,false);VERIFY_IS_TRUE(static_cast<bool>(root));runtime->StartBroker(memory,"conpty-workspace",root.get());{std::ofstream file{endpoint};file<<winrt::to_string(runtime->_capturePipe);}
        const auto until=GetTickCount64()+120000;
        while(WaitForSingleObject(root.get(),20)==WAIT_TIMEOUT&&GetTickCount64()<until)runtime->_capture->Poll();
        VERIFY_ARE_EQUAL(DWORD{WAIT_OBJECT_0},WaitForSingleObject(root.get(),0));DWORD code{};GetExitCodeProcess(root.get(),&code);VERIFY_ARE_EQUAL(DWORD{0},code);
        VERIFY_IS_TRUE(runtime->_capture->FlushPending());
        Json::Value result;{std::ifstream file{output};file>>result;}VERIFY_IS_TRUE(result["nativeConpty"]==true);VERIFY_IS_TRUE(result["sourceSha256"]==result["copiedSha256"]);VERIFY_IS_TRUE(result["sourceUnchangedAfterRun"]==true);
        VERIFY_IS_FALSE(result.isMember("mockError"));
        VERIFY_IS_TRUE(result["pending"].asString().empty());
        VERIFY_ARE_EQUAL(Json::ArrayIndex{2},result["completedReads"].size());
        VERIFY_IS_TRUE(result["completedReads"][0]["name"]=="lesson.md");
        VERIFY_IS_TRUE(result["completedReads"][1]["name"]=="adr/0001-fixture.md");
        VERIFY_ARE_EQUAL(Json::ArrayIndex{2},result["issuedCalls"].size());
        for(Json::ArrayIndex i=0;i<2;++i){
            VERIFY_IS_TRUE(result["issuedCalls"][i]["input"]["scope"]=="project");
            VERIFY_IS_TRUE(result["issuedCalls"][i]["input"]["name"]==result["completedReads"][i]["name"]);
            VERIFY_IS_TRUE(result["issuedCalls"][i]["id"]==result["completedReads"][i]["tool_use_id"]);
            VERIFY_IS_TRUE(result["issuedCalls"][i]["name"]==result["completedReads"][i]["tool"]);
        }
        Json::Value mainRequests{Json::arrayValue};
        for(const auto& request:result["requests"]){
            VERIFY_IS_TRUE(request["readIndex"].isUInt());
            VERIFY_IS_TRUE(request["allowedReadCount"].isUInt());
            const auto allowed=request["allowedReadCount"].asUInt(),completed=request["readIndex"].asUInt();
            VERIFY_IS_TRUE(completed<=2u&&allowed>=completed&&allowed<=2u&&allowed<=completed+1u);
            if(allowed<1u)VERIFY_IS_TRUE(request["lesson"]==false);
            if(allowed<2u)VERIFY_IS_TRUE(request["adr"]==false);
            if(request["containsFixturePrompt"]==true&&request["requestType"]!="classifier")VERIFY_IS_TRUE(request["mainTurn"].asBool()!=request["titleRequest"].asBool());
            if(request["requestType"]=="classifier"){
                VERIFY_IS_TRUE(request["mainTurn"]==false&&request["titleRequest"]==false);
                VERIFY_IS_TRUE(request["classifierAction"]["scope"]=="project");
                const auto& action=request["classifierAction"];
                bool issued{};for(const auto& call:result["issuedCalls"])issued|=call["id"]==action["tool_use_id"]&&call["name"]==action["tool"]&&call["input"]["name"]==action["name"];
                VERIFY_IS_TRUE(issued);
                if(request["countTokens"]==false)VERIFY_IS_TRUE(request["classifierResponse"]=="<severity>0</severity>");
            }
            if(request["mainTurn"]==true&&request["countTokens"]==false)mainRequests.append(request);
        }
        VERIFY_ARE_EQUAL(Json::ArrayIndex{3},mainRequests.size());
        VERIFY_IS_TRUE(mainRequests[0]["personal"]==true&&mainRequests[0]["project"]==true&&mainRequests[0]["index"]==true&&mainRequests[0]["adrIndex"]==true);
        VERIFY_IS_TRUE(mainRequests[0]["lesson"]==false&&mainRequests[0]["adr"]==false);
        VERIFY_IS_TRUE(mainRequests[1]["lesson"]==true&&mainRequests[1]["adr"]==false);
        VERIFY_IS_TRUE(mainRequests[2]["lesson"]==true&&mainRequests[2]["adr"]==true);
        Json::Value query;query["session_id"]=winrt::to_string(session);const auto messages=exchange("messages",query).response["result"]["messages"];VERIFY_IS_TRUE(messages.size()>=static_cast<Json::ArrayIndex>(expectedTotal));
        std::string native;{std::ifstream file{nativeReady};file>>native;}VERIFY_ARE_EQUAL(size_t{36},native.size());
        VERIFY_IS_TRUE(native[8]=='-'&&native[13]=='-'&&native[18]=='-'&&native[23]=='-');
        VERIFY_ARE_EQUAL(winrt::to_string(runtime->nativeSessionId),native);
        if(resume)VERIFY_ARE_EQUAL(winrt::to_string(resume->nativeId),native);
        unsigned currentPane{};bool currentUser{},currentAssistant{};
        for(const auto& message:messages){VERIFY_IS_TRUE(message["native_session_id"]==native);VERIFY_IS_FALSE(message["message_id"].asString().empty());
            if(message["pane_id"]==winrt::to_string(pane)){++currentPane;currentUser|=message["role"]=="user"&&message["text"]==config["prompt"];currentAssistant|=message["role"]=="assistant"&&message["text"]=="CLAUDE_CONPTY_LOCAL_REPLY";}
        }
        VERIFY_IS_TRUE(currentPane>=2u);VERIFY_IS_TRUE(currentUser);VERIFY_IS_TRUE(currentAssistant);
        runtime->Stop();return std::wstring{winrt::to_hstring(native).c_str()};
        };
        run(L"tools",true,L"claude-tools-session",L"tools-pane",{},2);
        history->Stop();memory->Stop();WEX::Logging::Log::Comment((L"Claude ConPTY raw logs: "+directory.wstring()).c_str());
    }
};

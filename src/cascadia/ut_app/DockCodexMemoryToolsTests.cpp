#include "precomp.h"
#include "DockLegacyTestLaunch.h"
#include <tuple>
#include "../TerminalApp/DockAgentBroker.h"
#include "../TerminalApp/DockAgentLaunch.h"
#include <filesystem>
#include <fstream>
using namespace WEX::TestExecution;
class DockCodexMemoryToolsTests
{
    TEST_CLASS(DockCodexMemoryToolsTests);
    // 创建本夹具持有的隐藏 PowerShell 根进程。Args: script/endpoint/output/child: 启动参数。Returns: 根句柄。Raises: 无。
    static wil::unique_handle Launch(const std::filesystem::path& script, const std::filesystem::path& endpoint, const std::filesystem::path& output, bool child)
    {
        auto command = L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" + script.wstring() + L"\" -EndpointFile \"" + endpoint.wstring() + L"\" -OutputFile \"" + output.wstring() + L"\"" + (child ? L" -LaunchChild" : L"");
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info)) return {};
        CloseHandle(info.hThread);
        return wil::unique_handle{info.hProcess};
    }
    // 正常信任流程下，经真实 CLI 与 MCP bridge 按需读取两类项目笔记。Args: 无。Returns: 验收断言。Raises: 测试错误。
    TEST_METHOD(RealCodexReadsLessonAndAdrThroughMcp)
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
        const auto relay=directory/L"app/DockCodexMemoryStdioRelay.mjs";
        std::filesystem::copy_file(source/L"src/cascadia/ut_app/DockCodexMemoryStdioRelay.mjs",relay);
        auto memory=std::make_shared<DockMemoryHost>();auto history=std::make_shared<DockHistoryHost>();
        VERIFY_IS_TRUE(memory->Start((source/L"src/agent-dock/memory-service/target/release").wstring(),(directory/L"memory").wstring()).ok());
        VERIFY_IS_TRUE(history->Start((source/L"src/agent-dock/history-service/target/release/history-service.exe").wstring(),(directory/L"history").wstring()).ok());
        auto sequence=std::make_shared<std::atomic<uint64_t>>(0);
        auto exchange=[history,sequence](const std::string& method,Json::Value params){Json::Value q;q["request_id"]=std::to_string(++*sequence);q["method"]=method;q["params"]=std::move(params);return history->Request(q);};
        auto user=memory->Bind("conpty-workspace",MemoryActor::User).channel;
        for(const auto& [scope,name,text]:std::vector<std::tuple<std::string,std::string,std::string>>{{"personal","MEMORY.md","NATIVE_PERSONAL_SUMMARY"},{"project","MEMORY.md","NATIVE_PROJECT_SUMMARY"},{"project","lesson.md","---\ndescription: NATIVE_TOPIC_INDEX\n---\nTOOLS_LESSON_BODY_PRIVATE"},{"project","adr/0001-fixture.md","---\ndescription: NATIVE_ADR_INDEX\nstatus: proposed\n---\nTOOLS_ADR_BODY_PRIVATE"}}){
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
        // 仅本夹具替换 stdio 启动器；原 bridge 参数、EXE 与 Broker peer 身份保持。
        // Args: text: 固定 fixture 路径。Returns: TOML literal。Raises: 非法路径断言。
        const auto literal=[](const std::filesystem::path& text){const auto value=winrt::to_string(text.wstring());VERIFY_IS_TRUE(value.find_first_of("'\r\n")==std::string::npos);return "'"+value+"'";};
        unsigned relayCommands{},relayArguments{};
        for(auto& arg:config["args"]){
            const auto text=arg.asString();
            if(text.rfind("mcp_servers.agent_dock_memory.command=",0)==0){arg="mcp_servers.agent_dock_memory.command="+literal(std::filesystem::path{node});++relayCommands;}
            if(text.rfind("mcp_servers.agent_dock_memory.args=[",0)==0){
                const auto original=text.substr(text.find('[')+1);
                arg="mcp_servers.agent_dock_memory.args=["+literal(relay)+","+literal(directory/L"app/agent-dock-mcp.exe")+","+literal(directory/L"memory-wire")+","+original;++relayArguments;
            }
        }
        VERIFY_ARE_EQUAL(1u,relayCommands);VERIFY_ARE_EQUAL(1u,relayArguments);
        std::string relayEnvironment="mcp_servers.agent_dock_memory.env={";
        for(const auto* key:{"HOME","USERPROFILE","CODEX_HOME","APPDATA","LOCALAPPDATA","TEMP","TMP"})
        {if(relayEnvironment.back()!='{')relayEnvironment+=",";relayEnvironment+=std::string{key}+"="+literal(directory/L"home");}
        relayEnvironment+="}";config["args"].append("-c");config["args"].append(relayEnvironment);
        Json::StreamWriterBuilder writer;writer["indentation"]="";const auto configPath=directory/(phase+L"-worker.json");DockLegacyTestLaunch::Write(configPath,Json::writeString(writer,config));
        const auto script=directory/(phase+L"-worker.ps1");const auto ps=DockLegacyTestLaunch::Ps;
        DockLegacyTestLaunch::Write(script,winrt::to_string(L"param([string]$EndpointFile,[string]$OutputFile)\r\nGet-ChildItem Env: | Where-Object { $_.Name -match '(?i)API.?KEY|TOKEN|SECRET|AUTH|PROXY|NODE_OPTIONS' } | ForEach-Object { Remove-Item -LiteralPath ('Env:'+$_.Name) }\r\n& "+ps(node)+L" "+ps((source/L"src/cascadia/ut_app/DockCodexMemoryToolsWorker.mjs").wstring())+L" "+ps(configPath.wstring())+L"\r\nexit $LASTEXITCODE\r\n"));
        auto root=Launch(script,endpoint,output,false);VERIFY_IS_TRUE(static_cast<bool>(root));runtime->StartBroker(memory,"conpty-workspace",root.get());{std::ofstream file{endpoint};file<<winrt::to_string(runtime->_capturePipe);}
        const auto until=GetTickCount64()+120000;
        while(WaitForSingleObject(root.get(),20)==WAIT_TIMEOUT&&GetTickCount64()<until)runtime->_capture->Poll();
        VERIFY_ARE_EQUAL(DWORD{WAIT_OBJECT_0},WaitForSingleObject(root.get(),0));DWORD code{};GetExitCodeProcess(root.get(),&code);VERIFY_ARE_EQUAL(DWORD{0},code);
        VERIFY_IS_TRUE(runtime->_capture->FlushPending());
        Json::Value result;{std::ifstream file{output};file>>result;}VERIFY_IS_TRUE(result["nativeConpty"]==true);VERIFY_IS_TRUE(result["trustViaNativeUi"]==provision);VERIFY_IS_TRUE(result["sourceSha256"]==result["copiedSha256"]);VERIFY_IS_TRUE(result["sourceUnchangedAfterRun"]==true);
        VERIFY_IS_FALSE(result.isMember("mockError"));
        VERIFY_ARE_EQUAL(Json::ArrayIndex{2},result["completedReads"].size());
        VERIFY_IS_TRUE(result["completedReads"][0]["name"]=="lesson.md");
        VERIFY_IS_TRUE(result["completedReads"][1]["name"]=="adr/0001-fixture.md");
        VERIFY_ARE_EQUAL(Json::ArrayIndex{3},result["requests"].size());
        const auto& first=result["requests"][0];
        VERIFY_IS_TRUE(first["personal"]==true&&first["project"]==true&&first["index"]==true);
        VERIFY_IS_TRUE(first["lesson"]==false&&first["adr"]==false);
        VERIFY_IS_TRUE(result["requests"][1]["lesson"]==true&&result["requests"][1]["adr"]==false);
        VERIFY_IS_TRUE(result["requests"][2]["lesson"]==true&&result["requests"][2]["adr"]==true);
        Json::Value query;query["session_id"]=winrt::to_string(session);const auto messages=exchange("messages",query).response["result"]["messages"];VERIFY_IS_TRUE(messages.size()>=static_cast<Json::ArrayIndex>(expectedTotal));
        std::string native;{std::ifstream file{nativeReady};file>>native;}VERIFY_IS_FALSE(native.empty());
        if(resume)VERIFY_ARE_EQUAL(winrt::to_string(resume->nativeId),native);
        unsigned currentPane{};bool currentUser{},currentAssistant{};
        for(const auto& message:messages){VERIFY_IS_TRUE(message["native_session_id"]==native);VERIFY_IS_FALSE(message["message_id"].asString().empty());
            if(message["pane_id"]==winrt::to_string(pane)){++currentPane;currentUser|=message["role"]=="user"&&message["text"]==config["prompt"];currentAssistant|=message["role"]=="assistant"&&message["text"]=="CONPTY_LOCAL_REPLY";}
        }
        VERIFY_IS_TRUE(currentPane>=2u);VERIFY_IS_TRUE(currentUser);VERIFY_IS_TRUE(currentAssistant);
        runtime->Stop();return std::wstring{winrt::to_hstring(native).c_str()};
        };
        const auto initial=run(L"on",true,true,L"conpty-session",L"on-pane",{},2);
        history->Stop();memory->Stop();WEX::Logging::Log::Comment((L"Codex ConPTY raw logs: "+directory.wstring()).c_str());
    }
};

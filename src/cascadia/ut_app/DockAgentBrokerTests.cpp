#include "precomp.h"
#include <tuple>
#include "../TerminalApp/DockAgentBroker.h"
#include "../TerminalApp/DockAgentLaunch.h"
#include <filesystem>
#include <fstream>
using namespace WEX::TestExecution;
class DockAgentBrokerTests
{
    TEST_CLASS(DockAgentBrokerTests);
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
        const auto cli = std::filesystem::path{roaming} / L"npm/node_modules/@anthropic-ai/claude-code/bin/claude.exe";
        if (!roamingLength || roamingLength >= ARRAYSIZE(roaming) || !std::filesystem::is_regular_file(cli))
        {
            WEX::Logging::Log::Result(WEX::Logging::TestResults::Skipped,L"未安装正式 Claude CLI，真实 source 验证需单独运行");
            return;
        }
        const auto directory = std::filesystem::temp_directory_path() / (L"real-claude-source-" + std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(directory / L"app/adapters");
        std::filesystem::create_directory(directory / L"memory");
        auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(directory); });
        std::filesystem::copy(source / L"src/agent-dock/adapters/claude-code", directory / L"app/adapters/claude-code", std::filesystem::copy_options::recursive);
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
        agent_dock::DockAgentLaunch::Write(mockScript, winrt::to_string(L"param([string]$EndpointFile,[string]$OutputFile)\r\n& " + agent_dock::DockAgentLaunch::Ps(node) + L" " +
            agent_dock::DockAgentLaunch::Ps((source / L"src/cascadia/ut_app/DockClaudeMockProvider.cjs").wstring()) + L" " + agent_dock::DockAgentLaunch::Ps(portFile.wstring()) + L" " + agent_dock::DockAgentLaunch::Ps(seenFile.wstring())));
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
            auto runtime = agent_dock::DockAgentLaunch::Prepare(client,workspace,directory/L"app",directory/(enabled?L"on":L"off"));
            runtime->ConfigureCapture(client,workspace,enabled?L"on-session":L"off-session",L"pane",{},{},[](const std::string& status){WEX::Logging::Log::Comment(winrt::to_hstring(status).c_str());},exchange);
            const auto privatePlugin = std::filesystem::path{runtime->launch.args[3]};
            const auto endpoint=directory/(enabled?L"on.pipe":L"off.pipe"), output=directory/(enabled?L"on.txt":L"off.txt");
            const auto script=directory/(enabled?L"on.ps1":L"off.ps1");
            const auto ps=agent_dock::DockAgentLaunch::Ps;
            std::wstring body=L"param([string]$EndpointFile,[string]$OutputFile)\r\n$ErrorActionPreference='Stop'\r\n";
            body+=L"while (!(Test-Path -LiteralPath $EndpointFile)) { Start-Sleep -Milliseconds 25 }\r\n";
            body+=L"$env:AGENT_DOCK_EVENT_PIPE=[IO.File]::ReadAllText($EndpointFile)\r\n";
            body+=L"$env:USERPROFILE="+ps((directory/(enabled?L"home-on":L"home-off")).wstring())+L"\r\n$env:CLAUDE_CONFIG_DIR=$env:USERPROFILE+'\\config'\r\n";
            body+=std::wstring{L"$env:ANTHROPIC_API_KEY='fixture-local-only'\r\n$env:ANTHROPIC_BASE_URL='http://127.0.0.1:"}+winrt::to_hstring(port).c_str()+L"'\r\n";
            body+=L"$env:CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC='1'\r\n$env:DISABLE_AUTOUPDATER='1'\r\n";
            body+=L"Remove-Item Env:ANTHROPIC_AUTH_TOKEN,Env:CLAUDE_CODE_OAUTH_TOKEN,Env:CLAUDE_CODE_USE_BEDROCK,Env:CLAUDE_CODE_USE_VERTEX -ErrorAction SilentlyContinue\r\n";
            std::wstring arguments;
            for(const auto& arg : std::vector<std::wstring>{L"-p",L"Synthetic opening probe",L"--plugin-dir",privatePlugin.wstring(),L"--session-id",runtime->nativeSessionId,
                L"--setting-sources",L"",L"--strict-mcp-config",L"--mcp-config",L"{\"mcpServers\":{}}",L"--tools",L""})
                arguments+=L" "+agent_dock::DockAgentLaunch::Quote(arg);
            body+=L"$p=New-Object System.Diagnostics.ProcessStartInfo\r\n$p.UseShellExecute=$false\r\n$p.RedirectStandardOutput=$true\r\n$p.CreateNoWindow=$true\r\n";
            body+=L"$p.FileName="+ps(cli.wstring())+L"\r\n$p.Arguments="+ps(arguments)+L"\r\n$p.WorkingDirectory="+ps(directory.wstring())+L"\r\n";
            body+=L"$child=[Diagnostics.Process]::Start($p)\r\n[IO.File]::WriteAllText($OutputFile,$child.StandardOutput.ReadToEnd())\r\n$child.WaitForExit()\r\nexit $child.ExitCode\r\n";
            agent_dock::DockAgentLaunch::Write(script,winrt::to_string(body));
            auto root=Launch(script,endpoint,output,false); VERIFY_IS_TRUE(static_cast<bool>(root));
            runtime->StartBroker(host,"native-opening-project",root.get());
            {std::ofstream file{endpoint};file<<winrt::to_string(runtime->_capturePipe);}
            VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0),WaitForSingleObject(root.get(),15000));
            DWORD code{}; VERIFY_IS_TRUE(GetExitCodeProcess(root.get(),&code)); VERIFY_ARE_EQUAL(DWORD{0},code);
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
    // 独立 source 端点不依赖 MemoryHost，仍由真实根/后代内核 PID 授权。
    // Args: 无。 Returns: 断言结果。 Raises: 测试断言或文件系统错误。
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

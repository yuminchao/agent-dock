#include "precomp.h"
#include "../TerminalApp/DockAgentBootstrap.h"
#include <filesystem>
#include <fstream>
#include <json/json.h>
using namespace agent_dock;
namespace TerminalAppLocalTests
{
    class NativeBootstrapTests
    {
        TEST_CLASS(NativeBootstrapTests);
        TEST_METHOD(PortableEnvironmentRemovesOnlyOwnedResourcesAndMemory)
        {
            const auto clean=BootstrapEnvironment(L"C:/工具 空格/Terminal",{
                L"NODE_OPTIONS=--trace-warnings --import=\"file:///C:/%E5%B7%A5%E5%85%B7%20%E7%A9%BA%E6%A0%BC/TERMINAL/adapters/dsh/runtime-merge.mjs\" --require C:/User/agent-dock-plugin.cjs",
                L"NODE_PATH=C:/工具 空格/Terminal/adapters;C:/User/agent-dock-modules",
                L"OPENCODE_CONFIG_CONTENT={\"model\":\"keep-model\",\"plugin\":[\"file:///C:/%E5%B7%A5%E5%85%B7%20%E7%A9%BA%E6%A0%BC/TERMINAL/adapters/opencode/plugin.mjs\",\"C:/User/agent-dock-plugin.mjs\",\"file:///C:/Other/adapters/opencode/plugin.mjs\"],\"mcp\":{\"agent_dock_memory\":{\"command\":[\"old\",\"--pipe\",\"old-pipe\",\"--host-pid\",\"123\"]},\"user\":{\"command\":[\"keep\"]}}}",
                L"AGENT_DOCK_EVENT_PIPE=old-pipe"});
            std::map<std::wstring,std::wstring> env;
            for(auto item=clean.data();*item;item+=wcslen(item)+1){const std::wstring entry{item};const auto equals=entry.find(L'=');env[entry.substr(0,equals)]=entry.substr(equals+1);}
            Json::Value config;std::istringstream json{winrt::to_string(env.at(L"OPENCODE_CONFIG_CONTENT"))};json>>config;
            VERIFY_IS_FALSE(config["mcp"].isMember("agent_dock_memory"));
            VERIFY_ARE_EQUAL(std::string{"keep-model"},config["model"].asString());
            VERIFY_ARE_EQUAL(Json::ArrayIndex{2},config["plugin"].size());
            VERIFY_ARE_EQUAL(std::string{"C:/User/agent-dock-plugin.mjs"},config["plugin"][0].asString());
            VERIFY_ARE_EQUAL(std::wstring{L"--trace-warnings --require C:/User/agent-dock-plugin.cjs"},env.at(L"NODE_OPTIONS"));
            VERIFY_ARE_EQUAL(std::wstring{L"C:/User/agent-dock-modules"},env.at(L"NODE_PATH"));
            VERIFY_IS_FALSE(env.contains(L"AGENT_DOCK_EVENT_PIPE"));
        }
        TEST_METHOD(RealChildReceivesCleanPortableJsoncEnvironment)
        {
            wchar_t runtime[32768]{},windows[MAX_PATH]{};
            VERIFY_IS_TRUE(GetEnvironmentVariableW(L"AGENT_DOCK_CLI_TEST_RUNTIME",runtime,32768)>0);
            VERIFY_IS_TRUE(GetWindowsDirectoryW(windows,MAX_PATH)>0);
            const std::wstring root{runtime};
            const std::vector<std::wstring> inherited{
                L"NODE_OPTIONS=--trace-warnings --import \"c:\\TOOLS\\TERMINAL\\adapters\\dsh\\runtime-merge.mjs\"",
                L"OPENCODE_CONFIG_CONTENT={/*user comment*/\"model\":\"keep\",\"plugin\":[\"C:/TOOLS/TERMINAL/adapters/opencode/plugin.mjs\",\"agent-dock-user-plugin\",],\"mcp\":{\"agent_dock_memory\":{\"command\":[\"old\",\"--pipe\",\"old-pipe\",\"--host-pid\",\"123\",]},\"user\":{\"enabled\":true},},}",
                L"AGENT_DOCK_EVENT_PIPE=old-pipe",L"USER_OPTION=preserved",std::wstring{L"SystemRoot="}+windows};
            auto environment=BootstrapEnvironment(L"C:/Tools/Terminal",inherited);
            CliProcessRequest request{root+L"/runtime/node/node.exe",root+L"/cli-runtime/tests/fixtures/bootstrap-env.mjs",root,{},5000};
            request.environment=environment;
            const auto process=RunCliProcess(request,{});
            if(process.exitCode)WEX::Logging::Log::Comment(winrt::to_hstring(process.standardError).c_str());
            VERIFY_IS_TRUE(process.started);VERIFY_ARE_EQUAL(uint32_t{0},process.exitCode);
            Json::Value result;std::istringstream input{process.standardOutput};input>>result;
            VERIFY_ARE_EQUAL(std::string{"--trace-warnings"},result["options"].asString());
            VERIFY_IS_TRUE(result["capture"].isNull());
            VERIFY_ARE_EQUAL(std::string{"preserved"},result["user"].asString());
            VERIFY_ARE_EQUAL(std::string{"keep"},result["config"]["model"].asString());
            VERIFY_ARE_EQUAL(Json::ArrayIndex{1},result["config"]["plugin"].size());
            VERIFY_ARE_EQUAL(std::string{"agent-dock-user-plugin"},result["config"]["plugin"][0].asString());
            VERIFY_IS_FALSE(result["config"]["mcp"].isMember("agent_dock_memory"));
            VERIFY_IS_TRUE(result["config"]["mcp"]["user"]["enabled"].asBool());
            VERIFY_ARE_EQUAL(std::wstring{L"AGENT_DOCK_EVENT_PIPE=old-pipe"},inherited[2]);
        }
        TEST_METHOD(RelocatedPortableResourcesUseVerifiedOwnership)
        {
            wchar_t runtime[32768]{},temp[MAX_PATH]{};VERIFY_IS_TRUE(GetEnvironmentVariableW(L"AGENT_DOCK_CLI_TEST_RUNTIME",runtime,32768)>0);VERIFY_IS_TRUE(GetTempPathW(MAX_PATH,temp)>0);
            GUID guid{};VERIFY_SUCCEEDED(CoCreateGuid(&guid));wchar_t name[40]{};StringFromGUID2(guid,name,40);
            const auto root=std::filesystem::path(temp)/name,current=root/L"新 Terminal",previous=root/L"旧 Terminal",third=root/L"User";
            const auto cleanup=wil::scope_exit([&]{std::error_code error;std::filesystem::remove_all(root,error);});
            for(const auto relative:{L"adapters/opencode/plugin.mjs",L"adapters/dsh/runtime-merge.mjs"})for(const auto& dir:{current,previous}) {
                std::filesystem::create_directories((dir/relative).parent_path());
                std::filesystem::copy_file(std::filesystem::path(runtime)/relative,dir/relative);
            }
            const auto user=third/L"adapters/opencode/plugin.mjs";std::filesystem::create_directories(user.parent_path());
            {std::ofstream stream{user};stream<<"// user agent-dock plugin, not an owned resource\n";}
            Json::Value config;config["plugin"]=Json::Value{Json::arrayValue};
            config["plugin"].append(winrt::to_string((previous/L"adapters/opencode/plugin.mjs").wstring()));config["plugin"].append(winrt::to_string(user.wstring()));
            Json::StreamWriterBuilder writer;writer["indentation"]="";
            const auto clean=BootstrapEnvironment(current.wstring(),{L"NODE_OPTIONS=--trace-warnings --import=\""+(previous/L"adapters/dsh/runtime-merge.mjs").wstring()+L"\"",L"NODE_PATH="+(previous/L"adapters").wstring(),L"OPENCODE_CONFIG_CONTENT="+std::wstring{winrt::to_hstring(Json::writeString(writer,config))}});
            std::map<std::wstring,std::wstring> env;for(auto item=clean.data();*item;item+=wcslen(item)+1){const std::wstring entry{item};const auto equals=entry.find(L'=');env[entry.substr(0,equals)]=entry.substr(equals+1);}
            VERIFY_ARE_EQUAL(std::wstring{L"--trace-warnings"},env.at(L"NODE_OPTIONS"));VERIFY_IS_FALSE(env.contains(L"NODE_PATH"));
            Json::Value result;std::istringstream json{winrt::to_string(env.at(L"OPENCODE_CONFIG_CONTENT"))};json>>result;
            VERIFY_ARE_EQUAL(Json::ArrayIndex{1},result["plugin"].size());VERIFY_ARE_EQUAL(winrt::to_string(user.wstring()),result["plugin"][0].asString());
        }
        TEST_METHOD(RealScriptPrivateProbeResultAndAtomicRecord)
        {
            wchar_t runtime[32768]{},temp[MAX_PATH]{};
            VERIFY_IS_TRUE(GetEnvironmentVariableW(L"AGENT_DOCK_CLI_TEST_RUNTIME",runtime,32768)>0);
            VERIFY_IS_TRUE(GetTempPathW(MAX_PATH,temp)>0);
            GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid)); wchar_t name[40]{}; StringFromGUID2(guid,name,40);
            const auto parent=std::filesystem::path(temp)/name;
            const auto cleanup=wil::scope_exit([&]{std::error_code error;std::filesystem::remove_all(parent,error);});
            BootstrapView view; view.id=L"real-bootstrap";view.generation=3;view.client={AgentKind::Codex,(parent/L"missing.exe").wstring()};
            view.sources.push_back({{L"source",{L"workspace",{},{}},42}});
            const auto execution=PrepareBootstrapExecution(view,runtime,parent.wstring(),L"probe",{});
            VERIFY_IS_TRUE(std::filesystem::is_regular_file(execution.requestFile));
            CliProcessRequest request{execution.nodePath,execution.scriptPath,runtime,execution.requestJson,10000}; request.environment=execution.environment;
            const auto process=RunCliProcess(request,{});
            VERIFY_IS_TRUE(process.started); VERIFY_ARE_EQUAL(uint32_t{0},process.exitCode);
            VERIFY_IS_TRUE(process.standardOutput.find("\"owner\"")==std::string::npos);
            Json::Value result; std::istringstream resultStream{ReadBootstrapResult(execution)}; resultStream>>result;
            VERIFY_IS_FALSE(result["ok"].asBool());
            VERIFY_ARE_EQUAL(std::string{"ClientNotFound"},result["error"]["code"].asString());
            VERIFY_IS_TRUE(CleanupBootstrapExecution(execution));
            VERIFY_IS_FALSE(std::filesystem::exists(execution.privateDirectory));
            view.probe.version=L"test-version";
            const auto record=parent/L"records"/L"codex.json";
            SaveBootstrapRecord(view,record.wstring());
            Json::Value saved; std::ifstream stream{record};stream>>saved;stream.close();
            VERIFY_ARE_EQUAL(std::string{"test-version"},saved["version"].asString());
            VERIFY_IS_FALSE(saved.isMember("session"));
            VERIFY_ARE_EQUAL(size_t{1},static_cast<size_t>(std::distance(std::filesystem::directory_iterator(record.parent_path()),std::filesystem::directory_iterator{})));
        }
        TEST_METHOD(KnownRecordRequiresIntegrityIdentityAndFreshProbe)
        {
            const auto root=std::filesystem::temp_directory_path()/(L"known-bootstrap-"+std::to_wstring(GetTickCount64()));std::filesystem::create_directories(root);
            const auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});const auto file=root/L"records/2.json";
            const auto entry=(root/L"client.exe").wstring();BootstrapView view;view.client={AgentKind::OpenCode,entry};
            view.sources.push_back({{L"source",{L"A",{},{}},1},false,false,entry});view.probe={true,entry,entry,L"1.19.5",{true,true,true,true,true,true},{}};
            SaveBootstrapRecord(view,file.wstring());auto record=LoadBootstrapRecord(file.wstring(),AgentKind::OpenCode,entry);VERIFY_IS_TRUE(record.has_value());
            if(record){VERIFY_IS_TRUE(MatchesBootstrapRecord(*record,view.probe));auto changed=view.probe;changed.version=L"1.20.0";VERIFY_IS_FALSE(MatchesBootstrapRecord(*record,changed));changed=view.probe;changed.ok=false;VERIFY_IS_FALSE(MatchesBootstrapRecord(*record,changed));changed=view.probe;changed.resolvedExecutable=L"other.exe";VERIFY_IS_FALSE(MatchesBootstrapRecord(*record,changed));}
            VERIFY_IS_FALSE(LoadBootstrapRecord(file.wstring(),AgentKind::Codex,entry).has_value());VERIFY_IS_FALSE(LoadBootstrapRecord(file.wstring(),AgentKind::OpenCode,L"changed.exe").has_value());
            Json::Value original;{std::ifstream input{file};input>>original;}
            for(const auto* field:{"version","configuredPath","resolvedExecutable","strategy"}){auto tampered=original;tampered[field]="tampered";{std::ofstream output{file};output<<tampered;}VERIFY_IS_FALSE(LoadBootstrapRecord(file.wstring(),AgentKind::OpenCode,entry).has_value());}
            auto old=original;old["schemaVersion"]=1;{std::ofstream output{file};output<<old;}VERIFY_IS_FALSE(LoadBootstrapRecord(file.wstring(),AgentKind::OpenCode,entry).has_value());
            {std::ofstream output{file};output<<"{ broken";}VERIFY_IS_FALSE(LoadBootstrapRecord(file.wstring(),AgentKind::OpenCode,entry).has_value());
            SaveBootstrapRecord(view,file.wstring());VERIFY_IS_TRUE(LoadBootstrapRecord(file.wstring(),AgentKind::OpenCode,entry).has_value());
        }
        struct Rig
        {
            std::vector<std::function<void(ProbeReply)>> probes;
            std::vector<ClientRequest> requests;
            std::vector<SessionCommand> commands;
            std::function<void(BootstrapInstallReply)> installed;
            CancelToken installCancel;
            bool sourceAlive{true};
            BootstrapPorts Ports()
            {
                BootstrapPorts p;
                p.probe = [this](auto view, auto, auto done) { requests.push_back(view.client); probes.push_back(done); };
                p.plan = [](auto, auto, auto done) { InstallationReply r; r.ok=true; r.launchPlanId=L"hash"; r.strategy=InstallationStrategy{L"fixed",L"https://official.example/",L"user",{},{{L"npm",L"fixed",{L"install",L"-g",L"fixed@1"}}}}; done(r); };
                p.install = [this](auto, auto token, auto done) { installCancel=token; installed=done; };
                p.sourceExists = [this](const auto&) { return sourceAlive; };
                p.submit = [this](auto command) { commands.push_back(command); };
                return p;
            }
            static ProbeReply Missing(const wchar_t* code=L"ClientNotFound") { ProbeReply r; r.error=OperationError{code,L"probe",code,false}; return r; }
            static ProbeReply Ready() { ProbeReply r; r.ok=true; r.capabilities.newSession=true; r.capabilities.resumeExact=true; return r; }
            static OperationContext Source(const wchar_t* id,uint64_t window=1) { return {id,{L"workspace",{},{}},window}; }
        };
        TEST_METHOD(InstallerZeroRequiresNewProbeAndRejectsOldGeneration)
        {
            Rig rig; DockAgentBootstrap b{rig.Ports()};
            const auto id=b.BeginAdd(Rig::Source(L"a"),AgentKind::Codex,{});
            rig.probes[0](Rig::Missing());
            auto v=*b.Read(id);
            VERIFY_IS_FALSE(b.ConfirmInstall(id,L"forged",v.generation));
            VERIFY_IS_FALSE(b.ConfirmInstall(id,L"hash",v.generation+1));
            VERIFY_IS_TRUE(b.ConfirmInstall(id,L"hash",v.generation));
            rig.installed({true,L"user-prefix/codex.cmd",{}});
            VERIFY_ARE_EQUAL(size_t{2},rig.probes.size());
            VERIFY_ARE_EQUAL(std::wstring{L"user-prefix/codex.cmd"},rig.requests.back().configuredPath);
            rig.probes[0](Rig::Ready());
            VERIFY_IS_TRUE(b.Read(id)->phase == BootstrapPhase::Probing);
            rig.probes[1](Rig::Missing(L"ProbeFailed"));
            VERIFY_IS_TRUE(b.Read(id)->phase == BootstrapPhase::Failed);
            VERIFY_IS_FALSE(b.CompleteAdd(id,b.Read(id)->generation,L"a"));
            VERIFY_IS_TRUE(rig.commands.empty());
        }
        TEST_METHOD(SourceReplayRejectsChangedEntryButAcceptsOriginalAfterInstall)
        {
            Rig rig; DockAgentBootstrap b{rig.Ports()};const auto source=Rig::Source(L"same-operation");
            const auto id=b.BeginAdd(source,AgentKind::Codex,L"old-entry");
            bool rejected=false;try{b.BeginAdd(source,AgentKind::Codex,L"new-entry");}catch(const std::invalid_argument&){rejected=true;}
            VERIFY_IS_TRUE(rejected);
            VERIFY_ARE_EQUAL(size_t{1},rig.probes.size());
            rig.probes[0](Rig::Missing());VERIFY_IS_TRUE(b.ConfirmInstall(id,L"hash",b.Read(id)->generation));
            rig.installed({true,L"user-prefix/codex.cmd",{}});
            VERIFY_ARE_EQUAL(id,b.BeginAdd(source,AgentKind::Codex,L"old-entry"));
            rejected=false;try{b.BeginAdd(source,AgentKind::Codex,L"user-prefix/codex.cmd");}catch(const std::invalid_argument&){rejected=true;}
            VERIFY_IS_TRUE(rejected);
            rig.probes.back()(Rig::Ready());
            VERIFY_IS_TRUE(b.CompleteAdd(id,b.Read(id)->generation,L"same-operation"));
            VERIFY_ARE_EQUAL(std::wstring{L"user-prefix/codex.cmd"},rig.commands.back().registration->configuredClientPath);
        }
        TEST_METHOD(TwoWindowsKeepIndependentCancellationAndDeletedSourceCannotSubmit)
        {
            Rig rig; DockAgentBootstrap b{rig.Ports()};
            const auto id=b.BeginAdd(Rig::Source(L"a"),AgentKind::Codex,{});
            VERIFY_ARE_EQUAL(id,b.BeginAdd(Rig::Source(L"b",2),AgentKind::Codex,{}));
            VERIFY_ARE_EQUAL(size_t{1},rig.probes.size());
            rig.probes[0](Rig::Missing());
            VERIFY_IS_TRUE(b.ConfirmInstall(id,L"hash",b.Read(id)->generation));
            b.Cancel(id,L"a"); VERIFY_IS_FALSE(rig.installCancel.IsCancelled());
            b.Cancel(id,L"b"); VERIFY_IS_TRUE(rig.installCancel.IsCancelled());
            rig.installed({true,L"late",{}});
            VERIFY_IS_TRUE(b.Read(id)->phase == BootstrapPhase::Cancelled);
            const auto next=b.BeginAdd(Rig::Source(L"c"),AgentKind::Codex,{});
            rig.probes.back()(Rig::Ready()); rig.sourceAlive=false;
            VERIFY_IS_FALSE(b.CompleteAdd(next,b.Read(next)->generation,L"c"));
            VERIFY_IS_TRUE(rig.commands.empty());
        }
        TEST_METHOD(RuntimeAndUnsupportedEntryNeverOfferInstall)
        {
            for(const auto code : {L"RuntimeUnavailable",L"RuntimeResourceMissing",L"Timeout",L"UnsupportedClientEntry",L"ProbeFailed"}) {
                Rig rig; DockAgentBootstrap b{rig.Ports()};
                const auto id=b.BeginAdd(Rig::Source(L"a"),AgentKind::Codex,{});
                rig.probes[0](Rig::Missing(code));
                VERIFY_IS_TRUE(b.Read(id)->phase == BootstrapPhase::Failed);
                VERIFY_IS_FALSE(b.Read(id)->installation.has_value());
                VERIFY_ARE_EQUAL(std::wstring{code},b.Read(id)->probe.error->code);
            }
        }
        TEST_METHOD(InstalledClientMissingNewSessionCapabilityDoesNotOfferInstall)
        {
            Rig rig; DockAgentBootstrap b{rig.Ports()};
            const auto id=b.BeginAdd(Rig::Source(L"a"),AgentKind::Codex,{});
            ProbeReply reply; reply.ok=true; reply.version=L"9.99.0";
            rig.probes[0](reply);
            VERIFY_IS_TRUE(b.Read(id)->phase == BootstrapPhase::Failed);
            VERIFY_IS_FALSE(b.Read(id)->installation.has_value());
            VERIFY_ARE_EQUAL(std::wstring{L"UnsupportedCapability"},b.Read(id)->probe.error->code);
            VERIFY_ARE_EQUAL(std::wstring{L"9.99.0"},b.Read(id)->probe.version);
            VERIFY_IS_TRUE(rig.commands.empty());
        }
        TEST_METHOD(InstalledSubmitsOnceWithFrozenSource)
        {
            std::vector<SessionCommand> submitted;
            BootstrapPorts ports;
            ports.probe = [](auto, auto, auto done) { auto r=Rig::Ready(); r.version = L"1"; r.capabilities.resumeExact=false; done(r); };
            ports.plan = [](auto, auto, auto) {};
            ports.install = [](auto, auto, auto) {};
            ports.sourceExists = [](const auto&) { return true; };
            ports.submit = [&](auto command) { submitted.push_back(command); };
            DockAgentBootstrap bootstrap{ports};
            const auto id = bootstrap.BeginAdd({L"add", {L"workspace", {}, {}}, 42}, AgentKind::Codex, L"codex");
            const auto view = bootstrap.Read(id);
            VERIFY_IS_TRUE(view.has_value());
            VERIFY_IS_TRUE(view->phase == BootstrapPhase::Ready);
            VERIFY_IS_TRUE(bootstrap.CompleteAdd(id, view->generation, L"add"));
            VERIFY_IS_FALSE(bootstrap.CompleteAdd(id, view->generation, L"add"));
            VERIFY_ARE_EQUAL(size_t{1}, submitted.size());
            VERIFY_ARE_EQUAL(std::wstring{L"workspace"}, submitted[0].context.target.workspaceId);
            VERIFY_IS_TRUE(submitted[0].context.target.appSessionId.empty());
            VERIFY_ARE_EQUAL(uint64_t{42}, submitted[0].context.originWindowId);
        }
    };
}

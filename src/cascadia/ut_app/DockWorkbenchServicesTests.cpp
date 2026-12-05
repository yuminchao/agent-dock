#include "precomp.h"
#include "../TerminalApp/DockWorkbenchServices.h"
#include "../TerminalApp/DockAgentPolicy.h"
#include "../TerminalApp/DockBootstrapResult.h"
#include <deque>
using namespace agent_dock;
class DockWorkbenchServicesTests
{
    TEST_CLASS(DockWorkbenchServicesTests);
    TEST_METHOD(DefaultSchedulerKeepsRunningFocusIndependentOfBlockedCatalog)
    {
        wchar_t runtime[32768]{};VERIFY_IS_TRUE(GetEnvironmentVariableW(L"AGENT_DOCK_CLI_TEST_RUNTIME",runtime,ARRAYSIZE(runtime))>0);
        const auto root=std::filesystem::temp_directory_path()/(L"default-catalog-"+std::to_wstring(GetTickCount64()));std::filesystem::create_directories(root/L"runtime/node");std::filesystem::create_directories(root/L"private");
        std::filesystem::copy_file(std::filesystem::path{runtime}/L"runtime/node/node.exe",root/L"runtime/node/node.exe");std::filesystem::copy(std::filesystem::path{runtime}/L"cli-runtime",root/L"cli-runtime",std::filesystem::copy_options::recursive);
        {std::ofstream output{root/L"cli-runtime/driver.mjs"};output<<R"JS(import fs from 'node:fs/promises';import {setTimeout as delay} from 'node:timers/promises';import {createOwnedPlan,cleanupOwnedPlan} from './common/resources.mjs';const chunks=[];for await(const c of process.stdin)chunks.push(c);const r=JSON.parse(Buffer.concat(chunks));await fs.appendFile('operations.log',r.operation+'\n');const envelope={protocolVersion:1,requestId:r.requestId,operation:r.operation,scope:r.scope,instance:r.instance,session:r.session};let result;
if(r.operation==='list-sessions'){const mode=await fs.readFile('mode.txt','utf8').catch(()=>'startup');if(mode!=='startup'){await fs.writeFile('list-entered',mode);while(!(await fs.stat('release-list').then(()=>true,()=>false)))await delay(10);}result={entries:mode==='startup'?[]:[{nativeId:mode,title:mode,projectPath:r.scope.projectPath,isSubagent:false}],complete:true,sourceRevision:mode,errors:[]};}
else if(r.operation==='prepare-new'){const plan=await createOwnedPlan(r,{configuredPath:r.client.configuredPath,resolvedExecutable:process.execPath,version:'fixture',argv:['-e','setInterval(()=>{},1000)'],cwd:r.scope.projectPath,mode:'new',allowedEnvironmentChanges:{}});result={launchPlanId:plan.launchPlanId,configuredPath:r.client.configuredPath,resolvedExecutable:process.execPath,version:'fixture'};}
else if(r.operation==='cleanup-plan'){await cleanupOwnedPlan(r);result={};}else throw Error(r.operation);process.stdout.write(JSON.stringify({...envelope,ok:true,result}));
)JS";}
        DockStore seed{(root/L"private/workbench.json").wstring()};auto project=seed.AddWorkspace(root.wstring(),L"项目");auto client=seed.AddClient({{},project.id,(root/L"runtime/node/node.exe").wstring(),{},AgentKind::Codex});seed.Save();
        std::shared_ptr<DockWorkbenchServices> service;std::shared_ptr<WorkbenchSubscription> subscription;
        auto cleanup=wil::scope_exit([&]{{std::ofstream release{root/L"release-list"};release<<"release";}subscription.reset();service.reset();for(int attempt=0;attempt<100;++attempt){std::error_code error;std::filesystem::remove_all(root,error);if(!error)break;Sleep(20);}});
        // 不注入调度器，实际使用生产默认控制/CLI线程与真实Node子进程。
        service=DockWorkbenchServices::Create({root.wstring(),(root/L"private").wstring()});
        // 后台回调保留独立观察状态；即使断言失败，窗口/队列清理也不访问已销毁的栈变量。
        struct Observation {std::atomic<size_t> opens{},focuses{},created{};std::atomic<bool> createFailed{},refreshed{},activated{},superseded{},latest{};std::mutex gate;WorkbenchSnapshot snapshot;std::vector<SessionKey> keys;};
        const auto observation=std::make_shared<Observation>();auto& opens=observation->opens;auto& focuses=observation->focuses;auto& created=observation->created;auto& createFailed=observation->createFailed;
        auto& snapshotGate=observation->gate;auto& snapshot=observation->snapshot;auto& keys=observation->keys;
        auto& refreshed=observation->refreshed;auto& activated=observation->activated;auto& superseded=observation->superseded;auto& latest=observation->latest;
        auto endpoint=std::make_shared<DockPageTerminalBackend::Endpoint>();endpoint->dispatch=[](auto action){action();return true;};
        endpoint->open=[&,observation](auto request,auto,auto,auto done){auto identity=std::make_shared<PageTerminalIdentity>();identity->contentId=++opens;identity->instance=request.instance;identity->purpose=TerminalPurpose::AgentSession;done(NativeTerminal{std::to_wstring(identity->contentId),identity});};
        endpoint->focus=[&,observation](auto,auto done){++focuses;done(true);};endpoint->close=[](auto,auto done){done(true);};service->Router()->Register(1,endpoint);
        subscription=service->Subscribe(1,[](auto action){action();},[&,observation](auto view){std::lock_guard lock{snapshotGate};snapshot=std::move(view);});
        const auto wait=[](auto predicate,DWORD timeout=10000){const auto end=GetTickCount64()+timeout;while(!predicate()&&GetTickCount64()<end)Sleep(5);return predicate();};
        VERIFY_IS_TRUE(wait([&]{std::lock_guard lock{snapshotGate};return snapshot.modelPhase==WorkbenchModelPhase::Ready && !snapshot.workspaces.empty();}));
        const auto complete=[&,observation](OperationResult result){{std::lock_guard lock{snapshotGate};if(result.ok)keys.push_back(result.context.target);else createFailed.store(true);}++created;};
        service->CreateSession({project.id,client.id,{}},1,L"run-A",complete);VERIFY_IS_TRUE(wait([&]{return created.load()==1;}));
        service->CreateSession({project.id,client.id,{}},1,L"run-B",complete);VERIFY_IS_TRUE(wait([&]{return created.load()==2;}));VERIFY_IS_FALSE(createFailed.load());VERIFY_ARE_EQUAL(size_t{2},opens.load());
        SessionKey first;{std::lock_guard lock{snapshotGate};first=keys.at(0);VERIFY_IS_TRUE(snapshot.workspaces[0].agents[0].sessions[0].status.phase==InstancePhase::Running);VERIFY_IS_TRUE(snapshot.workspaces[0].agents[0].sessions[1].status.phase==InstancePhase::Running);}
        {std::ofstream mode{root/L"mode.txt"};mode<<"history-1";}
        service->Submit({SessionAction::Refresh,{L"blocked-scan",{project.id,client.id,{}},1}},[&,observation](auto result){refreshed.store(result.ok);});VERIFY_IS_TRUE(wait([&]{return std::filesystem::exists(root/L"list-entered");}));
        const auto before=focuses.load();service->Activate(first,1,L"focus-during-scan",[&,observation](auto result){activated.store(result.ok);});
        const bool focusedBeforeRelease=wait([&]{return focuses.load()>before && activated.load();},1000);
        {std::ofstream release{root/L"release-list"};release<<"release";}VERIFY_IS_TRUE(wait([&]{return refreshed.load() && activated.load();}));
        bool merged{};{std::lock_guard lock{snapshotGate};merged=snapshot.workspaces[0].agents[0].sessions.size()==3 && snapshot.selectedSession && snapshot.selectedSession->appSessionId==first.appSessionId;}
        std::filesystem::remove(root/L"list-entered");std::filesystem::remove(root/L"release-list");{std::ofstream mode{root/L"mode.txt"};mode<<"late-row";}
        service->Submit({SessionAction::Refresh,{L"old-scan",{project.id,client.id,{}},1}},[&,observation](auto result){superseded.store(!result.ok && result.error && result.error->code==L"catalog_superseded");});VERIFY_IS_TRUE(wait([&]{return std::filesystem::exists(root/L"list-entered");}));
        {std::ofstream mode{root/L"mode.txt"};mode<<"latest-row";}service->Submit({SessionAction::Refresh,{L"new-scan",{project.id,client.id,{}},1}},[&,observation](auto result){latest.store(result.ok);});
        const bool cancelledBeforeRelease=wait([&]{return superseded.load();},1000);{std::ofstream release{root/L"release-list"};release<<"release";}VERIFY_IS_TRUE(wait([&]{return latest.load();}));
        bool lateAbsent=true,latestPresent=false;{std::lock_guard lock{snapshotGate};for(const auto& row:snapshot.workspaces[0].agents[0].sessions){lateAbsent &= row.nativeId!=L"late-row";latestPresent |= row.nativeId==L"latest-row";}}
        size_t preparations{};{std::ifstream input{root/L"operations.log"};std::string line;while(std::getline(input,line))if(line=="prepare-new")++preparations;}
        std::printf("DefaultScheduler FocusBeforeListRelease=%d SupersedeBeforeRelease=%d Prepare=%zu Open=%zu Merge=%d LateAbsent=%d\n",focusedBeforeRelease,cancelledBeforeRelease,preparations,opens.load(),merged,lateAbsent);std::fflush(stdout);
        VERIFY_IS_TRUE(focusedBeforeRelease);VERIFY_IS_TRUE(cancelledBeforeRelease);VERIFY_IS_TRUE(merged);VERIFY_IS_TRUE(lateAbsent && latestPresent);VERIFY_ARE_EQUAL(size_t{2},preparations);VERIFY_ARE_EQUAL(size_t{2},opens.load());

        service->SetCurrentWindow(1);
        { std::ofstream mode{ root / L"mode.txt" }; mode << "periodic-row"; }
        VERIFY_IS_TRUE(wait([&] {
            std::lock_guard lock{ snapshotGate };
            const auto& sessions = snapshot.workspaces.at(0).agents.at(0).sessions;
            return std::any_of(sessions.begin(), sessions.end(), [](const auto& row) { return row.nativeId == L"periodic-row"; });
        }, 40000));
        VERIFY_ARE_EQUAL(size_t{ 2 }, opens.load());
    }
    TEST_METHOD(KnownBootstrapReprobesOnceAcrossProjectsRestartAndFailure)
    {
        wchar_t runtime[32768]{};VERIFY_IS_TRUE(GetEnvironmentVariableW(L"AGENT_DOCK_CLI_TEST_RUNTIME",runtime,ARRAYSIZE(runtime))>0);
        const auto root=std::filesystem::temp_directory_path()/(L"known-service-"+std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(root/L"runtime/node");std::filesystem::create_directories(root/L"cli-runtime");std::filesystem::create_directories(root/L"private");
        auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});std::filesystem::copy_file(std::filesystem::path{runtime}/L"runtime/node/node.exe",root/L"runtime/node/node.exe");
        {std::ofstream out{root/L"cli-runtime/driver.mjs"};out<<R"JS(import fs from 'node:fs/promises';const chunks=[];for await(const c of process.stdin)chunks.push(c);const r=JSON.parse(Buffer.concat(chunks));await fs.appendFile('operations.log',r.operation+'\n');let mode='ok';try{mode=await fs.readFile('mode.txt','utf8')}catch{};const envelope={protocolVersion:1,requestId:r.requestId,operation:r.operation,scope:r.scope,instance:r.instance,session:r.session};let result;
if(r.operation==='probe'){if(mode==='failure'){process.stdout.write(JSON.stringify({...envelope,ok:false,error:{code:'ProbeFailed',stage:'probe',message:'fixture',retryable:false}}));process.exit(0)}result={configuredPath:r.client.configuredPath,resolvedExecutable:mode==='entry'?'C:/changed.exe':r.client.configuredPath,version:mode==='version'?'1.20.0':'0.157.1',capabilities:{listSessions:true,newSession:true,resumeExact:true,identityEvents:true,titleEvents:true,gracefulExit:true}}}
else if(r.operation==='list-sessions')result={entries:[],complete:true,sourceRevision:'r1',errors:[]};
else {process.stdout.write(JSON.stringify({...envelope,ok:false,error:{code:'PrepareFailed',stage:r.operation,message:'fixture',retryable:false}}));process.exit(0)}process.stdout.write(JSON.stringify({...envelope,ok:true,result}));
)JS";}
        DockStore seed{(root/L"private/workbench.json").wstring()};std::vector<Workspace> projects;
        for(const auto* name:{L"A",L"B",L"C"}){std::filesystem::create_directories(root/name);projects.push_back(seed.AddWorkspace((root/name).wstring(),name));}seed.Save();
        const auto entry=(root/L"client.exe").wstring();BootstrapView record;record.client={AgentKind::Codex,entry};record.sources.push_back({{L"old",{projects[0].id,{},{}},1},false,false,entry});record.probe={true,entry,entry,L"0.157.1",{true,true,true,true,true,true},{}};
        const auto recordFile=root/L"private/bootstrap-records/0.json";
        std::deque<std::function<void()>> tasks;const auto schedule=[&](auto task){tasks.push_back(std::move(task));};const auto drain=[&]{while(!tasks.empty()){auto task=std::move(tasks.front());tasks.pop_front();task();}};
        auto service=DockWorkbenchServices::Create({root.wstring(),(root/L"private").wstring()},schedule);auto endpoint=std::make_shared<DockPageTerminalBackend::Endpoint>();service->Router()->Register(1,endpoint);
        WorkbenchSnapshot snapshot;auto subscription=service->Subscribe(1,[](auto action){action();},[&](auto value){snapshot=std::move(value);});drain();
        bool disabledRejected{};
        service->TryKnownBootstrap({L"disabled",{projects[0].id,{},{}},1},AgentKind::OpenCode,entry,[&](auto result,auto error){disabledRejected=result==BootstrapReuseResult::RegistrationFailed && error && error->code==L"agent_disabled";});drain();
        VERIFY_IS_TRUE(disabledRejected);VERIFY_IS_FALSE(std::filesystem::exists(root/L"operations.log"));
        size_t submitted{};
        const OperationContext source{L"cached-A",{projects[0].id,{},{}},1};
        const auto done = [&](auto result, auto error) {
            VERIFY_IS_TRUE(result == BootstrapReuseResult::Submitted);
            VERIFY_IS_FALSE(error.has_value());
            ++submitted;
        };
        service->TryKnownBootstrap(source,AgentKind::Codex,entry,done);service->TryKnownBootstrap(source,AgentKind::Codex,entry,done);service->SelectWorkspaceView(1,projects[1].id);drain();
        VERIFY_ARE_EQUAL(size_t{2},submitted);VERIFY_IS_TRUE(snapshot.selectedWorkspaceId==projects[1].id);
        {DockStore saved{(root/L"private/workbench.json").wstring()};VERIFY_ARE_EQUAL(size_t{1},saved.Clients(projects[0].id).size());VERIFY_IS_TRUE(saved.Sessions(projects[0].id).empty());VERIFY_IS_TRUE(saved.Clients(projects[1].id).empty());}
        subscription.reset();service.reset();drain();
        service=DockWorkbenchServices::Create({root.wstring(),(root/L"private").wstring()},schedule);service->Router()->Register(1,endpoint);subscription=service->Subscribe(1,[](auto action){action();},[&](auto value){snapshot=std::move(value);});drain();
        SaveBootstrapRecord(record,recordFile.wstring());{std::ofstream out{root/L"mode.txt"};out<<"version";}
        service->SelectWorkspaceView(1,projects[1].id);
        bool prepareFailed{};
        service->TryKnownBootstrap({L"cached-B",{projects[1].id,{},{}},1},AgentKind::Codex,entry,[&](auto result, auto error) {
            prepareFailed = result == BootstrapReuseResult::RegistrationFailed && error.has_value();
        });
        drain();
        VERIFY_IS_TRUE(prepareFailed);
        {DockStore saved{(root/L"private/workbench.json").wstring()};VERIFY_ARE_EQUAL(size_t{1},saved.Clients(projects[1].id).size());VERIFY_IS_TRUE(saved.Sessions(projects[1].id).empty());}
        {
            {std::ofstream out{root/L"mode.txt"};out<<"failure";}
            bool fallback{};service->TryKnownBootstrap({L"probe-failure",{projects[2].id,{},{}},1},AgentKind::Codex,entry,[&](auto result,auto){fallback=result==BootstrapReuseResult::MaintenanceRequired;});drain();VERIFY_IS_TRUE(fallback);
            DockStore saved{(root/L"private/workbench.json").wstring()};VERIFY_IS_TRUE(saved.Clients(projects[2].id).empty());
        }
        SaveBootstrapRecord(record,recordFile.wstring());{std::ofstream out{root/L"mode.txt"};out<<"ok";}
        const auto probeCount=[&]{std::ifstream input{root/L"operations.log"};std::string line;size_t count{};while(std::getline(input,line))if(line=="probe")++count;return count;};
        for(bool closeWindow:{false,true}){
            const auto before=probeCount();size_t deliveries{};BootstrapReuseResult result=BootstrapReuseResult::MaintenanceRequired;
            const std::wstring operation=closeWindow?L"second-probe-window":L"second-probe-cancel";
            service->TryKnownBootstrap({operation,{projects[2].id,{},{}},1},AgentKind::Codex,entry,[&](auto value,auto){++deliveries;result=value;});
            // 首次轻量探测交付后，Controller 的第二次 probe 已排队；其返回尚未接纳。
            for(int step=0;step<4;++step){VERIFY_IS_FALSE(tasks.empty());auto action=std::move(tasks.front());tasks.pop_front();action();}
            VERIFY_ARE_EQUAL(before+1,probeCount());
            if(closeWindow){subscription.reset();service->Router()->Unregister(1);service->Router()->Register(1,endpoint);subscription=service->Subscribe(1,[](auto action){action();},[&](auto value){snapshot=std::move(value);});}else service->CancelBootstrap(operation);
            drain();VERIFY_ARE_EQUAL(before+2,probeCount());VERIFY_ARE_EQUAL(size_t{1},deliveries);VERIFY_IS_TRUE(result==BootstrapReuseResult::SourceGone);
            {DockStore saved{(root/L"private/workbench.json").wstring()};VERIFY_IS_TRUE(saved.Clients(projects[2].id).empty());VERIFY_IS_TRUE(saved.Sessions(projects[2].id).empty());}
        }
        bool lateRejected{};service->TryKnownBootstrap({L"closed-window",{projects[2].id,{},{}},1},AgentKind::Codex,entry,[&](auto result,auto){lateRejected=result==BootstrapReuseResult::SourceGone;});
        {auto begin=std::move(tasks.front());tasks.pop_front();begin();}subscription.reset();service->Router()->Unregister(1);drain();VERIFY_IS_TRUE(lateRejected);
        {DockStore saved{(root/L"private/workbench.json").wstring()};VERIFY_IS_TRUE(saved.Clients(projects[2].id).empty());}
        service.reset();drain();
    }
    TEST_METHOD(EmptyRequestedEntryRechecksCurrentPathInsteadOfOldRecordPath)
    {
        wchar_t runtime[32768]{};VERIFY_IS_TRUE(GetEnvironmentVariableW(L"AGENT_DOCK_CLI_TEST_RUNTIME",runtime,ARRAYSIZE(runtime))>0);
        const auto root=std::filesystem::temp_directory_path()/(L"known-path-"+std::to_wstring(GetTickCount64()));std::filesystem::create_directories(root/L"runtime/node");std::filesystem::create_directories(root/L"private");
        auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});std::filesystem::copy_file(std::filesystem::path{runtime}/L"runtime/node/node.exe",root/L"runtime/node/node.exe");std::filesystem::copy(std::filesystem::path{runtime}/L"cli-runtime",root/L"cli-runtime",std::filesystem::copy_options::recursive);
        for(const auto* directory:{L"old-path",L"new-path"}){std::filesystem::create_directories(root/directory);std::ofstream executable{root/directory/L"codex.exe"};}
        {std::ofstream output{root/L"cli-runtime/driver.mjs"};output<<R"JS(import fs from 'node:fs/promises';import path from 'node:path';import {probe} from './clients/codex.mjs';let chunks=[];for await(const c of process.stdin)chunks.push(c);const r=JSON.parse(Buffer.concat(chunks));const envelope={protocolVersion:1,requestId:r.requestId,operation:r.operation,scope:r.scope,instance:r.instance,session:r.session};let result;
if(r.operation==='probe'){await fs.appendFile('probe-inputs.log',JSON.stringify(r.client.configuredPath)+'\n');const currentPath=await fs.readFile('path.txt','utf8').catch(()=>'new-path');result=await probe(r,{env:{PATH:path.resolve(currentPath)},runProcess:async(exe,args)=>({code:0,stdout:args[0]==='--version'?'codex-cli 0.157.1':'Commands: exec resume SESSION_ID',stderr:''})});}
else if(r.operation==='list-sessions')result={entries:[],complete:true,sourceRevision:'r1',errors:[]};else{process.stdout.write(JSON.stringify({...envelope,ok:false,error:{code:'PrepareFailed',stage:r.operation,message:'fixture',retryable:false}}));process.exit(0)}process.stdout.write(JSON.stringify({...envelope,ok:true,result}));
)JS";}
        DockStore seed{(root/L"private/workbench.json").wstring()};auto project=seed.AddWorkspace(root.wstring(),L"项目");seed.Save();
        const auto oldEntry=(root/L"old-path/codex.exe").wstring();BootstrapView record;record.client={AgentKind::Codex,oldEntry};record.sources.push_back({{L"old",{project.id,{},{}},1},false,false,L""});record.probe={true,oldEntry,oldEntry,L"0.157.1",{true,true,true,false,false,false},{}};SaveBootstrapRecord(record,(root/L"private/bootstrap-records/0.json").wstring());
        std::deque<std::function<void()>> tasks;const auto drain=[&]{while(!tasks.empty()){auto action=std::move(tasks.front());tasks.pop_front();action();}};
        auto service=DockWorkbenchServices::Create({root.wstring(),(root/L"private").wstring()},[&](auto action){tasks.push_back(std::move(action));});auto endpoint=std::make_shared<DockPageTerminalBackend::Endpoint>();service->Router()->Register(1,endpoint);auto subscription=service->Subscribe(1,[](auto action){action();},[](auto){});drain();
        BootstrapReuseResult result=BootstrapReuseResult::Submitted;service->TryKnownBootstrap({L"new-path",{project.id,{},{}},1},AgentKind::Codex,L"",[&](auto value,auto){result=value;});drain();
        std::string first;{std::ifstream input{root/L"probe-inputs.log"};std::getline(input,first);}VERIFY_ARE_EQUAL(std::string{"\"\""},first);VERIFY_IS_TRUE(result==BootstrapReuseResult::RegistrationFailed);
        {DockStore saved{(root/L"private/workbench.json").wstring()};const auto clients=saved.Clients(project.id);VERIFY_ARE_EQUAL(size_t{1},clients.size());VERIFY_IS_TRUE(root/L"new-path"/L"codex.exe" == std::filesystem::path{clients.at(0).executable});VERIFY_IS_TRUE(saved.Sessions(project.id).empty());}
        subscription.reset();service.reset();drain();
    }
    TEST_METHOD(StartupAndWorkspaceSwitchImportNativeCatalogWithoutActivation)
    {
        wchar_t runtime[32768]{};
        VERIFY_IS_TRUE(GetEnvironmentVariableW(L"AGENT_DOCK_CLI_TEST_RUNTIME",runtime,ARRAYSIZE(runtime))>0);
        const auto root=std::filesystem::temp_directory_path()/(L"startup-catalog-"+std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(root/L"runtime/node");
        std::filesystem::create_directories(root/L"cli-runtime");
        std::filesystem::create_directories(root/L"native/sessions");
        auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        std::filesystem::copy_file(std::filesystem::path{runtime}/L"runtime/node/node.exe",root/L"runtime/node/node.exe");
        std::filesystem::copy(std::filesystem::path{runtime}/L"cli-runtime/clients",root/L"cli-runtime/clients",std::filesystem::copy_options::recursive);
        std::filesystem::copy(std::filesystem::path{runtime}/L"cli-runtime/common",root/L"cli-runtime/common",std::filesystem::copy_options::recursive);
        // 使用生产目录读取器，fixture 只替代 CLI version 探测；任何 prepare 都记录并失败。
        {std::ofstream out{root/L"cli-runtime/driver.mjs"};out<<R"JS(import {listSessions} from './clients/codex-catalog.mjs';
import fs from 'node:fs/promises';import path from 'node:path';
let input='';for await(const chunk of process.stdin)input+=chunk;
const r=JSON.parse(input);await fs.appendFile('operations.log',r.client.kind+' '+r.operation+'\n');
if(r.operation!=='list-sessions')throw Error('unexpected operation');
const result=r.client.kind==='dsh'
 ? {entries:[],sourceRevision:'dsh-fixture',complete:true,errors:[]}
 : await listSessions(r,{env:{CODEX_HOME:path.resolve('native')},verifiedVersion:'0.157.1'});
process.stdout.write(JSON.stringify({protocolVersion:1,requestId:r.requestId,operation:r.operation,scope:r.scope,ok:true,result}));
)JS";}
        DockStore store{(root/L"workbench.json").wstring()};
        std::vector<Workspace> projects;
        for(int i=0;i<2;++i){const auto path=root/std::to_wstring(i);std::filesystem::create_directories(path);auto w=store.AddWorkspace(path.wstring(),L"project");projects.push_back(w);for(const auto kind:{AgentKind::Codex,AgentKind::ClaudeCode,AgentKind::OpenCode,AgentKind::Dsh})store.AddClient({{},w.id,L"fixture.exe",{},kind});}
        store.Save();
        const auto record=[&](int project,int id){Json::Value value;value["type"]="session_meta";value["payload"]["id"]="00000000-0000-0000-0000-00000000000"+std::to_string(id);value["payload"]["cwd"]=winrt::to_string(projects[project].path);value["payload"]["source"]="cli";Json::StreamWriterBuilder writer;writer["indentation"]="";std::ofstream out{root/L"native/sessions"/(std::to_wstring(id)+L".jsonl")};out<<Json::writeString(writer,value)<<"\nPRIVATE_BODY";};
        record(0,1);record(1,2);
        std::deque<std::function<void()>> work;
        auto service=DockWorkbenchServices::Create({root.wstring(),root.wstring()},[&](auto f){work.push_back(std::move(f));});
        VERIFY_IS_FALSE(static_cast<bool>(service->StartupWorkspaces()));
        size_t hostEvents{};auto release=service->Host()->Subscribe([&](auto){++hostEvents;});
        auto unsubscribe=wil::scope_exit([&]{release();});
        const auto drain=[&]{while(!work.empty()){auto f=std::move(work.front());work.pop_front();f();}};
        drain();
        // 无页面或订阅者时也扫描已开放的 Agent。
        DockStore imported{(root/L"workbench.json").wstring()};
        for(const auto& project:projects)VERIFY_ARE_EQUAL(size_t{1},imported.Sessions(project.id).size());
        const auto startup = service->StartupWorkspaces();
        VERIFY_IS_TRUE(static_cast<bool>(startup));
        VERIFY_ARE_EQUAL(size_t{2}, startup->size());
        for (size_t index = 0; index < projects.size(); ++index)
        {
            const auto& project = startup->at(index);
            VERIFY_IS_TRUE(project.id == projects[index].id);
            VERIFY_ARE_EQUAL(size_t{2}, project.agents.size());
            VERIFY_IS_TRUE(std::any_of(project.agents.begin(), project.agents.end(), [](const auto& agent) { return agent.kind == AgentKind::Codex; }));
            VERIFY_IS_TRUE(std::any_of(project.agents.begin(), project.agents.end(), [](const auto& agent) { return agent.kind == AgentKind::Dsh; }));
            for (const auto& agent : project.agents) VERIFY_IS_TRUE(agent.sessions.empty());
        }
        WorkbenchSnapshot snapshot;auto subscription=service->Subscribe(1,[](auto f){f();},[&](auto view){snapshot=std::move(view);});
        const auto count=[&](const std::wstring& id){size_t result{};for(const auto& w:snapshot.workspaces)if(w.id==id)for(const auto& a:w.agents)result+=a.sessions.size();return result;};
        drain();
        VERIFY_ARE_EQUAL(size_t{1},count(projects[0].id));VERIFY_ARE_EQUAL(size_t{1},count(projects[1].id));
        VERIFY_IS_FALSE(snapshot.selectedSession.has_value());VERIFY_ARE_EQUAL(size_t{0},hostEvents);
        record(1,3);service->SelectWorkspaceView(1,projects[1].id);drain();
        VERIFY_ARE_EQUAL(size_t{2},count(projects[1].id));VERIFY_ARE_EQUAL(size_t{1},count(projects[0].id));VERIFY_IS_TRUE(snapshot.selectedWorkspaceId==projects[1].id);
        VERIFY_IS_FALSE(snapshot.selectedSession.has_value());VERIFY_ARE_EQUAL(size_t{0},hostEvents);
        std::ifstream operations{root/L"operations.log"};
        std::string line;
        size_t codexCalls{}, dshCalls{};
        while (std::getline(operations, line))
        {
            VERIFY_IS_TRUE(line == "codex list-sessions" || line == "dsh list-sessions");
            codexCalls += line == "codex list-sessions";
            dshCalls += line == "dsh list-sessions";
        }
        VERIFY_ARE_EQUAL(size_t{3}, codexCalls);
        VERIFY_ARE_EQUAL(size_t{3}, dshCalls);
        subscription.reset();
        service.reset();
        drain();
        auto reopened = DockWorkbenchServices::Create({root.wstring(), root.wstring()}, [&](auto f) { work.push_back(std::move(f)); });
        drain();
        const auto reopenedStartup = reopened->StartupWorkspaces();
        VERIFY_IS_TRUE(static_cast<bool>(reopenedStartup));
        for (size_t index = 0; index < projects.size(); ++index)
        {
            const auto& agents = reopenedStartup->at(index).agents;
            const auto codex = std::find_if(agents.begin(), agents.end(), [](const auto& agent) { return agent.kind == AgentKind::Codex; });
            VERIFY_IS_TRUE(codex != agents.end());
            if (codex != agents.end()) VERIFY_ARE_EQUAL(index + 1, codex->sessions.size());
        }
    }
    // 初始化错误必须通过订阅完成交付，不能要求视图先执行命令才能发现。
    // Args: blockedRoot 为根目录不可用；lockedStore 为真实文件共享读取失败。Returns: 断言结果。
    void VerifyInitializationFailureIsObservable(bool blockedRoot, bool lockedStore=false)
    {
        const auto root=std::filesystem::temp_directory_path()/(L"load-failure-"+std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(root);
        auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        const auto privateRoot=root/L"private";
        const std::string original="{ deliberately broken registration";
        const auto file=blockedRoot?privateRoot:privateRoot/L"workbench.json";
        if(!blockedRoot)std::filesystem::create_directories(privateRoot);
        {std::ofstream out{file,std::ios::binary};out<<original;}
        wil::unique_handle locked;
        if(lockedStore)
        {
            locked.reset(CreateFileW(file.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
            VERIFY_IS_TRUE(static_cast<bool>(locked));
        }
        std::deque<std::function<void()>> work,ui;
        auto service=DockWorkbenchServices::Create({root.wstring(),privateRoot.wstring()},[&](auto f){work.push_back(std::move(f));});
        const auto drain=[](auto& queue){while(!queue.empty()){auto f=std::move(queue.front());queue.pop_front();f();}};
        std::vector<WorkbenchSnapshot> snapshots,late;
        auto subscription=service->Subscribe(1,[&](auto f){ui.push_back(std::move(f));},[&](auto snapshot){snapshots.push_back(std::move(snapshot));});
        drain(work);
        VERIFY_IS_TRUE(snapshots.empty());
        drain(ui);
        VERIFY_ARE_EQUAL(size_t{2},snapshots.size());
        if(snapshots.size()!=2)return;
        VERIFY_IS_TRUE(snapshots.front().modelPhase==WorkbenchModelPhase::Loading);
        VERIFY_IS_FALSE(snapshots.front().modelError.has_value());
        VERIFY_IS_TRUE(snapshots.back().modelPhase==WorkbenchModelPhase::Failed);
        VERIFY_IS_TRUE(snapshots.back().modelError.has_value());
        auto afterFailure=service->Subscribe(2,[&](auto f){ui.push_back(std::move(f));},[&](auto snapshot){late.push_back(std::move(snapshot));});
        size_t terminalEvents{};auto unsubscribe=service->Host()->Subscribe([&](auto){++terminalEvents;});
        auto release=wil::scope_exit([&]{unsubscribe();});
        std::vector<OperationResult> results;
        for(const auto action:{SessionAction::AddWorkspace,SessionAction::Create,SessionAction::Activate})
            service->Submit({action,{L"failed-command",{L"w",L"a",L"s"},1},{},WorkspaceRegistration{root.wstring(),L"project"}},[&](auto result){results.push_back(std::move(result));});
        service->SelectWorkspaceView(1,L"w");
        drain(work);VERIFY_IS_TRUE(late.empty());drain(ui);
        VERIFY_ARE_EQUAL(size_t{1},late.size());
        if(late.size()!=1)return;
        VERIFY_IS_TRUE(late.front().modelPhase==WorkbenchModelPhase::Failed);
        VERIFY_IS_TRUE(late.front().modelError->code==snapshots.back().modelError->code);
        VERIFY_ARE_EQUAL(size_t{3},results.size());
        for(const auto& result:results)
        {
            VERIFY_IS_FALSE(result.ok);VERIFY_IS_TRUE(result.error.has_value());
            VERIFY_IS_TRUE(result.error->code==snapshots.back().modelError->code);
            VERIFY_IS_TRUE(result.error->stage==snapshots.back().modelError->stage);
            VERIFY_IS_TRUE(result.error->message==snapshots.back().modelError->message);
        }
        VERIFY_ARE_EQUAL(size_t{0},terminalEvents);
        locked.reset();
        std::ifstream in{file,std::ios::binary};const std::string bytes{std::istreambuf_iterator<char>{in},{}};
        VERIFY_IS_TRUE(bytes==original);
    }
    TEST_METHOD(MalformedStoreNotifiesSubscribers) { VerifyInitializationFailureIsObservable(false); }
    TEST_METHOD(UnreadablePrivateRootNotifiesSubscribers) { VerifyInitializationFailureIsObservable(true); }
    TEST_METHOD(StoreSharingViolationNotifiesSubscribers) { VerifyInitializationFailureIsObservable(false,true); }
    TEST_METHOD(CancelledWindowsNeverReceiveLateInitializationFailure)
    {
        for(const bool cancelBeforeLoad:{true,false})
        {
            const auto root=std::filesystem::temp_directory_path()/(L"cancel-load-"+std::to_wstring(GetTickCount64()));
            std::filesystem::create_directories(root);
            auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
            {std::ofstream out{root/L"workbench.json"};out<<"{ invalid";}
            std::deque<std::function<void()>> work,ui;
            auto service=DockWorkbenchServices::Create({root.wstring(),root.wstring()},[&](auto f){work.push_back(std::move(f));});
            size_t cancelledDeliveries{};std::vector<WorkbenchSnapshot> survivor;
            auto closing=service->Subscribe(1,[&](auto f){ui.push_back(std::move(f));},[&](auto){++cancelledDeliveries;});
            auto remaining=service->Subscribe(2,[&](auto f){ui.push_back(std::move(f));},[&](auto snapshot){survivor.push_back(std::move(snapshot));});
            if(cancelBeforeLoad)closing.reset();
            while(!work.empty()){auto f=std::move(work.front());work.pop_front();f();}
            closing.reset();
            while(!ui.empty()){auto f=std::move(ui.front());ui.pop_front();f();}
            VERIFY_ARE_EQUAL(size_t{0},cancelledDeliveries);
            VERIFY_ARE_EQUAL(size_t{2},survivor.size());
            if(survivor.size()==2)VERIFY_IS_TRUE(survivor.back().modelPhase==WorkbenchModelPhase::Failed);
        }
    }
    TEST_METHOD(EarlyEndpointsAndIndependentSelections)
    {
        auto root=std::filesystem::temp_directory_path()/std::to_wstring(GetTickCount64());
        std::filesystem::create_directories(root);
        auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        std::deque<std::function<void()>> work;
        auto service=DockWorkbenchServices::Create({root.wstring(),(root/L"private").wstring()},[&](auto action){work.push_back(std::move(action));});
        VERIFY_IS_FALSE(std::filesystem::exists(root/L"private"));
        VERIFY_IS_TRUE(service->Host()!=nullptr);VERIFY_IS_TRUE(service->Router()!=nullptr);
        auto first=std::make_shared<DockPageTerminalBackend::Endpoint>();
        auto second=std::make_shared<DockPageTerminalBackend::Endpoint>();
        service->Router()->Register(1,first);service->Router()->Register(2,second);
        WorkbenchSnapshot a,b;size_t firstCalls{};
        auto one=service->Subscribe(1,[](auto f){f();},[&](auto snapshot){a=snapshot;++firstCalls;});
        auto two=service->Subscribe(2,[](auto f){f();},[&](auto snapshot){b=snapshot;});
        VERIFY_IS_TRUE(a.modelPhase==WorkbenchModelPhase::Loading);
        VERIFY_IS_TRUE(b.modelPhase==WorkbenchModelPhase::Loading);
        const auto drain=[&]{while(!work.empty()){auto f=std::move(work.front());work.pop_front();f();}};
        service->Submit({SessionAction::AddWorkspace,{L"add",{},1},{},WorkspaceRegistration{root.wstring(),L"fixture"}});drain();
        VERIFY_ARE_EQUAL(size_t{1},a.workspaces.size());VERIFY_ARE_EQUAL(size_t{1},b.workspaces.size());
        VERIFY_IS_TRUE(a.modelPhase==WorkbenchModelPhase::Ready);
        VERIFY_IS_TRUE(b.modelPhase==WorkbenchModelPhase::Ready);
        VERIFY_IS_FALSE(a.modelError.has_value());VERIFY_IS_FALSE(b.modelError.has_value());
        service->SelectWorkspaceView(1,a.workspaces[0].id);drain();
        VERIFY_IS_TRUE(a.selectedWorkspaceId==a.workspaces[0].id);VERIFY_IS_TRUE(b.selectedWorkspaceId.empty());
        const auto count=firstCalls;one.reset();service->Router()->Unregister(1);
        service->SelectWorkspaceView(2,b.workspaces[0].id);drain();
        VERIFY_ARE_EQUAL(count,firstCalls);VERIFY_IS_TRUE(b.selectedWorkspaceId==b.workspaces[0].id);
    }
    TEST_METHOD(NewWindowCanBeginAttachBeforeModelLoad)
    {
        auto root=std::filesystem::temp_directory_path()/(L"early-"+std::to_wstring(GetTickCount64()));
        std::deque<std::function<void()>> work;
        auto service=DockWorkbenchServices::Create({root.wstring(),(root/L"model").wstring()},[&](auto f){work.push_back(std::move(f));});
        auto cleanup=wil::scope_exit([&]{service->Contexts()->Retire({L"i",1});std::filesystem::remove_all(root);});
        std::filesystem::create_directories(root);
        OperationContext operation{L"op",{L"w",L"a",L"s"},11};
        service->Contexts()->Allocate({L"a",L"w",L"client.exe",{},AgentKind::Codex},{L"w",L"project",root.wstring()},operation,{L"i",1},root/L"resources",root/L"cursor");
        auto source=std::make_shared<DockPageTerminalBackend::Endpoint>();
        auto target=std::make_shared<DockPageTerminalBackend::Endpoint>();
        service->Router()->Register(11,source);
        auto identity=std::make_shared<PageTerminalIdentity>();identity->instance={L"i",1};identity->contentId=42;
        VERIFY_IS_TRUE(service->Router()->BeginNativeTransfer(identity,11,[](auto){})!=0);
        service->Router()->Register(22,target);
        VERIFY_IS_FALSE(std::filesystem::exists(root/L"model"));
        VERIFY_IS_TRUE(service->Router()->BeginAttach(42,22));
        VERIFY_IS_TRUE(service->Router()->AttachConfirmed(42,22));
        VERIFY_ARE_EQUAL(uint64_t{22},*service->Contexts()->Owner(identity->instance));
        while(!work.empty()){auto f=std::move(work.front());work.pop_front();f();}
    }
    TEST_METHOD(ProductionWorkerIsOffCallerAndSurvivesCallbackException)
    {
        auto root=std::filesystem::temp_directory_path()/(L"worker-"+std::to_wstring(GetTickCount64()));
        auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        auto service=DockWorkbenchServices::Create({root.wstring(),root.wstring()});
        wil::unique_handle completed{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
        const auto caller=GetCurrentThreadId();DWORD worker{};
        service->Activate({L"missing",L"a",L"s"},1,L"throw",[](auto){throw std::runtime_error{"callback failure"};});
        service->Activate({L"missing",L"a",L"s"},1,L"after",[&](auto){worker=GetCurrentThreadId();SetEvent(completed.get());});
        VERIFY_ARE_EQUAL(DWORD{WAIT_OBJECT_0},WaitForSingleObject(completed.get(),5000));
        VERIFY_IS_TRUE(worker!=caller);
    }
    TEST_METHOD(AllNavigationOriginsUseFixedKeyWithoutTreeNodes)
    {
        auto root=std::filesystem::temp_directory_path()/(L"navigation-"+std::to_wstring(GetTickCount64()));
        auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        std::deque<std::function<void()>> work;
        auto service=DockWorkbenchServices::Create({root.wstring(),root.wstring()},[&](auto f){work.push_back(std::move(f));});
        std::vector<OperationResult> results;
        for(const auto origin:{L"tree",L"search",L"picker"})
            service->Activate({L"missing-workspace",L"agent",L"session"},77,origin,[&](auto result){results.push_back(result);});
        while(!work.empty()){auto f=std::move(work.front());work.pop_front();f();}
        VERIFY_ARE_EQUAL(size_t{3},results.size());
        for(const auto& result:results){VERIFY_IS_FALSE(result.ok);VERIFY_ARE_EQUAL(uint64_t{77},result.context.originWindowId);VERIFY_IS_TRUE(result.context.target.appSessionId==L"session");}
        VERIFY_IS_TRUE(results[0].context.operationId==L"tree");VERIFY_IS_TRUE(results[1].context.operationId==L"search");VERIFY_IS_TRUE(results[2].context.operationId==L"picker");
    }
    TEST_METHOD(LateUiDeliveryAfterWindowDestructionIsIgnored)
    {
        auto root=std::filesystem::temp_directory_path()/(L"late-"+std::to_wstring(GetTickCount64()));
        auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        std::deque<std::function<void()>> work,ui;
        auto service=DockWorkbenchServices::Create({root.wstring(),root.wstring()},[&](auto f){work.push_back(std::move(f));});
        size_t deliveries{};
        auto subscription=service->Subscribe(1,[&](auto f){ui.push_back(std::move(f));},[&](auto){++deliveries;});
        while(!work.empty()){auto f=std::move(work.front());work.pop_front();f();}
        VERIFY_IS_FALSE(ui.empty());subscription.reset();
        while(!ui.empty()){auto f=std::move(ui.front());ui.pop_front();f();}
        VERIFY_ARE_EQUAL(size_t{0},deliveries);
    }
    TEST_METHOD(AgentPolicyRegistryAndBatResultParsing)
    {
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        const auto cleanup = wil::scope_exit([&] { std::error_code ec; std::filesystem::remove_all(root, ec); });
        std::filesystem::create_directories(root);

        for (const auto& option : EnabledDockAgents)
        {
            const auto* found = FindDockAgentOption(option.kind);
            VERIFY_IS_NOT_NULL(found);
            VERIFY_IS_TRUE(std::wstring_view{ found->id }.size() > 0);
            VERIFY_IS_TRUE(std::wstring_view{ found->name }.size() > 0);
            VERIFY_IS_TRUE(std::wstring_view{ found->bootstrapScript }.ends_with(L".bat"));
            const auto scriptPath = DockAgentBootstrapScriptPath(root, option.kind);
            VERIFY_ARE_EQUAL((root / L"bootstrap-scripts" / option.bootstrapScript).wstring(), scriptPath.wstring());
        }

        const auto fakeCli = root / L"fake-cli.exe";
        { std::ofstream out{ fakeCli, std::ios::binary }; out << "bin"; }
        const auto okResult = root / L"ok.json";
        {
            auto escaped = winrt::to_string(fakeCli.wstring());
            std::string jsonPath;
            for (char ch : escaped) { if (ch == '\\') jsonPath += "\\\\"; else jsonPath.push_back(ch); }
            std::ofstream out{ okResult, std::ios::binary };
            out << "{\"ok\":true,\"executable\":\"" << jsonPath << "\",\"version\":\"2.3.4\"}";
        }
        const auto parsed = ReadBatBootstrapResult(okResult);
        VERIFY_IS_TRUE(parsed.has_value());
        VERIFY_IS_TRUE(parsed->ok);
        VERIFY_ARE_EQUAL(fakeCli.wstring(), parsed->executable);
        VERIFY_ARE_EQUAL(std::wstring{ L"2.3.4" }, parsed->version);

        const auto badRel = root / L"rel.json";
        { std::ofstream out{ badRel, std::ios::binary }; out << R"({"ok":true,"executable":"relative.exe"})"; }
        VERIFY_IS_FALSE(ReadBatBootstrapResult(badRel).has_value());

        const auto badMissing = root / L"missing.json";
        { std::ofstream out{ badMissing, std::ios::binary }; out << R"({"ok":true,"executable":"C:\\nonexistent\\cli.exe"})"; }
        VERIFY_IS_FALSE(ReadBatBootstrapResult(badMissing).has_value());

        const auto badJson = root / L"corrupt.json";
        { std::ofstream out{ badJson, std::ios::binary }; out << "{broken"; }
        VERIFY_IS_FALSE(ReadBatBootstrapResult(badJson).has_value());
    }
    TEST_METHOD(QuickAddSkipsProbeWhenRecordValidAndFallsBackWhenMissing)
    {
        GUID guid{};
        VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto root = std::filesystem::temp_directory_path() / winrt::to_hstring(guid).c_str();
        const auto cleanup = wil::scope_exit([&] { std::error_code ec; std::filesystem::remove_all(root, ec); });
        std::filesystem::create_directories(root / L"projA");
        std::filesystem::create_directories(root / L"projB");
        std::filesystem::create_directories(root / L"private");

        DockStore seed{ (root / L"private/workbench.json").wstring() };
        const auto projA = seed.AddWorkspace((root / L"projA").wstring(), L"A");
        const auto projB = seed.AddWorkspace((root / L"projB").wstring(), L"B");
        seed.Save();

        const auto fakeCli = root / L"agy.exe";
        { std::ofstream out{ fakeCli, std::ios::binary }; out << "bin"; }

        std::deque<std::function<void()>> work;
        const auto drain = [&] { while (!work.empty()) { auto fn = std::move(work.front()); work.pop_front(); fn(); } };
        auto service = DockWorkbenchServices::Create({ root.wstring(), (root / L"private").wstring() }, [&](auto fn) { work.push_back(std::move(fn)); });
        auto endpoint = std::make_shared<DockPageTerminalBackend::Endpoint>();
        service->Router()->Register(1, endpoint);
        auto sub = service->Subscribe(1, [](auto fn) { fn(); }, [](auto) {});
        drain();

        // 无 bootstrap-records 时必须返回 MaintenanceRequired（触发首次交互式检测）。
        BootstrapReuseResult firstResult = BootstrapReuseResult::Submitted;
        service->TryQuickAddAgent({ L"first-add", { projA.id, {}, {} }, 1 }, AgentKind::Antigravity, [&](auto r, auto) { firstResult = r; });
        drain();
        VERIFY_IS_TRUE(firstResult == BootstrapReuseResult::MaintenanceRequired);

        // 通过 CompleteInteractiveBootstrap 落盘记录并直加，不需要真实 Probe。
        BootstrapReuseResult completeResult = BootstrapReuseResult::MaintenanceRequired;
        service->CompleteInteractiveBootstrap({ L"complete-add", { projA.id, {}, {} }, 1 }, AgentKind::Antigravity, fakeCli.wstring(), L"1.5.24", [&](auto r, auto) { completeResult = r; });
        drain();
        VERIFY_IS_TRUE(completeResult == BootstrapReuseResult::Submitted);

        // 切换到另一个项目 projB，再次调用 TryQuickAddAgent 应直接 Submitted，无需检测。
        BootstrapReuseResult secondResult = BootstrapReuseResult::MaintenanceRequired;
        service->TryQuickAddAgent({ L"second-add", { projB.id, {}, {} }, 1 }, AgentKind::Antigravity, [&](auto r, auto) { secondResult = r; });
        drain();
        VERIFY_IS_TRUE(secondResult == BootstrapReuseResult::Submitted);

        // 删除已记录的可执行文件后，TryQuickAddAgent 应自动回退到 MaintenanceRequired。
        std::filesystem::remove(fakeCli);
        BootstrapReuseResult missingResult = BootstrapReuseResult::Submitted;
        service->TryQuickAddAgent({ L"missing-add", { projB.id, {}, {} }, 1 }, AgentKind::Antigravity, [&](auto r, auto) { missingResult = r; });
        drain();
        VERIFY_IS_TRUE(missingResult == BootstrapReuseResult::MaintenanceRequired);
    }
};

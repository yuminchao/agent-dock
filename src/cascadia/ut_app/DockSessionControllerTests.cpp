#include "precomp.h"
#include "DockSessionTestRig.h"
#include <json/json.h>
#include "../TerminalApp/DockTerminalContext.h"
using namespace agent_dock;
class DockSessionControllerTests
{
    TEST_CLASS(DockSessionControllerTests);
    TEST_METHOD(MoveWorkspacePreservesSelectionAndPublishesOnlySavedOrder)
    {
        DockSessionTestRig r;
        const auto a = r.AddWorkspace(L"A");
        const auto b = r.AddWorkspace(L"B");
        r.controller->SelectWorkspaceView(1, a.id);
        r.Drain();
        SessionCommand move{ SessionAction::MoveWorkspace, { L"move-fail", { b.id, {}, {} }, 1 } };
        move.workspaceMove = WorkspaceMove{ a.id, false, false };
        std::optional<OperationResult> response;
        const auto submit = [&] {
            response.reset();
            r.controller->Submit(move, [&](const auto& result) { response = result; });
            r.Drain();
        };
        r.failSave = true;
        submit();
        VERIFY_IS_TRUE(response && !response->ok);
        VERIFY_IS_TRUE(r.ReadSnapshot().workspaces.front().id == a.id);
        r.failSave = false;
        move.context.operationId = L"move-ok";
        submit();
        VERIFY_IS_TRUE(response && response->ok);
        const auto current = r.ReadSnapshot();
        VERIFY_IS_TRUE(current.workspaces.front().id == b.id && current.selectedWorkspaceId == a.id);
        VERIFY_IS_TRUE(r.openCount == 0 && r.prepareCount == 0);
        move.workspaceMove->after = true;
        submit();
        VERIFY_IS_TRUE(response && !response->ok);
        VERIFY_IS_TRUE(r.ReadSnapshot().workspaces.front().id == b.id);
    }
    TEST_METHOD(UnboundCodexSessionIsVisibleOnlyWhileOpen)
    {
        DockSessionTestRig r;
        const auto project = r.AddWorkspace();
        const auto client = r.AddAgent(project);
        r.Submit(SessionAction::Create, L"create", { project.id, client.id, {} });
        r.Drain();
        const auto opening = r.Row();
        VERIFY_IS_TRUE(opening.status.phase == InstancePhase::Opening);
        VERIFY_IS_TRUE(opening.openingOperationId == L"create");
        VERIFY_IS_FALSE(opening.key.appSessionId.empty());
        VERIFY_IS_TRUE(r.opens.empty());
        r.CompletePrepare();
        r.CompleteOpen();
        const auto row = r.Row();
        VERIFY_IS_TRUE(row.nativeId.empty());
        VERIFY_IS_TRUE(DockStore{ (r.root / L"state.json").wstring() }.Sessions(project.id).empty());
        r.EmitHostEvent({HostEventKind::Exited, *row.instance, 2, L"create"});
        VERIFY_IS_TRUE(r.ReadSnapshot().workspaces.at(0).agents.at(0).sessions.empty());
        VERIFY_IS_TRUE(r.store->Sessions(project.id).empty());
    }

    TEST_METHOD(BoundCodexSessionSurvivesCloseAndReload)
    {
        DockSessionTestRig r;
        const auto project = r.AddWorkspace();
        const auto client = r.AddAgent(project);
        r.Submit(SessionAction::Create, L"create", { project.id, client.id, {} });
        r.Drain();
        r.CompletePrepare();
        r.CompleteOpen();
        const auto row = r.Row();
        r.controller->ObserveSource(row.key, {CliEventKind::NativeBound, *row.instance, 1, true, L"native"});
        r.Drain();
        r.EmitHostEvent({HostEventKind::Exited, *row.instance, 2, L"create"});
        r.ReloadControllerFromDisk();
        const auto sessions = r.store->Sessions(project.id);
        VERIFY_ARE_EQUAL(size_t{1}, sessions.size());
        VERIFY_IS_TRUE(sessions.at(0).id == row.key.appSessionId && sessions.at(0).nativeId == L"native");
    }
    TEST_METHOD(ProductionPolicyRejectsOtherAgentsBeforeProbeOrScan)
    {
        DockSessionTestRig r; auto w=r.AddWorkspace();
        r.ports.agentEnabled=[](AgentKind kind){return kind==AgentKind::Codex;};
        r.controller.reset(); r.Drain();
        r.controller=std::make_unique<DockSessionController>(r.store,r.ports,[&](auto task){r.queue.push_back(task);});
        auto disabled=r.store->AddClient({{},w.id,L"Claude",L"claude",AgentKind::ClaudeCode});
        auto history=r.AddHistoricalSession(w,disabled);
        size_t rejected{};
        for(const auto action:{SessionAction::Refresh,SessionAction::Create,SessionAction::Activate}){
            SessionKey key{w.id,disabled.id,action==SessionAction::Activate?history.id:L""};
            r.controller->Submit({action,{L"disabled-"+std::to_wstring(static_cast<int>(action)),key,1}},[&](auto result){if(!result.ok && result.error)++rejected;});r.Drain();
        }
        r.controller->RefreshCatalog(0);r.Drain();
        r.controller->Submit({SessionAction::AddAgent,{L"disabled-add",{w.id,{},{}},1},AgentRegistration{AgentKind::OpenCode,L"opencode"},{}},[&](auto result){if(!result.ok && result.error)++rejected;});r.Drain();
        VERIFY_ARE_EQUAL(size_t{4},rejected);
        VERIFY_ARE_EQUAL(size_t{0},r.listCount);VERIFY_ARE_EQUAL(size_t{0},r.probeCount);VERIFY_ARE_EQUAL(size_t{0},r.prepareCount);
    }
    TEST_METHOD(AddAgentSelectsFirstSessionAfterAllPagesWithoutOpeningTerminal)
    {
        DockSessionTestRig r;auto a=r.AddWorkspace(L"A");auto b=r.AddWorkspace(L"B");r.pauseList=true;
        r.controller->Submit({SessionAction::AddAgent,{L"add",{a.id,{},{}},1},AgentRegistration{AgentKind::Codex,L"codex"},{}});r.Drain();
        VERIFY_ARE_EQUAL(size_t{0},r.prepareCount);VERIFY_ARE_EQUAL(size_t{1},r.listCount);
        const auto client=r.store->Clients(a.id).at(0);
        r.catalogReplies.at(0)({true,a.id,client.id,{{L"history-1",L"第一条历史",a.path,false,10,30}},L"page-2",false,L"revision",{}});r.Drain();
        VERIFY_ARE_EQUAL(size_t{2},r.listCount);if(r.listCount!=2)return;
        VERIFY_IS_FALSE(r.ReadSnapshot().selectedSession.has_value());
        VERIFY_IS_TRUE(r.catalogRequests[1].workspaceId==a.id && r.catalogRequests[1].agentId==client.id);
        r.catalogReplies.at(1)({true,a.id,client.id,{{L"history-2",L"第二条历史",a.path,false,20}},{},true,L"revision",{}});r.Drain();
        VERIFY_ARE_EQUAL(size_t{2},r.store->Sessions(a.id).size());VERIFY_IS_TRUE(r.store->Clients(b.id).empty());
        const auto snapshot = r.ReadSnapshot();
        const auto& sessions = snapshot.workspaces[0].agents[0].sessions;
        VERIFY_ARE_EQUAL(size_t{2},sessions.size());
        VERIFY_IS_TRUE(sessions.front().nativeId==L"history-1");
        VERIFY_IS_TRUE(snapshot.selectedSession && snapshot.selectedSession->appSessionId==sessions.front().key.appSessionId);
        VERIFY_IS_TRUE(snapshot.selectedWorkspaceId==a.id);VERIFY_ARE_EQUAL(size_t{0},r.prepareCount);VERIFY_ARE_EQUAL(size_t{0},r.openCount);
        r.catalogReplies.at(0)({true,a.id,client.id,{{L"late",L"过期",a.path,false}},{},true,L"revision",{}});r.Drain();
        VERIFY_ARE_EQUAL(size_t{2},r.store->Sessions(a.id).size());
    }
    TEST_METHOD(AddAgentCatalogReconcilesConcurrentNativeDraft)
    {
        DockSessionTestRig r;auto a=r.AddWorkspace();r.pauseList=true;
        r.controller->Submit({SessionAction::AddAgent,{L"add",{a.id,{},{}},1},AgentRegistration{AgentKind::Codex,L"codex"},{}});r.Drain();
        r.Submit(SessionAction::Create,L"explicit",{a.id,r.store->Clients(a.id).at(0).id,{}});r.Drain();
        auto created=r.Row();r.CompletePrepare();r.CompleteOpen();r.failSave=true;
        r.controller->ObserveSource(created.key,{CliEventKind::NativeBound,*created.instance,1,true,L"born"});r.Drain();
        r.controller->ObserveSource(created.key,{CliEventKind::TitleChanged,*created.instance,2,true,L"born",L"实时标题"});r.Drain();
        r.failSave=false;
        r.catalogReplies.at(0)({true,a.id,created.key.agentId,{{L"born",L"旧标题",a.path,false},{L"old",L"已有历史",a.path,false}},{},true,L"revision",{}});r.Drain();
        const auto rows=r.ReadSnapshot().workspaces[0].agents[0].sessions;VERIFY_ARE_EQUAL(size_t{2},rows.size());
        const auto current=std::find_if(rows.begin(),rows.end(),[&](const auto& row){return row.key.appSessionId==created.key.appSessionId;});
        VERIFY_IS_TRUE(current!=rows.end());if(current!=rows.end()){VERIFY_IS_TRUE(current->name==L"实时标题");VERIFY_IS_FALSE(current->status.pendingPersistence);}
        VERIFY_ARE_EQUAL(size_t{1},r.prepareCount);VERIFY_ARE_EQUAL(size_t{1},r.openCount);
    }
    TEST_METHOD(NewAgentSelectionFollowsLatestSyncAndRespectsWorkspaceSwitch)
    {
        for (const auto switchWorkspace : { false, true })
        {
            DockSessionTestRig r;
            const auto project = r.AddWorkspace(L"A");
            const auto other = r.AddWorkspace(L"B");
            r.pauseList = true;
            r.controller->Submit({ SessionAction::AddAgent, { L"add", { project.id, {}, {} }, 1 },
                                   AgentRegistration{ AgentKind::Codex, L"codex" } });
            r.Drain();
            const auto client = r.store->Clients(project.id).at(0);
            if (switchWorkspace) r.controller->SelectWorkspaceView(1, other.id);
            r.Submit(SessionAction::Refresh, L"sync", { project.id, client.id, {} });
            r.Drain();
            VERIFY_ARE_EQUAL(size_t{ 2 }, r.catalogReplies.size());
            r.catalogReplies.at(0)({ true, project.id, client.id, {{ L"stale", L"过期", project.path, false }}, {}, true, L"old", {} });
            r.catalogReplies.at(1)({ true, project.id, client.id, {{ L"latest", L"当前", project.path, false }}, {}, true, L"new", {} });
            r.Drain();
            const auto snapshot = r.ReadSnapshot();
            const auto& sessions = snapshot.workspaces.at(0).agents.at(0).sessions;
            VERIFY_ARE_EQUAL(size_t{ 1 }, sessions.size());
            VERIFY_IS_TRUE(sessions.at(0).nativeId == L"latest");
            VERIFY_IS_TRUE(snapshot.selectedWorkspaceId == (switchWorkspace ? other.id : project.id));
            VERIFY_IS_TRUE(switchWorkspace ? !snapshot.selectedSession :
                           snapshot.selectedSession && snapshot.selectedSession->appSessionId == sessions.at(0).key.appSessionId);
            VERIFY_ARE_EQUAL(size_t{ 0 }, r.openCount);
        }
    }
    TEST_METHOD(SessionSyncRestoresPreviouslyHiddenHistoryAfterRestart)
    {
        DockSessionTestRig r;
        const auto project = r.AddWorkspace();
        const auto client = r.AddAgent(project);
        const auto history = r.AddHistoricalSession(project, client);
        r.store->Save();
        r.pauseList = true;
        r.Submit(SessionAction::Refresh, L"hide", { project.id, client.id, {} });
        r.Drain();
        r.catalogReplies.at(0)({ true, project.id, client.id, {}, {}, true, L"missing", {} });
        r.Drain();
        VERIFY_IS_TRUE(r.ReadSnapshot().workspaces.at(0).agents.at(0).sessions.empty());
        r.ReloadControllerFromDisk();
        VERIFY_IS_TRUE(r.store->Sessions(project.id).at(0).catalogHidden);
        r.Submit(SessionAction::Refresh, L"restore", { project.id, client.id, {} });
        r.Drain();
        r.catalogReplies.at(1)({ true, project.id, client.id, {{ history.nativeId, L"恢复", project.path, false }}, {}, true, L"restored", {} });
        r.Drain();
        const auto sessions = r.ReadSnapshot().workspaces.at(0).agents.at(0).sessions;
        VERIFY_ARE_EQUAL(size_t{ 1 }, sessions.size());
        VERIFY_IS_TRUE(sessions.at(0).key.appSessionId == history.id);
        VERIFY_IS_FALSE(r.store->Sessions(project.id).at(0).catalogHidden);
    }
    TEST_METHOD(AddAgentCatalogFailureAndDeletedSourceDoNotUndoRegistrationOrResurrect)
    {
        for(bool remove:{false,true}){
            DockSessionTestRig r;auto a=r.AddWorkspace();r.pauseList=true;
            r.controller->Submit({SessionAction::AddAgent,{L"add",{a.id,{},{}},1},AgentRegistration{AgentKind::Codex,L"codex"},{}});r.Drain();
            const auto client = r.store->Clients(a.id).at(0);
            if(remove){r.Submit(SessionAction::RemoveAgent,L"remove",{a.id,client.id,{}});r.Drain();}
            if(remove)r.catalogReplies.at(0)({true,a.id,client.id,{{L"late",L"迟到历史",a.path,false}},{},true,L"revision",{}});
            else r.catalogReplies.at(0)({false,a.id,client.id,{},{},false,L"",{{L"ProbeFailed",L"list",L"failed",true}}});r.Drain();
            VERIFY_ARE_EQUAL(remove?size_t{0}:size_t{1},r.store->Clients(a.id).size());
            VERIFY_ARE_EQUAL(size_t{0},r.store->Sessions(a.id).size());VERIFY_ARE_EQUAL(size_t{0},r.prepareCount);
        }
    }
    // 真实标题草稿保存失败后退出，合法重命名须胜过旧草稿；原生身份和状态仍可重试。Args: refresh 选择提交入口。Returns: 断言。
    void VerifyLaterRenameWinsFailedTitleDraft(bool refresh)
    {
        DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w);r.pauseList=true;
        r.Submit(SessionAction::Create,L"create",{w.id,c.id,{}});r.Drain();r.CompletePrepare();r.CompleteOpen();auto row=r.Row();
        r.failSave=true;
        r.controller->ObserveSource(row.key,{CliEventKind::NativeBound,*row.instance,1,true,L"native"});r.Drain();
        r.controller->ObserveSource(row.key,{CliEventKind::TitleChanged,*row.instance,2,true,L"native",L"old source title"});r.Drain();
        r.EmitHostEvent({HostEventKind::Exited,*row.instance,2});
        VERIFY_IS_TRUE(r.Row().status.pendingPersistence);VERIFY_IS_TRUE(r.Row().name==L"old source title");
        r.store->RenameSession(row.key.appSessionId,L"later saved name");r.store->Save();r.failSave=false;
        if(refresh)
        {
            r.Submit(SessionAction::Refresh,L"scan",{w.id,c.id,{}});r.Drain();
            r.catalogReplies[0]({true,w.id,c.id,{{L"native",L"old source title",w.path,false}},{},true,L"r1",{}});r.Drain();
        }
        else {r.controller->RetryPersistence();r.Drain();}
        const auto stored=r.store->Sessions(w.id);
        VERIFY_ARE_EQUAL(size_t{1},stored.size());VERIFY_IS_TRUE(stored[0].name==L"later saved name");
        VERIFY_IS_TRUE(stored[0].nativeId==L"native");VERIFY_IS_TRUE(stored[0].state==SessionState::Exited);
        VERIFY_IS_TRUE(r.Row().name==L"later saved name");VERIFY_IS_FALSE(r.Row().status.pendingPersistence);
        VERIFY_ARE_EQUAL(size_t{1},r.prepareCount);VERIFY_ARE_EQUAL(size_t{1},r.openCount);
        DockStore reloaded{(r.root/L"state.json").wstring()};VERIFY_IS_TRUE(reloaded.Sessions(w.id)[0].name==L"later saved name");
    }
    TEST_METHOD(RetryTitleDraftPreservesLaterSavedRename) { VerifyLaterRenameWinsFailedTitleDraft(false); }
    TEST_METHOD(RefreshTitleDraftPreservesLaterSavedRename) { VerifyLaterRenameWinsFailedTitleDraft(true); }
    TEST_METHOD(NewerVerifiedTitleRebasesAfterExternalRenameEvenWhenTextRepeats)
    {
        DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w);
        r.Submit(SessionAction::Create,L"create",{w.id,c.id,{}});r.Drain();r.CompletePrepare();r.CompleteOpen();auto row=r.Row();
        r.controller->ObserveSource(row.key,{CliEventKind::NativeBound,*row.instance,1,true,L"native"});r.Drain();r.failSave=true;
        r.controller->ObserveSource(row.key,{CliEventKind::TitleChanged,*row.instance,2,true,L"native",L"source title"});r.Drain();
        r.store->RenameSession(row.key.appSessionId,L"external name");r.store->Save();
        r.controller->ObserveSource(row.key,{CliEventKind::TitleChanged,*row.instance,3,true,L"native",L"source title"});r.Drain();
        r.failSave=false;r.controller->RetryPersistence();r.Drain();
        VERIFY_IS_TRUE(r.store->Sessions(w.id)[0].name==L"source title");VERIFY_IS_FALSE(r.Row().status.pendingPersistence);
        VERIFY_ARE_EQUAL(size_t{1},r.openCount);
    }
    TEST_METHOD(ClaudeVerifiedSessionStartPublishesNativeIdentityOnlyOnce)
    {
        DockSessionTestRig r;auto w=r.AddWorkspace();const std::string native="11111111-1111-4111-8111-111111111111";
        auto path=r.root/(std::wstring{winrt::to_hstring(native).c_str()}+L".jsonl");{std::ofstream file{path};}
        size_t bindings{},historyCalls{};
        DockStructuredCapture capture{{"w","c","s","p",native},AgentKind::ClaudeCode,w.path,{},[&](const auto& id){VERIFY_IS_TRUE(id==native);++bindings;},1,[]{return Json::Value{};},{},{},[&](const auto&,auto){++historyCalls;return HistoryHostResult{};}};
        capture.UseRootProcess(GetCurrentProcess());
        Json::Value frame;frame["protocol"]="agent-dock-claude-hook-v2";frame["event_id"]="opening";auto& event=frame["event"];
        event["hook_event_name"]="SessionStart";event["session_id"]="wrong";event["cwd"]=winrt::to_string(w.path);event["transcript_path"]=winrt::to_string(path.wstring());
        capture.Receive(frame,GetCurrentProcessId());VERIFY_ARE_EQUAL(size_t{0},bindings);
        event["session_id"]=native;capture.Receive(frame,GetCurrentProcessId());capture.Receive(frame,GetCurrentProcessId());
        VERIFY_ARE_EQUAL(size_t{1},bindings);VERIFY_ARE_EQUAL(size_t{0},historyCalls);
    }
    TEST_METHOD(CatalogFirstFailedMergeKeepsSingleVisibleAnchorThroughRetry)
    {
        DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w);r.pauseList=true;
        r.Submit(SessionAction::Create,L"create",{w.id,c.id,{}});r.Drain();auto anchor=r.Row();
        r.Submit(SessionAction::Refresh,L"catalog",{w.id,c.id,{}});r.Drain();
        r.catalogReplies[0]({true,w.id,c.id,{{L"native",L"known title",w.path,false}},{},true,L"r1",{}});r.Drain();
        r.failSave=true;r.controller->ObserveSource(anchor.key,{CliEventKind::NativeBound,*anchor.instance,1,true,L"native"});r.Drain();
        VERIFY_ARE_EQUAL(size_t{2},r.store->Sessions(w.id).size());VERIFY_ARE_EQUAL(size_t{1},r.ReadSnapshot().workspaces[0].agents[0].sessions.size());
        r.controller->SelectWorkspaceView(2,w.id);r.Drain();VERIFY_ARE_EQUAL(size_t{1},r.ReadSnapshot().workspaces[0].agents[0].sessions.size());
        r.failSave=false;r.controller->RetryPersistence();r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},r.store->Sessions(w.id).size());VERIFY_IS_TRUE(r.Row().key.appSessionId==anchor.key.appSessionId);VERIFY_IS_TRUE(r.Row().name==L"known title");
        VERIFY_ARE_EQUAL(size_t{1},r.prepareCount);
    }
    TEST_METHOD(RemovedScopeAndChangedClientRejectLateBinding)
    {
        for(bool workspace : {true,false})
        {
            DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w);r.Submit(SessionAction::Create,L"create",{w.id,c.id,{}});r.Drain();auto row=r.Row();
            r.Submit(SessionAction::Close,L"close",row.key);r.Drain();
            r.Submit(workspace?SessionAction::RemoveWorkspace:SessionAction::RemoveAgent,L"remove",{w.id,workspace?L"":c.id,{}});r.Drain();
            r.controller->ObserveSource(row.key,{CliEventKind::NativeBound,*row.instance,1,true,L"late"});r.Drain();
            VERIFY_IS_TRUE(workspace?r.store->Workspaces().empty():r.store->Sessions(w.id).empty());
        }
    }
    TEST_METHOD(NativeDraftSurvivesSaveFailureRefreshAndRetry)
    {
        DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w);r.pauseList=true;
        r.Submit(SessionAction::Create,L"create",{w.id,c.id,{}});r.Drain();r.CompletePrepare();r.CompleteOpen();auto row=r.Row();
        r.failSave=true;
        r.controller->ObserveSource(row.key,{CliEventKind::NativeBound,*row.instance,1,true,L"native"});r.Drain();
        r.controller->ObserveSource(row.key,{CliEventKind::TitleChanged,*row.instance,2,true,L"native",L"draft title"});r.Drain();
        VERIFY_IS_TRUE(r.Row().status.pendingPersistence);VERIFY_IS_TRUE(r.store->Sessions(w.id)[0].nativeId.empty());
        r.failSave=false;r.Submit(SessionAction::Refresh,L"scan",{w.id,c.id,{}});r.Drain();
        r.catalogReplies[0]({true,w.id,c.id,{{L"native",L"older title",w.path,false}},{},true,L"r1",{}});r.Drain();
        r.controller->RetryPersistence();r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},r.store->Sessions(w.id).size());VERIFY_IS_TRUE(r.store->Sessions(w.id)[0].id==row.key.appSessionId);
        VERIFY_IS_TRUE(r.Row().name==L"draft title");VERIFY_IS_TRUE(r.Row().nativeId==L"native");VERIFY_IS_FALSE(r.Row().status.pendingPersistence);
        VERIFY_ARE_EQUAL(size_t{1},r.openCount);VERIFY_ARE_EQUAL(size_t{1},r.prepareCount);
    }
    TEST_METHOD(ActiveNativeConflictDoesNotCloseOrRestartEitherInstance)
    {
        DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w);
        r.Submit(SessionAction::Create,L"first",{w.id,c.id,{}});r.Drain();auto first=r.Row();
        r.controller->ObserveSource(first.key,{CliEventKind::NativeBound,*first.instance,1,true,L"same"});r.Drain();
        r.Submit(SessionAction::Create,L"second",{w.id,c.id,{}});r.Drain();
        auto rows=r.ReadSnapshot().workspaces[0].agents[0].sessions;
        auto second=rows[0].key.appSessionId==first.key.appSessionId?rows[1]:rows[0];
        r.controller->ObserveSource(second.key,{CliEventKind::NativeBound,*second.instance,1,true,L"same"});r.Drain();
        rows=r.ReadSnapshot().workspaces[0].agents[0].sessions;
        auto conflicted=rows[0].key.appSessionId==second.key.appSessionId?rows[0]:rows[1];
        VERIFY_IS_TRUE(conflicted.sourceError.has_value());VERIFY_IS_TRUE(conflicted.nativeId.empty());
        VERIFY_ARE_EQUAL(size_t{2},r.prepareCount);VERIFY_IS_TRUE(r.retired.empty());VERIFY_ARE_EQUAL(size_t{2},r.store->Sessions(w.id).size());
    }
    TEST_METHOD(SourceEventsRejectWrongIdentityGenerationAndUnverifiedWork)
    {
        DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w,AgentKind::OpenCode);
        r.Submit(SessionAction::Create,L"create",{w.id,c.id,{}});r.Drain();r.CompletePrepare();r.CompleteOpen();auto row=r.Row();
        auto emit=[&](CliEvent e){r.controller->ObserveSource(row.key,e);r.Drain();};
        emit({CliEventKind::NativeBound,*row.instance,1,false,L"native"});VERIFY_IS_TRUE(r.Row().nativeId.empty());
        auto stale=*row.instance;++stale.generation;emit({CliEventKind::NativeBound,stale,1,true,L"native"});VERIFY_IS_TRUE(r.Row().nativeId.empty());
        emit({CliEventKind::NativeBound,*row.instance,1,true,L"native"});
        emit({CliEventKind::NativeBound,*row.instance,2,true,L"wrong"});VERIFY_IS_TRUE(r.Row().nativeId==L"native");
        emit({CliEventKind::TitleChanged,*row.instance,3,true,L"native",L"native"});VERIFY_IS_TRUE(r.Row().name==L"新建会话");
        emit({CliEventKind::WorkStarted,*row.instance,4,false,L"native"});emit({CliEventKind::WorkStarted,*row.instance,5,true,L"wrong"});
        VERIFY_IS_TRUE(r.Row().status.work==WorkPhase::Unknown);
        emit({CliEventKind::TitleChanged,*row.instance,6,true,L"native",L"real title"});
        emit({CliEventKind::WorkStarted,*row.instance,7,true,L"native"});VERIFY_IS_TRUE(r.Row().status.work==WorkPhase::Busy);
        VERIFY_IS_TRUE(r.Row().name==L"real title");VERIFY_ARE_EQUAL(size_t{0},r.focusCount);
        r.EmitHostEvent({HostEventKind::Exited,*row.instance,2});
        emit({CliEventKind::WorkStarted,*row.instance,8,true,L"native"});emit({CliEventKind::TitleChanged,*row.instance,9,true,L"native",L"late"});
        VERIFY_IS_TRUE(r.Row().status.work==WorkPhase::Unknown);VERIFY_IS_TRUE(r.Row().name==L"real title");
    }
    TEST_METHOD(ProductionCaptureBrokerRoutesVerifiedMetadataWithoutBodyTickets)
    {
        DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w,AgentKind::OpenCode);r.controller.reset();
        std::deque<std::function<void()>> runtimeQueue;
        auto queue=[&](auto fn){r.queue.push_back(fn);};
        auto runtime=std::make_shared<DockCliRuntime>(L"E:/runtime",[](const CliProcessRequest&,const CancelToken&){return CliProcessReply{};},[&](auto fn){runtimeQueue.push_back(fn);},queue);
        auto contexts=std::make_shared<DockTerminalContextRegistry>();auto host=std::make_shared<DockTerminalHost>(runtime,TerminalBackend{},queue);
        r.controller=std::make_unique<DockSessionController>(r.store,runtime,host,contexts,(r.root/L"private").wstring(),queue, std::function<TerminalCaptureCallbacks(OperationContext,InstanceKey)>{}, std::function<bool(const OperationContext&)>{}, [](AgentKind){return true;});
        r.Submit(SessionAction::Create,L"production",{w.id,c.id,{}});r.Drain();auto row=r.Row();auto context=contexts->Find(*row.instance);
        EventBindings binding;binding.workspaceId=winrt::to_string(w.id);binding.clientId=winrt::to_string(c.id);binding.sessionId=winrt::to_string(row.key.appSessionId);binding.nativeSessionId="ses_verified";
        size_t bodyCalls{};
        auto capture=std::make_shared<DockStructuredCapture>(binding,AgentKind::OpenCode,w.path,std::function<void(const CapturedEvent&)>{},context->callbacks.nativeBound,1);
        capture->UseSourceMetadata(context->callbacks.metadata);capture->UseRootProcess(GetCurrentProcess());
        DockAgentBroker broker;
        VERIFY_IS_TRUE(broker.Start({},winrt::to_string(w.id),GetCurrentProcess(),{}, {}, {}, {},[&](const Json::Value& frame,DWORD peer,std::shared_ptr<SourceFrameTicket> ticket){
            VERIFY_ARE_EQUAL(GetCurrentProcessId(),peer);VERIFY_IS_FALSE(static_cast<bool>(ticket));
            if(frame["event"]["message"].isObject())++bodyCalls;
            return capture->Receive(frame,peer,ticket);
        }).ok());
        // 实际命名管道内核 PID/创建时间授权；JSON 中没有 PID 或 sourceVerified。
        VERIFY_IS_TRUE(WaitNamedPipeW(broker.PipeName().c_str(),3000));
        wil::unique_handle pipe{CreateFileW(broker.PipeName().c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,0,nullptr)};
        VERIFY_IS_TRUE(pipe.get()!=INVALID_HANDLE_VALUE);
        auto exchange=[&](const Json::Value& frame){
            Json::StreamWriterBuilder writer;writer["indentation"]="";auto wire=Json::writeString(writer,frame)+"\n";DWORD bytes{};
            VERIFY_IS_TRUE(WriteFile(pipe.get(),wire.data(),static_cast<DWORD>(wire.size()),&bytes,nullptr));
            std::string response;char ch{};while(ReadFile(pipe.get(),&ch,1,&bytes,nullptr)&&bytes&&ch!='\n')response+=ch;
            Json::CharReaderBuilder builder;auto reader=std::unique_ptr<Json::CharReader>(builder.newCharReader());Json::Value result;std::string error;
            VERIFY_IS_TRUE(reader->parse(response.data(),response.data()+response.size(),&result,&error));r.Drain();return result;
        };
        Json::Value frame;frame["protocol"]="agent-dock-opencode-plugin-v1";frame["event_id"]="opening";frame["event"]["source_version"]="1.17.11";
        auto& native=frame["event"]["native_event"];native["type"]="session.bound";auto& info=native["properties"]["info"];
        info["id"]="ses_verified";info["version"]="1.17.11";info["directory"]=winrt::to_string(w.path);info["time"]["created"]=1;
        VERIFY_IS_FALSE(exchange(frame).isMember("capture_error"));VERIFY_IS_TRUE(r.Row().nativeId==L"ses_verified");
        native["type"]="session.updated";info["title"]="verified title";
        VERIFY_IS_FALSE(exchange(frame).isMember("capture_error"));VERIFY_IS_TRUE(r.Row().name==L"verified title");
        native["type"]="session.status";native["properties"]=Json::Value{};native["properties"]["sessionID"]="wrong";native["properties"]["status"]["type"]="busy";
        VERIFY_IS_TRUE(exchange(frame).isMember("capture_error"));VERIFY_IS_TRUE(r.Row().status.work==WorkPhase::Unknown);
        native["properties"]["sessionID"]="ses_verified";VERIFY_IS_FALSE(exchange(frame).isMember("capture_error"));VERIFY_IS_TRUE(r.Row().status.work==WorkPhase::Busy);
        contexts->Retire(*row.instance);native["properties"]["status"]["type"]="idle";exchange(frame);
        VERIFY_IS_TRUE(r.Row().status.work==WorkPhase::Busy);VERIFY_ARE_EQUAL(size_t{0},bodyCalls);
        pipe.reset();broker.Stop();capture->Stop();runtimeQueue.clear();
    }
    TEST_METHOD(NativeBindingAndCatalogCompetitionPreserveCreationAnchor)
    {
        for (bool catalogFirst : {true,false})
        {
            DockSessionTestRig r; auto w=r.AddWorkspace();auto c=r.AddAgent(w);r.pauseList=true;
            r.Submit(SessionAction::Create,L"create",{w.id,c.id,{}});r.Drain();r.CompletePrepare();r.CompleteOpen();
            const auto original=r.Row();
            auto bind=[&]{r.controller->ObserveSource(original.key,{CliEventKind::NativeBound,*original.instance,1,true,L"native"});r.Drain();};
            if(!catalogFirst) bind();
            r.Submit(SessionAction::Refresh,L"scan",{w.id,c.id,{}});r.Drain();
            const auto createdAt = r.store->Sessions(w.id).at(0).createdAt;
            r.catalogReplies[0]({true,w.id,c.id,{{L"native",L"real title",w.path,false,createdAt}},{},true,L"r1",{}});r.Drain();
            const auto pending = r.ReadSnapshot().workspaces.at(0).agents.at(0).sessions;
            VERIFY_ARE_EQUAL(size_t{1}, pending.size());
            VERIFY_IS_TRUE(pending.at(0).key.appSessionId == original.key.appSessionId);
            if(catalogFirst) bind();
            VERIFY_ARE_EQUAL(size_t{1},r.store->Sessions(w.id).size());
            VERIFY_IS_TRUE(r.store->Sessions(w.id)[0].id==original.key.appSessionId);
            VERIFY_IS_TRUE(r.Row().nativeId==L"native");
            VERIFY_IS_TRUE(r.Row().name==L"real title");
            VERIFY_ARE_EQUAL(size_t{1},r.prepareCount);VERIFY_ARE_EQUAL(size_t{1},r.openCount);
        }
    }
    TEST_METHOD(RefreshHiddenOwnershipChangesOnlyAfterSuccessfulSave)
    {
        DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w);auto s=r.AddHistoricalSession(w,c);r.pauseList=true;
        for(size_t n=0;n<4;++n)
        {
            r.failSave=n==0 || n==2;
            r.Submit(SessionAction::Refresh,std::to_wstring(n),{w.id,c.id,{}});r.Drain();
            r.catalogReplies[n]({true,w.id,c.id,n<2?std::vector<CatalogEntry>{}:std::vector<CatalogEntry>{{s.nativeId,L"updated",w.path,false}},{},true,L"r1",{}});r.Drain();
            const auto row=r.store->Sessions(w.id)[0];
            VERIFY_IS_TRUE(row.archived==(n==1 || n==2));VERIFY_IS_TRUE(row.id==s.id);VERIFY_IS_TRUE(row.name==(n==3?L"updated":L"history"));
        }
        VERIFY_ARE_EQUAL(size_t{1},r.ReadSnapshot().workspaces[0].agents[0].sessions.size());
    }
    TEST_METHOD(RefreshRestoresOnlyItsOwnHiddenHistoryWithStableIdentity)
    {
        DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w);auto s=r.AddHistoricalSession(w,c);
        auto user=r.store->AddSession({{},w.id,c.id,L"user title",L"user",SessionState::Exited,true});r.pauseList=true;
        r.Submit(SessionAction::Refresh,L"remove",{w.id,c.id,{}});r.Drain();
        r.catalogReplies[0]({true,w.id,c.id,{},{},true,L"r1",{}});r.Drain();VERIFY_IS_TRUE(r.store->Sessions(w.id)[0].archived);
        r.Submit(SessionAction::Refresh,L"restore",{w.id,c.id,{}});r.Drain();
        r.catalogReplies[1]({true,w.id,c.id,{{s.nativeId,s.nativeId,w.path,false},{L"user",L"user title",w.path,false}},{},true,L"r2",{}});r.Drain();
        auto rows=r.store->Sessions(w.id);VERIFY_ARE_EQUAL(size_t{2},rows.size());VERIFY_IS_FALSE(rows[0].archived);VERIFY_IS_TRUE(rows[0].id==s.id);VERIFY_IS_TRUE(rows[0].name==L"history");VERIFY_IS_TRUE(rows[1].archived);
    }
    TEST_METHOD(RefreshPartialPreservesHistoryAndFallbackTitles)
    {
        DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w);auto s=r.AddHistoricalSession(w,c);r.pauseList=true;
        r.Submit(SessionAction::Create,L"create",{w.id,c.id,{}});r.Drain();
        auto pending=r.store->Sessions(w.id)[1];r.store->BindNativeSession(pending.id,w.id,c.id,L"pending");
        r.Submit(SessionAction::Refresh,L"partial",{w.id,c.id,{}});r.Drain();
        r.catalogReplies[0]({false,w.id,c.id,{{s.nativeId,s.nativeId,w.path,false},{L"pending",L"pending",w.path,false},{L"new",L"new title",w.path,false}},{},false,L"r1",{{L"io",L"catalog",L"io",true}}});r.Drain();
        auto rows=r.store->Sessions(w.id);VERIFY_ARE_EQUAL(size_t{3},rows.size());VERIFY_IS_FALSE(rows[0].archived);VERIFY_IS_TRUE(rows[0].name==L"history");VERIFY_IS_TRUE(rows[1].name==L"新建会话");
        r.Submit(SessionAction::Refresh,L"title",{w.id,c.id,{}});r.Drain();
        r.catalogReplies[1]({true,w.id,c.id,{{s.nativeId,L"actual title",w.path,false}},{},false,L"r2",{}});r.Drain();
        VERIFY_IS_TRUE(r.store->Sessions(w.id)[0].id==s.id);VERIFY_IS_TRUE(r.store->Sessions(w.id)[0].name==L"actual title");VERIFY_ARE_EQUAL(size_t{1},r.prepareCount);VERIFY_ARE_EQUAL(size_t{0},r.openCount);
    }
    TEST_METHOD(RefreshRejectsSupersededRemovedAndChangedSources)
    {
        DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w);r.pauseList=true;
        r.Submit(SessionAction::Refresh,L"old",{w.id,c.id,{}});r.Submit(SessionAction::Refresh,L"new",{w.id,c.id,{}});r.Drain();
        CatalogPage p{true,w.id,c.id,{{L"stale",L"stale",w.path,false}},{},true,L"r1",{}};
        r.catalogReplies[0](p);r.Drain();VERIFY_IS_TRUE(r.store->Sessions(w.id).empty());
        r.Submit(SessionAction::RemoveAgent,L"remove",{w.id,c.id,{}});r.Drain();r.catalogReplies[1](p);r.Drain();VERIFY_IS_TRUE(r.store->Sessions(w.id).empty());
        c=r.AddAgent(w);r.Submit(SessionAction::Refresh,L"changed",{w.id,c.id,{}});r.Drain();
        r.store->RemoveClient(w.id,c.id);c.executable=L"changed-cli";r.store->AddClient(c);p.agentId=c.id;r.catalogReplies[2](p);r.Drain();VERIFY_IS_TRUE(r.store->Sessions(w.id).empty());
    }
    TEST_METHOD(RefreshCompleteProtectsActiveUnboundAndPersistenceDrafts)
    {
        for(int mode=0;mode<5;++mode)
        {
            DockSessionTestRig r;auto w=r.AddWorkspace();auto c=r.AddAgent(w);auto history=r.AddHistoricalSession(w,c);r.pauseList=true;
            auto unbound=r.store->AddSession({{},w.id,c.id,L"新建会话",{},SessionState::Exited,false});
            r.Submit(SessionAction::Activate,L"activate",{w.id,c.id,history.id});r.Drain();
            if(mode>0) {r.CompletePrepare();r.CompleteOpen();}
            if(mode==2) {r.Submit(SessionAction::Close,L"close",{w.id,c.id,history.id});r.Drain();}
            if(mode>=3) {r.failSave=true;r.EmitHostEvent({HostEventKind::Exited,r.opens[0].instance,2,r.opens[0].operation.operationId});r.failSave=false;}
            r.Submit(SessionAction::Refresh,L"refresh",{w.id,c.id,{}});r.Drain();
            if(mode==4) r.failSave=true;
            r.catalogReplies[0]({true,w.id,c.id,mode==4?std::vector<CatalogEntry>{{L"new",L"title",w.path,false}}:std::vector<CatalogEntry>{},{},true,L"r1",{}});r.Drain();
            auto rows=r.store->Sessions(w.id);VERIFY_ARE_EQUAL(size_t{2},rows.size());VERIFY_IS_FALSE(rows[0].archived);VERIFY_IS_FALSE(rows[1].archived);
        }
    }
    TEST_METHOD(RefreshImportsPagesWithoutStartingOrStealingFocus)
    {
        DockSessionTestRig r; auto w=r.AddWorkspace(); auto c=r.AddAgent(w); auto other=r.AddWorkspace(L"other");r.pauseList=true;
        auto old=r.AddHistoricalSession(w,c);
        r.controller->SelectWorkspaceView(1,other.id);r.Drain();
        r.Submit(SessionAction::Refresh,L"scan",{w.id,c.id,{}},2);r.Drain();
        CatalogPage p{true,w.id,c.id,{{L"new",L"real title",w.path,false}},L"next",false,L"r1",{}};
        r.catalogReplies[0](p);r.Drain(); VERIFY_ARE_EQUAL(size_t{2},r.listCount);VERIFY_ARE_EQUAL(size_t{1},r.store->Sessions(w.id).size());
        p.entries={{L"last",L"last title",w.path,false}};p.nextCursor.reset();p.complete=true;r.catalogReplies[1](p);r.Drain();
        VERIFY_ARE_EQUAL(size_t{3},r.store->Sessions(w.id).size());
        VERIFY_IS_TRUE(r.store->Sessions(w.id)[0].archived);
        VERIFY_ARE_EQUAL(size_t{2},r.ReadSnapshot().workspaces[0].agents[0].sessions.size());
        VERIFY_IS_TRUE(r.ReadSnapshot(1).selectedWorkspaceId==other.id);VERIFY_ARE_EQUAL(size_t{0},r.prepareCount);VERIFY_ARE_EQUAL(size_t{0},r.openCount);VERIFY_ARE_EQUAL(size_t{0},r.focusCount);
    }
    TEST_METHOD(AgentNamesAndEmptyNativeEntryComeFromKindAndProbe)
    {
        const AgentKind kinds[]{AgentKind::Codex,AgentKind::ClaudeCode,AgentKind::OpenCode,AgentKind::Dsh};
        const std::wstring names[]{L"Codex",L"Claude Code",L"OpenCode",L"dsh"};
        for(size_t n=0;n<4;++n)
        {
            DockSessionTestRig r; r.pauseProbe=true;
            auto w=r.AddWorkspace();
            r.controller->Submit({SessionAction::AddAgent,{L"add",{w.id,{},{}},1},AgentRegistration{kinds[n],{}}}); r.Drain();
            r.probes[0]({true,n==3?L"dsh-launcher.js":L"",L"resolved.exe",L"1",{false,true}}); r.Drain();
            VERIFY_IS_TRUE(r.ReadSnapshot().workspaces[0].agents[0].name==names[n]);
            VERIFY_IS_TRUE(r.store->Clients(w.id)[0].executable==(n==3?L"dsh-launcher.js":L"resolved.exe"));
            VERIFY_IS_TRUE(r.store->Sessions(w.id)[0].name==L"新建会话");
        }
        DockSessionTestRig r; auto w=r.AddWorkspace(); r.pauseProbe=true;
        r.controller->Submit({SessionAction::AddAgent,{L"add",{w.id,{},{}},1},AgentRegistration{AgentKind::Dsh,{}}}); r.Drain();
        r.probes[0]({true,{},L"node.exe",L"1",{false,true}}); r.Drain();
        VERIFY_IS_TRUE(r.store->Clients(w.id).empty());
    }
    TEST_METHOD(AgentCreateSaveFailureDoesNotAutomaticallyRetry)
    {
        DockSessionTestRig r; auto w=r.AddWorkspace(); r.failSaveAt=2;
        SessionCommand add{SessionAction::AddAgent,{L"add",{w.id,{},{}},1},AgentRegistration{AgentKind::Codex,L"cli"}};
        size_t failures{};
        r.controller->Submit(add,[&](auto result){if(!result.ok) ++failures;}); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},failures);
        VERIFY_ARE_EQUAL(size_t{1},r.store->Clients(w.id).size());
        VERIFY_IS_TRUE(r.store->Sessions(w.id).empty());
        r.controller->Submit(add); add.context.operationId=L"other"; r.controller->Submit(add); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},r.probeCount); VERIFY_ARE_EQUAL(size_t{0},r.prepareCount);
        r.Submit(SessionAction::Create,L"explicit",{w.id,r.store->Clients(w.id)[0].id,{}}); r.Drain();
        r.CompletePrepare(); r.failSave=true; r.CompleteOpen();
        VERIFY_IS_TRUE(r.Row().status.pendingPersistence);
        r.failSave=false; r.controller->RetryPersistence(); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},r.prepareCount); VERIFY_ARE_EQUAL(size_t{1},r.openCount);
    }
    TEST_METHOD(RemoveFailureKeepsScopeAndWindowSelection)
    {
        DockSessionTestRig r; auto w=r.AddWorkspace(); auto c=r.AddAgent(w);
        auto other=r.AddWorkspace(L"other");
        r.controller->SelectWorkspaceView(1,w.id); r.controller->SelectWorkspaceView(2,other.id); r.Drain();
        r.failSave=true;
        r.Submit(SessionAction::RemoveAgent,L"failed",{w.id,c.id,{}}); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},r.store->Clients(w.id).size());
        r.failSave=false; r.Submit(SessionAction::RemoveAgent,L"failed",{w.id,c.id,{}}); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},r.store->Clients(w.id).size());
        r.Submit(SessionAction::RemoveWorkspace,L"remove",{w.id,{},{}}); r.Drain();
        VERIFY_IS_TRUE(r.ReadSnapshot(1).selectedWorkspaceId.empty());
        VERIFY_IS_TRUE(r.ReadSnapshot(2).selectedWorkspaceId==other.id);
        VERIFY_IS_TRUE(std::filesystem::exists(w.path));
    }
    TEST_METHOD(ProductionProbeUsesRuntimeAndVerifiedLauncher)
    {
        DockSessionTestRig r;
        auto w=r.AddWorkspace();
        r.controller.reset();
        std::deque<std::function<void()>> runtimeQueue;
        auto queue=[&](auto fn) { r.queue.push_back(fn); };
        size_t probes{};
        auto runtime=std::make_shared<DockCliRuntime>(L"E:/runtime", [&](const CliProcessRequest& process,const CancelToken&) {
            Json::CharReaderBuilder builder;
            auto reader=std::unique_ptr<Json::CharReader>(builder.newCharReader());
            Json::Value wire; std::string errors;
            VERIFY_IS_TRUE(reader->parse(process.input.data(),process.input.data()+process.input.size(),&wire,&errors));
            const bool catalog = wire["operation"] == "list-sessions";
            wire.removeMember("client"); wire["ok"]=true;
            auto& result=wire["result"];
            if (catalog)
            {
                result["entries"] = Json::Value{ Json::arrayValue };
                result["errors"] = Json::Value{ Json::arrayValue };
                result["complete"] = true;
                result["sourceRevision"] = "fixture";
            }
            else
            {
                VERIFY_IS_TRUE(wire["operation"] == "probe");
                ++probes;
                result["configuredPath"]="verified-launcher.js";
                result["resolvedExecutable"]="node.exe"; result["version"]="1.0";
                for(const auto key:{"listSessions","newSession","resumeExact","identityEvents","titleEvents","gracefulExit"}) result["capabilities"][key]=true;
            }
            CliProcessReply reply; reply.started=true;
            Json::StreamWriterBuilder writer; reply.standardOutput=Json::writeString(writer,wire); return reply;
        },[&](auto fn){runtimeQueue.push_back(fn);},queue);
        auto contexts=std::make_shared<DockTerminalContextRegistry>();
        auto host=std::make_shared<DockTerminalHost>(runtime,TerminalBackend{},queue);
        r.controller=std::make_unique<DockSessionController>(r.store,runtime,host,contexts,(r.root/L"private").wstring(),queue, std::function<TerminalCaptureCallbacks(OperationContext,InstanceKey)>{}, std::function<bool(const OperationContext&)>{}, [](AgentKind){return true;});
        r.controller->Submit({SessionAction::AddAgent,{L"real-probe",{w.id,{},{}},1},AgentRegistration{AgentKind::Dsh,L"requested.js"}}); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},runtimeQueue.size());
        runtimeQueue.front()(); runtimeQueue.pop_front(); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},probes);
        VERIFY_IS_TRUE(r.store->Clients(w.id)[0].executable==L"verified-launcher.js");
        VERIFY_IS_TRUE(r.store->Sessions(w.id).empty());
        runtimeQueue.front()(); runtimeQueue.pop_front(); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},r.store->Sessions(w.id).size());
        VERIFY_IS_TRUE(contexts->Find(*r.Row().instance)!=nullptr);
        VERIFY_ARE_EQUAL(size_t{1},runtimeQueue.size());
        r.controller.reset(); r.Drain(); runtimeQueue.clear();
    }
    TEST_METHOD(AgentProbeCompetitionAndFixedSource)
    {
        DockSessionTestRig r;
        r.pauseProbe = true;
        auto w = r.AddWorkspace();
        auto other = r.AddWorkspace(L"other");
        SessionCommand a{SessionAction::AddAgent,{L"a",{w.id,{},{}},1},AgentRegistration{AgentKind::Codex,L"cli"}};
        r.controller->Submit(a);
        r.controller->Submit(a);
        a.context.operationId=L"b"; a.context.originWindowId=2;
        r.controller->Submit(a);
        a.context.operationId=L"c"; a.context.target.workspaceId=other.id;
        r.controller->Submit(a);
        r.controller->SelectWorkspaceView(1,other.id);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{3},r.probeCount);
        ProbeReply reply{true,L"cli",L"process-title.exe",L"1.2",{false,true}};
        r.probes[1](reply); r.probes[0](reply); r.probes[2](reply); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},r.store->Clients(w.id).size());
        VERIFY_ARE_EQUAL(size_t{1},r.store->Clients(other.id).size());
        VERIFY_ARE_EQUAL(size_t{2},r.prepareCount);
        VERIFY_ARE_EQUAL(size_t{2},r.listCount);
        VERIFY_IS_TRUE(r.ReadSnapshot().workspaces[0].agents[0].name==L"Codex");
        VERIFY_IS_TRUE(r.ReadSnapshot().selectedWorkspaceId==other.id);
        r.probes[1](reply); r.Drain();
        VERIFY_ARE_EQUAL(size_t{2},r.prepareCount);
    }
    TEST_METHOD(AgentProbeFailuresAndDshLauncher)
    {
        for (int scenario=0;scenario<5;++scenario)
        {
            DockSessionTestRig r; r.pauseProbe=true;
            auto w=r.AddWorkspace();
            SessionCommand a{SessionAction::AddAgent,{L"a",{w.id,{},{}},1},AgentRegistration{AgentKind::Dsh,{}}};
            r.controller->Submit(a); r.Drain();
            ProbeReply reply{true,L"launcher.js",L"node.exe",L"1.2",{false,true}};
            if(scenario==0) reply.ok=false;
            if(scenario==1) reply.version.clear();
            if(scenario==2) reply.capabilities.newSession=false;
            if(scenario==3) r.failSave=true;
            r.probes[0](reply); r.Drain();
            VERIFY_ARE_EQUAL(size_t{scenario==4?1u:0u},r.store->Clients(w.id).size());
            VERIFY_ARE_EQUAL(size_t{scenario==4?1u:0u},r.prepareCount);
            if(scenario==4) VERIFY_IS_TRUE(r.store->Clients(w.id)[0].executable==L"launcher.js");
            r.failSave=false; r.controller->Submit(a); r.Drain();
            VERIFY_ARE_EQUAL(size_t{1},r.probeCount);
        }
    }
    TEST_METHOD(ProjectTransactionsAndLateProbeIsolation)
    {
        DockSessionTestRig r;
        auto dir=r.root/L"folder"; std::filesystem::create_directories(dir);
        SessionCommand add{SessionAction::AddWorkspace,{L"add",{},{1}},{},WorkspaceRegistration{dir.wstring(),{}}};
        r.controller->Submit(add); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},r.store->Workspaces().size());
        auto w=r.store->Workspaces()[0];
        VERIFY_IS_TRUE(w.name==L"folder");
        SessionCommand rename{SessionAction::RenameWorkspace,{L"rename",{w.id,{},{}},1},{},WorkspaceRegistration{{},L"custom"}};
        r.controller->Submit(rename); r.Drain();
        add.context.operationId=L"again"; r.controller->Submit(add); r.Drain();
        VERIFY_IS_TRUE(r.store->Workspaces()[0].name==L"custom");
        r.failSave=true; rename.context.operationId=L"failed"; rename.workspace->name=L"lost";
        r.controller->Submit(rename); r.Drain();
        VERIFY_IS_TRUE(r.store->Workspaces()[0].name==L"custom"); r.failSave=false;
        r.pauseProbe=true;
        r.controller->Submit({SessionAction::AddAgent,{L"probe",{w.id,{},{}},1},AgentRegistration{AgentKind::Codex,L"cli"}}); r.Drain();
        r.Submit(SessionAction::RemoveWorkspace,L"remove",{w.id,{},{}}); r.Drain();
        r.probes[0]({true,L"cli",L"cli",L"1",{false,true}}); r.Drain();
        VERIFY_IS_TRUE(r.store->Workspaces().empty());
        VERIFY_ARE_EQUAL(size_t{0},r.prepareCount);
        VERIFY_IS_TRUE(std::filesystem::exists(dir));
    }
    TEST_METHOD(RemoveProtectsAllLivePhasesAndReconcilesFailedExitSave)
    {
        DockSessionTestRig r(true);
        auto w=r.AddWorkspace(); auto c=r.AddAgent(w, AgentKind::ClaudeCode);
        auto sentinel=std::filesystem::path(w.path)/L"native-history";
        std::filesystem::create_directory(sentinel);
        r.Submit(SessionAction::Create,L"create",{w.id,c.id,{}}); r.Drain();
        r.Submit(SessionAction::RemoveAgent,L"opening",{w.id,c.id,{}}); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},r.store->Clients(w.id).size());
        r.CompletePrepare(); r.nativeOpened(NativeTerminal{L"native",{}}); r.Drain();
        r.Submit(SessionAction::RemoveWorkspace,L"running",{w.id,{},{}}); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},r.store->Workspaces().size());
        r.Submit(SessionAction::Close,L"close",r.Row().key); r.Drain();
        r.Submit(SessionAction::RemoveAgent,L"closing",{w.id,c.id,{}}); r.Drain();
        VERIFY_ARE_EQUAL(size_t{1},r.store->Clients(w.id).size());
        r.failSave=true; r.nativeClosed(true); r.Drain();
        VERIFY_IS_TRUE(r.Row().status.pendingPersistence);
        r.failSave=false; r.Submit(SessionAction::RemoveAgent,L"exited",{w.id,c.id,{}}); r.Drain();
        VERIFY_IS_TRUE(r.store->Clients(w.id).empty());
        VERIFY_IS_TRUE(std::filesystem::exists(sentinel));
    }
    TEST_METHOD(AddAgentRegistersAndStartsExactlyOnce)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        SessionCommand command{ SessionAction::AddAgent, { L"add", { w.id, {}, {} }, 1 }, AgentRegistration{ AgentKind::Codex, L"codex" } };
        r.controller->Submit(command);
        r.controller->Submit(command);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.store->Clients(w.id).size());
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.prepareCount);
    }
    TEST_METHOD(RemoveInactiveAgentRemovesOnlyRegistration)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        r.AddHistoricalSession(w, c);
        r.Submit(SessionAction::RemoveAgent, L"remove", {w.id,c.id,{}});
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 0 }, r.store->Clients(w.id).size());
        VERIFY_IS_TRUE(std::filesystem::exists(w.path));
    }
    TEST_METHOD(RepeatedActivationSharesOpeningInstance)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        auto s = r.AddHistoricalSession(w, c);
        r.Submit(SessionAction::Activate, L"a", { w.id, c.id, s.id });
        r.Submit(SessionAction::Activate, L"b", { w.id, c.id, s.id });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.prepareCount);
    }
    TEST_METHOD(CreateKeepsSourceAfterWorkspaceChanges)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        auto other = r.AddWorkspace(L"other");
        r.Submit(SessionAction::Create, L"a", { w.id, c.id, {} });
        r.controller->SelectWorkspaceView(1, other.id);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.prepareCount);
        r.CompletePrepare();
        VERIFY_IS_TRUE(r.opens.at(0).session->workspaceId == w.id);
    }
    TEST_METHOD(PersistenceFailureDoesNotStartSecondProcess)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        r.Submit(SessionAction::Create, L"a", { w.id, c.id, {} });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.prepareCount);
        r.CompletePrepare();
        r.failSave = true;
        r.CompleteOpen();
        VERIFY_IS_TRUE(r.Row().status.pendingPersistence);
        r.Submit(SessionAction::Activate, L"b", r.Row().key);
        r.Drain();
        r.failSave = false;
        r.controller->RetryPersistence();
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.openCount);
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.prepareCount);
        VERIFY_IS_FALSE(r.Row().status.pendingPersistence);
    }
    TEST_METHOD(StaleExitCannotStopNewGeneration)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        auto s = r.AddHistoricalSession(w, c);
        r.Submit(SessionAction::Activate, L"a", { w.id, c.id, s.id });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.prepareCount);
        r.CompletePrepare();
        r.CompleteOpen();
        auto old = r.Row().instance.value();
        r.EmitHostEvent({ HostEventKind::Exited, old, 2 });
        r.Submit(SessionAction::Activate, L"b", { w.id, c.id, s.id });
        r.Drain();
        r.CompletePrepare(1);
        r.CompleteOpen(1);
        r.EmitHostEvent({ HostEventKind::Exited, old, 3 });
        r.EmitHostEvent({ HostEventKind::OpenFailed, old, 4 });
        VERIFY_IS_FALSE(r.Row().operationError.has_value());
        VERIFY_IS_TRUE(r.Row().status.phase == InstancePhase::Running);
        VERIFY_IS_TRUE(r.Row().instance->generation > old.generation);
    }
    TEST_METHOD(OperationReplayConflictAndDistinctCreates)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        size_t completed = 0, conflicts = 0;
        SessionCommand cmd{ SessionAction::Create, { L"one", { w.id, c.id, {} }, 1 }, {} };
        r.controller->Submit(cmd, [&](auto v) {if(v.ok) ++completed; });
        r.controller->Submit(cmd, [&](auto v) {if(v.ok) ++completed; });
        auto conflict = cmd;
        conflict.context.originWindowId = 2;
        r.controller->Submit(conflict, [&](auto v) {if(!v.ok) ++conflicts; });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.prepareCount);
        VERIFY_ARE_EQUAL(size_t{ 1 }, conflicts);
        r.CompletePrepare();
        r.CompletePrepare();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.openCount);
        r.CompleteOpen();
        r.CompleteOpen();
        VERIFY_ARE_EQUAL(size_t{ 2 }, completed);
        r.controller->Submit(cmd, [&](auto v) {if(v.ok) ++completed; });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 3 }, completed);
        cmd.context.operationId = L"two";
        r.controller->Submit(cmd);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 2 }, r.prepareCount);
        VERIFY_IS_TRUE(r.preparations[0].operation.target.appSessionId != r.preparations[1].operation.target.appSessionId);
    }
    TEST_METHOD(NavigationAndAcknowledgementCannotStealFocus)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        auto other = r.AddWorkspace(L"other");
        r.Submit(SessionAction::Create, L"a", { w.id, c.id, {} });
        r.Drain();
        r.CompletePrepare();
        r.CompleteOpen();
        auto i = *r.Row().instance;
        const auto openedOrder = r.Row().openedOrder;
        VERIFY_IS_TRUE(openedOrder > 0);
        r.EmitHostEvent({ HostEventKind::Focused, i, 2, {}, {}, 1 });
        VERIFY_ARE_EQUAL(openedOrder, r.Row().openedOrder);
        VERIFY_IS_TRUE(r.ReadSnapshot(1).selectedSession.has_value());
        VERIFY_IS_FALSE(r.ReadSnapshot(2).selectedSession.has_value());
        r.controller->SelectWorkspaceView(1, other.id);
        r.Drain();
        VERIFY_IS_FALSE(r.ReadSnapshot(1).selectedSession.has_value());
        VERIFY_IS_TRUE(r.ReadSnapshot(1).selectedWorkspaceId == other.id);
        r.EmitHostEvent({ HostEventKind::FocusAcknowledged, i, 3, L"a", {}, 1 });
        VERIFY_IS_FALSE(r.ReadSnapshot(1).selectedSession.has_value());
        r.EmitHostEvent({ HostEventKind::Focused, i, 4, {}, {}, 1 });
        VERIFY_IS_TRUE(r.ReadSnapshot(1).selectedWorkspaceId == w.id);
        r.EmitHostEvent({ HostEventKind::Transferred, i, 5, {}, {}, 2 });
        VERIFY_ARE_EQUAL(openedOrder, r.Row().openedOrder);
        VERIFY_IS_FALSE(r.ReadSnapshot(1).selectedSession.has_value());
        VERIFY_IS_TRUE(r.ReadSnapshot(2).selectedSession.has_value());
        auto saves = r.saveCount;
        for (int n = 0; n < 10; ++n)
            r.ReadSnapshot(1);
        VERIFY_ARE_EQUAL(saves, r.saveCount);
    }
    TEST_METHOD(RecentSessionFocusDoesNotReopenExitedSession)
    {
        DockSessionTestRig r;
        const auto w = r.AddWorkspace();
        const auto c = r.AddAgent(w);
        r.Submit(SessionAction::Create, L"create", {w.id, c.id, {}});
        r.Drain();
        r.CompletePrepare();
        r.CompleteOpen();
        const auto row = r.Row();
        r.EmitHostEvent({HostEventKind::Exited, *row.instance, row.lastHostSequence + 1});
        r.Submit(SessionAction::FocusRunning, L"recent-focus", row.key);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{1}, r.prepareCount);
    }
    TEST_METHOD(CancelPrepareRetiresAndLateResultDoesNotOpen)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w, AgentKind::ClaudeCode);
        r.Submit(SessionAction::Create, L"a", { w.id, c.id, {} });
        r.Drain();
        auto key = r.Row().key;
        r.Submit(SessionAction::Close, L"close", key);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.retired.size());
        r.CompletePrepare();
        VERIFY_ARE_EQUAL(size_t{ 0 }, r.openCount);
        r.Submit(SessionAction::Activate, L"retry", key);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 2 }, r.prepareCount);
        r.CompletePrepare(1);
        r.CompleteOpen();
        VERIFY_IS_TRUE(r.Row().status.phase == InstancePhase::Running);
    }
    TEST_METHOD(ClosingRejectsActivationAndCancelledCloseRestoresRunning)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        r.Submit(SessionAction::Create, L"a", { w.id, c.id, {} });
        r.Drain();
        r.CompletePrepare();
        r.CompleteOpen();
        auto row = r.Row();
        r.Submit(SessionAction::Close, L"close", row.key);
        r.Submit(SessionAction::Activate, L"b", row.key);
        r.Drain();
        VERIFY_IS_TRUE(r.Row().status.phase == InstancePhase::Closing);
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.prepareCount);
        r.EmitHostEvent({ HostEventKind::CloseCancelled, *row.instance, 2 });
        VERIFY_IS_TRUE(r.Row().status.phase == InstancePhase::Running);
        VERIFY_ARE_EQUAL(size_t{ 0 }, r.retired.size());
        r.Submit(SessionAction::Close, L"close-fails", row.key);r.Drain();
        r.EmitHostEvent({HostEventKind::CloseCancelled,*row.instance,3,L"close-fails",OperationError{L"unsafe",L"host",L"secret raw exception",true}});
        VERIFY_IS_TRUE(r.Row().status.phase==InstancePhase::Running);
        VERIFY_IS_TRUE(r.Row().operationError.has_value());
        VERIFY_IS_TRUE(r.Row().operationError->message==L"关闭终端失败，会话仍在运行");
        r.Submit(SessionAction::Close,L"close-retry",row.key);r.Drain();
        VERIFY_IS_FALSE(r.Row().operationError.has_value());
    }
    TEST_METHOD(RetryPersistencePreservesLaterRename)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        r.Submit(SessionAction::Create, L"a", { w.id, c.id, {} });
        r.Drain();
        r.CompletePrepare();
        r.failSave = true;
        r.CompleteOpen();
        auto key = r.Row().key;
        r.store->RenameSession(key.appSessionId, L"renamed");
        r.failSave = false;
        r.controller->RetryPersistence();
        r.Drain();
        VERIFY_IS_TRUE(r.store->Sessions(w.id)[0].name == L"renamed");
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.openCount);
    }
    TEST_METHOD(UnknownHistoricalIdentityNeverCreatesNewProcess)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        auto s = r.store->AddSession({ {}, w.id, c.id, L"history", {}, SessionState::Exited, false });
        r.Submit(SessionAction::Activate, L"a", { w.id, c.id, s.id });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 0 }, r.prepareCount);
    }
    TEST_METHOD(LatePrepareAfterDestructionIsSafe)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        r.Submit(SessionAction::Create, L"a", { w.id, c.id, {} });
        r.Drain();
        r.controller.reset();
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.retired.size());
        r.CompletePrepare();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.discardCount);
        VERIFY_ARE_EQUAL(size_t{ 0 }, r.openCount);
    }
    TEST_METHOD(ProductionConstructorAllocatesAndRetiresRealContext)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        r.controller.reset();
        std::deque<std::function<void()>> runtimeQueue;
        auto queue = [&](auto fn) { r.queue.push_back(fn); };
        auto runtime = std::make_shared<DockCliRuntime>(L"E:/runtime", [](const CliProcessRequest&, const CancelToken&) { return CliProcessReply{}; }, [&](auto fn) { runtimeQueue.push_back(fn); }, queue);
        auto contexts = std::make_shared<DockTerminalContextRegistry>();
        auto host = std::make_shared<DockTerminalHost>(runtime, TerminalBackend{}, queue);
        r.controller = std::make_unique<DockSessionController>(r.store, runtime, host, contexts, (r.root / L"private").wstring(), queue);
        r.Submit(SessionAction::Create, L"real", { w.id, c.id, {} });
        r.Drain();
        auto instance = *r.Row().instance;
        VERIFY_IS_TRUE(contexts->Find(instance) != nullptr);
        VERIFY_ARE_EQUAL(size_t{ 1 }, runtimeQueue.size());
        runtimeQueue.front()();
        runtimeQueue.pop_front();
        r.Drain();
        VERIFY_IS_TRUE(contexts->Find(instance) == nullptr);
        VERIFY_IS_TRUE(r.Row().status.phase == InstancePhase::Failed);
        VERIFY_IS_TRUE(r.Row().operationError.has_value());
        VERIFY_IS_TRUE(r.Row().operationError->message == L"客户端启动准备失败，请检查配置");
    }
    TEST_METHOD(PrepareTimeoutReportsTimeoutErrorCodeAndMessage)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        std::deque<std::function<void()>> runtimeQueue;
        auto queue = [&](auto fn) { r.queue.push_back(fn); };
        auto runtime = std::make_shared<DockCliRuntime>(L"E:/runtime", [](const CliProcessRequest&, const CancelToken&) {
            CliProcessReply reply;
            reply.started = true;
            reply.timedOut = true;
            return reply;
        }, [&](auto fn) { runtimeQueue.push_back(fn); }, queue);
        auto contexts = std::make_shared<DockTerminalContextRegistry>();
        auto host = std::make_shared<DockTerminalHost>(runtime, TerminalBackend{}, queue);
        r.controller = std::make_unique<DockSessionController>(r.store, runtime, host, contexts, (r.root / L"private").wstring(), queue);
        r.Submit(SessionAction::Create, L"real-timeout", { w.id, c.id, {} });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, runtimeQueue.size());
        runtimeQueue.front()();
        runtimeQueue.pop_front();
        r.Drain();
        VERIFY_IS_TRUE(r.Row().status.phase == InstancePhase::Failed);
        VERIFY_IS_TRUE(r.Row().operationError.has_value());
        VERIFY_IS_TRUE(r.Row().operationError->code == L"prepare_timeout");
        VERIFY_IS_TRUE(r.Row().operationError->message == L"客户端启动准备超时，请稍后重试");
    }
    TEST_METHOD(RefreshReadsCatalogWithoutStartingProcess)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        r.Submit(SessionAction::Refresh, L"refresh", { w.id, c.id, {} });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.listCount);
        VERIFY_ARE_EQUAL(size_t{ 0 }, r.prepareCount);
        VERIFY_ARE_EQUAL(size_t{ 0 }, r.openCount);
    }
    TEST_METHOD(PeriodicRefreshFollowsWindowSelectionAndSkipsPendingSync)
    {
        DockSessionTestRig r;
        const auto first = r.AddWorkspace(L"first");
        const auto second = r.AddWorkspace(L"second");
        const auto firstAgent = r.AddAgent(first);
        const auto selectedAgent = r.AddAgent(first, AgentKind::ClaudeCode);
        const auto secondAgent = r.AddAgent(second);
        r.pauseList = true;

        r.controller->SelectWorkspaceView(1, first.id);
        r.controller->SelectWorkspaceView(2, second.id);
        r.controller->RefreshSelectedCatalog(1);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.listCount);
        VERIFY_IS_TRUE(r.catalogRequests.at(0).agentId == firstAgent.id);

        r.controller->RefreshSelectedCatalog(1);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.listCount);

        r.controller->SelectAgentView(1, first.id, selectedAgent.id);
        r.controller->RefreshSelectedCatalog(1);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 2 }, r.listCount);
        VERIFY_IS_TRUE(r.catalogRequests.at(1).agentId == selectedAgent.id);

        r.controller->RefreshSelectedCatalog(2);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 3 }, r.listCount);
        VERIFY_IS_TRUE(r.catalogRequests.at(2).workspaceId == second.id);
        VERIFY_IS_TRUE(r.catalogRequests.at(2).agentId == secondAgent.id);

        r.catalogReplies.at(2)({ true, second.id, secondAgent.id, {}, {}, true, L"revision", {} });
        r.controller->SelectWorkspaceView(1, second.id);
        r.controller->SelectAgentView(1, first.id, selectedAgent.id);
        r.controller->RefreshSelectedCatalog(1);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 4 }, r.listCount);
        VERIFY_IS_TRUE(r.catalogRequests.at(3).agentId == secondAgent.id);
        VERIFY_ARE_EQUAL(size_t{ 0 }, r.prepareCount);
        VERIFY_ARE_EQUAL(size_t{ 0 }, r.openCount);
    }
    TEST_METHOD(CloseBeforeOpenCannotReportSuccessfulCreate)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        size_t succeeded = 0, failed = 0;
        r.controller->Submit({ SessionAction::Create, { L"a", { w.id, c.id, {} }, 1 }, {} }, [&](auto result) {if(result.ok) ++succeeded;else ++failed; });
        r.Drain();
        r.CompletePrepare();
        auto row = r.Row();
        r.Submit(SessionAction::Close, L"close", row.key);
        r.Drain();
        r.EmitHostEvent({ HostEventKind::Exited, *row.instance, 2 });
        VERIFY_ARE_EQUAL(size_t{ 0 }, succeeded);
        VERIFY_ARE_EQUAL(size_t{ 1 }, failed);
    }
    TEST_METHOD(QueuedPrepareAfterDestructionDiscardsRegisteredPlan)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        r.Submit(SessionAction::Create, L"a", { w.id, c.id, {} });
        r.Drain();
        const auto request = r.preparations.at(0);
        r.completions.at(0)({ true, L"queued-plan", {}, {}, {}, request.operation.operationId, request.operation.target, request.instance, {} });
        r.controller.reset();
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.discardCount);
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.retired.size());
        VERIFY_ARE_EQUAL(size_t{ 0 }, r.openCount);
    }
    TEST_METHOD(WindowSubscriptionsDeliverIndependentSelectionsAndUnsubscribe)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        std::deque<std::function<void()>> ui;
        std::vector<WorkbenchSnapshot> first, second;
        auto deliver = [&](auto task) { ui.push_back(task); };
        auto unsubscribe = r.controller->Subscribe(1, deliver, [&](auto snapshot) { first.push_back(snapshot); });
        r.controller->Subscribe(2, deliver, [&](auto snapshot) { second.push_back(snapshot); });
        r.Submit(SessionAction::Create, L"a", { w.id, c.id, {} });
        r.Drain();
        r.CompletePrepare();
        r.CompleteOpen();
        r.EmitHostEvent({ HostEventKind::Focused, *r.Row().instance, 2, {}, {}, 2 });
        while (!ui.empty())
        {
            auto task = ui.front();
            ui.pop_front();
            task();
        }
        VERIFY_IS_FALSE(first.back().selectedSession.has_value());
        VERIFY_IS_TRUE(second.back().selectedSession.has_value());
        const auto count = first.size();
        r.controller->SelectWorkspaceView(1, w.id);
        r.Drain();
        unsubscribe();
        while (!ui.empty())
        {
            auto task = ui.front();
            ui.pop_front();
            task();
        }
        VERIFY_ARE_EQUAL(count, first.size());
        const auto secondCount = second.size();
        r.controller->SelectWorkspaceView(2, w.id);
        r.Drain();
        r.controller.reset();
        while (!ui.empty())
        {
            auto task = ui.front();
            ui.pop_front();
            task();
        }
        VERIFY_ARE_EQUAL(secondCount, second.size());
    } // 验证真实 Host 关闭异常不会悬挂当前 Close 或篡改已完成 Create。Returns: 无。Raises: 断言失败。
    TEST_METHOD(RealHostCloseExceptionRestoresRunningAndCompletesCurrentClose)
    {
        DockSessionTestRig r{ true };
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w, AgentKind::ClaudeCode);
        size_t created{}, closeFailures{}, retried{};
        r.controller->Submit({ SessionAction::Create, { L"create", { w.id, c.id, {} }, 1 }, {} },
                             [&](auto result) {VERIFY_IS_TRUE(result.ok);++created; });
        r.Drain();
        r.CompletePrepare();
        r.nativeOpened(NativeTerminal{ L"native", std::make_shared<int>(1) });
        r.Drain();
        const auto row = r.Row();
        VERIFY_ARE_EQUAL(size_t{ 1 }, created);
        r.throwNativeClose = true;
        r.controller->Submit({ SessionAction::Close, { L"close-fails", row.key, 1 }, {} },
                             [&](auto result) {VERIFY_IS_FALSE(result.ok);++closeFailures; });
        r.Drain();
        VERIFY_IS_TRUE(r.Row().status.phase == InstancePhase::Running);
        VERIFY_ARE_EQUAL(size_t{ 1 }, closeFailures);
        VERIFY_ARE_EQUAL(size_t{ 1 }, created);
        VERIFY_IS_TRUE(r.hostEvents.back().operationId == L"close-fails");
        VERIFY_ARE_EQUAL(size_t{ 0 }, r.retired.size());
        r.throwNativeClose = false;
        r.controller->Submit({ SessionAction::Close, { L"close-retry", row.key, 1 }, {} },
                             [&](auto result) {VERIFY_IS_TRUE(result.ok);++retried; });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 2 }, r.nativeCloseCount);
        r.nativeClosed(true);
        r.nativeClosed(true);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, retried);
        VERIFY_ARE_EQUAL(size_t{ 1 }, closeFailures);
        VERIFY_ARE_EQUAL(size_t{ 1 }, created);
        VERIFY_IS_TRUE(r.Row().status.phase == InstancePhase::Exited);
    }
    // 真实晚 Open 后拒绝关闭证明进程已启动；退出后未知身份禁止 New。Returns: 无。Raises: 断言失败。
    TEST_METHOD(RealHostLateOpenCancelledCloseThenExitNeverStartsUnknownIdentity)
    {
        DockSessionTestRig r{ true };
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w, AgentKind::ClaudeCode);
        r.Submit(SessionAction::Create, L"create", { w.id, c.id, {} });
        r.Drain();
        r.CompletePrepare();
        const auto row = r.Row();
        r.Submit(SessionAction::Close, L"cancel-opening", row.key);
        r.Drain();
        r.nativeOpened(NativeTerminal{ L"late-native", std::make_shared<int>(1) });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.nativeCloseCount);
        r.nativeClosed(false);
        r.Drain();
        VERIFY_IS_TRUE(r.hostEvents.back().kind == HostEventKind::CloseCancelled);
        VERIFY_IS_TRUE(r.hostEvents.back().operationId == L"cancel-opening");
        VERIFY_IS_TRUE(r.Row().status.phase == InstancePhase::Running);
        r.host->Exited(*row.instance);
        r.Drain();
        size_t refused{};
        r.controller->Submit({ SessionAction::Activate, { L"retry", row.key, 1 }, {} },
                             [&](auto result) {if(!result.ok)++refused; });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.prepareCount);
        VERIFY_ARE_EQUAL(size_t{ 1 }, refused);
        VERIFY_IS_TRUE(r.Row().status.everOpened);
    } // 晚 native 成功再成功关闭仍有真实启动事实。Returns: 无。Raises: 断言失败。
    TEST_METHOD(RealHostLateOpenSuccessfullyClosedNeverStartsUnknownIdentity)
    {
        DockSessionTestRig r{ true };
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w, AgentKind::ClaudeCode);
        r.Submit(SessionAction::Create, L"create", { w.id, c.id, {} });
        r.Drain();
        r.CompletePrepare();
        auto row = r.Row();
        r.Submit(SessionAction::Close, L"close", row.key);
        r.Drain();
        r.nativeOpened(NativeTerminal{ L"late", std::make_shared<int>(1) });
        r.nativeClosed(true);
        r.Drain();
        VERIFY_IS_TRUE(r.Row().status.phase == InstancePhase::Exited);
        r.Submit(SessionAction::Activate, L"retry", row.key);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.prepareCount);
        VERIFY_IS_TRUE(r.Row().status.everOpened);
    }
    // 调用过 backend.open 后空返回或异常都不能证明未启动。Returns: 无。Raises: 断言失败。
    TEST_METHOD(RealHostUncertainOpenFailureNeverBlindlyStartsNew)
    {
        for (bool throws : { false, true })
        {
            DockSessionTestRig r{ true };
            auto w = r.AddWorkspace();
            auto c = r.AddAgent(w);
            r.throwNativeOpen = throws;
            r.Submit(SessionAction::Create, L"create", { w.id, c.id, {} });
            r.Drain();
            r.CompletePrepare();
            if (!throws)
            {
                r.nativeOpened(std::nullopt);
                r.Drain();
            }
            const auto row = r.Row();
            VERIFY_IS_TRUE(row.status.phase == InstancePhase::Failed);
            r.Submit(SessionAction::Activate, L"retry", row.key);
            r.Drain();
            VERIFY_ARE_EQUAL(size_t{ 1 }, r.prepareCount);
        }
    }
    // 消费前取消未尝试原生启动，重试可以使用 New。Returns: 无。Raises: 断言失败。
    TEST_METHOD(RealHostCancelledBeforeConsumptionCanStartNew)
    {
        DockSessionTestRig r{ true };
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        r.pauseConsume = true;
        r.Submit(SessionAction::Create, L"create", { w.id, c.id, {} });
        r.Drain();
        r.CompletePrepare();
        auto row = r.Row();
        r.Submit(SessionAction::Close, L"close", row.key);
        r.Drain();
        r.consumeLater();
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 0 }, r.nativeOpenCount);
        VERIFY_IS_FALSE(r.Row().status.everOpened);
        r.pauseConsume = false;
        r.Submit(SessionAction::Activate, L"retry", row.key);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 2 }, r.prepareCount);
        VERIFY_IS_TRUE(r.preparations[1].mode == PrepareMode::New);
        r.CompletePrepare(1);
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.nativeOpenCount);
    }
    // Focus 被关闭打断时必须完成一次，关闭取消/成功、回调早晚都不能挂起或抢焦点。
    // Returns: 无。Raises: 断言失败。
    TEST_METHOD(RealHostCloseTerminatesPendingFocusAcrossAllCompletionOrders)
    {
        for (bool closeSucceeds : { false, true })
            for (bool focusFirst : { true, false })
                for (bool focused : { true, false })
                {
                    DockSessionTestRig r{ true };
                    auto w = r.AddWorkspace();
                    auto c = r.AddAgent(w);
                    r.Submit(SessionAction::Create, L"create", { w.id, c.id, {} });
                    r.Drain();
                    r.CompletePrepare();
                    r.nativeOpened(NativeTerminal{ L"running", std::make_shared<int>(1) });
                    r.Drain();
                    auto row = r.Row();
                    r.pauseNativeFocus = true;
                    size_t completed{}, successful{};
                    SessionCommand activate{ SessionAction::Activate, { L"focus", row.key, 1 }, {} };
                    r.controller->Submit(activate, [&](auto result) {++completed;if(result.ok)++successful;else VERIFY_IS_TRUE(result.error && result.error->code==L"Superseded"); });
                    r.Drain();
                    r.Submit(SessionAction::Close, L"close", row.key);
                    r.Drain();
                    if (focusFirst)
                    {
                        r.nativeFocused(focused);
                        r.Drain();
                    }
                    r.nativeClosed(closeSucceeds);
                    r.Drain();
                    if (!focusFirst)
                    {
                        r.nativeFocused(focused);
                        r.Drain();
                    }
                    VERIFY_ARE_EQUAL(size_t{ 1 }, completed);
                    VERIFY_ARE_EQUAL(size_t{ 0 }, successful);
                    VERIFY_IS_FALSE(r.ReadSnapshot().selectedSession.has_value());
                    r.nativeFocused(focused);
                    r.Drain();
                    VERIFY_ARE_EQUAL(size_t{ 1 }, completed);
                    r.controller->Submit(activate, [&](auto result) {++completed;VERIFY_IS_FALSE(result.ok); });
                    r.Drain();
                    VERIFY_ARE_EQUAL(size_t{ 2 }, completed);
                }
    } // v1 Load 将活动状态改为 Exited，但不能据此推断从未启动。
    // Returns: 无。Raises: 断言失败。
    TEST_METHOD(ReloadedUnknownNativeIdentityRemainsUncertainAndNeverStartsNew)
    {
        for (auto phase : { SessionState::Starting, SessionState::Running, SessionState::Exited, SessionState::Failed })
        {
            DockSessionTestRig r;
            auto w = r.AddWorkspace();
            auto c = r.AddAgent(w, AgentKind::ClaudeCode);
            auto session = r.store->AddSession({ {}, w.id, c.id, L"persisted", {}, phase, false });
            r.store->Save();
            r.ReloadControllerFromDisk();
            if (phase == SessionState::Starting || phase == SessionState::Running)
                VERIFY_IS_TRUE(r.store->Sessions(w.id)[0].state == SessionState::Exited);
            size_t refused{};
            r.controller->Submit({ SessionAction::Activate, { L"reloaded", { w.id, c.id, session.id }, 1 }, {} },
                                 [&](auto result) {if(!result.ok)++refused; });
            r.Drain();
            VERIFY_ARE_EQUAL(size_t{ 0 }, r.prepareCount);
            VERIFY_ARE_EQUAL(size_t{ 1 }, refused);
            VERIFY_IS_TRUE(r.Row().status.startup == NativeStartup::Attempted);
            VERIFY_IS_FALSE(r.Row().status.everOpened);
        }
    }
    // 重新装载的确定原生身份仍允许精确 Resume。Returns: 无。Raises: 断言失败。
    TEST_METHOD(ReloadedKnownNativeIdentityUsesExactResume)
    {
        DockSessionTestRig r;
        auto w = r.AddWorkspace();
        auto c = r.AddAgent(w);
        auto session = r.store->AddSession({ {}, w.id, c.id, L"persisted", L"known-native", SessionState::Running, false });
        r.store->Save();
        r.ReloadControllerFromDisk();
        r.Submit(SessionAction::Activate, L"resume", { w.id, c.id, session.id });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.prepareCount);
        VERIFY_IS_TRUE(r.preparations[0].mode == PrepareMode::Resume);
        VERIFY_IS_TRUE(r.preparations[0].nativeId == L"known-native");
    }
    TEST_METHOD(AntigravityCatalogSyncImportsAndRenamesSessions)
    {
        DockSessionTestRig r;
        const auto w = r.AddWorkspace();
        const auto c = r.AddAgent(w, AgentKind::Antigravity);
        r.pauseList = true;

        r.Submit(SessionAction::Refresh, L"agy-refresh-1", { w.id, c.id, {} });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.listCount);
        r.catalogReplies.at(0)({ true, w.id, c.id,
            { { L"11111111-1111-4111-8111-111111111111", L"初始名称", w.path, false, 1000, 2000 } },
            {}, true, L"rev-1", {} });
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 1 }, r.store->Sessions(w.id).size());
        VERIFY_ARE_EQUAL(std::wstring{ L"初始名称" }, r.store->Sessions(w.id)[0].name);

        r.controller->SelectWorkspaceView(1, w.id);
        r.controller->SelectAgentView(1, w.id, c.id);
        r.controller->RefreshSelectedCatalog(1);
        r.Drain();
        VERIFY_ARE_EQUAL(size_t{ 2 }, r.listCount);
        r.catalogReplies.at(1)({ true, w.id, c.id,
            { { L"11111111-1111-4111-8111-111111111111", L"改名后标题", w.path, false, 1000, 3000 } },
            {}, true, L"rev-2", {} });
        r.Drain();
        VERIFY_ARE_EQUAL(std::wstring{ L"改名后标题" }, r.store->Sessions(w.id)[0].name);
    }
    TEST_METHOD(ReorderClientsUpdatesSnapshotOrder)
    {
        DockSessionTestRig r;
        const auto w = r.AddWorkspace();
        const auto c1 = r.AddAgent(w, AgentKind::Codex);
        const auto c2 = r.AddAgent(w, AgentKind::ClaudeCode);
        const auto c3 = r.AddAgent(w, AgentKind::Antigravity);

        std::optional<OperationResult> reorderResult;
        SessionCommand cmd{ SessionAction::ReorderClients, { L"reorder-1", { w.id, {}, {} }, 1 } };
        cmd.orderedClientIds = { c3.id, c1.id, c2.id };
        r.controller->Submit(std::move(cmd), [&](OperationResult result) { reorderResult = std::move(result); });
        r.Drain();

        VERIFY_IS_TRUE(reorderResult.has_value() && reorderResult->ok);
        const auto clients = r.store->Clients(w.id);
        VERIFY_ARE_EQUAL(size_t{ 3 }, clients.size());
        VERIFY_ARE_EQUAL(c3.id, clients[0].id);
        VERIFY_ARE_EQUAL(c1.id, clients[1].id);
        VERIFY_ARE_EQUAL(c2.id, clients[2].id);
    }
};


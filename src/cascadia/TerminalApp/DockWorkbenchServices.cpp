#include "pch.h"
#include "DockAgentPolicy.h"
#include "DockWorkbenchServices.h"
#include "DockActiveSessions.h"
#include <AgentDockLog.h>
#include <condition_variable>
#include <deque>
#include <thread>
#include <shlobj.h>
#include <winrt/Windows.System.Threading.h>

namespace agent_dock
{
    namespace
    {
        struct Queue
        {
            std::mutex gate;
            std::condition_variable ready;
            std::deque<std::function<void()>> tasks;
            bool stopped{};
        };
        // 队列线程仅持有纯 C++ 状态；析构关闭入口并放弃未执行任务，不在 UI 等待外部进程。
        struct Worker
        {
            std::shared_ptr<Queue> queue{std::make_shared<Queue>()};
            Worker()
            {
                std::thread([q=queue] {
                    winrt::init_apartment(winrt::apartment_type::multi_threaded);
                    for (;;)
                    {
                        std::function<void()> action;
                        { std::unique_lock lock{q->gate}; q->ready.wait(lock,[&]{return q->stopped || !q->tasks.empty();});
                          if(q->stopped) break; action=std::move(q->tasks.front());q->tasks.pop_front(); }
                        try { action(); } catch (...) { diagnostics::Log(diagnostics::Level::Error, "workbench", "worker-action-failed"); LOG_CAUGHT_EXCEPTION(); }
                    }
                    winrt::uninit_apartment();
                }).detach();
            }
            ~Worker()
            {
                std::deque<std::function<void()>> abandoned;
                { std::lock_guard lock{queue->gate};queue->stopped=true;abandoned.swap(queue->tasks); }
                queue->ready.notify_one();
            }
            CliScheduler Scheduler()
            {
                return [weak=std::weak_ptr<Queue>{queue}](auto action) {
                    const auto q=weak.lock();if(!q)return;
                    { std::lock_guard lock{q->gate};if(q->stopped)return;q->tasks.push_back(std::move(action)); }
                    q->ready.notify_one();
                };
            }
        };
        std::mutex sharedGate;
        std::shared_ptr<DockWorkbenchServices> sharedService;
        // 仅识别当前用户产品安装前缀内的既有记录，不把旧 PATH 任意入口当作托管回退。
        // Args: record 为已核验完整性候选。Returns: 是否为无重解析的固定 shim 与前缀内可执行文件。Raises: 无。
        bool IsManagedBootstrapEntry(const BootstrapRecord& record)
        {
            wchar_t profile[32768]{};const auto length=GetEnvironmentVariableW(L"USERPROFILE",profile,ARRAYSIZE(profile));if(!length || length>=ARRAYSIZE(profile))return false;
            const auto prefix=(std::filesystem::path{profile}/L".agent-dock"/L"cli").lexically_normal();
            const wchar_t* name=nullptr;switch(record.client.kind){case AgentKind::Codex:name=L"codex.cmd";break;case AgentKind::ClaudeCode:name=L"claude.cmd";break;case AgentKind::OpenCode:name=L"opencode.cmd";break;case AgentKind::Dsh:name=L"dsh.cmd";break;default:return false;}
            const auto configured=std::filesystem::path{record.client.configuredPath}.lexically_normal();const auto resolved=std::filesystem::path{record.resolvedExecutable}.lexically_normal();
            if(configured!=prefix/name || resolved.wstring().rfind(prefix.wstring()+L"\\",0)!=0)return false;
            for(auto target:{configured,resolved})for(;;){const auto attributes=GetFileAttributesW(target.c_str());if(attributes==INVALID_FILE_ATTRIBUTES || (attributes&FILE_ATTRIBUTE_REPARSE_POINT))return false;if(target==prefix)break;const auto parent=target.parent_path();if(parent==target || parent.empty())return false;target=parent;}
            return true;
        }
    }
    struct DockWorkbenchServices::State
    {
        std::shared_ptr<Worker> worker;
        std::shared_ptr<Worker> cliWorker;
        CliScheduler post;
        std::shared_ptr<DockCliRuntime> runtime;
        std::shared_ptr<DockTerminalContextRegistry> contexts;
        std::shared_ptr<DockPageTerminalBackend> router;
        std::shared_ptr<DockTerminalHost> host;
        std::shared_ptr<DockSessionController> controller;
        std::shared_ptr<DockAgentBootstrap> bootstrap;
        std::shared_ptr<Worker> bootstrapWorker{std::make_shared<Worker>()};
        std::map<uint64_t, std::weak_ptr<BootstrapEndpoint>> bootstrapEndpoints;
        std::map<uint64_t, std::weak_ptr<std::atomic_bool>> windowSubscriptions;
        uint64_t currentWindow{};
        winrt::Windows::System::Threading::ThreadPoolTimer catalogTimer{ nullptr };
        winrt::Windows::System::Threading::ThreadPoolTimer activeSessionsTimer{ nullptr };
        ActiveSessionSnapshotGuard activeSessionsGuard;
        ~State()
        {
            try
            {
                if (catalogTimer) catalogTimer.Cancel();
                if (activeSessionsTimer) activeSessionsTimer.Cancel();
            }
            CATCH_LOG()
        }

        // 任务在控制队列读取最近激活的存活窗口。Returns: 窗口 ID，无窗口时返回 0。
        uint64_t CurrentWindow() const
        {
            const auto alive = [](const auto& entry) {
                const auto active = entry.second.lock();
                return active && active->load();
            };
            const auto current = windowSubscriptions.find(currentWindow);
            if (current != windowSubscriptions.end() && alive(*current)) return current->first;
            const auto first = std::find_if(windowSubscriptions.begin(), windowSubscriptions.end(), alive);
            return first == windowSubscriptions.end() ? 0 : first->first;
        }
        std::map<std::wstring,std::wstring> bootstrapSources;
        struct Reuse {
            OperationContext source;AgentKind kind;std::wstring path;CancelToken cancel;
            std::weak_ptr<std::atomic_bool> windowToken;
            std::optional<BootstrapReuseResult> result;
            std::vector<std::function<void(BootstrapReuseResult,std::optional<OperationError>)>> callbacks;
            std::optional<OperationError> error;
            // 完成本次复检一次并保留实际业务错误。Args: value/failure 为结果。Returns: 无。Raises: 订阅者异常。
            void Finish(BootstrapReuseResult value,std::optional<OperationError> failure={}){if(result)return;result=value;error=std::move(failure);auto notify=std::move(callbacks);for(const auto& callback:notify)callback(value,error);}
        };
        std::map<std::wstring,std::shared_ptr<Reuse>> reuse;
        std::wstring runtimeRoot;
        std::wstring privateRoot;
        std::shared_ptr<const std::vector<WorkspaceView>> startupWorkspaces;
        // 在串行队列核验原窗口和项目，不依赖当前选择。Args: source 固定来源。Returns: 是否可提交。Raises: 无。
        bool ReuseSourceAlive(const OperationContext& source)
        {
            if(!controller || source.operationId.empty() || !source.target.agentId.empty() || !source.target.appSessionId.empty() || !router->IsRegistered(source.originWindowId))return false;
            const auto found=windowSubscriptions.find(source.originWindowId);if(found==windowSubscriptions.end())return false;
            const auto active=found->second.lock();if(!active || !active->load())return false;
            if(const auto operation=reuse.find(source.operationId);operation!=reuse.end()){
                const auto original=operation->second->windowToken.lock();
                if(operation->second->cancel.IsCancelled() || !original || !original->load())return false;
            }
            const auto snapshot=controller->ReadSnapshot(source.originWindowId);
            return std::any_of(snapshot.workspaces.begin(),snapshot.workspaces.end(),[&](const auto& w){return w.id==source.target.workspaceId;});
        }
        std::optional<OperationError> error;
        std::atomic<WorkbenchModelPhase> modelPhase{WorkbenchModelPhase::Loading};
    };
    std::shared_ptr<DockWorkbenchServices> DockWorkbenchServices::Create(WorkbenchRoots roots, CliScheduler worker)
    {
        diagnostics::Log(diagnostics::Level::Debug, "workbench", "services-create");
        auto service=std::make_shared<DockWorkbenchServices>();auto s=std::make_shared<State>();service->_state=s;
        auto execute=worker;
        if(!worker){s->worker=std::make_shared<Worker>();worker=s->worker->Scheduler();s->cliWorker=std::make_shared<Worker>();execute=s->cliWorker->Scheduler();}
        s->post=worker;s->runtimeRoot=roots.runtime;s->privateRoot=roots.privateRoot;
        // 外部 CLI 只在专用串行线程执行；结果和全部 Controller/Host 意图仍回控制队列。
        s->runtime=std::make_shared<DockCliRuntime>(roots.runtime,execute,worker);
        s->contexts=std::make_shared<DockTerminalContextRegistry>();
        s->router=std::make_shared<DockPageTerminalBackend>(s->contexts);
        s->host=std::make_shared<DockTerminalHost>(s->runtime,s->router->AsBackend(),worker);
        worker([s,roots,worker] {
            try
            {
                std::filesystem::create_directories(roots.privateRoot);
                auto store=std::make_shared<DockStore>((std::filesystem::path{roots.privateRoot}/L"workbench.json").wstring());
                s->controller=std::make_shared<DockSessionController>(store,s->runtime,s->host,s->contexts,
                    (std::filesystem::path{roots.privateRoot}/L"sessions").wstring(),worker,std::function<TerminalCaptureCallbacks(OperationContext,InstanceKey)>{},[weak=std::weak_ptr<State>{s}](const OperationContext& source){const auto state=weak.lock();return state && state->ReuseSourceAlive(source);});
                s->startupWorkspaces = std::make_shared<const std::vector<WorkspaceView>>(s->controller->ReadStartupWorkspaces());
                const auto weak = std::weak_ptr<State>{s};
                // 准备和清理在专用后台队列，交互执行由固定来源窗口的 ConPTY 完成。
                const auto execute = [weak, roots](BootstrapView view, CancelToken cancel, std::wstring operation, std::function<void(Json::Value)> done) {
                    const auto state = weak.lock(); if (!state) return;
                    std::shared_ptr<BootstrapEndpoint> endpoint;
                    for(const auto& source:view.sources)if(!source.cancelled && !source.submitted)if(auto candidate=state->bootstrapEndpoints[source.operation.originWindowId].lock()){endpoint=std::move(candidate);break;}
                    if (!endpoint) { done(Json::Value{}); return; }
                    state->bootstrapWorker->Scheduler()([weak, roots, view, cancel, operation, endpoint, done] {
                        BootstrapExecution execution;
                        try { execution = PrepareBootstrapExecution(view, roots.runtime, (std::filesystem::path{roots.privateRoot}/L"bootstrap").wstring(), operation, cancel); }
                        catch (const std::exception& error) {
                            Json::Value failure; failure["ok"]=false; failure["error"]["code"]=std::string{error.what()}=="RuntimeResourceMissing"?"RuntimeResourceMissing":"BootstrapFailed";
                            if(auto state=weak.lock()) state->post([done,failure]{done(failure);}); return;
                        }
                        const auto accepted=endpoint->dispatch([weak, endpoint, execution, cancel, done] {
                            endpoint->run(execution,cancel,[weak,execution,cancel,done](std::string result) {
                                if(auto state=weak.lock()) state->bootstrapWorker->Scheduler()([weak,execution,cancel,done,result=std::move(result)] {
                                    CleanupBootstrapExecution(execution);
                                    Json::Value value; std::istringstream stream{result};
                                    try { stream>>value; } catch(...) {}
                                    if(cancel.IsCancelled()) value=Json::Value{};
                                    if(auto state=weak.lock())state->post([done,value]{done(value);});
                                });
                            });
                        });
                        if(!accepted) { CleanupBootstrapExecution(execution); if(auto state=weak.lock())state->post([done]{done(Json::Value{});}); }
                    });
                };
                const auto errorOf=[](const Json::Value& value) { const auto code=value["error"]["code"].isString()?winrt::to_hstring(value["error"]["code"].asString()):winrt::hstring{L"BootstrapFailed"}; return OperationError{std::wstring{code},L"bootstrap",std::wstring{code},false}; };
                BootstrapPorts ports;
                ports.probe=[execute,errorOf](auto view,auto cancel,auto done) {
                    execute(view,cancel,L"probe",[done,errorOf](const Json::Value& value) {
                        ProbeReply reply;
                        const auto& probe=value["probe"]; const auto& caps=probe["capabilities"];
                        if(value["ok"].isBool() && value["ok"].asBool() && probe["resolvedExecutable"].isString() && probe["configuredPath"].isString() && probe["version"].isString() && caps["newSession"].isBool() && caps["resumeExact"].isBool()) {
                            reply.ok=true; reply.configuredPath=winrt::to_hstring(probe["configuredPath"].asString()); reply.resolvedExecutable=winrt::to_hstring(probe["resolvedExecutable"].asString()); reply.version=winrt::to_hstring(probe["version"].asString());
                            reply.capabilities={caps["listSessions"].asBool(),caps["newSession"].asBool(),caps["resumeExact"].asBool(),caps["identityEvents"].asBool(),caps["titleEvents"].asBool(),caps["gracefulExit"].asBool()};
                        } else reply.error=errorOf(value);
                        done(reply);
                    });
                };
                ports.plan=[execute,errorOf](auto view,auto cancel,auto done) {
                    execute(view,cancel,L"plan",[done,errorOf](const Json::Value& value) {
                        InstallationReply reply; const auto& wire=value["strategy"];
                        if(value["ok"].isBool() && value["ok"].asBool() && wire["scope"]=="user" && wire["steps"].isArray() && !wire["steps"].empty() && value["installationPlanId"].isString()) {
                            InstallationStrategy strategy; strategy.title=winrt::to_hstring(wire["title"].asString()); strategy.officialSource=winrt::to_hstring(wire["officialSource"].asString()); strategy.scope=L"user";
                            for(const auto& item:wire["prerequisites"])strategy.prerequisites.push_back(std::wstring{winrt::to_hstring(item.asString())});
                            for(const auto& item:wire["steps"]) { InstallationStep step; step.tool=winrt::to_hstring(item["tool"].asString()); step.description=winrt::to_hstring(item["description"].asString()); for(const auto& arg:item["argv"])step.argv.push_back(std::wstring{winrt::to_hstring(arg.asString())}); strategy.steps.push_back(std::move(step)); }
                            reply.ok=true; reply.strategy=std::move(strategy); reply.launchPlanId=std::wstring{winrt::to_hstring(value["installationPlanId"].asString())};
                        } else reply.error=errorOf(value); done(reply);
                    });
                };
                ports.install=[execute,errorOf](auto view,auto cancel,auto done) {
                    execute(view,cancel,L"install",[done,errorOf](const Json::Value& value) {
                        BootstrapInstallReply reply; reply.ok=value["ok"].isBool() && value["ok"].asBool() && value["configuredPath"].isString();
                        if(reply.ok)reply.configuredPath=winrt::to_hstring(value["configuredPath"].asString()); else reply.error=errorOf(value); done(reply);
                    });
                };
                ports.sourceExists=[weak](const OperationContext& source) {
                    const auto state=weak.lock(); if(!state || !state->controller)return false;
                    const auto found=state->windowSubscriptions.find(source.originWindowId);
                    if(found==state->windowSubscriptions.end())return false;
                    const auto alive=found->second.lock();
                    if(!alive || !alive->load() || source.operationId.empty() || !source.target.agentId.empty() || !source.target.appSessionId.empty())return false;
                    const auto snapshot=state->controller->ReadSnapshot(source.originWindowId);
                    return std::any_of(snapshot.workspaces.begin(),snapshot.workspaces.end(),[&](const auto& workspace){return workspace.id==source.target.workspaceId;});
                };
                ports.submit=[weak](SessionCommand command){if(auto state=weak.lock())state->controller->Submit(std::move(command));};
                ports.record=[roots](BootstrapView view){try{SaveBootstrapRecord(view,(std::filesystem::path{roots.privateRoot}/L"bootstrap-records"/(std::to_wstring(static_cast<int>(view.client.kind))+L".json")).wstring());}catch(...){LOG_CAUGHT_EXCEPTION();}};
                ports.focus=[weak](std::wstring id) {
                    if(auto state=weak.lock())if(auto view=state->bootstrap->Read(id))if(auto endpoint=state->bootstrapEndpoints[view->sources.front().operation.originWindowId].lock())endpoint->dispatch(endpoint->focus);
                };
                s->bootstrap=std::make_shared<DockAgentBootstrap>(std::move(ports));
                s->bootstrap->Subscribe([weak](BootstrapView view) {
                    if(auto state=weak.lock())for(const auto& source:view.sources)if(auto endpoint=state->bootstrapEndpoints[source.operation.originWindowId].lock())endpoint->dispatch([endpoint,view]{endpoint->changed(view);});
                });
                s->modelPhase.store(WorkbenchModelPhase::Ready);
                s->controller->RefreshCatalog(0);
                if (s->worker)
                {
                    try
                    {
                        s->catalogTimer = winrt::Windows::System::Threading::ThreadPoolTimer::CreatePeriodicTimer([weak](const auto&) {
                            if (const auto state = weak.lock())
                            {
                                state->post([weak] {
                                    if (const auto state = weak.lock())
                                    {
                                        const auto window = state->CurrentWindow();
                                        if (window) state->controller->RefreshSelectedCatalog(window, [weak, window] {
                                            const auto state = weak.lock();
                                            return state && state->CurrentWindow() == window;
                                        });
                                    }
                                });
                            }
                        }, std::chrono::seconds{ 30 });
                        // 守护定时任务：每 15 秒保存当前运行中的最近活跃会话快照；窗口销毁或尚未活跃时不误覆盖。
                        s->activeSessionsTimer = winrt::Windows::System::Threading::ThreadPoolTimer::CreatePeriodicTimer([weak](const auto&) {
                            if (const auto state = weak.lock())
                            {
                                state->post([weak] {
                                    if (const auto state = weak.lock(); state && state->controller)
                                    {
                                        const auto window = state->CurrentWindow();
                                        if (!window) return;
                                        try
                                        {
                                            const auto snapshot = state->controller->ReadSnapshot(window);
                                            const auto running = CollectRunningSessions(snapshot);
                                            if (state->activeSessionsGuard.ShouldPersist(running))
                                            {
                                                SaveActiveSessions(ActiveSessionsPath(), running);
                                            }
                                        }
                                        catch (...)
                                        {
                                            LOG_CAUGHT_EXCEPTION();
                                        }
                                    }
                                });
                            }
                        }, std::chrono::seconds{ 15 });
                    }
                    catch (...)
                    {
                        diagnostics::Log(diagnostics::Level::Error, "workbench", "periodic-catalog-timer-failed");
                        LOG_CAUGHT_EXCEPTION();
                    }
                }
            }
            catch (...)
            {
                s->controller.reset();
                s->error=OperationError{L"store-load",L"load",L"无法读取工作区登记",true};
                s->modelPhase.store(WorkbenchModelPhase::Failed);
            }
        });
        return service;
    }
    std::shared_ptr<DockWorkbenchServices> DockWorkbenchServices::Shared()
    {
        std::lock_guard lock{sharedGate};
        if(!sharedService)
        {
            wchar_t executable[32768]{};const auto size=GetModuleFileNameW(nullptr,executable,ARRAYSIZE(executable));
            if(!size || size==ARRAYSIZE(executable))throw std::runtime_error{"Runtime root unavailable"};
            PWSTR profile{};THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile,0,nullptr,&profile));
            auto cleanup=wil::scope_exit([&]{CoTaskMemFree(profile);});
            sharedService=Create({std::filesystem::path{executable}.parent_path().wstring(),(std::filesystem::path{profile}/L".agent-dock").wstring()});
        }
        return sharedService;
    }
    std::wstring DockWorkbenchServices::RuntimeRoot() const { return _state->runtimeRoot; }
    std::wstring DockWorkbenchServices::PrivateRoot() const { return _state->privateRoot; }
    std::shared_ptr<DockPageTerminalBackend> DockWorkbenchServices::Router() const {return _state->router;}
    std::shared_ptr<DockTerminalHost> DockWorkbenchServices::Host() const {return _state->host;}
    std::shared_ptr<DockTerminalContextRegistry> DockWorkbenchServices::Contexts() const {return _state->contexts;}
    std::shared_ptr<const std::vector<WorkspaceView>> DockWorkbenchServices::StartupWorkspaces() const
    {
        if (_state->modelPhase.load() == WorkbenchModelPhase::Ready)
        {
            return _state->startupWorkspaces;
        }
        return {};
    }
    void DockWorkbenchServices::TryQuickAddAgent(OperationContext source, AgentKind kind, std::function<void(BootstrapReuseResult, std::optional<OperationError>)> done)
    {
        _state->post([s = _state, source = std::move(source), kind, done = std::move(done)]() mutable {
            if (!IsDockAgentEnabled(kind))
            {
                done(BootstrapReuseResult::RegistrationFailed, OperationError{ L"agent_disabled", L"bootstrap", L"此 Agent 类型尚未开放", false });
                return;
            }
            if (!s->controller || !s->ReuseSourceAlive(source))
            {
                done(BootstrapReuseResult::SourceGone, {});
                return;
            }
            const auto recordPath = (std::filesystem::path{ s->privateRoot } / L"bootstrap-records" / (std::to_wstring(static_cast<int>(kind)) + L".json")).wstring();
            const auto record = LoadBootstrapRecord(recordPath, kind, L"");
            if (!record)
            {
                done(BootstrapReuseResult::MaintenanceRequired, {});
                return;
            }
            const auto entry = !record->resolvedExecutable.empty() ? record->resolvedExecutable : record->client.configuredPath;
            std::error_code ec;
            if (entry.empty() || !std::filesystem::path{ entry }.is_absolute() || !std::filesystem::is_regular_file(entry, ec) || ec)
            {
                done(BootstrapReuseResult::MaintenanceRequired, {});
                return;
            }
            const auto version = record->version.empty() ? L"verified" : record->version;
            s->controller->Submit(
                { SessionAction::AddAgent, source, AgentRegistration{ kind, entry, true, version }, {} },
                [weak = std::weak_ptr<State>{ s }, source, done = std::move(done)](OperationResult result) {
                    const auto owner = weak.lock();
                    done(!owner || !owner->ReuseSourceAlive(source)
                             ? BootstrapReuseResult::SourceGone
                             : (result.ok ? BootstrapReuseResult::Submitted : BootstrapReuseResult::RegistrationFailed),
                         result.error);
                });
        });
    }

    void DockWorkbenchServices::CompleteInteractiveBootstrap(OperationContext source, AgentKind kind, std::wstring detectedPath, std::wstring detectedVersion, std::function<void(BootstrapReuseResult, std::optional<OperationError>)> done)
    {
        _state->post([s = _state, source = std::move(source), kind, detectedPath = std::move(detectedPath), detectedVersion = std::move(detectedVersion), done = std::move(done)]() mutable {
            if (!IsDockAgentEnabled(kind))
            {
                done(BootstrapReuseResult::RegistrationFailed, OperationError{ L"agent_disabled", L"bootstrap", L"此 Agent 类型尚未开放", false });
                return;
            }
            if (!s->controller || !s->ReuseSourceAlive(source))
            {
                done(BootstrapReuseResult::SourceGone, {});
                return;
            }
            auto commitVerified = [weak = std::weak_ptr<State>{ s }, source, kind, done](const std::wstring& entry, const std::wstring& version) mutable {
                const auto owner = weak.lock();
                if (!owner || !owner->controller || !owner->ReuseSourceAlive(source))
                {
                    done(BootstrapReuseResult::SourceGone, {});
                    return;
                }
                try
                {
                    BootstrapView record;
                    record.client = { kind, entry };
                    record.sources.push_back({ source, false, false, L"" });
                    record.probe = { true, entry, entry, version.empty() ? L"verified" : version, { true, true, true, true, false, false }, {} };
                    const auto recordPath = (std::filesystem::path{ owner->privateRoot } / L"bootstrap-records" / (std::to_wstring(static_cast<int>(kind)) + L".json")).wstring();
                    SaveBootstrapRecord(record, recordPath);
                }
                catch (...) { }
                owner->controller->Submit(
                    { SessionAction::AddAgent, source, AgentRegistration{ kind, entry, true, version.empty() ? L"verified" : version }, {} },
                    [weak, source, done](OperationResult result) mutable {
                        const auto live = weak.lock();
                        done(!live || !live->ReuseSourceAlive(source)
                                 ? BootstrapReuseResult::SourceGone
                                 : (result.ok ? BootstrapReuseResult::Submitted : BootstrapReuseResult::RegistrationFailed),
                             result.error);
                    });
            };

            std::error_code ec;
            if (!detectedPath.empty() && std::filesystem::path{ detectedPath }.is_absolute() && std::filesystem::is_regular_file(detectedPath, ec) && !ec)
            {
                commitVerified(detectedPath, detectedVersion);
                return;
            }
            // 脚本返回 0 但未写结果文件时，执行一次后台 Probe 作为兜底解析。
            CancelToken cancel;
            s->runtime->Probe({ kind, {} }, cancel, [commitVerified = std::move(commitVerified), done](ProbeReply reply) mutable {
                if (!reply.ok || !reply.capabilities.newSession)
                {
                    done(BootstrapReuseResult::RegistrationFailed, reply.error);
                    return;
                }
                const auto entry = !reply.resolvedExecutable.empty() ? reply.resolvedExecutable : reply.configuredPath;
                if (entry.empty())
                {
                    done(BootstrapReuseResult::RegistrationFailed, OperationError{ L"ClientNotFound", L"bootstrap", L"未检测到有效的客户端可执行路径", false });
                    return;
                }
                commitVerified(entry, reply.version);
            });
        });
    }

    void DockWorkbenchServices::TryKnownBootstrap(OperationContext source,AgentKind kind,std::wstring path,std::function<void(BootstrapReuseResult,std::optional<OperationError>)> done)
    {
        _state->post([s=_state,source=std::move(source),kind,path=std::move(path),done=std::move(done)]()mutable {
            if(!IsDockAgentEnabled(kind)){done(BootstrapReuseResult::RegistrationFailed,OperationError{L"agent_disabled",L"bootstrap",L"此 Agent 类型尚未开放",false});return;}
            if(auto found=s->reuse.find(source.operationId);found!=s->reuse.end()){
                auto operation=found->second;
                if(operation->source.originWindowId!=source.originWindowId || operation->source.target.workspaceId!=source.target.workspaceId || operation->kind!=kind || operation->path!=path){done(BootstrapReuseResult::RegistrationFailed,OperationError{L"operation_conflict",L"bootstrap",L"operation_conflict",false});return;}
                if(operation->result)done(*operation->result,operation->error);else operation->callbacks.push_back(std::move(done));return;
            }
            auto operation=std::make_shared<State::Reuse>();operation->source=source;operation->kind=kind;operation->path=path;operation->windowToken=s->windowSubscriptions[source.originWindowId];operation->callbacks.push_back(std::move(done));s->reuse[source.operationId]=operation;
            if(!s->ReuseSourceAlive(source)){operation->Finish(BootstrapReuseResult::SourceGone);return;}
            const auto record=LoadBootstrapRecord((std::filesystem::path{s->privateRoot}/L"bootstrap-records"/(std::to_wstring(static_cast<int>(kind))+L".json")).wstring(),kind,path);
            const auto finishProbe=[weak=std::weak_ptr<State>{s},operation](ProbeReply reply){
                if(operation->result)return;const auto state=weak.lock();
                if(!state || operation->cancel.IsCancelled() || !state->ReuseSourceAlive(operation->source)){operation->Finish(BootstrapReuseResult::SourceGone);return;}
                if(!reply.ok || !reply.capabilities.newSession){operation->Finish(BootstrapReuseResult::MaintenanceRequired,reply.error);return;}
                const auto entry=reply.configuredPath.empty()?reply.resolvedExecutable:reply.configuredPath;
                state->controller->Submit({SessionAction::AddAgent,operation->source,AgentRegistration{operation->kind,entry},{}},[weak,operation](OperationResult result){const auto owner=weak.lock();operation->Finish(!owner || !owner->ReuseSourceAlive(operation->source)?BootstrapReuseResult::SourceGone:result.ok?BootstrapReuseResult::Submitted:BootstrapReuseResult::RegistrationFailed,result.error);});
            };
            // 空输入每次重新解析当前 PATH；仅真正缺失且为产品用户安装前缀时再复检托管入口。
            s->runtime->Probe({kind,path},operation->cancel,[weak=std::weak_ptr<State>{s},operation,record,finishProbe](ProbeReply reply){
                const auto owner=weak.lock();
                if(owner && !operation->result && owner->ReuseSourceAlive(operation->source) && operation->path.empty() && !reply.ok && reply.error && reply.error->code==L"ClientNotFound" && record && IsManagedBootstrapEntry(*record)){
                    owner->runtime->Probe(record->client,operation->cancel,finishProbe);return;
                }
                finishProbe(std::move(reply));
            });
        });
    }
    void DockWorkbenchServices::BeginBootstrap(OperationContext source, AgentKind kind, std::wstring path, std::shared_ptr<BootstrapEndpoint> endpoint)
    {
        _state->post([s=_state,source=std::move(source),kind,path=std::move(path),endpoint] {
            if(!s->bootstrap || !IsDockAgentEnabled(kind))return;
            s->bootstrapEndpoints[source.originWindowId]=endpoint;
            try { const auto id=s->bootstrap->BeginAdd(source,kind,path); s->bootstrapSources[source.operationId]=id; if(auto view=s->bootstrap->Read(id))endpoint->dispatch([endpoint,view=*view]{endpoint->changed(view);}); }
            catch(...) { BootstrapView failed; failed.sources.push_back({source}); failed.phase=BootstrapPhase::Failed; endpoint->dispatch([endpoint,failed]{endpoint->changed(failed);}); }
        });
    }
    void DockWorkbenchServices::CancelBootstrap(std::wstring source)
    { _state->post([s=_state,source=std::move(source)]{if(auto found=s->reuse.find(source);found!=s->reuse.end() && !found->second->result){found->second->cancel.Cancel();found->second->Finish(BootstrapReuseResult::SourceGone);}if(s->bootstrap)if(auto found=s->bootstrapSources.find(source);found!=s->bootstrapSources.end())s->bootstrap->Cancel(found->second,source);}); }
    void DockWorkbenchServices::BootstrapAction(std::function<void(DockAgentBootstrap&)> action)
    { _state->post([s=_state,action=std::move(action)]{if(s->bootstrap)action(*s->bootstrap);}); }
    void DockWorkbenchServices::Submit(SessionCommand command,std::function<void(OperationResult)> done)
    {
        _state->post([s=_state,command=std::move(command),done=std::move(done)]()mutable {
            if(s->controller)s->controller->Submit(std::move(command),std::move(done));
            else if(done)done({command.context,false,s->error});
        });
    }
    void DockWorkbenchServices::Activate(SessionKey key,uint64_t window,std::wstring operation,std::function<void(OperationResult)> done)
    {Submit({SessionAction::Activate,{std::move(operation),std::move(key),window}},std::move(done));}
    void DockWorkbenchServices::ReserveCodexChat(SessionKey key, std::function<void(std::optional<CodexChatRegistration>)> done)
    {
        auto state = _state;
        state->post([state, key = std::move(key), done = std::move(done)]() mutable {
            if (state->controller) state->controller->ReserveCodexChat(std::move(key), std::move(done));
            else done(std::nullopt);
        });
    }
    void DockWorkbenchServices::SaveCodexChat(CodexChatRegistration registration, std::wstring nativeId, std::string receipt, std::function<void(bool)> done)
    {
        auto state = _state;
        state->post([state, registration = std::move(registration), nativeId = std::move(nativeId), receipt = std::move(receipt), done = std::move(done)]() mutable {
            if (state->controller) state->controller->SaveCodexChat(std::move(registration), std::move(nativeId), std::move(receipt), std::move(done));
            else if (done) done(false);
        });
    }
    void DockWorkbenchServices::FinishCodexChat(CodexChatRegistration registration, bool failed)
    {
        auto state = _state;
        state->post([state, registration = std::move(registration), failed]() mutable {
            if (state->controller) state->controller->FinishCodexChat(std::move(registration), failed);
        });
    }
    void DockWorkbenchServices::CreateSession(SessionKey key,uint64_t window,std::wstring operation,std::function<void(OperationResult)> done)
    {Submit({SessionAction::Create,{std::move(operation),std::move(key),window}},std::move(done));}
    void DockWorkbenchServices::SelectWorkspaceView(uint64_t window,std::wstring workspace)
    {_state->post([s=_state,window,workspace=std::move(workspace)]{if(s->controller){s->controller->SelectWorkspaceView(window,workspace);s->controller->RefreshCatalog(window,workspace);}});}
    // 转交侧栏 Agent 选择。Args: window、workspace、agent 为窗口和来源标识。Returns: 无。Raises: 入队错误。
    void DockWorkbenchServices::SelectAgentView(uint64_t window, std::wstring workspace, std::wstring agent)
    {
        _state->post([s = _state, window, workspace = std::move(workspace), agent = std::move(agent)] {
            if (s->controller) s->controller->SelectAgentView(window, workspace, agent);
        });
    }
    // 记录最近激活的窗口，失去焦点后仍可继续同步。Args: window 为窗口标识。Returns: 无。Raises: 入队错误。
    void DockWorkbenchServices::SetCurrentWindow(uint64_t window)
    {
        _state->post([s = _state, window] { s->currentWindow = window; });
    }
    std::shared_ptr<WorkbenchSubscription> DockWorkbenchServices::Subscribe(uint64_t window,CliScheduler deliver,std::function<void(WorkbenchSnapshot)> callback)
    {
        auto token=std::make_shared<WorkbenchSubscription>();
        // 在注册任务排入 worker 前交付 Loading，避免最终状态先于 Loading 到达同一窗口。
        const auto notify=[active=token->active,deliver,callback](WorkbenchSnapshot snapshot) {
            deliver([active,callback,snapshot=std::move(snapshot)]() mutable {
                if(active->load())callback(std::move(snapshot));
            });
        };
        if(_state->modelPhase.load()==WorkbenchModelPhase::Loading)
        {
            WorkbenchSnapshot loading;
            loading.modelPhase=WorkbenchModelPhase::Loading;
            notify(std::move(loading));
        }
        _state->post([s=_state,window,deliver=std::move(deliver),callback=std::move(callback),notify,weak=std::weak_ptr<WorkbenchSubscription>{token}] {
            const auto subscription=weak.lock();if(!subscription)return;
            const auto active=subscription->active;
            if(!active->load())return;
            if(!s->controller)
            {
                WorkbenchSnapshot failed;
                failed.modelPhase=WorkbenchModelPhase::Failed;
                failed.modelError=s->error;
                notify(std::move(failed));
                return;
            }
            // Controller 回调与已排队 UI 回调都验证令牌，窗口销毁不影响其它窗口。
            s->windowSubscriptions[window]=active;
            // 在服务注册入口建立初始视图；渲染不提交选择，也不打开终端。
            const auto initial=s->controller->ReadSnapshot(window);
            if(initial.selectedWorkspaceId.empty() && !initial.workspaces.empty())
                s->controller->SelectWorkspaceView(window,initial.workspaces.front().id);
            subscription->release=s->controller->Subscribe(window,deliver,[active,callback](auto snapshot){if(active->load())callback(std::move(snapshot));});
        });
        return token;
    }
}

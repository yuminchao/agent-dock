#include "pch.h"
#include "DockSessionController.h"
#include "DockAgentPolicy.h"
#include "DockSessionState.h"
#include "DockTerminalContext.h"
#include "DockSessionCatalogCache.h"
#include <AgentDockLog.h>
#include <chrono>

namespace agent_dock
{
    namespace
    {
        const wchar_t* ActionLabel(SessionAction action) noexcept
        {
            switch (action)
            {
            case SessionAction::AddAgent: return L"add-agent";
            case SessionAction::Create: return L"create-session";
            case SessionAction::Activate: return L"activate-session";
            case SessionAction::Close: return L"close-session";
            case SessionAction::PinWorkspace: return L"pin-workspace";
            case SessionAction::PinSession: return L"pin-session";
            case SessionAction::UnpinSession: return L"unpin-session";
            case SessionAction::UnpinWorkspace: return L"unpin-workspace";
            case SessionAction::MoveWorkspace: return L"move-workspace";
            case SessionAction::RemoveAgent: return L"remove-agent";
            case SessionAction::Refresh: return L"refresh-sessions";
            case SessionAction::AddWorkspace: return L"add-workspace";
            case SessionAction::RenameWorkspace: return L"rename-workspace";
            case SessionAction::RenameSession: return L"rename-session";
            case SessionAction::FocusRunning: return L"focus-running";
            case SessionAction::RemoveWorkspace: return L"remove-workspace";
            default: return L"unknown";
            }
        }
        bool Same(const SessionKey& a, const SessionKey& b)
        {
            return a.workspaceId == b.workspaceId && a.agentId == b.agentId && a.appSessionId == b.appSessionId;
        }
        bool Same(const InstanceKey& a, const InstanceKey& b)
        {
            return a.id == b.id && a.generation == b.generation;
        }
        bool Same(const SessionCommand& a, const SessionCommand& b)
        {
            return a.action == b.action && Same(a.context.target, b.context.target) &&
                   a.context.originWindowId == b.context.originWindowId &&
                   a.sessionTitle == b.sessionTitle &&
                   a.workspaceMove == b.workspaceMove &&
                   a.workspace.has_value() == b.workspace.has_value() &&
                   (!a.workspace || (a.workspace->path == b.workspace->path && a.workspace->name == b.workspace->name)) &&
                   a.registration.has_value() == b.registration.has_value() &&
                   (!a.registration || (a.registration->kind == b.registration->kind &&
                                        a.registration->configuredClientPath == b.registration->configuredClientPath));
        }
        std::wstring AgentName(AgentKind kind)
        {
            switch (kind)
            {
            case AgentKind::Codex: return L"Codex";
            case AgentKind::ClaudeCode: return L"Claude Code";
            case AgentKind::OpenCode: return L"OpenCode";
            case AgentKind::Dsh: return L"dsh";
            case AgentKind::Antigravity: return L"antigravity";
            default: throw std::invalid_argument("Unsupported agent kind");
            }
        }
        SessionState StoredPhase(InstancePhase p)
        {
            if (p == InstancePhase::Running || p == InstancePhase::Closing)
                return SessionState::Running;
            if (p == InstancePhase::Opening)
                return SessionState::Starting;
            return p == InstancePhase::Failed ? SessionState::Failed : SessionState::Exited;
        }
    }
    struct DockSessionController::State : std::enable_shared_from_this<State>
    {
        struct Operation
        {
            SessionCommand request;
            OperationContext resolved;
            std::optional<OperationResult> result;
            std::vector<std::function<void(OperationResult)>> callbacks;
            bool waitingForOpen{}, probing{};
            std::wstring initialRegistration;
            bool periodicCatalog{};
        };
        struct Entry
        {
            struct TitleDraft
            {
                std::wstring value, baseline;
            };
            SessionView row;
            std::vector<std::wstring> waiters;
            std::optional<std::wstring> plan;
            std::optional<std::wstring> closeOperationId;
            bool preparing{};
            bool importedDuringSync{};
            std::wstring sourcePath, sourceExecutable;
            AgentKind sourceKind{};
            std::set<std::wstring> merged;
            std::optional<TitleDraft> titleDraft;
        };
        struct Selection
        {
            std::wstring workspace;
            std::optional<SessionKey> session;
            std::wstring agent;
        };
        struct Listener
        {
            uint64_t window;
            CliScheduler deliver;
            std::function<void(WorkbenchSnapshot)> callback;
            std::shared_ptr<std::atomic_bool> active;
        };
        std::shared_ptr<DockStore> store;
        SessionControllerPorts ports;
        CliScheduler worker;
        std::map<std::wstring, Entry> entries;
        std::map<std::wstring, Operation> operations;
        std::map<uint64_t, Selection> selections;
        std::vector<Listener> listeners;
        std::mutex gate;
        WorkbenchSnapshot published;
        uint64_t openedOrder{};
        std::map<uint64_t, Selection> publishedSelections;
        DockSessionCatalogCache catalog;
        std::map<std::pair<std::wstring,std::wstring>, std::wstring> catalogOperations;

        // 销毁尚未交给 Host 的准备资源；存活终端继续由 Host 拥有。Returns: 无。
        ~State()
        {
            for (const auto& listener : listeners)
                listener.active->store(false);
            for (auto& [id, e] : entries)
                if (e.preparing && e.row.instance)
                {
                    try
                    {
                        worker([retire = ports.retire, instance = *e.row.instance] { retire(instance); });
                    }
                    catch (...)
                    {
                    }
                }
        }
        // 在串行队列提交弱引用工作。Args: fn 状态操作。Returns: 立即返回。
        void Post(std::function<void(State&)> fn)
        {
            const auto weak = weak_from_this();
            worker([weak, fn = std::move(fn)] { if(auto self=weak.lock()) fn(*self); });
        }
        // 与侧栏使用同一个默认项目。Args: selection 窗口选择。Returns: 当前项目 ID，无项目时为空。
        std::wstring SelectedWorkspace(const Selection& selection) const
        {
            if (!selection.workspace.empty()) return selection.workspace;
            const auto workspaces = store->Workspaces();
            return workspaces.empty() ? std::wstring{} : workspaces.front().id;
        }
        // 查询登记并校验完整来源。Args: key 固定业务身份。Returns: 项目和客户端。Raises: 来源失效。
        std::pair<Workspace, Client> Source(const SessionKey& key)
        {
            for (const auto& w : store->Workspaces())
                if (w.id == key.workspaceId)
                    for (const auto& c : store->Clients(w.id))
                        if (c.id == key.agentId && (!ports.agentEnabled || ports.agentEnabled(c.kind)))
                            return { w, c };
            throw std::invalid_argument("Session source missing");
        }
        // 只从真实登记载入缺少的视图。Returns: 无，不覆盖在途实例。
        void Load()
        {
            for (const auto& w : store->Workspaces())
                for (const auto& s : store->Sessions(w.id))
                {
                    if (s.archived || s.clientId.empty() || entries.count(s.id) ||
                        std::any_of(entries.begin(), entries.end(), [&](const auto& item) { return item.second.merged.contains(s.id); }))
                        continue;
                    Entry e;
                    e.row.key = { s.workspaceId, s.clientId, s.id };
                    e.row.name = s.name;
                    e.row.nativeId = s.nativeId;
                    e.row.status.phase = s.state == SessionState::Failed ? InstancePhase::Failed : InstancePhase::Exited;
                    // v1 登记没有明确未启动证明；装载后保守恢复为不确定，不能伪造已确认启动。
                    e.row.status.startup = NativeStartup::Attempted;
                    entries.emplace(s.id, std::move(e));
                }
        }
        // 生成所有窗口共用的项目和会话。
        // Args: botExecutables 为发布快照时收集的本机助手入口。
        // Returns: 按侧栏顺序排列的项目。Raises: 读取存储或分配内存失败。
        std::vector<WorkspaceView> BuildWorkspaces(std::map<std::wstring, std::wstring>* botExecutables = nullptr) const
        {
            std::vector<WorkspaceView> result;
            for (const auto& w : store->Workspaces())
            {
                WorkspaceView view{ w.id, w.name, w.path, {}, w.pinned };
                auto sessions = store->Sessions(w.id);
                std::reverse(sessions.begin(), sessions.end());
                std::stable_sort(sessions.begin(), sessions.end(), [](const auto& left, const auto& right) {
                    const auto leftTime = left.updatedAt ? left.updatedAt : left.createdAt;
                    const auto rightTime = right.updatedAt ? right.updatedAt : right.createdAt;
                    return leftTime == rightTime ? left.createdAt > right.createdAt : leftTime > rightTime;
                });
                for (const auto& c : store->Clients(w.id))
                {
                    if (ports.agentEnabled && !ports.agentEnabled(c.kind)) continue;
                    if (botExecutables && c.distribution.empty() && !c.executable.empty())
                    {
                        if (c.kind == AgentKind::Codex) botExecutables->try_emplace(L"codex", c.executable);
                        else if (c.kind == AgentKind::ClaudeCode) botExecutables->try_emplace(L"claude-code", c.executable);
                        else if (c.kind == AgentKind::Antigravity) botExecutables->try_emplace(L"antigravity", c.executable);
                        else if (c.kind == AgentKind::OpenCode) botExecutables->try_emplace(L"opencode", c.executable);
                        else if (c.kind == AgentKind::Dsh) botExecutables->try_emplace(L"dsh", c.executable);
                    }
                    AgentView agent{ w.id, c.id, AgentName(c.kind), {}, c.kind };
                    // 等待原生身份回报期间，暂缓展示同期扫描导入的候选，保留登记供精确合并。
                    uint64_t earliestDraft{};
                    if (c.kind == AgentKind::Codex)
                        for (const auto& session : sessions)
                            if (session.clientId == c.id && session.createdAt && session.nativeId.empty())
                            {
                                const auto entry = entries.find(session.id);
                                if (entry == entries.end() || !entry->second.row.nativeId.empty()) continue;
                                const auto phase = entry->second.row.status.phase;
                                if ((phase == InstancePhase::Opening || phase == InstancePhase::Running || phase == InstancePhase::Closing) &&
                                    (!earliestDraft || session.createdAt < earliestDraft))
                                    earliestDraft = session.createdAt;
                            }
                    for (const auto& session : sessions)
                    {
                        if (session.clientId != c.id || session.archived) continue;
                        const auto entry = entries.find(session.id);
                        if (entry != entries.end() &&
                            !(earliestDraft && session.createdAt >= earliestDraft && entry->second.importedDuringSync))
                        {
                            auto& row = agent.sessions.emplace_back(entry->second.row);
                            row.pinOrder = session.pinOrder;
                            row.activityTime = session.updatedAt ? session.updatedAt : session.createdAt;
                        }
                    }
                    view.agents.push_back(std::move(agent));
                }
                result.push_back(std::move(view));
            }
            return result;
        }
        // 兜底扫描本机 PATH 与常见默认目录，让已安装但未添加到项目的 CLI 也能直接被「我的助手 / 自动化」识别。
        static void FillDetectedBotExecutables(std::map<std::wstring, std::wstring>& botExecutables)
        {
            static std::mutex cacheGate;
            static uint64_t cachedAtMs{};
            static std::map<std::wstring, std::wstring> cachedPaths;
            const uint64_t nowMs = GetTickCount64();
            std::map<std::wstring, std::wstring> detected;
            {
                std::lock_guard lock{ cacheGate };
                if (cachedAtMs != 0 && nowMs >= cachedAtMs && (nowMs - cachedAtMs) < 30000ULL)
                {
                    detected = cachedPaths;
                }
            }
            if (detected.empty())
            {
                std::vector<std::filesystem::path> dirs;
                auto appendEnvPath = [&](const wchar_t* name, std::wstring_view suffix = {}) {
                    wchar_t buf[32768]{};
                    const DWORD len = GetEnvironmentVariableW(name, buf, ARRAYSIZE(buf));
                    if (len == 0 || len >= ARRAYSIZE(buf)) return;
                    if (suffix.empty())
                    {
                        std::wstring_view view{ buf, len };
                        size_t pos = 0;
                        while (pos < view.size())
                        {
                            const size_t next = view.find(L';', pos);
                            const auto part = view.substr(pos, next == std::wstring_view::npos ? view.size() - pos : next - pos);
                            if (!part.empty()) dirs.emplace_back(part);
                            if (next == std::wstring_view::npos) break;
                            pos = next + 1;
                        }
                    }
                    else
                    {
                        dirs.emplace_back(std::filesystem::path{ std::wstring_view{ buf, len } } / suffix);
                    }
                };
                appendEnvPath(L"PATH");
                appendEnvPath(L"APPDATA", L"npm");
                appendEnvPath(L"LOCALAPPDATA", L"agy\\bin");
                appendEnvPath(L"USERPROFILE", L".local\\bin");

                auto findExecutable = [&](std::wstring_view stem) -> std::wstring {
                    static constexpr std::wstring_view exts[]{ L".exe", L".cmd", L".bat" };
                    std::wstring bestCmd, bestBat;
                    for (const auto& dir : dirs)
                    {
                        std::error_code ec;
                        for (const auto ext : exts)
                        {
                            const auto candidate = dir / (std::wstring{ stem } + std::wstring{ ext });
                            if (!std::filesystem::is_regular_file(candidate, ec) || ec) continue;
                            if (ext == L".exe") return candidate.wstring();
                            if (ext == L".cmd" && bestCmd.empty()) bestCmd = candidate.wstring();
                            else if (ext == L".bat" && bestBat.empty()) bestBat = candidate.wstring();
                        }
                    }
                    return !bestCmd.empty() ? bestCmd : bestBat;
                };

                struct ProbeSpec { const wchar_t* id; const wchar_t* stem; };
                static constexpr ProbeSpec specs[]{
                    { L"codex", L"codex" },
                    { L"claude-code", L"claude" },
                    { L"antigravity", L"agy" },
                    { L"opencode", L"opencode" },
                    { L"dsh", L"dsh" },
                };
                for (const auto& spec : specs)
                {
                    if (auto found = findExecutable(spec.stem); !found.empty())
                    {
                        detected.emplace(spec.id, std::move(found));
                    }
                }
                std::lock_guard lock{ cacheGate };
                cachedPaths = detected;
                cachedAtMs = nowMs;
            }
            for (const auto& [id, exe] : detected)
            {
                botExecutables.try_emplace(id, exe);
            }
        }

        // 发布所有窗口共用内容与各窗口选择。Returns: 更新内存快照并异步通知。
        void Publish()
        {
            WorkbenchSnapshot result;
            result.workspaces = BuildWorkspaces(&result.botExecutables);
            FillDetectedBotExecutables(result.botExecutables);
            {
                std::lock_guard lock{ gate };
                result.revision = published.revision + 1;
                published = result;
                publishedSelections = selections;
            }
            for (const auto& l : listeners)
            {
                if (!l.active->load())
                    continue;
                auto snapshot = result;
                const auto& selection = selections[l.window];
                snapshot.selectedSession = selection.session;
                snapshot.selectedWorkspaceId = selection.workspace;
                l.deliver([l, snapshot = std::move(snapshot)] { if(l.active->load()) l.callback(snapshot); });
            }
        }
        // 完成本操作一次。Args: id 操作，ok/error 结果。Returns: 通知全部幂等等待者。
        void Finish(const std::wstring& id, bool ok, std::wstring error = {})
        {
            auto it = operations.find(id);
            if (it == operations.end() || it->second.result)
                return;
            auto& op = it->second;
            const auto session = entries.find(op.resolved.target.appSessionId);
            const auto sessionDetails = session == entries.end() ? std::wstring{} :
                L" native_id=" + session->second.row.nativeId + L" session_name=" + session->second.row.name.substr(0, 256);
            diagnostics::Log(ok ? diagnostics::Level::Debug : diagnostics::Level::Error, "controller", "operation-complete", L"operation=" + id + L" action=" + std::wstring{ActionLabel(op.request.action)} + L" workspace=" + op.resolved.target.workspaceId + L" agent=" + op.resolved.target.agentId + L" session=" + op.resolved.target.appSessionId + L" ok=" + (ok ? L"true" : L"false") + L" code=" + error + sessionDetails);
            OperationResult result{ op.resolved, ok, {} };
            if (!ok)
                result.error = OperationError{ error, L"controller", error, true };
            op.result = result;
            if (!op.initialRegistration.empty())
                FinishInitialRegistration(std::exchange(op.initialRegistration, {}), ok);
            auto callbacks = std::move(op.callbacks);
            for (auto& cb : callbacks)
                if (cb)
                {
                    try
                    {
                        cb(result);
                    }
                    catch (...)
                    {
                    }
                }
        }
        void FinishWaiters(Entry& e, bool ok, const std::wstring& code = {})
        {
            auto waiters = std::move(e.waiters);
            e.waiters.clear();
            for (const auto& id : waiters)
                Finish(id, ok, code);
        }
        // 仅在标题基线未改变时应用草稿，已提交的后续重命名胜过旧草稿。Args: e 精确实例，candidate 最新登记副本。Returns: 无，不影响原生身份或状态草稿。
        void ApplyTitleDraft(Entry& e, DockStore& candidate)
        {
            if(!e.titleDraft) return;
            const auto sessions=candidate.Sessions(e.row.key.workspaceId);
            const auto found=std::find_if(sessions.begin(),sessions.end(),[&](const auto& s){return s.id==e.row.key.appSessionId && s.clientId==e.row.key.agentId;});
            if(found==sessions.end()) return;
            if(found->name==e.titleDraft->baseline)
                candidate.RenameSession(e.row.key.appSessionId,e.titleDraft->value);
            else
            {
                e.row.name=found->name;
                e.titleDraft.reset();
            }
        }
        // 候选保存成功才更新 Store；失败保留仍未提交的字段草稿。Args: e 精确实例。Returns: 无。
        void Persist(Entry& e)
        {
            try
            {
                Source(e.row.key);
                auto candidate = *store;
                const auto sessions = candidate.Sessions(e.row.key.workspaceId);
                const auto found = std::find_if(sessions.begin(), sessions.end(), [&](const auto& s) { return s.id == e.row.key.appSessionId && s.clientId == e.row.key.agentId; });
                if (found == sessions.end())
                {
                    e.row.status.pendingPersistence = false;
                    return;
                }
                candidate.SetState(e.row.key.appSessionId, StoredPhase(e.row.status.phase));
                if (e.row.status.nativeBound)
                    candidate.MergeNativeSession(e.row.key.appSessionId, e.row.key.workspaceId, e.row.key.agentId, e.row.nativeId);
                ApplyTitleDraft(e,candidate);
                ports.save(candidate);
                *store = std::move(candidate);
                e.row.status.pendingPersistence = false;
                e.titleDraft.reset();
            }
            catch (...)
            {
                e.row.status.pendingPersistence = true;
            }
        }
        // 释放精确代次并完成等待者。Args: e 实例，code 错误。Returns: 无。
        void Fail(Entry& e, const std::wstring& code)
        {
            e.row.status.phase = InstancePhase::Failed;
            const auto message=code==L"prepare_identity" ? L"启动准备的会话身份不匹配" :
                code==L"prepare_timeout" ? L"客户端启动准备超时，请稍后重试" :
                code==L"open_rejected" ? L"原生终端拒绝打开请求" :
                code==L"open_failed" ? L"原生终端打开失败" : L"客户端启动准备失败，请检查配置";
            e.row.operationError=OperationError{code,L"controller",message,true};
            e.preparing = false;
            if (e.row.instance)
                ports.retire(*e.row.instance);
            if (e.plan)
            {
                ports.discard(*e.plan);
                e.plan.reset();
            }
            Persist(e);
            FinishWaiters(e, false, code);
            Publish();
        }
        // 接受准备结果；旧结果只能清理已登记计划。Args: key/instance 固定身份，reply 结果。Returns: 无。
        void Prepared(SessionKey key, InstanceKey instance, PrepareReply reply)
        {
            auto found = entries.find(key.appSessionId);
            if (found == entries.end() || !found->second.row.instance || !Same(*found->second.row.instance, instance) ||
                found->second.row.status.phase != InstancePhase::Opening)
            {
                if (reply.launchPlanId)
                    ports.discard(*reply.launchPlanId);
                return;
            }
            auto& e = found->second;
            if (!e.preparing)
                return;
            e.preparing = false;
            if (!reply.ok || !reply.launchPlanId || !Same(reply.instance, instance) || !Same(reply.session, key))
            {
                Fail(e, (!reply.ok && reply.error && reply.error->code == L"Timeout") ? L"prepare_timeout" : L"prepare_failed");
                return;
            }
            e.plan = reply.launchPlanId;
            try
            {
                Source(key);
                const auto op = operations.at(e.waiters.front()).resolved;
                if (reply.operationId != op.operationId)
                {
                    Fail(e, L"prepare_identity");
                    return;
                }
                if (!ports.open({ TerminalPurpose::AgentSession, key, instance, op, *reply.launchPlanId, {}, op.originWindowId }))
                    Fail(e, L"open_rejected");
            }
            catch (...)
            {
                Fail(e, L"open_failed");
            }
        }
        // 开始唯一实例预留，然后异步准备。Args: e 视图，op 固定操作。Returns: 无。
        void Start(Entry& e, const OperationContext& op)
        {
            if ((e.row.status.everOpened || e.row.status.startup != NativeStartup::NotAttempted) && e.row.nativeId.empty())
            {
                Publish();
                Finish(op.operationId, false, L"native_identity_unknown");
                return;
            }
            const auto [w, c] = Source(e.row.key);
            e.sourcePath = w.path; e.sourceExecutable = c.executable; e.sourceKind = c.kind;
            const auto generation = e.row.instance ? e.row.instance->generation + 1 : 1;
            e.row.instance = InstanceKey{ e.row.key.appSessionId, generation };
            e.row.lastHostSequence = 0;
            e.row.lastCliSequence = 0;
            e.row.status.phase = InstancePhase::Opening;
            e.row.openingOperationId = op.operationId;
            e.row.operationError.reset();
            e.preparing = true;
            e.waiters.push_back(op.operationId);
            operations.at(op.operationId).waitingForOpen = true;
            const auto instance = *e.row.instance;
            const auto key = e.row.key;
            PrepareRequest request;
            request.client = { c.kind, c.executable };
            request.operation = op;
            request.instance = instance;
            request.projectPath = w.path;
            request.mode = e.row.nativeId.empty() ? PrepareMode::New : PrepareMode::Resume;
            if (!e.row.nativeId.empty())
                request.nativeId = e.row.nativeId;
            Publish();
            auto weak = weak_from_this();
            try
            {
                ports.prepare(request, c, w, [weak, key, instance, discard = ports.discard, queue = worker](PrepareReply reply) {
                    queue([weak, key, instance, discard, reply = std::move(reply)]() mutable {
                        if (auto self = weak.lock())
                            self->Prepared(key, instance, std::move(reply));
                        else if (reply.launchPlanId)
                            discard(*reply.launchPlanId);
                    });
                });
            }
            catch (...)
            {
                LOG_CAUGHT_EXCEPTION();
                Fail(e, L"prepare_exception");
            }
        }
        // 校验项目来源。Args: id 固定项目。Returns: 已登记项目。Raises: 来源已删除。
        Workspace WorkspaceSource(const std::wstring& id)
        {
            for (const auto& w : store->Workspaces())
                if (w.id == id) return w;
            throw std::invalid_argument("workspace missing");
        }
        // 探测客户端后再登记；冻结项目与入口，不读取窗口选择。Args: command 添加请求。Returns: 异步完成。
        void AddAgent(const SessionCommand& command)
        {
            if (!command.registration || !command.context.target.agentId.empty() || !command.context.target.appSessionId.empty())
                throw std::invalid_argument("registration required");
            if (ports.agentEnabled && !ports.agentEnabled(command.registration->kind)) throw std::invalid_argument("agent_disabled");
            AgentName(command.registration->kind);
            const auto w = WorkspaceSource(command.context.target.workspaceId);
            const auto id = command.context.operationId;
            for (const auto& c : store->Clients(w.id))
                if (c.kind == command.registration->kind)
                {
                    operations.at(id).resolved.target.agentId = c.id;
                    Finish(id, true);
                    return;
                }
            operations.at(id).probing = true;
            if (command.registration->skipProbe && !command.registration->configuredClientPath.empty())
            {
                ProbeReply fastReply;
                fastReply.ok = true;
                fastReply.configuredPath = command.registration->configuredClientPath;
                fastReply.resolvedExecutable = command.registration->configuredClientPath;
                fastReply.version = command.registration->verifiedVersion.empty() ? L"verified" : command.registration->verifiedVersion;
                fastReply.capabilities.newSession = true;
                fastReply.capabilities.resumeExact = true;
                fastReply.capabilities.listSessions = true;
                Probed(command, w, std::move(fastReply));
                return;
            }
            const auto weak = weak_from_this();
            ports.probe({command.registration->kind, command.registration->configuredClientPath}, [weak, command, w](ProbeReply reply) {
                if (auto self = weak.lock()) self->Post([command, w, reply = std::move(reply)](State& state) mutable { state.Probed(command, w, std::move(reply)); });
            });
        }
        // 接纳唯一探测结果，使用最新候选事务保存，再复用 Create 流程。Args: command/w 固定来源，reply 可信运行时结果。Returns: 无。
        void Probed(SessionCommand command, const Workspace& original, ProbeReply reply)
        {
            const auto id = command.context.operationId;
            auto& op = operations.at(id);
            if (op.result || !op.probing) return;
            op.probing = false;
            try
            {
                if(ports.canRegisterSource && !ports.canRegisterSource(command.context)){Finish(id,false,L"source_cancelled");return;}
                const auto w = WorkspaceSource(original.id);
                if (w.path != original.path) throw std::invalid_argument("workspace changed");
                if (!reply.ok || !reply.capabilities.newSession || reply.version.empty() || reply.version == L"unknown")
                {
                    Finish(id, false, L"probe_unsupported");
                    return;
                }
                for (const auto& c : store->Clients(w.id))
                    if (c.kind == command.registration->kind)
                    {
                        op.resolved.target.agentId = c.id;
                        Finish(id, true);
                        return;
                    }
                auto path = reply.configuredPath;
                if (path.empty()) path = command.registration->configuredClientPath;
                if (path.empty() && command.registration->kind != AgentKind::Dsh) path = reply.resolvedExecutable;
                if (path.empty()) throw std::invalid_argument("launcher missing");
                auto candidate = *store;
                auto client = candidate.AddClient({{},w.id,path,{},command.registration->kind});
                ports.save(candidate);
                *store = std::move(candidate);
                op.resolved.target.agentId = client.id;
                Publish();
                const auto window=command.context.originWindowId;
                // 完整目录回来后再决定默认选择或创建空白会话。
                GUID refreshId{};winrt::check_hresult(CoCreateGuid(&refreshId));
                Submit({SessionAction::Refresh,{std::wstring{winrt::to_hstring(refreshId)},{w.id,client.id,{}},window}}, {}, id);
            }
            catch (...) { Finish(id, false, L"registration_failed"); Publish(); }
        }
        // 在最新候选中协调已退出实例并删除登记，不删除目录或原生历史。Args: command 范围，workspace 是否整个项目。Returns: 无。Raises: 活动实例或保存失败。
        void RemoveScope(const SessionCommand& command, bool workspace)
        {
            const auto key = command.context.target;
            WorkspaceSource(key.workspaceId);
            if (!workspace) Source(key);
            auto matches = [&](const SessionKey& k) { return k.workspaceId == key.workspaceId && (workspace || k.agentId == key.agentId); };
            auto candidate = *store;
            for (const auto& [id,e] : entries)
                if (matches(e.row.key))
                {
                    const auto phase = e.row.status.phase;
                    if (phase == InstancePhase::Opening || phase == InstancePhase::Running || phase == InstancePhase::Closing)
                    {
                        Finish(command.context.operationId, false, L"scope_active");
                        return;
                    }
                    candidate.SetState(id, StoredPhase(phase));
                }
            if (workspace) candidate.RemoveWorkspace(key.workspaceId);
            else candidate.RemoveClient(key.workspaceId, key.agentId);
            ports.save(candidate);
            *store = std::move(candidate);
            for (auto it = entries.begin(); it != entries.end();)
                if (matches(it->second.row.key)) it = entries.erase(it); else ++it;
            for (auto& [window,selection] : selections)
            {
                if (selection.session && matches(*selection.session)) selection.session.reset();
                if (selection.workspace == key.workspaceId && (workspace || selection.agent == key.agentId)) selection.agent.clear();
                if (workspace && selection.workspace == key.workspaceId) selection.workspace.clear();
            }
            if (workspace)
                for (auto& [id,op] : operations)
                    if (op.probing && op.request.context.target.workspaceId == key.workspaceId)
                    {
                        op.probing = false;
                        Finish(id, false, L"source_removed");
                    }
            Publish();
            Finish(command.context.operationId, true);
        }
        // 队列化项目事务；默认名称取目录名，重复目录保留既有名称。Args: command 项目操作。Returns: 无。Raises: 来源、名称或保存错误。
        void WorkspaceCommand(const SessionCommand& command)
        {
            if (command.action == SessionAction::RemoveWorkspace) { RemoveScope(command, true); return; }
            if (!command.workspace) throw std::invalid_argument("workspace arguments");
            auto candidate = *store;
            auto id = command.context.target.workspaceId;
            if (command.action == SessionAction::AddWorkspace)
            {
                auto name = command.workspace->name;
                if (name.empty())
                {
                    auto path = std::filesystem::path(command.workspace->path).lexically_normal();
                    if (path.filename().empty()) path = path.parent_path();
                    name = path.filename().wstring();
                    if (name.empty()) name = path.root_path().wstring();
                }
                id = candidate.AddWorkspace(command.workspace->path, name).id;
            }
            else candidate.RenameWorkspace(id, command.workspace->name);
            ports.save(candidate);
            *store = std::move(candidate);
            operations.at(command.context.operationId).resolved.target.workspaceId = id;
            Publish();
            Finish(command.context.operationId, true);
        }
        // 处理命令幂等与生命周期。Args: command 固定请求，done 完成回调，initialRegistration 首次同步的登记操作。Returns: 无。
        void Submit(SessionCommand command, std::function<void(OperationResult)> done, std::wstring initialRegistration = {}, bool periodicCatalog = false)
        {
            diagnostics::Log(diagnostics::Level::Debug, "controller", "operation-received", L"action=" + std::wstring{ActionLabel(command.action)} + L" operation=" + command.context.operationId + L" window=" + std::to_wstring(command.context.originWindowId) + L" workspace=" + command.context.target.workspaceId + L" agent=" + command.context.target.agentId + L" session=" + command.context.target.appSessionId);
            const auto id = command.context.operationId;
            if (const auto it = operations.find(id); it != operations.end())
            {
                if (!Same(it->second.request, command))
                {
                    if (done)
                        done({ command.context, false, OperationError{ L"operation_conflict", L"controller", L"operation_conflict", false } });
                }
                else if (it->second.result)
                {
                    if (done)
                        done(*it->second.result);
                }
                else if (done)
                    it->second.callbacks.push_back(std::move(done));
                return;
            }
            Operation op{ command, command.context, {}, {} };
            op.initialRegistration = std::move(initialRegistration);
            op.periodicCatalog = periodicCatalog;
            if (done)
                op.callbacks.push_back(std::move(done));
            operations.emplace(id, std::move(op));
            Execute(std::move(command), id);
        }
        // 首次同步完成后选中侧栏排序的首项。Args: id 登记操作。complete 目录是否完整。Returns: 无。
        void FinishInitialRegistration(const std::wstring& id, bool complete)
        {
            const auto& resolved = operations.at(id).resolved;
            const auto window = resolved.originWindowId;
            auto& selection = selections[window];
            if (!complete || (!selection.workspace.empty() && selection.workspace != resolved.target.workspaceId) || selection.session)
            {
                Finish(id, true);
                return;
            }
            for (const auto& workspace : BuildWorkspaces())
                if (workspace.id == resolved.target.workspaceId)
                    for (const auto& agent : workspace.agents)
                        if (agent.agentId == resolved.target.agentId)
                        {
                            if (agent.sessions.empty())
                                Execute({SessionAction::Create, resolved}, id);
                            else
                            {
                                selection = { workspace.id, agent.sessions.front().key, agent.agentId };
                                Publish();
                                Finish(id, true);
                            }
                            return;
                        }
            Finish(id, true);
        }

        // 请求固定来源的下一页。Args: ticket 精确代次，id 操作。Returns: 异步结果，不创建终端。
        void CatalogNext(DockSessionCatalogCache::Ticket ticket, std::wstring id)
        {
            const auto weak=weak_from_this();
            try
            {
                ports.list(ticket.request,[weak,ticket,id](CatalogPage page) {
                    if(auto self=weak.lock()) self->Post([ticket,id,page=std::move(page)](State& state) mutable {state.CatalogReceived(ticket,id,std::move(page));});
                });
            }
            catch(...) {catalog.Cancel(ticket);Finish(id,false,L"catalog_request_failed");}
        }
        // 校验冻结入口后应用整轮元数据，保存失败不发布半个候选。Args: ticket/id 固定来源，page 页面。Returns: 无。
        void CatalogReceived(const DockSessionCatalogCache::Ticket& ticket, const std::wstring& id, CatalogPage page)
        {
            const auto operation = operations.find(id);
            if (operation == operations.end() || operation->second.result) return;
            const auto& request=ticket.request;
            const auto context = L"operation=" + id + L" request=" + page.requestId + L" workspace=" + request.workspaceId +
                                 L" agent=" + request.agentId + L" page=" + std::to_wstring(ticket.page);
            diagnostics::Log(page.ok ? diagnostics::Level::Debug : diagnostics::Level::Warn, "controller", "session-sync-page",
                context + L" entries=" + std::to_wstring(page.entries.size()) + L" errors=" + std::to_wstring(page.errors.size()) +
                    L" ok=" + std::to_wstring(page.ok) + L" complete=" + std::to_wstring(page.complete) +
                    L" has_next=" + std::to_wstring(page.nextCursor.has_value()));
            const wchar_t* stage = L"validate-source";
            try
            {
                const auto [w,c]=Source({request.workspaceId,request.agentId,{}});
                if(w.path!=request.projectPath || c.kind!=request.client.kind || c.executable!=request.client.configuredPath)
                    throw std::invalid_argument("catalog source changed");
                stage = L"accept-page";
                auto result=catalog.Accept(ticket,std::move(page));
                if(!result.accepted) return;
                if(result.next) {CatalogNext(*result.next,id);return;}
                if(!result.finished) return;
                stage = L"merge-sessions";
                auto candidate=*store;
                // 已核验运行绑定即使尚未落盘，也优先于目录历史导入。
                for (auto& [entryId, entry] : entries)
                    if (entry.row.key.workspaceId == w.id && entry.row.key.agentId == c.id && entry.row.status.nativeBound)
                    {
                        candidate.MergeNativeSession(entryId,w.id,c.id,entry.row.nativeId);
                        ApplyTitleDraft(entry,candidate);
                        candidate.SetState(entryId,StoredPhase(entry.row.status.phase));
                    }
                const auto existing=candidate.Sessions(w.id);
                std::set<std::wstring> seen;
                std::vector<std::wstring> removed;
                std::vector<std::wstring> imported;
                std::set<std::wstring> renamed;
                bool changed = std::any_of(entries.begin(),entries.end(),[&](const auto& item) { return item.second.row.key.workspaceId==w.id && item.second.row.key.agentId==c.id && item.second.row.status.pendingPersistence; });
                for(const auto& metadata:result.entries)
                {
                    seen.insert(metadata.nativeId);
                    auto found=std::find_if(existing.begin(),existing.end(),[&](const auto& s){return s.clientId==c.id && s.nativeId==metadata.nativeId;});
                    const auto draft = found==existing.end()?entries.end():entries.find(found->id);
                    const auto realTitle=metadata.title.find_first_not_of(L" \t\r\n")!=std::wstring::npos && metadata.title!=metadata.nativeId &&
                        (draft==entries.end() || !draft->second.row.status.pendingPersistence);
                    if(found==existing.end())
                    {
                        imported.push_back(candidate.AddSession({{},w.id,c.id,realTitle?metadata.title:L"新建会话",metadata.nativeId,SessionState::Exited,false,metadata.createdAt,false,metadata.updatedAt}).id);
                        changed=true;
                    }
                    else
                    {
                        if(found->archived)
                        {
                            if(!found->catalogHidden) continue;
                            candidate.RestoreCatalogSession(found->id,w.id,c.id,metadata.nativeId);
                            changed=true;
                        }
                        if(realTitle && found->name!=metadata.title)
                        {
                            candidate.RenameSession(found->id, metadata.title);
                            renamed.insert(found->id);
                            changed = true;
                        }
                        if ((metadata.createdAt && metadata.createdAt != found->createdAt) ||
                            (metadata.updatedAt && metadata.updatedAt != found->updatedAt))
                        {
                            candidate.SetSessionTimes(found->id, metadata.createdAt, metadata.updatedAt);
                            changed = true;
                        }
                    }
                }
                if(result.complete)
                    for(const auto& session:existing)
                    {
                        if(session.clientId!=c.id || session.archived || session.nativeId.empty() || seen.contains(session.nativeId)) continue;
                        const auto e=entries.find(session.id);
                        if(e!=entries.end())
                        {
                            const auto& status=e->second.row.status;
                            if(status.pendingPersistence || status.phase==InstancePhase::Opening || status.phase==InstancePhase::Running || status.phase==InstancePhase::Closing) continue;
                        }
                        if(session.state==SessionState::Running || session.state==SessionState::Starting) continue;
                        candidate.Archive(session.id, true);removed.push_back(session.id);changed=true;
                    }
                if(changed)
                {
                    stage = L"save-registry";
                    ports.save(candidate);*store=std::move(candidate);
                    stage = L"rebuild-view";
                    for(const auto& removedId:removed)
                    {
                        entries.erase(removedId);
                        for(auto& [window,selection]:selections)
                            if(selection.session && selection.session->appSessionId==removedId) selection.session.reset();
                    }
                    for(const auto& session:store->Sessions(w.id))
                    {
                        if (renamed.contains(session.id) || std::ranges::find(imported, session.id) != imported.end())
                            diagnostics::Log(diagnostics::Level::Debug, "controller", "session-sync-title",
                                L"operation=" + id + L" session=" + session.id + L" native_id=" + session.nativeId +
                                L" session_name=" + session.name.substr(0, 256));
                        if(auto e=entries.find(session.id);e!=entries.end())
                        {
                            e->second.row.name=session.name;
                            if(session.clientId==c.id && e->second.row.status.nativeBound)
                            {e->second.row.status.pendingPersistence=false;e->second.titleDraft.reset();}
                        }
                    }
                    Load();
                    for (const auto& importedId : imported)
                        if (const auto entry = entries.find(importedId); entry != entries.end())
                            entry->second.importedDuringSync = true;
                }
                diagnostics::Log(result.complete ? diagnostics::Level::Debug : diagnostics::Level::Warn,
                                 "controller", "session-sync", L"operation=" + id + L" sessions=" + std::to_wstring(result.entries.size()) +
                                     L" complete=" + (result.complete ? L"true" : L"false") + L" code=" + result.error);
                stage = L"publish-view";
                if (changed || !operation->second.periodicCatalog) Publish();
                Finish(id,result.complete,result.error);
            }
            catch(...)
            {
                diagnostics::Log(diagnostics::Level::Error, "controller", "session-sync-failed", context + L" stage=" + stage);
                catalog.Cancel(ticket);
                Finish(id,false,L"catalog_source_or_save_failed");
            }
        }
        // 执行已登记的操作；探测成功后复用此入口创建默认会话。Args: command 固定请求，id 已登记操作。Returns: 无。
        void Execute(SessionCommand command, const std::wstring& id)
        {
            try
            {
                // 进程启动扫描没有窗口来源；只有只读 Refresh 可以使用零窗口身份。
                if (id.empty() || (!command.context.originWindowId && command.action != SessionAction::Refresh))
                    throw std::invalid_argument("operation identity");
                Load();
                if (command.action == SessionAction::AddWorkspace || command.action == SessionAction::RenameWorkspace || command.action == SessionAction::RemoveWorkspace)
                {
                    WorkspaceCommand(command);
                    return;
                }
                const bool pinSession = command.action == SessionAction::PinSession || command.action == SessionAction::UnpinSession;
                if (pinSession || command.action == SessionAction::PinWorkspace || command.action == SessionAction::UnpinWorkspace)
                {
                    auto candidate = *store;
                    const auto& target = command.context.target;
                    if (pinSession)
                        candidate.SetSessionPinned(target.workspaceId, target.agentId, target.appSessionId, command.action == SessionAction::PinSession);
                    else
                        candidate.SetWorkspacePinned(target.workspaceId, command.action == SessionAction::PinWorkspace);
                    ports.save(candidate);
                    *store = std::move(candidate);
                    Publish();
                    Finish(id, true);
                    return;
                }
                if (command.action == SessionAction::AddAgent)
                {
                    AddAgent(command);
                    return;
                }
                if (command.action == SessionAction::RemoveAgent)
                {
                    RemoveScope(command, false);
                    return;
                }
                if (command.action == SessionAction::MoveWorkspace)
                {
                    const auto& move = command.workspaceMove.value();
                    const auto& key = command.context.target;
                    if (!key.agentId.empty() || !key.appSessionId.empty()) throw std::invalid_argument("Workspace target required");
                    auto candidate = *store;
                    if (candidate.MoveWorkspace(key.workspaceId, move.anchor, move.after, move.pinned))
                    {
                        ports.save(candidate);
                        // 还未显式选项目的窗口也应保留拖动前的默认工作目录。
                        const auto previous = SelectedWorkspace({});
                        for (auto& [window, selection] : selections)
                            if (selection.workspace.empty()) selection.workspace = previous;
                        *store = std::move(candidate);
                        Publish();
                    }
                    Finish(id, true);
                    return;
                }
                if (command.action == SessionAction::ReorderClients)
                {
                    auto candidate = *store;
                    candidate.ReorderClients(command.context.target.workspaceId, command.orderedClientIds);
                    ports.save(candidate);
                    *store = std::move(candidate);
                    Finish(id, true);
                    Publish();
                    return;
                }
                if (command.action == SessionAction::Refresh)
                {
                    if (!operations.at(id).periodicCatalog) Publish();
                    if (command.context.target.agentId.empty())
                    {
                        Finish(id, true);
                        return;
                    }
                    const auto [w, c] = Source(command.context.target);
                    const auto scope=std::make_pair(w.id,c.id);
                    if(auto previous=catalogOperations.find(scope);previous!=catalogOperations.end())
                    {
                        auto& pending = operations.at(previous->second).initialRegistration;
                        if (!pending.empty()) operations.at(id).initialRegistration = std::exchange(pending, {});
                        Finish(previous->second,false,L"catalog_superseded");
                    }
                    catalogOperations[scope]=id;
                    CatalogNext(catalog.Begin({{c.kind,c.executable},w.id,c.id,w.path,{},{}}),id);
                    return;
                }
                const auto [workspace, client] = Source(command.context.target);
                if (command.action == SessionAction::Create)
                {
                    if (!command.context.target.appSessionId.empty())
                        throw std::invalid_argument("create identity");
                    auto candidate = *store;
                    const auto created = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
                    const auto session = candidate.AddSession({ {}, command.context.target.workspaceId, command.context.target.agentId, L"新建会话", {}, SessionState::Starting, false, static_cast<uint64_t>(created.count()) });
                    ports.save(candidate);
                    *store = std::move(candidate);
                    Entry e;
                    e.row.key = { session.workspaceId, session.clientId, session.id };
                    e.row.name = session.name;
                    entries.emplace(session.id, std::move(e));
                    operations.at(id).resolved.target = entries.at(session.id).row.key;
                }
                auto& resolved = operations.at(id).resolved;
                auto it = entries.find(resolved.target.appSessionId);
                if (it == entries.end() || !Same(it->second.row.key, resolved.target))
                    throw std::invalid_argument("session identity");
                auto& e = it->second;
                if (command.action == SessionAction::RenameSession)
                {
                    if (!ports.rename || client.kind != AgentKind::Codex || e.row.nativeId.empty())
                    {
                        Finish(id, false, L"UnsupportedCapability");
                        return;
                    }
                    const auto weak = weak_from_this();
                    ports.rename({{client.kind, client.executable}, workspace.id, client.id, workspace.path},
                                 e.row.nativeId, std::move(command.sessionTitle),
                                 [weak, id, context = command.context](std::optional<OperationError> error) {
                        if (auto self = weak.lock())
                            self->Post([id, context, error = std::move(error)](State& state) {
                                if (error)
                                    state.Finish(id, false, error->code);
                                else
                                    state.Execute({SessionAction::Refresh, context}, id);
                            });
                    });
                    return;
                }
                if (command.action == SessionAction::Close)
                {
                    if (e.row.status.phase == InstancePhase::Closing)
                    {
                        Finish(id, false, L"closing");
                        return;
                    }
                    if (!e.row.instance || (e.row.status.phase != InstancePhase::Running && e.row.status.phase != InstancePhase::Opening))
                    {
                        Finish(id, true);
                        return;
                    }
                    if (e.preparing)
                    {
                        e.preparing = false;
                        e.row.status.phase = InstancePhase::Exited;
                        ports.retire(*e.row.instance);
                        FinishWaiters(e, false, L"cancelled");
                        if ((e.sourceKind == AgentKind::Codex || e.sourceKind == AgentKind::Antigravity) && e.row.nativeId.empty() &&
                            store->DiscardUnboundSession(e.row.key.appSessionId))
                            entries.erase(it);
                        else
                            Persist(e);
                        Finish(id, true);
                        Publish();
                        return;
                    }
                    e.row.status.phase = InstancePhase::Closing;
                    e.row.operationError.reset();
                    e.waiters.push_back(id);
                    e.closeOperationId = id;
                    ports.close(*e.row.instance, resolved);
                    Publish();
                    return;
                }
                if (command.action == SessionAction::FocusRunning && e.row.status.phase != InstancePhase::Running)
                {
                    Finish(id, false, L"会话已结束或正在关闭");
                    return;
                }
                if (command.action != SessionAction::Create && command.action != SessionAction::Activate && command.action != SessionAction::FocusRunning)
                {
                    Finish(id, false, L"unsupported");
                    return;
                }
                if (e.row.status.phase == InstancePhase::Closing)
                {
                    Finish(id, false, L"closing");
                    return;
                }
                if (e.row.status.phase == InstancePhase::Opening)
                {
                    operations.at(id).waitingForOpen = true;
                    e.waiters.push_back(id);
                    return;
                }
                if (e.row.status.phase == InstancePhase::Running)
                {
                    e.waiters.push_back(id);
                    if (!ports.focus(*e.row.instance, resolved))
                        Finish(id, false, L"focus_rejected");
                    return;
                }
                Start(e, resolved);
            }
            catch (...)
            {
                Finish(id, false, L"invalid_request");
                Publish();
            }
        }
        // 核验固定来源并合并正式原生身份，保存失败保留运行草稿。Args: key/event 为可信回调事实。Returns: 无。
        void SourceEvent(const SessionKey& key, const CliEvent& event)
        {
            auto found=entries.find(key.appSessionId);
            if(found==entries.end() || !Same(found->second.row.key,key)) return;
            auto& e=found->second;
            try
            {
                const auto [w,c]=Source(key);
                if(w.path!=e.sourcePath || c.executable!=e.sourceExecutable || c.kind!=e.sourceKind) return;
                auto row=e.row;
                if(event.kind!=CliEventKind::NativeBound && (!row.status.nativeBound || event.nativeId!=row.nativeId)) return;
                if(event.kind==CliEventKind::TitleChanged && (event.title==event.nativeId || event.title.find_first_not_of(L" \t\r\n")==std::wstring::npos)) return;
                // 允许所有可信适配器上报结构化 WorkStarted / WorkFinished 状态。
                if(!ApplyCliEvent(row,event)) return;
                if(event.kind==CliEventKind::NativeBound)
                {
                    for(const auto& [id,other]:entries)
                        if(id!=key.appSessionId && other.row.key.workspaceId==key.workspaceId && other.row.key.agentId==key.agentId && other.row.nativeId==event.nativeId &&
                            (other.row.status.phase==InstancePhase::Opening || other.row.status.phase==InstancePhase::Running || other.row.status.phase==InstancePhase::Closing))
                            throw std::logic_error("native_identity_conflict");
                    auto candidate=*store;
                    const auto removed=candidate.MergeNativeSession(key.appSessionId,key.workspaceId,key.agentId,event.nativeId);
                    for(const auto& id:removed)
                    {
                        auto history=entries.find(id);
                        if(history!=entries.end() && row.name==L"新建会话" && history->second.row.name!=event.nativeId) row.name=history->second.row.name;
                        e.merged.insert(id);entries.erase(id);
                        for(auto& [window,selection]:selections)
                            if(selection.session && selection.session->appSessionId==id) selection.session=row.key;
                    }
                }
                if(event.kind==CliEventKind::TitleChanged || row.name!=e.row.name)
                {
                    // 每个较新的可信标题事件重新取得 Store 基线；同文事件也不能沿用旧草稿的所有权。
                    const auto sessions=store->Sessions(key.workspaceId);
                    const auto current=std::find_if(sessions.begin(),sessions.end(),[&](const auto& s){return s.id==key.appSessionId && s.clientId==key.agentId;});
                    if(current!=sessions.end()) e.titleDraft=Entry::TitleDraft{row.name,current->name};
                }
                e.row=std::move(row);e.row.sourceError.reset();
                if(event.kind==CliEventKind::NativeBound || event.kind==CliEventKind::TitleChanged)
                {
                    Persist(e);
                    diagnostics::Log(diagnostics::Level::Debug, "controller",
                        event.kind == CliEventKind::NativeBound ? "session-native-bound" : "session-title-changed",
                        L"session=" + key.appSessionId + L" native_id=" + e.row.nativeId +
                            L" pending_save=" + std::to_wstring(e.row.status.pendingPersistence) +
                            L" session_name=" + e.row.name.substr(0, 256));
                }
            }
            catch(const std::exception&) { e.row.sourceError=OperationError{L"native_identity_conflict",L"source",L"原生身份存在活动冲突或绑定无效",false}; }
            Publish();
        }
        // 接纳精确代次宿主事实。Args: event 宿主授权事件。Returns: 无。
        void Event(HostEvent event)
        {
            auto it = entries.find(event.instance.id);
            if (it == entries.end() || !it->second.row.instance || !Same(*it->second.row.instance, event.instance))
                return;
            auto& e = it->second;
            if (event.kind == HostEventKind::FocusAcknowledged || event.kind == HostEventKind::OperationFailed)
            {
                // 关闭异常是 Host 已恢复 Running 的事实；只接纳本代次当前 Close 的递增事件。
                if (event.kind == HostEventKind::OperationFailed && event.error && event.error->stage == L"close")
                {
                    if (e.row.status.phase != InstancePhase::Closing || e.closeOperationId != event.operationId ||
                        event.sequence <= e.row.lastHostSequence)
                        return;
                    event.kind = HostEventKind::CloseCancelled;
                }
                else
                {
                    const bool ok = event.kind == HostEventKind::FocusAcknowledged;
                    Finish(event.operationId, ok, ok ? std::wstring{} : (event.error ? event.error->code : L"host_operation_failed"));
                    return;
                }
            }
            if (!ApplyHostEvent(e.row, event))
                return;
            if (event.kind == HostEventKind::Focused || event.kind == HostEventKind::Transferred)
            {
                for (auto& [window, selection] : selections)
                    if (selection.session && Same(*selection.session, e.row.key))
                        selection.session.reset();
                if (event.ownerWindowId)
                    selections[event.ownerWindowId] = { e.row.key.workspaceId, e.row.key, e.row.key.agentId };
            }
            if (event.kind == HostEventKind::Opened)
            {
                e.row.openedOrder = ++openedOrder;
                e.row.operationError.reset();
                Persist(e);
                FinishWaiters(e, true);
            }
            if (event.kind == HostEventKind::Exited || event.kind == HostEventKind::OpenFailed)
            {
                e.closeOperationId.reset();
                if(event.kind==HostEventKind::OpenFailed) e.row.operationError=OperationError{L"open_failed",L"host",L"原生终端启动失败",true};
                ports.retire(event.instance);
                e.plan.reset();
                const bool discardDraft = event.kind == HostEventKind::Exited &&
                                          (e.sourceKind == AgentKind::Codex || e.sourceKind == AgentKind::Antigravity) &&
                                          e.row.nativeId.empty() && store->DiscardUnboundSession(e.row.key.appSessionId);
                if (!discardDraft) Persist(e);
                auto waiters = std::move(e.waiters);
                e.waiters.clear();
                for (const auto& id : waiters)
                    Finish(id, event.kind == HostEventKind::Exited && operations.at(id).request.action == SessionAction::Close, L"instance_stopped");
                for (auto& [window, selection] : selections)
                    if (selection.session && Same(*selection.session, e.row.key))
                        selection.session.reset();
                if (discardDraft) entries.erase(it);
            }
            if (event.kind == HostEventKind::CloseCancelled)
            {
                if(event.error) e.row.operationError=OperationError{L"close_failed",L"host",L"关闭终端失败，会话仍在运行",true};
                else e.row.operationError.reset();
                e.closeOperationId.reset();
                Persist(e);
                auto waiters = std::move(e.waiters);
                e.waiters.clear();
                for (const auto& id : waiters)
                {
                    const auto& op = operations.at(id);
                    if (op.request.action == SessionAction::Close)
                        Finish(id, false, event.error ? L"host_operation_failed" : L"close_cancelled");
                    else if (op.waitingForOpen)
                        Finish(id, true);
                    else if (!op.result)
                        e.waiters.push_back(id);
                }
            }
            Publish();
        }
    };

    DockSessionController::DockSessionController(std::shared_ptr<DockStore> store, SessionControllerPorts ports, CliScheduler worker)
    {
        if (!store || !worker || !ports.prepare || !ports.open || !ports.focus || !ports.close || !ports.retire ||
            !ports.probe || !ports.list || !ports.discard || !ports.clearFocus || !ports.save || !ports.subscribe)
            throw std::invalid_argument("Controller ports");
        _state = std::make_shared<State>();
        _state->store = std::move(store);
        _state->ports = std::move(ports);
        _state->worker = std::move(worker);
        const auto weak = std::weak_ptr<State>{ _state };
        _unsubscribe = _state->ports.subscribe([weak](HostEvent e) {if(auto s=weak.lock()) s->Post([e](State& state){state.Event(e);}); });
    }
    DockSessionController::~DockSessionController()
    {
        if (_unsubscribe)
            _unsubscribe();
        _state.reset();
    }
    void DockSessionController::Submit(SessionCommand c, std::function<void(OperationResult)> done)
    {
        _state->Post([c = std::move(c), done = std::move(done)](State& s) mutable { s.Submit(std::move(c), std::move(done)); });
    }
    WorkbenchSnapshot DockSessionController::ReadSnapshot(uint64_t window) const
    {
        std::lock_guard lock{ _state->gate };
        auto result = _state->published;
        if (auto it = _state->publishedSelections.find(window); it != _state->publishedSelections.end())
        {
            result.selectedSession = it->second.session;
            result.selectedWorkspaceId = it->second.workspace;
        }
        return result;
    }
    std::vector<WorkspaceView> DockSessionController::ReadStartupWorkspaces()
    {
        _state->Load();
        return _state->BuildWorkspaces();
    }
    void DockSessionController::RefreshCatalog(uint64_t window, std::wstring workspace)
    {
        _state->Post([window,workspace=std::move(workspace)](State& s) {
            for(const auto& project:s.store->Workspaces())
                if(workspace.empty() || project.id==workspace)
                    for(const auto& client:s.store->Clients(project.id))
                    {
                        if (s.ports.agentEnabled && !s.ports.agentEnabled(client.kind)) continue;
                        GUID id{};winrt::check_hresult(CoCreateGuid(&id));
                        s.Submit({SessionAction::Refresh,{std::wstring{winrt::to_hstring(id)},{project.id,client.id,{}},window}},{});
                    }
        });
    }
    // 同步窗口当前项目中的一个 Agent，已有目录请求时留待下轮。
    // Args: window 为窗口标识，isCurrent 校验定时任务来源。Returns: 无。Raises: 入队错误。
    void DockSessionController::RefreshSelectedCatalog(uint64_t window, std::function<bool()> isCurrent)
    {
        _state->Post([window, isCurrent = std::move(isCurrent)](State& s) {
            if (isCurrent && !isCurrent()) return;
            const auto selected = s.selections.find(window);
            if (selected == s.selections.end()) return;

            const auto workspace = s.SelectedWorkspace(selected->second);
            if (workspace.empty()) return;
            const auto& agent = selected->second.agent;
            const auto clients = s.store->Clients(workspace);
            const auto enabled = [&](const auto& client) { return !s.ports.agentEnabled || s.ports.agentEnabled(client.kind); };
            auto client = std::find_if(clients.begin(), clients.end(), [&](const auto& candidate) { return candidate.id == agent && enabled(candidate); });
            if (client == clients.end()) client = std::find_if(clients.begin(), clients.end(), enabled);
            if (client == clients.end()) return;

            const auto pending = s.catalogOperations.find({ workspace, client->id });
            if (pending != s.catalogOperations.end() && !s.operations.at(pending->second).result) return;

            GUID id{};
            winrt::check_hresult(CoCreateGuid(&id));
            diagnostics::Log(diagnostics::Level::Debug, "controller", "periodic-catalog-sync", L"window=" + std::to_wstring(window) + L" workspace=" + workspace + L" agent=" + client->id);
            const auto scope = std::make_pair(workspace, client->id);
            const std::wstring operation{ winrt::to_hstring(id) };
            s.Submit({ SessionAction::Refresh, { operation, { workspace, client->id, {} }, window } },
                     [weak = s.weak_from_this(), scope, operation](OperationResult) {
                         if (const auto state = weak.lock())
                         {
                             state->Post([scope, operation](State& state) {
                                 const auto current = state.catalogOperations.find(scope);
                                 if (current != state.catalogOperations.end() && current->second == operation)
                                 {
                                     state.catalogOperations.erase(current);
                                 }
                                 state.operations.erase(operation);
                             });
                         }
                     }, {}, true);
        });
    }

    // 更新窗口的同步目标。Args: window、workspace、agent 为侧栏中的来源。Returns: 无。Raises: 入队错误。
    void DockSessionController::SelectAgentView(uint64_t window, std::wstring workspace, std::wstring agent)
    {
        _state->Post([window, workspace = std::move(workspace), agent = std::move(agent)](State& s) {
            if (const auto selection = s.selections.find(window); selection != s.selections.end() && s.SelectedWorkspace(selection->second) == workspace)
            {
                selection->second.agent = agent;
            }
        });
    }

    void DockSessionController::SelectWorkspaceView(uint64_t window, std::wstring workspace)
    {
        diagnostics::Log(diagnostics::Level::Debug, "controller", "workspace-selected", L"window=" + std::to_wstring(window) + L" workspace=" + workspace);
        _state->Post([window, workspace = std::move(workspace)](State& s) {
            for (const auto& w : s.store->Workspaces())
                if (w.id == workspace)
                {
                    s.selections[window] = { workspace, {}, {} };
                    s.ports.clearFocus(window);
                    s.Load();
                    s.Publish();
                    return;
                }
        });
    }
    void DockSessionController::RetryPersistence()
    {
        _state->Post([](State& s) {for(auto& [id,e]:s.entries) if(e.row.status.pendingPersistence) s.Persist(e);s.Publish(); });
    }
    void DockSessionController::ObserveSource(SessionKey key, CliEvent event)
    {
        _state->Post([key=std::move(key),event=std::move(event)](State& s){s.SourceEvent(key,event);});
    }
    std::function<void()> DockSessionController::Subscribe(uint64_t window, CliScheduler deliver, std::function<void(WorkbenchSnapshot)> cb)
    {
        auto active = std::make_shared<std::atomic_bool>(true);
        _state->Post([window, deliver = std::move(deliver), cb = std::move(cb), active](State& s) {
            s.listeners.push_back({ window, deliver, cb, active });
            s.Load();
            s.Publish();
        });
        return [active] { active->store(false); };
    }
    namespace
    {
        // 将共享生产服务适配为核心端口。Args: 固定服务和资源根。Returns: 生命周期安全端口。
        SessionControllerPorts ProductionPorts(std::shared_ptr<DockCliRuntime> runtime, std::shared_ptr<DockTerminalHost> host, std::shared_ptr<DockTerminalContextRegistry> contexts, std::wstring root, std::function<TerminalCaptureCallbacks(OperationContext, InstanceKey)> captures)
        {
            SessionControllerPorts p;
            p.agentEnabled = IsDockAgentEnabled;
            p.probe = [runtime](ClientRequest request, auto done) { runtime->Probe(std::move(request), {}, std::move(done)); };
            p.prepare = [runtime, contexts, root, captures](PrepareRequest request, Client client, Workspace workspace, auto done) {
                // 实例代次在进程重启后会从 1 重新计数，私有目录需要独立身份。
                std::wstring_view stage = L"resource-directory";
                try
                {
                    GUID allocation{};
                    THROW_IF_FAILED(CoCreateGuid(&allocation));
                    const auto dir = std::filesystem::path{ root } / request.instance.id / std::wstring{ winrt::to_hstring(allocation) };
                    std::filesystem::create_directories(dir.parent_path());
                    const auto checkpoints = std::filesystem::path{ root } / L"checkpoints";
                    std::filesystem::create_directories(checkpoints);
                    stage = L"allocate-context";
                    auto preparation = contexts->Allocate(client, workspace, request.operation, request.instance, dir, checkpoints / (request.instance.id + L".json"), captures ? captures(request.operation, request.instance) : TerminalCaptureCallbacks{});
                    request.privateResourceDirectory = preparation.resourceDirectory;
                    request.hostIntegration = preparation.hostIntegration;
                    stage = L"dispatch-cli";
                    runtime->Prepare(request, {}, std::move(done));
                }
                catch (...)
                {
                    diagnostics::Log(diagnostics::Level::Error, "controller", "prepare-exception", stage);
                    throw;
                }
            };
            p.list = [runtime](CatalogRequest request, auto done) { runtime->ListSessions(std::move(request), {}, std::move(done)); };
            p.rename = [runtime](CatalogRequest request, std::wstring nativeId, std::wstring title, auto done) {
                runtime->RenameSession(std::move(request), std::move(nativeId), std::move(title), std::move(done));
            };
            p.open = [host](TerminalOpenRequest r) { return host->Open(std::move(r)); };
            p.focus = [host](InstanceKey i, OperationContext o) { return host->Focus(i, std::move(o)); };
            p.close = [host](InstanceKey i, OperationContext o) { host->Close(i, std::move(o)); };
            p.retire = [contexts](InstanceKey i) { contexts->Retire(i); };
            p.discard = [runtime](std::wstring id) { runtime->DiscardPlan(id); };
            p.clearFocus = [host](uint64_t w) { host->ObserveFocusCleared(w); };
            p.save = [](const DockStore& s) { s.Save(); };
            p.subscribe = [host](auto cb) { return host->Subscribe(std::move(cb)); };
            return p;
        }
    }
    DockSessionController::DockSessionController(std::shared_ptr<DockStore> store, std::shared_ptr<DockCliRuntime> runtime, std::shared_ptr<DockTerminalHost> host, std::shared_ptr<DockTerminalContextRegistry> contexts, std::wstring root, CliScheduler worker, std::function<TerminalCaptureCallbacks(OperationContext, InstanceKey)> captures, std::function<bool(const OperationContext&)> canRegisterSource, std::function<bool(AgentKind)> agentEnabled) :
        DockSessionController(std::move(store), ProductionPorts(runtime, host, contexts, root, {}), std::move(worker))
    {
        _state->ports.canRegisterSource=std::move(canRegisterSource);
        if(agentEnabled) _state->ports.agentEnabled=std::move(agentEnabled);
        const auto weak=std::weak_ptr<State>{_state};
        auto factory=[weak,registry=std::weak_ptr<DockTerminalContextRegistry>{contexts},captures](OperationContext op,InstanceKey instance) {
            auto callbacks=captures?captures(op,instance):TerminalCaptureCallbacks{};
            auto sequence=std::make_shared<std::atomic_uint64_t>(0);
            const auto send=[weak,registry,op,instance,sequence](CliEventKind kind,const std::string& native,const std::string& title) {
                const auto contexts=registry.lock();
                const auto context=contexts?contexts->Find(instance):nullptr;
                if(!context || (!context->launch->nativeSessionId.empty() && context->launch->nativeSessionId!=winrt::to_hstring(native).c_str())) return;
                if(auto s=weak.lock())
                {
                    CliEvent event{kind,instance,++*sequence,true,winrt::to_hstring(native).c_str(),winrt::to_hstring(title).c_str()};
                    s->Post([key=op.target,event,registry](State& state){const auto contexts=registry.lock();if(contexts && contexts->Find(event.instance))state.SourceEvent(key,event);});
                }
            };
            callbacks.nativeBound=[send,original=callbacks.nativeBound](const std::string& native) {send(CliEventKind::NativeBound,native,{});if(original)original(native);};
            callbacks.metadata=[send,original=callbacks.metadata](const DockSourceMetadata& metadata) {
                send(metadata.kind==DockSourceMetadata::Kind::Title?CliEventKind::TitleChanged:metadata.kind==DockSourceMetadata::Kind::Busy?CliEventKind::WorkStarted:CliEventKind::WorkFinished,metadata.nativeId,metadata.title);
                if(original)original(metadata);
            };
            return callbacks;
        };
        _state->ports.prepare=ProductionPorts(runtime,host,contexts,root,std::move(factory)).prepare;
    }
}

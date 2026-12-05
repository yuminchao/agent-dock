#pragma once
#include "../TerminalApp/DockSessionController.h"
#include <deque>
#include <filesystem>
namespace agent_dock
{
    struct DockSessionTestRig
    {
        std::filesystem::path root;
        std::shared_ptr<DockStore> store;
        std::unique_ptr<DockSessionController> controller;
        std::shared_ptr<DockTerminalHost> host;
        SessionControllerPorts ports;
        std::function<void(std::optional<NativeTerminal>)> nativeOpened;
        std::function<void(bool)> nativeClosed;
        std::vector<HostEvent> hostEvents;
        bool throwNativeClose{}, throwNativeOpen{}, pauseNativeFocus{}, pauseConsume{};
        std::function<void(bool)> nativeFocused;
        std::function<void()> consumeLater;
        size_t nativeOpenCount{};
        size_t nativeCloseCount{};
        std::deque<std::function<void()>> queue;
        std::vector<PrepareRequest> preparations;
        std::vector<std::function<void(PrepareReply)>> completions;
        std::vector<TerminalOpenRequest> opens;
        std::vector<InstanceKey> retired;
        std::function<void(HostEvent)> event;
        size_t prepareCount{}, openCount{}, focusCount{}, saveCount{}, listCount{}, discardCount{};
        bool failSave{}, pauseProbe{};
        size_t probeCount{}, failSaveAt{};
        std::vector<std::function<void(ProbeReply)>> probes;
        bool pauseList{};
        std::vector<CatalogRequest> catalogRequests;
        std::vector<std::function<void(CatalogPage)>> catalogReplies;
        // 创建真实 Store 临时目录和可暂停端口。Returns: 不触发命令。Raises: 文件系统错误。
        DockSessionTestRig(bool realHost = false)
        {
            GUID id{};
            CoCreateGuid(&id);
            root = std::filesystem::temp_directory_path() / winrt::to_hstring(id).c_str();
            std::filesystem::create_directories(root);
            store = std::make_shared<DockStore>((root / L"state.json").wstring());
            if (realHost)
            {
                TerminalBackend backend;
                backend.open = [this](auto, auto, auto done) { ++nativeOpenCount; if(throwNativeOpen) throw std::runtime_error("open uncertain"); nativeOpened = done; };
                backend.focus = [this](const auto&, auto, auto done) { nativeFocused=done; if(!pauseNativeFocus) done(true); };
                backend.close = [this](const auto&, auto done) {
                    ++nativeCloseCount;
                    if (throwNativeClose)
                        throw std::runtime_error("native close failure");
                    nativeClosed = done;
                };
                host = std::make_shared<DockTerminalHost>(
                    [this](auto id, auto operation, auto instance, auto, auto done) {
                        ConsumedPlan plan;
                        plan.ok = true;
                        plan.launchPlanId = id;
                        plan.operation = operation;
                        plan.instance = instance;
                        consumeLater = [done, plan] { done(plan); };
                        if (!pauseConsume)
                            consumeLater();
                    },
                    [this](auto) { ++discardCount; },
                    std::move(backend),
                    [this](auto task) { queue.push_back(task); });
            }
            SessionControllerPorts p;
            p.probe = [this](ClientRequest request, auto done) {
                ++probeCount; probes.push_back(done);
                if (!pauseProbe) done({true, request.configuredPath, L"resolved.exe", L"1.0", {false,true}});
            };
            p.prepare = [this](PrepareRequest r, Client, Workspace, auto cb) {++prepareCount; preparations.push_back(r); completions.push_back(cb); };
            p.list = [this](CatalogRequest r, auto cb) {++listCount;catalogRequests.push_back(r);catalogReplies.push_back(cb);if(!pauseList) cb({true,r.workspaceId,r.agentId,{},{},true,L"revision",{}}); };
            p.open = [this](TerminalOpenRequest r) {++openCount; opens.push_back(r); return host ? host->Open(r) : true; };
            p.focus = [this](InstanceKey i, OperationContext o) {++focusCount; return host ? host->Focus(i, std::move(o)) : true; };
            p.close = [this](InstanceKey i, OperationContext o) { if(host) host->Close(i,std::move(o)); };
            p.retire = [this](InstanceKey i) { retired.push_back(i); };
            p.discard = [this](std::wstring) { ++discardCount; };
            p.clearFocus = [](uint64_t) {};
            p.save = [this](const DockStore& s) {++saveCount; if(failSave || (failSaveAt && saveCount == failSaveAt)) throw std::runtime_error("disk"); s.Save(); };
            p.subscribe = [this](auto cb) -> std::function<void()> {
                if (host)
                    return host->Subscribe([this, cb](auto e) {hostEvents.push_back(e);cb(e); });
                event = cb;
                return [this] { event = {}; };
            };
            ports = p;
            controller = std::make_unique<DockSessionController>(store, p, [this](auto f) { queue.push_back(f); });
        }
        // 释放协调器并清空资源回收队列。Returns: 无。
        ~DockSessionTestRig()
        {
            controller.reset();
            host.reset();
            Drain();
            std::filesystem::remove_all(root);
        }
        // 从真实状态文件重新装载并创建全新协调器，不提交命令。
        // Returns: 无。Raises: 状态文件解析或文件系统异常。
        void ReloadControllerFromDisk()
        {
            controller.reset();
            Drain();
            store = std::make_shared<DockStore>((root / L"state.json").wstring());
            controller = std::make_unique<DockSessionController>(store, ports, [this](auto task) { queue.push_back(task); });
        }
        // 登记物理目录。Args: name 目录名称。Returns: 真实项目。Raises: 文件系统错误。
        Workspace AddWorkspace(std::wstring name = L"project")
        {
            auto dir = root / name;
            std::filesystem::create_directories(dir);
            return store->AddWorkspace(dir.wstring(), name);
        }
        // 登记测试客户端。Args: w 所属项目。Returns: 真实客户端。
        Client AddAgent(Workspace w, AgentKind kind = AgentKind::Codex) { return store->AddClient({ {}, w.id, L"codex", {}, kind }); }
        // 登记有确定原生身份的历史会话。Args: w/c 固定来源。Returns: 真实会话。
        Session AddHistoricalSession(Workspace w, Client c) { return store->AddSession({ {}, w.id, c.id, L"history", L"native", SessionState::Exited, false }); }
        // 提交生产核心命令。Args: a/op/k/window 固定请求。Returns: 立即返回。
        void Submit(SessionAction a, std::wstring op, SessionKey k, uint64_t window = 1) { controller->Submit({ a, { op, k, window }, {} }); }
        // 运行全部已排队工作。Returns: 队列排空。Raises: 测试断言。
        void Drain()
        {
            while (!queue.empty())
            {
                auto f = std::move(queue.front());
                queue.pop_front();
                f();
            }
        }
        // 完成指定 Prepare。Args: n 请求下标。Returns: 推进生产核心。
        void CompletePrepare(size_t n = 0)
        {
            auto r = preparations.at(n);
            completions.at(n)({ true, L"plan" + std::to_wstring(n), {}, {}, {}, r.operation.operationId, r.operation.target, r.instance, {} });
            Drain();
        }
        // 发布指定 Open 完成事实。Args: n 请求下标。Returns: 推进生产核心。
        void CompleteOpen(size_t n = 0)
        {
            auto r = opens.at(n);
            EmitHostEvent({ HostEventKind::Opened, r.instance, 1, r.operation.operationId, {}, r.ownerWindowId });
        }
        // 发布宿主事实。Args: e 固定实例事件。Returns: 推进生产核心。
        void EmitHostEvent(HostEvent e)
        {
            event(e);
            Drain();
        }
        // 读取指定窗口快照。Args: w 窗口。Returns: 纯内存快照。
        WorkbenchSnapshot ReadSnapshot(uint64_t w = 1) { return controller->ReadSnapshot(w); }
        // 取得单会话测试的视图。Returns: 首个会话。Raises: 空视图。
        SessionView Row() { return ReadSnapshot().workspaces.at(0).agents.at(0).sessions.at(0); }
    };
}

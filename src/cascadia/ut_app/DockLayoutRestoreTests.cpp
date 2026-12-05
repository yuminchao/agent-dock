#include "precomp.h"
#include "DockLegacyTestLaunch.h"
#include "../TerminalApp/DockLayoutRestore.h"
#include "../TerminalApp/DockAgentLaunch.h"
#include "../TerminalControl/InitialConnectionState.h"
using namespace agent_dock;
class DockLayoutRestoreTests
{
    TEST_CLASS(DockLayoutRestoreTests);
    // 启动恢复及跨窗口移动保持懒加载；只有显式重启解除占位。
    // Args: 无。Returns: 验证延迟标记与运行时代次。Raises: 测试断言失败。
    TEST_METHOD(DeferredLayoutRequiresExplicitActivation)
    {
        using namespace agent_dock;
        constexpr uint64_t id = 987654323;
        const auto cleanup = wil::scope_exit([&] { DockManagedContents::Erase(id); });
        const auto buffer = winrt::guid{L"12345678-1234-1234-1234-123456789abc"};
        DockManagedContents::SetDeferred(id, L"persisted descriptor", buffer);
        const auto initial = DockManagedContents::Get(id);
        VERIFY_IS_TRUE(initial && initial->deferred && initial->pending);
        VERIFY_IS_TRUE(DockManagedContents::BufferSessionId(id, {}) == buffer);
        DockManagedContents::SuspendPendingOnDetach(id);
        VERIFY_IS_FALSE(DockManagedContents::ContinueOnAttach(id).has_value());
        const auto moved = DockManagedContents::Get(id);
        VERIFY_IS_TRUE(moved && moved->deferred && moved->descriptor == initial->descriptor);
        VERIFY_IS_TRUE(moved->generation > initial->generation);
        DockManagedContents::BeginRestart(id, buffer);
        const auto activated = DockManagedContents::Get(id);
        VERIFY_IS_TRUE(activated && !activated->deferred && activated->restarting);
        VERIFY_IS_TRUE(DockManagedContents::MayReplace(id, activated->generation));
        VERIFY_IS_FALSE(DockManagedContents::Current(id, initial->generation));
        VERIFY_IS_TRUE(DockManagedContents::ContinueOnAttach(id).has_value());
    }
    // 稳定身份不依赖缓冲 GUID、原生身份出现时间或临时端点。
    // Args: 无。Returns: 序列化往返断言。Raises: 测试失败。
    TEST_METHOD(DescriptorRoundtripPreservesSemanticIdentity)
    {
        const DockLayoutRestore descriptor{L"workspace", L"client", L"app-session", L"C:\\fixture 项目"};
        const auto serialized = descriptor.Encode();
        const auto restored = DockLayoutRestore::Decode(serialized);
        VERIFY_IS_TRUE(restored.workspaceId == descriptor.workspaceId);
        VERIFY_IS_TRUE(restored.clientId == descriptor.clientId);
        VERIFY_IS_TRUE(restored.appSessionId == descriptor.appSessionId);
        VERIFY_IS_TRUE(restored.workspacePath == descriptor.workspacePath);
        VERIFY_IS_TRUE(serialized.find(L"\"sessionId\"") == std::wstring::npos);
        VERIFY_IS_TRUE(serialized.find(L"pipe") == std::wstring::npos);
        VERIFY_IS_TRUE(serialized.find(L"launch.ps1") == std::wstring::npos);
    }
    // 坏描述必须拒绝，不能被解释为默认 shell 启动。
    // Args: 无。Returns: 拒绝断言。Raises: 测试失败。
    TEST_METHOD(DescriptorRejectsMalformedBindings)
    {
        for (const auto* value : {L"{}", L"[]", L"null", L"not json",
            LR"({"version":2,"workspaceId":"w","clientId":"c","appSessionId":"s","workspacePath":"p"})",
            LR"({"version":1,"workspaceId":"w","clientId":"c","appSessionId":"","workspacePath":"p"})",
            LR"({"version":1,"workspaceId":"w","clientId":"c","appSessionId":"s","workspacePath":"p\u0000x"})",
            LR"({"version":1,"version":1,"workspaceId":"w","clientId":"c","appSessionId":"s","workspacePath":"p"})"})
        {
            bool rejected{};
            try { (void)DockLayoutRestore::Decode(value); } catch (const std::invalid_argument&) { rejected = true; }
            VERIFY_IS_TRUE(rejected);
        }
    }
    // 内容迁移使用真实 ContentId 标记，退役只影响 owned 输出，不信任任意描述。
    // Args: 无。Returns: 标记与退役断言。Raises: 测试失败。
    TEST_METHOD(ContentMarkersSurviveWrapperMovesAndRetireExplicitly)
    {
        const uint64_t owned=0xfffffff1,ordinary=0xfffffff2;
        auto cleanup=wil::scope_exit([&]{DockManagedContents::Erase(owned);});
        VERIFY_IS_FALSE(DockManagedContents::Get(ordinary).has_value());
        DockManagedContents::Set(owned,L"host descriptor");
        VERIFY_IS_TRUE(DockManagedContents::Get(owned)->descriptor==L"host descriptor");
        DockManagedContents::Retire(owned);
        VERIFY_IS_TRUE(DockManagedContents::Get(owned)->retired);
        DockManagedContents::Retire(ordinary);
        VERIFY_IS_FALSE(DockManagedContents::Get(ordinary).has_value());
    }
    // 真实登记解析覆盖跨项目、缺失 CLI、归档、活动重复，保留延迟 native 身份。
    // Args: 无。Returns: 解析及拒绝断言。Raises: 测试失败。
    TEST_METHOD(CurrentMetadataIsRequiredForReplay)
    {
        GUID guid{};VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto directory=std::filesystem::temp_directory_path()/(L"dock-layout-metadata-"+std::wstring{winrt::to_hstring(guid)});
        std::filesystem::create_directory(directory);std::filesystem::create_directory(directory/L"other");
        auto cleanup=wil::scope_exit([&]{std::error_code error;std::filesystem::remove_all(directory,error);});
        DockStore store{(directory/L"metadata.json").wstring()};
        const auto workspace=store.AddWorkspace(directory.wstring(),L"fixture");
        const auto other=store.AddWorkspace((directory/L"other").wstring(),L"other");
        const auto executable=directory/L"fixture.cmd";std::ofstream{executable} << "@exit /b 0";
        const auto client=store.AddClient({{},workspace.id,executable.wstring(),L"",AgentKind::Codex});
        const auto session=store.AddSession({{},workspace.id,client.id,L"fixture",L"",SessionState::Exited,false});
        DockLayoutRestore descriptor{workspace.id,client.id,session.id,workspace.path};
        VERIFY_IS_TRUE(descriptor.Resolve(store,{}).session.nativeId.empty());
        store.BindNativeSession(session.id,workspace.id,client.id,L"01234567-89ab-cdef-0123-456789abcdef");
        VERIFY_IS_FALSE(descriptor.Resolve(store,{}).session.nativeId.empty());
        auto rejects=[&](const DockLayoutRestore& value,const std::set<std::wstring>& active){bool rejected{};try{(void)value.Resolve(store,active);}catch(const std::exception&){rejected=true;}VERIFY_IS_TRUE(rejected);};
        rejects(descriptor,{session.id});
        auto foreign=descriptor;foreign.workspaceId=other.id;foreign.workspacePath=other.path;rejects(foreign,{});
        auto missing=descriptor;missing.clientId=L"missing";rejects(missing,{});
        std::filesystem::remove(executable);rejects(descriptor,{});
        std::ofstream{executable} << "@exit /b 0";store.Archive(session.id);rejects(descriptor,{});
    }
    // Prepare 或 Bind 失败使用同一占位符缓冲后备；重复持久化不得丢失旧 GUID。
    // Args: 无。Returns: 两次保存及真实连接优先断言。Raises: 测试失败。
    TEST_METHOD(FailedPlaceholderPreservesBufferAcrossRepeatedPersistence)
    {
        const winrt::guid original{L"01234567-89ab-cdef-0123-456789abcdef"};
        const winrt::guid actual{L"11234567-89ab-cdef-0123-456789abcdef"};
        for(const uint64_t content:{0xfffffff3,0xfffffff4}){
            DockManagedContents::Set(content,L"descriptor",original);
            const auto first=DockManagedContents::BufferSessionId(content,{});
            VERIFY_IS_TRUE(first==original);
            DockManagedContents::Set(content,L"descriptor",first);
            VERIFY_IS_TRUE(DockManagedContents::BufferSessionId(content,{})==original);
            VERIFY_IS_TRUE(DockManagedContents::BufferSessionId(content,actual)==actual);
            DockManagedContents::Erase(content);
        }
    }
    // 重启只提升本内容代次，旧准备与关闭后的工作失效，其他内容不受授权。
    // Args: 无。Returns: 代次和关闭竞争断言。Raises: 测试失败。
    TEST_METHOD(RestartGenerationRevokesOnlyReplacedContent)
    {
        const uint64_t first=0xfffffff5,other=0xfffffff6;
        auto cleanup=wil::scope_exit([&]{DockManagedContents::Erase(first);DockManagedContents::Erase(other);});
        DockManagedContents::Set(first,L"descriptor");DockManagedContents::Set(other,L"descriptor");
        const auto old=DockManagedContents::Get(first)->generation,unrelated=DockManagedContents::Get(other)->generation;
        DockManagedContents::Set(first,L"descriptor");
        VERIFY_IS_FALSE(DockManagedContents::Current(first,old));
        VERIFY_IS_TRUE(DockManagedContents::Current(other,unrelated));
        const auto current=DockManagedContents::Get(first)->generation;
        VERIFY_IS_TRUE(DockManagedContents::Current(first,current));
        DockManagedContents::Erase(first);VERIFY_IS_FALSE(DockManagedContents::Current(first,current));
        DockManagedContents::Retire(other);VERIFY_IS_FALSE(DockManagedContents::Current(other,unrelated));
    }
    // 真实状态回调重标活动后，当前重启仍可替换自身，其他pane和旧代次仍拒绝。
    // Args: 无。Returns: 活动冲突断言。Raises: 测试失败。
    TEST_METHOD(RestartReactivatedOwnerDoesNotRejectItsOwnGeneration)
    {
        const uint64_t id=0xfffffff7,other=0xfffffff8;
        auto cleanup=wil::scope_exit([&]{DockManagedContents::Erase(id);});
        DockManagedContents::Set(id,L"descriptor");const auto old=DockManagedContents::Get(id)->generation;
        DockManagedContents::BeginRestart(id,{});const auto current=DockManagedContents::Get(id)->generation;
        VERIFY_IS_FALSE(DockManagedContents::ActiveConflict(id,false,id,current));
        VERIFY_IS_TRUE(DockManagedContents::ActiveConflict(other,false,id,current));
        VERIFY_IS_TRUE(DockManagedContents::ActiveConflict(id,false,id,old));
        DockManagedContents::Erase(id);VERIFY_IS_TRUE(DockManagedContents::ActiveConflict(id,false,id,current));
    }
    // 初始buffer阶段未完成时不放行，重复通知和关闭后的完成不产生第二次启动。
    // Args: 无。Returns: 完成门闩断言。Raises: 测试失败。
    TEST_METHOD(InitialBufferStageCompletesOnceAndNeverAfterClose)
    {
        ::Microsoft::Terminal::Control::InitialConnectionState buffer;
        VERIFY_IS_FALSE(buffer.Ready());VERIFY_IS_TRUE(buffer.Complete());VERIFY_IS_TRUE(buffer.Ready());
        VERIFY_IS_FALSE(buffer.Complete());
        ::Microsoft::Terminal::Control::InitialConnectionState closed;
        closed.Close();VERIFY_IS_FALSE(closed.Complete());VERIFY_IS_FALSE(closed.Ready());
    }
    // 完成后重附着继承共享ready；pending转移不丢加载，也不允许旧目标启动。
    // Args: 无。Returns: phase迁移断言。Raises: 测试失败。
    TEST_METHOD(SharedInitialStageSurvivesWrapperTransfer)
    {
        ::Microsoft::Terminal::Control::InitialConnectionState phase;
        const auto old=phase.Attach();phase.Loaded();phase.Detach();
        VERIFY_IS_FALSE(phase.Claim(old));
        const auto next=phase.Attach();VERIFY_IS_FALSE(phase.Ready());
        VERIFY_IS_TRUE(phase.Claim(next));VERIFY_IS_FALSE(phase.Claim(next));
        VERIFY_IS_TRUE(phase.Complete());phase.Detach();phase.Attach();VERIFY_IS_TRUE(phase.Ready());
        VERIFY_IS_FALSE(phase.Complete());
        ::Microsoft::Terminal::Control::InitialConnectionState closed;
        closed.Attach();closed.Detach();const auto target=closed.Attach();closed.Loaded();closed.Close();
        VERIFY_IS_FALSE(closed.Claim(target));VERIFY_IS_FALSE(closed.Complete());
    }
    // pending新owner拒绝旧准备，保留已分配app身份；运行中attach不重绑。
    // Args: 无。Returns: host registry迁移断言。Raises: 测试失败。
    TEST_METHOD(PendingLayoutAttachKeepsLogicalSessionAndRejectsOldOwner)
    {
        const uint64_t id=0xfffffff9;
        auto cleanup=wil::scope_exit([&]{DockManagedContents::Erase(id);});
        DockManagedContents::SetPending(id,L"descriptor",{});
        const auto old=DockManagedContents::Get(id)->generation;
        VERIFY_IS_TRUE(DockManagedContents::ReserveSession(id,old,L"planned")==L"planned");
        const auto moved=DockManagedContents::ContinueOnAttach(id);VERIFY_IS_TRUE(moved.has_value());
        VERIFY_IS_FALSE(DockManagedContents::Current(id,old));
        VERIFY_IS_TRUE(DockManagedContents::ReserveSession(id,moved->generation,L"different")==L"planned");
        bool rejected{};try{DockManagedContents::ReserveSession(id,old,L"late");}catch(...){rejected=true;}VERIFY_IS_TRUE(rejected);
        DockManagedContents::Set(id,L"live runtime");VERIFY_IS_FALSE(DockManagedContents::ContinueOnAttach(id).has_value());
    }
    // 源拆离即撤旧准备，目的尚未附着时也不能使用旧wrapper；逻辑身份仍可接续。
    // Args: 无。Returns: 拆离间隙及运行内容不重绑断言。Raises: 测试失败。
    TEST_METHOD(PendingDetachRevokesBeforeDestinationAttach)
    {
        const uint64_t id=0xfffffff8;
        auto cleanup=wil::scope_exit([&]{DockManagedContents::Erase(id);});
        DockManagedContents::SetPending(id,L"descriptor",{});
        const auto old=DockManagedContents::Get(id)->generation;
        DockManagedContents::ReserveSession(id,old,L"same-logical-session");
        DockManagedContents::SuspendPendingOnDetach(id);
        VERIFY_IS_FALSE(DockManagedContents::Current(id,old));
        const auto detached=DockManagedContents::Get(id);
        VERIFY_IS_TRUE(detached.has_value()&&detached->pending);
        VERIFY_IS_TRUE(detached->reservedSession==L"same-logical-session");
        const auto attached=DockManagedContents::ContinueOnAttach(id);
        VERIFY_IS_TRUE(attached.has_value());
        VERIFY_IS_TRUE(DockManagedContents::ReserveSession(id,attached->generation,L"other")==L"same-logical-session");
        bool rejected{};try{DockManagedContents::ReserveSession(id,old,L"late");}catch(...){rejected=true;}
        VERIFY_IS_TRUE(rejected);
        DockManagedContents::Set(id,L"bound runtime");
        const auto running=DockManagedContents::Get(id)->generation;
        DockManagedContents::SuspendPendingOnDetach(id);
        VERIFY_IS_TRUE(DockManagedContents::Current(id,running));
        VERIFY_IS_FALSE(DockManagedContents::ContinueOnAttach(id).has_value());
    }
    // 重现旧临时启动丢失并验证新 Prepare 生成独立配置，不复用旧 pipe 或脚本。
    // Args: 无。Returns: 清理及重建断言。Raises: 测试失败。
    TEST_METHOD(PrivateLaunchRetiresAndDescriptorPreparesFreshScope)
    {
        GUID guid{}; VERIFY_SUCCEEDED(CoCreateGuid(&guid));
        const auto directory = std::filesystem::temp_directory_path() / (L"dock-layout-fixture-" + std::wstring{winrt::to_hstring(guid)});
        std::filesystem::create_directory(directory);
        auto cleanup = wil::scope_exit([&]{ std::error_code error; std::filesystem::remove_all(directory,error); });
        Workspace workspace{L"w", L"fixture", directory.wstring()};
        const auto fixture=directory/L"fixture.cmd";
        std::ofstream{fixture} << "@echo off\r\nexit /b 0\r\n";
        Client client{L"c", L"w", fixture.wstring(), L"", AgentKind::Codex};
        const DockLayoutRestore descriptor{workspace.id,client.id,L"app-session",workspace.path};
        const auto serialized = descriptor.Encode();
        auto original = DockLegacyTestLaunch::Prepare(client,workspace,directory,directory/L"old");
        const auto oldCommandline = original->commandline;
        std::ifstream oldConfig{directory/L"old/mcp.json"}; std::string oldJson{std::istreambuf_iterator<char>{oldConfig},{}}; oldConfig.close();
        VERIFY_IS_TRUE(std::filesystem::exists(directory/L"old/launch.ps1"));
        original->Stop(); original.reset();
        VERIFY_IS_FALSE(std::filesystem::exists(directory/L"old/launch.ps1"));
        // 真实回放原 Persist 命令：删除后的旧 -File 必须失败，不能被当成可恢复记录。
        auto replayCommand=oldCommandline;
        STARTUPINFOW startup{sizeof(startup)}; PROCESS_INFORMATION process{};
        VERIFY_IS_TRUE(CreateProcessW(nullptr,replayCommand.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process));
        wil::unique_handle child{process.hProcess},thread{process.hThread};
        VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0),WaitForSingleObject(child.get(),10000));
        DWORD exit{};VERIFY_IS_TRUE(GetExitCodeProcess(child.get(),&exit));VERIFY_IS_TRUE(exit!=0);
        WEX::Logging::Log::Comment(L"Legacy persisted private script replay failed after cleanup, as expected");
        const auto restored = DockLayoutRestore::Decode(serialized);
        VERIFY_IS_TRUE(restored.appSessionId == L"app-session");
        auto fresh = DockLegacyTestLaunch::Prepare(client,workspace,directory,directory/L"fresh");
        VERIFY_IS_TRUE(std::filesystem::exists(directory/L"fresh/launch.ps1"));
        VERIFY_IS_TRUE(fresh->commandline != oldCommandline);
        std::ifstream freshConfig{directory/L"fresh/mcp.json"}; const std::string freshJson{std::istreambuf_iterator<char>{freshConfig},{}};
        VERIFY_IS_TRUE(freshJson != oldJson);
        auto freshCommand=fresh->commandline;PROCESS_INFORMATION freshProcess{};
        VERIFY_IS_TRUE(CreateProcessW(nullptr,freshCommand.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&freshProcess));
        wil::unique_handle freshChild{freshProcess.hProcess},freshThread{freshProcess.hThread};
        VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0),WaitForSingleObject(freshChild.get(),10000));
        DWORD freshExit{};VERIFY_IS_TRUE(GetExitCodeProcess(freshChild.get(),&freshExit));VERIFY_ARE_EQUAL(DWORD{0},freshExit);
        fresh->Stop();
    }
};

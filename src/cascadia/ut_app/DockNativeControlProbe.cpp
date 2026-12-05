#include "../TerminalApp/pch.h"
#include "../TerminalApp/TerminalPaneContent.h"
#include "../TerminalSettingsAppAdapterLib/TerminalSettings.h"
#include <windows.ui.xaml.hosting.desktopwindowxamlsource.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <cstdio>

// 驱动真实桌面消息。Args: 无。Returns: 无。Raises: 无。
static void Pump()
{
    for (int i=0;i<30;++i) { MSG m{}; while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);} Sleep(10); }
}
// 独立、无需部署的真实控件迁移探针。Args: 无。Returns: 零表示通过。Raises: 错误写日志。
static int NativeControlProbe(bool crossThread)
{
    using namespace winrt;
    using namespace winrt::Windows::UI::Xaml;
    using namespace winrt::Microsoft::Terminal;
    const char* stage="init";
    try {
        init_apartment(apartment_type::single_threaded);
        stage="App activation";
        auto app=get_activation_factory<winrt::TerminalApp::App>().ActivateInstance<winrt::TerminalApp::App>();
        Application::Current().Resources().MergedDictionaries().Append(winrt::Microsoft::UI::Xaml::Controls::XamlControlsResources());
        stage="settings";
        auto settings=make<Settings::TerminalSettings>();
        TerminalConnection::ConptyConnection connection;
        std::atomic<bool> backgroundOutput{};
        const auto outputToken=connection.TerminalOutput([&](winrt::array_view<const char16_t> output){if(std::u16string_view{output.data(),output.size()}.find(u"DOCK_BACKGROUND_CONTINUES")!=std::u16string_view::npos)backgroundOutput=true;});
        winrt::Windows::Foundation::Collections::ValueSet values;
        values.Insert(L"commandline",box_value(L"cmd.exe /d /q /k"));
        values.Insert(L"startingDirectory",box_value(std::filesystem::current_path().wstring()));
        values.Insert(L"rows",box_value(24u));values.Insert(L"cols",box_value(80u));
        connection.Initialize(values);
        stage="CreateContent";
        auto content=Control::TermControl::CreateContent(settings.as<Control::IControlSettings>(),nullptr,connection);
        Control::TermControl original(content);
        auto pane=make_self<winrt::TerminalApp::implementation::TerminalPaneContent>(Settings::Model::Profile{},nullptr,original);
        const auto id=original.ContentId();pane->SetManagedRestoreDescriptor(L"probe");
        WNDCLASSW wc{};wc.lpfnWndProc=DefWindowProcW;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"DockNativeControlProbe";RegisterClassW(&wc);
        auto hwnd=CreateWindowW(wc.lpszClassName,L"Dock native control validation",WS_OVERLAPPEDWINDOW,0,0,640,480,nullptr,nullptr,wc.hInstance,nullptr);
        Hosting::DesktopWindowXamlSource island;auto native=island.as<IDesktopWindowXamlSourceNative>();check_hresult(native->AttachToWindow(hwnd));HWND child{};check_hresult(native->get_WindowHandle(&child));SetWindowPos(child,nullptr,0,0,600,400,SWP_SHOWWINDOW);
        stage="Load control";island.Content(original);ShowWindow(hwnd,SW_SHOWNOACTIVATE);original.ApplyTemplate();original.UpdateLayout();Pump();
        if(!original.IsLoaded())return 10;
        HANDLE root{};check_bool(DuplicateHandle(GetCurrentProcess(),reinterpret_cast<HANDLE>(connection.RootProcessHandle()),GetCurrentProcess(),&root,0,FALSE,DUPLICATE_SAME_ACCESS));
        if(!root||WaitForSingleObject(root,0)!=WAIT_TIMEOUT)return 11;
        std::printf("Loaded=1 RootPid=%lu Content=%llu\n",GetProcessId(root),id);std::fflush(stdout);
        stage="Detach and close old pane";island.Content(nullptr);original.Detach();pane->MarkDetached();pane->Close();
        if(WaitForSingleObject(root,0)!=WAIT_TIMEOUT||!agent_dock::DockManagedContents::Get(id))return 12;
        const std::u16string backgroundCommand=u"echo DOCK_BACKGROUND_CONTINUES\r";
        connection.WriteInput({backgroundCommand.data(),backgroundCommand.data()+backgroundCommand.size()});Pump();
        if(!backgroundOutput)return 15;
        if(crossThread)
        {
            const agile_ref<Control::IContentHandle> sharedContent{content};
            const agile_ref<TerminalConnection::ConptyConnection> sharedConnection{connection};
            // 保留源引用，验证目标关闭后最终引用可在旧 owner 安全释放。
            std::printf("CrossStaSourceReferencesRetained=1\n");std::fflush(stdout);
            std::atomic<bool> finished{};int threadResult=2;std::atomic<const char*> targetStage{"Starting"};
            const auto sourceThread=GetCurrentThreadId();
            std::thread worker([&,sharedContent,sharedConnection] {
                try {
                    targetStage="STA init";
                    init_apartment(apartment_type::single_threaded);
                    targetStage="WindowsXamlManager";auto xaml=Hosting::WindowsXamlManager::InitializeForCurrentThread();
                    {
                        const auto targetHwnd=CreateWindowW(wc.lpszClassName,L"Dock independent STA target",WS_OVERLAPPEDWINDOW,650,0,640,480,nullptr,nullptr,wc.hInstance,nullptr);
                        Hosting::DesktopWindowXamlSource targetIsland;auto targetNative=targetIsland.as<IDesktopWindowXamlSourceNative>();check_hresult(targetNative->AttachToWindow(targetHwnd));HWND targetChild{};check_hresult(targetNative->get_WindowHandle(&targetChild));SetWindowPos(targetChild,nullptr,0,0,600,400,SWP_SHOWWINDOW);ShowWindow(targetHwnd,SW_SHOWNOACTIVATE);
                        targetStage="Attach agile content";auto target=Control::TermControl::NewControlByAttachingContent(sharedContent.get());targetIsland.Content(target);target.ApplyTemplate();target.UpdateLayout();Pump();
                        if(!target.IsLoaded()||target.ContentId()!=id||target.Connection()!=sharedConnection.get()||WaitForSingleObject(root,0)!=WAIT_TIMEOUT)throw hresult_error(E_FAIL,L"cross STA identity");
                        auto targetPane=make_self<winrt::TerminalApp::implementation::TerminalPaneContent>(Settings::Model::Profile{},nullptr,target);
                        std::printf("CrossStaLoaded=1 SourceThread=%lu TargetThread=%lu Content=%llu\n",sourceThread,GetCurrentThreadId(),id);std::fflush(stdout);
                        targetStage="Close target";std::printf("CrossStaClose=BEGIN\n");std::fflush(stdout);targetPane->Close();
                        targetStage="Pump after Close";std::printf("CrossStaClose=RETURNED\n");std::fflush(stdout);Pump();
                        const auto rootWait=WaitForSingleObject(root,5000);
                        std::printf("CrossStaRootWait=%lu\n",rootWait);std::fflush(stdout);
                        if(rootWait!=WAIT_OBJECT_0)throw hresult_error(E_FAIL,L"cross STA root exit");
                        std::printf("CrossStaRootExit=PASS\n");std::fflush(stdout);
                        targetStage="Clear target island";targetIsland.Content(nullptr);targetStage="Close target island";targetIsland.Close();targetStage="Destroy target HWND";DestroyWindow(targetHwnd);
                    }
                    targetStage="WindowsXamlManager.Close";std::printf("CrossStaManagerClose=BEGIN\n");std::fflush(stdout);xaml.Close();std::printf("CrossStaManagerClose=RETURNED\n");std::fflush(stdout);threadResult=0;
                }catch(const hresult_error& error){std::printf("CrossStaStage=%s HRESULT=%08x %ls\n",targetStage.load(),static_cast<unsigned>(error.code().value),error.message().c_str());std::fflush(stdout);}
                finished=true;
            });
            const auto deadline=GetTickCount64()+20000;while(!finished&&GetTickCount64()<deadline)Pump();
            if(!finished){std::printf("CrossStaTimeout Stage=%s RootWait=%lu\n",targetStage.load(),WaitForSingleObject(root,0));std::fflush(stdout);ExitProcess(50);}
            worker.join();connection.TerminalOutput(outputToken);CloseHandle(root);island.Close();DestroyWindow(hwnd);
            if(threadResult==0&&agent_dock::DockManagedContents::Get(id))return 51;
            std::printf("CrossStaResult=%d\n",threadResult);std::fflush(stdout);return threadResult;
        }
        const auto targetHwnd=CreateWindowW(wc.lpszClassName,L"Dock native target",WS_OVERLAPPEDWINDOW,650,0,640,480,nullptr,nullptr,wc.hInstance,nullptr);
        Hosting::DesktopWindowXamlSource targetIsland;auto targetNative=targetIsland.as<IDesktopWindowXamlSourceNative>();check_hresult(targetNative->AttachToWindow(targetHwnd));HWND targetChild{};check_hresult(targetNative->get_WindowHandle(&targetChild));SetWindowPos(targetChild,nullptr,0,0,600,400,SWP_SHOWWINDOW);ShowWindow(targetHwnd,SW_SHOWNOACTIVATE);
        stage="Reattach";auto target=Control::TermControl::NewControlByAttachingContent(content);targetIsland.Content(target);target.ApplyTemplate();target.UpdateLayout();Pump();
        if(target.ContentId()!=id||target.Connection()!=connection||WaitForSingleObject(root,0)!=WAIT_TIMEOUT)return 13;
        auto targetPane=make_self<winrt::TerminalApp::implementation::TerminalPaneContent>(Settings::Model::Profile{},nullptr,target);
        stage="Close migrated pane";targetPane->Close();Pump();
        if(WaitForSingleObject(root,5000)!=WAIT_OBJECT_0||agent_dock::DockManagedContents::Get(id))return 14;
        connection.TerminalOutput(outputToken);CloseHandle(root);
        targetIsland.Content(nullptr);targetIsland.Close();DestroyWindow(targetHwnd);island.Close();DestroyWindow(hwnd);
        std::printf("DetachOldClose=PASS TwoHwndReattachIdentity=PASS DetachedBackgroundOutput=PASS DescriptorOwnership=PASS MigratedClose=PASS\n");std::fflush(stdout);
        return 0;
    }catch(const hresult_error& e){std::printf("Stage=%s HRESULT=%08x %ls\n",stage,static_cast<unsigned>(e.code().value),e.message().c_str());std::fflush(stdout);return 2;}
}
extern "C" __declspec(dllexport) int RunDockNativeControl(){return NativeControlProbe(false);}
extern "C" __declspec(dllexport) int RunDockNativeCrossThread(){return NativeControlProbe(true);}


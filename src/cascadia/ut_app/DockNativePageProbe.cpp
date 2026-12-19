#include "../TerminalApp/pch.h"
#include "../TerminalApp/TerminalPage.h"
#include "../TerminalApp/DockSidebar.h"
#include "../TerminalApp/DockActiveSessions.h"
#include "../TerminalApp/DockBootstrapView.h"
#include "../TerminalApp/DockSidebarLayout.h"
#include "../TerminalApp/TerminalWindow.h"
#include "../TerminalApp/ContentManager.h"
#include "../TerminalApp/TabRowControl.h"
#include "../TerminalApp/ShortcutActionDispatch.h"
#include "../TerminalApp/CommandPalette.h"
#include <windows.ui.xaml.hosting.desktopwindowxamlsource.h>
#include "../../../tools/agent-dock/OwnWindowInput.h"
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <cstdio>
#include <thread>
#include <winrt/Windows.UI.Xaml.Automation.Provider.h>

namespace TerminalAppLocalTests
{
    // 仅捕获隔离夹具的 XAML。Args: element/path 为自有控件及输出路径。Returns: 无。Raises: 渲染或文件错误。
    void CaptureFixture(const winrt::Windows::UI::Xaml::UIElement& element,const std::filesystem::path& path)
    {
        using namespace winrt::Windows;
        const auto pump=[] {MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(10);};
        const auto visual=element.try_as<UI::Xaml::FrameworkElement>();
        if(!visual || !visual.IsLoaded())throw std::runtime_error{"Fixture capture requires a loaded visual"};
        visual.UpdateLayout();
        if(visual.ActualWidth()<=0 || visual.ActualHeight()<=0)throw std::runtime_error{"Fixture visual has no layout area"};
        UI::Xaml::Media::Imaging::RenderTargetBitmap bitmap;
        auto rendering=bitmap.RenderAsync(element);while(rendering.Status()==Foundation::AsyncStatus::Started)pump();rendering.GetResults();
        if(bitmap.PixelWidth()<=0 || bitmap.PixelHeight()<=0)throw std::runtime_error{"Fixture bitmap has no pixels"};
        auto pixels=bitmap.GetPixelsAsync();while(pixels.Status()==Foundation::AsyncStatus::Started)pump();
        auto buffer=pixels.GetResults();std::vector<uint8_t> bytes(buffer.Length());Storage::Streams::DataReader::FromBuffer(buffer).ReadBytes(bytes);
        const auto expectedBytes=static_cast<uint64_t>(bitmap.PixelWidth())*static_cast<uint64_t>(bitmap.PixelHeight())*4;
        if(bytes.empty() || bytes.size()!=expectedBytes || std::none_of(bytes.begin(),bytes.end(),[](uint8_t value){return value!=0;}))
            throw std::runtime_error{"Fixture bitmap is empty, incomplete or fully transparent"};
        std::printf("FixtureCapture File=%s Width=%d Height=%d Bytes=%zu\n",path.filename().string().c_str(),bitmap.PixelWidth(),bitmap.PixelHeight(),bytes.size());std::fflush(stdout);
        BITMAPFILEHEADER file{};BITMAPINFOHEADER info{};file.bfType=0x4d42;file.bfOffBits=sizeof(file)+sizeof(info);file.bfSize=file.bfOffBits+static_cast<DWORD>(bytes.size());info.biSize=sizeof(info);info.biWidth=bitmap.PixelWidth();info.biHeight=-bitmap.PixelHeight();info.biPlanes=1;info.biBitCount=32;info.biCompression=BI_RGB;
        std::ofstream out{path,std::ios::binary};out.write(reinterpret_cast<char*>(&file),sizeof(file));out.write(reinterpret_cast<char*>(&info),sizeof(info));out.write(reinterpret_cast<char*>(bytes.data()),bytes.size());if(!out)throw std::runtime_error{"Fixture capture failed"};
    }
    struct CancelDialog : winrt::implements<CancelDialog,winrt::TerminalApp::IDialogPresenter>
    {
        int calls{};
        // 模拟用户取消真实关闭确认。Args: dialog 为产品创建的确认框。Returns: 取消。Raises: 无。
        winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::UI::Xaml::Controls::ContentDialogResult> ShowDialog(winrt::Windows::UI::Xaml::Controls::ContentDialog)
        {++calls;co_return winrt::Windows::UI::Xaml::Controls::ContentDialogResult::None;}
    };
    struct SelectResumeDialog : winrt::implements<SelectResumeDialog,winrt::TerminalApp::IDialogPresenter>
    {
        std::wstring selected;
        // 在真实 picker 中选择固定会话。Args: dialog 为生产对话框。Returns: 确认。
        winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::UI::Xaml::Controls::ContentDialogResult> ShowDialog(winrt::Windows::UI::Xaml::Controls::ContentDialog dialog)
        {
            const auto list=dialog.Content().as<winrt::Windows::UI::Xaml::Controls::ListView>();
            for(const auto& value:list.Items()) {
                const auto item=value.as<winrt::Windows::UI::Xaml::Controls::ListViewItem>();
                if(std::wstring{winrt::unbox_value<winrt::hstring>(item.Tag())}==selected)list.SelectedItem(item);
            }
            co_return winrt::Windows::UI::Xaml::Controls::ContentDialogResult::Primary;
        }
    };
    using DialogResult=winrt::Windows::UI::Xaml::Controls::ContentDialogResult;
    using DialogOperation=winrt::Windows::Foundation::IAsyncOperation<DialogResult>;
    using DialogCompleted=winrt::Windows::Foundation::AsyncOperationCompletedHandler<DialogResult>;
    struct CodexChatProbeDialog : winrt::implements<CodexChatProbeDialog, winrt::TerminalApp::IDialogPresenter>
    {
        bool restore{};
        bool closeEmpty{};
        bool closeDuringTurn{};
        bool disconnectDuringSend{};
        bool passed{};
        bool completed{};
        // 驱动实际 Chat 对话框的输入、输出与关闭。
        // Args: dialog 为生产界面。Returns: 关闭结果。Raises: WinUI 异常。
        DialogOperation ShowDialog(winrt::Windows::UI::Xaml::Controls::ContentDialog dialog)
        {
            using namespace winrt;
            using namespace winrt::Windows::UI::Xaml;
            const apartment_context ui;
            const auto layout = dialog.Content().as<Controls::StackPanel>();
            const auto state = layout.Children().GetAt(0).as<Controls::TextBlock>();
            const auto transcript = layout.Children().GetAt(1).as<Controls::TextBox>();
            const auto input = layout.Children().GetAt(2).as<Controls::TextBox>();
            const auto controls = layout.Children().GetAt(3).as<Controls::StackPanel>();
            const auto send = controls.Children().GetAt(0).as<Controls::Button>();
            const auto sample = restore ? L"restored response" : L"new response";
            bool invoked{};
            for (int attempt = 0; attempt < 240; ++attempt)
            {
                if (disconnectDuringSend && invoked && !send.IsEnabled() &&
                    std::wstring_view{ state.Text() }.find(L"发送结果未知") != std::wstring_view::npos)
                {
                    passed = true;
                    break;
                }
                if (closeDuringTurn && !send.IsEnabled() &&
                    std::wstring_view{ transcript.Text() }.find(sample) != std::wstring_view::npos)
                {
                    passed = true;
                    break;
                }
                if (send.IsEnabled())
                {
                    if (closeEmpty)
                    {
                        passed = true;
                        break;
                    }
                    if (std::wstring_view{ transcript.Text() }.find(sample) != std::wstring_view::npos)
                    {
                        passed = true;
                        break;
                    }
                    if (!restore && !invoked)
                    {
                        input.Text(disconnectDuringSend ? L"fixture disconnect" :
                                   closeDuringTurn ? L"fixture interrupted" : L"fixture input");
                        const auto peer = winrt::Windows::UI::Xaml::Automation::Peers::ButtonAutomationPeer{ send };
                        peer.GetPattern(winrt::Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke)
                            .as<winrt::Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();
                        invoked = true;
                    }
                }
                co_await resume_after(std::chrono::milliseconds{ 25 });
                co_await ui;
            }
            completed = true;
            co_return DialogResult::None;
        }
    };
    struct DeferredConfirmation : winrt::implements<DeferredConfirmation,DialogOperation,winrt::Windows::Foundation::IAsyncInfo>
    {
        winrt::Windows::Foundation::AsyncStatus status{winrt::Windows::Foundation::AsyncStatus::Started};DialogCompleted callback{nullptr};
        uint32_t Id()const{return 1;}winrt::hresult ErrorCode()const{return {};}
        winrt::Windows::Foundation::AsyncStatus Status()const{return status;}
        void Cancel(){}void Close(){}
        void Completed(DialogCompleted value){callback=std::move(value);}DialogCompleted Completed()const{return callback;}
        DialogResult GetResults()const{return DialogResult::Primary;}
        // 由 UI 线程模拟用户最终确认，确保移动已完成。Args: 无。Returns: 无。Raises: 回调错误。
        void Finish(){status=winrt::Windows::Foundation::AsyncStatus::Completed;auto handler=std::exchange(callback,nullptr);if(handler)handler(get_strong().as<DialogOperation>(),status);}
    };
    struct DelayedDialog : winrt::implements<DelayedDialog,winrt::TerminalApp::IDialogPresenter>
    {
        int calls{};bool completed{};winrt::com_ptr<DeferredConfirmation> operation=winrt::make_self<DeferredConfirmation>();
        // 保留真实关闭等待，允许窗口迁移后才返回确认。Args: 产品确认框。Returns: 确认。Raises: 无。
        winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::UI::Xaml::Controls::ContentDialogResult> ShowDialog(winrt::Windows::UI::Xaml::Controls::ContentDialog)
        {++calls;return operation.as<DialogOperation>();}
        void Finish(){completed=true;operation->Finish();}
    };
    struct BootstrapDialog : winrt::implements<BootstrapDialog,winrt::TerminalApp::IDialogPresenter>
    {
        int calls{};
        int32_t agentIndex{2};
        bool closeBeforeLoaded{};
        bool maintenanceClosed{};
        int terminalsAtClose{-1};
        std::wstring path;
        winrt::Windows::UI::Xaml::XamlRoot root{nullptr};
        winrt::Windows::UI::Xaml::Controls::ContentDialog maintenance{nullptr};
        // 驱动真实产品 picker；维护对话框使用实际 XAML ShowAsync。
        DialogOperation ShowDialog(winrt::Windows::UI::Xaml::Controls::ContentDialog dialog)
        {
            using namespace winrt::Windows::UI::Xaml::Controls;
            ++calls;
            if(!maintenance) {
                if(auto picker=dialog.Content().try_as<StackPanel>()) {
                    picker.Children().GetAt(0).as<ComboBox>().SelectedIndex(agentIndex);
                    picker.Children().GetAt(1).as<TextBox>().Text(path);
                    co_return DialogResult::Primary;
                }
            }
            maintenance=dialog;dialog.XamlRoot(root);auto showing=dialog.ShowAsync();
            if(closeBeforeLoaded){terminalsAtClose=static_cast<int>(dialog.Content().as<ScrollViewer>().Content().as<StackPanel>().Children().GetAt(1).as<StackPanel>().Children().Size());dialog.Hide();}
            const auto result=co_await showing;
            maintenanceClosed=true;
            co_return result;
        }
    };
    struct NativeViewDialog : winrt::implements<NativeViewDialog,winrt::TerminalApp::IDialogPresenter>
    {
        winrt::Windows::UI::Xaml::XamlRoot root{nullptr};
        winrt::Windows::UI::Xaml::Controls::ContentDialog shown{nullptr};
        // 在自有 XAML 根显示产品原始对话框。Args: dialog 为历史或记忆视图。Returns: 用户关闭结果。Raises: XAML 错误。
        DialogOperation ShowDialog(winrt::Windows::UI::Xaml::Controls::ContentDialog dialog)
        {shown=dialog;dialog.XamlRoot(root);co_return co_await dialog.ShowAsync();}
    };
    // 从真实模板寻找可操作按钮。Args: root 为可视树，name 为按钮文本。Returns: 按钮或空。
    static winrt::Windows::UI::Xaml::Controls::Button BootstrapButton(winrt::Windows::UI::Xaml::DependencyObject root, std::wstring_view name)
    {
        using namespace winrt::Windows::UI::Xaml;
        if(auto button=root.try_as<Controls::Button>())if(winrt::unbox_value_or<winrt::hstring>(button.Content(),L"")==name)return button;
        for(int i=0;i<Media::VisualTreeHelper::GetChildrenCount(root);++i)if(auto found=BootstrapButton(Media::VisualTreeHelper::GetChild(root,i),name))return found;
        return nullptr;
    }
    // 使用现有测试友元访问私有依赖，保持产品初始化路径。
    class TabTests
    {
    public:
        // 创建隔离 Page 并执行实际工厂。Args: 无。Returns: 断言退出码。Raises: WinRT 错误。
        static int NativePageProbe(bool quick=false,bool duringConfirm=false,bool bootstrap=false,bool views=false,bool chat=false)
        {
            using namespace winrt;
            using namespace winrt::Windows::UI::Xaml;
            using namespace winrt::Microsoft::Terminal::Settings::Model;
            namespace impl=winrt::TerminalApp::implementation;
            wchar_t realAgyPath[32768]{};
            const auto realAgyLength = GetEnvironmentVariableW(L"AGENT_DOCK_AGY_NATIVE_PROBE", realAgyPath, ARRAYSIZE(realAgyPath));
            const bool realAgy = realAgyLength > 0 && realAgyLength < ARRAYSIZE(realAgyPath);
            const auto probeStarted=GetTickCount64();
            init_apartment(apartment_type::single_threaded);
            auto app=get_activation_factory<winrt::TerminalApp::App>().ActivateInstance<winrt::TerminalApp::App>();
            Application::Current().Resources().MergedDictionaries().Append(winrt::Microsoft::UI::Xaml::Controls::XamlControlsResources());
            auto xamlManager=Hosting::WindowsXamlManager::InitializeForCurrentThread();
            // 所有页面和岛先析构，再在所属 STA 显式关闭 XAML，避免进程卸载时遗留框架线程。
            auto closeXaml=wil::scope_exit([&] {
                app=nullptr;xamlManager.Close();
                for(int i=0;i<30;++i){MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(10);}
                std::printf("PageXamlManagerShutdown=PASS\n");std::fflush(stdout);
            });
            const auto root=std::filesystem::current_path()/L"page-fixture"/std::to_wstring(GetTickCount64());
            std::filesystem::create_directories(root);
            SetEnvironmentVariableW(L"AGENT_DOCK_UI_PREFS_ROOT",(root/L"ui-prefs").c_str());
            auto& service=agent_dock::DockServiceHosts::Shared();
            {std::lock_guard guard(service.gate);const auto result=service.host->Start(std::filesystem::current_path().wstring(),root.wstring());if(!result.ok())return 21;service.dataRoot=root;service.started=true;}
            auto stop=wil::scope_exit([&]{service.host->Stop();});
            std::printf("IsolatedServicesRoot=%ls\n",root.c_str());std::fflush(stdout);
            auto props=make_self<impl::WindowProperties>();props->WindowId(77);
            auto manager=make_self<impl::ContentManager>();
            const auto repository=std::filesystem::current_path();
            const auto node=repository/L"runtime/node/node.exe";
            const auto fixtureRuntime=root/L"runtime-fixture";
            std::filesystem::create_directories(fixtureRuntime/L"runtime/node");
            std::filesystem::copy_file(node,fixtureRuntime/L"runtime/node/node.exe");
            std::filesystem::copy(repository/L"cli-runtime",fixtureRuntime/L"cli-runtime",std::filesystem::copy_options::recursive);
            std::filesystem::copy(repository/L"adapters",fixtureRuntime/L"adapters",std::filesystem::copy_options::recursive);
            std::filesystem::copy_file(repository/L"cli-runtime/tests/fixtures/page-service-driver.mjs",fixtureRuntime/L"cli-runtime/driver.mjs",std::filesystem::copy_options::overwrite_existing);
            const auto agyProject = root / L"验收 project";
            const auto secondAgyProject = root / L"隔离 project";
            if (realAgy)
            {
                if (!std::filesystem::is_regular_file(realAgyPath)) return 250;
                const auto cliProfile = root / L"agy-profile";
                const auto agyConfig = cliProfile / L".gemini/antigravity-cli";
                std::filesystem::create_directories(agyConfig);
                std::filesystem::create_directories(agyProject);
                std::filesystem::create_directories(secondAgyProject);
                // 保持测试数据与交互首启配置隔离。测试 runner 显式传递加载目录。
                std::filesystem::create_directories(fixtureRuntime / L"logs");
                Json::Value fixtureSettings;
                fixtureSettings["modelProvider"] = "gemini";
                fixtureSettings["model"] = "Fixture Neon";
                fixtureSettings["trustedWorkspaces"].append(to_string(agyProject.wstring()));
                fixtureSettings["trustedWorkspaces"].append(to_string(secondAgyProject.wstring()));
                auto& model = fixtureSettings["customModelsConfig"]["customModels"]["gemini-4-neon-medium"];
                model["modelName"] = "gemini-api://gemini-4-neon-medium";
                model["label"] = "Fixture Neon";
                model["toolFormatterType"] = "TOOL_FORMATTER_TYPE_NONE";
                model["modelFeatures"]["supportsToolCalls"] = true;
                model["modelFeatures"]["supportsThinking"] = false;
                fixtureSettings["permissions"]["allow"].append("mcp(agent_dock_memory/*)");
                std::filesystem::copy_file(repository / L"agent-dock-mcp.exe", fixtureRuntime / L"agent-dock-mcp.exe");
                std::filesystem::copy_file(repository / L"cli-runtime/driver.mjs", fixtureRuntime / L"cli-runtime/driver.mjs",
                                           std::filesystem::copy_options::overwrite_existing);
                const auto runner = fixtureRuntime / L"cli-runtime/runner.mjs";
                std::ifstream original{runner, std::ios::binary};
                std::string runnerSource{std::istreambuf_iterator<char>{original}, {}};
                original.close();
                const auto spawn = runnerSource.find("    child=spawn(plan.resolvedExecutable,plan.argv,");
                if (spawn == std::string::npos) return 251;
                runnerSource.insert(spawn, R"JS(    const path = await import('node:path');
    const fs = await import('node:fs/promises');
    const fixtureRoot = path.dirname(plan.cwd);
    const profile = path.join(fixtureRoot, 'agy-profile');
    const promptFile = path.join(plan.cwd, 'test-prompt.txt');
    const deadline = Date.now() + 20000;
    let prompt;
    while (prompt === undefined && Date.now() < deadline) {
      try { prompt = await fs.readFile(promptFile, 'utf8'); }
      catch (error) {
        if (error.code !== 'ENOENT') throw error;
        await new Promise(resolve => setTimeout(resolve, 100));
      }
    }
    if (!prompt) throw new Error('missing fixture prompt');
    await fs.unlink(promptFile);
    plan.argv.push('--settings', path.join(profile, '.gemini', 'antigravity-cli', 'settings.json'),
      '--model', 'gemini-4-neon-medium', '--print', prompt, '--output-format', 'json', '--print-timeout', '40s');
    process.env.USERPROFILE = profile;
)JS");
                const auto callback = runnerSource.find("const outcome=await new Promise(resolve=>{");
                if (callback == std::string::npos) return 251;
                runnerSource.insert(callback + std::string_view{"const outcome=await new Promise("}.size(), "async ");
                runnerSource.replace(runnerSource.find("stdio:'inherit'"), std::string_view{"stdio:'inherit'"}.size(),
                                     "stdio:['ignore','inherit','inherit']");
                const auto closeHandler = runnerSource.find("child.once('close',(code,signal)=>resolve({code,signal}))");
                if (closeHandler == std::string::npos) return 251;
                runnerSource.replace(closeHandler, std::string_view{"child.once('close',(code,signal)=>resolve({code,signal}))"}.size(),
                                     "child.once('close',(code,signal)=>setTimeout(()=>resolve({code,signal}), 90000))");
                std::ofstream fixtureRunner{runner, std::ios::binary | std::ios::trunc};
                fixtureRunner << runnerSource;
                if (!fixtureRunner) return 251;
                std::ofstream file{agyConfig / L"settings.json", std::ios::binary};
                file << fixtureSettings;
                if (!file) return 251;
            }
            std::filesystem::create_directories(root/L"new-workbench");
            agent_dock::DockStore seed{(root/L"new-workbench/workbench.json").wstring()};
            const auto project=seed.AddWorkspace(realAgy ? agyProject.wstring() : root.wstring(),L"服务项目");
            agent_dock::Client client{};
            agent_dock::Session source{}, destination{};
            if (!realAgy)
            {
                client = seed.AddClient({{}, project.id, node.wstring(), {}, agent_dock::AgentKind::Codex});
                source = seed.AddSession({{}, project.id, client.id, L"来源会话", L"native-source", agent_dock::SessionState::Exited, false});
                destination = seed.AddSession({{}, project.id, client.id, L"目标会话", L"native-target", agent_dock::SessionState::Exited, false});
            }
            std::wstring otherProjectId;
            const bool dragProbe = !views && !bootstrap && !realAgy &&
                GetEnvironmentVariableW(L"AGENT_DOCK_PROJECT_DRAG_PROBE", nullptr, 0) > 0;
            std::optional<agent_dock::Client> secondAgyClient;
            if (realAgy)
            {
                const auto second = seed.AddWorkspace(secondAgyProject.wstring(), L"隔离项目");
                secondAgyClient = seed.AddClient({{}, second.id, realAgyPath, {}, agent_dock::AgentKind::Antigravity});
            }
            if (views || dragProbe)
            {
                if (views) seed.SetWorkspacePinned(project.id, true);
                std::filesystem::create_directories(root / L"other-project");
                otherProjectId = seed.AddWorkspace((root / L"other-project").wstring(), L"另一个项目").id;
            }
            seed.Save();
            if (views)
            {
                agent_dock::SaveActiveSessions(agent_dock::ActiveSessionsPath(), {
                    { project.id, client.id, source.id, source.name, project.name, L"Codex" },
                    { project.id, client.id, destination.id, destination.name, project.name, L"Codex" },
                });
            }
            auto page=make_self<impl::TerminalPage>(*props,*manager);
            // 目录同步由用例主动触发，避免墙钟定时器混入主题和布局的请求计数。
            page->_dockWorkbench=agent_dock::DockWorkbenchServices::Create({fixtureRuntime.wstring(),(root/L"new-workbench").wstring()}, {}, false);
            CascadiaSettings settings{LR"({"defaultProfile":"{6239a42c-1111-49a3-80bd-e8fdd045185c}","showTabsInTitlebar":false,"profiles":[{"name":"fixture","guid":"{6239a42c-1111-49a3-80bd-e8fdd045185c}","commandline":"cmd.exe /d /q /k","closeOnExit":"never","unfocusedAppearance":{"background":"#101010","foreground":"#eeeeee"}}]})",L""};
            page->SetSettings(settings,false);
            if (views) page->SetDockHomeStartup();
            page->Create();
            if (!page->_dockHostEndpoint || page->_dockTerminalRouter.expired()) return 60;
            std::printf("EarlyHostRegistration=PASS\n");
            std::printf("PageCreate=PASS\n");std::fflush(stdout);
            const auto failedRoot=root/L"failed-service";
            std::filesystem::create_directories(failedRoot);
            {std::ofstream out{failedRoot/L"workbench.json"};out<<"{ broken registration";}
            auto failedProps=make_self<impl::WindowProperties>();failedProps->WindowId(79);
            auto failedPage=make_self<impl::TerminalPage>(*failedProps,*manager);
            failedPage->_dockWorkbench=agent_dock::DockWorkbenchServices::Create({std::filesystem::current_path().wstring(),failedRoot.wstring()});
            failedPage->SetSettings(settings,false);failedPage->Create();
            if(!failedPage->_dockHostEndpoint)return 62;
            WNDCLASSW wc{};wc.lpfnWndProc=DefWindowProcW;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"DockPageProbe";RegisterClassW(&wc);
            auto hwnd=CreateWindowW(wc.lpszClassName,L"Dock page validation",WS_OVERLAPPEDWINDOW,0,0,1000,700,nullptr,nullptr,wc.hInstance,nullptr);
            Hosting::DesktopWindowXamlSource island;auto native=island.as<IDesktopWindowXamlSourceNative>();check_hresult(native->AttachToWindow(hwnd));HWND child{};check_hresult(native->get_WindowHandle(&child));SetWindowPos(child,nullptr,0,0,960,640,SWP_SHOWWINDOW);
            island.Content(*page);ShowWindow(hwnd,SW_SHOWNOACTIVATE);
            for(int i=0;i<50;++i){MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(10);}
            std::printf("PageLoaded=%d Tabs=%u\n",page->IsLoaded(),page->_tabs.Size());std::fflush(stdout);
            const auto deadline=GetTickCount64()+5000;
            while(failedPage->_dockWorkbenchSnapshot.modelPhase==agent_dock::WorkbenchModelPhase::Loading && GetTickCount64()<deadline)
            {MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(10);}
            if(failedPage->_dockWorkbenchSnapshot.modelPhase!=agent_dock::WorkbenchModelPhase::Failed || !failedPage->_dockWorkbenchSnapshot.modelError)return 63;
            if(page->_dockWorkbenchSnapshot.modelPhase!=agent_dock::WorkbenchModelPhase::Ready)return 64;
            std::printf("PageServiceReadyAndFailureObservable=PASS\n");std::fflush(stdout);
            if(page->_DockSnapshot()->Workspaces().size()!=((views || realAgy || dragProbe) ? 2u : 1u) || page->_DockSnapshot()->Workspaces()[0].id!=project.id || page->_dockCatalogTimer)return 65;
            std::printf("PageControllerOwnsModel=PASS\n");std::fflush(stdout);
            failedPage=nullptr;
            page->_hostingHwnd=hwnd;
            const auto servicePump=[] {
                const auto until = GetTickCount64() + 1500;
                do
                {
                    MSG message{};
                    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                    {
                        TranslateMessage(&message);
                        DispatchMessageW(&message);
                    }
                    Sleep(10);
                } while (GetTickCount64() < until);
            };
            if(!bootstrap){page->_dockWorkbench->SelectWorkspaceView(77,project.id);servicePump();}
            if (dragProbe)
            {
                wchar_t mode[16]{};
                GetEnvironmentVariableW(L"AGENT_DOCK_PROJECT_DRAG_PROBE", mode, ARRAYSIZE(mode));
                if (std::wstring_view{ mode } != L"mouse")
                {
                    // 使用真实树项坐标验证落点、取消和持久化，无需占用桌面输入。
                    const auto sidebar = get_self<impl::DockSidebar>(page->DockNavigation());
                    page->UpdateLayout();
                    const auto tree = sidebar->AgentTree();
                    const auto first = page->_dockAgentNodes.at(0).first;
                    const auto second = page->_dockAgentNodes.at(1).first;
                    const auto pointOn = [&](const auto& node, float y) {
                        return tree.ContainerFromNode(node).template as<FrameworkElement>().TransformToVisual(tree).TransformPoint({ 40, y });
                    };
                    const auto start = pointOn(second, 12);
                    const auto before = pointOn(first, 4);
                    const auto after = pointOn(first, 24);
                    page->_dockProjectDrag.emplace(nullptr, start, otherProjectId, false, false);
                    if (page->_DockProjectDropAt({ start.X, start.Y - 4 }) || page->_dockProjectDrag->moving) return 245;
                    const auto upper = page->_DockProjectDropAt(before);
                    if (!upper || upper->anchor != project.id || upper->after || sidebar->ProjectDropLine().Visibility() != Visibility::Visible) return 246;
                    const auto upperY = sidebar->ProjectDropOffset().Y();
                    const auto lower = page->_DockProjectDropAt(after);
                    if (!lower || !lower->after || sidebar->ProjectDropOffset().Y() <= upperY) return 247;
                    page->_DockFinishProjectDrag({ -1, after.Y });
                    if (page->_dockProjectDrag || sidebar->ProjectDropLine().Visibility() != Visibility::Collapsed ||
                        page->_dockAgentNodes.front().second != project.id) return 248;
                    page->_dockProjectDrag.emplace(nullptr, start, otherProjectId, false, false);
                    page->_DockFinishProjectDrag(before);
                    servicePump();
                    const agent_dock::DockStore saved{ (root/L"new-workbench/workbench.json").wstring() };
                    if (saved.Workspaces().front().id != otherProjectId || page->_dockAgentNodes.front().first != second ||
                        !first.IsExpanded() || second.IsExpanded() || page->_dockWorkbenchSnapshot.selectedWorkspaceId != project.id) return 249;
                    const auto click = pointOn(second, 10);
                    page->_dockProjectDrag.emplace(nullptr, click, otherProjectId, false, false);
                    page->_DockFinishProjectDrag(click);
                    servicePump();
                    if (!second.IsExpanded() || page->_dockWorkbenchSnapshot.selectedWorkspaceId != otherProjectId) return 250;
                    std::printf("ProjectDragLayout=PASS Threshold=PASS Indicator=PASS Cancel=PASS Persisted=PASS Click=PASS\n");
                    return 0;
                }
                // 仅在测试窗口实际拥有输入时执行短距离拖动，失去前台立即停止。
                const auto previousWindow = GetForegroundWindow();
                POINT previousPoint{};
                if (!GetCursorPos(&previousPoint) || (GetAsyncKeyState(VK_LBUTTON) & 0x8000))
                {
                    std::printf("ProjectDrag guard: cursor unavailable or button down\n");
                    return 243;
                }
                bool down = false;
                const auto release = wil::scope_exit([&] {
                    if (down)
                    {
                        INPUT up{};
                        up.type = INPUT_MOUSE;
                        up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
                        SendInput(1, &up, sizeof(up));
                    }
                    if (GetForegroundWindow() == hwnd)
                    {
                        SetCursorPos(previousPoint.x, previousPoint.y);
                        if (previousWindow) SetForegroundWindow(previousWindow);
                    }
                });
                ShowWindow(hwnd, SW_SHOW);
                SetForegroundWindow(hwnd);
                SetFocus(child);
                servicePump();
                const auto sidebar = get_self<impl::DockSidebar>(page->DockNavigation());
                page->UpdateLayout();
                const auto first = page->_dockAgentNodes.at(0).first;
                const auto second = page->_dockAgentNodes.at(1).first;
                const auto expanded = first.IsExpanded();
                const auto origin = [&](const auto& node, float y) {
                    const auto row = node.Content().template as<FrameworkElement>();
                    return row.TransformToVisual(*page).TransformPoint({ 42, y });
                };
                const auto mouse = [&](DWORD flags, winrt::Windows::Foundation::Point pt) {
                    const auto scale = page->XamlRoot().RasterizationScale();
                    POINT screen{ static_cast<LONG>(pt.X * scale), static_cast<LONG>(pt.Y * scale) };
                    if (!ClientToScreen(child, &screen) || GetForegroundWindow() != hwnd ||
                        GetAncestor(WindowFromPoint(screen), GA_ROOT) != hwnd)
                    {
                        std::printf("ProjectDrag guard: flags=%lu foreground=%d hit=%d x=%ld y=%ld\n",
                            flags, GetForegroundWindow() == hwnd, GetAncestor(WindowFromPoint(screen), GA_ROOT) == hwnd,
                            screen.x, screen.y);
                        return false;
                    }
                    INPUT input{};
                    input.type = INPUT_MOUSE;
                    input.mi.dwFlags = flags | MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
                    input.mi.dx = MulDiv(screen.x - GetSystemMetrics(SM_XVIRTUALSCREEN), 65535, GetSystemMetrics(SM_CXVIRTUALSCREEN) - 1);
                    input.mi.dy = MulDiv(screen.y - GetSystemMetrics(SM_YVIRTUALSCREEN), 65535, GetSystemMetrics(SM_CYVIRTUALSCREEN) - 1);
                    if (SendInput(1, &input, sizeof(input)) != 1)
                    {
                        std::printf("ProjectDrag SendInput error=%lu\n",GetLastError());
                        return false;
                    }
                    if (flags) down = flags == MOUSEEVENTF_LEFTDOWN;
                    for (int i = 0; i < 8; ++i)
                    {
                        MSG m{};
                        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
                        Sleep(5);
                    }
                    return true;
                };
                const auto start = origin(second, 12);
                const auto end = origin(first, 5);
                if (!mouse(0, start) || !mouse(MOUSEEVENTF_LEFTDOWN, start)) return 243;
                const bool pressed = page->_dockProjectDrag.has_value();
                if (!mouse(0, { start.X, start.Y - 16 }) || !mouse(0, end)) return 243;
                const bool line = sidebar->ProjectDropLine().Visibility() == Visibility::Visible;
                std::printf("ProjectDrag Moving=%d\n",page->_dockProjectDrag && page->_dockProjectDrag->moving);
                if (!mouse(MOUSEEVENTF_LEFTUP, end)) return 243;
                servicePump();
                const bool ordered = page->_dockAgentNodes.front().second == otherProjectId;
                const bool preserved = first.IsExpanded() == expanded && !second.IsExpanded() &&
                    page->_dockWorkbenchSnapshot.selectedWorkspaceId == project.id && !page->_dockProjectDrag &&
                    sidebar->ProjectDropLine().Visibility() == Visibility::Collapsed;
                std::printf("ProjectDrag Pressed=%d Line=%d Ordered=%d Preserved=%d\n",pressed,line,ordered,preserved);
                if (!pressed || !line || !ordered || !preserved) return 241;
                const agent_dock::DockStore saved{ (root/L"new-workbench/workbench.json").wstring() };
                if (saved.Workspaces().front().id != otherProjectId) return 242;
                std::printf("ProjectDragPersisted=PASS\n");
                const auto click = origin(second, 10);
                if (!mouse(0, click) || !mouse(MOUSEEVENTF_LEFTDOWN, click) || !mouse(MOUSEEVENTF_LEFTUP, click)) return 243;
                servicePump();
                if (!second.IsExpanded() || page->_dockWorkbenchSnapshot.selectedWorkspaceId != otherProjectId) return 244;
                std::printf("ProjectClickAfterDrag=PASS\n");
                return 0;
            }
            if (realAgy)
            {
                using namespace agent_dock;
                const auto waitFor = [&](auto condition, unsigned milliseconds) {
                    const auto until = GetTickCount64() + milliseconds;
                    while (!condition() && GetTickCount64() < until) servicePump();
                    return condition();
                };
                const auto memory = service.host->Bind(to_string(project.id), MemoryActor::User);
                if (!memory.result.ok()) return 252;
                const auto secondMemory = service.host->Bind(to_string(secondAgyClient->workspaceId), MemoryActor::User);
                if (!secondMemory.result.ok()) return 252;
                const auto call = [&](const auto& channel, const char* method, Json::Value params) {
                    Json::Value request;
                    request["id"] = method;
                    request["method"] = method;
                    request["params"] = std::move(params);
                    return service.host->Call(channel, request);
                };
                Json::Value summary;
                summary["scope"] = "project";
                summary["name"] = "MEMORY.md";
                summary["content"] = "The isolated test phrase is NEON-NATIVE-COBALT.";
                summary["expected"] = 0;
                if (!call(memory.channel, "memory.write", summary).response.isMember("result")) return 253;
                summary["content"] = "The isolated test phrase is NEON-NATIVE-VIOLET.";
                if (!call(secondMemory.channel, "memory.write", summary).response.isMember("result")) return 253;
                auto addDialog = make_self<BootstrapDialog>();
                addDialog->agentIndex = 2;
                addDialog->path = realAgyPath;
                addDialog->root = page->XamlRoot();
                page->_dialogPresenter = addDialog.as<winrt::TerminalApp::IDialogPresenter>();
                page->_DockAddAgent();
                if (!waitFor([&] { return page->_tabs.Size() == 1 ||
                    (addDialog->maintenance && addDialog->maintenance.IsPrimaryButtonEnabled()); }, 20000)) return 265;
                if (page->_tabs.Size() == 0)
                {
                    const auto button = BootstrapButton(addDialog->maintenance, L"添加 Agent");
                    if (!button) return 266;
                    const auto peer = Automation::Peers::ButtonAutomationPeer{button};
                    peer.GetPattern(Automation::Peers::PatternInterface::Invoke).as<Automation::Provider::IInvokeProvider>().Invoke();
                    if (!waitFor([&] { return addDialog->maintenanceClosed && page->_tabs.Size() == 1; }, 26000)) return 267;
                }
                const auto registered = DockStore{(root / L"new-workbench/workbench.json").wstring()}.Clients(project.id);
                if (registered.size() != 1 || registered[0].kind != AgentKind::Antigravity) return 268;
                client = registered[0];
                std::printf("AntigravityNativePickerAndRegistration=PASS\n");
                std::fflush(stdout);
                page->_DockNewAgentSession(secondAgyClient->id, {}, secondAgyClient->workspaceId);
                if (!waitFor([&] { return page->_tabs.Size() == 2; }, 20000)) return 254;
                const auto terminal = [&](uint32_t index = 0) {
                    return page->_GetTabImpl(page->_tabs.GetAt(index))->GetRootPane()->GetTerminalControl();
                };
                servicePump();
                servicePump();
                {
                    std::ofstream prompt{agyProject / L"test-prompt.txt"};
                    prompt << "Use edit_memory once to write project note neon-native.md with expected_version 0. "
                              "Content must begin with YAML front matter containing description: Isolated verification, "
                              "followed by the text NORTH-EMBER-731. After success, reply with the isolated test phrase from project memory.";
                }
                {
                    std::ofstream prompt{secondAgyProject / L"test-prompt.txt"};
                    prompt << "Use edit_memory once to write project note neon-native.md with expected_version 0. "
                              "Content must begin with YAML front matter containing description: Isolated verification, "
                              "followed by the text SOUTH-SNOW-729. After success, reply with the isolated test phrase from project memory.";
                }
                Json::Value read;
                read["scope"] = "project";
                read["name"] = "neon-native.md";
                const auto stored = [&] {
                    const auto response = call(memory.channel, "memory.read_raw", read);
                    const auto& content = response.response["result"]["content"];
                    return content.isString() && content.asString().find("NORTH-EMBER-731") != std::string::npos;
                };
                if (!waitFor([&] { return std::wstring_view{terminal().ReadEntireBuffer()}.find(L"NEON-NATIVE-COBALT") != std::wstring_view::npos && stored(); }, 65000))
                {
                    const auto buffer = to_string(terminal().ReadEntireBuffer());
                    std::printf("AntigravityFirstTurn=FAIL Stored=%d Buffer=%s\n", stored(), buffer.substr(buffer.size() > 3000 ? buffer.size() - 3000 : 0).c_str());
                    std::fflush(stdout);
                    return 255;
                }
                const auto workbenchPath = (root / L"new-workbench/workbench.json").wstring();
                const auto sessions = DockStore{workbenchPath}.Sessions(project.id);
                const auto session = std::ranges::find_if(sessions, [](const auto& item) { return item.nativeId.size() == 36; });
                if (session == sessions.end()) return 256;
                const SessionKey sessionKey{project.id, client.id, session->id};
                const auto expectedNativeId = session->nativeId;
                const auto secondStored = [&] {
                    const auto response = call(secondMemory.channel, "memory.read_raw", read);
                    const auto& value = response.response["result"]["content"];
                    return value.isString() && value.asString().find("SOUTH-SNOW-729") != std::string::npos &&
                        value.asString().find("NORTH-EMBER-731") == std::string::npos;
                };
                if (!waitFor([&] {
                    return std::wstring_view{terminal(1).ReadEntireBuffer()}.find(L"NEON-NATIVE-VIOLET") != std::wstring_view::npos && secondStored();
                }, 55000)) return 262;
                const auto secondSessions = DockStore{workbenchPath}.Sessions(secondAgyClient->workspaceId);
                if (secondSessions.size() != 1 || secondSessions[0].nativeId.empty() || secondSessions[0].nativeId == expectedNativeId)
                    return 263;
                const SessionKey secondKey{secondAgyClient->workspaceId, secondAgyClient->id, secondSessions[0].id};
                page->_dockWorkbench->Submit({SessionAction::Close, {L"native-agy-close-other", secondKey, 77}});
                if (!waitFor([&] { return page->_tabs.Size() == 1; }, 12000)) return 264;
                page->_dockWorkbench->SelectWorkspaceView(77, project.id);
                servicePump();
                std::printf("AntigravityParallelProjectMemoryIsolation=PASS\n");
                std::printf("AntigravityNativeCreateOpeningAndMcpWrite=PASS\n");
                std::fflush(stdout);
                page->_dockWorkbench->Submit({SessionAction::Close, {L"native-agy-close", sessionKey, 77}});
                if (!waitFor([&] { return page->_tabs.Size() == 0; }, 12000)) return 257;
                page->_DockActivate(sessionKey);
                if (!waitFor([&] { return page->_tabs.Size() == 1; }, 25000)) return 258;
                servicePump();
                servicePump();
                {
                    std::ofstream prompt{agyProject / L"test-prompt.txt"};
                    prompt << "Use memory_read_raw to read project neon-native.md, then reply exactly with READBACK_RESULT followed by the stored token.";
                }
                if (!waitFor([&] { return std::wstring_view{terminal().ReadEntireBuffer()}.find(L"READBACK_RESULT NORTH-EMBER-731") != std::wstring_view::npos; }, 60000))
                {
                    const auto buffer = to_string(terminal().ReadEntireBuffer());
                    std::printf("AntigravityResume=FAIL Buffer=%s\n", buffer.substr(buffer.size() > 2500 ? buffer.size() - 2500 : 0).c_str());
                    return 259;
                }
                const auto resumed = DockStore{workbenchPath}.Sessions(project.id);
                if (std::ranges::count_if(resumed, [&](const auto& item) { return item.nativeId == expectedNativeId; }) != 1) return 260;
                std::printf("AntigravityNativeExactResumeAndMcpRead=PASS\n");
                std::fflush(stdout);
                page->_dockWorkbench->Submit({SessionAction::Close, {L"native-agy-close-resumed", sessionKey, 77}});
                if (!waitFor([&] { return page->_tabs.Size() == 0; }, 12000)) return 261;
                island.Content(nullptr);
                island.Close();
                DestroyWindow(hwnd);
                return 0;
            }
            if (chat)
            {
                island.Content(nullptr);
                DestroyWindow(hwnd);
                return 0;
            }
            if(views)
            {
                const auto sidebarView = page->DockNavigation();
                const auto bot = sidebarView.FindName(L"BotButton").as<FrameworkElement>();
                const auto heading = sidebarView.FindName(L"WorkspaceHeading").as<FrameworkElement>();
                const auto botBottom = bot.TransformToVisual(sidebarView).TransformPoint({ 0, static_cast<float>(bot.ActualHeight()) }).Y;
                const auto headingTop = heading.TransformToVisual(sidebarView).TransformPoint({ 0, 0 }).Y;
                if (bot.ActualHeight() <= 0 || heading.ActualHeight() <= 0 || botBottom > headingTop) return 270;
                std::printf("BotsAboveLocalProjects=PASS\n");
                const auto botSidebar = get_self<impl::DockSidebar>(sidebarView);
                const auto settingsGeneration = page->_dockBotSettingsGeneration;
                botSidebar->BotSettingsFlyout().ShowAt(botSidebar->BotSettingsButton());
                servicePump();
                if (page->_dockBotSettingsGeneration != settingsGeneration + 1 || page->_tabs.Size() != 0) return 271;
                const auto botChoice = botSidebar->BotChoice();
                std::printf("BotPicker Count=%u Selected=%d Enabled=%d\n",
                            botChoice.Items().Size(), botChoice.SelectedIndex(), botSidebar->BotApply().IsEnabled());
                std::fflush(stdout);
                if (botChoice.Items().Size() != 1 || botChoice.SelectedIndex() != 0 || !botSidebar->BotApply().IsEnabled()) return 273;
                const auto botItem = botChoice.SelectedItem().as<Controls::ComboBoxItem>();
                if (unbox_value<hstring>(botItem.Content()) != L"Codex" || unbox_value<hstring>(botItem.Tag()) != L"codex") return 274;
                botSidebar->BotSettingsFlyout().Hide();
                servicePump();
                std::puts("BotSettingsOpensWithoutTerminal=PASS");
                const auto projects = page->DockHomeProjects();
                const auto sessions = page->DockHomeSessions();
                if (page->DockHome().Visibility() != Visibility::Visible || page->_tabs.Size() != 0 ||
                    projects.Items().Size() != 2 || sessions.Items().Size() != 2 ||
                    projects.ActualWidth() <= 0 || sessions.ActualWidth() <= 0) return 201;
                const auto sessionPosition = sessions.TransformToVisual(page->DockHome()).TransformPoint({ 0, 0 });
                if (sessionPosition.X <= projects.ActualWidth()) return 202;
                const auto home = page->DockHome();
                const auto brand = page->FindName(L"DockHomeBrand").as<FrameworkElement>();
                const auto brandPosition = brand.TransformToVisual(home).TransformPoint({ 0, 0 });
                const auto projectsPosition = projects.TransformToVisual(home).TransformPoint({ 0, 0 });
                if (std::abs(brandPosition.X + brand.ActualWidth() / 2 - home.ActualWidth() / 2) > 1 ||
                    brandPosition.Y + brand.ActualHeight() >= projectsPosition.Y) return 208;
                const auto homeProject = projects.Items().GetAt(0).as<Controls::ListViewItem>().Content().as<Controls::Grid>();
                if (homeProject.Children().Size() != 2) return 209;
                const auto homePin = homeProject.Children().GetAt(1).try_as<Controls::Viewbox>();
                if (!homePin || homePin.ActualWidth() <= 0 ||
                    std::abs(homePin.TransformToVisual(homeProject).TransformPoint({ 0, 0 }).X +
                             homePin.ActualWidth() - homeProject.ActualWidth()) > 1) return 210;
                CaptureFixture(home, root / L"home-fixture.bmp");
                std::printf("HomeBrandAndPinnedProject=PASS\n");
                const auto hasOpaqueHomeBackground = [&] {
                    const auto brush = home.Background().try_as<Media::SolidColorBrush>();
                    return brush && brush.Color().A == 255 && brush.Opacity() == 1;
                };
                if (!hasOpaqueHomeBackground() ||
                    std::abs(home.ActualWidth() - page->TabContent().ActualWidth()) > 1 ||
                    std::abs(home.ActualHeight() - page->TabContent().ActualHeight()) > 1) return 205;
                const auto originalTheme = page->RequestedTheme();
                for (const auto theme : { ElementTheme::Light, ElementTheme::Dark })
                {
                    page->RequestedTheme(theme);
                    servicePump();
                    if (!hasOpaqueHomeBackground()) return 206;
                }
                page->RequestedTheme(originalTheme);
                std::printf("StartupHomeOpaqueBackground=PASS\n");
                const auto row = page->_dockAgentNodes.front().first.Content().as<Controls::Grid>();
                if (row.Children().Size() != 4) return 203;
                const auto pin = row.Children().GetAt(2).try_as<FrameworkElement>();
                if (!pin || pin.ActualWidth() <= 0 || pin.IsHitTestVisible()) return 203;
                const auto pinPosition = pin.TransformToVisual(row).TransformPoint({ 0, 0 });
                if (pinPosition.X < 5 || pinPosition.X + pin.ActualWidth() > 20) return 204;
                std::printf("StartupHomeProjectAndSessionColumns=PASS\n");
                std::fflush(stdout);
                const auto otherProject = projects.Items().GetAt(1).as<Controls::ListViewItem>();
                if (!otherProject.Focus(FocusState::Keyboard) ||
                    !OwnWindowKey(child, island.as<IDesktopWindowXamlSourceNative2>().get(), VK_RETURN)) return 216;
                servicePump();
                if (page->_dockWorkbenchSnapshot.selectedWorkspaceId != otherProjectId) return 217;
                std::printf("StartupHomeProjectActivation=PASS\n");
                std::fflush(stdout);
                const auto savedSnapshot = page->_dockWorkbenchSnapshot;
                get_self<impl::DockSidebar>(page->DockNavigation())->SetSessionPreviewLimit(10);
                page->_dockWorkbenchSnapshot.selectedWorkspaceId = project.id;
                auto& agent = page->_dockWorkbenchSnapshot.workspaces.at(0).agents.at(0);
                while (agent.sessions.size() < 11)
                {
                    auto session = agent.sessions.front();
                    session.key.appSessionId = L"preview-session-" + std::to_wstring(agent.sessions.size());
                    agent.sessions.push_back(std::move(session));
                }
                page->_dockProjectExpansion[project.id] = true;
                page->_RefreshDock();
                const auto agentNode = page->_dockAgentNodes.at(0).first;
                if (agentNode.Children().Size() != 11 || page->_dockSessionNodes.size() != 10) return 219;
                const auto more = agentNode.Children().GetAt(10).Content().as<Controls::Button>();
                more.UpdateLayout();
                const auto icon = more.Content().as<Controls::Viewbox>();
                const auto iconPosition = icon.TransformToVisual(more).TransformPoint({0, 0});
                if (more.ActualWidth() < 100 ||
                    std::abs(iconPosition.X + icon.ActualWidth() / 2 - more.ActualWidth() / 2) > 1) return 223;
                const auto peer = Automation::Peers::ButtonAutomationPeer{ more };
                peer.GetPattern(Automation::Peers::PatternInterface::Invoke).as<Automation::Provider::IInvokeProvider>().Invoke();
                servicePump();
                if (agentNode.Children().Size() != 12 || page->_dockSessionNodes.size() != 11) return 220;
                page->_dockWorkbenchSnapshot.selectedWorkspaceId = otherProjectId;
                page->_RefreshDock();
                page->_dockWorkbenchSnapshot.selectedWorkspaceId = project.id;
                page->_RefreshDock();
                if (page->_dockSessionNodes.size() != 11) return 221;
                const auto currentAgent = page->_dockAgentNodes.at(0).first;
                const auto less = currentAgent.Children().GetAt(11).Content().as<Controls::Button>();
                const auto rotation = less.Content().as<Controls::Viewbox>().RenderTransform().try_as<Media::RotateTransform>();
                if (!rotation || rotation.Angle() != 180 || Automation::AutomationProperties::GetName(less) != L"收起会话") return 224;
                const auto collapsePeer = Automation::Peers::ButtonAutomationPeer{ less };
                collapsePeer.GetPattern(Automation::Peers::PatternInterface::Invoke).as<Automation::Provider::IInvokeProvider>().Invoke();
                servicePump();
                if (currentAgent.Children().Size() != 11 || page->_dockSessionNodes.size() != 10) return 225;
                const auto sessionNode = currentAgent.Children().GetAt(0);
                page->_dockSidebarPresenter.Select(sessionNode);
                const auto tree = get_self<impl::DockSidebar>(page->DockNavigation())->AgentTree();
                tree.UpdateLayout();
                const auto sessionItem = tree.ContainerFromNode(sessionNode).as<FrameworkElement>();
                const auto itemRoot = Media::VisualTreeHelper::GetChild(sessionItem, 0).as<Controls::Grid>();
                const auto highlight = itemRoot.Children().GetAt(0).as<Controls::Grid>();
                const auto bar = highlight.Children().GetAt(0).as<Controls::Border>();
                const auto origin = highlight.TransformToVisual(sessionItem).TransformPoint({0, 0});
                const auto barOrigin = bar.TransformToVisual(sessionItem).TransformPoint({0, 0});
                if (Automation::AutomationProperties::GetAutomationId(highlight) != L"DockSessionRowHighlight" ||
                    !highlight.Background() || !bar.Background() ||
                    std::abs(highlight.ActualWidth() - sessionItem.ActualWidth()) > 1 ||
                    std::abs(origin.X) > 1 || std::abs(barOrigin.X) > 1) return 226;
                page->_dockSidebarPresenter.Select(nullptr);
                if (highlight.Visibility() != Visibility::Collapsed) return 227;
                std::printf("FullWidthSessionSelection=PASS\n");
                const auto header = page->_dockAgentNodes.at(0).first.Content().as<Controls::Grid>();
                header.UpdateLayout();
                for (const auto& childElement : header.Children())
                {
                    const auto element = childElement.as<FrameworkElement>();
                    const auto position = element.TransformToVisual(header).TransformPoint({0, 0});
                    if (winrt::Windows::UI::Xaml::Automation::AutomationProperties::GetAutomationId(element) == L"DockWorkspacePin") continue;
                    if (element.ActualHeight() <= 0 ||
                        std::abs(position.Y + element.ActualHeight() / 2 - header.ActualHeight() / 2) > 1) return 222;
                }
                page->_dockWorkbenchSnapshot = savedSnapshot;
                page->_RefreshDock();
                std::printf("AgentSessionExpansionAndAlignment=PASS\n");
                std::fflush(stdout);
                auto presenter=make_self<NativeViewDialog>();presenter->root=page->XamlRoot();page->_dialogPresenter=presenter.as<winrt::TerminalApp::IDialogPresenter>();
                auto navigation=get_self<impl::DockSidebar>(page->DockNavigation());
                const auto settingsVisible = [&] {
                    return page->_dockSettingsOpen && page->_dockSettingsOverlayCard && page->_dockSettingsOverlayCard.IsLoaded();
                };
                const auto closeSettings = [&] {
                    const auto overlay = Media::VisualTreeHelper::GetParent(page->_dockSettingsOverlayCard).as<FrameworkElement>();
                    const auto button = overlay.FindName(L"SettingsCloseButton").as<Controls::Button>();
                    const auto peer = Automation::Peers::ButtonAutomationPeer{ button };
                    peer.GetPattern(Automation::Peers::PatternInterface::Invoke).as<Automation::Provider::IInvokeProvider>().Invoke();
                };
                const auto show=[&](Controls::Button button,std::wstring_view /*title*/,const wchar_t* filename) {
                    presenter->shown=nullptr;
                    auto settingsAutomation=winrt::Windows::UI::Xaml::Automation::Peers::ButtonAutomationPeer{navigation->SettingsButton()};
                    settingsAutomation.GetPattern(winrt::Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke).as<winrt::Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();servicePump();
                    if(!settingsVisible())return false;
                    const auto invokeMenu=[](Controls::Button menu) {
                        auto peer=winrt::Windows::UI::Xaml::Automation::Peers::ButtonAutomationPeer{menu};
                        peer.GetPattern(winrt::Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke).as<winrt::Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();
                    };
                    invokeMenu(navigation->NativeMenuButton());servicePump();
                    if(!settingsVisible() || !BootstrapButton(navigation->SettingsContent(),L"打开终端菜单"))return false;
                    invokeMenu(navigation->WindowLayoutButton());servicePump();
                    if(!settingsVisible() || !BootstrapButton(navigation->SettingsContent(),L"打开窗口布局"))return false;
                    invokeMenu(navigation->AppearanceButton());servicePump();
                    if(navigation->SettingsContent().Content()!=navigation->AppearancePanel())return false;
                    CaptureFixture(navigation->SettingsPanel(),root/L"settings-fixture.bmp");
                    auto automation=winrt::Windows::UI::Xaml::Automation::Peers::ButtonAutomationPeer{button};
                    automation.GetPattern(winrt::Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke).as<winrt::Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();
                    const auto deadline=GetTickCount64()+15000;
                    while(!settingsVisible() && GetTickCount64()<deadline)servicePump();
                    if(!settingsVisible())return false;
                    const auto card = page->_dockSettingsOverlayCard.as<Controls::Border>();
                    if (card.Child().as<Controls::Grid>().Children().GetAt(0).as<Controls::TextBlock>().Text() != L"设置与工具") return false;
                    if(navigation->SettingsContent().Content()==navigation->AppearancePanel())return false;
                    if(Media::VisualTreeHelper::GetParent(navigation->MemoryButton())!=navigation->SettingsMenu() || Media::VisualTreeHelper::GetParent(navigation->HistoryButton())!=navigation->SettingsMenu())return false;
                    servicePump();
                    const auto scroll = navigation->SettingsScroll();
                    if (navigation->HistoryButton().HorizontalContentAlignment() != HorizontalAlignment::Left ||
                        scroll.ActualWidth() < navigation->SettingsPanel().ActualWidth() * 0.8 ||
                        scroll.ScrollableWidth() > 1) return false;
                    if (scroll.ScrollableHeight() <= 0 || !scroll.ChangeView(nullptr, scroll.ScrollableHeight(), nullptr, true)) return false;
                    servicePump();
                    if (scroll.VerticalOffset() < scroll.ScrollableHeight() - 1.0) return false;
                    scroll.ChangeView(nullptr, 0.0, nullptr, true);
                    servicePump();
                    if (button == navigation->MemoryButton())
                    {
                        const auto refresh = BootstrapButton(navigation->SettingsContent(), L"刷新预览");
                        const auto notepad = BootstrapButton(navigation->SettingsContent(), L"用记事本打开配置");
                        if (!refresh || !notepad) return false;
                        const auto config = root / L"memory-instructions.md";
                        const std::wstring_view changed = L"External edit for preview validation";
                        std::ofstream output{config, std::ios::binary | std::ios::trunc};
                        output << "External edit for preview validation";
                        output.close();
                        if (!output) return false;
                        servicePump();
                        if (!refresh.IsEnabled()) return false;
                        invokeMenu(refresh);
                        const auto matchesReadOnly = [&](const auto& inspect, const DependencyObject& element) -> bool {
                            if (const auto text = element.try_as<Controls::TextBox>(); text && text.IsReadOnly() && text.Text() == changed)
                                return true;
                            for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(element); ++i)
                                if (inspect(inspect, Media::VisualTreeHelper::GetChild(element, i))) return true;
                            return false;
                        };
                        const auto refreshed = [&] { return matchesReadOnly(matchesReadOnly, navigation->SettingsContent()); };
                        const auto refreshDeadline = GetTickCount64() + 15000;
                        while (!refreshed() && GetTickCount64() < refreshDeadline) servicePump();
                        if (!refreshed()) return false;
                        std::printf("GlobalMemoryInstructionsReadOnlyAndExternalRefresh=PASS\n");
                        if (service.InstructionsPath() != config || !notepad.IsEnabled()) return false;
                        invokeMenu(notepad);
                        const auto opened = [&](const auto& inspect, const DependencyObject& element) -> bool {
                            if (const auto text = element.try_as<Controls::TextBlock>();
                                text && text.Text() == L"已打开配置。保存后可刷新预览。") return true;
                            for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(element); ++i)
                                if (inspect(inspect, Media::VisualTreeHelper::GetChild(element, i))) return true;
                            return false;
                        };
                        const auto openDeadline = GetTickCount64() + 15000;
                        while (!opened(opened, navigation->SettingsContent()) && GetTickCount64() < openDeadline) servicePump();
                        if (!opened(opened, navigation->SettingsContent())) return false;
                        std::printf("GlobalMemoryInstructionsNotepadLaunch=PASS\n");
                        std::fflush(stdout);
                    }
                    CaptureFixture(navigation->SettingsPanel(),root/filename);
                    closeSettings();
                    servicePump();
                    return !settingsVisible() && page->_tabs.Size()==0 && !std::filesystem::exists(fixtureRuntime/L"prepare-count.log");
                };
                if(!show(navigation->HistoryButton(),L"聊天历史",L"history-fixture.bmp"))return 150;
                if(!show(navigation->MemoryButton(),L"长期记忆管理",L"memory-fixture.bmp"))return 151;
                const auto widePixels = static_cast<int>(std::lround(1720 * presenter->root.RasterizationScale()));
                check_bool(SetWindowPos(hwnd, nullptr, 0, 0, widePixels + 40, 700, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
                check_bool(SetWindowPos(child, nullptr, 0, 0, widePixels, 640, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
                servicePump();
                presenter->shown = nullptr;
                page->_DockShowSettings();
                servicePump();
                const auto parentWidth = presenter->root.Size().Width;
                const auto panelWidth = navigation->SettingsPanel().ActualWidth();
                if (!settingsVisible()) return 207;
                const auto frame = page->_dockSettingsOverlayCard;
                std::printf("SettingsDialogWidth Parent=%.0f Frame=%.0f Panel=%.0f\n", parentWidth, frame.ActualWidth(), panelWidth);
                std::fflush(stdout);
                if (parentWidth < 1600 ||
                    std::abs(frame.ActualWidth() - std::min<double>(1280, parentWidth * 0.72)) > 2) return 207;
                std::printf("WideSettingsDialog=PASS Parent=%.0f Panel=%.0f\n", parentWidth, panelWidth);
                const auto invokeSetting = [](const Controls::Button& button) {
                    const auto peer = Automation::Peers::ButtonAutomationPeer{ button };
                    peer.GetPattern(Automation::Peers::PatternInterface::Invoke).as<Automation::Provider::IInvokeProvider>().Invoke();
                };
                invokeSetting(navigation->SshSettingsButton());
                servicePump();
                if (navigation->SshSettingsPanel().Visibility() != Visibility::Visible) return 211;
                const auto sshName = navigation->SshName();
                const auto nativeInput = island.as<IDesktopWindowXamlSourceNative2>();
                if (!sshName.Focus(FocusState::Keyboard) ||
                    !OwnWindowKey(child, nativeInput.get(), 'S', true)) return 214;
                servicePump();
                if (sshName.Text() != L"S") return 215;
                sshName.Text(L"测试 SSH");
                const auto typeField = [&](const Controls::TextBox& field, std::wstring_view text) {
                    if (!field.Focus(FocusState::Keyboard)) return false;
                    field.SelectAll();
                    for (const auto ch : text)
                        if (!OwnWindowKey(child, nativeInput.get(), ch == L'.' ? VK_OEM_PERIOD : static_cast<WORD>(ch))) return false;
                    servicePump();
                    return field.Text() == text;
                };
                if (!typeField(navigation->SshHost(), L"127.0.0.1") || !typeField(navigation->SshPort(), L"2222")) return 218;
                std::printf("SshAddressAndPortInput=PASS\n");
                navigation->SshUser().Text(L"operator");
                invokeSetting(navigation->SshSaveButton());
                servicePump();
                if (navigation->SshProfiles().Items().Size() != 1 || navigation->SshStatus().Text() != L"连接已保存") return 212;
                std::printf("SshSettingsSave=PASS\n");
                std::fflush(stdout);
                closeSettings();
                std::printf("SshSettingsHideRequested\n");
                std::fflush(stdout);
                servicePump();
                std::puts("SshSettingsClosePumped"); std::fflush(stdout);
                presenter->shown = nullptr;
                page->_DockChooseSsh();
                servicePump();
                std::printf("SshPickerPumped Shown=%d\n", static_cast<bool>(presenter->shown)); std::fflush(stdout);
                if (!presenter->shown) return 213;
                const auto choices = presenter->shown.Content().try_as<Controls::ComboBox>();
                const auto menuItems = navigation->AddSessionMenu().Items();
                const auto hasSshCommand = std::ranges::any_of(menuItems, [&](const auto& item) {
                    return item == navigation->AddSshMenuItem();
                });
                const auto selectedProfile = choices ? choices.SelectedItem().try_as<Controls::ComboBoxItem>() : nullptr;
                const auto validSshMenu = hasSshCommand && choices && choices.Items().Size() == 1 &&
                                          selectedProfile && unbox_value<hstring>(selectedProfile.Tag()) == L"测试 SSH";
                presenter->shown.Hide();
                servicePump();
                NewTerminalArgs shellArgs;
                winrt::TerminalApp::Tab firstShell{ nullptr }, secondShell{ nullptr };
                check_hresult(page->_OpenNewTab(shellArgs, &firstShell));
                check_hresult(page->_OpenNewTab(shellArgs, &secondShell));
                servicePump();
                if (page->_GetFocusedTab() != secondShell) return 228;
                const auto shellTree = navigation->AgentTree();
                const auto firstNode = std::find_if(page->_dockNativeNodes.begin(), page->_dockNativeNodes.end(),
                                                    [&](const auto& entry) { return entry.second == firstShell; });
                if (firstNode == page->_dockNativeNodes.end()) return 229;
                const auto shellNode = firstNode->first;
                shellNode.Parent().IsExpanded(true);
                const auto shellHeader = shellNode.Content().as<FrameworkElement>();
                shellHeader.StartBringIntoView();
                servicePump();
                const auto shellItem = shellTree.ContainerFromNode(shellNode).as<Controls::Control>();
                const auto point = shellHeader.TransformToVisual(nullptr).TransformPoint({
                    static_cast<float>(shellHeader.ActualWidth() - 8), 12 });
                const auto hits = Media::VisualTreeHelper::FindElementsInHostCoordinates(point, shellTree);
                if (std::none_of(hits.begin(), hits.end(), [&](const auto& hit) { return hit == shellHeader; })) return 233;
                std::printf("SidebarTerminalBlankAreaHit=PASS\n");
                ShowWindow(hwnd, SW_SHOW);
                SetForegroundWindow(hwnd);
                servicePump();
                if (GetAncestor(GetForegroundWindow(), GA_ROOT) == hwnd)
                {
                    const auto scale = page->XamlRoot().RasterizationScale();
                    POINT screen{ static_cast<LONG>(point.X * scale), static_cast<LONG>(point.Y * scale) };
                    check_bool(ClientToScreen(child, &screen));
                    POINT previous{};
                    check_bool(GetCursorPos(&previous));
                    auto restoreCursor = wil::scope_exit([&] { SetCursorPos(previous.x, previous.y); });
                    if (GetAncestor(WindowFromPoint(screen), GA_ROOT) != hwnd) return 234;
                    check_bool(SetCursorPos(screen.x, screen.y));
                    INPUT input[2]{};
                    input[0].type = input[1].type = INPUT_MOUSE;
                    input[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
                    input[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
                    if (SendInput(2, input, sizeof(INPUT)) != 2) return 230;
                    std::printf("SidebarTerminalActivationInput=Mouse\n");
                    servicePump();
                }
                else
                {
                    if (!shellItem.Focus(FocusState::Keyboard) ||
                        !OwnWindowKey(child, island.as<IDesktopWindowXamlSourceNative2>().get(), VK_RETURN)) return 231;
                    std::printf("SidebarTerminalActivationInput=Keyboard\n");
                    servicePump();
                }
                std::printf("SidebarTerminalActivation=%s\n", page->_GetFocusedTab() == firstShell ? "PASS" : "FAIL");
                std::fflush(stdout);
                if (page->_GetFocusedTab() != firstShell || page->_dockSidebarPresenter.SelectedNode() != shellNode) return 232;
                island.Content(nullptr);island.Close();DestroyWindow(hwnd);
                if (!validSshMenu) return 213;
                std::printf("SshSettingsAndSavedMenu=PASS\n");
                std::printf("ActualSettingsHistoryMemoryDialogs=PASS PrivateServices=PASS NoBusinessTerminal=PASS\n");std::fflush(stdout);return 0;
            }
            if(bootstrap)
            {
                wchar_t fontFixtureExe[32768]{};
                if(GetEnvironmentVariableW(L"AGENT_DOCK_FONT_MAINTENANCE_EXE",fontFixtureExe,ARRAYSIZE(fontFixtureExe)))
                {
                    const auto fontHome=root/L"font-maintenance-home";std::filesystem::create_directories(fontHome);
                    SetEnvironmentVariableW(L"USERPROFILE",fontHome.c_str());SetEnvironmentVariableW(L"HOME",fontHome.c_str());
                    wchar_t systemDirectory[MAX_PATH]{};check_bool(GetSystemDirectoryW(systemDirectory,ARRAYSIZE(systemDirectory))>0);check_bool(SetEnvironmentVariableW(L"PATH",systemDirectory));
                    const auto pumpFont=[] {MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}Sleep(10);};
                    const auto waitFont=[&](auto predicate){const auto end=GetTickCount64()+15000;while(!predicate()&&GetTickCount64()<end)pumpFont();return predicate();};
                    const agent_dock::OperationContext fontSource{L"font-maintenance",{std::wstring{page->_dockActiveWorkspace},{},{}},77};
                    auto fontView=std::make_shared<agent_dock::DockBootstrapView>(page->_dockWorkbench,fontSource);
                    auto fontDialog=fontView->DialogControl();fontDialog.XamlRoot(page->XamlRoot());auto showing=fontDialog.ShowAsync();
                    const auto panel=fontDialog.Content().as<Controls::ScrollViewer>().Content().as<Controls::StackPanel>();
                    const auto terminals=panel.Children().GetAt(1).as<Controls::StackPanel>();
                    fontView->Begin(agent_dock::AgentKind::Codex,fontFixtureExe);
                    if(!waitFont([&]{return terminals.Children().Size()>0 && terminals.Children().GetAt(0).as<winrt::Microsoft::Terminal::Control::TermControl>().IsLoaded() && fontDialog.IsSecondaryButtonEnabled();}))
                    {
                        std::printf("FontMaintenanceTimeout Terminals=%u Status=%s\n",terminals.Children().Size(),winrt::to_string(panel.Children().GetAt(0).as<Controls::TextBlock>().Text()).c_str());return 165;
                    }
                    const auto control=terminals.Children().GetAt(0).as<winrt::Microsoft::Terminal::Control::TermControl>();
                    std::printf("MaintenanceRequestedFace=%s Loaded=%d\n",winrt::to_string(control.Settings().FontFace()).c_str(),control.IsLoaded());std::fflush(stdout);
                    if(!control.IsLoaded() || control.Settings().FontFace()!=L"Cascadia Mono")return 164;
                    if(page->_tabs.Size()!=0 || std::filesystem::exists(fontHome/L".agent-dock/cli/install-count.json"))return 166;
                    const auto connection=control.Connection();
                    CaptureFixture(fontDialog,root/L"font-maintenance-fixture.bmp");
                    fontView->Close();fontDialog.Hide();
                    if(!waitFont([&]{return showing.Status()!=winrt::Windows::Foundation::AsyncStatus::Started;}))return 167;
                    showing.GetResults();fontView.reset();
                    if(!waitFont([&]{return connection.State()==winrt::Microsoft::Terminal::TerminalConnection::ConnectionState::Closed || connection.State()==winrt::Microsoft::Terminal::TerminalConnection::ConnectionState::Failed;}))return 168;
                    std::printf("MaintenanceDefaultMicrosoftYaHei=PASS ActualDockBootstrapView=PASS CodexFixture=PASS NoInstall=PASS NoBusinessTerminal=PASS Cleanup=PASS\n");std::fflush(stdout);return 0;
                }
                const auto home=root/L"bootstrap-home";std::filesystem::create_directories(home);
                SetEnvironmentVariableW(L"USERPROFILE",home.c_str());SetEnvironmentVariableW(L"HOME",home.c_str());
                wchar_t systemDirectory[MAX_PATH]{};check_bool(GetSystemDirectoryW(systemDirectory,ARRAYSIZE(systemDirectory))>0);check_bool(SetEnvironmentVariableW(L"PATH",systemDirectory));
                const auto prefix=home/L".agent-dock/cli";
                const auto npm=fixtureRuntime/L"runtime/node/node_modules/npm/bin/npm-cli.js";
                std::filesystem::create_directories(npm.parent_path());
                const auto exe=std::filesystem::current_path()/L"NativeControlProbe.exe";
                Json::Value executable{winrt::to_string(exe.wstring())};Json::StreamWriterBuilder writer;writer["indentation"]="";
                {std::ofstream out{npm};out<<"const fs=require('fs'),p=require('path');const prefix=process.argv.at(-1);fs.mkdirSync(p.join(prefix,'node_modules/opencode-ai/bin'),{recursive:true});fs.copyFileSync("<<Json::writeString(writer,executable)<<",p.join(prefix,'node_modules/opencode-ai/bin/opencode.exe'));fs.writeFileSync(p.join(prefix,'opencode.cmd'),'opencode-ai/bin/opencode');fs.writeFileSync(p.join(prefix,'install-count.json'),JSON.stringify(process.argv.slice(2)));console.log('ISOLATED INSTALLER OUTPUT');";}
                const auto dialog=make_self<BootstrapDialog>();dialog->path=L"";dialog->root=page->XamlRoot();page->_dialogPresenter=dialog.as<winrt::TerminalApp::IDialogPresenter>();
                page->_DockAddAgent();
                const auto wait=[&](auto predicate) {const auto end=GetTickCount64()+15000;while(!predicate()&&GetTickCount64()<end){MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}Sleep(10);}return predicate();};
                if(!wait([&]{return dialog->maintenance && dialog->maintenance.IsPrimaryButtonEnabled();})) { std::ofstream debug{root/L"bootstrap-diagnostic.txt"};debug<<"Calls="<<dialog->calls<<" Active="<<winrt::to_string(page->_dockActiveWorkspace)<<" Sidebar="<<winrt::to_string(get_self<impl::DockSidebar>(page->DockNavigation())->StatusText().Text());if(dialog->maintenance)debug<<" Status="<<winrt::to_string(dialog->maintenance.Content().as<Controls::ScrollViewer>().Content().as<Controls::StackPanel>().Children().GetAt(0).as<Controls::TextBlock>().Text());debug.close(); std::printf("BootstrapCalls=%d Active=%s Sidebar=%s\n",dialog->calls,winrt::to_string(page->_dockActiveWorkspace).c_str(),winrt::to_string(get_self<impl::DockSidebar>(page->DockNavigation())->StatusText().Text()).c_str());if(dialog->maintenance)std::printf("Status=%s\n",winrt::to_string(dialog->maintenance.Content().as<Controls::ScrollViewer>().Content().as<Controls::StackPanel>().Children().GetAt(0).as<Controls::TextBlock>().Text()).c_str());return 101; }
                auto content=dialog->maintenance.Content().as<Controls::ScrollViewer>().Content().as<Controls::StackPanel>();
                auto terminals=content.Children().GetAt(1).as<Controls::StackPanel>();
                if(terminals.Children().Size()<2 || page->_tabs.Size()!=0 || std::filesystem::exists(prefix/L"install-count.json"))return 102;
                for(const auto& terminalChild:terminals.Children())
                {
                    const auto maintenanceControl=terminalChild.as<winrt::Microsoft::Terminal::Control::TermControl>();
                    if(!maintenanceControl.IsLoaded())return 103;
                    if(maintenanceControl.Settings().FontFace()!=L"Cascadia Mono")return 164;
                }
                std::printf("MaintenanceDefaultMicrosoftYaHei=PASS\n");
                std::printf("ActualPageBootstrapNoInstall=PASS RealTermControlLoaded=PASS NoBusinessSession=PASS\n");std::fflush(stdout);
                CaptureFixture(dialog->maintenance,root/L"maintenance-fixture.bmp");
                std::atomic_bool peerReady{},peerCancel{},peerDone{};std::atomic<int> peerResult{137};
                std::thread peerThread([&,sharedWorkbench=page->_dockWorkbench,peerPath=dialog->path] {
                    auto finished=wil::scope_exit([&]{peerDone.store(true);});
                    try {
                        winrt::init_apartment(winrt::apartment_type::single_threaded);
                        auto peerXaml=Hosting::WindowsXamlManager::InitializeForCurrentThread();
                        auto closePeerXaml=wil::scope_exit([&]{try{peerXaml.Close();std::printf("PeerPageXamlManagerClosed=PASS\n");std::fflush(stdout);}catch(...){peerResult.store(143);}});
                        auto peerProps=make_self<impl::WindowProperties>();peerProps->WindowId(78);
                        auto peerManager=make_self<impl::ContentManager>();
                        auto peerPage=make_self<impl::TerminalPage>(*peerProps,*peerManager);peerPage->_dockWorkbench=sharedWorkbench;
                        CascadiaSettings peerSettings{LR"({"defaultProfile":"{6239a42c-1111-49a3-80bd-e8fdd045185c}","showTabsInTitlebar":false,"profiles":[{"name":"fixture","guid":"{6239a42c-1111-49a3-80bd-e8fdd045185c}","commandline":"cmd.exe /d /q /k","closeOnExit":"never","unfocusedAppearance":{"background":"#101010","foreground":"#eeeeee"}}]})",L""};
                        peerPage->SetSettings(peerSettings,false);peerPage->Create();
                        auto peerHwnd=CreateWindowW(L"DockPageProbe",L"Owned maintenance peer",WS_OVERLAPPEDWINDOW,0,0,1000,700,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
                        Hosting::DesktopWindowXamlSource peerIsland;auto peerNative=peerIsland.as<IDesktopWindowXamlSourceNative>();check_hresult(peerNative->AttachToWindow(peerHwnd));HWND peerChild{};check_hresult(peerNative->get_WindowHandle(&peerChild));SetWindowPos(peerChild,nullptr,0,0,960,640,SWP_SHOWWINDOW);peerIsland.Content(*peerPage);ShowWindow(peerHwnd,SW_SHOWNOACTIVATE);peerPage->_hostingHwnd=peerHwnd;
                        const auto peerPump=[] {MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(10);};
                        const auto loadedDeadline=GetTickCount64()+15000;
                        while((!peerPage->IsLoaded() || peerPage->_dockActiveWorkspace.empty()) && GetTickCount64()<loadedDeadline)peerPump();
                        auto peerDialog=make_self<BootstrapDialog>();peerDialog->path=peerPath;peerDialog->root=peerPage->XamlRoot();peerPage->_dialogPresenter=peerDialog.as<winrt::TerminalApp::IDialogPresenter>();peerPage->_DockAddAgent();
                        const auto readyDeadline=GetTickCount64()+15000;
                        while((!peerDialog->maintenance || !peerDialog->maintenance.IsPrimaryButtonEnabled()) && GetTickCount64()<readyDeadline)peerPump();
                        if(peerDialog->maintenance && peerDialog->maintenance.IsPrimaryButtonEnabled()){
                            peerReady.store(true);
                            const auto cancelDeadline=GetTickCount64()+15000;while(!peerCancel.load() && GetTickCount64()<cancelDeadline)peerPump();
                            if(peerCancel.load() && peerPage->_tabs.Size()==0)peerResult.store(0);
                        }
                        if(peerDialog->maintenance)peerDialog->maintenance.Hide();for(int i=0;i<30;++i)peerPump();
                        peerIsland.Content(nullptr);peerIsland.Close();DestroyWindow(peerHwnd);peerDialog=nullptr;peerPage=nullptr;
                    }catch(const winrt::hresult_error& error){std::printf("PeerPageHRESULT=%08x\n",static_cast<unsigned>(error.code().value));std::fflush(stdout);peerResult.store(144);}
                });
                const bool peerWasReady=wait([&]{return peerReady.load() || peerDone.load();}) && peerReady.load();peerCancel.store(true);
                if(!wait([&]{return peerDone.load();})){std::printf("PeerPageShutdownTimeout\n");std::fflush(stdout);ExitProcess(142);}
                peerThread.join();servicePump();
                if(!peerWasReady || peerResult.load()!=0)return 137;
                if(!dialog->maintenance.IsPrimaryButtonEnabled() || page->_tabs.Size()!=0 || std::filesystem::exists(prefix/L"install-count.json"))return 138;
                std::printf("ActualTwoPageMaintenanceCancelIndependent=PASS\n");std::fflush(stdout);
                auto confirm=BootstrapButton(dialog->maintenance,L"确认安装");if(!confirm)return 104;
                auto peer=winrt::Windows::UI::Xaml::Automation::Peers::ButtonAutomationPeer{confirm};peer.GetPattern(winrt::Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke).as<winrt::Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();
                if(!wait([&]{return dialog->maintenance.PrimaryButtonText()==L"添加 Agent" && dialog->maintenance.IsPrimaryButtonEnabled();})) {std::printf("BootstrapStatus=%ls\n",content.Children().GetAt(0).as<Controls::TextBlock>().Text().c_str());return 105;}
                if(!std::filesystem::exists(prefix/L"install-count.json") || page->_tabs.Size()!=0)return 106;
                std::printf("ActualPageConfirmedInstallerAndReprobe=PASS StillNoBusinessSession=PASS\n");std::fflush(stdout);
                auto add=BootstrapButton(dialog->maintenance,L"添加 Agent");if(!add)return 107;
                auto addPeer=winrt::Windows::UI::Xaml::Automation::Peers::ButtonAutomationPeer{add};addPeer.GetPattern(winrt::Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke).as<winrt::Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();
                if(!wait([&]{return dialog->maintenanceClosed && page->_tabs.Size()==1;}))return 108;
                servicePump();
                std::ifstream count{fixtureRuntime/L"prepare-count.log"};std::string line;size_t preparations{};while(std::getline(count,line))++preparations;
                if(preparations!=1)return 109;
                if(page->_tabs.Size()!=1)return 110;
                std::printf("ActualPageCompleteAddOnceCreate=PASS CloseDoesNotAdd=PASS\n");std::fflush(stdout);
                std::printf("CachedBootstrapStage=AddProject\n");std::fflush(stdout);
                const auto cachedProject=root/L"cached-project";std::filesystem::create_directories(cachedProject);
                page->_dockWorkbench->Submit({agent_dock::SessionAction::AddWorkspace,{L"cached-bootstrap-project",{},77},{},agent_dock::WorkspaceRegistration{cachedProject.wstring(),L"复用项目"}});servicePump();
                std::wstring cachedId;for(const auto& workspace:page->_dockWorkbenchSnapshot.workspaces)if(workspace.name==L"复用项目")cachedId=workspace.id;
                if(cachedId.empty())return 146;
                std::printf("CachedBootstrapStage=SelectProject\n");std::fflush(stdout);page->_dockWorkbench->SelectWorkspaceView(77,cachedId);servicePump();std::printf("CachedBootstrapStage=AddAgent\n");std::fflush(stdout);
                const auto cachedDialog=make_self<BootstrapDialog>();cachedDialog->path=L"";cachedDialog->root=page->XamlRoot();page->_dialogPresenter=cachedDialog.as<winrt::TerminalApp::IDialogPresenter>();page->_DockAddAgent();
                if(!wait([&]{return page->_tabs.Size()==2 || cachedDialog->maintenance!=nullptr;}) || cachedDialog->maintenance || cachedDialog->calls!=1 || page->_tabs.Size()!=2){std::printf("CachedBootstrapNoPopup=FAIL Calls=%d Maintenance=%d Tabs=%u\n",cachedDialog->calls,static_cast<bool>(cachedDialog->maintenance),page->_tabs.Size());std::fflush(stdout);if(cachedDialog->maintenance)cachedDialog->maintenance.Hide();servicePump();return 147;}
                const auto cachedConnection=page->_GetTabImpl(page->_tabs.GetAt(1))->GetRootPane()->GetTerminalControl().Connection().as<winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection>();
                wil::unique_handle cachedRoot;check_bool(DuplicateHandle(GetCurrentProcess(),reinterpret_cast<HANDLE>(cachedConnection.RootProcessHandle()),GetCurrentProcess(),cachedRoot.addressof(),0,FALSE,DUPLICATE_SAME_ACCESS));
                agent_dock::SessionKey cachedSession;for(const auto& workspace:page->_dockWorkbenchSnapshot.workspaces)if(workspace.id==cachedId)cachedSession=workspace.agents.at(0).sessions.at(0).key;
                page->_dockWorkbench->Submit({agent_dock::SessionAction::Close,{L"close-cached-session",cachedSession,77}});servicePump();if(WaitForSingleObject(cachedRoot.get(),5000)!=WAIT_OBJECT_0)return 148;
                if(page->_tabs.Size()==2){page->_RemoveTab(page->_tabs.GetAt(1));servicePump();}
                bool cachedRemoved{};page->_dockWorkbench->Submit({agent_dock::SessionAction::RemoveWorkspace,{L"remove-cached-project",{cachedId,{},{}},77}},[&](auto result){cachedRemoved=result.ok;});servicePump();if(!cachedRemoved)return 149;
                page->_dockWorkbench->SelectWorkspaceView(77,project.id);servicePump();
                std::printf("ActualCachedBootstrapCrossProjectNoMaintenance=PASS OneCreate=PASS\n");std::fflush(stdout);
                // 后续场景显式测试首次维护分支，移除本夹具记录，不影响真实用户记录。
                std::filesystem::remove(root/L"new-workbench/bootstrap-records/2.json");
                const auto business=page->_GetTabImpl(page->_tabs.GetAt(0))->GetRootPane()->GetTerminalControl();
                auto businessConnection=business.Connection().as<winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection>();
                wil::unique_handle businessRoot;check_bool(DuplicateHandle(GetCurrentProcess(),reinterpret_cast<HANDLE>(businessConnection.RootProcessHandle()),GetCurrentProcess(),businessRoot.addressof(),0,FALSE,DUPLICATE_SAME_ACCESS));
                NewTerminalArgs ordinaryArgs;ordinaryArgs.Profile(L"{6239a42c-1111-49a3-80bd-e8fdd045185c}");winrt::TerminalApp::Tab ordinaryTab{nullptr};check_hresult(page->_OpenNewTab(ordinaryArgs,&ordinaryTab));servicePump();
                const auto ordinary=page->_GetTabImpl(ordinaryTab)->GetRootPane()->GetTerminalControl();
                auto ordinaryConnection=ordinary.Connection().as<winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection>();
                wil::unique_handle ordinaryRoot;check_bool(DuplicateHandle(GetCurrentProcess(),reinterpret_cast<HANDLE>(ordinaryConnection.RootProcessHandle()),GetCurrentProcess(),ordinaryRoot.addressof(),0,FALSE,DUPLICATE_SAME_ACCESS));
                const auto secondProject=root/L"cancel-project";std::filesystem::create_directories(secondProject);
                page->_dockWorkbench->Submit({agent_dock::SessionAction::AddWorkspace,{L"bootstrap-project",{},77},{},agent_dock::WorkspaceRegistration{secondProject.wstring(),L"取消项目"}});servicePump();
                std::wstring secondId;for(const auto& workspace:page->_dockWorkbenchSnapshot.workspaces)if(workspace.name==L"取消项目")secondId=workspace.id;
                if(secondId.empty())return 111;
                page->_dockWorkbench->SelectWorkspaceView(77,secondId);servicePump();
                std::filesystem::remove(prefix/L"opencode.cmd");
                {std::ofstream out{npm};out<<R"JS(const fs=require('fs'),p=require('path'),spawn=require('child_process').spawn;const prefix=process.argv.at(-1);fs.writeFileSync(p.join(prefix,'installer-pid.txt'),String(process.pid));const code=`const fs=require('fs'),spawn=require('child_process').spawn;const grandchild=spawn(process.execPath,['-e','setInterval(()=>{},1000)'],{detached:true,stdio:'ignore'});fs.writeFileSync(process.argv[1],JSON.stringify([process.pid,grandchild.pid]));setInterval(()=>{},1000);`;spawn(process.execPath,['-e',code,p.join(prefix,'descendants.json')],{detached:true,stdio:'ignore'});console.log('CANCELLABLE INSTALLER OUTPUT');setInterval(()=>{},1000);)JS";}
                const auto cancelDialog=make_self<BootstrapDialog>();cancelDialog->path=(prefix/L"opencode.cmd").wstring();cancelDialog->root=page->XamlRoot();page->_dialogPresenter=cancelDialog.as<winrt::TerminalApp::IDialogPresenter>();page->_DockAddAgent();
                if(!wait([&]{return cancelDialog->maintenance && cancelDialog->maintenance.IsPrimaryButtonEnabled();}))return 112;
                auto install=BootstrapButton(cancelDialog->maintenance,L"确认安装");if(!install)return 113;
                auto installPeer=winrt::Windows::UI::Xaml::Automation::Peers::ButtonAutomationPeer{install};installPeer.GetPattern(winrt::Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke).as<winrt::Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();
                if(!wait([&]{return std::filesystem::exists(prefix/L"descendants.json");}))return 114;
                Json::Value descendants;{std::ifstream input{prefix/L"descendants.json"};input>>descendants;}
                DWORD installerPid{};{std::ifstream input{prefix/L"installer-pid.txt"};input>>installerPid;}
                std::vector<wil::unique_handle> owned;
                for(const DWORD pid:std::array<DWORD,3>{installerPid,descendants[0].asUInt(),descendants[1].asUInt()}) {wil::unique_handle process{OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid)};if(!process || WaitForSingleObject(process.get(),0)!=WAIT_TIMEOUT)return 115;owned.push_back(std::move(process));}
                auto cancelTerminals=cancelDialog->maintenance.Content().as<Controls::ScrollViewer>().Content().as<Controls::StackPanel>().Children().GetAt(1).as<Controls::StackPanel>();
                const auto maintenanceConnection=cancelTerminals.Children().GetAt(cancelTerminals.Children().Size()-1).as<winrt::Microsoft::Terminal::Control::TermControl>().Connection().as<winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection>();
                wil::unique_handle maintenanceRoot;check_bool(DuplicateHandle(GetCurrentProcess(),reinterpret_cast<HANDLE>(maintenanceConnection.RootProcessHandle()),GetCurrentProcess(),maintenanceRoot.addressof(),0,FALSE,DUPLICATE_SAME_ACCESS));
                cancelDialog->maintenance.Hide();
                if(!wait([&]{return WaitForSingleObject(maintenanceRoot.get(),0)==WAIT_OBJECT_0 && std::all_of(owned.begin(),owned.end(),[](const auto& process){return WaitForSingleObject(process.get(),0)==WAIT_OBJECT_0;});}))return 116;
                if(WaitForSingleObject(businessRoot.get(),0)!=WAIT_TIMEOUT || WaitForSingleObject(ordinaryRoot.get(),0)!=WAIT_TIMEOUT)return 117;
                std::printf("MaintenanceRootInstallerDetachedChildGrandchildStopped=PASS AgentAndOrdinaryRootsSurvive=PASS\n");std::fflush(stdout);
                {std::ofstream shim{prefix/L"opencode.cmd"};shim<<"opencode-ai/bin/opencode";}
                const auto staleDialog=make_self<BootstrapDialog>();staleDialog->path=(prefix/L"opencode.cmd").wstring();staleDialog->root=page->XamlRoot();page->_dialogPresenter=staleDialog.as<winrt::TerminalApp::IDialogPresenter>();page->_DockAddAgent();
                if(!wait([&]{return staleDialog->maintenance && staleDialog->maintenance.PrimaryButtonText()==L"添加 Agent" && staleDialog->maintenance.IsPrimaryButtonEnabled();}))return 118;
                page->_dockWorkbench->SelectWorkspaceView(77,project.id);servicePump();
                const auto invoke=[](const Controls::ContentDialog& popup,const std::wstring& label) {auto button=BootstrapButton(popup,label);if(!button)throw winrt::hresult_error(E_FAIL);auto peer=winrt::Windows::UI::Xaml::Automation::Peers::ButtonAutomationPeer{button};peer.GetPattern(winrt::Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke).as<winrt::Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();};
                invoke(staleDialog->maintenance,L"添加 Agent");servicePump();
                bool capturedSourceAdded{};
                for(const auto& workspace:page->_dockWorkbenchSnapshot.workspaces)if(workspace.id==secondId)capturedSourceAdded=workspace.agents.size()==1;
                if(!capturedSourceAdded)return 119;
                if(page->_tabs.Size()!=3)return 120;
                const auto switchedConnection=page->_GetTabImpl(page->_tabs.GetAt(2))->GetRootPane()->GetTerminalControl().Connection().as<winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection>();
                wil::unique_handle switchedRoot;check_bool(DuplicateHandle(GetCurrentProcess(),reinterpret_cast<HANDLE>(switchedConnection.RootProcessHandle()),GetCurrentProcess(),switchedRoot.addressof(),0,FALSE,DUPLICATE_SAME_ACCESS));
                std::printf("ActualPageSwitchPreservesCapturedSource=PASS\n");std::fflush(stdout);
                staleDialog->maintenance.Hide();servicePump();
                const auto pendingProject=root/L"pending-project";std::filesystem::create_directories(pendingProject);
                page->_dockWorkbench->Submit({agent_dock::SessionAction::AddWorkspace,{L"pending-bootstrap-project",{},77},{},agent_dock::WorkspaceRegistration{pendingProject.wstring(),L"待确认项目"}});servicePump();
                secondId.clear();
                for(const auto& workspace:page->_dockWorkbenchSnapshot.workspaces)if(workspace.name==L"待确认项目")secondId=workspace.id;
                if(secondId.empty())return 134;
                page->_dockWorkbench->SelectWorkspaceView(77,secondId);servicePump();
                std::filesystem::remove(root/L"new-workbench/bootstrap-records/2.json");
                const auto deletedDialog=make_self<BootstrapDialog>();deletedDialog->path=(prefix/L"opencode.cmd").wstring();deletedDialog->root=page->XamlRoot();page->_dialogPresenter=deletedDialog.as<winrt::TerminalApp::IDialogPresenter>();page->_DockAddAgent();
                if(!wait([&]{return deletedDialog->maintenance && deletedDialog->maintenance.PrimaryButtonText()==L"添加 Agent" && deletedDialog->maintenance.IsPrimaryButtonEnabled();}))return 132;
                bool removalSucceeded{};
                page->_dockWorkbench->Submit({agent_dock::SessionAction::RemoveWorkspace,{L"delete-pending-source",{secondId,{},{}},77}},[&](auto result){removalSucceeded=result.ok;});servicePump();
                if(!removalSucceeded)return 136;
                for(const auto& workspace:page->_dockWorkbenchSnapshot.workspaces)if(workspace.id==secondId)return 135;
                invoke(deletedDialog->maintenance,L"添加 Agent");servicePump();
                if(page->_tabs.Size()!=3)return 133;
                deletedDialog->maintenance.Hide();servicePump();
                std::printf("ActualPageDeletedPendingSourceRejectsAdd=PASS\n");std::fflush(stdout);
                page->_dockWorkbench->Submit({agent_dock::SessionAction::AddWorkspace,{L"readd-failed-project",{},77},{},agent_dock::WorkspaceRegistration{pendingProject.wstring(),L"复检项目"}});servicePump();
                for(const auto& workspace:page->_dockWorkbenchSnapshot.workspaces)if(workspace.name==L"复检项目")secondId=workspace.id;
                page->_dockWorkbench->SelectWorkspaceView(77,secondId);servicePump();std::filesystem::remove(prefix/L"opencode.cmd");
                {std::ofstream installer{npm};installer<<"console.log('INSTALLER EXIT ZERO WITHOUT CLIENT');";}
                const auto failedDialog=make_self<BootstrapDialog>();failedDialog->path=(prefix/L"opencode.cmd").wstring();failedDialog->root=page->XamlRoot();page->_dialogPresenter=failedDialog.as<winrt::TerminalApp::IDialogPresenter>();page->_DockAddAgent();
                if(!wait([&]{return failedDialog->maintenance && failedDialog->maintenance.IsPrimaryButtonEnabled();}))return 122;
                invoke(failedDialog->maintenance,L"确认安装");
                auto failedTerminals=failedDialog->maintenance.Content().as<Controls::ScrollViewer>().Content().as<Controls::StackPanel>().Children().GetAt(1).as<Controls::StackPanel>();
                if(!wait([&]{return failedTerminals.Children().Size()>=5 && failedDialog->maintenance.IsPrimaryButtonEnabled();}))return 123;
                if(failedDialog->maintenance.PrimaryButtonText()==L"添加 Agent" || page->_tabs.Size()!=3)return 124;
                for(const auto& workspace:page->_dockWorkbenchSnapshot.workspaces)if(workspace.id==secondId && !workspace.agents.empty())return 125;
                failedDialog->maintenance.Hide();servicePump();
                std::printf("ActualPageInstallerZeroProbeFailureRejectAdd=PASS\n");std::fflush(stdout);
                std::filesystem::remove(root/L"new-workbench/bootstrap-records/2.json");
                const auto earlyDialog=make_self<BootstrapDialog>();earlyDialog->closeBeforeLoaded=true;earlyDialog->path=(prefix/L"opencode.cmd").wstring();earlyDialog->root=page->XamlRoot();page->_dialogPresenter=earlyDialog.as<winrt::TerminalApp::IDialogPresenter>();page->_DockAddAgent();
                if(!wait([&]{return earlyDialog->terminalsAtClose>=0;}))return 126;
                if(earlyDialog->terminalsAtClose!=0)return 127;
                servicePump();if(page->_tabs.Size()!=3)return 128;
                std::printf("ActualPageCloseBeforeTerminalLoaded=PASS\n");std::fflush(stdout);
                while(page->_tabs.Size())page->_RemoveTab(page->_tabs.GetAt(0));servicePump();
                if(WaitForSingleObject(businessRoot.get(),5000)!=WAIT_OBJECT_0 || WaitForSingleObject(ordinaryRoot.get(),5000)!=WAIT_OBJECT_0 || WaitForSingleObject(switchedRoot.get(),5000)!=WAIT_OBJECT_0)return 141;
                island.Content(nullptr);island.Close();DestroyWindow(hwnd);
                std::printf("BootstrapOwnedBusinessAndOrdinaryRootsStopped=PASS MainIslandClosed=PASS\n");std::fflush(stdout);
                return 0;
            }
            NewTerminalArgs placeholderArgs;
            placeholderArgs.Profile(L"{6239a42c-1111-49a3-80bd-e8fdd045185c}");
            GUID bufferGuid{};check_hresult(CoCreateGuid(&bufferGuid));const guid bufferId{bufferGuid};placeholderArgs.SessionId(bufferId);
            placeholderArgs.DockRestoreDescriptor(agent_dock::DockLayoutRestore{project.id,client.id,source.id,project.path}.Encode());
            winrt::TerminalApp::Tab placeholder{nullptr};
            check_hresult(page->_OpenNewTab(placeholderArgs,&placeholder));servicePump();
            const auto placeholderControl=page->_GetTabImpl(placeholder)->GetRootPane()->GetTerminalControl();
            const auto placeholderId=placeholderControl.ContentId();
            if(std::filesystem::exists(fixtureRuntime/L"prepare-count.log"))return 73;
            // 模拟上次进程遗留的第一代资源目录，恢复会话仍应使用全新的目录。
            const auto staleResource=root/L"new-workbench/sessions"/source.id/L"1";
            std::filesystem::create_directories(staleResource);
            const auto staleMarker=staleResource/L"previous-process.txt";
            {std::ofstream marker{staleMarker};marker<<"previous process";}
            for(const auto& [item,id]:page->_dockSessionNodes)if(id==source.id){page->_DockSessionInvoked(item);break;}
            servicePump();
            if(page->_tabs.Size()!=1)return 66;
            if(page->_GetTabImpl(page->_tabs.GetAt(0))->GetRootPane()->GetTerminalControl().ContentId()!=placeholderId)return 74;
            if(!std::filesystem::exists(staleMarker))return 197;
            std::printf("PageLayoutBufferReused=PASS NoAutoCli=PASS\n");std::fflush(stdout);
            const auto originalControl=page->_GetTabImpl(page->_tabs.GetAt(0))->GetRootPane()->GetTerminalControl();
            // 同一真实Page混合已打开源会话与尚无Tab的目标，状态投影不能改变标题起点。
            const auto savedSnapshot=page->_dockWorkbenchSnapshot;
            const agent_dock::InstancePhase iconPhases[]={agent_dock::InstancePhase::Absent,agent_dock::InstancePhase::Opening,agent_dock::InstancePhase::Running,agent_dock::InstancePhase::Running,agent_dock::InstancePhase::Closing,agent_dock::InstancePhase::Failed};
            double baselineX=-1;
            for(int state=0;state<6;++state)
            {
                for(auto& workspace:page->_dockWorkbenchSnapshot.workspaces)
                    for(auto& agent:workspace.agents)
                        for(auto& session:agent.sessions)if(session.key.appSessionId==source.id){session.status.phase=iconPhases[state];session.status.work=state==3?agent_dock::WorkPhase::Busy:agent_dock::WorkPhase::Unknown;}
                page->_RefreshDock();page->UpdateLayout();
                for(int wait=0;wait<10;++wait){MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(10);}
                for(const auto& [statusNode,id]:page->_dockSessionNodes)
                {
                    if(id!=source.id && id!=destination.id)continue;
                    const auto header=statusNode.Content().as<winrt::TerminalApp::TabHeaderControl>();
                    const auto layout=header.Content().as<Controls::Grid>();
                    const auto title=layout.Children().GetAt(1).as<Controls::TextBlock>();
                    const auto slot=layout.Children().GetAt(0).as<Controls::StackPanel>().Children().GetAt(0).as<Controls::Grid>();
                    const auto x=title.TransformToVisual(*page).TransformPoint({0,0}).X;
                    if(baselineX<0)baselineX=x;
                    if(x!=baselineX || slot.ActualWidth()!=24 || header.Title()!=(id==source.id?source.name:destination.name))return 81;
                }
            }
            page->WindowVisibilityChanged(false);if(page->_dockSidebarPresenter.IconHost->visible)return 82;
            page->WindowVisibilityChanged(true);
            page->_dockWorkbenchSnapshot=savedSnapshot;page->_RefreshDock();
            std::printf("PageSixStatusLiveAndInactiveLayout=PASS NameX=%g PageVisibilityGate=PASS\n",baselineX);std::fflush(stdout);
            page->_DockUpdateSearch(L"目标会话");
            if(page->_dockSearchResults.size()!=1)return 67;
            page->_DockNavigateSearch(page->_dockSearchResults.front().item);servicePump();
            if(page->_tabs.Size()!=2)return 68;
            const auto selectedKey=page->_dockWorkbenchSnapshot.selectedSession;
            if(!selectedKey || selectedKey->workspaceId!=project.id || selectedKey->agentId!=client.id || selectedKey->appSessionId!=destination.id)return 69;
            if(originalControl.Connection().State()!=winrt::Microsoft::Terminal::TerminalConnection::ConnectionState::Connected)return 70;
            auto resumeDialog=make_self<SelectResumeDialog>();resumeDialog->selected=source.id;
            page->_dialogPresenter=make_weak(resumeDialog.as<winrt::TerminalApp::IDialogPresenter>());
            page->_DockShowWorkbenchResumePicker(project.id,client.id);servicePump();
            if(page->_tabs.Size()!=2 || !page->_dockWorkbenchSnapshot.selectedSession || page->_dockWorkbenchSnapshot.selectedSession->appSessionId!=source.id)return 71;
            for(int repeat=0;repeat<3;++repeat)page->_RefreshDock();
            servicePump();
            std::ifstream preparations{fixtureRuntime/L"prepare-count.log"};std::string preparedLine;int prepares=0;
            while(std::getline(preparations,preparedLine))++prepares;
            if(prepares!=2)return 72;
            std::printf("PageServicesTreeSearchResume=PASS ActiveZeroCreate=PASS SourceBackground=PASS PrepareCount=%d\n",prepares);std::fflush(stdout);
            // 直接驱动真实 Page 模式、原生选择和快捷键入口，三项独立记录红绿结果。
            const auto sidebar=get_self<impl::DockSidebar>(page->DockNavigation());
            int sidebarOpens=0, sidebarFocuses=0;
            const auto originalOpen=page->_dockHostEndpoint->open;
            const auto originalFocus=page->_dockHostEndpoint->focus;
            page->_dockHostEndpoint->open=[&](auto request, auto plan, auto context, auto done) {++sidebarOpens;originalOpen(request,plan,context,done);};
            page->_dockHostEndpoint->focus=[&](auto terminal, auto done) {++sidebarFocuses;originalFocus(terminal,done);};
            const auto businessSelection=page->_dockWorkbenchSnapshot.selectedSession;
            const auto stableAgent=page->_dockAgentNodes.front().first;
            bool pureSidebar=sidebar->AgentTree().SelectionMode()==winrt::Microsoft::UI::Xaml::Controls::TreeViewSelectionMode::None;
            // 单一滚动区域在窄窗口下仍应保留底部操作区。
            const auto readProbeFile=[](const std::filesystem::path& path) { std::ifstream input{path};return std::string(std::istreambuf_iterator<char>(input),{}); };
            const auto requestBefore=readProbeFile(fixtureRuntime/L"request-count.log");
            const auto modelBefore=readProbeFile(root/L"new-workbench/workbench.json");
            const auto modelTime=std::filesystem::last_write_time(root/L"new-workbench/workbench.json");
            const auto expandedBefore=stableAgent.IsExpanded();
            std::function<Controls::ScrollViewer(DependencyObject)> findScroll;
            findScroll=[&](DependencyObject node)->Controls::ScrollViewer {
                if(auto scroll=node.try_as<Controls::ScrollViewer>())return scroll;
                for(int i=0;i<Media::VisualTreeHelper::GetChildrenCount(node);++i)if(auto found=findScroll(Media::VisualTreeHelper::GetChild(node,i)))return found;
                return nullptr;
            };
            const auto agentScroll=findScroll(sidebar->AgentTree());
            const auto agentOffset=agentScroll.VerticalOffset();
            const auto widthBefore=sidebar->_preferredWidth;
            sidebar->UpdateLayout();
            const auto initialHeight=sidebar->AgentTree().ActualHeight();
            sidebar->Height(300);
            sidebar->UpdateLayout();
            bool splitOk=initialHeight>0 && sidebar->AgentTree().ActualHeight()>0 && !sidebar->FindName(L"SidebarSplitThumb");
            const auto footerY=sidebar->GlobalSearchBox().TransformToVisual(*sidebar).TransformPoint({0,0}).Y;
            splitOk &= footerY>=0 && footerY+sidebar->GlobalSearchBox().ActualHeight()<=sidebar->ActualHeight();
            sidebar->Height(NAN);
            sidebar->UpdateLayout();
            splitOk &= std::abs(sidebar->AgentTree().ActualHeight()-initialHeight)<1;
            splitOk &= sidebar->_preferredWidth==widthBefore && !std::filesystem::exists(root/L"ui-prefs/sidebar-width.json");
            splitOk &= page->_dockAgentNodes.front().first==stableAgent && page->_dockWorkbenchSnapshot.selectedSession->appSessionId==businessSelection->appSessionId;
            servicePump();
            splitOk &= requestBefore==readProbeFile(fixtureRuntime/L"request-count.log") && modelBefore==readProbeFile(root/L"new-workbench/workbench.json") && modelTime==std::filesystem::last_write_time(root/L"new-workbench/workbench.json");
            splitOk &= stableAgent.IsExpanded()==expandedBefore;
            splitOk &= agentScroll.VerticalOffset()==agentOffset;
            splitOk &= sidebarOpens==0 && sidebarFocuses==0;
            std::printf("ProjectTreeLayout=%s FooterBottom=%.1f\n",splitOk?"PASS":"FAIL",footerY+sidebar->GlobalSearchBox().ActualHeight());
            if(!splitOk)return 111;
            const auto refreshHeader=stableAgent.Content().as<Controls::Grid>();
            const auto refreshMenu=refreshHeader.ContextFlyout().as<Controls::MenuFlyout>();
            std::printf("ProjectMenuItems=%u\n",refreshMenu.Items().Size());
            const auto agentsMenu=refreshMenu.Items().GetAt(1).as<Controls::MenuFlyoutSubItem>();
            const auto firstAgent=agentsMenu.Items().GetAt(0).as<Controls::MenuFlyoutSubItem>();
            std::printf("ProjectAgentActions=%u\n",firstAgent.Items().Size());
            const auto refreshButton=firstAgent.Items().GetAt(0).as<Controls::MenuFlyoutItem>();
            const auto refreshPeer=winrt::Windows::UI::Xaml::Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(refreshButton);
            for(int refreshRepeat=0;refreshRepeat<2;++refreshRepeat){
                refreshPeer.GetPattern(winrt::Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke).as<winrt::Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();servicePump();
            }
            if(sidebarOpens || sidebarFocuses || (!page->_dockWorkbenchSnapshot.selectedSession || !businessSelection || page->_dockWorkbenchSnapshot.selectedSession->appSessionId!=businessSelection->appSessionId) || page->_dockAgentNodes.front().first!=stableAgent)return 141;
            std::printf("PageAgentRefreshTwiceNoOpenOrFocus=PASS FixedBusinessSelection=PASS\n");std::fflush(stdout);

            for(int repeat=0;repeat<500;++repeat)
            {
                stableAgent.IsExpanded(true);
                page->_DockSessionInvoked(stableAgent);
                pureSidebar &= !stableAgent.IsExpanded();
                page->_RefreshDock();
                pureSidebar &= page->_dockAgentNodes.front().first==stableAgent && !stableAgent.IsExpanded();
                pureSidebar &= !sidebar->AgentTree().SelectedNode();
                pureSidebar &= page->_dockWorkbenchSnapshot.selectedSession && businessSelection && page->_dockWorkbenchSnapshot.selectedSession->appSessionId==businessSelection->appSessionId;
            }
            servicePump();
            // 优先验证自有输入归属；无自有前台时使用明确非物理的 Native2 消息路由。
            const auto tree=sidebar->AgentTree();tree.UpdateLayout();
            const auto agentItem=tree.ContainerFromNode(stableAgent).as<Controls::Control>();
            const bool ownMessage=GetAncestor(GetForegroundWindow(),GA_ROOT)!=hwnd;
            if(!ownMessage)SetFocus(child);agentItem.Focus(FocusState::Keyboard);
            std::printf("PageInputMode=%s\n",ownMessage?"OwnMessage (nonphysical)":"Physical");
            std::ofstream keyboardDiagnostic{root/L"page-keyboard.txt"};
            const auto sendHeaderKey=[&](WORD value) {
                const auto foreground=GetAncestor(GetForegroundWindow(),GA_ROOT);
                const bool ownFocus=Input::FocusManager::GetFocusedElement(tree.XamlRoot())==agentItem;
                keyboardDiagnostic<<"key="<<value<<" owner="<<reinterpret_cast<uintptr_t>(hwnd)<<" foreground="<<reinterpret_cast<uintptr_t>(foreground)<<" treeFocus="<<ownFocus<<" beforeExpanded="<<stableAgent.IsExpanded()<<std::endl;
                if(!ownFocus) {keyboardDiagnostic<<"guard=rejected no input sent"<<std::endl;return false;}
                if(ownMessage)
                {
                    if(!OwnWindowKey(child,island.as<IDesktopWindowXamlSourceNative2>().get(),value))return false;
                    for(int wait=0;wait<10;++wait){MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){BOOL handled{};island.as<IDesktopWindowXamlSourceNative2>()->PreTranslateMessage(&m,&handled);if(!handled){TranslateMessage(&m);DispatchMessageW(&m);}}Sleep(5);}
                    return true;
                }
                if(foreground!=hwnd) {keyboardDiagnostic<<"guard=rejected no input sent"<<std::endl;return false;}
                INPUT inputs[2]{};inputs[0].type=INPUT_KEYBOARD;inputs[0].ki.wVk=value;inputs[1]=inputs[0];inputs[1].ki.dwFlags=KEYEVENTF_KEYUP;
                const auto sent=SendInput(2,inputs,sizeof(INPUT));keyboardDiagnostic<<"sent="<<sent<<std::endl;if(sent!=2)return false;
                for(int wait=0;wait<10;++wait){MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){BOOL handled{};island.as<IDesktopWindowXamlSourceNative2>()->PreTranslateMessage(&m,&handled);if(!handled){TranslateMessage(&m);DispatchMessageW(&m);}}Sleep(5);}
                keyboardDiagnostic<<"afterExpanded="<<stableAgent.IsExpanded()<<std::endl;
                return true;
            };
            bool pageHeaderKeys=sendHeaderKey(VK_RIGHT) && stableAgent.IsExpanded();
            pageHeaderKeys &= sendHeaderKey(VK_LEFT) && !stableAgent.IsExpanded();
            pageHeaderKeys &= sendHeaderKey(VK_RETURN) && stableAgent.IsExpanded();
            pageHeaderKeys &= sendHeaderKey(VK_SPACE) && !stableAgent.IsExpanded();
            pureSidebar &= pageHeaderKeys && !tree.SelectedNode();
            std::printf("PageHeaderActualKeys=%s\n",pageHeaderKeys?"PASS":"FAIL");
            pureSidebar &= sidebarOpens==0 && sidebarFocuses==0;
            pureSidebar &= originalControl.Connection().State()==winrt::Microsoft::Terminal::TerminalConnection::ConnectionState::Connected;
            page->_dockHostEndpoint->open=originalOpen;page->_dockHostEndpoint->focus=originalFocus;
            std::printf("PagePresenter500=%s HostOpen=%d HostFocus=%d CollapseKeepsRoot=%d\n",pureSidebar?"PASS":"FAIL",sidebarOpens,sidebarFocuses,originalControl.Connection().State()==winrt::Microsoft::Terminal::TerminalConnection::ConnectionState::Connected);std::fflush(stdout);
            if(!pureSidebar)return 76;
            bool modes=true;
            const auto noTopTabs=[&] {return page->_tabView.Visibility()==Visibility::Collapsed && page->_tabRow.Height()==0;};
            page->_UpdateTabView();
            modes &= page->DockNavigation().Visibility()==Visibility::Visible && page->_tabView.Visibility()==Visibility::Collapsed && page->_tabRow.Height()==0;
            page->SetFocusMode(true);modes &= page->DockNavigation().Visibility()==Visibility::Collapsed && noTopTabs();
            page->SetFocusMode(false);modes &= page->DockNavigation().Visibility()==Visibility::Visible && noTopTabs();
            page->SetFullscreen(true);modes &= page->DockNavigation().Visibility()==Visibility::Collapsed && noTopTabs();
            page->SetShowTabsFullscreen(true);modes &= page->DockNavigation().Visibility()==Visibility::Visible && noTopTabs();
            page->SetShowTabsFullscreen(false);modes &= page->DockNavigation().Visibility()==Visibility::Collapsed && noTopTabs();
            page->SetFullscreen(false);modes &= page->DockNavigation().Visibility()==Visibility::Visible && noTopTabs();
            std::printf("PageSidebarModes=%s\n",modes?"PASS":"FAIL");std::fflush(stdout);
            // 视觉夹具使用只读快照副本补齐两个项目和多个 Agent；不提交登记或启动会话。
            const auto visualOriginal=page->_dockWorkbenchSnapshot;
            const auto visualTheme=page->RequestedTheme();
            if(originalControl.Settings().FontFace()!=L"Cascadia Mono")return 157;
            if(sidebar->StatusText().FontFamily().Source()!=L"ms-appx:///NotoSansSC.ttf#Noto Sans SC")return 158;
            if(sidebar->GlobalSearchBox().FontFamily().Source()!=L"ms-appx:///NotoSansSC.ttf#Noto Sans SC")return 160;
            if(sidebar->SettingsButton().Content().as<Controls::FontIcon>().FontFamily().Source()==L"ms-appx:///NotoSansSC.ttf#Noto Sans SC")return 161;
            CascadiaSettings explicitFontSettings{LR"({"profiles":[{"name":"explicit-font","font":{"face":"Consolas"}}]})",L""};
            if(explicitFontSettings.AllProfiles().GetAt(0).FontInfo().FontFace()!=L"Consolas")return 162;
            std::printf("SidebarMicrosoftYaHeiTerminalCascadiaMono=PASS ExplicitProfileFontPreserved=PASS SymbolFontPreserved=PASS\n");std::fflush(stdout);
            {std::ofstream invalid{root/L"ui-prefs/appearance.json"};invalid<<"{\"theme\":\"invalid\"}";}
            if(make_self<impl::DockSidebar>()->PreferredTheme()!=ElementTheme::Default)return 144;
            const auto themeModel=readProbeFile(root/L"new-workbench/workbench.json");
            const auto themeRequests=readProbeFile(fixtureRuntime/L"request-count.log");
            const auto themeOpens=sidebarOpens,themeFocuses=sidebarFocuses;
            sidebar->LightThemeButton().IsChecked(true);
            if(page->RequestedTheme()!=ElementTheme::Light)return 141;
            auto themeReload=make_self<impl::DockSidebar>();
            if(themeReload->PreferredTheme()!=ElementTheme::Light)return 142;
            const auto localBackground=sidebar->ReadLocalValue(Controls::Control::BackgroundProperty());
            const auto localForeground=sidebar->ReadLocalValue(Controls::Control::ForegroundProperty());
            std::printf("SidebarStyleSetters=%u HighContrast=%d LocalBackground=%d LocalForeground=%d\n",sidebar->Style()?sidebar->Style().Setters().Size():0,winrt::Windows::UI::ViewManagement::AccessibilitySettings{}.HighContrast(),localBackground!=DependencyProperty::UnsetValue(),localForeground!=DependencyProperty::UnsetValue());
            if(auto foreground=sidebar->Foreground().try_as<Media::SolidColorBrush>()){const auto color=foreground.Color();std::printf("SidebarForeground=%u,%u,%u,%u\n",color.A,color.R,color.G,color.B);}
            for(const auto* themeName: {L"Light",L"Dark",L"HighContrast"}){
                const auto themeResources=sidebar->Resources().ThemeDictionaries().Lookup(box_value(themeName)).as<ResourceDictionary>();
                for(const auto* brushName:{L"DockSidebarBackgroundBrush",L"DockSidebarForegroundBrush"}){const auto color=themeResources.Lookup(box_value(brushName)).as<Media::SolidColorBrush>().Color();std::printf("ThemeResource %ls %ls=%u,%u,%u,%u\n",themeName,brushName,color.A,color.R,color.G,color.B);}
            }
            if(auto brush=sidebar->Background().try_as<Media::SolidColorBrush>()){const auto color=brush.Color();std::printf("SidebarVisualTheme=%d Background=%u,%u,%u,%u\n",static_cast<int>(sidebar->ActualTheme()),color.A,color.R,color.G,color.B);}
            auto& visualProject=page->_dockWorkbenchSnapshot.workspaces.front();
            visualProject.name=L"Agent Dock · 工作项目";
            visualProject.pinned=true;
            visualProject.agents.front().sessions.front().pinOrder=1;
            auto visualAgent=visualProject.agents.front();visualAgent.agentId=L"visual-claude";visualAgent.kind=agent_dock::AgentKind::ClaudeCode;
            for(auto& session:visualAgent.sessions){session.key.agentId=visualAgent.agentId;session.key.appSessionId=L"visual-"+session.key.appSessionId;session.name=L"界面回归 · 示例会话";}
            visualProject.agents.push_back(std::move(visualAgent));
            visualProject.agents.back().sessions.front().pinOrder=2;
            page->_dockProjectExpansion[visualProject.id]=true;
            page->_dockWorkbenchSnapshot.workspaces.push_back({L"visual-project",L"演示项目",root.wstring(),{}});
            page->_dockProjectExpansion[L"visual-project"]=true;
            page->_RefreshDock();
            page->UpdateLayout();servicePump();
            bool measuredHeader=false;
            for(const auto& entry:page->_dockSessionNodes)
                if(const auto header=entry.first.Content().try_as<Controls::UserControl>();header && header.ActualHeight()>0)
                {
                    double visible=header.ActualHeight();
                    auto parent=Media::VisualTreeHelper::GetParent(header);
                    while(parent)
                    {
                        if(const auto element=parent.try_as<FrameworkElement>())visible=std::min(visible,element.ActualHeight());
                        if(parent.try_as<winrt::Microsoft::UI::Xaml::Controls::TreeViewItem>())break;
                        parent=Media::VisualTreeHelper::GetParent(parent);
                    }
                    std::printf("SessionHeaderVisibleHeight=%.1f\n",visible);if(visible<24)return 154;
                    measuredHeader=true;break;
                }
            if(!measuredHeader)return 155;
            CaptureFixture(*page,root/L"sidebar-page-fixture.bmp");
            originalControl.Focus(FocusState::Programmatic);servicePump();
            sidebar->SettingsButton().Focus(FocusState::Programmatic);servicePump();
            if(originalControl.BackgroundColor().R<200)return 152;
            originalControl.Focus(FocusState::Programmatic);servicePump();
            if(originalControl.BackgroundColor().R<200)return 153;
            std::printf("AppearanceFocusedUnfocusedSameSkin=PASS\n");
            const auto lightTerminal=originalControl.BackgroundColor();
            if(lightTerminal.R<200 || lightTerminal.G<200 || lightTerminal.B<200)return 146;
            const auto lightBackground=sidebar->Background().as<Media::SolidColorBrush>().Color();
            if(lightBackground.R<200 || lightBackground.G<200 || lightBackground.B<200)return 139;
            sidebar->DarkThemeButton().IsChecked(true);if(page->RequestedTheme()!=ElementTheme::Dark)return 143;page->UpdateLayout();servicePump();
            const auto darkBackground=sidebar->Background().as<Media::SolidColorBrush>().Color();
            if(darkBackground.R>80 || darkBackground.G>80 || darkBackground.B>80)return 140;
            int appearanceNotifications=0;
            const auto appearanceToken=originalControl.PropertyChanged([&](auto&&,const auto& args){if(args.PropertyName()==L"BackgroundBrush")++appearanceNotifications;});
            for(int repeat=0;repeat<20;++repeat)page->_updateThemeColors();
            servicePump();originalControl.PropertyChanged(appearanceToken);
            if(appearanceNotifications)return 149;
            const auto darkTerminal=originalControl.BackgroundColor();
            if(darkTerminal.R>80 || darkTerminal.G>80 || darkTerminal.B>80)return 147;
            if(originalControl.Connection().State()!=winrt::Microsoft::Terminal::TerminalConnection::ConnectionState::Connected)return 148;
            CaptureFixture(*page,root/L"sidebar-page-dark-fixture.bmp");
            const bool modelChanged=themeModel!=readProbeFile(root/L"new-workbench/workbench.json");
            const bool requestsChanged=themeRequests!=readProbeFile(fixtureRuntime/L"request-count.log");
            std::printf("ThemeProbe ModelChanged=%d RequestsChanged=%d Opens=%d Focuses=%d\n",
                modelChanged, requestsChanged, themeOpens!=sidebarOpens, themeFocuses!=sidebarFocuses);
            if(modelChanged || requestsChanged || themeOpens!=sidebarOpens || themeFocuses!=sidebarFocuses)return 145;
            std::printf("AppearanceImmediateReloadInvalidNoBusinessWrite=PASS\n");
            std::printf("SidebarThemeContrastLightDark=PASS\n");std::fflush(stdout);
            sidebar->RequestedTheme(ElementTheme::Default);
            page->RequestedTheme(visualTheme);page->_dockWorkbenchSnapshot=visualOriginal;page->_RefreshDock();
            NewTerminalArgs nativeArgs;nativeArgs.Profile(L"{6239a42c-1111-49a3-80bd-e8fdd045185c}");
            winrt::TerminalApp::Tab plain{nullptr};check_hresult(page->_OpenNewTab(nativeArgs,&plain));
            servicePump();page->_RefreshDock();page->FocusTab(plain);
            for (const auto& treeNode : sidebar->AgentTree().RootNodes()) treeNode.IsExpanded(true);
            page->UpdateLayout(); servicePump();
            const auto titleX = [&](const auto& treeNode) {
                const auto header = treeNode.Content().template as<winrt::TerminalApp::TabHeaderControl>();
                const auto grid = header.Content().template as<Controls::Grid>();
                return grid.Children().GetAt(1).template as<FrameworkElement>().TransformToVisual(*page).TransformPoint({0,0}).X;
            };
            double agentNameX=-1, nativeNameX=-1;
            for (const auto& [treeNode,id] : page->_dockSessionNodes) if(id==source.id) agentNameX=titleX(treeNode);
            for (const auto& [treeNode,tab] : page->_dockNativeNodes) if(tab==plain) nativeNameX=titleX(treeNode);
            std::printf("SidebarActualAgentNameX=%g NativeNameX=%g\n",agentNameX,nativeNameX);
            const auto nativeNode=std::find_if(page->_dockNativeNodes.begin(),page->_dockNativeNodes.end(),[&](const auto& entry){return entry.second==plain;})->first;
            nativeNode.Content().as<FrameworkElement>().StartBringIntoView();
            servicePump();
            const auto terminalGroup=nativeNode.Parent();
            if(!terminalGroup || !agent_dock::IsDockFolderHeader(terminalGroup.Content()))return 191;
            const auto terminalGroupRow=terminalGroup.Content().as<Controls::Grid>();
            if(terminalGroupRow.Children().GetAt(1).as<Controls::TextBlock>().Text()!=L"终端" ||
               terminalGroupRow.Children().GetAt(0).as<Controls::Viewbox>().Width()!=16)return 192;
            const auto terminalIcon=terminalGroupRow.Children().GetAt(0).as<Controls::Viewbox>();
            const auto terminalCanvas=terminalIcon.Child().as<Controls::Canvas>();
            const auto folderIcon=agent_dock::CreateDockFolderIcon();
            if(terminalCanvas.Children().Size()!=2 || Automation::AutomationProperties::GetAutomationId(terminalIcon)!=L"DockTerminalSvg")return 193;
            if(terminalIcon.Width()!=folderIcon.Width() || terminalIcon.Height()!=folderIcon.Height() || terminalIcon.HorizontalAlignment()!=folderIcon.HorizontalAlignment() || terminalIcon.VerticalAlignment()!=folderIcon.VerticalAlignment() || terminalGroupRow.ColumnDefinitions().GetAt(0).Width().Value!=20)return 199;
            std::printf("TerminalGroupTerminalSvg=PASS FolderFrameMatched=PASS\n");std::fflush(stdout);
            const auto conditionalHeader=nativeNode.Content().as<winrt::TerminalApp::TabHeaderControl>();
            const auto profileIcon=conditionalHeader.NavigationIcon();
            if(agentNameX<0 || (profileIcon && std::abs(agentNameX-nativeNameX)>0.5))return 170;
            page->_GetTabImpl(plain)->HideIcon(true);page->UpdateLayout();servicePump();
            const auto noIconNameX=titleX(nativeNode);
            const auto noIconHeader=nativeNode.Content().as<winrt::TerminalApp::TabHeaderControl>();
            const auto nativeContentX=noIconHeader.TransformToVisual(*page).TransformPoint({0,0}).X;
            std::printf("NoIconActual NameX=%g ContentX=%g Slot=%g HasIcon=%d\n",noIconNameX,nativeContentX,noIconHeader.Content().as<Controls::Grid>().Children().GetAt(0).as<Controls::Grid>().Width(),static_cast<bool>(noIconHeader.NavigationIcon()));
            if(std::abs(noIconNameX-nativeContentX)>0.5 || (profileIcon && std::abs(nativeNameX-noIconNameX-24)>0.5))return 185;
            if(profileIcon)page->_GetTabImpl(plain)->HideIcon(false);page->UpdateLayout();servicePump();
            if(profileIcon && std::abs(titleX(nativeNode)-nativeNameX)>0.5)return 186;
            std::printf("SidebarNoIconNoLeadingSlot=PASS NameX=%g ContentX=%g ProfileIconRestore=PASS\n",noIconNameX,nativeContentX);

            for(const auto& [treeNode,tab]:page->_dockNativeNodes) if(tab==plain)
            {
                const auto header=treeNode.Content().as<winrt::TerminalApp::TabHeaderControl>();
                const auto liveStatus=header.TabStatus();
                if(liveStatus!=plain.TabStatus())return 190;
                // 保留已加载的原生标题，仅隔离四项并发状态，避免焦点或进度回调覆盖测试状态。
                const auto status=winrt::TerminalApp::TerminalTabStatus{};
                header.TabStatus(status);
                const auto restoreNativeStatus=wil::scope_exit([&]{header.TabStatus(liveStatus);});
                const auto oldZoom=status.IsPaneZoomed(),oldReadOnly=status.IsReadOnlyActive(),oldBell=status.BellIndicator(),oldProgress=status.IsProgressRingActive();
                status.IsPaneZoomed(true);status.IsReadOnlyActive(true);status.BellIndicator(true);status.IsProgressRingActive(true);
                page->UpdateLayout();servicePump();
                const auto layout=header.Content().as<Controls::Grid>();
                const auto indicators=layout.Children().GetAt(4).as<Controls::StackPanel>();
                float previousRight=-1;int visibleIndicators=0;
                for(const auto& indicator:indicators.Children())
                {
                    const auto element=indicator.as<FrameworkElement>();
                    if(element.Visibility()!=Visibility::Visible)continue;
                    const auto left=element.TransformToVisual(header).TransformPoint({0,0}).X;
                    if (left < previousRight || element.ActualWidth() <= 0)
                    {
                        std::printf("NativeIndicatorLayoutFailure Index=%d Left=%g PreviousRight=%g Width=%g HeaderLoaded=%d HeaderWidth=%g\n",
                                    visibleIndicators, left, previousRight, element.ActualWidth(), header.IsLoaded(), header.ActualWidth());
                        return 178;
                    }
                    previousRight=left+static_cast<float>(element.ActualWidth());++visibleIndicators;
                }
                std::printf("NativeIndicatorsActual Count=%d NameX=%g Baseline=%g Zoom=%d ReadOnly=%d Bell=%d Progress=%d Slot=%g\n",visibleIndicators,titleX(treeNode),nativeNameX,status.IsPaneZoomed(),status.IsReadOnlyActive(),status.BellIndicator(),status.IsProgressRingActive(),layout.Children().GetAt(0).as<Controls::Grid>().Width());std::fflush(stdout);
                if(visibleIndicators<4 || std::abs(titleX(treeNode)-nativeNameX)>0.5)return 179;
                status.IsPaneZoomed(oldZoom);status.IsReadOnlyActive(oldReadOnly);status.BellIndicator(oldBell);status.IsProgressRingActive(oldProgress);
                page->UpdateLayout();servicePump();
                std::printf("SidebarConcurrentNativeIndicators=PASS Count=%d NameStable=PASS\n",visibleIndicators);
            }
            if (sidebar->AddWorkspaceButton().ActualWidth()!=28) return 171;
            for (const auto& [treeNode,id] : page->_dockAgentNodes)
            {
                const auto row=treeNode.Content().as<Controls::Grid>();
                const auto button=row.Children().GetAt(row.Children().Size()-1).as<Controls::Button>();
                if (!button.ContentTemplate() || row.ColumnDefinitions().Size()!=3 || row.ColumnDefinitions().GetAt(2).Width().Value!=28) return 172;
                const auto icon=row.Children().GetAt(0).as<Controls::Viewbox>();
                if(icon.Child().as<Controls::Canvas>().Children().Size()!=2) return 183;
                const auto item=sidebar->AgentTree().ContainerFromNode(treeNode).try_as<Controls::Control>();
                if (!item || !Media::VisualTreeHelper::GetChildrenCount(item)) continue;
                const auto rootElement=Media::VisualTreeHelper::GetChild(item,0).as<FrameworkElement>();
                const auto arrow=rootElement.FindName(L"ExpandCollapseChevron").as<Controls::Grid>();
                if (arrow.ActualWidth()>0 || button.ActualWidth()!=28 || button.ActualHeight()!=28) return 195;
            }
            const auto searchGrid=Media::VisualTreeHelper::GetParent(sidebar->GlobalSearchBox()).as<Controls::Grid>();
            const auto searchBorder=Media::VisualTreeHelper::GetParent(searchGrid).as<Controls::Border>();
            if(Media::VisualTreeHelper::GetParent(sidebar->SettingsButton())!=searchGrid || Controls::Grid::GetColumnSpan(sidebar->GlobalSearchBox())!=3 || Controls::Grid::GetColumn(sidebar->SettingsButton())!=2 || sidebar->GlobalSearchBox().QueryIcon()!=nullptr)return 184;
            const auto search=sidebar->GlobalSearchBox();
            const auto searchTemplate=Media::VisualTreeHelper::GetChild(search,0).as<FrameworkElement>();
            const auto searchInput=searchTemplate.FindName(L"TextBox").as<Controls::TextBox>();
            searchInput.Focus(FocusState::Programmatic);
            search.Text(L"目标会话");
            page->_DockUpdateSearch(L"目标会话");
            search.IsSuggestionListOpen(true);
            servicePump();
            const auto suggestions=searchTemplate.FindName(L"SuggestionsList").as<Controls::ListView>();
            std::printf("SearchPopupActual Open=%d List=%g Border=%g Count=%u\n",search.IsSuggestionListOpen(),suggestions?suggestions.ActualWidth():-1,searchBorder.ActualWidth(),suggestions?suggestions.Items().Size():0);std::fflush(stdout);
            if(!suggestions || !search.IsSuggestionListOpen() || std::abs(suggestions.ActualWidth()-searchBorder.ActualWidth())>0.5)return 193;
            const auto result=suggestions.Items().GetAt(0).as<Controls::TextBlock>();
            if(result.FontSize()!=12 || result.TextTrimming()!=TextTrimming::CharacterEllipsis)return 194;
            const auto resultRow=suggestions.ContainerFromIndex(0).as<Controls::ListViewItem>();
            if(!resultRow || std::abs(resultRow.ActualHeight()-26)>0.5)return 195;
            search.IsSuggestionListOpen(false);
            search.Text(L"");
            page->_DockUpdateSearch(L"");
            std::printf("SearchPopupMatchesBorder=PASS CompactResults=PASS\n");
            std::printf("SidebarFolderAligned=PASS SearchSharedBorderLeftIconRightSettings=PASS\n");
            for(const auto& entry:page->_dockSessionNodes)
            {
                const auto item=sidebar->AgentTree().ContainerFromNode(entry.first);
                if(item)
                {
                    const auto templateRoot=Media::VisualTreeHelper::GetChild(item,0).as<FrameworkElement>();
                    if(templateRoot.FindName(L"ExpandCollapseChevron").as<Controls::Grid>().Opacity()!=0)return 188;
                }
            }
            for(const auto& entry:page->_dockNativeNodes)
            {
                const auto item=sidebar->AgentTree().ContainerFromNode(entry.first);
                if(item)
                {
                    const auto templateRoot=Media::VisualTreeHelper::GetChild(item,0).as<FrameworkElement>();
                    if(templateRoot.FindName(L"ExpandCollapseChevron").as<Controls::Grid>().Opacity()!=0)return 189;
                }
            }
            std::printf("SidebarLeafNativeChevronsHidden=PASS\n");
            Controls::ListView footerList{nullptr};
            std::function<void(DependencyObject)> findList=[&](DependencyObject element){
                if(const auto list=element.try_as<Controls::ListView>()){footerList=list;return;}
                for(int i=0;i<Media::VisualTreeHelper::GetChildrenCount(element) && !footerList;++i)findList(Media::VisualTreeHelper::GetChild(element,i));
            };
            findList(sidebar->AgentTree());
            if (!footerList || sidebar->NewTerminalButton().Visibility() != Visibility::Collapsed) return 174;
            sidebar->RefreshRemoteProjects();
            const auto remoteFooter = footerList.Footer().try_as<Controls::StackPanel>();
            if (!remoteFooter || remoteFooter.Children().Size() != 0) return 174;
            Controls::ScrollViewer treeScroll{nullptr};bool virtualPanel=false;
            std::function<void(DependencyObject)> inspectScroll=[&](DependencyObject element){
                if(const auto scroll=element.try_as<Controls::ScrollViewer>();scroll && !treeScroll)treeScroll=scroll;
                if(element.try_as<Controls::ItemsStackPanel>())virtualPanel=true;
                for(int i=0;i<Media::VisualTreeHelper::GetChildrenCount(element);++i)inspectScroll(Media::VisualTreeHelper::GetChild(element,i));
            };
            inspectScroll(footerList);
            sidebar->AgentTree().Height(80);page->UpdateLayout();servicePump();
            if(!treeScroll || !virtualPanel || treeScroll.ScrollableHeight()<=0)return 180;
            treeScroll.ChangeView(nullptr,treeScroll.ScrollableHeight(),nullptr,true);servicePump();
            sidebar->AgentTree().ClearValue(FrameworkElement::HeightProperty());
            treeScroll.ChangeView(nullptr,0.0,nullptr,true);page->UpdateLayout();servicePump();
            std::printf("SidebarHiddenTerminalNoFooterNativeVirtualPanel=PASS\n");
            CaptureFixture(*page,root/L"sidebar-tree-polish-fixture.bmp");
            std::printf("SidebarNativeAgentNameAligned=PASS TerminalHiddenNoFooter=PASS Circle28=PASS AgentEditSvg16Hit28=PASS\n");std::fflush(stdout);
            const auto beforeFooterTabs=page->_tabs.Size();const auto beforeFooterSessions=page->_dockSessionNodes.size();
            auto terminalPeer=winrt::Windows::UI::Xaml::Automation::Peers::ButtonAutomationPeer{sidebar->NewTerminalButton()};
            std::puts("SidebarNewTerminalInvoke"); std::fflush(stdout);
            terminalPeer.GetPattern(winrt::Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke).as<winrt::Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();servicePump();
            std::printf("SidebarNewTerminalInvoked Tabs=%u Previous=%u\n", page->_tabs.Size(), beforeFooterTabs); std::fflush(stdout);
            if(page->_tabs.Size()!=beforeFooterTabs+1 || page->_dockSessionNodes.size()!=beforeFooterSessions)return 182;
            const auto footerTab=page->_tabs.GetAt(page->_tabs.Size()-1);
            bool footerNative=false;for(const auto& [treeNode,tab]:page->_dockNativeNodes)if(tab==footerTab)footerNative=true;
            if(!footerNative)return 183;
            std::puts("SidebarNewTerminalCloseRequested"); std::fflush(stdout);
            const auto closeTerminal = page->_HandleCloseTabRequested(footerTab, true);
            const auto closeDeadline = GetTickCount64() + 10000;
            while (page->_tabs.Size() > beforeFooterTabs && GetTickCount64() < closeDeadline) servicePump();
            if (page->_tabs.Size() != beforeFooterTabs || page->_dockSessionNodes.size() != beforeFooterSessions) return 273;
            page->FocusTab(plain);
            std::printf("SidebarFooterOriginalNativeTerminalClick=PASS NoBusinessSession=PASS\n");
            const auto newAppearanceControl=page->_GetTabImpl(plain)->GetActiveTerminalControl();
            if(newAppearanceControl.BackgroundColor().R>80)return 150;
            if(newAppearanceControl.Settings().FontFace()!=L"Cascadia Mono")return 163;
            sidebar->LightThemeButton().IsChecked(true);servicePump();
            if(newAppearanceControl.BackgroundColor().R<200 || originalControl.BackgroundColor().R<200)return 151;
            sidebar->DarkThemeButton().IsChecked(true);servicePump();
            std::printf("AppearanceAllTabsNewControlNoNotificationLoop=PASS\n");
            const auto nativeSelected=[&] {
                for(const auto& [item,tab]:page->_dockNativeNodes)
                    if(tab==plain)return page->_dockSidebarPresenter.SelectedNode()==item;
                return false;
            };
            bool nativeProjection=nativeSelected();
            for(int repeat=0;repeat<3;++repeat) {page->_RefreshDock();nativeProjection &= nativeSelected();}
            // 经过真实订阅交付再次重建树，普通焦点不能被业务快照替换。
            page->_dockWorkbench->SelectWorkspaceView(77,project.id);servicePump();
            nativeProjection &= nativeSelected();
            nativeProjection &= page->_DockRevealNavigationHeader(plain);
            page->_GetTabImpl(plain)->ActivateTabRenamer();
            const auto nativeSelection=page->_dockSidebarPresenter.SelectedNode();
            const auto nativeHeader=nativeSelection?nativeSelection.Content().try_as<winrt::TerminalApp::TabHeaderControl>():nullptr;
            nativeProjection &= nativeHeader && nativeHeader.InRename();
            std::printf("PageNativeSelectionRefreshRename=%s\n",nativeProjection?"PASS":"FAIL");std::fflush(stdout);
            bool nativeMenu=false;
            const auto settleUi=[] {for(int i=0;i<20;++i){MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(10);}};
            if (page->_dockCloseSettingsOverlay) page->_dockCloseSettingsOverlay();
            settleUi();
            try {
                std::function<bool(DependencyObject)> containsSettings=[&](DependencyObject element) {
                    if(element==sidebar->SettingsPanel())return true;
                    for(int i=0;i<Media::VisualTreeHelper::GetChildrenCount(element);++i)
                        if(containsSettings(Media::VisualTreeHelper::GetChild(element,i)))return true;
                    return false;
                };
                bool settingsClosed=true;
                for(const auto& popup:Media::VisualTreeHelper::GetOpenPopupsForXamlRoot(page->XamlRoot()))
                    if(popup.IsOpen() && popup.Child() && containsSettings(popup.Child()))settingsClosed=false;
                page->_OpenNewTabDropdown();settleUi();
                const bool normalOpen=page->_newTabButton.Flyout().IsOpen();
                const bool normalTarget=page->_newTabButton.Flyout().Target()==sidebar->SettingsButton();
                std::printf("NativeMenuNormal Open=%d Target=%d SettingsClosed=%d\n",normalOpen,normalTarget,settingsClosed);std::fflush(stdout);
                nativeMenu=settingsClosed && normalOpen && normalTarget;
                page->_newTabButton.Flyout().Hide();settleUi();
                page->SetFocusMode(true);settleUi();page->_OpenNewTabDropdown();settleUi();
                const bool focusOpen=page->_newTabButton.Flyout().IsOpen();
                const bool focusTarget=page->_newTabButton.Flyout().Target()==page->TabContent();
                std::printf("NativeMenuFocus Open=%d Target=%d\n",focusOpen,focusTarget);std::fflush(stdout);
                nativeMenu &= focusOpen && focusTarget;
                page->_newTabButton.Flyout().Hide();settleUi();page->SetFocusMode(false);
            } catch(const winrt::hresult_error& error) {std::printf("NativeMenuError=%08x\n",static_cast<unsigned>(error.code().value));nativeMenu=false;}
            std::printf("PageNativeShortcutVisibleAnchor=%s\n",nativeMenu?"PASS":"FAIL");std::fflush(stdout);
            if(!modes || !nativeProjection || !nativeMenu)return 75;
            while(page->_tabs.Size())page->_RemoveTab(page->_tabs.GetAt(0));servicePump();
            page->_dialogPresenter={};
            auto registry=std::make_shared<agent_dock::DockTerminalContextRegistry>();
            agent_dock::OperationContext operation{L"op",{L"w",L"a",L"s"},77};
            agent_dock::InstanceKey instance{L"i",1};
            registry->Allocate({L"a",L"w",node.wstring(),{},agent_dock::AgentKind::Codex},{L"w",L"fixture",root.wstring()},operation,instance,root/L"private",root/L"cursor.json");
            auto command=agent_dock::DockAgentLaunch::Quote(node.wstring())+L" "+agent_dock::DockAgentLaunch::Quote((repository/L"cli-runtime/tests/fixtures/prepare-page-plan.mjs").wstring())+L" "+agent_dock::DockAgentLaunch::Quote(root.wstring());
            if(quick)command+=L" quick";
            STARTUPINFOW startup{sizeof(startup)};PROCESS_INFORMATION generator{};
            check_bool(CreateProcessW(nullptr,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&generator));
            const auto generatorCleanup=wil::scope_exit([&]{CloseHandle(generator.hThread);CloseHandle(generator.hProcess);});
            if(WaitForSingleObject(generator.hProcess,10000)!=WAIT_OBJECT_0){TerminateProcess(generator.hProcess,1);return 23;}
            DWORD generatorCode{};GetExitCodeProcess(generator.hProcess,&generatorCode);if(generatorCode)return 24;
            std::ifstream planIdFile(root/L"plan-id.txt");std::string planId;std::getline(planIdFile,planId);
            agent_dock::ConsumedPlan plan;plan.ok=true;plan.launchPlanId=to_hstring(planId);plan.planPath=(root/L"private/launch-plan.json").wstring();plan.nodePath=node.wstring();plan.runnerPath=(repository/L"cli-runtime/runner.mjs").wstring();plan.version=L"fixture";plan.operation=operation;plan.instance=instance;
            auto router=std::make_shared<agent_dock::DockPageTerminalBackend>(registry);
            auto host=std::make_shared<agent_dock::DockTerminalHost>([plan](auto,auto,auto,auto,auto done){done(plan);},[](auto){},router->AsBackend(),[](auto action){action();});
            page->_DockRegisterHost(router,host);
            std::vector<agent_dock::HostEvent> events;auto release=host->Subscribe([&](auto event){events.push_back(event);});
            const auto pump=[] {for(int i=0;i<100;++i){MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(10);}};
            agent_dock::TerminalOpenRequest request;request.session=operation.target;request.instance=instance;request.operation=operation;request.launchPlanId=plan.launchPlanId;request.ownerWindowId=77;
            if(!host->Open(request))return 25;pump();
            std::printf("FactoryTabs=%u Ownership=%zu Events=%zu\n",page->_tabs.Size(),page->_dockHostTabs.size(),events.size());std::fflush(stdout);
            if (!page->_GetTabImpl(page->_tabs.GetAt(0))->GetRootPane()->GetTerminalControl().DockResumeEnabled()) return 61;
            std::printf("HostResumeInterception=PASS\n");
            if(quick)
            {
                bool exited=false;for(const auto& event:events)if(event.kind==agent_dock::HostEventKind::Exited||event.kind==agent_dock::HostEventKind::OpenFailed)exited=true;
                bool alive=false;for(const auto& item:page->_tabs){auto leaf=page->_GetTabImpl(item)->GetRootPane();alive|=!leaf->IsConnectionClosed();}
                std::printf("QuickExitFact=%d LiveConnection=%d\n",exited,alive);std::fflush(stdout);
                while(page->_tabs.Size())page->_RemoveTab(page->_tabs.GetAt(0));pump();release();host.reset();island.Content(nullptr);island.Close();DestroyWindow(hwnd);
                return exited&&!alive?0:38;
            }
            if(page->_tabs.Size()!=1||page->_dockHostTabs.size()!=1||page->_dockHostPurposes.begin()->second!=agent_dock::TerminalPurpose::AgentSession)return 26;
            auto tab=page->_GetTabImpl(page->_tabs.GetAt(0));auto control=tab->GetRootPane()->GetTerminalControl();
            auto connection=control.Connection().as<winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection>();
            wil::unique_handle rootProcess;HANDLE duplicated{};check_bool(DuplicateHandle(GetCurrentProcess(),reinterpret_cast<HANDLE>(connection.RootProcessHandle()),GetCurrentProcess(),&duplicated,0,FALSE,DUPLICATE_SAME_ACCESS));rootProcess.reset(duplicated);
            const auto contentId=control.ContentId();
            if(!host->Open(request))return 27;pump();
            if(page->_tabs.Size()!=1||control.ContentId()!=contentId||WaitForSingleObject(rootProcess.get(),0)!=WAIT_TIMEOUT)return 28;
            std::printf("FactoryOpenPurpose=PASS SameInstanceFocus=PASS RootPid=%lu\n",GetProcessId(rootProcess.get()));std::fflush(stdout);
            auto targetProps=make_self<impl::WindowProperties>();targetProps->WindowId(78);
            auto target=make_self<impl::TerminalPage>(*targetProps,*manager);target->SetSettings(settings,false);target->_dockWorkbench=page->_dockWorkbench;target->Create();target->_DockRegisterHost(router,host);
            auto targetHwnd=CreateWindowW(wc.lpszClassName,L"Dock page target",WS_OVERLAPPEDWINDOW,1000,0,1000,700,nullptr,nullptr,wc.hInstance,nullptr);target->_hostingHwnd=targetHwnd;
            std::vector<uint64_t> summoned;
            target->SummonWindowByIdRequested([&](const auto&,const winrt::TerminalApp::SummonWindowByIdRequestedArgs& args){summoned.push_back(args.WindowId());if(args.WindowId()==78){ShowWindow(targetHwnd,SW_SHOW);SetForegroundWindow(targetHwnd);}});
            Hosting::DesktopWindowXamlSource targetIsland;auto targetNative=targetIsland.as<IDesktopWindowXamlSourceNative>();check_hresult(targetNative->AttachToWindow(targetHwnd));HWND targetChild{};check_hresult(targetNative->get_WindowHandle(&targetChild));SetWindowPos(targetChild,nullptr,0,0,960,640,SWP_SHOWWINDOW);targetIsland.Content(*target);ShowWindow(targetHwnd,SW_SHOWNOACTIVATE);pump();
            page->RequestMoveContent([&](const auto&,const winrt::TerminalApp::RequestMoveContentArgs& args){target->AttachContent(ActionAndArgs::Deserialize(args.Content()),args.TabIndex());});
            if(!host->Transfer(instance,78,L"wholeTab"))return 30;pump();
            if(page->_tabs.Size()!=0||target->_tabs.Size()!=1||registry->Owner(instance)!=78)return 31;
            auto targetTab=target->_GetTabImpl(target->_tabs.GetAt(0));auto transferred=targetTab->GetRootPane()->GetTerminalControl();
            if(transferred.ContentId()!=contentId||transferred.Connection()!=connection||WaitForSingleObject(rootProcess.get(),0)!=WAIT_TIMEOUT)return 32;
            std::printf("FactoryCrossPageTransfer=PASS Content=%llu SameConnection=1 SameRoot=1\n",contentId);std::fflush(stdout);
            target->_SplitPane(targetTab,SplitDirection::Right,0.5f,target->_MakePane(nullptr,*targetTab,nullptr));pump();
            auto other=targetTab->GetActivePane()->GetTerminalControl();if(other.ContentId()==contentId||targetTab->GetLeafPaneCount()!=2)return 33;
            auto otherConnection=other.Connection().as<winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection>();HANDLE otherHandle{};check_bool(DuplicateHandle(GetCurrentProcess(),reinterpret_cast<HANDLE>(otherConnection.RootProcessHandle()),GetCurrentProcess(),&otherHandle,0,FALSE,DUPLICATE_SAME_ACCESS));wil::unique_handle otherRoot{otherHandle};
            if(!host->Focus(instance,operation))return 34;pump();if(targetTab->GetActivePane()->GetTerminalControl().ContentId()!=contentId)return 35;
            if(summoned.empty()||summoned.back()!=78)return 46;
            const auto summonCount=summoned.size();for(int i=0;i<4;++i)host->ObserveFocused(instance,78);pump();if(summoned.size()!=summonCount)return 47;
            std::printf("OwnerWindowSummon=78 ObservedFocusNoSummonLoop=PASS ForegroundOwnerObserved=%d\n",GetAncestor(GetForegroundWindow(),GA_ROOT)==targetHwnd);std::fflush(stdout);
            auto dialog=make_self<CancelDialog>();target->DialogPresenter(*dialog);transferred.ToggleReadOnly();host->Close(instance);pump();
            if(dialog->calls!=1||targetTab->GetLeafPaneCount()!=2||WaitForSingleObject(rootProcess.get(),0)!=WAIT_TIMEOUT)return 36;
            transferred.ToggleReadOnly();
            std::printf("MultiPaneExactFocus=PASS CloseConfirmationCancel=PASS\n");std::fflush(stdout);
            if(duringConfirm)
            {
                target->RequestMoveContent([&](const auto&,const winrt::TerminalApp::RequestMoveContentArgs& args){auto actions=ActionAndArgs::Deserialize(args.Content());const auto first=actions.GetAt(0);if(first.Action()==ShortcutAction::SplitPane)actions.SetAt(0,ActionAndArgs{ShortcutAction::NewTab,NewTabArgs{first.Args().as<SplitPaneArgs>().ContentArgs()}});page->AttachContent(actions,args.TabIndex());});
                auto delayed=make_self<DelayedDialog>();target->DialogPresenter(*delayed);transferred.ToggleReadOnly();host->Close(instance);
                const auto confirmationDeadline=GetTickCount64()+2000;
                while(!delayed->calls&&GetTickCount64()<confirmationDeadline){MSG message{};if(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}Sleep(1);}
                if(delayed->calls!=1||delayed->completed||!delayed->operation->callback)return 43;
                MovePaneArgs move{UINT32_MAX,L"77"};
                std::printf("ConfirmationPendingNativeMove=BEGIN Calls=1 Completed=0\n");std::fflush(stdout);
                if(!target->_MovePane(move))return 39;
                std::printf("ConfirmationNativeAttachReturned TargetTabs=%u SourceLeaves=%u\n",page->_tabs.Size(),targetTab->GetLeafPaneCount());std::fflush(stdout);
                delayed->Finish();pump();
                if(!delayed->completed)return 44;
                if(page->_tabs.Size()!=1||targetTab->GetLeafPaneCount()!=1||WaitForSingleObject(rootProcess.get(),0)!=WAIT_TIMEOUT||WaitForSingleObject(otherRoot.get(),0)!=WAIT_TIMEOUT)return 40;
                auto moved=page->_GetTabImpl(page->_tabs.GetAt(0))->GetRootPane()->GetTerminalControl();if(moved.ContentId()!=contentId)return 41;
                if(!moved.ReadOnly())return 45;
                if(moved.ReadOnly())moved.ToggleReadOnly();host->Close(instance);pump();
                if(WaitForSingleObject(rootProcess.get(),5000)!=WAIT_OBJECT_0)return 42;
                target->_RemoveTab(*targetTab);pump();targetIsland.Content(nullptr);targetIsland.Close();DestroyWindow(targetHwnd);release();host.reset();island.Content(nullptr);island.Close();DestroyWindow(hwnd);
                std::printf("ConfirmationPendingMigration=PASS NeitherWrongPaneClosed=1\n");std::fflush(stdout);return 0;
            }
            host->Close(instance);pump();
            std::printf("FactoryCloseLeaves=%u RootWait=%lu OtherRootWait=%lu\n",targetTab->GetLeafPaneCount(),WaitForSingleObject(rootProcess.get(),5000),WaitForSingleObject(otherRoot.get(),0));std::fflush(stdout);
            if(targetTab->GetLeafPaneCount()!=1||WaitForSingleObject(rootProcess.get(),0)!=WAIT_OBJECT_0||WaitForSingleObject(otherRoot.get(),0)!=WAIT_TIMEOUT)return 29;
            std::printf("CleanupOtherTabBegin Elapsed=%llu\n",GetTickCount64()-probeStarted);std::fflush(stdout);
            target->_RemoveTab(*targetTab);pump();if(WaitForSingleObject(otherRoot.get(),5000)!=WAIT_OBJECT_0)return 37;
            std::printf("CleanupOtherTabEnd Elapsed=%llu\n",GetTickCount64()-probeStarted);std::fflush(stdout);
            std::printf("CleanupTargetIslandBegin\n");std::fflush(stdout);
            targetIsland.Content(nullptr);targetIsland.Close();DestroyWindow(targetHwnd);
            std::printf("CleanupTargetIslandEnd\n");std::fflush(stdout);
            release();host.reset();
            std::printf("CleanupSourceIslandBegin\n");std::fflush(stdout);
            const bool loaded=page->IsLoaded();island.Content(nullptr);island.Close();DestroyWindow(hwnd);
            std::printf("CleanupSourceIslandEnd Elapsed=%llu\n",GetTickCount64()-probeStarted);std::fflush(stdout);
            return loaded?0:22;
        }
    };
}
// 导出仅存在于测试 DLL。Args: 无。Returns: 探针退出码。Raises: 错误写日志。
extern "C" __declspec(dllexport) int RunDockNativePage()
{
    try{return TerminalAppLocalTests::TabTests::NativePageProbe();}
    catch(const winrt::hresult_error& e){std::printf("Page HRESULT=%08x %ls\n",static_cast<unsigned>(e.code().value),e.message().c_str());std::fflush(stdout);return 2;}
    catch(const std::exception& e){std::printf("Page exception=%s\n",e.what());std::fflush(stdout);return 3;}
}
extern "C" __declspec(dllexport) int RunDockNativeQuick()
{
    try{return TerminalAppLocalTests::TabTests::NativePageProbe(true);}
    catch(const winrt::hresult_error& e){std::printf("Quick HRESULT=%08x %ls\n",static_cast<unsigned>(e.code().value),e.message().c_str());std::fflush(stdout);return 2;}
}
extern "C" __declspec(dllexport) int RunDockNativeDuringConfirm()
{
    try{return TerminalAppLocalTests::TabTests::NativePageProbe(false,true);}
    catch(const winrt::hresult_error& e){std::printf("Confirm HRESULT=%08x %ls\n",static_cast<unsigned>(e.code().value),e.message().c_str());std::fflush(stdout);return 2;}
}


extern "C" __declspec(dllexport) int RunDockNativeBootstrap()
{
    try{return TerminalAppLocalTests::TabTests::NativePageProbe(false,false,true);}
    catch(const winrt::hresult_error& e){std::printf("Bootstrap HRESULT=%08x %ls\n",static_cast<unsigned>(e.code().value),e.message().c_str());std::fflush(stdout);return 2;}
    catch(const std::exception& e){std::printf("Bootstrap exception=%s\n",e.what());return 3;}
}

extern "C" __declspec(dllexport) int RunDockNativeViews()
{
    try{return TerminalAppLocalTests::TabTests::NativePageProbe(false,false,false,true);}
    catch(const winrt::hresult_error& e){std::printf("Views HRESULT=%08x\n",static_cast<unsigned>(e.code().value));std::fflush(stdout);return 2;}
    catch(const std::exception& e){std::printf("Views exception=%s\n",e.what());return 3;}
}

extern "C" __declspec(dllexport) int RunDockNativeChat()
{
    try { return TerminalAppLocalTests::TabTests::NativePageProbe(false, false, false, false, true); }
    catch (const winrt::hresult_error& e) { std::printf("Chat HRESULT=%08x\n", static_cast<unsigned>(e.code().value)); return 2; }
    catch (const std::exception& e) { std::printf("Chat exception=%s\n", e.what()); return 3; }
}

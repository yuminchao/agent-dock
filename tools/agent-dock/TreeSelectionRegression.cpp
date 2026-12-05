// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
#include <windows.h>
#include "OwnWindowInput.h"
#include <windows.ui.xaml.hosting.desktopwindowxamlsource.h>
#undef GetCurrentTime
#include <winrt/TerminalApp.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Automation.Peers.h>
#include <winrt/Windows.UI.Xaml.Automation.Provider.h>
#include "../../src/cascadia/TerminalApp/DockTreeView.h"
#include "../../src/cascadia/TerminalApp/DockSidebarPresenter.h"
#include "../../src/cascadia/TerminalApp/DockSessionIcon.h"
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>
#include <fstream>
#include <cstdio>
#include <cstring>
#include <memory>

static winrt::com_ptr<IDesktopWindowXamlSourceNative2> inputIsland;
static std::shared_ptr<agent_dock::DockIconHost> statusHost=std::make_shared<agent_dock::DockIconHost>();

// 派发真实桌面 XAML 消息，使树容器和选中事件在测试中实际生效。
// Args: 无。Returns: 无。Raises: 无。
static void PumpMessages()
{
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
    {
        BOOL handled{};
        if (inputIsland) inputIsland->PreTranslateMessage(&message, &handled);
        if (handled) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

// 检查实际视觉树中的文字，避免仅验证节点数据却漏掉显示类型名的问题。
// Args: root: 已加载控件；expected: 预期显示文字。Returns: 是否找到文字。Raises: WinRT 控件错误。
static bool HasRenderedText(const winrt::Windows::UI::Xaml::DependencyObject& root, const winrt::hstring& expected)
{
    if (!root) return false;
    using winrt::Windows::UI::Xaml::Media::VisualTreeHelper;
    if (const auto text = root.try_as<winrt::Windows::UI::Xaml::Controls::TextBlock>())
        if (text.Text() == expected) return true;
    for (int i = 0; i < VisualTreeHelper::GetChildrenCount(root); ++i)
        if (HasRenderedText(VisualTreeHelper::GetChild(root, i), expected)) return true;
    return false;
}

// 使用实际 WinUI 运行库验证选中树的重建；不创建终端，不读取项目登记。
// Args: --unsafe: 使用原始错误顺序验证崩溃信号。Returns: 成功为零；断言或初始化错误为非零。
int main(int argc, char** argv)
{
    using namespace winrt;
    using namespace Windows::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;
    const auto unsafe = argc > 1 && std::strcmp(argv[1], "--unsafe") == 0;
    const auto legacyPresenter = argc > 1 && std::strcmp(argv[1], "--legacy-presenter") == 0;
    try
    {
        init_apartment(apartment_type::single_threaded);
        const auto app = get_activation_factory<winrt::TerminalApp::App>().ActivateInstance<winrt::TerminalApp::App>();
        Application::Current().Resources().MergedDictionaries().Append(XamlControlsResources());
        TreeView tree;
        tree.SelectionMode(TreeViewSelectionMode::Single);
        if (!unsafe)
        {
            agent_dock::InitializeDockTreeContent(tree);
            if (tree.SelectionMode() != TreeViewSelectionMode::None) { std::printf("AgentNeverNativeSelected=FAIL\n"); { std::printf("PresenterAssertion=20\n"); std::fflush(stdout); ExitProcess(20); } }
            tree.SelectionMode(TreeViewSelectionMode::Single);
            if (legacyPresenter)
                tree.ItemTemplate(Windows::UI::Xaml::Markup::XamlReader::Load(
                    LR"(<DataTemplate xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"><ContentPresenter Content="{Binding Content}" HorizontalAlignment="Stretch" /></DataTemplate>)")
                    .as<DataTemplate>());
            agent_dock::ResetDockTree(tree);
            agent_dock::SelectDockTreeNode(tree, nullptr);
            if (tree.SelectedNode() || tree.RootNodes().Size()) return 5;
            std::printf("ColdReset=PASS\n");
            std::fflush(stdout);
        }
        WNDCLASSW windowClass{};
        windowClass.lpfnWndProc = [](HWND hwnd, UINT message, WPARAM wp, LPARAM lp) -> LRESULT {
            if(message==WM_SHOWWINDOW)statusHost->SetVisible(wp!=0);
            if(message==WM_SYSCOMMAND && (wp & 0xfff0)==SC_KEYMENU){std::printf("UnexpectedSystemMenu\n");std::fflush(stdout);return 0;}
            return DefWindowProcW(hwnd,message,wp,lp);
        };
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.lpszClassName = L"AgentDockTreeSelectionRegression";
        RegisterClassW(&windowClass);
        const auto window = CreateWindowW(windowClass.lpszClassName, L"Agent Dock Tree Regression", WS_OVERLAPPEDWINDOW,
                                           0, 0, 640, 480, nullptr, nullptr, windowClass.hInstance, nullptr);
        if (!window) return 3;
        Windows::UI::Xaml::Hosting::DesktopWindowXamlSource island;
        const auto native = island.as<IDesktopWindowXamlSourceNative>();
        check_hresult(native->AttachToWindow(window));
        inputIsland = island.as<IDesktopWindowXamlSourceNative2>();
        HWND childWindow{};
        check_hresult(native->get_WindowHandle(&childWindow));
        SetWindowPos(childWindow, nullptr, 0, 0, 600, 400, SWP_SHOWWINDOW);
        island.Content(tree);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        tree.Width(580);
        tree.Height(380);
        tree.ApplyTemplate();
        tree.UpdateLayout();
        for (int i = 0; i < 20; ++i) { PumpMessages(); Sleep(10); }
        if (!tree.IsLoaded()) return 4;
        if (!unsafe && !legacyPresenter)
        {
            agent_dock::InitializeDockTreeContent(tree);
            agent_dock::DockSidebarPresenter presenter;
            const winrt::hstring labels[]{ L"项目甲 · 会话一", L"项目甲 · 会话二", L"项目乙 · 会话三" };
            for (int turn = 0; turn < 16; ++turn)
            {
                presenter.Begin();
                TreeViewNode recent;
                recent.Content(agent_dock::CreateDockFolderHeader(L"最近活跃会话", agent_dock::DockHeaderIcon::Chat));
                recent.IsExpanded(true);
                presenter.Stage(L"recent", recent);
                const auto first = turn % 2;
                const int order[]{ first, 1 - first, 2 };
                for (const auto index : order)
                {
                    TreeViewNode row;
                    auto title = get_activation_factory<winrt::TerminalApp::TabHeaderControl>().ActivateInstance<winrt::TerminalApp::TabHeaderControl>();
                    title.NavigationMode(true);
                    title.Title(labels[index]);
                    row.Content(title);
                    recent.Children().Append(row);
                    presenter.Stage(L"session/" + std::to_wstring(index), row);
                }
                TreeViewNode group, groupedSession;
                group.Content(agent_dock::CreateDockAgentHeader(
                    { L"codex", L"project", {}, {}, agent_dock::AgentKind::Codex }, true, [](auto, auto) {}));
                group.IsExpanded(true);
                groupedSession.Content(box_value(L"分组内会话"));
                group.Children().Append(groupedSession);
                presenter.Stage(L"agent", group);
                presenter.Stage(L"agent/session", groupedSession);
                presenter.Render(tree, { recent, group });
                const auto live = presenter.Resolve(recent);
                presenter.Select(live.Children().GetAt(0));
                tree.UpdateLayout();
                for (int wait = 0; wait < 4; ++wait) { PumpMessages(); Sleep(10); }
                float previousY = -1;
                for (uint32_t position = 0; position < 3; ++position)
                {
                    const auto row = live.Children().GetAt(position);
                    const auto container = tree.ContainerFromNode(row).try_as<FrameworkElement>();
                    if (!container || tree.NodeFromContainer(container.as<Microsoft::UI::Xaml::Controls::TreeViewItem>()) != row ||
                        !HasRenderedText(container, labels[order[position]]))
                    {
                        std::printf("RecentRowIdentity=FAIL Turn=%d Position=%u\n", turn, position);
                        std::fflush(stdout);
                        ExitProcess(206);
                    }
                    const auto y = container.TransformToVisual(tree).TransformPoint({ 0, 0 }).Y;
                    if (y <= previousY)
                    {
                        std::printf("RecentRowOrder=FAIL Turn=%d Position=%u\n", turn, position);
                        std::fflush(stdout);
                        ExitProcess(207);
                    }
                    previousY = y;
                }
            }
            presenter.Select(nullptr);
            agent_dock::ResetDockTree(tree);
            std::printf("RecentRowIdentityAndOrder=PASS\n");
            std::fflush(stdout);
        }
        if (!unsafe && !legacyPresenter) {
            auto statusHeader=get_activation_factory<winrt::TerminalApp::TabHeaderControl>().ActivateInstance<winrt::TerminalApp::TabHeaderControl>();
            statusHeader.NavigationMode(true);
            statusHeader.Title(L"状态布局");
            const auto layout=statusHeader.Content().as<Windows::UI::Xaml::Controls::Grid>();
            const auto left=layout.Children().GetAt(0).as<Windows::UI::Xaml::Controls::StackPanel>();
            agent_dock::SessionView view;view.name=L"状态布局";
            agent_dock::SetDockSessionHeader(statusHeader,view);
            const auto slot=left.Children().GetAt(0).as<Windows::UI::Xaml::Controls::Grid>();
            if(slot.Width()!=24){std::printf("SessionIconSlot24=FAIL Actual=%g\n",slot.Width());std::fflush(stdout);ExitProcess(51);}

        }

        if(!unsafe && !legacyPresenter)
        {
            using namespace Windows::UI::Xaml::Controls;
            StackPanel fixture;fixture.Width(400);
            fixture.Background(Media::SolidColorBrush(Windows::UI::Color{255,245,245,245}));
            {
                using namespace Windows::UI::Xaml::Automation;
                winrt::Microsoft::UI::Xaml::Controls::TreeView tree;
                using Node = winrt::Microsoft::UI::Xaml::Controls::TreeViewNode;
                agent_dock::DockSidebarPresenter presenter;
                Node candidate, child;
                const agent_dock::Client client{ L"codex", L"workspace", {}, {}, agent_dock::AgentKind::Codex };
                candidate.Content(agent_dock::CreateDockAgentHeader(client, true, [](auto, auto) {}));
                candidate.Children().Append(child);
                presenter.Stage(L"agent", candidate);
                presenter.Stage(L"session", child);
                presenter.Render(tree, { candidate });
                const auto node = presenter.Resolve(candidate);
                const auto row = node.Content().as<Grid>();
                fixture.Children().Append(row);
                island.Content(fixture);
                fixture.UpdateLayout();
                for (int attempt = 0; attempt < 10; ++attempt) { PumpMessages(); Sleep(10); }
                const auto toggle = row.Children().GetAt(3).as<Button>();
                if (Grid::GetColumn(row.Children().GetAt(1).as<FrameworkElement>()) != 1 || Grid::GetColumn(toggle) != 2) ExitProcess(208);
                const auto title = row.Children().GetAt(0).as<TextBlock>();
                const auto edit = row.Children().GetAt(1).as<HyperlinkButton>().Content().as<Viewbox>();
                const auto chat = row.Children().GetAt(2).as<Viewbox>();
                for (const auto& color : { Windows::UI::Colors::Black(), Windows::UI::Colors::White() })
                {
                    const Media::SolidColorBrush brush{ color };
                    title.Foreground(brush);
                    PumpMessages();
                    if (toggle.Content().as<FontIcon>().Foreground() != brush) ExitProcess(205);
                    for (const auto& icon : { chat, edit })
                        for (const auto& path : icon.Child().as<Canvas>().Children())
                            if (path.as<Shapes::Path>().Fill() != brush) ExitProcess(205);
                }
                std::printf("AgentHeaderIconsFollowTitleForeground=PASS\n");
                const auto peer = Peers::FrameworkElementAutomationPeer::CreatePeerForElement(toggle);
                const auto invoke = peer.GetPattern(Peers::PatternInterface::Invoke).as<Provider::IInvokeProvider>();
                if (toggle.Visibility() != Visibility::Visible || toggle.ActualWidth() < 27 || peer.GetName() != L"展开会话") ExitProcess(201);
                invoke.Invoke();
                for (int attempt = 0; attempt < 10; ++attempt) { PumpMessages(); Sleep(10); }
                if (!node.IsExpanded() || peer.GetName() != L"收起会话") ExitProcess(202);
                invoke.Invoke();
                for (int attempt = 0; attempt < 10; ++attempt) { PumpMessages(); Sleep(10); }
                if (node.IsExpanded() || peer.GetName() != L"展开会话") ExitProcess(203);
                node.Children().Clear();
                if (toggle.Visibility() != Visibility::Collapsed) ExitProcess(204);
                fixture.Children().Clear();
                std::printf("AlwaysVisibleAgentSessionToggle=PASS\n");
                std::fflush(stdout);
            }
            std::vector<winrt::TerminalApp::TabHeaderControl> headers;
            std::vector<Grid> icons;
            const agent_dock::InstancePhase phases[]={agent_dock::InstancePhase::Absent,agent_dock::InstancePhase::Opening,agent_dock::InstancePhase::Running,agent_dock::InstancePhase::Running,agent_dock::InstancePhase::Closing,agent_dock::InstancePhase::Failed};
            for(int i=0;i<6;++i){
                auto header=get_activation_factory<winrt::TerminalApp::TabHeaderControl>().ActivateInstance<winrt::TerminalApp::TabHeaderControl>();
                header.NavigationMode(true);header.Title(L"相同会话名称");header.Height(48);
                agent_dock::SessionView view;view.name=L"相同会话名称";view.key.appSessionId=L"stable-key";view.status.phase=phases[i];
                if(i==3)view.status.work=agent_dock::WorkPhase::Busy;
                if(i==5){view.status.pendingPersistence=true;view.operationError=agent_dock::OperationError{L"open_failed",L"host",L"原生终端启动失败",true};}
                if(i==5)view.sourceError=agent_dock::OperationError{L"failure",L"open",L"工作目录不存在",true};
                agent_dock::SetDockSessionHeader(header,view);
                auto left=header.Content().as<Grid>().Children().GetAt(0).as<StackPanel>();
                icons.push_back(left.Children().GetAt(0).as<Grid>());
                headers.push_back(header);fixture.Children().Append(header);
                if(view.key.appSessionId!=L"stable-key" || header.Title()!=view.name)ExitProcess(52);
            }
            island.Content(fixture);fixture.UpdateLayout();
            for(int n=0;n<30;++n){PumpMessages();Sleep(10);}
            double first=-1;
            for(int i=0;i<6;++i){
                const auto layout=headers[i].Content().as<Grid>();
                const auto title=layout.Children().GetAt(1).as<TextBlock>();
                const auto x=title.TransformToVisual(fixture).TransformPoint({0,0}).X;
                if(first<0)first=x;
                std::printf("SessionShape%d NameX=%g Slot=%g Shape=%g\n",i,x,icons[i].ActualWidth(),icons[i].Children().GetAt(0).as<Grid>().ActualWidth());
                if(x!=first || icons[i].ActualWidth()!=24 || icons[i].Children().GetAt(0).as<Grid>().ActualWidth()!=12)ExitProcess(53);
                const auto shape=icons[i].Children().GetAt(0).as<Grid>().Children().GetAt(0);
                if(i<4 && !shape.try_as<Shapes::Ellipse>())ExitProcess(54);
                if(i==0 && shape.as<Shapes::Ellipse>().Fill())ExitProcess(55);
                if(i==1 && shape.as<Shapes::Ellipse>().StrokeDashArray().GetAt(0)!=1)ExitProcess(56);
                if(i==2 && !shape.as<Shapes::Ellipse>().Fill())ExitProcess(57);
                if(i==3 && shape.as<Shapes::Ellipse>().StrokeDashArray().GetAt(0)!=3)ExitProcess(58);
                if(i==4 && !shape.try_as<Shapes::Rectangle>())ExitProcess(59);
                if(i==5 && (!shape.as<Shapes::Path>().Data() || std::wstring{Automation::AutomationProperties::GetName(icons[i])}.find(L"工作目录不存在")==std::wstring::npos))ExitProcess(60);
            }
            const auto errorTip=unbox_value<hstring>(ToolTipService::GetToolTip(icons[5]));
            if(std::wstring{errorTip}.find(L"原生终端启动失败")==std::wstring::npos || std::wstring{errorTip}.find(L"状态尚未保存")==std::wstring::npos)ExitProcess(74);
            bool enabled=true;
            agent_dock::SessionView busy;busy.status.phase=agent_dock::InstancePhase::Running;busy.status.work=agent_dock::WorkPhase::Busy;
            auto animated=agent_dock::CreateDockSessionIcon(busy,[&]{return enabled;},statusHost);fixture.Children().Append(animated);
            fixture.UpdateLayout();for(int n=0;n<30;++n){PumpMessages();Sleep(10);}
            auto transform=animated.Children().GetAt(0).as<Grid>().RenderTransform().as<Media::RotateTransform>();
            if(transform.Angle()==0)ExitProcess(61);
            ShowWindow(window,SW_HIDE);for(int n=0;n<15;++n){PumpMessages();Sleep(10);}
            if(transform.Angle()!=0)ExitProcess(67);
            if(auto state=statusHost->animations.front().lock();state->storyboard || state->settingsToken.value || state->rootToken.value)ExitProcess(75);
            ShowWindow(window,SW_SHOWNOACTIVATE);for(int n=0;n<15;++n){PumpMessages();Sleep(10);}
            if(transform.Angle()==0)ExitProcess(68);
            enabled=false;fixture.InvalidateArrange();fixture.UpdateLayout();PumpMessages();
            if(transform.Angle()!=0 || statusHost->animations.front().lock()->storyboard)ExitProcess(62);
            enabled=true;fixture.InvalidateArrange();fixture.UpdateLayout();for(int n=0;n<15;++n){PumpMessages();Sleep(10);}
            if(transform.Angle()==0)ExitProcess(63);
            animated.Visibility(Visibility::Collapsed);fixture.UpdateLayout();PumpMessages();if(transform.Angle()!=0)ExitProcess(64);
            animated.Visibility(Visibility::Visible);fixture.UpdateLayout();for(int n=0;n<15;++n){PumpMessages();Sleep(10);}
            fixture.Children().RemoveAtEnd();fixture.UpdateLayout();PumpMessages();if(transform.Angle()!=0)ExitProcess(65);
            ScrollViewer viewport;viewport.Height(24);StackPanel scrollContent;Border spacer;spacer.Height(48);
            scrollContent.Children().Append(spacer);scrollContent.Children().Append(animated);viewport.Content(scrollContent);fixture.Children().Append(viewport);
            fixture.UpdateLayout();for(int n=0;n<15;++n){PumpMessages();Sleep(10);}
            if(transform.Angle()!=0)ExitProcess(76);
            viewport.ChangeView(nullptr,48.0,nullptr,true);for(int n=0;n<15;++n){PumpMessages();Sleep(10);}
            if(transform.Angle()==0)ExitProcess(77);
            fixture.Children().RemoveAtEnd();scrollContent.Children().Clear();viewport.Content(nullptr);PumpMessages();
            auto weakAnimated=winrt::make_weak(animated);animated=nullptr;
            statusHost->SetVisible(true);if(!statusHost->animations.empty() || weakAnimated.get())ExitProcess(69);
            winrt::Microsoft::UI::Xaml::Controls::TreeViewNode selectedInactive;selectedInactive.Content(headers[0]);
            agent_dock::DockSidebarPresenter iconPresenter;iconPresenter.Select(selectedInactive);
            if(icons[0].Children().GetAt(0).as<Grid>().Children().GetAt(0).as<Shapes::Ellipse>().Fill() || !icons[2].Children().GetAt(0).as<Grid>().Children().GetAt(0).as<Shapes::Ellipse>().Fill())ExitProcess(70);
            if(Automation::AutomationProperties::GetItemStatus(headers[0])!=L"已选中" || !Automation::AutomationProperties::GetItemStatus(headers[2]).empty())ExitProcess(71);
            Media::Imaging::RenderTargetBitmap bitmap;
            auto rendering=bitmap.RenderAsync(fixture);while(rendering.Status()==Windows::Foundation::AsyncStatus::Started){PumpMessages();Sleep(10);}rendering.GetResults();
            auto pixels=bitmap.GetPixelsAsync();while(pixels.Status()==Windows::Foundation::AsyncStatus::Started){PumpMessages();Sleep(10);}
            auto buffer=pixels.GetResults();std::vector<uint8_t> bytes(buffer.Length());Windows::Storage::Streams::DataReader::FromBuffer(buffer).ReadBytes(bytes);
            BITMAPFILEHEADER file{};BITMAPINFOHEADER info{};file.bfType=0x4d42;file.bfOffBits=sizeof(file)+sizeof(info);file.bfSize=file.bfOffBits+static_cast<DWORD>(bytes.size());info.biSize=sizeof(info);info.biWidth=bitmap.PixelWidth();info.biHeight=-bitmap.PixelHeight();info.biPlanes=1;info.biBitCount=32;info.biCompression=BI_RGB;
            std::ofstream out("obj/task13-sidebar.bmp",std::ios::binary);out.write(reinterpret_cast<char*>(&file),sizeof(file));out.write(reinterpret_cast<char*>(&info),sizeof(info));out.write(reinterpret_cast<char*>(bytes.data()),bytes.size());out.close();
            fixture.RequestedTheme(ElementTheme::Dark);fixture.UpdateLayout();PumpMessages();
            if(icons[2].Children().GetAt(0).as<Grid>().Children().GetAt(0).as<Shapes::Ellipse>().Fill()==nullptr)ExitProcess(66);
            auto selectedLayout=headers[0].Content().as<Grid>();
            if(!selectedLayout.Background() || selectedLayout.Children().GetAt(selectedLayout.Children().Size()-1).as<Border>().Width()!=2)ExitProcess(72);
            const auto contrast=icons[2].Resources().ThemeDictionaries().Lookup(box_value(L"HighContrast")).as<ResourceDictionary>();
            icons[2].Resources().ThemeDictionaries().Remove(box_value(L"HighContrast"));
            icons[2].Resources().ThemeDictionaries().Insert(box_value(L"Light"),contrast);
            icons[2].RequestedTheme(ElementTheme::Light);fixture.UpdateLayout();PumpMessages();
            const auto highContrastColor=icons[2].Children().GetAt(0).as<Grid>().Children().GetAt(0).as<Shapes::Ellipse>().Fill().as<Media::SolidColorBrush>().Color();
            const auto systemText=Windows::UI::ViewManagement::UISettings{}.UIElementColor(Windows::UI::ViewManagement::UIElementType::WindowText);
            if(highContrastColor!=systemText)ExitProcess(73);
            std::printf("SelectionVisualIndependent=PASS RecyclingWeakReferencesReleased=PASS HighContrastDictionarySystemColor=PASS\n");
            std::printf("SessionSixShapes=PASS StableNameX=PASS ErrorAutomation=PASS AnimationVisibleReducedUnloaded=PASS ThemeDark=PASS\n");
            island.Content(tree);tree.UpdateLayout();for(int n=0;n<20;++n){PumpMessages();Sleep(10);}
        }
        std::printf("Loaded=1 Unsafe=%d\n", unsafe);
        std::fflush(stdout);
        for (int i = 0; i < 500; ++i)
        {
            if (unsafe) tree.RootNodes().Clear();
            else agent_dock::ResetDockTree(tree);
            if (!unsafe && (tree.SelectedNode() || tree.RootNodes().Size())) return 5;
            if (!unsafe && i % 2 == 1)
            {
                TreeViewNode terminals;
                terminals.Content(box_value(L"终端"));
                tree.RootNodes().Append(terminals);
            }
            TreeViewNode root;
            const auto invoked = std::make_shared<int>(0);
            const auto correctTarget = std::make_shared<bool>(true);
            const auto kind = i % 2 == 0 ? agent_dock::AgentKind::Codex : agent_dock::AgentKind::ClaudeCode;
            const agent_dock::Client source{L"agent-codex", L"source-project", {}, {}, kind};
            const auto header = agent_dock::CreateDockAgentHeader(source, true, [target = make_weak(root), invoked, correctTarget](std::wstring workspaceId, std::wstring clientId) {
                if (workspaceId != L"source-project" || clientId != L"agent-codex") { *correctTarget = false; return; }
                if (const auto parent = target.get())
                {
                    TreeViewNode added;
                    added.Content(box_value(L"新建会话"));
                    parent.Children().Append(added);
                    ++*invoked;
                }
            });
            const auto agentLabel = header.Children().GetAt(0).as<Windows::UI::Xaml::Controls::TextBlock>();
            const auto add = header.Children().GetAt(1).as<Windows::UI::Xaml::Controls::HyperlinkButton>();
            root.Content(header);
            root.IsExpanded(true);
            TreeViewNode child;
            Windows::UI::Xaml::Controls::TextBlock label;
            label.Text(L"新建会话");
            child.Content(label);
            root.Children().Append(child);
            tree.RootNodes().Append(root);
            if (!unsafe)
            {
                TreeViewNode others;
                others.Content(box_value(L"其他终端"));
                tree.RootNodes().Append(others);
            }
            if (unsafe) tree.SelectedNode(child);
            else
            {
                agent_dock::SelectDockTreeNode(tree, child);
                agent_dock::SelectDockTreeNode(tree, child);
                if (tree.SelectedNode() != child) return 6;
                if (i % 7 == 0)
                {
                    agent_dock::SelectDockTreeNode(tree, nullptr);
                    if (tree.SelectedNode()) return 7;
                    agent_dock::SelectDockTreeNode(tree, child);
                }
            }
            if (unsafe || i % 100 == 0) { std::printf("Selected=%d\n", i); std::fflush(stdout); }
            PumpMessages();
            if (!unsafe)
            {
                tree.UpdateLayout();
                PumpMessages();
                if (i < 5)
                    for (int attempt = 0; attempt < 10; ++attempt) { PumpMessages(); Sleep(10); }
                const auto agentContainer = tree.ContainerFromNode(root);
                const auto sessionContainer = tree.ContainerFromNode(child);
                if (!agentContainer || !HasRenderedText(agentContainer, agent_dock::DockAgentName(kind)) ||
                    !sessionContainer || !HasRenderedText(sessionContainer, L"新建会话"))
                {
                    std::printf("RecycledLabels=FAIL Iteration=%d\n", i);
                    std::printf("AgentContainer=%d AgentLabel=%d SessionContainer=%d SessionLabel=%d\n",
                        static_cast<bool>(agentContainer), agentContainer && HasRenderedText(agentContainer, agent_dock::DockAgentName(kind)),
                        static_cast<bool>(sessionContainer), sessionContainer && HasRenderedText(sessionContainer, L"新建会话"));
                    if (agentContainer) std::printf("AgentShowsTerminal=%d AgentShowsOther=%d\n", HasRenderedText(agentContainer, L"终端"), HasRenderedText(agentContainer, L"其他终端"));
                    std::fflush(stdout);
                    return 12;
                }
            }
            if (!unsafe && i == 0)
            {
                tree.UpdateLayout();
                for (int attempt = 0; attempt < 10; ++attempt) { PumpMessages(); Sleep(10); }
                if (!HasRenderedText(tree, L"Codex") || !HasRenderedText(tree, L"新建会话"))
                {
                    std::printf("RenderedLabels=FAIL\n");
                    std::fflush(stdout);
                    return 8;
                }
                std::printf("RenderedLabels=PASS\n");
                const auto agentX = agentLabel.TransformToVisual(tree).TransformPoint({0, 0}).X;
                const auto sessionX = label.TransformToVisual(tree).TransformPoint({0, 0}).X;
                const auto plusRight = add.TransformToVisual(tree).TransformPoint({0, 0}).X + add.ActualWidth();
                std::printf("AgentX=%.1f SessionX=%.1f PlusRight=%.1f TreeWidth=%.1f\n", agentX, sessionX, plusRight, tree.ActualWidth());
                if (std::abs(sessionX-agentX)>1 || plusRight < tree.ActualWidth() - 40)
                {
                    std::printf("AgentRowLayout=FAIL\n");
                    std::fflush(stdout);
                    return 9;
                }
                std::printf("AgentRowLayout=PASS\n");
                const auto chevronOf=[&](const TreeViewNode& node){
                    const auto container=tree.ContainerFromNode(node);
                    return Windows::UI::Xaml::Media::VisualTreeHelper::GetChild(container,0).as<FrameworkElement>().FindName(L"ExpandCollapseChevron").as<Windows::UI::Xaml::Controls::Grid>();
                };
                const auto originalContainer=tree.ContainerFromNode(root);
                const auto originalChevron=chevronOf(root);
                const auto nativeChild=originalChevron.Children().GetAt(0);
                root.Content(box_value(L"其他终端"));tree.UpdateLayout();PumpMessages();tree.UpdateLayout();
                if(tree.ContainerFromNode(root)!=originalContainer || originalChevron.Opacity()!=1 || originalChevron.Width()==0 || originalChevron.Children().GetAt(0)!=nativeChild)return 54;
                root.Content(header);root.Children().Clear();tree.UpdateLayout();PumpMessages();tree.UpdateLayout();
                if(originalChevron.Opacity()!=0 || header.Children().GetAt(2).as<Windows::UI::Xaml::Controls::Viewbox>().Visibility()!=Visibility::Visible)return 55;
                root.Children().Append(child);root.IsExpanded(true);tree.UpdateLayout();PumpMessages();tree.UpdateLayout();
                const auto childContainer=tree.ContainerFromNode(child);
                child.Content(agent_dock::CreateDockAgentHeader(source,true,[](auto,auto){}));tree.UpdateLayout();PumpMessages();tree.UpdateLayout();
                if(chevronOf(child).Opacity()!=0)return 56;
                child.Content(label);tree.UpdateLayout();PumpMessages();tree.UpdateLayout();
                if(tree.ContainerFromNode(child)!=childContainer || chevronOf(child).Opacity()!=0 || std::abs(label.TransformToVisual(tree).TransformPoint({0,0}).X-sessionX)>0.5)return 57;
                std::printf("SameContainerAgentNativeRootAndLeafKinds=PASS EmptyAgentFolder=PASS NativeGlyphIdentityPreserved=PASS\n");

                TreeViewNode sibling;
                sibling.Content(box_value(L"Claude Code"));
                TreeViewNode siblingSession;
                siblingSession.Content(box_value(L"其他会话"));
                sibling.Children().Append(siblingSession);
                sibling.IsExpanded(true);
                tree.RootNodes().Append(sibling);
                agent_dock::SelectDockTreeNode(tree, siblingSession);
                const auto peer = Windows::UI::Xaml::Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(add);
                peer.GetPattern(Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke)
                    .as<Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();
                for (int attempt = 0; attempt < 10 && *invoked == 0; ++attempt) { PumpMessages(); Sleep(10); }
                if (!*correctTarget || *invoked != 1 || root.Children().Size() != 2 || sibling.Children().Size() != 1 || root.Children().GetAt(1).Parent() != root)
                    return 10;
                agent_dock::SelectDockTreeNode(tree, root.Children().GetAt(1));
                if (tree.SelectedNode().Parent() != root) return 11;
                std::printf("AgentAddOwnership=PASS\n");
            }
            Sleep(1);
        }
        std::printf("PASS Rebuilds=500 RecycledAgentAndSessionLabels=500\n");
        if (!unsafe && !legacyPresenter)
        {
            agent_dock::ResetDockTree(tree);
            agent_dock::InitializeDockTreeContent(tree);
            agent_dock::DockSidebarPresenter presenter;
            TreeViewNode agent{nullptr}, session{nullptr};
            int toggles=0, activates=0, creates=0, contexts=0;
            bool fixedSource=true;
            tree.ItemInvoked([&](auto&&, auto&& args) {
                const auto node=args.InvokedItem().template try_as<TreeViewNode>();
                if(node==agent){++toggles;presenter.ToggleAgent(node);}else ++activates;
            });
            
            agent_dock::ConfigureDockAgentKeyboard(tree,[&](const auto& node){return node==agent;});
            tree.ContextRequested([&](auto&&,auto&& args){++contexts;args.Handled(true);});
            for(int repeat=0;repeat<500;++repeat)
            {
                presenter.Begin();
                std::vector<TreeViewNode> roots;
                for(int group=0;group<4;++group)
                {
                    const auto key=std::to_wstring(group);
                    TreeViewNode root, child;
                    root.IsExpanded(true);
                    if(group==1 || group==2)
                    {
                        const agent_dock::Client client{L"same-agent",group==1?L"project-A":L"project-B",{},{},group==1?agent_dock::AgentKind::Codex:agent_dock::AgentKind::ClaudeCode};
                        const auto header=agent_dock::CreateDockAgentHeader(client,true,[&,expected=client.workspaceId](auto workspace,auto id){++creates;fixedSource &= workspace==expected && id==L"same-agent";});
                        header.ContextRequested([&](auto&&,auto&& args){++contexts;args.Handled(true);});
                        root.Content(header);
                    }
                    else root.Content(box_value(group==0?L"终端":L"其他终端"));
                    Windows::UI::Xaml::Controls::ContentControl label;
                    label.Content(box_value(L"会话"+key+L" · "+std::to_wstring(repeat)));
                    child.Content(label);
                    root.Children().Append(child);
                    presenter.Stage(key,root);presenter.Stage(key+L"/session",child);roots.push_back(root);
                }
                presenter.Render(tree,roots);
                const auto prior=agent;
                agent=presenter.Resolve(roots[1]);session=presenter.Resolve(roots[1].Children().GetAt(0));
                presenter.Select(session);
                if(prior && prior!=agent){ std::printf("PresenterAssertion=21\n"); std::fflush(stdout); ExitProcess(21); }
                if(repeat && agent.IsExpanded()){ std::printf("PresenterAssertion=22\n"); std::fflush(stdout); ExitProcess(22); }
                if(presenter.SelectedNode()!=session || tree.SelectedNode()){ std::printf("PresenterAssertion=23\n"); std::fflush(stdout); ExitProcess(23); }
                agent.IsExpanded(true);
                tree.UpdateLayout();PumpMessages();
                for(int group=0;group<4;++group)
                {
                    const auto root=presenter.Resolve(roots[group]);
                    const auto child=root.Children().GetAt(0);
                    if(child.Parent()!=root || !HasRenderedText(tree.ContainerFromNode(child),hstring{L"会话"+std::to_wstring(group)+L" · "+std::to_wstring(repeat)})){ std::printf("PresenterAssertion=24\n"); std::fflush(stdout); ExitProcess(24); }
                }
                if(repeat==499)
                {
                    const auto header=agent.Content().as<Windows::UI::Xaml::Controls::Grid>();
                    const auto add=header.Children().GetAt(1).as<Windows::UI::Xaml::Controls::HyperlinkButton>();
                    const auto peer=Windows::UI::Xaml::Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(add);
                    peer.GetPattern(Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke).as<Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();
                    for(int attempt=0;attempt<10;++attempt){PumpMessages();Sleep(10);}
                    if(creates!=1 || !fixedSource || toggles || activates || !agent.IsExpanded()){ std::printf("PresenterAssertion=25\n"); std::fflush(stdout); ExitProcess(25); }
                    if(header.Children().Size()!=4 || header.ColumnDefinitions().Size()!=3)ExitProcess(47);
                    const auto item=tree.ContainerFromNode(agent).as<Windows::UI::Xaml::Controls::Control>();
                    const bool ownMessage=GetAncestor(GetForegroundWindow(),GA_ROOT)!=window;
                    std::printf("InputMode=%s\n",ownMessage?"OwnMessage (nonphysical)":"Physical");
                    if(!ownMessage)SetFocus(childWindow);item.Focus(FocusState::Keyboard);
                    
                    const auto key=[&](WORD value){if(ownMessage){if(!OwnWindowKey(childWindow,inputIsland.get(),value)){ExitProcess(40);}for(int wait=0;wait<10;++wait){PumpMessages();Sleep(5);}return;}if(GetAncestor(GetForegroundWindow(),GA_ROOT)!=window || !Windows::UI::Xaml::Input::FocusManager::GetFocusedElement(tree.XamlRoot())) {std::printf("InputOwnership=FAIL\n");ExitProcess(40);}INPUT inputs[2]{};inputs[0].type=INPUT_KEYBOARD;inputs[0].ki.wVk=value;inputs[1]=inputs[0];inputs[1].ki.dwFlags=KEYEVENTF_KEYUP;SendInput(2,inputs,sizeof(INPUT));for(int wait=0;wait<10;++wait){PumpMessages();Sleep(5);}};
                    key(VK_LEFT);
                    if(agent.IsExpanded()) {std::printf("AgentKeyboard=FAIL Left\n");{ std::printf("PresenterAssertion=26\n"); std::fflush(stdout); ExitProcess(26); }}
                    key(VK_RIGHT);if(!agent.IsExpanded()){ std::printf("PresenterAssertion=27\n"); std::fflush(stdout); ExitProcess(27); }
                    key(VK_RETURN);if(agent.IsExpanded()){std::printf("EnterFailed Toggles=%d Activates=%d FocusIsItem=%d\n",toggles,activates,Windows::UI::Xaml::Input::FocusManager::GetFocusedElement(tree.XamlRoot())==item);{ std::printf("PresenterAssertion=28\n"); std::fflush(stdout); ExitProcess(28); }}
                    key(VK_SPACE);if(!agent.IsExpanded()){ std::printf("PresenterAssertion=29\n"); std::fflush(stdout); ExitProcess(29); }
                    if(activates || tree.SelectedNode() || presenter.SelectedNode()!=session){ std::printf("PresenterAssertion=30\n"); std::fflush(stdout); ExitProcess(30); }
                    const auto pointer=[&](const FrameworkElement& element, bool right=false) {
                        if(!ownMessage && GetAncestor(GetForegroundWindow(),GA_ROOT)!=window){std::printf("PointerOwnership=FAIL\n");ExitProcess(41);}
                        const auto point=element.TransformToVisual(tree).TransformPoint({static_cast<float>(element.ActualWidth()/2),static_cast<float>(element.ActualHeight()/2)});
                        if(ownMessage){std::printf("PointerEquivalent=UIAutomation (nonpointer)\n");if(right){item.Focus(FocusState::Keyboard);if(!OwnWindowKey(childWindow,inputIsland.get(),VK_F10,true))ExitProcess(41);}else{auto target=element.try_as<Windows::UI::Xaml::Controls::Primitives::ButtonBase>()?element:item.as<FrameworkElement>();auto automation=Windows::UI::Xaml::Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(target);automation.GetPattern(Windows::UI::Xaml::Automation::Peers::PatternInterface::Invoke).as<Windows::UI::Xaml::Automation::Provider::IInvokeProvider>().Invoke();}for(int wait=0;wait<10;++wait){PumpMessages();Sleep(5);}return;}
                        POINT screen{static_cast<LONG>(point.X),static_cast<LONG>(point.Y)};ClientToScreen(childWindow,&screen);SetCursorPos(screen.x,screen.y);
                        INPUT inputs[2]{};inputs[0].type=INPUT_MOUSE;inputs[0].mi.dwFlags=right?MOUSEEVENTF_RIGHTDOWN:MOUSEEVENTF_LEFTDOWN;inputs[1]=inputs[0];inputs[1].mi.dwFlags=right?MOUSEEVENTF_RIGHTUP:MOUSEEVENTF_LEFTUP;
                        SendInput(2,inputs,sizeof(INPUT));for(int wait=0;wait<10;++wait){PumpMessages();Sleep(5);}
                    };
                    std::printf("HeaderPointerStart\n");std::fflush(stdout);
                    pointer(header.Children().GetAt(0).as<FrameworkElement>());
                    if(agent.IsExpanded() || toggles!=1 || activates){ std::printf("PresenterAssertion=32\n"); std::fflush(stdout); ExitProcess(32); }
                    std::printf("PlusPointerStart\n");std::fflush(stdout);
                    pointer(add);
                    if(agent.IsExpanded() || creates!=2 || toggles!=1 || activates || !fixedSource){ std::printf("PresenterAssertion=33\n"); std::fflush(stdout); ExitProcess(33); }
                    std::printf("RightPointerStart\n");std::fflush(stdout);
                    add.Focus(FocusState::Keyboard);key(VK_RETURN);key(VK_SPACE);
                    if(creates!=4 || toggles!=1 || activates || agent.IsExpanded())ExitProcess(45);
                    pointer(header.Children().GetAt(0).as<FrameworkElement>(),true);
                    if(contexts!=1 || toggles!=1 || activates || agent.IsExpanded()){ std::printf("PresenterAssertion=34\n"); std::fflush(stdout); ExitProcess(34); }
                    item.Focus(FocusState::Keyboard);
                    if((!ownMessage && GetAncestor(GetForegroundWindow(),GA_ROOT)!=window) || Windows::UI::Xaml::Input::FocusManager::GetFocusedElement(tree.XamlRoot())!=item)ExitProcess(42);
                    std::printf("ShiftF10Start\n");std::fflush(stdout);
                    if(ownMessage){if(!OwnWindowKey(childWindow,inputIsland.get(),VK_F10,true))ExitProcess(42);for(int wait=0;wait<10;++wait){PumpMessages();Sleep(5);}}else {INPUT menuKeys[4]{};for(auto& input:menuKeys)input.type=INPUT_KEYBOARD;menuKeys[0].ki.wVk=VK_SHIFT;menuKeys[1].ki.wVk=VK_F10;menuKeys[2]=menuKeys[1];menuKeys[2].ki.dwFlags=KEYEVENTF_KEYUP;menuKeys[3]=menuKeys[0];menuKeys[3].ki.dwFlags=KEYEVENTF_KEYUP;SendInput(4,menuKeys,sizeof(INPUT));for(int wait=0;wait<10;++wait){PumpMessages();Sleep(5);}
                    }
                    if(contexts!=2 || toggles!=1 || activates){std::printf("ContextCounts Context=%d Toggle=%d Activate=%d\n",contexts,toggles,activates); std::printf("PresenterAssertion=35\n"); std::fflush(stdout); ExitProcess(35); }
                    std::printf("ArrowNavigationStart\n");std::fflush(stdout);
                    key(VK_DOWN);key(VK_UP);
                    if(activates || presenter.SelectedNode()!=session || tree.SelectedNode()){ std::printf("PresenterAssertion=36\n"); std::fflush(stdout); ExitProcess(36); }
                    // 相同 kind 和 agent id、不同项目，物理加号仍携带其固定来源。
                    TreeViewNode secondProject;
                    const agent_dock::Client secondClient{L"same-agent",L"project-B",{},{},agent_dock::AgentKind::Codex};
                    const auto secondHeader=agent_dock::CreateDockAgentHeader(secondClient,true,[&](auto workspace,auto id){++creates;fixedSource &= workspace==L"project-B" && id==L"same-agent";});
                    secondProject.Content(secondHeader);presenter.Stage(L"extra-B",secondProject);roots.push_back(secondProject);presenter.Render(tree,roots);tree.UpdateLayout();PumpMessages();
                    pointer(secondHeader.Children().GetAt(1).as<FrameworkElement>());
                    if(creates!=5 || !fixedSource || toggles!=1 || activates || presenter.SelectedNode()!=session)ExitProcess(46);
                    roots.pop_back();presenter.Begin();
                    for(int group=0;group<4;++group){const auto key=std::to_wstring(group);presenter.Stage(key,roots[group]);presenter.Stage(key+L"/session",roots[group].Children().GetAt(0));}
                    presenter.Render(tree,roots);tree.UpdateLayout();PumpMessages();
                    if(presenter.SelectedNode()!=session || tree.SelectedNode() || Windows::UI::Xaml::Input::FocusManager::GetFocusedElement(tree.XamlRoot())==secondHeader.Children().GetAt(1))ExitProcess(47);
                    presenter.Render(tree,roots);tree.UpdateLayout();PumpMessages();
                    std::printf("PresenterRemoveFocusedAgent=PASS\n");
                    std::printf("SameKindCrossProjectPlus=PASS\n");
                    const auto other=presenter.Resolve(roots[2]);other.IsExpanded(false);
                    presenter.Select(other.Children().GetAt(0));
                    if(!other.IsExpanded())ExitProcess(43);
                    presenter.Select(session);
                    if(!agent.IsExpanded() || Windows::UI::Xaml::Automation::AutomationProperties::GetItemStatus(session.Content().as<DependencyObject>())!=L"已选中")ExitProcess(44);
                    std::printf("ExplicitSelectionReveal=PASS AccessibleBusinessSelection=PASS\n");
                    agent.IsExpanded(true);
                    std::printf("AgentKeyboard=PASS HeaderSingleToggle=PASS PlusFixedSource=PASS ContextAndShiftF10=PASS NoNativeSelection=PASS\n");
                }
                presenter.ToggleAgent(agent);
                if(agent.IsExpanded() || presenter.SelectedNode()!=session){ std::printf("PresenterAssertion=31\n"); std::fflush(stdout); ExitProcess(31); }
            }
            std::printf("PASS PresenterNone=500 MixedLabelsAndParents=2000 CollapsePreserved=500\n");
            // 实际 WinUI 扁平集合：展开根重排、最后子项和最后根删除，再恢复原展开偏好。
            const auto renderRemoval=[&](const std::vector<int>& order,int count) {
                std::printf("RemovalCase Roots=%zu Children=%d First=%d\n",order.size(),count,order.empty()?-1:order.front());std::fflush(stdout);presenter.Begin();std::vector<TreeViewNode> desired;
                for(const auto group:order){TreeViewNode root;root.Content(box_value(L"remove-"+std::to_wstring(group)));root.IsExpanded(true);const auto key=L"removal/"+std::to_wstring(group);presenter.Stage(key,root);
                    for(int childIndex=0;childIndex<count;++childIndex){TreeViewNode child;child.Content(box_value(L"child-"+std::to_wstring(childIndex)));root.Children().Append(child);presenter.Stage(key+L"/"+std::to_wstring(childIndex),child);}desired.push_back(root);}
                presenter.Render(tree,desired);for(uint32_t i=0;i<tree.RootNodes().Size();++i)if(tree.RootNodes().GetAt(i)!=presenter.Resolve(desired.at(i)))ExitProcess(82);tree.UpdateLayout();PumpMessages();
                if(tree.RootNodes().Size()!=order.size() || tree.SelectedNode())ExitProcess(80);
                for(const auto& root:tree.RootNodes())if((count>0 && !root.IsExpanded()) || root.Children().Size()!=static_cast<uint32_t>(count)){std::printf("RemovalState Name=%s Expanded=%d Children=%u\n",winrt::to_string(winrt::unbox_value_or<winrt::hstring>(root.Content(),L"grid")).c_str(),root.IsExpanded(),root.Children().Size());std::fflush(stdout);ExitProcess(81);}
            };
            renderRemoval({0,1,2},2);renderRemoval({2,0,1},2);renderRemoval({2,0},2);
            renderRemoval({2,0},0);renderRemoval({},0);renderRemoval({3},1);renderRemoval({},0);renderRemoval({3},1);
            std::printf("ExpandedRootReorderLastChildEmptyProjectRestore=PASS\n");
        }

        std::fflush(stdout);
        // 此进程只验证刷新路径，避免桌面 XAML 关闭顺序干扰测试结论。
        ExitProcess(0);
    }
    catch (const hresult_error& error)
    {
        std::fprintf(stderr, "InitializationOrControlError=%08x %ls\n", static_cast<unsigned>(error.code().value), error.message().c_str());
        return 2;
    }
}




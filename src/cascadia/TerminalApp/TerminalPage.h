// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <ThrottledFunc.h>
#include <atomic>
#include <set>

#include "TerminalPage.g.h"
#include "Tab.h"
#include "DockStore.h"
#include "DockSidebarPresenter.h"
#include "DockWorkbenchServices.h"
#include "DockPageTerminalBackend.h"
#include "DockPageTerminalOwnership.h"
#include "DockLayoutRestore.h"
#include "DockSessionActivity.h"
#include "DockSidebarRowKey.h"
#include "AppKeyBindings.h"
#include "AppCommandlineArgs.h"
#include "RenameWindowRequestedArgs.g.h"
#include "OpenWindowRequestedArgs.g.h"
#include "SummonWindowByIdRequestedArgs.g.h"
#include "RequestMoveContentArgs.g.h"
#include "LaunchPositionRequest.g.h"
#include "WindowListEntry.g.h"
#include "WindowListRequest.g.h"
#include "Toast.h"

#include "WindowsPackageManagerFactory.h"

#define DECLARE_ACTION_HANDLER(action) void _Handle##action(const IInspectable& sender, const Microsoft::Terminal::Settings::Model::ActionEventArgs& args);

namespace TerminalAppLocalTests
{
    class TabTests;
    class SettingsTests;
}

namespace Microsoft::Terminal::Core
{
    class ControlKeyStates;
}

namespace winrt::Microsoft::Terminal::Settings
{
    struct TerminalSettingsCreateResult;
}

namespace winrt::TerminalApp::implementation
{
    struct TerminalSettingsCache;

    inline constexpr uint32_t DefaultRowsToScroll{ 3 };

    enum StartupState : int
    {
        NotInitialized = 0,
        InStartup = 1,
        Initialized = 2
    };

    enum ScrollDirection : int
    {
        ScrollUp = 0,
        ScrollDown = 1
    };

    enum class ConfirmCloseDialogKind
    {
        Pane,
        Tab,
        MultiplePanes,
        MultipleTabs,
        Window,
        CloseAll
    };

    struct RenameWindowRequestedArgs : RenameWindowRequestedArgsT<RenameWindowRequestedArgs>
    {
        WINRT_PROPERTY(winrt::hstring, ProposedName);

    public:
        RenameWindowRequestedArgs(const winrt::hstring& name) :
            _ProposedName{ name } {};
    };

    struct OpenWindowRequestedArgs : OpenWindowRequestedArgsT<OpenWindowRequestedArgs>
    {
        WINRT_PROPERTY(winrt::hstring, Name);

    public:
        OpenWindowRequestedArgs(const winrt::hstring& name) :
            _Name{ name } {};
    };

    struct SummonWindowByIdRequestedArgs : SummonWindowByIdRequestedArgsT<SummonWindowByIdRequestedArgs>
    {
        WINRT_PROPERTY(uint64_t, WindowId);

    public:
        SummonWindowByIdRequestedArgs(uint64_t id) :
            _WindowId{ id } {};
    };

    struct RequestMoveContentArgs : RequestMoveContentArgsT<RequestMoveContentArgs>
    {
        WINRT_PROPERTY(winrt::hstring, Window);
        WINRT_PROPERTY(winrt::hstring, Content);
        WINRT_PROPERTY(uint32_t, TabIndex);
        WINRT_PROPERTY(Windows::Foundation::IReference<Windows::Foundation::Point>, WindowPosition);

    public:
        RequestMoveContentArgs(const winrt::hstring window, const winrt::hstring content, uint32_t tabIndex) :
            _Window{ window },
            _Content{ content },
            _TabIndex{ tabIndex } {};
    };

    struct LaunchPositionRequest : LaunchPositionRequestT<LaunchPositionRequest>
    {
        LaunchPositionRequest() = default;

        til::property<winrt::Microsoft::Terminal::Settings::Model::LaunchPosition> Position;
    };

    struct WindowListEntry : WindowListEntryT<WindowListEntry>
    {
        WindowListEntry() = default;

        til::property<uint64_t> Id;
        til::property<winrt::hstring> Name;
    };

    struct WindowListRequest : WindowListRequestT<WindowListRequest>
    {
        WindowListRequest() :
            _Entries{ winrt::single_threaded_vector<winrt::TerminalApp::WindowListEntry>() } {}

        winrt::Windows::Foundation::Collections::IVector<winrt::TerminalApp::WindowListEntry> Entries() const { return _Entries; }

    private:
        winrt::Windows::Foundation::Collections::IVector<winrt::TerminalApp::WindowListEntry> _Entries;
    };

    struct WinGetSearchParams
    {
        winrt::Microsoft::Management::Deployment::PackageMatchField Field;
        winrt::Microsoft::Management::Deployment::PackageFieldMatchOption MatchOption;
    };

    struct TerminalPage : TerminalPageT<TerminalPage>
    {
    public:
        std::function<void(winrt::Windows::UI::Xaml::ElementTheme)> DockThemeChanged;
        TerminalPage(TerminalApp::WindowProperties properties, const TerminalApp::ContentManager& manager);

        // This implements shobjidl's IInitializeWithWindow, but due to a XAML Compiler bug we cannot
        // put it in our inheritance graph. https://github.com/microsoft/microsoft-ui-xaml/issues/3331
        STDMETHODIMP Initialize(HWND hwnd);

        void SetSettings(Microsoft::Terminal::Settings::Model::CascadiaSettings settings, bool needRefreshUI);

        void Create();
        Windows::UI::Xaml::Automation::Peers::AutomationPeer OnCreateAutomationPeer();

        bool ShouldImmediatelyHandoffToElevated(const Microsoft::Terminal::Settings::Model::CascadiaSettings& settings) const;
        void HandoffToElevated(const Microsoft::Terminal::Settings::Model::CascadiaSettings& settings);

        hstring Title();

        void TitlebarClicked();
        void WindowVisibilityChanged(const bool showOrHide);

        float CalcSnappedDimension(const bool widthOrHeight, const float dimension) const;

        winrt::hstring ApplicationDisplayName();
        winrt::hstring ApplicationVersion();

        CommandPalette LoadCommandPalette();
        SuggestionsControl LoadSuggestionsUI();

        safe_void_coroutine RequestQuit();
        safe_void_coroutine CloseWindow();
        winrt::Microsoft::Terminal::Settings::Model::WindowLayout GetWindowLayout();
        void PersistState();
        std::vector<IPaneContent> Panes() const;

        void ToggleFocusMode();
        void ToggleFullscreen();
        void ToggleAlwaysOnTop();
        bool FocusMode() const;
        bool Fullscreen() const;
        bool AlwaysOnTop() const;
        bool ShowTabsFullscreen() const;
        void SetShowTabsFullscreen(bool newShowTabsFullscreen);
        void SetFullscreen(bool);
        void SetFocusMode(const bool inFocusMode);
        void Maximized(bool newMaximized);
        void RequestSetMaximized(bool newMaximized);

        void SetStartupActions(std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs> actions);
        // 启用普通启动的首页。Returns: 无。
        void SetDockHomeStartup() noexcept { _dockHomeStartup = true; }
        void SetStartupConnection(winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection connection);

        static std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs> ConvertExecuteCommandlineToActions(const Microsoft::Terminal::Settings::Model::ExecuteCommandlineArgs& args);

        winrt::TerminalApp::IDialogPresenter DialogPresenter() const;
        void DialogPresenter(winrt::TerminalApp::IDialogPresenter dialogPresenter);

        winrt::TerminalApp::TaskbarState TaskbarState() const;

        void IdentifyWindow();
        void ActionSaved(winrt::hstring input, winrt::hstring name, winrt::hstring keyChord);
        void ActionSaveFailed(winrt::hstring message);
        void ShowTerminalWorkingDirectory();

        safe_void_coroutine ProcessStartupActions(std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs> actions,
                                                  const winrt::hstring cwd = winrt::hstring{},
                                                  const winrt::hstring env = winrt::hstring{});
        safe_void_coroutine CreateTabFromConnection(winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection connection);

        TerminalApp::WindowProperties WindowProperties() const noexcept { return _WindowProperties; };

        bool CanDragDrop() const noexcept;
        bool IsRunningElevated() const noexcept;

        void OpenSettingsUI();
        void WindowActivated(const bool activated);
        bool FocusTab(const winrt::TerminalApp::Tab& tab);

        bool OnDirectKeyEvent(const uint32_t vkey, const uint8_t scanCode, const bool extended, const bool down);

        void AttachContent(Windows::Foundation::Collections::IVector<Microsoft::Terminal::Settings::Model::ActionAndArgs> args, uint32_t tabIndex);
        void SendContentToOther(winrt::TerminalApp::RequestReceiveContentArgs args);

        uint32_t NumberOfTabs() const;

        til::property_changed_event PropertyChanged;

        // -------------------------------- WinRT Events ---------------------------------
        til::typed_event<IInspectable, IInspectable> TitleChanged;
        til::typed_event<IInspectable, IInspectable> CloseWindowRequested;
        til::typed_event<IInspectable, winrt::Windows::UI::Xaml::UIElement> SetTitleBarContent;
        til::typed_event<IInspectable, IInspectable> FocusModeChanged;
        til::typed_event<IInspectable, IInspectable> FullscreenChanged;
        til::typed_event<IInspectable, IInspectable> ChangeMaximizeRequested;
        til::typed_event<IInspectable, IInspectable> AlwaysOnTopChanged;
        til::typed_event<IInspectable, IInspectable> RaiseVisualBell;
        til::typed_event<IInspectable, IInspectable> SetTaskbarProgress;
        til::typed_event<IInspectable, IInspectable> Initialized;
        til::typed_event<IInspectable, IInspectable> IdentifyWindowsRequested;
        til::typed_event<IInspectable, winrt::TerminalApp::RenameWindowRequestedArgs> RenameWindowRequested;
        til::typed_event<IInspectable, IInspectable> SummonWindowRequested;
        til::typed_event<IInspectable, winrt::TerminalApp::SummonWindowByIdRequestedArgs> SummonWindowByIdRequested;
        til::typed_event<IInspectable, winrt::TerminalApp::Tab> FocusTabRequested;
        til::typed_event<IInspectable, winrt::Microsoft::Terminal::Control::WindowSizeChangedEventArgs> WindowSizeChanged;

        til::typed_event<IInspectable, IInspectable> OpenSystemMenu;
        til::typed_event<IInspectable, IInspectable> QuitRequested;
        til::typed_event<IInspectable, winrt::Microsoft::Terminal::Control::ShowWindowArgs> ShowWindowChanged;
        til::typed_event<Windows::Foundation::IInspectable, Windows::Foundation::Collections::IVectorView<winrt::Microsoft::Terminal::Settings::Model::SettingsLoadWarnings>> ShowLoadWarningsDialog;

        til::typed_event<Windows::Foundation::IInspectable, winrt::TerminalApp::RequestMoveContentArgs> RequestMoveContent;
        til::typed_event<Windows::Foundation::IInspectable, winrt::TerminalApp::RequestReceiveContentArgs> RequestReceiveContent;

        til::typed_event<IInspectable, winrt::TerminalApp::LaunchPositionRequest> RequestLaunchPosition;
        til::typed_event<IInspectable, winrt::TerminalApp::WindowListRequest> RequestWindowList;
        til::typed_event<IInspectable, winrt::TerminalApp::OpenWindowRequestedArgs> RequestOpenWindow;
        til::typed_event<IInspectable, winrt::TerminalApp::WindowRequestedArgs> RequestNewWindow;

        WINRT_OBSERVABLE_PROPERTY(winrt::Windows::UI::Xaml::Media::Brush, TitlebarBrush, PropertyChanged.raise, nullptr);
        WINRT_OBSERVABLE_PROPERTY(winrt::Windows::UI::Xaml::Media::Brush, FrameBrush, PropertyChanged.raise, nullptr);

        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, SavedActionName, PropertyChanged.raise, L"");
        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, SavedActionKeyChord, PropertyChanged.raise, L"");
        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, SavedActionCommandLine, PropertyChanged.raise, L"");

    private:
        std::wstring _dockActiveWorkspace;
        struct DockSearchResult
        {
            Windows::Foundation::IInspectable item;
            std::wstring workspaceId;
            std::wstring sessionId;
        };
        std::vector<DockSearchResult> _dockSearchResults;
        std::wstring _dockSearchQuery;
        Windows::UI::Xaml::DispatcherTimer _dockCatalogTimer{ nullptr };
        std::atomic<bool> _dockCatalogScanning{ false };
        // 在后台扫描所有项目的原生会话，回到 UI 线程后验证身份并合并。
        // Returns: 异步完成。Raises: 无；失败保留现有登记并显示状态。
        safe_void_coroutine _DockRefreshNativeSessions();
        // 检测更新，或下载便携版更新并在确认后请求退出。
        // Args: check、force 为操作按钮，status 为状态文本，download 选择下载，proxy 为代理地址。
        fire_and_forget _RunDockUpdate(Windows::UI::Xaml::Controls::Button check,
                                     Windows::UI::Xaml::Controls::Button force,
                                     Windows::UI::Xaml::Controls::TextBlock status,
                                     bool download,
                                     std::wstring proxy);
        // 按用户查询构建跨项目搜索候选。Args: query: 搜索文本。Returns: 无。Raises: 错误显示在侧栏。
        void _DockUpdateSearch(std::wstring query);
        // 通过候选对象身份定位项目和会话。Args: suggestion: 选中项，空值使用当前查询首项。
        // Returns: 无。Raises: 错误显示在侧栏。
        void _DockNavigateSearch(const Windows::Foundation::IInspectable& suggestion);
        winrt::weak_ref<winrt::TerminalApp::Tab> _dockLastSelectedTab;
        std::wstring _dockLastSelectedSession;
        // 同步原生标签到侧栏；仅实际切换标签时跟随所属项目。
        // Args: tab: 当前标签；followWorkspace: 原生选择事件；forceWorkspace: 显式重命名揭示所在项目。
        // Returns: 无。Raises: 不抛出；侧栏失败不阻断原生功能。
        // 显式重命名时揭示节点，展开祖先并滚动到编辑器。
        // Args: tab: 目标标签。Returns: 无。Raises: 不抛出，错误记录日志。
        bool _DockRevealNavigationHeader(const winrt::TerminalApp::Tab& tab) noexcept;
        // 按真实当前标签绘制选择及重命名头，不回报宿主或触发导航。
        // Args: tab 为本 Page 当前原生标签。Returns: 无。Raises: XAML 投影错误。
        void _DockPaintSelectedTab(const winrt::TerminalApp::Tab& tab);
        void _DockSyncSelectedTab(const winrt::TerminalApp::Tab& tab, bool followWorkspace, bool forceWorkspace = false) noexcept;
        // 跟踪本窗口右侧当前展示的启动请求。Args: command 为请求。Raises: 提交或 XAML 错误。
        void _DockLaunchSession(agent_dock::SessionCommand command, std::wstring openingTitle = {});
        void _DockRestartSession(agent_dock::SessionKey key, bool hasNativeId);
        // 关闭本窗口加载视图并恢复终端输入。Returns: 无。Raises: XAML 错误。
        void _DockDismissSessionOpening();
        // 判断启动结果是否仍对应本窗口正在等待的会话。Args: operation 为宿主启动请求。Returns: 是否可交接焦点。
        bool _DockWantsSession(const agent_dock::OperationContext& operation) const;
        std::optional<agent_dock::SessionCommand> _dockPendingSession;
        bool _dockSessionOpeningFailed{};
        bool _dockOpeningInBackground{};
        std::vector<std::pair<winrt::weak_ref<winrt::TerminalApp::Tab>, winrt::event_token>> _dockTitleTokens;
        agent_dock::DockSidebarPresenter _dockSidebarPresenter;
        std::vector<std::pair<Microsoft::UI::Xaml::Controls::TreeViewNode, std::wstring>> _dockSessionNodes;
        std::vector<std::pair<Microsoft::UI::Xaml::Controls::TreeViewNode, agent_dock::SessionKey>> _dockRecentSessionNodes;
        std::vector<std::pair<Microsoft::UI::Xaml::Controls::TreeViewNode, std::wstring>> _dockAgentNodes;
        std::set<std::wstring> _dockExpandedSessionLists;
        std::wstring _dockMenuWorkspace;
        std::map<std::wstring, bool> _dockProjectExpansion;
        struct ProjectDrag
        {
            Windows::UI::Xaml::Input::Pointer pointer{ nullptr };
            Windows::Foundation::Point start{};
            std::wstring id;
            bool pinned{};
            bool moving{};
        };
        std::optional<ProjectDrag> _dockProjectDrag;
        // 绑定树上的鼠标捕获和取消操作。Args: 无。Returns: 无。Raises: XAML 错误。
        void _DockInitProjectDrag();
        // 定位同组项目的插入边界并更新指示线。Args: point 为树内坐标。Returns: 有效落点或空。Raises: XAML 错误。
        std::optional<agent_dock::WorkspaceMove> _DockProjectDropAt(Windows::Foundation::Point point);
        // 按松手位置提交排序或触发标题点击。Args: point 为树内坐标。Returns: 无。Raises: XAML 错误。
        void _DockFinishProjectDrag(Windows::Foundation::Point point);
        // 清理拖动指示并释放指针。Args: 无。Returns: 无。Raises: XAML 错误。
        void _DockCancelProjectDrag();
        // 激活会话对应的本窗口终端。Args: node: 用户调用的会话节点。
        void _DockSessionInvoked(const Microsoft::UI::Xaml::Controls::TreeViewNode& node);
        // 释放移出本窗口的终端绑定。Args: tab: 原生流程正在移除的标签。
        // 保存侧栏节点到当前窗口原生标签的运行时映射。
        std::vector<std::pair<Microsoft::UI::Xaml::Controls::TreeViewNode, winrt::TerminalApp::Tab>> _dockNativeNodes;
        // 弱引用排队刷新，关闭或调度失败不影响原生流程。Raises: 不抛出。
        void _QueueDockRefresh() noexcept;
        // 创建原生菜单标签。Args: title: 显示名称；tab: 可空的本窗口标签；state: 工作台状态。
        // Returns: 可访问的文本元素，右键菜单仍使用原生动作。
        Windows::UI::Xaml::FrameworkElement _DockTabLabel(const winrt::hstring& title, const winrt::TerminalApp::Tab& tab, const winrt::hstring& state = L"", bool followTabTitle = true);
        // 撤销标题订阅。Args: tab: 指定标签或空值。Returns: 无。Raises: 不抛出。
        void _DockClearTitleSubscriptions(const winrt::TerminalApp::Tab& tab = nullptr) noexcept;
        // 重绑内容。Args: 无。Returns: 无。Raises: 不抛出。
        void _DockRebindTabs() noexcept;
        // 获取一致快照。Args: 无。Returns: 模型副本或空。Raises: 内存分配错误。
        std::shared_ptr<const agent_dock::DockReadView> _DockSnapshot() const;
        // 提交固定意图，结果异步返回 UI。Args: command 为命令。Returns: 无。
        void _DockSubmit(agent_dock::SessionCommand command);
        // 三种导航共用的固定身份入口。Args: key 为会话身份。Returns: 无。
        void _DockActivate(agent_dock::SessionKey key, bool selectWorkspace = true, bool foreground = true);
        // 记录状态。Args: contentId: 内容；closed: 关闭状态。Returns: 无。Raises: 不抛出。
        void _DockContentState(uint64_t contentId, bool closed) noexcept;
        // 在确认后记录关闭树。Args: pane: 关闭树。Returns: 无。Raises: 不抛出。
        void _DockClosePane(const std::shared_ptr<Pane>& pane) noexcept;
        // 释放绑定。Args: tab: 标签。Returns: 无。Raises: 不抛出。
        void _DockForgetTab(const winrt::TerminalApp::Tab& tab) noexcept;
        // 注册本进程拖动凭证。Args: data: 数据包；tab: 活标签。Returns: 无。Raises: WinRT 错误。
        void _DockBeginDrag(const Windows::ApplicationModel::DataTransfer::DataPackage& data, const winrt::TerminalApp::Tab& tab);
        // 验证凭证。Args: data: 数据视图；request: 消费凭证。Returns: 来源窗口或空。Raises: 不抛出。
        std::optional<uint64_t> _DockValidateDrag(const Windows::ApplicationModel::DataTransfer::DataPackageView& data, bool request) noexcept;
        // 清理拖动暂存。Args: 无。Returns: 无。Raises: 不抛出。
        void _DockCompleteDrag() noexcept;
        // 注册放置目标。Args: target: 元素；tab: 插入位置或空。Returns: 无。Raises: WinRT 错误。
        void _DockDropTarget(const Windows::UI::Xaml::FrameworkElement& target, const winrt::TerminalApp::Tab& tab = nullptr);
        // 执行自定义放置重排，隔离原生拖动的延迟模型更新。
        // Args: from: 当前序号；to: 目标序号。Returns: 无。Raises: WinRT 错误。
        void _DockMoveTab(uint32_t from, int32_t to);
        bool _dockMovingTab{ false };
        bool _dockRefreshing{ false };
        bool _dockProbeRunning{ false };
        // 检测并登记工具。Returns: 异步完成，错误在侧栏显示。
        safe_void_coroutine _DockAddAgent(agent_dock::AgentKind kind = agent_dock::AgentKind::Codex, std::wstring workspaceId = {});
        // 确认后移除捕获的 Agent 登记；存在活动终端时提示先关闭。
        // Args: workspaceId/clientId: 项目与 Agent 身份。Returns: 异步完成。Raises: 错误显示在侧栏。
        safe_void_coroutine _DockDeleteAgent(std::wstring workspaceId, std::wstring clientId);
        // 创建 Agent 的指针与键盘通用右键菜单。
        // Args: workspaceId/clientId: 稳定身份。Returns: 菜单。Raises: XAML 错误。
        Windows::UI::Xaml::Controls::MenuFlyout _DockAgentMenu(std::wstring workspaceId, std::wstring clientId);
        // 打开固定项目和 Agent 的详情。Args: workspaceId/clientId 为菜单捕获的身份。Returns: 异步完成。
        safe_void_coroutine _DockShowAgentDetails(std::wstring workspaceId, std::wstring clientId);
        // 打开内嵌交互终端将对应 Agent CLI 更新到最新版本。Args: workspaceId/clientId 为菜单捕获的身份。Returns: 异步完成。
        safe_void_coroutine _DockUpgradeAgent(std::wstring workspaceId, std::wstring clientId);
        // 按默认终端配置直接为当前项目打开原生终端。Returns: 无；错误显示在侧栏。
        void _DockNewTerminal(std::wstring workspaceId = {});
        void _DockOpenEphemeralTerminal(std::wstring startingDirectory = {});
        void _DockMarkEphemeralTab(const winrt::TerminalApp::Tab& tab);
        bool _DockIsEphemeralTab(const winrt::TerminalApp::Tab& tab) const;
        std::vector<winrt::weak_ref<winrt::TerminalApp::Tab>> _dockEphemeralTabs;
        enum class DockSubmitOutcome
        {
            NotSent,
            BodyOnlySkippedEnter,
            Submitted
        };
        void _DockInitializeStatusBar();
        void _DockRefreshGitBranch() noexcept;
        void _DockPollReviewQueue(bool forceScheduleTick = false) noexcept;
        safe_void_coroutine _DockSendInputAndSubmitAsync(
            Microsoft::Terminal::Control::TermControl control,
            std::wstring text,
            std::string sourceTag,
            std::string requestId,
            bool requireBotMatch,
            std::function<void(DockSubmitOutcome)> onComplete = {},
            bool isAutomationBot = false);
        bool _DockSendInputToBotIfIdle(
            const hstring& text,
            std::string* blockReason = nullptr,
            std::string requestId = {},
            std::function<void(DockSubmitOutcome)> onComplete = {});
        bool _DockSendInputToAutomationIfIdle(
            const hstring& text,
            std::string* blockReason = nullptr,
            std::string requestId = {},
            std::function<void(DockSubmitOutcome)> onComplete = {});
        bool _DockIsBotLaneIdle(bool isAutomation) const noexcept;
        bool _DockRetryBotLaneEnter(bool isAutomation, uint64_t expectedGen) noexcept;
        void _DockSyncTopNavSelection() noexcept;
        void _DockUpdateAutomationBadge(size_t enabledSchedules, size_t activeQueue) noexcept;
        void _DockUploadLogs(bool silent = false);
        void _DockSyncAutoLogUploadTimer();
        safe_void_coroutine _DockRequestBotReviewDialog(std::wstring workspaceId, std::wstring sessionId);
        safe_void_coroutine _DockShowAutomationDialog(bool initialQueueTab = false);
        safe_void_coroutine _DockShowBotQueueDialog();
        safe_void_coroutine _DockClearBotQueueDialog();
        Windows::UI::Xaml::DispatcherTimer _dockGitBranchTimer{ nullptr };
        std::wstring _dockCurrentGitBranch;
        std::wstring _dockCurrentGitRepoRoot;
        std::wstring _dockGitBranchLastDiag;
        uint64_t _dockGitBranchCopiedUntil{};
        std::shared_ptr<std::atomic<bool>> _dockGitBranchScanInFlight{ std::make_shared<std::atomic<bool>>(false) };
        std::atomic<bool> _dockReviewPollInFlight{ false };
        std::atomic<bool> _dockLogUploadInFlight{ false };
        std::string _dockReviewWakePendingId;
        std::string _dockAutomationWakePendingId;
        std::string _dockLastReviewDeferKey;
        std::string _dockLastAutomationDeferKey;
        std::string _dockLastReviewDeliverDeferKey;
        std::string _dockLastScheduleTickFailKey;
        std::string _dockDispatchingRequestId;
        std::string _dockAutomationDispatchingRequestId;
        struct DockDispatchWatch
        {
            std::string requestId;
            uint64_t dispatchedAtMs{};
            uint64_t botGeneration{};
            int retryCount{};
        };
        std::optional<DockDispatchWatch> _dockBotDispatchWatch;
        std::optional<DockDispatchWatch> _dockAutomationDispatchWatch;
        std::unordered_set<std::string> _dockDeliveringRequestIds;
        std::unordered_set<uint64_t> _dockTerminalSubmitInFlight;
        std::unordered_map<uint64_t, uint64_t> _dockTerminalUserInputSeq;
        std::unordered_map<uint64_t, int> _dockTerminalSelfInputDepth;
        uint64_t _dockBotGeneration{ 0 };
        uint64_t _dockAutomationBotGeneration{ 0 };
        std::atomic<uint64_t> _dockLastScheduleTickMs{ 0 };
        std::atomic<size_t> _dockCachedEnabledSchedules{ 0 };
        struct DockCachedSessionRow
        {
            agent_dock::SessionRowSignature signature;
            Windows::UI::Xaml::Controls::UserControl control{ nullptr };
            winrt::weak_ref<Windows::UI::Xaml::FrameworkElement> badge;
            bool lastBusy{};
        };
        std::unordered_map<std::wstring, std::pair<agent_dock::ProjectRowSignature, Windows::UI::Xaml::Controls::Grid>> _dockProjectRowCache;
        std::unordered_map<std::wstring, DockCachedSessionRow> _dockSessionRowCache;
        std::unordered_map<std::wstring, std::pair<agent_dock::ExpandButtonSignature, Windows::UI::Xaml::Controls::Button>> _dockExpandRowCache;
        std::unordered_set<std::wstring> _dockVisitedRowKeys;
        // 接入 SSH 设置和会话菜单。Raises: XAML 事件注册失败。
        void _DockInitializeSsh();
        // 接入远程会话同步设置面板、窗口路由与会话输出监听。Raises: XAML 事件注册失败。
        void _DockInitializeRemoteSync();
        void _DockEnsureRemoteSyncRegistered();
        void _DockBindRemoteSyncStatusCallback();
        void _DockApplyRemoteSyncSettings(const agent_dock::DockSettings& settings);
        void _DockSyncRemoteSessions() noexcept;
        void _DockTeardownRemoteSync() noexcept;
        // 从已保存的名称中选择连接。Returns: 异步完成。
        safe_void_coroutine _DockChooseSsh(bool ephemeral = false);
        // 按保存的名称打开 SSH。Args: name: 连接名称。Raises: 错误在侧栏显示。
        void _DockOpenSsh(const hstring& name, bool ephemeral = false);
        // 为登记客户端验证路径并创建新会话。
        // Args: clientId: 客户端标识；resumeSessionId: 精确的既有会话或空；sourceWorkspaceId: 点击来源项目或空。
        // Returns: 异步完成；失败仅显示状态。
        safe_void_coroutine _DockNewAgentSession(std::wstring clientId, std::wstring resumeSessionId = {}, std::wstring sourceWorkspaceId = {});
        // 为来源项目和 Agent 选择会话，按需创建或复用目标终端，保留来源终端。
        // Args: workspaceId/clientId: 来源稳定身份。Returns: 异步完成，取消不切换。Raises: 错误显示在侧栏。
        safe_void_coroutine _DockShowResumePicker(std::wstring workspaceId, std::wstring clientId);
        // 在当前窗口为托管终端接入会话导航，跨窗口新控件也使用此入口。
        // Args: control: 本窗口实际终端控件。Returns: 无。Raises: WinRT 事件错误。
        void _DockAttachResumeControl(const Microsoft::Terminal::Control::TermControl& control);
        // 重启托管内容，停止旧来源后仅允许本内容的新代次替换。
        // Args: content: 真实目标。Returns: 无。Raises: 错误显示在界面。
        void _DockRestartManaged(const TerminalApp::TerminalPaneContent& content);

        // 初始化持久化侧栏。Raises: XAML 控件访问失败。
        void _InitializeDock();
        // 初始化独立助手入口和交接设置。
        void _InitializeBotSidebar();
        // 刷新项目列表及当前选择。
        void _RefreshDock();
        // 一次性绑定首页快捷动作与列表点击事件，避免重复刷新叠加处理器。
        // Raises: XAML 控件访问失败。
        void _WireDockHomeEvents();
        // 展示常驻首页并刷新实时项目与会话数据，不关闭后台已打开的标签页。
        // Raises: XAML 控件访问失败。
        void _ShowDockHome();
        // 隐藏首页并清除侧栏「首页」高亮；需要时恢复当前选中标签页的焦点。
        // Args: focusActiveTab 为 true 时将当前选中标签页切回前景并聚焦。Raises: XAML 控件访问失败。
        void _HideDockHome(bool focusActiveTab = false);
        // 填充或刷新首页的概览、快捷按钮状态、项目与最近会话列表。
        // Args: force 为 true 时忽略首次加载缓存强制重绘。Raises: XAML 控件访问失败。
        void _RefreshDockHome(bool force = false);
        // 打开、聚焦或配置「我的助手」，供侧栏与首页快捷动作共用。
        // Raises: 内部捕获错误并通过侧栏状态栏提示。
        void _DockTriggerBot();
        // 更新当前项目。
        // 按稳定项目 ID 加载对应行及会话。Args: workspace 为快照，visible 为展开状态。Returns: 项目节点。Raises: XAML 错误。
        Microsoft::UI::Xaml::Controls::TreeViewNode _DockProjectNode(const agent_dock::WorkspaceView& workspace, bool visible);
        // 显示项目登记对话框，保存成功后发布工作区快照。
        // Returns: 异步完成；输入或保存错误在侧栏显示。
        safe_void_coroutine _DockAddWorkspace();
        // 打开本地聊天历史。Args: 无。 Returns: 异步完成。 Raises: 错误显示于侧栏。
        safe_void_coroutine _DockShowSettings();
        bool _dockSettingsOpen{};
        bool _dockRenameOpen{};
        std::function<void()> _dockCloseSettingsOverlay;
        std::function<void()> _dockOnSettingsClosed;
        Windows::UI::Xaml::FrameworkElement _dockSettingsOverlayCard{ nullptr };
        safe_void_coroutine _DockShowMemory();
        safe_void_coroutine _DockShowHistory();
        // 定位本窗口运行会话。Args: workspace: 项目；session: 会话。 Returns: 是否找到。 Raises: 无。
        bool _DockLocateHistorySession(const hstring& workspace, const hstring& session) noexcept;
        // 编辑捕获的项目或历史会话。Args: workspaceId: 项目；sessionId: 会话；remove: 移除或归档。
        // Returns: 异步完成。Raises: 错误显示在侧栏。
        safe_void_coroutine _DockEditMetadata(std::wstring workspaceId, std::wstring sessionId, bool remove);
        // 结束来源会话。Args: sessionId: 会话身份。
        // Returns: 异步完成。Raises: 错误显示于侧栏。
        // 生成元数据菜单。Args: workspaceId: 项目；sessionId: 会话。
        // Returns: 菜单。Raises: XAML 创建错误。
        Windows::UI::Xaml::Controls::MenuFlyout _DockMetadataMenu(std::wstring workspaceId, std::wstring sessionId);
        // 在当前窗口查找处于运行状态的会话终端控件。
        // Args: sessionId: 应用会话身份。Returns: 匹配且未关闭的 TermControl，未找到时返回 nullptr。Raises: 无。
        winrt::Microsoft::Terminal::Control::TermControl _DockFindRunningControl(const std::wstring& sessionId) noexcept;

        friend struct TerminalPageT<TerminalPage>; // for Xaml to bind events
        std::optional<HWND> _hostingHwnd;

        // If you add controls here, but forget to null them either here or in
        // the ctor, you're going to have a bad time. It'll mysteriously fail to
        // activate the app.
        // ALSO: If you add any UIElements as roots here, make sure they're
        // updated in App::_ApplyTheme. The roots currently is _tabRow
        // (which is a root when the tabs are in the titlebar.)
        Microsoft::UI::Xaml::Controls::TabView _tabView{ nullptr };
        TerminalApp::TabRowControl _tabRow{ nullptr };
        Windows::UI::Xaml::Controls::Grid _tabContent{ nullptr };
        Microsoft::UI::Xaml::Controls::SplitButton _newTabButton{ nullptr };
        Windows::UI::Xaml::Controls::MenuFlyout _workspaceFlyout{ nullptr };
        Windows::UI::Xaml::Controls::Button _workspaceDropdown{ nullptr };
        winrt::TerminalApp::ColorPickupFlyout _tabColorPicker{ nullptr };

        Microsoft::Terminal::Settings::Model::CascadiaSettings _settings{ nullptr };

        Windows::Foundation::Collections::IObservableVector<TerminalApp::Tab> _tabs;
        Windows::Foundation::Collections::IObservableVector<TerminalApp::Tab> _mruTabs;
        static winrt::com_ptr<Tab> _GetTabImpl(const TerminalApp::Tab& tab);

        void _UpdateTabIndices();

        TerminalApp::Tab _settingsTab{ nullptr };

        bool _isInFocusMode{ false };
        bool _isFullscreen{ false };
        bool _isMaximized{ false };
        bool _isAlwaysOnTop{ false };
        bool _showTabsFullscreen{ false };

        std::optional<uint32_t> _loadFromPersistedLayoutIdx{};

        bool _rearranging{ false };
        std::optional<int> _rearrangeFrom{};
        std::optional<int> _rearrangeTo{};
        bool _removing{ false };

        bool _activated{ false };
        bool _visible{ true };

        std::vector<std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs>> _previouslyClosedPanesAndTabs{};

        uint32_t _systemRowsToScroll{ DefaultRowsToScroll };

        // use a weak reference to prevent circular dependency with AppLogic
        winrt::weak_ref<winrt::TerminalApp::IDialogPresenter> _dialogPresenter;

        winrt::com_ptr<AppKeyBindings> _bindings{ winrt::make_self<implementation::AppKeyBindings>() };
        winrt::com_ptr<ShortcutActionDispatch> _actionDispatch{ winrt::make_self<implementation::ShortcutActionDispatch>() };

        winrt::Windows::UI::Xaml::Controls::Grid::LayoutUpdated_revoker _layoutUpdatedRevoker;
        StartupState _startupState{ StartupState::NotInitialized };

        std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs> _startupActions;
        bool _dockHomeStartup{};
        bool _dockHomeLoaded{};
        bool _dockHomeEventsWired{};
        bool _dockKeepingHomeVisible{};
        winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection _startupConnection{ nullptr };

        std::shared_ptr<Toast> _windowIdToast{ nullptr };
        std::shared_ptr<Toast> _actionSavedToast{ nullptr };
        std::shared_ptr<Toast> _actionSaveFailedToast{ nullptr };
        std::shared_ptr<Toast> _windowCwdToast{ nullptr };

        winrt::Windows::UI::Xaml::Controls::TextBox::LayoutUpdated_revoker _renamerLayoutUpdatedRevoker;
        int _renamerLayoutCount{ 0 };
        bool _renamerPressedEnter{ false };

        TerminalApp::WindowProperties _WindowProperties{ nullptr };
        PaneResources _paneResources;

        TerminalApp::ContentManager _manager{ nullptr };

        Microsoft::Terminal::Settings::Model::WindowSettings _currentWindowSettings() const;

        std::shared_ptr<TerminalSettingsCache> _terminalSettingsCache{};

        struct StashedDragData
        {
            winrt::com_ptr<winrt::TerminalApp::implementation::Tab> draggedTab{ nullptr };
            winrt::Windows::Foundation::Point dragOffset{ 0, 0 };
        } _stashed;

        safe_void_coroutine _NewTerminalByDrop(const Windows::Foundation::IInspectable&, winrt::Windows::UI::Xaml::DragEventArgs e);

        __declspec(noinline) CommandPalette _loadCommandPaletteSlowPath();
        bool _commandPaletteIs(winrt::Windows::UI::Xaml::Visibility visibility);
        __declspec(noinline) SuggestionsControl _loadSuggestionsElementSlowPath();
        bool _suggestionsControlIs(winrt::Windows::UI::Xaml::Visibility visibility);

        winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::UI::Xaml::Controls::ContentDialogResult> _ShowDialogHelper(const std::wstring_view& name);

        void _ShowAboutDialog();
        winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::UI::Xaml::Controls::ContentDialogResult> _ShowConfirmCloseDialog(ConfirmCloseDialogKind kind);
        winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::UI::Xaml::Controls::ContentDialogResult> _ShowCloseReadOnlyDialog();
        winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::UI::Xaml::Controls::ContentDialogResult> _ShowMultiLinePasteWarningDialog();
        winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::UI::Xaml::Controls::ContentDialogResult> _ShowLargePasteWarningDialog();

        void _CreateNewTabFlyout();
        std::vector<winrt::Windows::UI::Xaml::Controls::MenuFlyoutItemBase> _CreateNewTabFlyoutItems(winrt::Windows::Foundation::Collections::IVector<Microsoft::Terminal::Settings::Model::NewTabMenuEntry> entries);
        winrt::Windows::UI::Xaml::Controls::IconElement _CreateNewTabFlyoutIcon(const winrt::hstring& icon);
        winrt::Windows::UI::Xaml::Controls::MenuFlyoutItem _CreateNewTabFlyoutProfile(const Microsoft::Terminal::Settings::Model::Profile profile, int profileIndex, const winrt::hstring& iconPathOverride);
        winrt::Windows::UI::Xaml::Controls::MenuFlyoutItem _CreateNewTabFlyoutAction(const winrt::hstring& actionId, const winrt::hstring& iconPathOverride);

        void _OpenNewTabDropdown();
        // 创建原生终端标签，按需返回本窗口实际创建的对象。
        // Args: newContentArgs: 原生启动参数；createdTab: 可选输出，未创建或提权转交时为空。
        // Returns: 原有 HRESULT 语义，失败由调用方处理。
        HRESULT _OpenNewTab(const Microsoft::Terminal::Settings::Model::INewContentArgs& newContentArgs, winrt::TerminalApp::Tab* createdTab = nullptr);
        // 在 UI 线程创建固定来源的真实 ConPTY。Args: request/plan/context 为可信启动数据。Returns: 原生身份。Raises: 原生创建异常。
        std::optional<agent_dock::NativeTerminal> _DockHostOpen(const agent_dock::TerminalOpenRequest& request, const agent_dock::ConsumedPlan& plan, const std::shared_ptr<const agent_dock::TerminalContext>& context);
        struct BotWindow;
        std::shared_ptr<BotWindow> _dockBot;
        std::shared_ptr<BotWindow> _dockAutomationBot;
        // 打开或聚焦独立助手。Args: executable 为已配置的客户端路径，notify 接收失败说明。
        safe_void_coroutine _DockOpenBot(std::wstring executable, std::function<void(std::wstring)> notify,
                                        std::wstring targetAgent = {}, std::wstring expectedAgent = {}, bool rebuild = false,
                                        std::wstring failedNative = {});
        void _DockSwitchBotAgent(std::wstring executable, std::wstring targetAgent, std::function<void(std::wstring)> notify);
        // 运行中切换助手 Agent 前弹出二次确认框，用户确认后触发交接。
        // Args: executable 为目标 CLI 路径；targetAgent 为目标标识；targetName 为展示名称；notify 接收状态提示。
        safe_void_coroutine _DockConfirmSwitchBotAgent(std::wstring executable, std::wstring targetAgent, std::wstring targetName, std::function<void(std::wstring)> notify);
        // 打开或聚焦「自动化」独立终端会话（与「我的助手」完全隔离）。
        void _DockTriggerAutomation();
        safe_void_coroutine _DockOpenAutomationBot(std::wstring executable, std::function<void(std::wstring)> notify,
                                                   std::wstring expectedAgent = {}, bool focusTab = true);
        void _DockSwitchAutomationAgent(std::wstring executable, std::wstring targetAgent, std::function<void(std::wstring)> notify);
        safe_void_coroutine _DockConfirmSwitchAutomationAgent(std::wstring executable, std::wstring targetAgent, std::wstring targetName, std::function<void(std::wstring)> notify);
        // Args: agent 为客户端，native 为绑定 ID。Returns: 记录文件是否已确认缺失。
        static bool _DockBotSourceMissing(const std::wstring& agent, const std::wstring& native) noexcept;
        std::wstring _dockFailedAgent, _dockFailedNative;
        std::shared_ptr<BotWindow> _dockCandidate;
        // 取消本窗口待确认的交接并恢复原输入。
        void _DockCancelBotTransfer();
        // Args: bot 为当前目标，notify 接收结果。
        safe_void_coroutine _DockCommitBot(std::shared_ptr<BotWindow> bot, std::function<void(std::wstring)> notify);
        // Args: done 接收精确窗格关闭结果。
        void _DockCloseBot(std::function<void(bool)> done);
        // Args: content 为已退出的原生内容。
        void _DockBotExited(uint64_t content) noexcept;
        std::map<uint64_t, winrt::TerminalApp::Tab> _dockHostTabs;
        std::shared_ptr<agent_dock::DockPageTerminalBackend::Endpoint> _dockHostEndpoint;
        std::shared_ptr<agent_dock::DockWorkbenchServices> _dockWorkbench;
        std::shared_ptr<agent_dock::WorkbenchSubscription> _dockWorkbenchSubscription;
        struct DockRemoteOutputSubscription
        {
            uint64_t contentId{};
            winrt::Microsoft::Terminal::Control::TermControl::TerminalOutput_revoker revoker;
            std::wstring runId;
        };
        std::shared_ptr<agent_dock::remote_sync::DockRemoteSync> _dockRemoteSync;
        std::shared_ptr<uint64_t> _dockRemoteSyncRegistration;
        Windows::UI::Xaml::DispatcherTimer _dockAutoLogUploadTimer{ nullptr };
        std::function<void()> _dockHideRemote;
        uint64_t _dockRemoteSyncRegisteredWindow{};
        std::map<std::wstring, DockRemoteOutputSubscription> _dockRemoteOutputRevokers;
        struct DockSessionActivitySubscription
        {
            uint64_t contentId{};
            winrt::Microsoft::Terminal::Control::TermControl::TerminalOutput_revoker outputRevoker;
            winrt::Microsoft::Terminal::Control::TermControl::SetTaskbarProgress_revoker progressRevoker;
            std::shared_ptr<agent_dock::SessionActivityTracker> tracker;
            std::atomic<bool> lastBusy{ false };
            DockSessionActivitySubscription() = default;
            DockSessionActivitySubscription(const DockSessionActivitySubscription&) = delete;
            DockSessionActivitySubscription& operator=(const DockSessionActivitySubscription&) = delete;
        };
        std::map<std::wstring, std::shared_ptr<DockSessionActivitySubscription>> _dockActivitySubscriptions;
        std::map<std::wstring, winrt::weak_ref<Windows::UI::Xaml::FrameworkElement>> _dockSessionLoadingBadges;
        Windows::UI::Xaml::DispatcherTimer _dockActivityTimer{ nullptr };
        void _DockSyncSessionActivity() noexcept;
        void _DockApplySessionBusyBadge(const std::wstring& sessionId, bool busy);
        void _DockEnsureActivityTimer();
        bool _DockIsSessionBusy(const agent_dock::SessionView& session) const noexcept;
        Windows::Foundation::Collections::IMapView<hstring, hstring> _dockSshLaunchEnvironment{ nullptr };
        agent_dock::WorkbenchSnapshot _dockWorkbenchSnapshot;
        // 同步注册已赋予窗口身份的端点，模型异步加载。Returns: 无。Raises: 路径或注册错误。
        void _DockEnsureWorkbench();
        // 新宿主恢复选择器只读取已缓存快照。Args: workspace/agent 为固定来源。Returns: 异步选择。
        safe_void_coroutine _DockShowWorkbenchResumePicker(std::wstring workspace, std::wstring agent);
        std::weak_ptr<agent_dock::DockTerminalHost> _dockTerminalHost;
        std::weak_ptr<agent_dock::DockPageTerminalBackend> _dockTerminalRouter;
        std::map<uint64_t, agent_dock::InstanceKey> _dockHostInstances;
        std::optional<agent_dock::TerminalOpenRequest> _dockHostOpening;
        bool _dockSuppressDefaultColorReplies{};
        bool _dockSuppressSyncOutputModeReplies{};
        std::map<uint64_t, agent_dock::TerminalPurpose> _dockHostPurposes;
        // 注册窗口 UI 回调。Args: router/host 为共享宿主。Returns: 无。Raises: 分配异常。
        void _DockRegisterHost(const std::shared_ptr<agent_dock::DockPageTerminalBackend>& router, std::weak_ptr<agent_dock::DockTerminalHost> host);
        // 保留原生确认后报告关闭结果。Args: native/done 为目标与回调。Returns: 异步操作。Raises: 原生关闭异常。
        safe_void_coroutine _DockHostClose(agent_dock::NativeTerminal native, std::function<void(bool)> done);
        // 有界等待真实接收，超时由路由器回挂原内容。Args: router/content 为迁移身份。Returns: 异步等待。Raises: 无。
        static safe_void_coroutine _DockTransferTimeout(std::weak_ptr<agent_dock::DockPageTerminalBackend> router, uint64_t content, uint64_t ticket);
        // 后台关闭无法回挂的自身连接，再发布真实退出。Args: connection/host/router/instance 为精确资源。Returns: 异步关闭。Raises: 无。
        static safe_void_coroutine _DockAbandonTransfer(winrt::agile_ref<Microsoft::Terminal::TerminalConnection::ConptyConnection> connection,
            std::weak_ptr<agent_dock::DockTerminalHost> host, std::weak_ptr<agent_dock::DockPageTerminalBackend> router, agent_dock::InstanceKey instance, std::function<void()> done);
        struct DockDeparture
        {
            std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs> actions;
            bool detached{};
        };
        std::map<uint64_t, DockDeparture> _dockHostTransferActions;
        bool _dockHostSending{};
        std::optional<uint64_t> _dockHostRollbackContent;
        // 登记所有原生菜单及拖拽拆离的托管叶子。Args: pane 为固定来源树。Returns: 无。Raises: 登记失败。
        void _DockTrackNativeDeparture(const std::shared_ptr<Pane>& pane);
        // 先拆离再移除目标接收树，保证源回挂不共享活 control。Args: content 为本次接收内容。Returns: 是否彻底移除。Raises: UI 异常。
        bool _DockRollbackIncoming(uint64_t content);
        TerminalApp::Tab _CreateNewTabFromPane(std::shared_ptr<Pane> pane, uint32_t insertPosition = -1);

        std::wstring _evaluatePathForCwd(std::wstring_view path);

        winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection _CreateConnectionFromSettings(Microsoft::Terminal::Settings::Model::Profile profile, Microsoft::Terminal::Control::IControlSettings settings, const bool inheritCursor);
        winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection _duplicateConnectionForRestart(const TerminalApp::TerminalPaneContent& paneContent);
        void _restartPaneConnection(const TerminalApp::TerminalPaneContent&, const winrt::Windows::Foundation::IInspectable&);

        void _OpenNewWindow(const Microsoft::Terminal::Settings::Model::INewContentArgs& contentArgs);
        void _OpenWorkspaceWindow(const winrt::hstring name);

        void _OpenNewTerminalViaDropdown(const Microsoft::Terminal::Settings::Model::NewTerminalArgs newTerminalArgs);

        bool _displayingCloseDialog{ false };
        void _SettingsButtonOnClick(const IInspectable& sender, const Windows::UI::Xaml::RoutedEventArgs& eventArgs);
        void _CommandPaletteButtonOnClick(const IInspectable& sender, const Windows::UI::Xaml::RoutedEventArgs& eventArgs);
        void _AboutButtonOnClick(const IInspectable& sender, const Windows::UI::Xaml::RoutedEventArgs& eventArgs);

        void _KeyDownHandler(const Windows::Foundation::IInspectable& sender, const Windows::UI::Xaml::Input::KeyRoutedEventArgs& e);
        static ::Microsoft::Terminal::Core::ControlKeyStates _GetPressedModifierKeys() noexcept;
        static void _ClearKeyboardState(const WORD vkey, const WORD scanCode) noexcept;
        void _HookupKeyBindings(const Microsoft::Terminal::Settings::Model::IActionMapView& actionMap) noexcept;
        void _RegisterActionCallbacks();

        void _UpdateTitle(const Tab& tab);
        void _UpdateTabIcon(Tab& tab);
        void _UpdateTabView();
        void _UpdateTabWidthMode();
        void _SetBackgroundImage(const winrt::Microsoft::Terminal::Settings::Model::IAppearanceConfig& newAppearance);

        void _DuplicateFocusedTab();
        void _DuplicateTab(const Tab& tab);

        safe_void_coroutine _ExportTab(const Tab& tab, winrt::hstring filepath);

        winrt::Windows::Foundation::IAsyncAction _HandleCloseTabRequested(winrt::TerminalApp::Tab tab, bool skipConfirmClose = false);
        void _CloseTabAtIndex(uint32_t index);
        void _RemoveTab(const winrt::TerminalApp::Tab& tab);
        safe_void_coroutine _RemoveTabs(const std::vector<winrt::TerminalApp::Tab> tabs);
        void _SaveWorkspaceIfNeeded();

        void _InitializeTab(winrt::com_ptr<Tab> newTabImpl, uint32_t insertPosition = -1);
        void _RegisterTerminalEvents(Microsoft::Terminal::Control::TermControl term);
        void _RegisterTabEvents(Tab& hostingTab);

        void _DismissTabContextMenus();
        void _FocusCurrentTab(const bool focusAlways);
        bool _HasMultipleTabs() const;

        void _SelectNextTab(const bool bMoveRight, const Windows::Foundation::IReference<Microsoft::Terminal::Settings::Model::TabSwitcherMode>& customTabSwitcherMode);
        bool _SelectTab(uint32_t tabIndex);
        bool _MoveFocus(const Microsoft::Terminal::Settings::Model::FocusDirection& direction);
        bool _SwapPane(const Microsoft::Terminal::Settings::Model::FocusDirection& direction);
        bool _MovePane(const Microsoft::Terminal::Settings::Model::MovePaneArgs args);
        bool _MoveTab(winrt::com_ptr<Tab> tab, const Microsoft::Terminal::Settings::Model::MoveTabArgs args);

        std::shared_ptr<ThrottledFunc<>> _adjustProcessPriorityThrottled;
        void _adjustProcessPriority() const;

        template<typename F>
        bool _ApplyToActiveControls(F f) const
        {
            if (const auto tab{ _GetFocusedTabImpl() })
            {
                if (const auto activePane = tab->GetActivePane())
                {
                    activePane->WalkTree([&](auto p) {
                        if (const auto& control{ p->GetTerminalControl() })
                        {
                            f(control);
                        }
                    });

                    return true;
                }
            }
            return false;
        }

        winrt::Microsoft::Terminal::Control::TermControl _GetActiveControl() const;
        std::optional<uint32_t> _GetFocusedTabIndex() const noexcept;
        std::optional<uint32_t> _GetTabIndex(const TerminalApp::Tab& tab) const noexcept;
        TerminalApp::Tab _GetFocusedTab() const noexcept;
        winrt::com_ptr<Tab> _GetFocusedTabImpl() const noexcept;
        TerminalApp::Tab _GetTabByTabViewItem(const IInspectable& tabViewItem) const noexcept;

        void _HandleClosePaneRequested(std::shared_ptr<Pane> pane);
        bool _ShouldWarnOnClose() const;
        bool _ShouldWarnOnCloseTab(const winrt::com_ptr<Tab>& tab) const;
        safe_void_coroutine _SetFocusedTab(const winrt::TerminalApp::Tab tab);
        safe_void_coroutine _CloseFocusedPane();
        winrt::Windows::Foundation::IAsyncOperation<bool> _CloseTargetPane(winrt::com_ptr<Tab> tab, std::shared_ptr<Pane> pane);
        safe_void_coroutine _ClosePanes(weak_ref<Tab> weakTab, std::vector<uint32_t> paneIds);
        void _CloseRemainingPanes(weak_ref<Tab> weakTab, std::vector<uint32_t> paneIds);
        winrt::Windows::Foundation::IAsyncOperation<bool> _PaneConfirmCloseReadOnly(std::shared_ptr<Pane> pane);
        void _AddPreviouslyClosedPaneOrTab(std::vector<Microsoft::Terminal::Settings::Model::ActionAndArgs>&& args);

        void _Scroll(ScrollDirection scrollDirection, const Windows::Foundation::IReference<uint32_t>& rowsToScroll);

        void _SplitPane(const winrt::com_ptr<Tab>& tab,
                        const Microsoft::Terminal::Settings::Model::SplitDirection splitType,
                        const float splitSize,
                        std::shared_ptr<Pane> newPane);
        bool _ResizePane(const Microsoft::Terminal::Settings::Model::ResizeDirection& direction);
        void _ToggleSplitOrientation();

        void _ScrollPage(ScrollDirection scrollDirection);
        void _ScrollToBufferEdge(ScrollDirection scrollDirection);
        void _SetAcceleratorForMenuItem(Windows::UI::Xaml::Controls::MenuFlyoutItem& menuItem, const winrt::Microsoft::Terminal::Control::KeyChord& keyChord);

        safe_void_coroutine _PasteFromClipboardHandler(const IInspectable sender,
                                                       const Microsoft::Terminal::Control::PasteFromClipboardEventArgs eventArgs);

        safe_void_coroutine _OpenHyperlinkHandler(const IInspectable sender, const Microsoft::Terminal::Control::OpenHyperlinkEventArgs eventArgs);
        static bool _IsUriSupported(const winrt::Windows::Foundation::Uri& parsedUri, std::wstring_view launchTarget);
        bool _IsUriConsideredSomewhatSafe(const winrt::Windows::Foundation::Uri& parsedUri, std::wstring_view launchTarget) const;

        void _ShowCouldNotOpenDialog(winrt::hstring reason, winrt::hstring uri);
        bool _CopyText(bool dismissSelection, bool singleLine, bool withControlSequences, Microsoft::Terminal::Control::CopyFormat formats);

        safe_void_coroutine _SetTaskbarProgressHandler(const IInspectable sender, const IInspectable eventArgs);

        safe_void_coroutine _copyToClipboard(IInspectable, Microsoft::Terminal::Control::WriteToClipboardEventArgs args) const;
        void _PasteText();

        safe_void_coroutine _ControlNoticeRaisedHandler(const IInspectable sender, const Microsoft::Terminal::Control::NoticeEventArgs eventArgs);
        void _ShowControlNoticeDialog(const winrt::hstring& title, const winrt::hstring& message);

        safe_void_coroutine _LaunchSettings(const Microsoft::Terminal::Settings::Model::SettingsTarget target);

        bool _tabDragDropEnabled() const;
        void _TabDragStarted(const IInspectable& sender, const IInspectable& eventArgs);
        void _TabDragCompleted(const IInspectable& sender, const IInspectable& eventArgs);

        // BODGY: WinUI's TabView has a broken close event handler:
        // If the close button is disabled, middle-clicking the tab raises no close
        // event. Because that's dumb, we implement our own middle-click handling.
        // `_tabItemMiddleClickHookEnabled` is true whenever the close button is hidden,
        // and that enables all of the rest of this machinery (and this workaround).
        bool _tabItemMiddleClickHookEnabled = false;
        bool _tabItemMiddleClickExited = false;
        PointerEntered_revoker _tabItemMiddleClickPointerEntered;
        PointerExited_revoker _tabItemMiddleClickPointerExited;
        PointerCaptureLost_revoker _tabItemMiddleClickPointerCaptureLost;
        void _OnTabPointerPressed(const IInspectable& sender, const Windows::UI::Xaml::Input::PointerRoutedEventArgs& eventArgs);
        safe_void_coroutine _OnTabPointerReleasedCloseTab(IInspectable sender);

        void _OnTabSelectionChanged(const IInspectable& sender, const Windows::UI::Xaml::Controls::SelectionChangedEventArgs& eventArgs);
        void _OnTabItemsChanged(const IInspectable& sender, const Windows::Foundation::Collections::IVectorChangedEventArgs& eventArgs);
        void _OnTabCloseRequested(const IInspectable& sender, const Microsoft::UI::Xaml::Controls::TabViewTabCloseRequestedEventArgs& eventArgs);
        void _OnFirstLayout(const IInspectable& sender, const IInspectable& eventArgs);
        void _UpdatedSelectedTab(const winrt::TerminalApp::Tab& tab);
        void _UpdateBackground(const winrt::Microsoft::Terminal::Settings::Model::Profile& profile);

        void _OnDispatchCommandRequested(const IInspectable& sender, const Microsoft::Terminal::Settings::Model::Command& command);
        void _OnCommandLineExecutionRequested(const IInspectable& sender, const winrt::hstring& commandLine);
        void _OnSwitchToTabRequested(const IInspectable& sender, const winrt::TerminalApp::Tab& tab);

        void _Find(const Tab& tab);

        winrt::Microsoft::Terminal::Control::TermControl _CreateNewControlAndContent(const winrt::Microsoft::Terminal::Settings::TerminalSettingsCreateResult& settings,
                                                                                     const winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection& connection);
        winrt::Microsoft::Terminal::Control::TermControl _SetupControl(const winrt::Microsoft::Terminal::Control::TermControl& term);
        winrt::Microsoft::Terminal::Control::TermControl _AttachControlToContent(const uint64_t& contentGuid);

        TerminalApp::IPaneContent _makeSettingsContent();
        std::shared_ptr<Pane> _MakeTerminalPane(const Microsoft::Terminal::Settings::Model::NewTerminalArgs& newTerminalArgs = nullptr,
                                                const winrt::TerminalApp::Tab& sourceTab = nullptr,
                                                winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection existingConnection = nullptr);
        std::shared_ptr<Pane> _MakePane(const Microsoft::Terminal::Settings::Model::INewContentArgs& newContentArgs = nullptr,
                                        const winrt::TerminalApp::Tab& sourceTab = nullptr,
                                        winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection existingConnection = nullptr);

        void _RefreshUIForSettingsReload();

        void _SetNewTabButtonColor(til::color color, til::color accentColor);
        void _ClearNewTabButtonColor();

        safe_void_coroutine _CompleteInitialization();

        void _FocusActiveControl(IInspectable sender, IInspectable eventArgs);

        void _UnZoomIfNeeded();

        static int _ComputeScrollDelta(ScrollDirection scrollDirection, const uint32_t rowsToScroll);
        static uint32_t _ReadSystemRowsToScroll();

        void _UpdateMRUTab(const winrt::TerminalApp::Tab& tab);

        void _TryMoveTab(const uint32_t currentTabIndex, const int32_t suggestedNewTabIndex);

        void _PreviewAction(const Microsoft::Terminal::Settings::Model::ActionAndArgs& args);
        void _PreviewActionHandler(const IInspectable& sender, const Microsoft::Terminal::Settings::Model::Command& args);
        void _EndPreview();
        void _RunRestorePreviews();
        void _PreviewColorScheme(const Microsoft::Terminal::Settings::Model::SetColorSchemeArgs& args);
        void _PreviewAdjustOpacity(const Microsoft::Terminal::Settings::Model::AdjustOpacityArgs& args);
        void _PreviewSendInput(const Microsoft::Terminal::Settings::Model::SendInputArgs& args);

        winrt::Microsoft::Terminal::Settings::Model::ActionAndArgs _lastPreviewedAction{ nullptr };
        std::vector<std::function<void()>> _restorePreviewFuncs{};

        HRESULT _OnNewConnection(const winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection& connection);
        void _HandleToggleInboundPty(const IInspectable& sender, const Microsoft::Terminal::Settings::Model::ActionEventArgs& args);

        void _WindowRenamerActionClick(const IInspectable& sender, const IInspectable& eventArgs);
        void _RequestWindowRename(const winrt::hstring& newName);
        void _WindowRenamerKeyDown(const IInspectable& sender, const winrt::Windows::UI::Xaml::Input::KeyRoutedEventArgs& e);
        void _WindowRenamerKeyUp(const IInspectable& sender, const winrt::Windows::UI::Xaml::Input::KeyRoutedEventArgs& e);

        void _UpdateTeachingTipTheme(winrt::Windows::UI::Xaml::FrameworkElement element);

        winrt::Microsoft::Terminal::Settings::Model::Profile GetClosestProfileForDuplicationOfProfile(const winrt::Microsoft::Terminal::Settings::Model::Profile& profile) const noexcept;

        bool _maybeElevate(const winrt::Microsoft::Terminal::Settings::Model::NewTerminalArgs& newTerminalArgs,
                           const winrt::Microsoft::Terminal::Settings::TerminalSettingsCreateResult& controlSettings,
                           const winrt::Microsoft::Terminal::Settings::Model::Profile& profile);
        void _OpenElevatedWT(winrt::Microsoft::Terminal::Settings::Model::NewTerminalArgs newTerminalArgs);

        // 更新连接状态。Args: sender: 核心状态；args: 事件参数；contentId: 内容身份。
        // Returns: 切回 UI 的异步操作。Raises: 保持原生协程错误处理语义。
        safe_void_coroutine _ConnectionStateChangedHandler(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Windows::Foundation::IInspectable& args, uint64_t contentId);
        void _CloseOnExitInfoDismissHandler(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Windows::Foundation::IInspectable& args) const;
        static bool _IsMessageDismissed(const winrt::Microsoft::Terminal::Settings::Model::InfoBarMessage& message);
        static void _DismissMessage(const winrt::Microsoft::Terminal::Settings::Model::InfoBarMessage& message);

        // 对现有或新接入终端应用窗口皮肤的临时配色，不更改配置或重建连接。
        // Args: control 为真实终端。Returns: 无。Raises: XAML/终端错误。
        void _DockApplyTerminalAppearance(const winrt::Microsoft::Terminal::Control::TermControl& control, bool force = false);
        struct DockAppliedAppearance
        {
            winrt::weak_ref<winrt::Microsoft::Terminal::Control::TermControl> control;
            winrt::Windows::UI::Xaml::ElementTheme theme;
            winrt::Microsoft::Terminal::Settings::Model::ColorScheme scheme{nullptr};
        };
        std::vector<DockAppliedAppearance> _dockAppliedAppearances;
        void _updateThemeColors();
        void _updateAllTabCloseButtons();
        void _updatePaneResources(const winrt::Windows::UI::Xaml::ElementTheme& requestedTheme);

        safe_void_coroutine _ControlCompletionsChangedHandler(const winrt::Windows::Foundation::IInspectable sender, const winrt::Microsoft::Terminal::Control::CompletionsChangedEventArgs args);

        void _OpenSuggestions(const Microsoft::Terminal::Control::TermControl& sender, Windows::Foundation::Collections::IVector<winrt::Microsoft::Terminal::Settings::Model::Command> commandsCollection, winrt::TerminalApp::SuggestionsMode mode, winrt::hstring filterText);

        void _ShowWindowChangedHandler(const IInspectable sender, const winrt::Microsoft::Terminal::Control::ShowWindowArgs args);
        Windows::Foundation::IAsyncAction _SearchMissingCommandHandler(const IInspectable sender, const winrt::Microsoft::Terminal::Control::SearchMissingCommandEventArgs args);
        static Windows::Foundation::IAsyncOperation<Windows::Foundation::Collections::IVectorView<winrt::Microsoft::Management::Deployment::MatchResult>> _FindPackageAsync(hstring query);

        void _WindowSizeChanged(const IInspectable sender, const winrt::Microsoft::Terminal::Control::WindowSizeChangedEventArgs args);
        void _windowPropertyChanged(const IInspectable& sender, const winrt::Windows::UI::Xaml::Data::PropertyChangedEventArgs& args);

        void _onTabDragStarting(const winrt::Microsoft::UI::Xaml::Controls::TabView& sender, const winrt::Microsoft::UI::Xaml::Controls::TabViewTabDragStartingEventArgs& e);
        void _onTabStripDragOver(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Windows::UI::Xaml::DragEventArgs& e);
        void _onTabStripDrop(winrt::Windows::Foundation::IInspectable sender, winrt::Windows::UI::Xaml::DragEventArgs e);
        void _onTabDroppedOutside(winrt::Windows::Foundation::IInspectable sender, winrt::Microsoft::UI::Xaml::Controls::TabViewTabDroppedOutsideEventArgs e);

        void _DetachPaneFromWindow(std::shared_ptr<Pane> pane);
        void _DetachTabFromWindow(const winrt::com_ptr<Tab>& tabImpl);
        void _MoveContent(std::vector<winrt::Microsoft::Terminal::Settings::Model::ActionAndArgs>&& actions,
                          const winrt::hstring& windowName,
                          const uint32_t tabIndex,
                          const std::optional<winrt::Windows::Foundation::Point>& dragPoint = std::nullopt);
        void _sendDraggedTabToWindow(const winrt::hstring& windowId, const uint32_t tabIndex, std::optional<winrt::Windows::Foundation::Point> dragPoint);

        void _PopulateContextMenu(const Microsoft::Terminal::Control::TermControl& control, const Microsoft::UI::Xaml::Controls::CommandBarFlyout& sender, const bool withSelection);
        void _PopulateQuickFixMenu(const Microsoft::Terminal::Control::TermControl& control, const Windows::UI::Xaml::Controls::MenuFlyout& sender);
        void _PopulateWorkspaceFlyout();
        winrt::Windows::UI::Xaml::Controls::MenuFlyout _CreateRunAsAdminFlyout(int profileIndex);

        winrt::Microsoft::Terminal::Control::TermControl _senderOrActiveControl(const winrt::Windows::Foundation::IInspectable& sender);
        winrt::com_ptr<Tab> _senderOrFocusedTab(const IInspectable& sender);

        void _activePaneChanged(winrt::TerminalApp::Tab tab, Windows::Foundation::IInspectable args);
        safe_void_coroutine _doHandleSuggestions(Microsoft::Terminal::Settings::Model::SuggestionsArgs realArgs);

        void _SendDesktopNotification(const winrt::hstring& tabTitle, const winrt::hstring& body, const winrt::com_ptr<Tab>& tab, const winrt::TerminalApp::IPaneContent& content);

#pragma region ActionHandlers
        // These are all defined in AppActionHandlers.cpp
#define ON_ALL_ACTIONS(action) DECLARE_ACTION_HANDLER(action);
        ALL_SHORTCUT_ACTIONS
        INTERNAL_SHORTCUT_ACTIONS
#undef ON_ALL_ACTIONS
#pragma endregion

        friend class TerminalAppLocalTests::TabTests;
        friend class TerminalAppLocalTests::SettingsTests;
    };
}

namespace winrt::TerminalApp::factory_implementation
{
    BASIC_FACTORY(TerminalPage);
    BASIC_FACTORY(WindowListEntry);
}

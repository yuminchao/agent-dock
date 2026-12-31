#pragma once
#include <filesystem>
#include "DockWorkbenchServices.h"
#include "DockAgentLaunch.h"
#include "DockAgentPolicy.h"
#include "DockBootstrapResult.h"
#include "../TerminalSettingsAppAdapterLib/TerminalSettings.h"

namespace agent_dock
{
    // 交互式终端首次检测弹窗：按 DockAgentPolicy 注册表查找对应 .bat 并内嵌原生 TermControl 运行。
    class DockBootstrapView : public std::enable_shared_from_this<DockBootstrapView>
    {
    public:
        enum class Mode { Bootstrap, Upgrade };

    private:
        using Dialog = winrt::Windows::UI::Xaml::Controls::ContentDialog;
        using Control = winrt::Microsoft::Terminal::Control::TermControl;
        Dialog _dialog;
        winrt::Windows::UI::Xaml::Controls::TextBlock _status;
        winrt::Windows::UI::Xaml::Controls::Grid _terminalHost;
        Control _control{ nullptr };
        std::shared_ptr<DockWorkbenchServices> _services;
        OperationContext _source;
        AgentKind _kind{ AgentKind::Codex };
        Mode _mode{ Mode::Bootstrap };
        CancelToken _cancel;
        uint64_t _runGeneration{};
        bool _closed{}, _shuttingDown{}, _submitted{};
        winrt::weak_ref<winrt::Windows::System::DispatcherQueue> _dispatcher;
        winrt::event_token _shutdownToken{};

    public:
        // 建立交互式检测弹窗。Args: services 为进程服务，source 为不可变来源。Returns: 未启动的视图。
        DockBootstrapView(std::shared_ptr<DockWorkbenchServices> services, OperationContext source) :
            _services(std::move(services)),
            _source(std::move(source))
        {
            using namespace winrt::Windows::UI::Xaml;
            using namespace winrt::Windows::UI::Xaml::Controls;
            _dialog.Title(winrt::box_value(L"Agent 检测"));
            _dialog.CloseButtonText(L"关闭");
            _dialog.SecondaryButtonText(L"重新检测");
            _dialog.IsSecondaryButtonEnabled(false);
            _status.Text(L"正在启动检测终端，可在下方直接输入 Y/N 进行交互。");
            _status.TextWrapping(TextWrapping::Wrap);
            _terminalHost.Height(380);
            _terminalHost.Margin({ 0, 8, 0, 0 });
            StackPanel content;
            content.Width(720);
            content.Children().Append(_status);
            content.Children().Append(_terminalHost);
            _dialog.Content(content);
        }

        // 兼容既有探针的双参签名，默认进入检测安装模式。
        void Begin(AgentKind kind, std::wstring)
        {
            Begin(kind, Mode::Bootstrap);
        }

        // 按声明式注册表启动对应 Agent 的 .bat 交互式检测或升级脚本。
        // Args: kind 为目标 Agent 类型；mode 为检测安装或升级模式。Returns: 无。
        void Begin(AgentKind kind, Mode mode = Mode::Bootstrap)
        {
            _kind = kind;
            _mode = mode;
            const auto* option = FindDockAgentOption(kind);
            if (option)
            {
                _dialog.Title(winrt::box_value(
                    (mode == Mode::Upgrade ? std::wstring{ L"更新 " } + option->name + L" 到最新版本"
                                           : std::wstring{ L"检测与安装 " } + option->name)));
            }
            if (mode == Mode::Upgrade)
            {
                _dialog.SecondaryButtonText(L"重新更新");
            }

            const auto weak = weak_from_this();
            const auto queue = winrt::make_weak(winrt::Windows::System::DispatcherQueue::GetForCurrentThread());
            _dispatcher = queue;
            if (auto dispatcher = queue.get())
            {
                _shutdownToken = dispatcher.ShutdownStarting([weak](auto&&, auto&&) {
                    if (auto self = weak.lock())
                    {
                        self->Close();
                        self->_shuttingDown = true;
                        self->_ClearUi();
                    }
                });
            }
            _dialog.SecondaryButtonClick([weak](auto&&, auto&& args) {
                args.Cancel(true);
                if (auto self = weak.lock()) self->_StartRun();
            });
            _StartRun();
        }

        ~DockBootstrapView()
        {
            if (!_shuttingDown)
            {
                if (auto dispatcher = _dispatcher.get()) dispatcher.ShutdownStarting(_shutdownToken);
                _ClearUi();
            }
        }

        Dialog DialogControl() const { return _dialog; }

        // 关闭弹窗并终止当前检测/更新终端进程树。Returns: 无。
        void Close()
        {
            if (_closed) return;
            _closed = true;
            _cancel.Cancel();
            if (_mode == Mode::Bootstrap && !_submitted) _services->CancelBootstrap(_source.operationId);
        }

    private:
        void _ClearTerminal()
        {
            if (_control)
            {
                _control.Close();
                _control = nullptr;
            }
            if (_terminalHost) _terminalHost.Children().Clear();
        }

        void _ClearUi()
        {
            _ClearTerminal();
            _dialog = nullptr;
            _status = nullptr;
            _terminalHost = nullptr;
        }

        void _StartRun()
        {
            if (_closed || _shuttingDown) return;
            _cancel.Cancel();
            _cancel = {};
            const auto generation = ++_runGeneration;
            _ClearTerminal();
            _dialog.IsSecondaryButtonEnabled(false);
            _status.Text(_mode == Mode::Upgrade
                ? L"正在运行更新脚本，可在下方终端查看进度或交互。"
                : L"正在运行检测脚本，可在下方终端直接输入 Y/N 进行交互。");
            _RunBat(shared_from_this(), generation, _cancel);
        }

        // 使用原生 ConPTY 运行对应 Agent 的 .bat 脚本；退出后读取结果文件并自动完成登记。
        static winrt::fire_and_forget _RunBat(std::shared_ptr<DockBootstrapView> self, uint64_t generation, CancelToken cancel)
        {
            const winrt::apartment_context ui;
            using namespace winrt::Microsoft::Terminal;
            const auto scriptPath = DockAgentBootstrapScriptPath(self->_services->RuntimeRoot(), self->_kind);
            std::error_code ec;
            if (scriptPath.empty() || !std::filesystem::is_regular_file(scriptPath, ec) || ec)
            {
                if (!self->_closed && !self->_shuttingDown && self->_runGeneration == generation)
                {
                    self->_status.Text(L"未找到该 Agent 的检测脚本，请检查完整发行目录中的 bootstrap-scripts 文件夹。");
                    self->_dialog.IsSecondaryButtonEnabled(true);
                }
                co_return;
            }

            GUID guid{};
            if (FAILED(CoCreateGuid(&guid))) co_return;
            wchar_t idText[40]{};
            StringFromGUID2(guid, idText, ARRAYSIZE(idText));
            const auto resultDir = std::filesystem::path{ self->_services->PrivateRoot() } / L"bootstrap" / idText;
            const auto resultFile = resultDir / L"result.json";
            std::filesystem::create_directories(resultDir, ec);
            const auto cleanupDir = wil::scope_exit([resultDir] {
                std::error_code ignored;
                std::filesystem::remove_all(resultDir, ignored);
            });

            TerminalConnection::ConptyConnection connection{ nullptr };
            bool launched = false;
            try
            {
                if (cancel.IsCancelled() || self->_closed) co_return;
                connection = TerminalConnection::ConptyConnection{};
                winrt::Windows::Foundation::Collections::ValueSet settings;
                const bool isUpgrade = self->_mode == Mode::Upgrade;
                std::wstring proxyArg;
                try
                {
                    const auto dockSettings = ParseSettingsFile(SettingsPath());
                    const auto& host = dockSettings.update.proxyHost;
                    const auto& port = dockSettings.update.proxyPort;
                    auto safeProxyPart = [](std::wstring_view s) {
                        return !s.empty() && s.find_first_of(L"\"&|<>^% \t\r\n") == std::wstring_view::npos;
                    };
                    if (safeProxyPart(host) && safeProxyPart(port))
                    {
                        proxyArg = L"http://" + host + L":" + port;
                    }
                }
                catch (...) {}
                const std::wstring modeArg = isUpgrade ? L"upgrade" : L"install";
                const auto cmdLine = proxyArg.empty()
                    ? (L"cmd.exe /d /c \"\"" + scriptPath.wstring() + L"\" \"" + resultFile.wstring() + L"\" " + modeArg + L"\"")
                    : (L"cmd.exe /d /c \"\"" + scriptPath.wstring() + L"\" \"" + resultFile.wstring() + L"\" " + modeArg + L" \"" + proxyArg + L"\"\"");
                settings.Insert(L"commandline", winrt::box_value(cmdLine));
                settings.Insert(L"startingDirectory", winrt::box_value(self->_services->RuntimeRoot()));
                settings.Insert(L"startingTitle", winrt::box_value(isUpgrade ? L"Agent 更新" : L"Agent 检测与安装"));
                settings.Insert(L"maintenanceOwnedProcessTree", winrt::box_value(true));
                settings.Insert(L"initialRows", winrt::box_value(20u));
                settings.Insert(L"initialCols", winrt::box_value(96u));
                connection.Initialize(settings);

                auto terminalSettings = winrt::make<Settings::TerminalSettings>();
                auto content = Control::CreateContent(
                    terminalSettings.as<winrt::Microsoft::Terminal::Control::IControlSettings>(),
                    nullptr,
                    connection);
                Control control{ content };
                control.Height(380);
                self->_control = control;
                self->_terminalHost.Children().Append(control);
                control.Focus(winrt::Windows::UI::Xaml::FocusState::Programmatic);
                launched = true;

                const auto deadline = GetTickCount64() + 600000;
                while (connection.State() != TerminalConnection::ConnectionState::Closed &&
                       connection.State() != TerminalConnection::ConnectionState::Failed &&
                       !cancel.IsCancelled() && !self->_closed && GetTickCount64() < deadline)
                {
                    co_await winrt::resume_after(std::chrono::milliseconds{ 100 });
                    co_await ui;
                }
                co_await winrt::resume_background();
                connection.Close();
            }
            catch (...) { }

            const auto parsed = (!cancel.IsCancelled() && !self->_closed) ? ReadBatBootstrapResult(resultFile) : std::nullopt;
            co_await ui;
            if (self->_shuttingDown || self->_closed || cancel.IsCancelled() || self->_runGeneration != generation)
                co_return;

            if (!launched || !parsed || !parsed->ok)
            {
                self->_status.Text(self->_mode == Mode::Upgrade
                    ? L"更新未完成或已取消，可查看下方终端输出后点击「重新更新」或「关闭」。"
                    : L"检测未通过或已取消，可查看下方终端输出后点击「重新检测」或「关闭」。");
                self->_dialog.IsSecondaryButtonEnabled(true);
                co_return;
            }

            if (self->_mode == Mode::Upgrade)
            {
                self->_status.Text(L"已更新到最新版本：" + parsed->version + L"（可点击「关闭」退出）");
                self->_dialog.IsSecondaryButtonEnabled(true);
                co_return;
            }

            self->_status.Text(L"检测通过，正在添加到当前项目…");
            struct CompleteWait
            {
                wil::unique_handle event{ CreateEventW(nullptr, TRUE, FALSE, nullptr) };
                BootstrapReuseResult result{ BootstrapReuseResult::RegistrationFailed };
                std::optional<OperationError> error;
            };
            const auto wait = std::make_shared<CompleteWait>();
            if (!wait->event)
            {
                self->_status.Text(L"无法完成添加，请点击「重新检测」重试。");
                self->_dialog.IsSecondaryButtonEnabled(true);
                co_return;
            }
            self->_services->CompleteInteractiveBootstrap(
                self->_source,
                self->_kind,
                parsed->executable,
                parsed->version,
                [wait](BootstrapReuseResult r, std::optional<OperationError> err) {
                    wait->result = r;
                    wait->error = std::move(err);
                    SetEvent(wait->event.get());
                });
            co_await winrt::resume_on_signal(wait->event.get());
            co_await ui;
            if (self->_shuttingDown || self->_closed || self->_runGeneration != generation)
                co_return;

            if (wait->result == BootstrapReuseResult::Submitted)
            {
                self->_submitted = true;
                self->_dialog.Hide();
            }
            else
            {
                self->_status.Text(L"添加失败：" + (wait->error ? wait->error->message : std::wstring{ L"请检查客户端状态后重试" }));
                self->_dialog.IsSecondaryButtonEnabled(true);
            }
        }
    };
}

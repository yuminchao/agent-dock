#include "pch.h"
#include "DockBootstrapView.h"
#include "DockSessionIcon.h"
#include "TerminalPage.h"
#include "DockSidebar.h"
#include "DockBotState.h"
#include "DockTreeView.h"
#include "DockProjectSessions.h"
#include "DockAgentPolicy.h"
#include "DockLabels.h"
#include "TabHeaderControl.h"
#include "Remoting.h"
#include "DockHistoryView.h"
#include "DockMemoryView.h"
#include "DockSearch.h"
#include "DockSsh.h"
#include "DockActiveSessions.h"
#include "DockGitBranch.h"
#include "DockLogUpload.h"
#include "DockReviewBridge.h"
#include "DockRemoteSyncCredentials.h"
#include "DockRemoteView.h"
#include "DockCliRuntime.h"
#include "DockServiceHosts.h"
#include <atomic>
#include <cmath>
#include <filesystem>
#include <cwctype>
#include <shlobj.h>
#include <mutex>
#include <map>
#include <set>
#include "../TerminalSettingsAppAdapterLib/TerminalSettings.h"

namespace winrt::TerminalApp::implementation
{
    namespace
    {
        using agent_dock::diagnostics::Level;

        // 仅记录受控字段和错误码。Args: event 为操作，detail 为原因。Returns: 无。Raises: 无。
        void LogSshFailure(std::string_view event, std::wstring_view detail = L"exception") noexcept
        {
            const auto code = wil::ResultFromCaughtException();
            wchar_t fields[160]{};
            swprintf_s(fields, L"reason=%.*s hresult=0x%08X", static_cast<int>(detail.size()), detail.data(), static_cast<unsigned>(code));
            agent_dock::diagnostics::Log(Level::Warn, "ssh", event, fields);
        }

        struct DockDragTicket
        {
            winrt::guid token;
            bool requested{ false };
        };
        std::mutex dockDragMutex;
        std::map<uint64_t, DockDragTicket> dockDragTickets;

        // 从程序目录下的 build-manifest.json 读取当前发行版本号。
        // Returns: 形如 "v0.1.11" 的版本文本；开发目录缺少清单时返回"开发构建（未打包）"。
        std::wstring ReadCurrentDockVersion()
        {
            try
            {
                const auto root = std::filesystem::path{ wil::GetModuleFileNameW<std::wstring>(nullptr) }.parent_path();
                const auto manifestPath = root / L"build-manifest.json";
                if (!std::filesystem::is_regular_file(manifestPath))
                {
                    return L"开发构建（未打包）";
                }
                std::ifstream input{ manifestPath, std::ios::binary };
                Json::Value rootJson;
                Json::CharReaderBuilder builder;
                std::string errs;
                if (input && Json::parseFromStream(builder, input, &rootJson, &errs) &&
                    rootJson.isObject() && rootJson["releaseVersion"].isString())
                {
                    const auto version = rootJson["releaseVersion"].asString();
                    if (!version.empty())
                    {
                        return L"v" + std::wstring{ til::u8u16(version) };
                    }
                }
            }
            catch (...)
            {
            }
            return L"开发构建（未打包）";
        }

        std::atomic_flag dockUpdateBusy;

        // 获取更新脚本共用的本地数据目录。
        // Returns: 用户本地 AppData 下的 AgentDock 目录。
        // Raises: 无法定位本地 AppData 时抛出 HRESULT。
        std::filesystem::path DockUpdateDataRoot()
        {
            wil::unique_cotaskmem_string localAppData;
            THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_NO_PACKAGE_REDIRECTION, nullptr, &localAppData));
            return std::filesystem::path{ localAppData.get() } / L"AgentDock";
        }

        // 校验下载结果，确保清理只作用于 Updates 下本次生成的暂存目录。
        // Args: stage 为脚本返回的 layout 路径，version 为目标发行版本。
        // Returns: 校验后的 .stage-* 目录。
        // Raises: 路径、名称或目录属性不符合暂存约定时抛出异常。
        std::filesystem::path DockStageDirectory(const std::filesystem::path& stage, const std::wstring& version)
        {
            const auto updates = DockUpdateDataRoot() / L"Updates";
            const auto directory = stage.parent_path();
            const auto name = directory.filename().wstring();
            const auto prefix = L".stage-v" + version + L"-";
            THROW_HR_IF(E_INVALIDARG, !stage.is_absolute() || stage.lexically_normal() != stage ||
                                        stage.filename() != L"layout" || directory.parent_path() != updates ||
                                        version.empty() || version.find_first_not_of(L"0123456789.") != std::wstring::npos ||
                                        !name.starts_with(prefix) || name.size() != prefix.size() + 32 ||
                                        name.find_first_not_of(L"0123456789abcdef", prefix.size()) != std::wstring::npos);
            for (const auto& path : { updates.parent_path(), updates, directory, stage })
            {
                const auto attributes = GetFileAttributesW(path.c_str());
                THROW_HR_IF(E_INVALIDARG, attributes == INVALID_FILE_ATTRIBUTES ||
                                            !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
                                            (attributes & FILE_ATTRIBUTE_REPARSE_POINT));
            }
            return directory;
        }

        // 从程序目录外启动独立更新器，使它在宿主退出后仍可继续运行。
        // Args: powershell 为系统 PowerShell，root 为便携包根目录，stage 为新版 layout，version 为目标版本。
        // Returns: 独立更新器的 PID。
        // Raises: 脚本复制或进程创建失败时抛出异常。
        DWORD LaunchDockUpdater(const std::filesystem::path& powershell, const std::filesystem::path& root,
                                const std::filesystem::path& stage, const std::wstring& version)
        {
            const auto dataRoot = DockUpdateDataRoot();
            const auto updaterDirectory = dataRoot / L"Updater";
            const auto rootAttributes = GetFileAttributesW(dataRoot.c_str());
            THROW_HR_IF(E_INVALIDARG, rootAttributes == INVALID_FILE_ATTRIBUTES ||
                                        (rootAttributes & FILE_ATTRIBUTE_REPARSE_POINT));
            std::filesystem::create_directories(updaterDirectory);
            const auto attributes = GetFileAttributesW(updaterDirectory.c_str());
            THROW_HR_IF(E_INVALIDARG, attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT));
            // 每次交接使用独立副本，避免两个便携实例同时确认时覆盖彼此的脚本。
            const auto launchDirectory = updaterDirectory / DockStageDirectory(stage, version).filename();
            THROW_HR_IF(E_FAIL, !std::filesystem::create_directory(launchDirectory));
            const auto script = launchDirectory / L"Apply-ReleaseUpdate.ps1";
            auto cleanupCopy = wil::scope_exit([&] {
                std::error_code error;
                std::filesystem::remove(script, error);
                std::filesystem::remove(launchDirectory, error);
            });
            std::filesystem::copy_file(root / script.filename(), script);

            const auto command = fmt::format(L"\"{}\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"{}\" "
                                             L"-TargetDirectory \"{}\" -StagingDirectory \"{}\" -WaitPid {} -TargetVersion {}",
                                             powershell.native(), script.native(), root.native(), stage.native(), GetCurrentProcessId(), version);
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            wil::unique_process_information process;
            const auto start = [&](DWORD flags) {
                auto commandLine = command;
                return CreateProcessW(powershell.c_str(), commandLine.data(), nullptr, nullptr, FALSE, flags,
                                      nullptr, updaterDirectory.c_str(), &startup, &process);
            };
            // 不可与 DETACHED_PROCESS 组合，否则 Windows PowerShell 5.1 会因无控制台主机而静默退出不执行脚本。
            constexpr DWORD detached = CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP;
            if (!start(CREATE_BREAKAWAY_FROM_JOB | detached))
            {
                THROW_LAST_ERROR_IF(GetLastError() != ERROR_ACCESS_DENIED);
                // 继承的 Job 若会在句柄关闭时结束子进程，则保留当前应用。
                BOOL inJob = FALSE;
                THROW_IF_WIN32_BOOL_FALSE(IsProcessInJob(GetCurrentProcess(), nullptr, &inJob));
                if (inJob)
                {
                    JOBOBJECT_EXTENDED_LIMIT_INFORMATION job{};
                    THROW_IF_WIN32_BOOL_FALSE(QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &job, sizeof(job), nullptr));
                    THROW_HR_IF(E_ACCESSDENIED, (job.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) != 0);
                }
                THROW_IF_WIN32_BOOL_FALSE(start(detached));
            }
            cleanupCopy.release();
            return process.dwProcessId;
        }
    }

    fire_and_forget TerminalPage::_RunDockUpdate(Windows::UI::Xaml::Controls::Button check,
                                               Windows::UI::Xaml::Controls::Button force,
                                               Windows::UI::Xaml::Controls::TextBlock status,
                                               bool download,
                                               std::wstring proxy)
    {
        if (dockUpdateBusy.test_and_set())
        {
            status.Text(L"已有更新操作正在进行。");
            co_return;
        }
        auto resetBusy = wil::scope_exit([] { dockUpdateBusy.clear(); });
        const auto weak = get_weak();
        const auto updatePanel = status.Parent().try_as<Windows::UI::Xaml::FrameworkElement>();
        check.IsEnabled(false);
        force.IsEnabled(false);
        status.Text(download ? L"正在下载并校验…" : L"正在检测更新…");
        const apartment_context ui;
        std::wstring message;
        std::filesystem::path stagingDirectory;
        bool restoreSettings = false;
        try
        {
            co_await resume_background();
            const auto root = std::filesystem::path{ wil::GetModuleFileNameW<std::wstring>(nullptr) }.parent_path();
            const auto script = root / L"Get-ReleaseUpdate.ps1";
            if (download && !std::filesystem::is_regular_file(root / L"build-manifest.json"))
            {
                message = L"开发构建不支持原地更新，请手动下载便携版。";
            }
            else if (!std::filesystem::is_regular_file(script) ||
                     (download && !std::filesystem::is_regular_file(root / L"Apply-ReleaseUpdate.ps1")))
            {
                message = L"此版本未附带更新组件，请从 GitHub Releases 下载便携版。";
            }
            else
            {
                wchar_t system[MAX_PATH]{};
                const auto length = GetSystemDirectoryW(system, ARRAYSIZE(system));
                THROW_HR_IF(E_FAIL, !length || length >= ARRAYSIZE(system));
                const auto powershell = std::filesystem::path{ system } / L"WindowsPowerShell/v1.0/powershell.exe";
                const auto mode = download ? L"-Force" : L"-CheckOnly";
                const std::wstring modeLabel = download ? L"force" : L"check";
                const std::wstring proxyMode = proxy.empty() || proxy == L"system" ? L"system" : L"custom";
                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "updater", "update-start",
                    L"mode=" + modeLabel + L" proxy_mode=" + proxyMode);
                agent_dock::CliProcessRequest request{
                    powershell.wstring(), L"", root.wstring(), {}, download ? 720000u : 45000u, std::nullopt,
                    { L"-NoProfile", L"-NonInteractive", L"-ExecutionPolicy", L"Bypass", L"-File", script.wstring(), mode, L"-AsJson",
                      L"-ProxyEndpoint", proxy, L"-SaveProxy" }
                };
                if (download)
                {
                    request.arguments.emplace_back(L"-StageOnly");
                }
                const auto result = agent_dock::RunCliProcess(request, {});
                Json::Value response;
                Json::Reader reader;
                const bool parsed = result.started && !result.timedOut && !result.exitCode &&
                                    reader.parse(result.standardOutput, response) && response.isObject();
                if (!parsed)
                {
                    const auto stderrPreview = til::u8u16(agent_dock::diagnostics::SingleLine(result.standardError, 512));
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Error, "updater", "update-failed",
                        L"mode=" + modeLabel +
                        L" started=" + std::to_wstring(result.started ? 1 : 0) +
                        L" timed_out=" + std::to_wstring(result.timedOut ? 1 : 0) +
                        L" exit_code=" + std::to_wstring(result.exitCode) +
                        L" win32_error=" + std::to_wstring(result.error) +
                        L" stdout_bytes=" + std::to_wstring(result.standardOutput.size()) +
                        L" stderr_bytes=" + std::to_wstring(result.standardError.size()) +
                        L" stderr=" + std::wstring{ stderrPreview });
                    THROW_HR(E_FAIL);
                }
                if (response["InvalidProxy"].asBool())
                {
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "updater", "update-complete",
                        L"mode=" + modeLabel + L" result=invalid_proxy");
                    message = L"请输入有效的代理 IP 和 1–65535 范围内的端口。";
                }
                else if (response["ProxySaveFailed"].asBool())
                {
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Error, "updater", "update-complete",
                        L"mode=" + modeLabel + L" result=proxy_save_failed");
                    message = L"无法保存代理设置。";
                }
                else if (response["NoRelease"].asBool())
                {
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "updater", "update-complete",
                        L"mode=" + modeLabel + L" result=no_release");
                    message = L"GitHub 暂无稳定版。";
                }
                else if (download)
                {
                    THROW_HR_IF(E_FAIL, !response["Staged"].asBool());
                    const std::wstring version{ til::u8u16(response["Version"].asString()) };
                    const std::filesystem::path layout{ std::wstring{ til::u8u16(response["StagingDirectory"].asString()) } };
                    stagingDirectory = DockStageDirectory(layout, version);
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "updater", "update-complete",
                        L"mode=" + modeLabel + L" result=staged latest=" + version);
                    co_await ui;
                    using namespace Windows::UI::Xaml::Controls;
                    const auto page = weak.get();
                    const auto presenter = page ? page->_dialogPresenter.get() : nullptr;
                    auto choice = ContentDialogResult::None;
                    if (presenter)
                    {
                        // 确认框会关闭设置对话框。取消或启动失败时恢复更新页以显示状态。
                        const auto sidebar = get_self<implementation::DockSidebar>(page->DockNavigation());
                        restoreSettings = page->_dockSettingsOpen && updatePanel &&
                                          sidebar->SettingsContent().Content() == updatePanel;
                        ContentDialog dialog;
                        dialog.Title(box_value(L"更新已就绪（v" + version + L"）"));
                        TextBlock details;
                        details.Text(hstring{ L"新版本 v" + version + L" 已下载并通过 SHA-256 校验。点击「关闭并重启」将退出应用，"
                                              L"运行中的终端会话将会关闭。原地升级完成后应用会自动重启，"
                                              L"并保留 settings、config.ini 与 logs 等本地数据。" });
                        details.TextWrapping(Windows::UI::Xaml::TextWrapping::Wrap);
                        dialog.Content(details);
                        dialog.PrimaryButtonText(L"关闭并重启");
                        dialog.CloseButtonText(L"稍后再说");
                        dialog.DefaultButton(ContentDialogButton::Close);
                        choice = co_await presenter.ShowDialog(dialog);
                    }
                    if (choice == ContentDialogResult::Primary)
                    {
                        message = L"无法启动更新程序，请重试或手动下载便携版。";
                        co_await resume_background();
                        DWORD pid = 0;
                        try
                        {
                            pid = LaunchDockUpdater(powershell, root, layout, version);
                        }
                        catch (...)
                        {
                            agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Error, "updater", "apply-launch-failed",
                                L"error=" + std::to_wstring(to_hresult().value));
                        }
                        if (pid)
                        {
                            stagingDirectory.clear();
                            agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "updater", "apply-launched",
                                L"pid=" + std::to_wstring(pid) + L" target_version=" + version);
                            co_await ui;
                            page->QuitRequested.raise(nullptr, nullptr);
                            resetBusy.release();
                            co_return;
                        }
                    }
                    else
                    {
                        message = L"已取消原地更新，随时可重新点击更新。";
                    }
                }
                else
                {
                    const auto current = to_hstring(response["CurrentVersion"].asString());
                    const auto latest = to_hstring(response["Version"].asString());
                    THROW_HR_IF(E_FAIL, latest.empty());
                    const bool updateAvailable = response["UpdateAvailable"].asBool();
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "updater", "update-complete",
                        L"mode=" + modeLabel + L" result=" + (updateAvailable ? L"update_available" : L"up_to_date") +
                        L" current=" + std::wstring{ current } + L" latest=" + std::wstring{ latest });
                    message = current.empty() ? L"当前版本未知，GitHub 最新版本：" + std::wstring{ latest } :
                              updateAvailable ? L"当前版本：" + std::wstring{ current } + L" · 可更新到 " + std::wstring{ latest } :
                                                L"已是最新版本：" + std::wstring{ current };
                }
            }
        }
        catch (...)
        {
            message = download ? L"更新未完成，请检查网络、代理设置或下载目录。" : L"检测更新失败，请检查网络或代理设置。";
        }
        try
        {
            if (!stagingDirectory.empty())
            {
                co_await resume_background();
                std::error_code cleanupError;
                std::filesystem::remove_all(stagingDirectory, cleanupError);
                if (cleanupError)
                {
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Error, "updater", "stage-cleanup-failed",
                        L"error=" + std::to_wstring(cleanupError.value()));
                }
            }
            co_await ui;
            status.Text(message);
            check.IsEnabled(true);
            force.IsEnabled(true);
            if (const auto page = weak.get(); page && restoreSettings)
            {
                const auto sidebar = get_self<implementation::DockSidebar>(page->DockNavigation());
                sidebar->SettingsContent().Content(updatePanel);
                page->_DockShowSettings();
            }
        }
        catch (...) {}
    }
    void TerminalPage::_DockApplyTerminalAppearance(const winrt::Microsoft::Terminal::Control::TermControl& control, bool force)
    {
        if(!_settings || !control)return;
        const auto theme=get_self<implementation::DockSidebar>(DockNavigation())->PreferredTheme();
        if(theme==Windows::UI::Xaml::ElementTheme::Default)
        {
            control.SetAppearanceColorScheme(nullptr);
            std::erase_if(_dockAppliedAppearances,[&](const auto& entry){return !entry.control.get() || entry.control.get()==control;});
            return;
        }
        const bool light=theme==Windows::UI::Xaml::ElementTheme::Light;
        auto scheme=_settings.GlobalSettings().ColorSchemes().TryLookup(light?L"One Half Light":L"Campbell");
        // 在更新前记录控件身份，阻止 BackgroundBrush 通知再次触发同一配色。
        std::erase_if(_dockAppliedAppearances,[](const auto& applied){return !applied.control.get();});
        auto applied=std::find_if(_dockAppliedAppearances.begin(),_dockAppliedAppearances.end(),[&](const auto& entry){return entry.control.get()==control;});
        if(applied!=_dockAppliedAppearances.end())
        {
            if(!force && applied->theme==theme && applied->scheme==scheme)return;
            applied->theme=theme;applied->scheme=scheme;
        }
        else _dockAppliedAppearances.push_back({winrt::make_weak(control),theme,scheme});
        if(!scheme)
        {
            scheme=Microsoft::Terminal::Settings::Model::ColorScheme{};
            scheme.Background(light?til::color{250,250,250}:til::color{12,12,12});
            scheme.Foreground(light?til::color{40,44,52}:til::color{204,204,204});
            scheme.CursorColor(light?til::color{40,44,52}:til::color{255,255,255});
            scheme.SelectionBackground(light?til::color{191,206,229}:til::color{75,75,75});
        }
        auto temporary=winrt::make_self<winrt::Microsoft::Terminal::Settings::TerminalSettings>();
        temporary->ApplyColorScheme(scheme);
        control.SetAppearanceColorScheme(temporary.try_as<winrt::Microsoft::Terminal::Core::ICoreScheme>());
    }

    void TerminalPage::_DockSubmit(agent_dock::SessionCommand command)
    {
        if (!_dockWorkbench) return;
        if (command.action == agent_dock::SessionAction::Create)
        {
            _DockLaunchSession(std::move(command));
            return;
        }
        GUID id{}; check_hresult(CoCreateGuid(&id));
        command.context.operationId = std::wstring{to_hstring(id)};
        command.context.originWindowId = WindowProperties().WindowId();
        const auto queue = make_weak(Windows::System::DispatcherQueue::GetForCurrentThread());
        const bool refresh = command.action == agent_dock::SessionAction::Refresh;
        const bool selectCreatedProject = command.action == agent_dock::SessionAction::AddWorkspace;
        const bool renameSession = command.action == agent_dock::SessionAction::RenameSession;
        _dockWorkbench->Submit(std::move(command), [weak = get_weak(), queue, selectCreatedProject, refresh, renameSession](auto result) {
            if (const auto dispatcher = queue.get()) dispatcher.TryEnqueue([weak, result, selectCreatedProject, refresh, renameSession] {
                if (const auto self = weak.get(); self && result.ok && selectCreatedProject)
                    self->_dockWorkbench->SelectWorkspaceView(self->WindowProperties().WindowId(), result.context.target.workspaceId);
                if (const auto self = weak.get(); self && refresh && result.ok)
                    get_self<implementation::DockSidebar>(self->DockNavigation())->StatusText().Text(L"会话同步完成");
                if (const auto self = weak.get(); self && renameSession && result.ok)
                    get_self<implementation::DockSidebar>(self->DockNavigation())->StatusText().Text(L"会话已重命名");
                if (const auto self = weak.get(); self && result.error)
                {
                    if (refresh && result.error->code == L"catalog_superseded") return;
                    const auto message = refresh ?
                        hstring{ L"会话同步未完成，请检查本机 Agent 会话目录及日志（" + result.error->code + L"）" } :
                        renameSession ? hstring{ L"会话重命名或同步未完成（" + result.error->code + L"）" } :
                                        hstring{ result.error->message };
                    if (refresh)
                        agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Error, "sidebar", "session-sync-error",
                            L"operation=" + result.context.operationId + L" message=" + std::wstring{ message });
                    get_self<implementation::DockSidebar>(self->DockNavigation())->StatusText().Text(message);
                }
            });
        });
    }
    void TerminalPage::_DockDismissSessionOpening()
    {
        if (!_dockPendingSession) return;
        _dockPendingSession.reset();
        _dockSessionOpeningFailed = false;
        DockSessionProgress().IsActive(false);
        DockSessionOpening().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
        TabContent().IsHitTestVisible(true);
    }

    bool TerminalPage::_DockWantsSession(const agent_dock::OperationContext& operation) const
    {
        if (!_dockPendingSession || _dockSessionOpeningFailed) return false;
        const auto& pending = _dockPendingSession->context;
        return pending.operationId == operation.operationId ||
               (!pending.target.appSessionId.empty() && pending.target.appSessionId == operation.target.appSessionId);
    }

    void TerminalPage::_DockLaunchSession(agent_dock::SessionCommand command, std::wstring openingTitle)
    {
        if (!_dockWorkbench) return;
        using Windows::UI::Xaml::Visibility;
        GUID operation{};
        check_hresult(CoCreateGuid(&operation));
        command.context.operationId = std::wstring{ to_hstring(operation) };
        command.context.originWindowId = WindowProperties().WindowId();
        command.context.foregroundRequested = true;
        _dockPendingSession = command;
        _dockSessionOpeningFailed = false;
        const std::wstring title = !openingTitle.empty()
            ? std::move(openingTitle)
            : (command.action == agent_dock::SessionAction::Create ? L"正在启动会话…" : L"正在恢复会话…");
        DockSessionOpeningTitle().Text(winrt::hstring{ title });
        DockSessionOpeningDetail().Text(L"");
        DockSessionRetry().Visibility(Visibility::Collapsed);
        DockSessionProgress().Visibility(Visibility::Visible);
        DockSessionProgress().IsActive(true);
        DockSessionOpening().Visibility(Visibility::Visible);
        TabContent().IsHitTestVisible(false);
        DockSessionBack().Focus(Windows::UI::Xaml::FocusState::Programmatic);
        _RefreshDock();

        const auto queue = make_weak(Windows::System::DispatcherQueue::GetForCurrentThread());
        _dockWorkbench->Submit(std::move(command), [weak = get_weak(), queue](auto result) {
            if (const auto dispatcher = queue.get()) dispatcher.TryEnqueue([weak, result = std::move(result)] {
                const auto self = weak.get();
                if (!self || !self->_dockPendingSession ||
                    self->_dockPendingSession->context.operationId != result.context.operationId) return;
                if (result.ok)
                {
                    self->_DockDismissSessionOpening();
                    self->_DockSyncSelectedTab(self->_GetFocusedTab(), true);
                    self->_FocusCurrentTab(true);
                    return;
                }
                self->_dockSessionOpeningFailed = true;
                self->_dockPendingSession->context.target = result.context.target;
                const std::wstring_view code = result.error ? std::wstring_view{ result.error->code } : std::wstring_view{};
                const auto detail = code == L"native_identity_unknown" ? L"无法确认客户端的原生会话，当前会话暂时无法恢复。" :
                                    code == L"instance_stopped" ? L"客户端在终端就绪前退出。" :
                                    code == L"closing" ? L"会话正在关闭，请稍后重试。" :
                                    code == L"prepare_timeout" ? L"客户端响应超时（系统繁忙或 CLI 启动较慢），请稍后重试。" :
                                    code.starts_with(L"prepare") ? L"客户端启动准备失败，请检查客户端配置。" :
                                    code.starts_with(L"open") ? L"无法打开会话的终端。" :
                                    L"无法打开会话，请检查项目和客户端配置。";
                self->DockSessionOpeningTitle().Text(L"会话打开失败");
                self->DockSessionOpeningDetail().Text(detail);
                self->DockSessionProgress().IsActive(false);
                self->DockSessionProgress().Visibility(Visibility::Collapsed);
                self->DockSessionRetry().Visibility(code == L"native_identity_unknown" ? Visibility::Collapsed : Visibility::Visible);
            });
        });
    }

    void TerminalPage::_DockRestartSession(agent_dock::SessionKey key, bool hasNativeId)
    {
        if (!_dockWorkbench) return;
        using Windows::UI::Xaml::Visibility;
        GUID operation{};
        check_hresult(CoCreateGuid(&operation));
        agent_dock::SessionCommand closeCommand{ agent_dock::SessionAction::Close, { std::wstring{ to_hstring(operation) }, key, WindowProperties().WindowId(), true } };
        _dockPendingSession = closeCommand;
        _dockSessionOpeningFailed = false;
        DockSessionOpeningTitle().Text(L"正在重启会话…");
        DockSessionOpeningDetail().Text(L"");
        DockSessionRetry().Visibility(Visibility::Collapsed);
        DockSessionProgress().Visibility(Visibility::Visible);
        DockSessionProgress().IsActive(true);
        DockSessionOpening().Visibility(Visibility::Visible);
        TabContent().IsHitTestVisible(false);
        DockSessionBack().Focus(Windows::UI::Xaml::FocusState::Programmatic);
        _RefreshDock();

        const auto queue = make_weak(Windows::System::DispatcherQueue::GetForCurrentThread());
        _dockWorkbench->Submit(std::move(closeCommand), [weak = get_weak(), queue, key = std::move(key), hasNativeId](auto result) {
            if (const auto dispatcher = queue.get()) dispatcher.TryEnqueue([weak, key, hasNativeId, result = std::move(result)] {
                const auto self = weak.get();
                if (!self || !self->_dockPendingSession ||
                    self->_dockPendingSession->context.operationId != result.context.operationId) return;
                if (!result.ok)
                {
                    self->_dockSessionOpeningFailed = true;
                    const std::wstring_view code = result.error ? std::wstring_view{ result.error->code } : std::wstring_view{};
                    const auto detail = code == L"closing" ? L"会话正在关闭，请稍后重试。" :
                                        code == L"close_cancelled" ? L"会话关闭已取消。" :
                                        L"无法关闭当前会话，请稍后重试。";
                    self->DockSessionOpeningTitle().Text(L"会话重启失败");
                    self->DockSessionOpeningDetail().Text(detail);
                    self->DockSessionProgress().IsActive(false);
                    self->DockSessionProgress().Visibility(Visibility::Collapsed);
                    self->DockSessionRetry().Visibility(Visibility::Visible);
                    return;
                }
                if (hasNativeId)
                {
                    self->_DockLaunchSession({ agent_dock::SessionAction::Activate, { {}, key, 0 } }, L"正在重启会话…");
                }
                else
                {
                    self->_DockLaunchSession({ agent_dock::SessionAction::Create, { {}, { key.workspaceId, key.agentId, {} }, 0 } }, L"正在重启会话…");
                }
            });
        });
    }

    void TerminalPage::_DockActivate(agent_dock::SessionKey key, bool selectWorkspace, bool foreground)
    {
        if (!_dockWorkbench) return;
        _dockProjectExpansion[key.workspaceId] = true;
        if (selectWorkspace)
        {
            if (key.workspaceId != _dockActiveWorkspace)
                _dockWorkbench->SelectWorkspaceView(WindowProperties().WindowId(), key.workspaceId);
            _dockWorkbench->SelectAgentView(WindowProperties().WindowId(), key.workspaceId, key.agentId);
        }
        for (const auto& workspace : _dockWorkbenchSnapshot.workspaces)
            for (const auto& agent : workspace.agents)
                for (const auto& session : agent.sessions)
                {
                    if (session.key.appSessionId == key.appSessionId && session.status.phase == agent_dock::InstancePhase::Running)
                    {
                        if (foreground)
                        {
                            _DockDismissSessionOpening();
                            _HideDockHome(true);
                            for (const auto& [node, recent] : _dockRecentSessionNodes)
                                if (recent.appSessionId == key.appSessionId) { _dockSidebarPresenter.Select(node); break; }
                        }
                        GUID id{};
                        check_hresult(CoCreateGuid(&id));
                        _dockWorkbench->Activate(std::move(key), WindowProperties().WindowId(), std::wstring{to_hstring(id)});
                        return;
                    }
                }
        if (!foreground)
        {
            GUID operation{};
            check_hresult(CoCreateGuid(&operation));
            agent_dock::SessionCommand command{
                agent_dock::SessionAction::Activate,
                { std::wstring{ to_hstring(operation) }, std::move(key), WindowProperties().WindowId(), false }
            };
            _dockWorkbench->Submit(std::move(command));
            return;
        }
        _DockLaunchSession({agent_dock::SessionAction::Activate, {{}, std::move(key), 0}});
    }
    // 连接独立助手入口与设置菜单。配置失败时允许从设置重试。
    // Raises: XAML 初始化错误。
    void TerminalPage::_InitializeBotSidebar()
    {
        using namespace agent_dock;
        using Windows::UI::Xaml::Visibility;
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        const auto weak = get_weak();
        const auto label = [](const std::wstring& id) -> hstring {
            if (id == L"codex") return L"Codex";
            if (id == L"claude-code") return L"Claude Code";
            if (id == L"antigravity") return L"Antigravity";
            if (id == L"opencode") return L"OpenCode";
            if (id == L"dsh") return L"DSH";
            return L"选择 Agent";
        };
        const auto agentKindForId = [](const std::wstring& id) -> std::optional<AgentKind> {
            if (id == L"codex") return AgentKind::Codex;
            if (id == L"claude-code") return AgentKind::ClaudeCode;
            if (id == L"antigravity") return AgentKind::Antigravity;
            if (id == L"opencode") return AgentKind::OpenCode;
            if (id == L"dsh") return AgentKind::Dsh;
            return std::nullopt;
        };
        const auto notify = [weak, label, agentKindForId](std::wstring message) {
            if (const auto page = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
                try
                {
                    const auto state = LoadBotState();
                    const auto name = label(state.agent);
                    if (const auto kind = agentKindForId(state.agent))
                    {
                        nav->BotAgentIconHost().Content(agent_dock::CreateDockAgentHeaderIcon(*kind));
                        nav->BotAgentSwitchButton().Visibility(Visibility::Visible);
                        nav->BotAgentLabel().Visibility(Visibility::Collapsed);
                        Windows::UI::Xaml::Controls::ToolTipService::SetToolTip(nav->BotAgentSwitchButton(), box_value(hstring{ L"切换助手 Agent（当前：" + std::wstring{ name } + L"）" }));
                        Windows::UI::Xaml::Automation::AutomationProperties::SetName(nav->BotAgentSwitchButton(), hstring{ L"切换助手 Agent，" + std::wstring{ name } });
                        Windows::UI::Xaml::Controls::ToolTipService::SetToolTip(nav->BotButton(), box_value(hstring{ L"我的助手 · " + std::wstring{ name } }));
                        Windows::UI::Xaml::Automation::AutomationProperties::SetName(nav->BotButton(), hstring{ L"我的助手，" + std::wstring{ name } });
                    }
                    else
                    {
                        nav->BotAgentIconHost().Content(nullptr);
                        nav->BotAgentSwitchButton().Visibility(Visibility::Collapsed);
                        nav->BotAgentLabel().Text(name);
                        nav->BotAgentLabel().Visibility(Visibility::Visible);
                        Windows::UI::Xaml::Controls::ToolTipService::SetToolTip(nav->BotButton(), box_value(hstring{ L"我的助手" }));
                        Windows::UI::Xaml::Automation::AutomationProperties::SetName(nav->BotButton(), L"我的助手");
                    }
                    nav->BotButton().IsEnabled(true);
                    if (!state.pendingAgent.empty() && message.empty())
                        message = L"请先恢复原助手，再从设置确认交接。";
                    // 同步「自动化」行右侧 Agent 图标（默认继承助手 Agent，支持独立切换）。
                    const auto autoState = LoadAutomationBotState();
                    const auto autoName = label(autoState.agent);
                    if (const auto autoKind = agentKindForId(autoState.agent))
                    {
                        nav->AutomationAgentIconHost().Content(agent_dock::CreateDockAgentHeaderIcon(*autoKind));
                        nav->AutomationAgentSwitchButton().Visibility(Visibility::Visible);
                        Windows::UI::Xaml::Controls::ToolTipService::SetToolTip(nav->AutomationAgentSwitchButton(), box_value(hstring{ L"切换自动化 Agent（当前：" + std::wstring{ autoName } + L"）" }));
                        Windows::UI::Xaml::Automation::AutomationProperties::SetName(nav->AutomationAgentSwitchButton(), hstring{ L"切换自动化 Agent，" + std::wstring{ autoName } });
                        Windows::UI::Xaml::Controls::ToolTipService::SetToolTip(nav->AutomationButton(), box_value(hstring{ L"自动化 · " + std::wstring{ autoName } + L"（左键查看上下文，右键管理定时任务）" }));
                    }
                    else
                    {
                        nav->AutomationAgentIconHost().Content(nullptr);
                        nav->AutomationAgentSwitchButton().Visibility(Visibility::Collapsed);
                        Windows::UI::Xaml::Controls::ToolTipService::SetToolTip(nav->AutomationButton(), box_value(L"自动化（左键查看上下文，右键管理定时任务）"));
                    }
                }
                catch (...)
                {
                    nav->BotButton().IsEnabled(false);
                    nav->BotAgentIconHost().Content(nullptr);
                    nav->BotAgentSwitchButton().Visibility(Visibility::Collapsed);
                    nav->BotAgentLabel().Text(L"配置错误");
                    nav->BotAgentLabel().Visibility(Visibility::Visible);
                    message = L"无法读取助手配置，请检查 bot.json 和目录权限后从助手设置重试。";
                }
                if (!message.empty()) nav->StatusText().Text(message);
            }
        };
        notify({});
        sidebar->BotButton().Click([weak](auto&&, auto&&) {
            if (const auto page = weak.get()) page->_DockTriggerBot();
        });
        sidebar->AutomationButton().Click([weak](auto&&, auto&&) {
            if (const auto page = weak.get()) page->_DockTriggerAutomation();
        });
        sidebar->AutomationManageMenuItem().Click([weak](auto&&, auto&&) {
            if (const auto page = weak.get()) page->_DockShowAutomationDialog(false);
        });
        sidebar->AutomationViewQueueMenuItem().Click([weak](auto&&, auto&&) {
            if (const auto page = weak.get()) page->_DockShowAutomationDialog(true);
        });
        sidebar->AutomationClearQueueMenuItem().Click([weak](auto&&, auto&&) {
            if (const auto page = weak.get()) page->_DockClearBotQueueDialog();
        });
        sidebar->BotViewQueueMenuItem().Click([weak](auto&&, auto&&) {
            if (const auto page = weak.get()) page->_DockShowAutomationDialog(true);
        });
        sidebar->BotClearQueueMenuItem().Click([weak](auto&&, auto&&) {
            if (const auto page = weak.get()) page->_DockClearBotQueueDialog();
        });
        // 为「自动化」独立会话提供与「我的助手」一致的 Agent 切换菜单。
        sidebar->AutomationAgentSwitchMenu().Opening([weak, notify](auto&&, auto&&) {
            const auto page = weak.get();
            if (!page) return;
            const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
            const auto items = nav->AutomationAgentSwitchMenu().Items();
            items.Clear();
            notify({});
            try
            {
                const auto state = LoadAutomationBotState();
                const auto& paths = page->_dockWorkbenchSnapshot.botExecutables;
                const std::wstring currentAgent = state.agent;
                for (const auto& option : agent_dock::EnabledDockAgents)
                {
                    const std::wstring targetId{ option.id };
                    const std::wstring targetName{ option.name };
                    const auto pathIt = paths.find(targetId);
                    const bool detected = pathIt != paths.end() && !pathIt->second.empty();
                    const bool isCurrent = (targetId == currentAgent);
                    Windows::UI::Xaml::Controls::MenuFlyoutItem item;
                    std::wstring text = targetName;
                    if (isCurrent) text += L"（当前）";
                    else if (!detected) text += L"（未检测到）";
                    item.Text(hstring{ text });
                    item.IsEnabled(detected);
                    auto agentIcon = agent_dock::CreateDockAgentMenuIcon(option.kind);
                    if (!detected) agentIcon.Opacity(0.45);
                    item.Icon(agentIcon);
                    Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(item, hstring{ std::wstring{ L"DockAutomationSwitchAgent_" } + option.id });
                    if (detected && !isCurrent)
                    {
                        const std::wstring executable = pathIt->second;
                        item.Click([weak, executable, targetId, targetName, notify](auto&&, auto&&) {
                            const auto self = weak.get();
                            if (!self) return;
                            try
                            {
                                if (self->_dockAutomationBot)
                                {
                                    self->_DockConfirmSwitchAutomationAgent(executable, targetId, targetName, notify);
                                    return;
                                }
                                bool occupied{};
                                UpdateBotState(AutomationBotDirectory(), [&](BotState& st) {
                                    occupied = AutomationBotWindowOwned();
                                    if (occupied) return false;
                                    st.SwitchDirectly(targetId);
                                    return true;
                                });
                                if (occupied)
                                {
                                    notify(L"请在运行自动化会话的窗口切换 Agent。");
                                    return;
                                }
                                notify(L"已切换自动化 Agent 为 " + targetName + L"。");
                            }
                            catch (...)
                            {
                                notify(L"切换自动化 Agent 失败，请检查 CLI 和目录权限。");
                            }
                        });
                    }
                    items.Append(item);
                }
            }
            catch (...)
            {
                notify(L"自动化配置不可用，请检查 bots/automation/bot.json。");
            }
        });
        // 复用新增 Agent 菜单样式（仅含 Agent，不含终端与 SSH），供「我的助手」切换 Agent。
        sidebar->BotAgentSwitchMenu().Opening([weak, notify](auto&&, auto&&) {
            const auto page = weak.get();
            if (!page) return;
            const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
            const auto items = nav->BotAgentSwitchMenu().Items();
            items.Clear();
            notify({});
            try
            {
                const auto state = LoadBotState();
                const auto& paths = page->_dockWorkbenchSnapshot.botExecutables;
                const std::wstring currentAgent = state.pendingAgent.empty() ? state.agent : state.pendingAgent;
                for (const auto& option : agent_dock::EnabledDockAgents)
                {
                    const std::wstring targetId{ option.id };
                    const std::wstring targetName{ option.name };
                    const auto pathIt = paths.find(targetId);
                    const bool detected = pathIt != paths.end() && !pathIt->second.empty();
                    const bool isCurrent = (targetId == currentAgent);
                    Windows::UI::Xaml::Controls::MenuFlyoutItem item;
                    std::wstring text = targetName;
                    if (isCurrent) text += L"（当前）";
                    else if (!detected) text += L"（未检测到）";
                    item.Text(hstring{ text });
                    const bool enabled = detected && !page->_dockCandidate;
                    item.IsEnabled(enabled);
                    auto agentIcon = agent_dock::CreateDockAgentMenuIcon(option.kind);
                    if (!enabled) agentIcon.Opacity(0.45);
                    item.Icon(agentIcon);
                    Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(item, hstring{ std::wstring{ L"DockBotSwitchAgent_" } + option.id });
                    if (enabled && !isCurrent)
                    {
                        const std::wstring executable = pathIt->second;
                        item.Click([weak, executable, targetId, targetName, notify](auto&&, auto&&) {
                            const auto self = weak.get();
                            if (!self) return;
                            try
                            {
                                if (self->_dockBot)
                                {
                                    self->_DockConfirmSwitchBotAgent(executable, targetId, targetName, notify);
                                    return;
                                }
                                bool occupied{};
                                UpdateBotState(DefaultBotDirectory(), [&](BotState& st) {
                                    occupied = BotWindowOwned();
                                    if (occupied) return false;
                                    st.SwitchDirectly(targetId);
                                    return true;
                                });
                                if (occupied)
                                {
                                    notify(L"请在运行助手的窗口切换 Agent。");
                                    return;
                                }
                                notify(L"已切换助手 Agent 为 " + targetName + L"。");
                            }
                            catch (...)
                            {
                                notify(L"切换助手 Agent 失败，请检查 CLI 和助手目录权限。");
                            }
                        });
                    }
                    items.Append(item);
                }
                if (page->_dockCandidate)
                {
                    items.Append(Windows::UI::Xaml::Controls::MenuFlyoutSeparator{});
                    Windows::UI::Xaml::Controls::MenuFlyoutItem cancelItem;
                    cancelItem.Text(L"取消当前交接");
                    cancelItem.Click([weak, notify](auto&&, auto&&) {
                        if (const auto self = weak.get(); self && self->_dockCandidate)
                        {
                            self->_DockCancelBotTransfer();
                            notify(L"已取消交接。");
                        }
                    });
                    items.Append(cancelItem);
                }
            }
            catch (...)
            {
                notify(L"助手配置不可用，请检查 bot.json。");
            }
        });
    }

    // 运行中切换自动化 Agent 前弹出二次确认框。
    safe_void_coroutine TerminalPage::_DockConfirmSwitchAutomationAgent(std::wstring executable,
                                                                        std::wstring targetAgent,
                                                                        std::wstring targetName,
                                                                        std::function<void(std::wstring)> notify)
    {
        const auto weak = get_weak();
        Windows::UI::Xaml::Controls::ContentDialog dialog;
        dialog.Title(box_value(L"切换自动化 Agent"));
        dialog.Content(box_value(hstring{ L"「自动化」独立会话当前正在运行，是否切换到 " + targetName + L" 并重新打开？" }));
        dialog.PrimaryButtonText(L"切换");
        dialog.CloseButtonText(L"取消");
        dialog.DefaultButton(Windows::UI::Xaml::Controls::ContentDialogButton::Primary);
        dialog.RequestedTheme(RequestedTheme());
        dialog.XamlRoot(XamlRoot());
        try
        {
            const auto result = co_await dialog.ShowAsync();
            const auto self = weak.get();
            if (!self || result != Windows::UI::Xaml::Controls::ContentDialogResult::Primary) co_return;
            if (self->_dockAutomationBot)
            {
                self->_DockSwitchAutomationAgent(std::move(executable), std::move(targetAgent), std::move(notify));
            }
            else
            {
                bool occupied{};
                agent_dock::UpdateBotState(agent_dock::AutomationBotDirectory(), [&](agent_dock::BotState& st) {
                    occupied = agent_dock::AutomationBotWindowOwned();
                    if (occupied) return false;
                    st.SwitchDirectly(targetAgent);
                    return true;
                });
                if (occupied) notify(L"请在运行自动化会话的窗口切换 Agent。");
                else notify(L"已切换自动化 Agent 为 " + targetName + L"。");
            }
        }
        catch (...)
        {
            notify(L"切换自动化 Agent 失败，请稍后重试。");
        }
    }

    // 运行中切换助手 Agent 前弹出二次确认框，用户确认后触发交接。
    safe_void_coroutine TerminalPage::_DockConfirmSwitchBotAgent(std::wstring executable,
                                                                 std::wstring targetAgent,
                                                                 std::wstring targetName,
                                                                 std::function<void(std::wstring)> notify)
    {
        const auto weak = get_weak();
        Windows::UI::Xaml::Controls::ContentDialog dialog;
        dialog.Title(box_value(L"切换助手 Agent"));
        dialog.Content(box_value(hstring{ L"「我的助手」当前正在运行，是否切换到 " + targetName + L" 并接续上下文？" }));
        dialog.PrimaryButtonText(L"切换");
        dialog.CloseButtonText(L"取消");
        dialog.DefaultButton(Windows::UI::Xaml::Controls::ContentDialogButton::Primary);
        dialog.RequestedTheme(RequestedTheme());
        dialog.XamlRoot(XamlRoot());
        try
        {
            const auto result = co_await dialog.ShowAsync();
            const auto self = weak.get();
            if (!self || result != Windows::UI::Xaml::Controls::ContentDialogResult::Primary) co_return;
            if (self->_dockBot)
            {
                self->_DockSwitchBotAgent(std::move(executable), std::move(targetAgent), std::move(notify));
            }
            else
            {
                bool occupied{};
                agent_dock::UpdateBotState(agent_dock::DefaultBotDirectory(), [&](agent_dock::BotState& st) {
                    occupied = agent_dock::BotWindowOwned();
                    if (occupied) return false;
                    st.SwitchDirectly(targetAgent);
                    return true;
                });
                if (notify) notify(occupied ? L"请在运行助手的窗口切换 Agent。" : (L"已切换助手 Agent 为 " + targetName + L"。"));
            }
        }
        catch (...)
        {
            if (notify) notify(L"切换助手 Agent 失败，请稍后重试。");
        }
    }

    // 加载用户登记并连接弱引用事件；加载错误仅显示，不保存覆盖原文件。
    // Raises: XAML 初始化错误。
    void TerminalPage::_InitializeDock()
    {
        _InitializeBotSidebar();
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        DockSessionBack().Click([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->_DockDismissSessionOpening();
                self->_RefreshDock();
                self->_FocusCurrentTab(true);
            }
        });
        DockSessionRetry().Click([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get(); self && self->_dockPendingSession && self->_dockSessionOpeningFailed)
            {
                auto retry = *self->_dockPendingSession;
                if (retry.action == agent_dock::SessionAction::Close)
                {
                    bool hasNativeId{};
                    for (const auto& workspace : self->_dockWorkbenchSnapshot.workspaces)
                        if (workspace.id == retry.context.target.workspaceId)
                            for (const auto& agent : workspace.agents)
                                for (const auto& session : agent.sessions)
                                    if (session.key.appSessionId == retry.context.target.appSessionId)
                                        hasNativeId = !session.nativeId.empty();
                    self->_DockRestartSession(retry.context.target, hasNativeId);
                    return;
                }
                if (!retry.context.target.appSessionId.empty()) retry.action = agent_dock::SessionAction::Activate;
                self->_DockLaunchSession(std::move(retry));
            }
        });

        sidebar->ThemeSelectionChanged=[weak=get_weak()](const auto theme) {
            if(const auto self=weak.get())
            {
                self->RequestedTheme(theme);
                if(self->DockThemeChanged)self->DockThemeChanged(theme);
                self->_updateThemeColors();
            }
        };
        if(sidebar->PreferredTheme()!=Windows::UI::Xaml::ElementTheme::Default)RequestedTheme(sidebar->PreferredTheme());
        sidebar->GlobalSearchBox().TextChanged([weak = get_weak()](const auto& sender, const Windows::UI::Xaml::Controls::AutoSuggestBoxTextChangedEventArgs& args) {
            if (args.Reason() == Windows::UI::Xaml::Controls::AutoSuggestionBoxTextChangeReason::UserInput)
                if (const auto self = weak.get()) self->_DockUpdateSearch(std::wstring{ sender.Text() });
        });
        sidebar->GlobalSearchBox().QuerySubmitted([weak = get_weak()](auto&&, const Windows::UI::Xaml::Controls::AutoSuggestBoxQuerySubmittedEventArgs& args) {
            if (const auto self = weak.get()) self->_DockNavigateSearch(args.ChosenSuggestion());
        });

        // 设置页共用同一对话框；页面切换保留草稿和服务能力，关闭时统一释放。
        // Args: 菜单事件来自本窗口。Returns: 无。Raises: 错误由页面状态呈现。
        struct SettingsState
        {
            std::shared_ptr<agent_dock::memory_ui::View> memory;
            std::shared_ptr<agent_dock::history_ui::View> history;
            Windows::UI::Xaml::UIElement memoryContent{nullptr}, historyContent{nullptr};
            int pendingMenu{};
        };
        auto settingsState = std::make_shared<SettingsState>();
        sidebar->SettingsScroll().SizeChanged([weak = get_weak()](auto&&, const Windows::UI::Xaml::SizeChangedEventArgs& args) {
            if (const auto self = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(self->DockNavigation());
                // 预览按可用宽度换行，窄窗口保留容纳操作项的最小宽度。
                nav->SettingsPreview().Width(std::max(360.0, static_cast<double>(args.NewSize().Width) - 16.0));
            }
        });
        sidebar->RemoteSettingsRequested = [weak = get_weak()] {
            if (const auto page = weak.get())
            {
                page->_DockShowSettings();
                get_self<implementation::DockSidebar>(page->DockNavigation())->ShowRemoteSyncPanel();
            }
        };
        sidebar->SettingsButton().Click([weak=get_weak()](auto&&,auto&&) {
            if(auto self=weak.get()) {
                get_self<implementation::DockSidebar>(self->DockNavigation())->ReloadSettingsFromDisk(true);
                self->_DockShowSettings();
            }
        });
        sidebar->SessionPreviewLimitChanged = [weak = get_weak()](uint32_t) {
            if (const auto self = weak.get()) self->_QueueDockRefresh();
        };
        sidebar->AppearanceButton().Click([weak=get_weak()](auto&&,auto&&) {
            if(auto self=weak.get()) { const auto nav=get_self<implementation::DockSidebar>(self->DockNavigation()); nav->SettingsContent().Content(nav->AppearancePanel()); }
        });
        {
            using namespace Windows::UI::Xaml;
            using namespace Windows::UI::Xaml::Controls;
            StackPanel panel;
            panel.Spacing(16);
            panel.MaxWidth(720);
            panel.HorizontalAlignment(HorizontalAlignment::Left);

            StackPanel header;
            header.Spacing(4);
            TextBlock title;
            title.Text(L"更新与代理");
            title.FontSize(22);
            title.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
            TextBlock subtitle;
            subtitle.Text(L"检查 GitHub 最新稳定版或配置更新下载使用的 HTTP 代理");
            subtitle.FontSize(12);
            subtitle.Opacity(0.68);
            subtitle.TextWrapping(TextWrapping::Wrap);
            header.Children().Append(title);
            header.Children().Append(subtitle);
            panel.Children().Append(header);

            const auto cardStyle = sidebar->Resources().Lookup(box_value(L"DockSettingsCardStyle")).as<Windows::UI::Xaml::Style>();

            // 卡片 1：版本与更新操作
            Border versionCard;
            versionCard.Style(cardStyle);
            StackPanel versionStack;
            versionStack.Spacing(12);
            TextBlock currentVersion;
            currentVersion.Text(hstring{ L"当前版本：" + ReadCurrentDockVersion() });
            currentVersion.FontSize(14);
            currentVersion.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
            currentVersion.IsTextSelectionEnabled(true);
            Automation::AutomationProperties::SetAutomationId(currentVersion, L"DockCurrentVersion");
            versionStack.Children().Append(currentVersion);

            StackPanel actions;
            actions.Orientation(Orientation::Horizontal);
            actions.Spacing(8);
            Button check, force;
            check.Content(box_value(L"检测更新"));
            if (Application::Current().Resources().HasKey(box_value(L"AccentButtonStyle")))
            {
                check.Style(Application::Current().Resources().Lookup(box_value(L"AccentButtonStyle")).as<Windows::UI::Xaml::Style>());
            }
            force.Content(box_value(L"强制更新"));
            Automation::AutomationProperties::SetAutomationId(check, L"DockCheckUpdate");
            Automation::AutomationProperties::SetAutomationId(force, L"DockForceUpdate");
            actions.Children().Append(check);
            actions.Children().Append(force);
            versionStack.Children().Append(actions);

            TextBlock status;
            status.FontSize(12);
            status.Opacity(0.85);
            status.TextWrapping(TextWrapping::Wrap);
            status.IsTextSelectionEnabled(true);
            Automation::AutomationProperties::SetLiveSetting(status, Automation::Peers::AutomationLiveSetting::Polite);
            versionStack.Children().Append(status);
            versionCard.Child(versionStack);
            panel.Children().Append(versionCard);

            // 卡片 2：HTTP 更新代理
            Border proxyCard;
            proxyCard.Style(cardStyle);
            StackPanel proxyStack;
            proxyStack.Spacing(10);
            TextBlock proxyTitle;
            proxyTitle.Text(L"HTTP 更新代理");
            proxyTitle.FontSize(14);
            proxyTitle.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
            proxyStack.Children().Append(proxyTitle);

            Grid proxyGrid;
            proxyGrid.ColumnSpacing(12);
            ColumnDefinition pc0, pc1;
            pc0.Width(GridLength{ 3, GridUnitType::Star });
            pc1.Width(GridLength{ 1, GridUnitType::Star });
            proxyGrid.ColumnDefinitions().Append(pc0);
            proxyGrid.ColumnDefinitions().Append(pc1);

            TextBox proxyAddress, proxyPort;
            proxyAddress.Header(box_value(L"代理 IP / 主机"));
            proxyAddress.PlaceholderText(L"留空使用系统设置");
            proxyAddress.MaxLength(45);
            proxyPort.Header(box_value(L"端口"));
            proxyPort.PlaceholderText(L"例如 7890");
            proxyPort.MaxLength(5);
            Grid::SetColumn(proxyAddress, 0);
            Grid::SetColumn(proxyPort, 1);
            proxyGrid.Children().Append(proxyAddress);
            proxyGrid.Children().Append(proxyPort);
            proxyStack.Children().Append(proxyGrid);
            proxyCard.Child(proxyStack);
            panel.Children().Append(proxyCard);

            const auto syncProxyFields = [proxyAddress, proxyPort](const agent_dock::DockSettings& s) {
                proxyAddress.Text(hstring{ s.update.proxyHost });
                proxyPort.Text(hstring{ s.update.proxyPort });
            };
            syncProxyFields(sidebar->Settings());
            sidebar->SettingsChanged = [weak = get_weak(), syncProxyFields](const agent_dock::DockSettings& s) {
                syncProxyFields(s);
                if (const auto self = weak.get())
                {
                    if (self->_dockSettingsOverlayCard)
                    {
                        const auto nav = get_self<implementation::DockSidebar>(self->DockNavigation());
                        self->_dockSettingsOverlayCard.RequestedTheme(nav->SettingsDialog().RequestedTheme());
                    }
                    self->_DockApplyRemoteSyncSettings(s);
                    self->_QueueDockRefresh();
                }
            };
            const auto run = [weak = get_weak(), checkWeak = make_weak(check), forceWeak = make_weak(force),
                              statusWeak = make_weak(status), proxyAddress, proxyPort](bool download) {
                const auto c = checkWeak.get(), f = forceWeak.get();
                const auto status = statusWeak.get();
                if (!c || !f || !status) return;
                const std::wstring address{ proxyAddress.Text() };
                const std::wstring port{ proxyPort.Text() };
                if (address.empty() != port.empty())
                {
                    status.Text(L"请同时填写代理 IP 和端口，或将两项留空。");
                    return;
                }
                if (const auto page = weak.get())
                {
                    try
                    {
                        get_self<implementation::DockSidebar>(page->DockNavigation())->UpdateSettings([&](agent_dock::DockSettings& s) {
                            s.update.proxyHost = address;
                            s.update.proxyPort = port;
                        });
                    }
                    catch (...) { }
                    const auto host = address.find(L':') == std::wstring::npos ? address : L"[" + address + L"]";
                    page->_RunDockUpdate(c, f, status, download, host.empty() ? L"system" : L"http://" + host + L":" + port);
                }
            };
            check.Click([run](auto&&, auto&&) { run(false); });
            force.Click([run](auto&&, auto&&) { run(true); });
            sidebar->UpdateButton().Click([weak = get_weak(), panel, syncProxyFields](auto&&, auto&&) {
                if (const auto self = weak.get())
                {
                    const auto nav = get_self<implementation::DockSidebar>(self->DockNavigation());
                    syncProxyFields(nav->Settings());
                    nav->SettingsContent().Content(panel);
                }
            });
        }
        sidebar->MemoryButton().Click([weak=get_weak(),settingsState](auto&&,auto&&) {
            if(auto self=weak.get(); self && self->_hostingHwnd) {
                const auto nav=get_self<implementation::DockSidebar>(self->DockNavigation());
                if(!settingsState->memory) {
                    auto view=agent_dock::memory_ui::View::Create(to_string(hstring{self->_dockActiveWorkspace}),*self->_hostingHwnd);
                    settingsState->memory=view;
                      const auto scroll = view->dialog.Content().as<Windows::UI::Xaml::Controls::ScrollViewer>();
                    const auto content = scroll.Content().as<Windows::UI::Xaml::FrameworkElement>();
                    content.Width(NAN);
                    settingsState->memoryContent = content;
                      scroll.Content(nullptr);
                    view->dialog.Content(nullptr);
                    agent_dock::memory_ui::View::RunInstructions(view,false);
                }
                nav->SettingsContent().Content(settingsState->memoryContent);
            }
        });
        sidebar->HistoryButton().Click([weak=get_weak(),settingsState](auto&&,auto&&) {
            if(auto self=weak.get()) {
                const auto nav=get_self<implementation::DockSidebar>(self->DockNavigation());
                if(!settingsState->history) {
                    std::vector<std::pair<std::string,std::wstring>> clients;
                    const auto model=self->_DockSnapshot();
                    if(model) for(const auto& workspace:model->Workspaces()) for(const auto& client:model->Clients(workspace.id))
                        clients.emplace_back(to_string(hstring{client.id}),workspace.name+L" / "+agent_dock::DockAgentName(client.kind));
                    auto view=agent_dock::history_ui::View::Create(to_string(hstring{self->_dockActiveWorkspace}),clients,
                        [weak](const auto& workspace,const auto& session) {
                            if(auto page=weak.get(); page && page->_DockLocateHistorySession(to_hstring(workspace),to_hstring(session))) {
                                if (page->_dockCloseSettingsOverlay) page->_dockCloseSettingsOverlay();
                                return true;
                            } return false;
                        },[model](Json::Value& row){if(model)agent_dock::history_ui::ApplyModelLabels(row,*model);});
                    settingsState->history=view;
                      const auto scroll = view->dialog.Content().as<Windows::UI::Xaml::Controls::ScrollViewer>();
                    const auto content = scroll.Content().as<Windows::UI::Xaml::FrameworkElement>();
                    content.Width(NAN);
                    settingsState->historyContent = content;
                      scroll.Content(nullptr);
                    view->dialog.Content(nullptr);
                    agent_dock::history_ui::View::Run(view,"status",Json::Value{Json::objectValue});
                }
                nav->SettingsContent().Content(settingsState->historyContent);
            }
        });
        _dockOnSettingsClosed = [weak=get_weak(),settingsState]() {
            if (const auto view = settingsState->memory)
            {
                view->Stash();
                if (!view->busy && view->drafts.Empty() && !view->recovery.Pending())
                {
                    agent_dock::memory_ui::View::Close(view);
                    settingsState->memory.reset();
                    settingsState->memoryContent = nullptr;
                }
            }
            if(auto view=settingsState->history) {view->closed=true;++view->generation;if(view->activeQuery)view->activeQuery->Cancel();}
            settingsState->history.reset();
            settingsState->historyContent=nullptr;
            if(auto self=weak.get()) {
                const auto nav=get_self<implementation::DockSidebar>(self->DockNavigation());
                nav->SshSettingsPanel().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
                nav->RemoteSyncPanel().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
                nav->TerminalToolsPanel().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
                nav->SettingsContent().Visibility(Windows::UI::Xaml::Visibility::Visible);
                nav->SettingsContent().Content(nav->AppearancePanel());
                nav->SelectSettingsNav(nav->AppearanceButton());
                const auto action=std::exchange(settingsState->pendingMenu,0);
                if(action) self->Dispatcher().RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,[weak,action] {
                    if(auto page=weak.get()) {
                        const auto anchor=get_self<implementation::DockSidebar>(page->DockNavigation())->SettingsButton();
                        if(action==1 && page->_newTabButton && page->_newTabButton.Flyout())page->_newTabButton.Flyout().ShowAt(anchor);
                        if(action==2 && page->_workspaceFlyout)page->_workspaceFlyout.ShowAt(anchor);
                    }
                });
            }
        };
        sidebar->AddWorkspaceButton().IsEnabled(false);
        sidebar->AddAgentButton().IsEnabled(false);
        sidebar->NewTerminalButton().IsEnabled(false);
        // 高级与工具页内明确操作才离开设置并打开原生终端/窗口布局菜单。
        sidebar->OpenNativeMenuButton().Click([weak = get_weak(), settingsState](auto&&, auto&&) {
            if (auto page = weak.get())
            {
                settingsState->pendingMenu = 1;
                if (page->_dockCloseSettingsOverlay) page->_dockCloseSettingsOverlay();
            }
        });
        sidebar->WindowLayoutButton().Click([weak = get_weak(), settingsState](auto&&, auto&&) {
            if (auto page = weak.get())
            {
                settingsState->pendingMenu = 2;
                if (page->_dockCloseSettingsOverlay) page->_dockCloseSettingsOverlay();
            }
        });
        sidebar->NativeMenuButton().AllowDrop(true);
        sidebar->NativeMenuButton().DragOver([](auto&&, const Windows::UI::Xaml::DragEventArgs& args) {
            if(args.DataView().Contains(Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems()))
                args.AcceptedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Copy);
        });
        sidebar->NativeMenuButton().Drop({get_weak(),&TerminalPage::_NewTerminalByDrop});
        const auto expandProjects = [weak = get_weak()](bool expanded) {
            if (const auto self = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(self->DockNavigation());
                for (const auto& workspace : self->_dockWorkbenchSnapshot.workspaces)
                {
                    self->_dockProjectExpansion[workspace.id] = expanded;
                    nav->SetProjectExpanded(workspace.id, expanded);
                }
                self->_QueueDockRefresh();
            }
        };
        sidebar->ExpandProjects().Click([expandProjects](auto&&, auto&&) { expandProjects(true); });
        sidebar->CollapseProjects().Click([expandProjects](auto&&, auto&&) { expandProjects(false); });
        sidebar->LocateSession().Click([weak = get_weak()](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                if (const auto selected = self->_dockWorkbenchSnapshot.selectedSession)
                    self->_dockProjectExpansion[selected->workspaceId] = true;
                self->_RefreshDock();
                self->_DockRevealNavigationHeader(self->_GetFocusedTab());
            }
        });
        _DockDropTarget(sidebar->AgentTree());
        _DockInitProjectDrag();
        sidebar->AgentTree().ItemInvoked([weak = get_weak()](auto&&, auto&& args) {
            if (const auto self = weak.get())
                self->_DockSessionInvoked(args.InvokedItem().template try_as<Microsoft::UI::Xaml::Controls::TreeViewNode>());
        });
        agent_dock::ConfigureDockAgentKeyboard(sidebar->AgentTree(), [](const auto& node) {
            return node && agent_dock::IsDockFolderHeader(node.Content());
        }, [weak = get_weak()](const auto& node) {
            if (const auto self = weak.get()) self->_DockSessionInvoked(node);
        });
        // 键盘上下文菜单事件由树项接收，不能仅依赖标题子元素的指针事件。
        sidebar->AgentTree().ContextRequested([weak = get_weak()](auto&&, auto&& args) {
            if (const auto self = weak.get())
            {
                const auto tree = get_self<implementation::DockSidebar>(self->DockNavigation())->AgentTree();
                auto focused = Windows::UI::Xaml::Input::FocusManager::GetFocusedElement(tree.XamlRoot()).try_as<Windows::UI::Xaml::DependencyObject>();
                Microsoft::UI::Xaml::Controls::TreeViewItem focusedItem{nullptr};
                while (focused && !focusedItem) { focusedItem = focused.try_as<Microsoft::UI::Xaml::Controls::TreeViewItem>(); focused = Windows::UI::Xaml::Media::VisualTreeHelper::GetParent(focused); }
                const auto node = focusedItem ? tree.NodeFromContainer(focusedItem) : nullptr;
                if (!node) return;
                for (const auto& [recent, key] : self->_dockRecentSessionNodes)
                    if (recent == node)
                    {
                        if (const auto anchor = node.Content().try_as<Windows::UI::Xaml::FrameworkElement>())
                        {
                            self->_DockMetadataMenu(key.workspaceId, key.appSessionId).ShowAt(anchor);
                            args.Handled(true);
                        }
                        return;
                    }
                for (const auto& [agentNode, clientId] : self->_dockAgentNodes)
                    if (agentNode == node)
                    {
                        if (const auto anchor = node.Content().try_as<Windows::UI::Xaml::FrameworkElement>())
                        {
                            self->_DockMetadataMenu(clientId, {}).ShowAt(anchor);
                            args.Handled(true);
                        }
                        return;
                    }
                winrt::TerminalApp::Tab target{ nullptr };
                for (const auto& entry : self->_dockNativeNodes)
                    if (entry.first == node) target = entry.second;
                uint32_t index{};
                if (!target || !self->_tabs.IndexOf(target, index)) return;
                const auto anchor = node.Content().try_as<Windows::UI::Xaml::FrameworkElement>();
                if (!anchor) return;
                if (const auto impl = self->_GetTabImpl(target))
                    impl->NavigationHeader(anchor.as<winrt::TerminalApp::TabHeaderControl>());
                if (const auto menu = target.TabViewItem().ContextFlyout())
                {
                    menu.ShowAt(anchor);
                    args.Handled(true);
                }
            }
        });
        try
        {
            _WireDockHomeEvents();
            _RefreshDock();
            sidebar->HomeButton().Click([weak = get_weak()](auto&&, auto&&) {
                if (const auto self = weak.get())
                {
                    self->_ShowDockHome();
                }
            });
            sidebar->AddWorkspaceButton().Click([weak = get_weak()](auto&&, auto&&) {
                if (const auto self = weak.get())
                {
                    self->_DockAddWorkspace();
                }
            });
            // 每次打开新建会话菜单时，按 DockAgentPolicy 注册表平铺支持的 Agent：已添加直接新建会话，未添加按原逻辑检测并添加后新建会话。
            sidebar->AddSessionMenu().Opening([weak = get_weak()](auto&&, auto&&) {
                const auto self = weak.get();
                if (!self) return;
                const auto nav = get_self<implementation::DockSidebar>(self->DockNavigation());
                const auto items = nav->AddSessionMenu().Items();
                const auto terminalItem = nav->AddTerminalMenuItem();
                while (items.Size() > 0 && items.GetAt(0) != terminalItem)
                {
                    items.RemoveAt(0);
                }
                std::vector<agent_dock::Client> existingClients;
                const auto workspaceId = self->_dockMenuWorkspace;
                const bool hasWorkspace = !workspaceId.empty() && self->_DockSnapshot() != nullptr;
                if (hasWorkspace)
                {
                    try { existingClients = self->_DockSnapshot()->Clients(workspaceId); }
                    catch (...) { existingClients.clear(); }
                }
                uint32_t insertIndex = 0;
                for (const auto& option : agent_dock::EnabledDockAgents)
                {
                    const auto existingIt = std::ranges::find_if(existingClients, [&](const auto& c) { return c.kind == option.kind; });
                    const std::wstring existingClientId = existingIt != existingClients.end() ? existingIt->id : std::wstring{};
                    Windows::UI::Xaml::Controls::MenuFlyoutItem item;
                    item.Text(hstring{ option.name });
                    const bool enabled = hasWorkspace && !self->_dockProbeRunning;
                    item.IsEnabled(enabled);
                    auto agentIcon = agent_dock::CreateDockAgentMenuIcon(option.kind);
                    if (!enabled) agentIcon.Opacity(0.45);
                    item.Icon(agentIcon);
                    Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(item, hstring{ std::wstring{ L"DockQuickAddAgent_" } + option.id });
                    const auto kind = option.kind;
                    item.Click([weak, kind, existingClientId, workspaceId](auto&&, auto&&) {
                        if (const auto page = weak.get())
                        {
                            if (!existingClientId.empty()) page->_DockNewAgentSession(existingClientId, {}, workspaceId);
                            else page->_DockAddAgent(kind, workspaceId);
                        }
                    });
                    items.InsertAt(insertIndex++, item);
                }
                if (insertIndex > 0)
                {
                    items.InsertAt(insertIndex, Windows::UI::Xaml::Controls::MenuFlyoutSeparator{});
                }
            });
            sidebar->AddTerminalMenuItem().Icon(agent_dock::CreateDockTerminalMenuIcon());
            sidebar->AddSshMenuItem().Icon(agent_dock::CreateDockSshMenuIcon());
            sidebar->AddTerminalMenuItem().Click([weak = get_weak()](auto&&, auto&&) {
                if (const auto self = weak.get()) self->_DockNewTerminal(self->_dockMenuWorkspace);
            });
            _DockInitializeSsh();
            _DockInitializeRemoteSync();
            _DockInitializeStatusBar();
            sidebar->NewTerminalButton().Click([weak = get_weak()](auto&&, auto&&) {
                if (const auto self = weak.get()) self->_DockNewTerminal();
            });


        }
        catch (...)
        {
            sidebar->AgentTree().IsEnabled(false);
            sidebar->StatusText().Text(L"项目登记加载失败；原文件已保留");
        }
    }

    // 后台扫描所有登记项目；合并前重新验证项目路径和客户端身份。
    // Returns: 异步完成。Raises: 无；错误保留原有会话并显示状态。
    safe_void_coroutine TerminalPage::_DockRefreshNativeSessions()
    {
        if (!_dockWorkbench) co_return;
        for (const auto& workspace : _dockWorkbenchSnapshot.workspaces)
            for (const auto& agent : workspace.agents)
                _DockSubmit({agent_dock::SessionAction::Refresh, {{}, {workspace.id, agent.agentId, {}}, 0}});
        co_return;
    }

    // 搜索完整登记快照；显示文本只负责展示，定位使用稳定身份。
    // Args: query: 项目、Agent 或会话查询。Returns: 无。Raises: 错误显示在侧栏。
    void TerminalPage::_DockUpdateSearch(std::wstring query)
    {
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        _dockSearchResults.clear();
        _dockSearchQuery = query;
        const auto items = single_threaded_observable_vector<Windows::Foundation::IInspectable>();
        try
        {
            const auto snapshot = _DockSnapshot();
            if (!query.empty() && snapshot)
            {
                for (const auto& hit : agent_dock::SearchDock(*snapshot, query))
                {
                    Windows::UI::Xaml::Controls::TextBlock item;
                    item.Text(hit.label);
                    item.FontSize(12);
                    item.TextWrapping(Windows::UI::Xaml::TextWrapping::NoWrap);
                    item.TextTrimming(Windows::UI::Xaml::TextTrimming::CharacterEllipsis);
                    items.Append(item);
                    _dockSearchResults.push_back({ item, hit.workspaceId, hit.sessionId });
                }
            }
            sidebar->GlobalSearchBox().ItemsSource(items);
        }
        catch (...)
        {
            _dockSearchResults.clear();
            sidebar->GlobalSearchBox().ItemsSource(nullptr);
            sidebar->StatusText().Text(L"无法搜索项目和会话，请稍后重试");
        }
    }

    // 激活仍存在的搜索结果，并展开目标会话的所有祖先节点。
    // Args: suggestion: 候选对象，空值表示提交当前查询。Returns: 无。Raises: 错误显示在侧栏。
    void TerminalPage::_DockNavigateSearch(const Windows::Foundation::IInspectable& suggestion)
    {
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        try
        {
            const DockSearchResult* selected = nullptr;
            if (suggestion)
            {
                for (const auto& result : _dockSearchResults)
                    if (result.item == suggestion) { selected = &result; break; }
            }
            else if (!_dockSearchResults.empty() && std::wstring{ sidebar->GlobalSearchBox().Text() } == _dockSearchQuery)
                selected = &_dockSearchResults.front();
            if (!selected) return;
            const auto workspaceId = selected->workspaceId;
            const auto sessionId = selected->sessionId;
            const auto snapshot = _DockSnapshot();
            if (!snapshot) return;
            bool exists = false;
            for (const auto& workspace : snapshot->Workspaces())
                if (workspace.id == workspaceId) exists = true;
            if (!exists) return;
            if (!sessionId.empty())
            {
                exists = false;
                for (const auto& session : snapshot->Sessions(workspaceId))
                    if (session.id == sessionId && !session.archived) exists = true;
                if (!exists) return;
            }
            sidebar->GlobalSearchBox().IsSuggestionListOpen(false);
            _dockProjectExpansion[workspaceId] = true;
            _QueueDockRefresh();
            if (sessionId.empty()) { _dockWorkbench->SelectWorkspaceView(WindowProperties().WindowId(), workspaceId); return; }
            for (const auto& workspace : _dockWorkbenchSnapshot.workspaces)
                if (workspace.id == workspaceId)
                    for (const auto& agent : workspace.agents)
                        for (const auto& session : agent.sessions)
                            if (session.key.appSessionId == sessionId) { _DockActivate(session.key); return; }
        }
        catch (...)
        {
            sidebar->StatusText().Text(L"无法定位搜索结果，请重新搜索");
        }
    }

    // 使用原生目录选择器登记项目，并以目录名作为默认名称。
    // Returns: 异步完成；取消不修改登记，失败显示中文提示。
    safe_void_coroutine TerminalPage::_DockAddWorkspace()
    {
        const auto lifetime = get_strong();
        try
        {
            if (!_hostingHwnd || !_dockWorkbench)
            {
                co_return;
            }
            const auto dialog = winrt::create_instance<IFileOpenDialog>(CLSID_FileOpenDialog);
            DWORD options{};
            check_hresult(dialog->GetOptions(&options));
            check_hresult(dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_DONTADDTORECENT));
            check_hresult(dialog->SetTitle(L"选择项目目录"));
            const auto result = dialog->Show(*_hostingHwnd);
            if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED))
            {
                co_return;
            }
            check_hresult(result);
            winrt::com_ptr<IShellItem> folder;
            check_hresult(dialog->GetResult(folder.put()));
            wil::unique_cotaskmem_string selectedPath;
            check_hresult(folder->GetDisplayName(SIGDN_FILESYSPATH, &selectedPath));
            const std::wstring path{ selectedPath.get() };
            const auto normalized = std::filesystem::path{ path }.lexically_normal();
            auto name = normalized.filename().wstring();
            if (name.empty())
            {
                name = normalized.parent_path().filename().wstring();
                if (name.empty())
                {
                    name = path;
                }
            }
            _DockSubmit({agent_dock::SessionAction::AddWorkspace, {}, {}, agent_dock::WorkspaceRegistration{path, name}});
        }
        catch (...)
        {
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"无法完成添加项目，请检查项目列表和状态文件");
        }
    }

    winrt::Microsoft::Terminal::Control::TermControl TerminalPage::_DockFindRunningControl(const std::wstring& sessionId) noexcept
    {
        try
        {
            std::optional<agent_dock::InstanceKey> targetInstance;
            for (const auto& workspace : _dockWorkbenchSnapshot.workspaces)
                for (const auto& agent : workspace.agents)
                    for (const auto& session : agent.sessions)
                        if (session.key.appSessionId == sessionId &&
                            session.status.phase == agent_dock::InstancePhase::Running &&
                            session.instance)
                        {
                            targetInstance = *session.instance;
                            break;
                        }
            if (!targetInstance) return nullptr;
            for (const auto& [contentId, instance] : _dockHostInstances)
            {
                if (instance.id != targetInstance->id || instance.generation != targetInstance->generation) continue;
                const auto tabEntry = _dockHostTabs.find(contentId);
                if (tabEntry == _dockHostTabs.end() || !tabEntry->second) continue;
                const auto impl = _GetTabImpl(tabEntry->second);
                if (!impl) continue;
                winrt::Microsoft::Terminal::Control::TermControl matched{ nullptr };
                if (const auto rootPane = impl->GetRootPane())
                {
                    rootPane->WalkTree([&](const auto& pane) {
                        if (matched || pane->IsConnectionClosed()) return;
                        if (const auto control = pane->GetTerminalControl(); control && control.ContentId() == contentId)
                            matched = control;
                    });
                }
                if (matched) return matched;
            }
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
        return nullptr;
    }

    // 对捕获的身份执行元数据操作；取消及失败不发布候选。
    // Args: workspaceId: 项目；sessionId: 历史会话；remove: 移除或归档。
    // Returns: 异步完成。Raises: 异常显示在侧栏。
    safe_void_coroutine TerminalPage::_DockEditMetadata(std::wstring workspaceId, std::wstring sessionId, bool remove)
    {
        const auto lifetime = get_strong();
        try
        {
            const auto presenter = _dialogPresenter.get();
            const auto initial = _DockSnapshot();
            if (!initial || (remove && !presenter)) co_return;
            std::wstring name;
            std::wstring agentId;
            agent_dock::AgentKind agentKind{ agent_dock::AgentKind::Codex };
            bool nativeRename = false;
            bool commandRename = false;
            bool found = false;
            if (sessionId.empty())
            {
                for (const auto& workspace : initial->Workspaces())
                    if (workspace.id == workspaceId) { name = workspace.name; found = true; }
            }
            else
            {
                for (const auto& workspace : _dockWorkbenchSnapshot.workspaces)
                    if (workspace.id == workspaceId)
                        for (const auto& agent : workspace.agents)
                            for (const auto& session : agent.sessions)
                                if (session.key.appSessionId == sessionId)
                                {
                                    const bool canNative = agent.kind == agent_dock::AgentKind::Codex && !session.nativeId.empty();
                                    const bool canCommand = agent.kind != agent_dock::AgentKind::Codex && session.status.phase == agent_dock::InstancePhase::Running;
                                    if (remove || canNative || canCommand)
                                    {
                                        name = session.name;
                                        agentId = agent.agentId;
                                        agentKind = agent.kind;
                                        nativeRename = canNative;
                                        commandRename = canCommand;
                                        found = true;
                                    }
                                }
            }
            if (!found) co_return;
            using namespace Windows::UI::Xaml;
            using namespace Windows::UI::Xaml::Controls;
            std::wstring editedName;
            if (remove)
            {
                ContentDialog dialog;
                dialog.Title(box_value(L"确认移除登记"));
                dialog.Content(box_value(sessionId.empty() ? L"移除项目登记和下属会话列表，磁盘、记忆与聊天历史保留。运行中的会话不会自动结束。" : L"归档后隐藏会话列表项，保留聊天历史。"));
                dialog.PrimaryButtonText(L"确认");
                dialog.CloseButtonText(L"取消");
                if (co_await presenter.ShowDialog(dialog) != ContentDialogResult::Primary) co_return;
            }
            else
            {
                const auto rootGrid = Content().try_as<Controls::Grid>();
                if (!rootGrid || _dockRenameOpen) co_return;
                _dockRenameOpen = true;
                const auto dispatcher = Dispatcher();

                // 使用主视觉树内的模态遮罩卡片承载重命名输入框，避开 Win11 XAML Islands 下 ContentDialog 丢失 WM_CHAR 的平台缺陷。
                const auto overlay = Markup::XamlReader::Load(LR"(
                    <Grid xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
                          xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
                          Background="#80000000"
                          HorizontalAlignment="Stretch"
                          VerticalAlignment="Stretch"
                          AutomationProperties.AutomationId="DockRenameOverlay">
                        <Border HorizontalAlignment="Center"
                                VerticalAlignment="Center"
                                MinWidth="360"
                                MaxWidth="480"
                                Padding="24,20,24,20"
                                CornerRadius="8"
                                BorderThickness="1"
                                Background="{ThemeResource ApplicationPageBackgroundThemeBrush}"
                                BorderBrush="{ThemeResource SystemControlForegroundBaseLowBrush}">
                            <StackPanel Spacing="16">
                                <TextBlock x:Name="RenameTitle" FontSize="18" FontWeight="SemiBold" />
                                <TextBox x:Name="RenameInput"
                                         IsTabStop="True"
                                         IsReadOnly="False"
                                         AcceptsReturn="False"
                                         AutomationProperties.AutomationId="DockRenameTextBox" />
                                <Grid ColumnSpacing="8">
                                    <Grid.ColumnDefinitions>
                                        <ColumnDefinition Width="*" />
                                        <ColumnDefinition Width="*" />
                                    </Grid.ColumnDefinitions>
                                    <Button x:Name="RenameSaveButton"
                                            Grid.Column="0"
                                            Content="保存"
                                            HorizontalAlignment="Stretch"
                                            Style="{ThemeResource AccentButtonStyle}"
                                            AutomationProperties.AutomationId="DockRenameSaveButton" />
                                    <Button x:Name="RenameCancelButton"
                                            Grid.Column="1"
                                            Content="取消"
                                            HorizontalAlignment="Stretch"
                                            AutomationProperties.AutomationId="DockRenameCancelButton" />
                                </Grid>
                            </StackPanel>
                        </Border>
                    </Grid>)").as<Controls::Grid>();
                Controls::Grid::SetColumnSpan(overlay, (std::max)(1, static_cast<int32_t>(rootGrid.ColumnDefinitions().Size())));

                const auto titleBlock = overlay.FindName(L"RenameTitle").as<TextBlock>();
                const auto nameBox = overlay.FindName(L"RenameInput").as<TextBox>();
                const auto saveButton = overlay.FindName(L"RenameSaveButton").as<Button>();
                const auto cancelButton = overlay.FindName(L"RenameCancelButton").as<Button>();

                titleBlock.Text(sessionId.empty() ? L"重命名" : L"重命名会话");
                nameBox.Text(name);
                if (!sessionId.empty()) nameBox.MaxLength(512);
                saveButton.IsEnabled(!agent_dock::SanitizeDockRenameTitle(name).empty());
                nameBox.TextChanged([save = make_weak(saveButton)](const auto& sender, auto&&) {
                    if (const auto target = save.get())
                        target.IsEnabled(!agent_dock::SanitizeDockRenameTitle(std::wstring_view{ sender.template as<TextBox>().Text() }).empty());
                });

                struct RenameWait
                {
                    wil::unique_handle done{ CreateEventW(nullptr, TRUE, FALSE, nullptr) };
                    std::atomic_bool completed{};
                    bool confirmed{};
                };
                const auto wait = std::make_shared<RenameWait>();
                THROW_LAST_ERROR_IF(!wait->done);
                const auto finish = [wait](bool confirmed) {
                    if (!wait->completed.exchange(true))
                    {
                        wait->confirmed = confirmed;
                        SetEvent(wait->done.get());
                    }
                };
                saveButton.Click([finish](auto&&, auto&&) { finish(true); });
                cancelButton.Click([finish](auto&&, auto&&) { finish(false); });
                overlay.Tapped([](auto&&, const Input::TappedRoutedEventArgs& args) { args.Handled(true); });
                overlay.KeyDown([finish](auto&&, const Input::KeyRoutedEventArgs& args) {
                    if (args.Key() == Windows::System::VirtualKey::Escape)
                    {
                        args.Handled(true);
                        finish(false);
                    }
                });
                nameBox.KeyDown([finish, save = make_weak(saveButton)](auto&&, const Input::KeyRoutedEventArgs& args) {
                    if (args.Key() == Windows::System::VirtualKey::Enter)
                    {
                        if (const auto target = save.get(); target && target.IsEnabled())
                        {
                            args.Handled(true);
                            finish(true);
                        }
                    }
                    else if (args.Key() == Windows::System::VirtualKey::Escape)
                    {
                        args.Handled(true);
                        finish(false);
                    }
                });
                nameBox.Loaded([box = make_weak(nameBox)](auto&&, auto&&) {
                    if (const auto target = box.get())
                    {
                        target.Focus(FocusState::Programmatic);
                        target.SelectAll();
                    }
                });

                rootGrid.Children().Append(overlay);
                const auto cleanupOverlay = wil::scope_exit([this, rootGrid, overlay] {
                    _dockRenameOpen = false;
                    uint32_t idx{};
                    if (rootGrid.Children().IndexOf(overlay, idx))
                    {
                        rootGrid.Children().RemoveAt(idx);
                    }
                });

                co_await winrt::resume_on_signal(wait->done.get());
                co_await wil::resume_foreground(dispatcher);
                if (!wait->confirmed) co_return;
                editedName = agent_dock::SanitizeDockRenameTitle(std::wstring_view{ nameBox.Text() });
            }
            if (!sessionId.empty())
            {
                if (editedName.empty() || editedName == name) co_return;
                if (nativeRename)
                {
                    _DockSubmit({agent_dock::SessionAction::RenameSession, {{}, {workspaceId, agentId, sessionId}, 0}, {}, {}, editedName});
                    co_return;
                }
                if (commandRename)
                {
                    const auto command = agent_dock::BuildDockRenameCommand(editedName);
                    const auto control = _DockFindRunningControl(sessionId);
                    if (command.empty() || !control)
                    {
                        get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"会话已结束或不在当前窗口，无法发送重命名指令。");
                        co_return;
                    }
                    if (_dockTerminalSubmitInFlight.contains(control.ContentId()))
                    {
                        get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"当前会话正在接收系统消息，请稍后再试。");
                        co_return;
                    }
                    _DockSendInputAndSubmitAsync(control, command, "session-rename", {}, false);
                    get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"已向会话发送 /rename 指令");
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "sidebar", "session-rename-command",
                        L"session=" + sessionId + L" kind=" + std::wstring{ agent_dock::DockAgentName(agentKind) } + L" len=" + std::to_wstring(editedName.size()));
                    if (!agentId.empty())
                    {
                        const apartment_context ui;
                        co_await resume_after(std::chrono::milliseconds{ 1500 });
                        co_await ui;
                        _DockSubmit({agent_dock::SessionAction::Refresh, {{}, {workspaceId, agentId, {}}, 0}});
                    }
                    co_return;
                }
                co_return;
            }
            if (!remove && editedName.empty()) co_return;
            _DockSubmit({remove ? agent_dock::SessionAction::RemoveWorkspace : agent_dock::SessionAction::RenameWorkspace,
                {{}, {workspaceId, {}, {}}, 0}, {}, agent_dock::WorkspaceRegistration{{}, editedName}});
        }
        catch (...)
        {
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"元数据更新失败：目标可能已改变或名称无效；原登记已保留。");
        }
    }


    // 创建指针和键盘共用的元数据菜单。
    // Args: workspaceId: 项目身份；sessionId: 会话身份，空值表示项目。
    // Returns: 操作菜单。Raises: XAML 创建错误。
    Windows::UI::Xaml::Controls::MenuFlyout TerminalPage::_DockMetadataMenu(std::wstring workspaceId, std::wstring sessionId)
    {
        using namespace Windows::UI::Xaml::Controls;
        MenuFlyout menu;
        const auto deferEdit = [weak = get_weak()](std::wstring wsId, std::wstring sessId, bool removeFlag) {
            if (const auto queue = Windows::System::DispatcherQueue::GetForCurrentThread())
            {
                queue.TryEnqueue([weak, wsId = std::move(wsId), sessId = std::move(sessId), removeFlag] {
                    if (const auto self = weak.get()) self->_DockEditMetadata(wsId, sessId, removeFlag);
                });
            }
            else if (const auto self = weak.get())
            {
                self->_DockEditMetadata(std::move(wsId), std::move(sessId), removeFlag);
            }
        };
        if (!sessionId.empty()) {
            for (const auto& workspace : _dockWorkbenchSnapshot.workspaces)
                if (workspace.id == workspaceId) for (const auto& agent : workspace.agents)
                    for (const auto& session : agent.sessions) if (session.key.appSessionId == sessionId) {
                        MenuFlyoutItem pin;
                        pin.Text(session.pinOrder ? L"取消置顶" : L"置顶会话");
                        pin.Icon(agent_dock::CreateDockPinMenuIcon());
                        const auto pinAction = session.pinOrder ? agent_dock::SessionAction::UnpinSession : agent_dock::SessionAction::PinSession;
                        pin.Click([weak = get_weak(), key = session.key, pinAction](auto&&, auto&&) {
                            if (const auto self = weak.get()) self->_DockSubmit({ pinAction, {{}, key, 0} });
                        });
                        menu.Items().Append(pin);
                        MenuFlyoutItem action;
                        const bool active = session.status.phase == agent_dock::InstancePhase::Running || session.status.phase == agent_dock::InstancePhase::Opening;
                        action.Text(active ? L"结束此会话…" : L"恢复原生会话");
                        action.Icon(SymbolIcon{ active ? Symbol::Stop : Symbol::Play });
                        action.Click([weak = get_weak(), key = session.key, active](auto&&, auto&&) {
                            if (const auto self = weak.get()) {
                                if (active) self->_DockSubmit({agent_dock::SessionAction::Close, {{}, key, 0}});
                                else self->_DockActivate(key);
                            }
                        });
                        if (!active) menu.Items().Append(action);
                        const bool canNativeRename = agent.kind == agent_dock::AgentKind::Codex && !session.nativeId.empty();
                        const bool canCommandRename = agent.kind != agent_dock::AgentKind::Codex && session.status.phase == agent_dock::InstancePhase::Running;
                        if (canNativeRename || canCommandRename)
                        {
                            MenuFlyoutItem rename;
                            rename.Text(L"重命名…");
                            rename.Icon(SymbolIcon{ Symbol::Rename });
                            rename.Click([deferEdit, workspaceId, sessionId](auto&&, auto&&) {
                                deferEdit(workspaceId, sessionId, false);
                            });
                            menu.Items().Append(rename);
                        }
                        {
                            MenuFlyoutItem sendReview;
                            sendReview.Text(L"发给助手 Review…");
                            sendReview.Icon(SymbolIcon{ Symbol::Send });
                            sendReview.Click([weak = get_weak(), workspaceId, sessionId](auto&&, auto&&) {
                                if (const auto self = weak.get()) self->_DockRequestBotReviewDialog(workspaceId, sessionId);
                            });
                            menu.Items().Append(sendReview);
                        }
                        if (active)
                        {
                            if (menu.Items().Size()) menu.Items().Append(MenuFlyoutSeparator{});
                            MenuFlyoutItem restart;
                            restart.Text(L"重启会话");
                            restart.Icon(SymbolIcon{ Symbol::Refresh });
                            Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(restart, L"DockSessionRestartMenuItem");
                            const bool hasNativeId = !session.nativeId.empty();
                            restart.Click([weak = get_weak(), key = session.key, hasNativeId](auto&&, auto&&) {
                                if (const auto self = weak.get()) self->_DockRestartSession(key, hasNativeId);
                            });
                            menu.Items().Append(restart);
                            menu.Items().Append(action);
                        }
                    }
            return menu;
        }
        const auto project = std::find_if(_dockWorkbenchSnapshot.workspaces.begin(), _dockWorkbenchSnapshot.workspaces.end(),
            [&](const auto& workspace) { return workspace.id == workspaceId; });
        if (project != _dockWorkbenchSnapshot.workspaces.end())
        {
            MenuFlyoutItem pin;
            pin.Text(project->pinned ? L"取消置顶" : L"置顶项目");
            pin.Icon(agent_dock::CreateDockPinMenuIcon());
            const auto action = project->pinned ? agent_dock::SessionAction::UnpinWorkspace : agent_dock::SessionAction::PinWorkspace;
            pin.Click([weak = get_weak(), workspaceId, action](auto&&, auto&&) {
                if (const auto self = weak.get()) self->_DockSubmit({action, {{}, {workspaceId, {}, {}}, 0}});
            });
            menu.Items().Append(pin);
        }
        for (const auto& ws : _dockWorkbenchSnapshot.workspaces)
            if (ws.id == workspaceId)
            {
                if (!ws.agents.empty())
                {
                    MenuFlyoutSubItem manage;
                    manage.Text(L"管理 Agent");
                    for (const auto& agent : ws.agents)
                    {
                        MenuFlyoutSubItem sub;
                        sub.Text(hstring{ agent.name });
                        sub.Icon(agent_dock::CreateDockAgentMenuIcon(agent.kind));
                        const auto agentMenu = _DockAgentMenu(workspaceId, agent.agentId);
                        const auto actions = agentMenu.Items();
                        while (actions.Size())
                        {
                            const auto item = actions.GetAt(0);
                            actions.RemoveAt(0);
                            sub.Items().Append(item);
                        }
                        manage.Items().Append(sub);
                    }
                    menu.Items().Append(manage);
                }
                if (!ws.path.empty())
                {
                    MenuFlyoutItem copyPath;
                    copyPath.Text(L"复制项目路径");
                    copyPath.Icon(SymbolIcon{ Symbol::Copy });
                    Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(copyPath, L"DockCopyWorkspacePathMenuItem");
                    copyPath.Click([weak = get_weak(), path = ws.path](auto&&, auto&&) {
                        try
                        {
                            Windows::ApplicationModel::DataTransfer::DataPackage pkg;
                            pkg.SetText(hstring{ path });
                            Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(pkg);
                            Windows::ApplicationModel::DataTransfer::Clipboard::Flush();
                            if (const auto self = weak.get())
                            {
                                get_self<implementation::DockSidebar>(self->DockNavigation())->StatusText().Text(L"已复制项目路径");
                            }
                        }
                        catch (...) {}
                    });
                    menu.Items().Append(copyPath);
                }
                break;
            }
        for (const bool remove : {false, true}) {
            MenuFlyoutItem action; action.Text(remove ? L"移除项目登记…" : L"重命名…");
            action.Icon(SymbolIcon{ remove ? Symbol::Delete : Symbol::Rename });
            action.Click([deferEdit, workspaceId, remove](auto&&, auto&&) {
                deferEdit(workspaceId, {}, remove);
            });
            if (remove) menu.Items().Append(MenuFlyoutSeparator{});
            menu.Items().Append(action);
        }
        return menu;
    }

    // 点击平铺菜单中的 Agent 直接添加：已有有效首次检测记录时跳过检测秒加，首次或失效时自动开交互终端检测。
    // Args: kind: 目标 Agent 类型。Returns: 异步完成。
    safe_void_coroutine TerminalPage::_DockAddAgent(agent_dock::AgentKind kind, std::wstring workspaceId)
    {
        const auto lifetime = get_strong();
        const auto dispatcher = Dispatcher();
        if (workspaceId.empty()) workspaceId = _dockActiveWorkspace;
        if (_dockProbeRunning || !_dockWorkbench || workspaceId.empty() || !agent_dock::IsDockAgentEnabled(kind))
        {
            co_return;
        }

        try
        {
            const auto snapshot = _DockSnapshot();
            if (!snapshot) co_return;
            for (const auto& existing : snapshot->Clients(workspaceId))
                if (existing.kind == kind)
                {
                    _DockNewAgentSession(existing.id, {}, workspaceId);
                    co_return;
                }
            const auto presenter = _dialogPresenter.get();
            if (!presenter) co_return;

            GUID requestId{};
            THROW_IF_FAILED(CoCreateGuid(&requestId));
            const auto source = agent_dock::OperationContext{ winrt::to_hstring(requestId).c_str(), { workspaceId, {}, {} }, WindowProperties().WindowId() };
            struct ReuseWait
            {
                wil::unique_handle event{ CreateEventW(nullptr, TRUE, FALSE, nullptr) };
                agent_dock::BootstrapReuseResult result{ agent_dock::BootstrapReuseResult::MaintenanceRequired };
                std::optional<agent_dock::OperationError> error;
            };
            const auto reuse = std::make_shared<ReuseWait>();
            THROW_LAST_ERROR_IF(!reuse->event);
            const auto findClientId = [&]() -> std::wstring {
                if (const auto latest = _DockSnapshot())
                {
                    for (const auto& client : latest->Clients(workspaceId))
                        if (client.kind == kind)
                        {
                            for (const auto& session : latest->Sessions(workspaceId))
                                if (session.clientId == client.id && session.nativeId.empty() && !session.archived)
                                    return {};
                            return client.id;
                        }
                }
                return {};
            };
            _dockProbeRunning = true;
            _dockWorkbench->TryQuickAddAgent(source, kind, [reuse](auto result, auto error) {
                reuse->result = result;
                reuse->error = std::move(error);
                SetEvent(reuse->event.get());
            });
            co_await winrt::resume_on_signal(reuse->event.get());
            co_await wil::resume_foreground(dispatcher);
            _dockProbeRunning = false;
            _RefreshDock();
            if (reuse->result == agent_dock::BootstrapReuseResult::RegistrationFailed)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(
                    hstring{ L"添加 Agent 未完成：" + (reuse->error ? reuse->error->message : std::wstring{ L"请检查 Agent 和会话状态" }) });
                co_return;
            }
            if (reuse->result == agent_dock::BootstrapReuseResult::Submitted)
            {
                if (const auto clientId = findClientId(); !clientId.empty())
                {
                    _DockNewAgentSession(clientId, {}, workspaceId);
                }
                co_return;
            }
            if (reuse->result != agent_dock::BootstrapReuseResult::MaintenanceRequired) co_return;

            {
                _dockProbeRunning = true;
                const auto clearProbe = wil::scope_exit([&] {
                    _dockProbeRunning = false;
                    _RefreshDock();
                });
                const auto bootstrap = std::make_shared<agent_dock::DockBootstrapView>(_dockWorkbench, source);
                bootstrap->Begin(kind);
                co_await presenter.ShowDialog(bootstrap->DialogControl());
                bootstrap->Close();
            }
            if (const auto clientId = findClientId(); !clientId.empty())
            {
                _DockNewAgentSession(clientId, {}, workspaceId);
            }
        }
        catch (...)
        {
            if (!dispatcher.HasThreadAccess()) co_return;
            _dockProbeRunning = false;
            _RefreshDock();
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"无法完成添加 Agent：请检查原项目是否仍存在、客户端路径及状态文件");
        }
    }
    // 创建捕获稳定身份的 Agent 菜单，右键和键盘使用相同行为。
    // Args: workspaceId/clientId: 所属项目和客户端。Returns: 菜单。Raises: XAML 错误。
    Windows::UI::Xaml::Controls::MenuFlyout TerminalPage::_DockAgentMenu(std::wstring workspaceId, std::wstring clientId)
    {
        Windows::UI::Xaml::Controls::MenuFlyout menu;
        Windows::UI::Xaml::Controls::MenuFlyoutItem refresh;
        refresh.Text(L"同步会话");
        refresh.Icon(Windows::UI::Xaml::Controls::SymbolIcon{ Windows::UI::Xaml::Controls::Symbol::Refresh });
        Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(refresh, L"DockRefreshAgentSessions");
        refresh.Click([weak = get_weak(), workspaceId, clientId](auto&&, auto&&) {
            if (const auto self = weak.get()) self->_DockSubmit({agent_dock::SessionAction::Refresh, {{}, {workspaceId, clientId, {}}, 0}});
        });
        menu.Items().Append(refresh);
        Windows::UI::Xaml::Controls::MenuFlyoutItem details;
        details.Text(L"详情");
        details.Icon(Windows::UI::Xaml::Controls::SymbolIcon{ Windows::UI::Xaml::Controls::Symbol::Help });
        Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(details, L"DockAgentDetails");
        details.Click([weak = get_weak(), workspaceId, clientId](auto&&, auto&&) {
            if (const auto self = weak.get()) self->_DockShowAgentDetails(workspaceId, clientId);
        });
        menu.Items().Append(details);
        Windows::UI::Xaml::Controls::MenuFlyoutItem upgrade;
        upgrade.Text(L"更新最新版本");
        upgrade.Icon(Windows::UI::Xaml::Controls::SymbolIcon{ Windows::UI::Xaml::Controls::Symbol::Download });
        upgrade.IsEnabled(!_dockProbeRunning);
        Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(upgrade, L"DockUpgradeAgent");
        upgrade.Click([weak = get_weak(), workspaceId, clientId](auto&&, auto&&) {
            if (const auto self = weak.get()) self->_DockUpgradeAgent(workspaceId, clientId);
        });
        menu.Items().Append(upgrade);
        Windows::UI::Xaml::Controls::MenuFlyoutItem remove;
        remove.Text(L"删除 Agent");
        remove.Icon(Windows::UI::Xaml::Controls::SymbolIcon{ Windows::UI::Xaml::Controls::Symbol::Delete });
        remove.IsEnabled(!_dockProbeRunning);
        Windows::UI::Xaml::Automation::AutomationProperties::SetAutomationId(remove, L"DockDeleteAgent");
        remove.Click([weak = get_weak(), workspaceId = std::move(workspaceId), clientId = std::move(clientId)](auto&&, auto&&) {
            if (const auto self = weak.get()) self->_DockDeleteAgent(workspaceId, clientId);
        });
        menu.Items().Append(Windows::UI::Xaml::Controls::MenuFlyoutSeparator{});
        menu.Items().Append(remove);
        return menu;
    }

    safe_void_coroutine TerminalPage::_DockShowAgentDetails(std::wstring workspaceId, std::wstring clientId)
    {
        const auto lifetime = get_strong();
        const auto presenter = _dialogPresenter.get();
        if (!presenter || !_hostingHwnd) co_return;
        std::shared_ptr<agent_dock::memory_ui::ProjectMemoryDetails> view;
        try
        {
            const auto workspace = std::ranges::find(_dockWorkbenchSnapshot.workspaces, workspaceId, &agent_dock::WorkspaceView::id);
            if (workspace == _dockWorkbenchSnapshot.workspaces.end()) co_return;
            const auto agent = std::ranges::find(workspace->agents, clientId, &agent_dock::AgentView::agentId);
            if (agent == workspace->agents.end()) co_return;
            view = agent_dock::memory_ui::ProjectMemoryDetails::Create(
                to_string(hstring{workspaceId}), hstring{agent->name + L" · " + workspace->name}, *_hostingHwnd);
            co_await presenter.ShowDialog(view->dialog);
        }
        catch (...)
        {
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"无法打开 Agent 详情");
        }
        if (view) agent_dock::memory_ui::ProjectMemoryDetails::Close(std::move(view));
    }

    // 复用对应 Agent 的 bootstrap-<id>.bat（upgrade 模式）在内嵌交互终端中升级 CLI 到最新版本。
    // Args: workspaceId/clientId 为菜单捕获的稳定身份。Returns: 异步完成。Raises: 错误显示在侧栏。
    safe_void_coroutine TerminalPage::_DockUpgradeAgent(std::wstring workspaceId, std::wstring clientId)
    {
        const auto lifetime = get_strong();
        const auto dispatcher = Dispatcher();
        if (_dockProbeRunning || !_dockWorkbench) co_return;
        try
        {
            const auto presenter = _dialogPresenter.get();
            if (!presenter) co_return;
            const auto workspace = std::ranges::find(_dockWorkbenchSnapshot.workspaces, workspaceId, &agent_dock::WorkspaceView::id);
            if (workspace == _dockWorkbenchSnapshot.workspaces.end()) co_return;
            const auto agent = std::ranges::find(workspace->agents, clientId, &agent_dock::AgentView::agentId);
            if (agent == workspace->agents.end() || !agent_dock::IsDockAgentEnabled(agent->kind)) co_return;

            GUID requestId{};
            THROW_IF_FAILED(CoCreateGuid(&requestId));
            const auto source = agent_dock::OperationContext{ winrt::to_hstring(requestId).c_str(), { workspaceId, clientId, {} }, WindowProperties().WindowId() };
            _dockProbeRunning = true;
            const auto clearProbe = wil::scope_exit([&] {
                _dockProbeRunning = false;
                _RefreshDock();
            });
            const auto upgradeView = std::make_shared<agent_dock::DockBootstrapView>(_dockWorkbench, source);
            upgradeView->Begin(agent->kind, agent_dock::DockBootstrapView::Mode::Upgrade);
            co_await presenter.ShowDialog(upgradeView->DialogControl());
            upgradeView->Close();
        }
        catch (...)
        {
            if (!dispatcher.HasThreadAccess()) co_return;
            _dockProbeRunning = false;
            _RefreshDock();
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"无法启动 Agent 更新，请检查脚本与环境后重试");
        }
    }

    // 确认后事务删除 Agent 登记，并将已退出的缓冲保留为普通终端。
    // Args: workspaceId/clientId: 捕获的稳定身份。Returns: 异步完成。Raises: 错误显示在侧栏。
    safe_void_coroutine TerminalPage::_DockDeleteAgent(std::wstring workspaceId, std::wstring clientId)
    {
        const auto lifetime = get_strong();
        const auto presenter = _dialogPresenter.get();
        if (!presenter) co_return;
        Windows::UI::Xaml::Controls::ContentDialog dialog;
        dialog.Title(box_value(L"删除 Agent"));
        dialog.Content(box_value(L"移除 Agent 登记，保留原生会话文件。请先关闭活动终端。"));
        dialog.PrimaryButtonText(L"删除"); dialog.CloseButtonText(L"取消");
        if (co_await presenter.ShowDialog(dialog) == Windows::UI::Xaml::Controls::ContentDialogResult::Primary)
            _DockSubmit({agent_dock::SessionAction::RemoveAgent, {{}, {workspaceId, clientId, {}}, 0}});
    }

    // 按默认终端配置直接为当前项目调用原生终端创建流程，不弹出配置选择框。
    // Returns: 无；错误显示在侧栏状态栏。
    void TerminalPage::_DockNewTerminal(std::wstring workspaceId)
    {
        try
        {
            const auto profiles = _settings.ActiveProfiles();
            if (profiles.Size() == 0)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"终端配置不可用，请检查配置后重试");
                return;
            }
            auto selectedProfileId = profiles.GetAt(0).Guid();
            const auto defaultProfileId = _currentWindowSettings().DefaultProfile();
            for (uint32_t index = 0; index < profiles.Size(); ++index)
            {
                const auto profile = profiles.GetAt(index);
                if (profile.Guid() == defaultProfileId)
                {
                    selectedProfileId = profile.Guid();
                    break;
                }
            }
            if (workspaceId.empty()) workspaceId = _dockActiveWorkspace;
            std::wstring workspacePath;
            bool found = workspaceId.empty();
            if (const auto snapshot = _DockSnapshot())
            {
                for (const auto& workspace : snapshot->Workspaces())
                {
                    if (workspace.id == workspaceId)
                    {
                        found = true;
                        workspacePath = workspace.path;
                        break;
                    }
                }
            }
            if (!found) throw hresult_error(E_FAIL);
            Microsoft::Terminal::Settings::Model::NewTerminalArgs args;
            args.Profile(winrt::to_hstring(selectedProfileId));
            // 将存储使用的 Win32 命名空间路径还原为 shell 可识别的启动目录。
            if (workspacePath.compare(0, 8, LR"(\\?\UNC\)") == 0)
                workspacePath = LR"(\\)" + workspacePath.substr(8);
            else if (workspacePath.compare(0, 4, LR"(\\?\)") == 0)
                workspacePath.erase(0, 4);
            if (!workspacePath.empty()) args.StartingDirectory(hstring{ workspacePath });
            winrt::TerminalApp::Tab created{ nullptr };
            const auto openResult = _OpenNewTab(args, &created);
            THROW_IF_FAILED(openResult);
            if (openResult == S_FALSE)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"终端配置不可用，请检查配置后重试");
                return;
            }
            if (!created)
            {
                get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"终端请求已交由原生流程处理（提权或其他窗口）");
                return;
            }
            _RefreshDock();
        }
        catch (...)
        {
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"无法打开终端，请检查原项目及终端配置");
        }
    }

    // 记录由顶部菜单「+」创建的临时标签页，防止退出或重启时被窗口布局持久化恢复。
    // Args: tab 为新建的临时标签页。Returns: 无。
    void TerminalPage::_DockMarkEphemeralTab(const winrt::TerminalApp::Tab& tab)
    {
        if (!tab) return;
        std::erase_if(_dockEphemeralTabs, [](const auto& ref) { return !ref.get(); });
        for (const auto& ref : _dockEphemeralTabs)
        {
            if (ref.get() == tab) return;
        }
        _dockEphemeralTabs.push_back(make_weak(tab));
    }

    // 判断标签页是否为临时终端/SSH 标签页。
    // Args: tab 为待检查标签页。Returns: 是否临时标签。
    bool TerminalPage::_DockIsEphemeralTab(const winrt::TerminalApp::Tab& tab) const
    {
        if (!tab) return false;
        for (const auto& ref : _dockEphemeralTabs)
        {
            if (ref.get() == tab) return true;
        }
        return false;
    }

    // 通过顶部「+」新建临时本地终端（不关联项目会话、不永久保存）。
    // Args: startingDirectory 为可选初始目录。Returns: 无。
    void TerminalPage::_DockOpenEphemeralTerminal(std::wstring startingDirectory)
    {
        try
        {
            Microsoft::Terminal::Settings::Model::NewTerminalArgs args;
            if (!startingDirectory.empty())
            {
                if (startingDirectory.compare(0, 8, LR"(\\?\UNC\)") == 0)
                    startingDirectory = LR"(\\)" + startingDirectory.substr(8);
                else if (startingDirectory.compare(0, 4, LR"(\\?\)") == 0)
                    startingDirectory.erase(0, 4);
                args.StartingDirectory(hstring{ startingDirectory });
            }
            winrt::TerminalApp::Tab created{ nullptr };
            const auto openResult = _OpenNewTab(args, &created);
            THROW_IF_FAILED(openResult);
            if (created)
            {
                _DockMarkEphemeralTab(created);
                _RefreshDock();
            }
        }
        catch (...)
        {
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"无法打开临时终端，请检查默认终端配置");
        }
    }

    // 初始化侧栏搜索框上方的 Git 分支展示（点击复制与 3 秒轻量轮询刷新）。
    void TerminalPage::_DockInitializeStatusBar()
    {
        using namespace Windows::UI::Xaml;
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        sidebar->DockGitBranchButton().Click([weak = get_weak()](auto&&, auto&&) {
            if (const auto page = weak.get(); page && !page->_dockCurrentGitBranch.empty())
            {
                try
                {
                    Windows::ApplicationModel::DataTransfer::DataPackage pkg;
                    pkg.SetText(hstring{ page->_dockCurrentGitBranch });
                    Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(pkg);
                    Windows::ApplicationModel::DataTransfer::Clipboard::Flush();
                    page->_dockGitBranchCopiedUntil = GetTickCount64() + 1500;
                    const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
                    nav->DockGitBranchText().Text(L"已复制: " + hstring{ page->_dockCurrentGitBranch });
                }
                catch (...) {}
            }
        });
        if (!_dockGitBranchTimer)
        {
            _dockGitBranchTimer = Windows::UI::Xaml::DispatcherTimer{};
            _dockGitBranchTimer.Interval(std::chrono::seconds{ 3 });
            _dockGitBranchTimer.Tick([weak = get_weak()](auto&&, auto&&) {
                if (const auto page = weak.get())
                {
                    page->_DockRefreshGitBranch();
                    page->_DockPollReviewQueue();
                }
            });
            _dockGitBranchTimer.Start();
            agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "git-branch", "init", L"interval_sec=3");
        }
        _DockRefreshGitBranch();
    }

    // 刷新侧栏搜索框上方的当前 Git 分支（UI 线程仅采集路径，磁盘 .git/HEAD 读取移至后台线程）。
    // Args: 无。
    // Returns: 无。
    // Raises: 无（noexcept，异常记录至诊断日志）。
    void TerminalPage::_DockRefreshGitBranch() noexcept
    {
        using namespace Windows::UI::Xaml;
        try
        {
            if (!_dockWorkbench) return;
            const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
            const auto branchButton = sidebar->DockGitBranchButton();
            const auto homeVisible = DockHome().Visibility() == Visibility::Visible;
            std::wstring primaryDir;
            std::wstring primarySource;
            std::wstring fallbackDir;
            std::wstring fallbackSource;
            bool isSsh = false;
            if (!homeVisible)
            {
                if (const auto tab = _GetFocusedTab())
                {
                    if (const auto impl = _GetTabImpl(tab); impl && impl->GetActivePane())
                    {
                        if (const auto control = impl->GetActivePane()->GetTerminalControl())
                        {
                            isSsh = agent_dock::ssh::IsSshCommandline(control.Settings().Commandline());
                            if (!isSsh)
                            {
                                primaryDir = std::wstring{ control.WorkingDirectory() };
                                if (!primaryDir.empty()) primarySource = L"cwd";
                                if (const auto hostIt = _dockHostInstances.find(control.ContentId()); hostIt != _dockHostInstances.end())
                                {
                                    for (const auto& ws : _dockWorkbenchSnapshot.workspaces)
                                    {
                                        for (const auto& agent : ws.agents)
                                        {
                                            for (const auto& s : agent.sessions)
                                            {
                                                if (s.key.appSessionId == hostIt->second.id)
                                                {
                                                    fallbackDir = ws.path;
                                                    fallbackSource = L"session-ws";
                                                    break;
                                                }
                                            }
                                            if (!fallbackDir.empty()) break;
                                        }
                                        if (!fallbackDir.empty()) break;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (!isSsh && fallbackDir.empty() && !_dockActiveWorkspace.empty())
            {
                for (const auto& ws : _dockWorkbenchSnapshot.workspaces)
                {
                    if (ws.id == _dockActiveWorkspace)
                    {
                        fallbackDir = ws.path;
                        fallbackSource = L"active-ws";
                        break;
                    }
                }
            }
            if (primaryDir.empty() && !fallbackDir.empty())
            {
                primaryDir = std::move(fallbackDir);
                primarySource = std::move(fallbackSource);
                fallbackDir.clear();
                fallbackSource.clear();
            }
            if (isSsh || primaryDir.empty())
            {
                const auto diag = std::wstring{ L"skip home=" } + (homeVisible ? L"1" : L"0") +
                                  L" ssh=" + (isSsh ? L"1" : L"0") +
                                  L" active_ws=" + _dockActiveWorkspace +
                                  L" ws_count=" + std::to_wstring(_dockWorkbenchSnapshot.workspaces.size());
                if (_dockGitBranchLastDiag != diag)
                {
                    _dockGitBranchLastDiag = diag;
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "git-branch", "skip", diag);
                }
                _dockCurrentGitBranch.clear();
                _dockCurrentGitRepoRoot.clear();
                if (branchButton.Visibility() != Visibility::Collapsed)
                {
                    branchButton.Visibility(Visibility::Collapsed);
                }
                return;
            }
            auto scanFlag = _dockGitBranchScanInFlight;
            bool expected = false;
            if (!scanFlag || !scanFlag->compare_exchange_strong(expected, true, std::memory_order_acq_rel))
            {
                return;
            }
            const auto queue = make_weak(Windows::System::DispatcherQueue::GetForCurrentThread());
            std::thread([weak = get_weak(), queue, scanFlag,
                         primaryDir = std::move(primaryDir), primarySource = std::move(primarySource),
                         fallbackDir = std::move(fallbackDir), fallbackSource = std::move(fallbackSource)]() mutable {
                auto resetInFlight = wil::scope_exit([&] {
                    scanFlag->store(false, std::memory_order_release);
                });
                try
                {
                    winrt::init_apartment(winrt::apartment_type::multi_threaded);
                }
                catch (...) {}

                agent_dock::GitBranchProbeResult probe;
                std::wstring usedSource = primarySource;
                std::wstring primaryReason;
                try
                {
                    probe = agent_dock::ResolveGitBranchWithDiag(primaryDir);
                    primaryReason = probe.reason;
                    if (!probe.info && !fallbackDir.empty() && fallbackDir != primaryDir)
                    {
                        auto fallbackProbe = agent_dock::ResolveGitBranchWithDiag(fallbackDir);
                        if (fallbackProbe.info)
                        {
                            probe = std::move(fallbackProbe);
                            usedSource = fallbackSource;
                        }
                        else
                        {
                            probe.reason = primaryReason + L"|fallback:" + fallbackProbe.reason;
                        }
                    }
                }
                catch (...)
                {
                    probe.reason = L"exception";
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "git-branch", "scan-exception",
                        L"source=" + primarySource + L" primary=" + primaryDir + L" fallback=" + fallbackDir);
                }

                try
                {
                    if (const auto dispatcher = queue.get())
                    {
                        const bool enqueued = dispatcher.TryEnqueue([weak, scanFlag,
                                                                     probe = std::move(probe),
                                                                     usedSource = std::move(usedSource),
                                                                     primaryDir = std::move(primaryDir),
                                                                     fallbackDir = std::move(fallbackDir)] {
                            auto uiReset = wil::scope_exit([&] {
                                scanFlag->store(false, std::memory_order_release);
                            });
                            const auto page = weak.get();
                            if (!page) return;
                            try
                            {
                                const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
                                const auto btn = nav->DockGitBranchButton();
                                const auto txt = nav->DockGitBranchText();
                                if (probe.info)
                                {
                                    const auto& info = *probe.info;
                                    const auto diag = L"ok source=" + usedSource + L" branch=" + info.branch +
                                                      L" repo=" + info.repoRoot + L" detached=" + (info.detached ? L"1" : L"0");
                                    if (page->_dockGitBranchLastDiag != diag)
                                    {
                                        page->_dockGitBranchLastDiag = diag;
                                        agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "git-branch", "resolved", diag);
                                    }
                                    const bool changed = page->_dockCurrentGitBranch != info.branch ||
                                                         page->_dockCurrentGitRepoRoot != info.repoRoot ||
                                                         btn.Visibility() != Visibility::Visible;
                                    page->_dockCurrentGitBranch = info.branch;
                                    page->_dockCurrentGitRepoRoot = info.repoRoot;
                                    if (GetTickCount64() >= page->_dockGitBranchCopiedUntil &&
                                        (changed || txt.Text() != hstring{ info.branch }))
                                    {
                                        txt.Text(hstring{ info.branch });
                                    }
                                    if (changed)
                                    {
                                        const auto tip = info.branch + L"\n" + info.repoRoot + L"\n点击复制分支名";
                                        Controls::ToolTipService::SetToolTip(btn, box_value(hstring{ tip }));
                                        Automation::AutomationProperties::SetName(btn, hstring{ L"当前代码分支 " + info.branch });
                                        btn.Visibility(Visibility::Visible);
                                    }
                                }
                                else
                                {
                                    const auto diag = L"miss reason=" + probe.reason + L" source=" + usedSource +
                                                      L" primary=" + primaryDir + L" fallback=" + fallbackDir;
                                    if (page->_dockGitBranchLastDiag != diag)
                                    {
                                        page->_dockGitBranchLastDiag = diag;
                                        agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "git-branch", "not-found", diag);
                                    }
                                    page->_dockCurrentGitBranch.clear();
                                    page->_dockCurrentGitRepoRoot.clear();
                                    if (btn.Visibility() != Visibility::Collapsed)
                                    {
                                        btn.Visibility(Visibility::Collapsed);
                                    }
                                }
                            }
                            catch (...)
                            {
                                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "git-branch", "ui-update-failed");
                            }
                        });
                        if (enqueued)
                        {
                            resetInFlight.release();
                        }
                        else
                        {
                            agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "git-branch", "dispatch-failed", L"reason=try_enqueue_false");
                        }
                    }
                    else
                    {
                        agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "git-branch", "dispatch-failed", L"reason=dispatcher_expired");
                    }
                }
                catch (...)
                {
                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "git-branch", "dispatch-failed", L"reason=exception");
                }
            }).detach();
        }
        catch (...)
        {
            if (_dockGitBranchScanInFlight) _dockGitBranchScanInFlight->store(false, std::memory_order_release);
            agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "git-branch", "refresh-exception");
        }
    }

    namespace
    {
        // 通过可信本地 memory-service IPC 串行调用 schedule.* 单源接口（供后台线程调用）。
        agent_dock::HistoryHostResult CallDockScheduleRpc(const std::string& method, const Json::Value& params)
        {
            static std::mutex channelGate;
            static std::shared_ptr<agent_dock::MemoryChannel> sharedChannel;
            static uint64_t boundEpoch = 0;

            auto& hosts = agent_dock::DockServiceHosts::Shared();
            std::shared_ptr<agent_dock::MemoryChannel> channel;
            uint64_t currentEpoch = 0;
            {
                std::lock_guard lock{ hosts.gate };
                auto started = hosts.Ensure();
                if (!started.ok()) return started;
                currentEpoch = hosts.epoch;
            }
            {
                std::lock_guard lock{ channelGate };
                if (!sharedChannel || boundEpoch != currentEpoch)
                {
                    auto bound = hosts.host->Bind("agent-dock-bot-default", agent_dock::MemoryActor::User);
                    if (!bound.result.ok() || !bound.channel) return bound.result;
                    sharedChannel = std::move(bound.channel);
                    boundEpoch = currentEpoch;
                }
                channel = sharedChannel;
            }
            Json::Value req(Json::objectValue);
            req["id"] = 1;
            req["method"] = method;
            req["params"] = params.isObject() ? params : Json::Value(Json::objectValue);
            auto res = hosts.host->Call(channel, req, 8000);
            if (!res.ok())
            {
                std::lock_guard lock{ channelGate };
                if (boundEpoch == currentEpoch) sharedChannel.reset();
            }
            return res;
        }
    }

    // 复用后台轮询统计刷新左侧栏「自动化」轻量角标。
    void TerminalPage::_DockUpdateAutomationBadge(size_t enabledSchedules, size_t activeQueue) noexcept
    {
        try
        {
            const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
            auto label = sidebar->AutomationBadgeLabel();
            if (enabledSchedules == 0 && activeQueue == 0)
            {
                if (label.Visibility() != Windows::UI::Xaml::Visibility::Collapsed)
                {
                    label.Visibility(Windows::UI::Xaml::Visibility::Collapsed);
                }
                return;
            }
            std::wstring text;
            if (enabledSchedules > 0) text += std::to_wstring(enabledSchedules) + L" 定时";
            if (activeQueue > 0)
            {
                if (!text.empty()) text += L" · ";
                text += std::to_wstring(activeQueue) + L" 排队";
            }
            label.Text(hstring{ text });
            if (label.Visibility() != Windows::UI::Xaml::Visibility::Visible)
            {
                label.Visibility(Windows::UI::Xaml::Visibility::Visible);
            }
        }
        catch (...) {}
    }

    // 轮询定时任务与本地 ~/.agent-dock/review-queue 队列：定时任务按 15 秒节流评估，队列每 3 秒扫描。
    void TerminalPage::_DockPollReviewQueue(bool forceScheduleTick) noexcept
    {
        try
        {
            if (!_dockWorkbench) return;
            bool expected = false;
            if (!_dockReviewPollInFlight.compare_exchange_strong(expected, true))
            {
                return;
            }
            const auto queueDir = agent_dock::DockServiceHosts::Shared().InstructionsPath().parent_path() / L"review-queue";
            const auto queue = make_weak(Windows::System::DispatcherQueue::GetForCurrentThread());
            const uint64_t nowTick = GetTickCount64();
            const uint64_t lastTick = _dockLastScheduleTickMs.load(std::memory_order_relaxed);
            const bool shouldRunScheduleTick = forceScheduleTick || lastTick == 0 || (nowTick >= lastTick && (nowTick - lastTick) >= 15000);
            if (shouldRunScheduleTick)
            {
                _dockLastScheduleTickMs.store(nowTick, std::memory_order_relaxed);
            }
            const size_t cachedSchedules = _dockCachedEnabledSchedules.load(std::memory_order_relaxed);
            const bool botLaneIdle = _DockIsBotLaneIdle(false);
            const bool autoLaneIdle = _DockIsBotLaneIdle(true);
            std::thread([weak = get_weak(), queue, queueDir, shouldRunScheduleTick, cachedSchedules, botLaneIdle, autoLaneIdle]() {
                size_t enabledSchedules = cachedSchedules;
                size_t activeQueueCount = 0;
                std::optional<agent_dock::ReviewQueueItem> nextBotPending;
                std::optional<agent_dock::ReviewQueueItem> nextAutoPending;
                std::vector<agent_dock::ReviewQueueItem> reviewedItems;
                std::unordered_set<std::string> dispatchedIds;
                try
                {
                    // 1. 按 15 秒节流触发 Rust 单源定时任务 tick（幂等入队并推进计划）。
                    if (shouldRunScheduleTick)
                    {
                        const auto tickRes = CallDockScheduleRpc("schedule.tick", Json::Value(Json::objectValue));
                        if (tickRes.ok() && tickRes.response["result"].isObject())
                        {
                            enabledSchedules = static_cast<size_t>(tickRes.response["result"].get("enabledCount", 0).asUInt64());
                            if (const auto p = weak.get())
                            {
                                p->_dockCachedEnabledSchedules.store(enabledSchedules, std::memory_order_relaxed);
                                p->_dockLastScheduleTickFailKey.clear();
                            }
                        }
                        else if (const auto p = weak.get())
                        {
                            const std::string failKey = std::to_string(static_cast<int>(tickRes.error));
                            if (p->_dockLastScheduleTickFailKey != failKey)
                            {
                                p->_dockLastScheduleTickFailKey = failKey;
                                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "bot-review", "schedule-tick-failed",
                                    L"error=" + std::to_wstring(static_cast<int>(tickRes.error)));
                            }
                        }
                    }

                    // 2. 扫描本地队列：回收超时 dispatched 防止永久死锁 + 幂等回写已完成定时任务。
                    auto items = agent_dock::LoadReviewQueue(queueDir);
                    const uint64_t nowMs = agent_dock::review_detail::NowMs();
                    for (auto& item : items)
                    {
                        if (item.status == "dispatched")
                        {
                            const bool isAuto = agent_dock::IsAutomationQueueItem(item);
                            const bool laneIdle = isAuto ? autoLaneIdle : botLaneIdle;
                            const uint64_t refMs = item.updatedAtMs ? item.updatedAtMs : item.createdAtMs;
                            const uint64_t ageMs = (refMs > 0 && nowMs >= refMs) ? (nowMs - refMs) : 0;
                            const bool hardTimeout = ageMs >= agent_dock::kDispatchedHardTimeoutMs;
                            const bool idleTimeout = laneIdle && ageMs >= agent_dock::kDispatchedIdleTimeoutMs;
                            if (hardTimeout || idleTimeout)
                            {
                                item.status = "failed";
                                item.verdict = "timeout";
                                item.comments = hardTimeout
                                    ? "任务超过 30 分钟未返回回执，已强制超时释放队列"
                                    : "会话空闲超时 10 分钟未返回回执，已自动释放队列";
                                item.updatedAtMs = nowMs;
                                agent_dock::SaveReviewQueueItem(queueDir, item);
                                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "bot-review", "review-dispatched-timeout",
                                    L"request_id=" + agent_dock::review_detail::Utf8ToWide(item.requestId) +
                                    L" kind=" + agent_dock::review_detail::Utf8ToWide(item.kind) +
                                    L" age_ms=" + std::to_wstring(ageMs) +
                                    L" hard=" + (hardTimeout ? L"true" : L"false"));
                                if (isAuto && !item.scheduleId.empty())
                                {
                                    Json::Value recParams(Json::objectValue);
                                    recParams["schedule_id"] = item.scheduleId;
                                    recParams["request_id"] = item.requestId;
                                    recParams["verdict"] = "failed";
                                    recParams["summary"] = item.comments;
                                    recParams["completed_at_ms"] = Json::UInt64(nowMs);
                                    CallDockScheduleRpc("schedule.record_result", recParams);
                                }
                                continue;
                            }
                            dispatchedIds.insert(item.requestId);
                        }
                        if (item.kind == "scheduled_task" && item.status == "reviewed")
                        {
                            Json::Value recParams(Json::objectValue);
                            recParams["schedule_id"] = item.scheduleId;
                            recParams["request_id"] = item.requestId;
                            recParams["verdict"] = item.verdict.empty() ? "completed" : item.verdict;
                            recParams["summary"] = !item.reply.empty() ? item.reply : item.comments;
                            recParams["completed_at_ms"] = Json::UInt64(item.updatedAtMs ? item.updatedAtMs : nowMs);
                            const auto recRes = CallDockScheduleRpc("schedule.record_result", recParams);
                            if (recRes.ok())
                            {
                                item.status = "delivered";
                                item.deliveredAtMs = agent_dock::review_detail::NowMs();
                                item.updatedAtMs = item.deliveredAtMs;
                                agent_dock::SaveReviewQueueItem(queueDir, item);
                                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-review", "schedule-result-recorded",
                                    L"request_id=" + agent_dock::review_detail::Utf8ToWide(item.requestId) +
                                    L" schedule_id=" + agent_dock::review_detail::Utf8ToWide(item.scheduleId));
                            }
                        }
                    }

                    for (const auto& item : items)
                    {
                        if (item.status == "pending" || item.status == "dispatched") ++activeQueueCount;
                    }
                    if (!items.empty())
                    {
                        nextBotPending = agent_dock::SelectNextPendingForLane(items, false);
                        nextAutoPending = agent_dock::SelectNextPendingForLane(items, true);
                        for (const auto& item : agent_dock::SelectReviewedItems(items))
                        {
                            if (item.kind != "scheduled_task") reviewedItems.push_back(item);
                        }
                    }
                }
                catch (...) {}

                if (const auto dispatcher = queue.get())
                {
                    dispatcher.TryEnqueue([weak, queueDir, enabledSchedules, activeQueueCount, nextBot = std::move(nextBotPending), nextAuto = std::move(nextAutoPending), reviewed = std::move(reviewedItems), dispatchedIds = std::move(dispatchedIds)] {
                        const auto page = weak.get();
                        if (!page) return;
                        const auto releaseFlag = wil::scope_exit([&] {
                            page->_dockReviewPollInFlight.store(false, std::memory_order_release);
                        });
                        try
                        {
                            page->_DockUpdateAutomationBadge(enabledSchedules, activeQueueCount);
                            if (!page->_dockWorkbench) return;

                            // 0. 投递后 3s / 8s 两段渐进补发回车：若仍未触发 bot-turn-started 且目标会话空闲则补发 \r。
                            const uint64_t nowMs = agent_dock::review_detail::NowMs();
                            const auto checkEnterRetry = [&](std::optional<TerminalPage::DockDispatchWatch>& watch,
                                                             bool isAutomation,
                                                             uint64_t currentGen,
                                                             const wchar_t* laneName) {
                                if (!watch) return;
                                if (!dispatchedIds.contains(watch->requestId) || currentGen != watch->botGeneration ||
                                    !page->_DockIsBotLaneIdle(isAutomation))
                                {
                                    watch.reset();
                                    return;
                                }
                                if (watch->retryCount >= 2 || nowMs < watch->dispatchedAtMs) return;
                                const uint64_t elapsedMs = nowMs - watch->dispatchedAtMs;
                                const uint64_t thresholdMs = watch->retryCount == 0
                                    ? agent_dock::kDispatchEnterRetry1DelayMs
                                    : agent_dock::kDispatchEnterRetry2DelayMs;
                                if (elapsedMs >= thresholdMs)
                                {
                                    ++watch->retryCount;
                                    if (page->_DockRetryBotLaneEnter(isAutomation, watch->botGeneration))
                                    {
                                        agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-review", "dispatch-enter-retry",
                                            L"lane=" + std::wstring{ laneName } +
                                            L" attempt=" + std::to_wstring(watch->retryCount) +
                                            L" request_id=" + agent_dock::review_detail::Utf8ToWide(watch->requestId));
                                    }
                                }
                            };
                            checkEnterRetry(page->_dockBotDispatchWatch, false, page->_dockBotGeneration, L"bot");
                            checkEnterRetry(page->_dockAutomationDispatchWatch, true, page->_dockAutomationBotGeneration, L"automation");

                            if (!nextBot && !nextAuto && reviewed.empty()) return;
                            const auto sidebar = get_self<implementation::DockSidebar>(page->DockNavigation());

                            // 1A. 助手通道：投递 review / message 给「我的助手」（独立 FIFO）。
                            if (nextBot && page->_dockDispatchingRequestId.empty())
                            {
                                if (page->_dockBot)
                                {
                                    const auto fresh = agent_dock::LoadReviewQueueItem(queueDir, nextBot->requestId);
                                    if (fresh && fresh->status == "pending")
                                    {
                                        const auto prompt = agent_dock::FormatBotReviewPrompt(*fresh);
                                        const auto reqId = fresh->requestId;
                                        const auto reqTitle = fresh->title;
                                        const auto reqKind = fresh->kind;
                                        const uint64_t botGen = page->_dockBotGeneration;
                                        std::string blockReason;
                                        page->_dockDispatchingRequestId = reqId;
                                        const bool started = page->_DockSendInputToBotIfIdle(
                                            hstring{ prompt },
                                            &blockReason,
                                            reqId,
                                            [weak, queueDir, reqId, reqTitle, reqKind, botGen](DockSubmitOutcome outcome) {
                                                const auto self = weak.get();
                                                if (!self) return;
                                                if (self->_dockDispatchingRequestId == reqId) self->_dockDispatchingRequestId.clear();
                                                const auto sb = get_self<implementation::DockSidebar>(self->DockNavigation());
                                                if (outcome == DockSubmitOutcome::Submitted)
                                                {
                                                    const uint64_t ts = agent_dock::review_detail::NowMs();
                                                    if (auto cur = agent_dock::LoadReviewQueueItem(queueDir, reqId); cur && cur->status == "pending")
                                                    {
                                                        cur->status = "dispatched";
                                                        cur->updatedAtMs = ts;
                                                        agent_dock::SaveReviewQueueItem(queueDir, *cur);
                                                    }
                                                    self->_dockBotDispatchWatch = TerminalPage::DockDispatchWatch{ reqId, ts, botGen, 0 };
                                                    self->_dockReviewWakePendingId.clear();
                                                    self->_dockLastReviewDeferKey.clear();
                                                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-review", "review-dispatched",
                                                        L"lane=bot request_id=" + agent_dock::review_detail::Utf8ToWide(reqId) +
                                                        L" kind=" + agent_dock::review_detail::Utf8ToWide(reqKind) +
                                                        L" title=" + agent_dock::review_detail::Utf8ToWide(reqTitle));
                                                    const std::wstring prefix = reqKind == "message"
                                                        ? L"已将消息投递给助手："
                                                        : L"已将 Review 请求投递给助手：";
                                                    sb->StatusText().Text(hstring{ prefix + agent_dock::review_detail::Utf8ToWide(reqTitle) });
                                                }
                                                else if (outcome == DockSubmitOutcome::BodyOnlySkippedEnter)
                                                {
                                                    if (auto cur = agent_dock::LoadReviewQueueItem(queueDir, reqId); cur && cur->status == "pending")
                                                    {
                                                        cur->status = "failed";
                                                        cur->verdict = "failed";
                                                        cur->comments = "正文已写入助手终端但未完成回车提交，请检查助手终端。";
                                                        cur->updatedAtMs = agent_dock::review_detail::NowMs();
                                                        agent_dock::SaveReviewQueueItem(queueDir, *cur);
                                                    }
                                                    sb->StatusText().Text(L"任务正文已写入但未完成回车提交，已标记失败以免阻塞队列");
                                                }
                                            });
                                        if (!started)
                                        {
                                            page->_dockDispatchingRequestId.clear();
                                            const auto deferKey = nextBot->requestId + "|" + blockReason;
                                            if (page->_dockLastReviewDeferKey != deferKey)
                                            {
                                                page->_dockLastReviewDeferKey = deferKey;
                                                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "bot-review", "review-dispatch-deferred",
                                                    L"lane=bot request_id=" + agent_dock::review_detail::Utf8ToWide(nextBot->requestId) +
                                                    L" reason=" + agent_dock::review_detail::Utf8ToWide(blockReason));
                                            }
                                        }
                                    }
                                }
                                else if (page->_dockReviewWakePendingId != nextBot->requestId)
                                {
                                    page->_dockReviewWakePendingId = nextBot->requestId;
                                    const auto state = agent_dock::LoadBotState();
                                    const auto& paths = page->_dockWorkbenchSnapshot.botExecutables;
                                    if (!state.agent.empty() && paths.contains(state.agent))
                                    {
                                        agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-review", "review-wake-bot",
                                            L"request_id=" + agent_dock::review_detail::Utf8ToWide(nextBot->requestId) +
                                            L" agent=" + state.agent);
                                        sidebar->StatusText().Text(L"收到助手任务，正在唤醒助手…");
                                        page->_DockOpenBot(paths.at(state.agent), [weak](std::wstring message) {
                                            if (const auto self = weak.get())
                                                get_self<implementation::DockSidebar>(self->DockNavigation())->StatusText().Text(hstring{ message });
                                        }, {}, state.agent);
                                    }
                                    else
                                    {
                                        const auto deferKey = nextBot->requestId + "|bot_not_configured";
                                        if (page->_dockLastReviewDeferKey != deferKey)
                                        {
                                            page->_dockLastReviewDeferKey = deferKey;
                                            agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "bot-review", "review-dispatch-deferred",
                                                L"lane=bot request_id=" + agent_dock::review_detail::Utf8ToWide(nextBot->requestId) + L" reason=bot_not_configured");
                                        }
                                        sidebar->StatusText().Text(L"收到助手任务，请先在「我的助手」中配置 Agent");
                                    }
                                }
                            }

                            // 1B. 自动化通道：定时任务独立投递给「自动化」会话，与「我的助手」完全隔离。
                            if (nextAuto && page->_dockAutomationDispatchingRequestId.empty())
                            {
                                if (page->_dockAutomationBot)
                                {
                                    const auto fresh = agent_dock::LoadReviewQueueItem(queueDir, nextAuto->requestId);
                                    if (fresh && fresh->status == "pending")
                                    {
                                        const auto prompt = agent_dock::FormatBotReviewPrompt(*fresh);
                                        const auto reqId = fresh->requestId;
                                        const auto reqTitle = fresh->title;
                                        const uint64_t autoGen = page->_dockAutomationBotGeneration;
                                        std::string blockReason;
                                        page->_dockAutomationDispatchingRequestId = reqId;
                                        const bool started = page->_DockSendInputToAutomationIfIdle(
                                            hstring{ prompt },
                                            &blockReason,
                                            reqId,
                                            [weak, queueDir, reqId, reqTitle, autoGen](DockSubmitOutcome outcome) {
                                                const auto self = weak.get();
                                                if (!self) return;
                                                if (self->_dockAutomationDispatchingRequestId == reqId) self->_dockAutomationDispatchingRequestId.clear();
                                                const auto sb = get_self<implementation::DockSidebar>(self->DockNavigation());
                                                if (outcome == DockSubmitOutcome::Submitted)
                                                {
                                                    const uint64_t ts = agent_dock::review_detail::NowMs();
                                                    if (auto cur = agent_dock::LoadReviewQueueItem(queueDir, reqId); cur && cur->status == "pending")
                                                    {
                                                        cur->status = "dispatched";
                                                        cur->updatedAtMs = ts;
                                                        agent_dock::SaveReviewQueueItem(queueDir, *cur);
                                                    }
                                                    self->_dockAutomationDispatchWatch = TerminalPage::DockDispatchWatch{ reqId, ts, autoGen, 0 };
                                                    self->_dockAutomationWakePendingId.clear();
                                                    self->_dockLastAutomationDeferKey.clear();
                                                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-review", "review-dispatched",
                                                        L"lane=automation request_id=" + agent_dock::review_detail::Utf8ToWide(reqId) +
                                                        L" kind=scheduled_task title=" + agent_dock::review_detail::Utf8ToWide(reqTitle));
                                                    sb->StatusText().Text(hstring{ L"已将定时任务投递给自动化会话：" + agent_dock::review_detail::Utf8ToWide(reqTitle) });
                                                }
                                                else if (outcome == DockSubmitOutcome::BodyOnlySkippedEnter)
                                                {
                                                    if (auto cur = agent_dock::LoadReviewQueueItem(queueDir, reqId); cur && cur->status == "pending")
                                                    {
                                                        cur->status = "failed";
                                                        cur->verdict = "failed";
                                                        cur->comments = "正文已写入自动化会话但未完成回车提交，已标记失败。";
                                                        cur->updatedAtMs = agent_dock::review_detail::NowMs();
                                                        agent_dock::SaveReviewQueueItem(queueDir, *cur);
                                                    }
                                                    sb->StatusText().Text(L"定时任务正文已写入但未完成回车提交，已标记失败以免阻塞队列");
                                                }
                                            });
                                        if (!started)
                                        {
                                            page->_dockAutomationDispatchingRequestId.clear();
                                            const auto deferKey = nextAuto->requestId + "|" + blockReason;
                                            if (page->_dockLastAutomationDeferKey != deferKey)
                                            {
                                                page->_dockLastAutomationDeferKey = deferKey;
                                                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "bot-review", "review-dispatch-deferred",
                                                    L"lane=automation request_id=" + agent_dock::review_detail::Utf8ToWide(nextAuto->requestId) +
                                                    L" reason=" + agent_dock::review_detail::Utf8ToWide(blockReason));
                                            }
                                        }
                                    }
                                }
                                else if (page->_dockAutomationWakePendingId != nextAuto->requestId)
                                {
                                    page->_dockAutomationWakePendingId = nextAuto->requestId;
                                    const auto state = agent_dock::LoadAutomationBotState();
                                    const auto& paths = page->_dockWorkbenchSnapshot.botExecutables;
                                    if (!state.agent.empty() && paths.contains(state.agent))
                                    {
                                        agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-review", "review-wake-automation",
                                            L"request_id=" + agent_dock::review_detail::Utf8ToWide(nextAuto->requestId) +
                                            L" agent=" + state.agent);
                                        sidebar->StatusText().Text(L"收到定时任务，正在后台唤醒自动化会话…");
                                        page->_DockOpenAutomationBot(paths.at(state.agent), [weak](std::wstring message) {
                                            if (const auto self = weak.get())
                                                get_self<implementation::DockSidebar>(self->DockNavigation())->StatusText().Text(hstring{ message });
                                        }, state.agent, false);
                                    }
                                    else
                                    {
                                        const auto deferKey = nextAuto->requestId + "|automation_not_configured";
                                        if (page->_dockLastAutomationDeferKey != deferKey)
                                        {
                                            page->_dockLastAutomationDeferKey = deferKey;
                                            agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "bot-review", "review-dispatch-deferred",
                                                L"lane=automation request_id=" + agent_dock::review_detail::Utf8ToWide(nextAuto->requestId) + L" reason=automation_not_configured");
                                        }
                                        sidebar->StatusText().Text(L"收到定时任务，请先为「自动化」配置 Agent");
                                    }
                                }
                            }

                            // 2. 将助手已完成的 reviewed 任务自动回推原会话（每终端每轮至多投递 1 条，两阶段成功后才落盘 delivered）。
                            std::unordered_set<uint64_t> scheduledThisTick;
                            for (const auto& item : reviewed)
                            {
                                if (page->_dockDeliveringRequestIds.contains(item.requestId)) continue;
                                const auto targetSessionId = agent_dock::review_detail::Utf8ToWide(item.sourceSessionId);
                                const auto targetWorkspaceId = agent_dock::review_detail::Utf8ToWide(item.workspaceId);
                                Microsoft::Terminal::Control::TermControl targetControl{ nullptr };
                                std::wstring resolvedSessionId;
                                for (const auto& tab : page->_tabs)
                                {
                                    const auto impl = page->_GetTabImpl(tab);
                                    if (!impl || !impl->GetRootPane()) continue;
                                    impl->GetRootPane()->WalkTree([&](const auto& pane) {
                                        if (targetControl) return;
                                        const auto ctrl = pane->GetTerminalControl();
                                        if (!ctrl) return;
                                        const auto hostIt = page->_dockHostInstances.find(ctrl.ContentId());
                                        if (hostIt == page->_dockHostInstances.end()) return;
                                        const auto& sessionId = hostIt->second.id;
                                        if (!targetSessionId.empty())
                                        {
                                            if (sessionId == targetSessionId)
                                            {
                                                targetControl = ctrl;
                                                resolvedSessionId = sessionId;
                                            }
                                        }
                                        else if (!targetWorkspaceId.empty())
                                        {
                                            for (const auto& ws : page->_dockWorkbenchSnapshot.workspaces)
                                            {
                                                if (ws.id != targetWorkspaceId) continue;
                                                for (const auto& agent : ws.agents)
                                                    for (const auto& s : agent.sessions)
                                                        if (s.key.appSessionId == sessionId)
                                                        {
                                                            targetControl = ctrl;
                                                            resolvedSessionId = sessionId;
                                                        }
                                            }
                                        }
                                    });
                                    if (targetControl) break;
                                }
                                const bool sourceBusy = [&] {
                                    if (const auto it = page->_dockActivitySubscriptions.find(resolvedSessionId); it != page->_dockActivitySubscriptions.end() && it->second)
                                        return it->second->lastBusy.load(std::memory_order_relaxed);
                                    return false;
                                }();
                                const uint64_t targetContentId = targetControl ? targetControl.ContentId() : 0;
                                const bool terminalBusy = targetControl &&
                                    (page->_dockTerminalSubmitInFlight.contains(targetContentId) || scheduledThisTick.contains(targetContentId));
                                if (targetControl && !resolvedSessionId.empty() && !sourceBusy && !terminalBusy)
                                {
                                    const auto fresh = agent_dock::LoadReviewQueueItem(queueDir, item.requestId);
                                    if (!fresh || fresh->status != "reviewed") continue;
                                    scheduledThisTick.insert(targetContentId);
                                    page->_dockDeliveringRequestIds.insert(fresh->requestId);
                                    const auto reqId = fresh->requestId;
                                    const auto reqKind = fresh->kind;
                                    const auto reqVerdict = fresh->verdict;
                                    page->_DockSendInputAndSubmitAsync(
                                        targetControl,
                                        agent_dock::FormatSourceReviewFeedback(*fresh),
                                        "source-deliver",
                                        reqId,
                                        false,
                                        [weak, queueDir, reqId, reqKind, reqVerdict, resolvedSessionId](DockSubmitOutcome outcome) {
                                            const auto self = weak.get();
                                            if (!self) return;
                                            self->_dockDeliveringRequestIds.erase(reqId);
                                            const auto sb = get_self<implementation::DockSidebar>(self->DockNavigation());
                                            if (outcome == DockSubmitOutcome::Submitted)
                                            {
                                                if (auto cur = agent_dock::LoadReviewQueueItem(queueDir, reqId); cur && cur->status == "reviewed")
                                                {
                                                    cur->status = "delivered";
                                                    cur->deliveredAtMs = agent_dock::review_detail::NowMs();
                                                    cur->updatedAtMs = cur->deliveredAtMs;
                                                    agent_dock::SaveReviewQueueItem(queueDir, *cur);
                                                }
                                                self->_dockLastReviewDeliverDeferKey.clear();
                                                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-review", "review-delivered",
                                                    L"request_id=" + agent_dock::review_detail::Utf8ToWide(reqId) +
                                                    L" target_session=" + resolvedSessionId +
                                                    L" verdict=" + agent_dock::review_detail::Utf8ToWide(reqVerdict));
                                                sb->StatusText().Text(reqKind == "message"
                                                    ? L"助手已回复消息，内容已回传给原会话"
                                                    : L"助手已完成 Review，评审意见已回传给原会话");
                                            }
                                            else if (outcome == DockSubmitOutcome::BodyOnlySkippedEnter)
                                            {
                                                if (auto cur = agent_dock::LoadReviewQueueItem(queueDir, reqId); cur && cur->status == "reviewed")
                                                {
                                                    cur->status = "deliver_failed";
                                                    cur->updatedAtMs = agent_dock::review_detail::NowMs();
                                                    agent_dock::SaveReviewQueueItem(queueDir, *cur);
                                                }
                                                sb->StatusText().Text(L"回推正文已写入但未完成回车提交，请在自动化队列查看完整回复");
                                            }
                                        });
                                }
                                else
                                {
                                    const std::string reason = !targetControl
                                        ? "target_session_not_found"
                                        : (terminalBusy ? "target_submit_inflight" : "target_session_busy");
                                    const auto deferKey = item.requestId + "|" + reason;
                                    if (page->_dockLastReviewDeliverDeferKey != deferKey)
                                    {
                                        page->_dockLastReviewDeliverDeferKey = deferKey;
                                        agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Warn, "bot-review", "review-deliver-deferred",
                                            L"request_id=" + agent_dock::review_detail::Utf8ToWide(item.requestId) +
                                            L" reason=" + agent_dock::review_detail::Utf8ToWide(reason));
                                    }
                                }
                            }
                        }
                        catch (...) {}
                    });
                }
                else if (const auto page = weak.get())
                {
                    page->_dockReviewPollInFlight.store(false, std::memory_order_release);
                }
            }).detach();
        }
        catch (...)
        {
            _dockReviewPollInFlight.store(false, std::memory_order_release);
        }
    }

    // 右键菜单兜底入口：弹窗选择/确认待评审文档路径并写入 review-queue，复用统一 MCP 投递与回传链路。
    safe_void_coroutine TerminalPage::_DockRequestBotReviewDialog(std::wstring workspaceId, std::wstring sessionId)
    {
        const auto lifetime = get_strong();
        using namespace Windows::UI::Xaml::Controls;
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        try
        {
            const auto presenter = _dialogPresenter.get();
            if (!presenter) co_return;
            std::wstring workspacePath;
            for (const auto& ws : _dockWorkbenchSnapshot.workspaces)
            {
                if (ws.id == workspaceId) { workspacePath = ws.path; break; }
            }
            // 自动查找项目 docs 目录下最近修改的 .md 文件作为默认路径。
            std::wstring defaultDocPath;
            if (!workspacePath.empty())
            {
                std::error_code ec;
                std::filesystem::file_time_type latestTime{};
                const auto docsDir = std::filesystem::path(workspacePath) / L"docs";
                if (std::filesystem::is_directory(docsDir, ec))
                {
                    for (const auto& entry : std::filesystem::recursive_directory_iterator(docsDir, ec))
                    {
                        if (ec || !entry.is_regular_file(ec)) continue;
                        if (entry.path().extension() != L".md") continue;
                        const auto t = entry.last_write_time(ec);
                        if (!ec && (defaultDocPath.empty() || t > latestTime))
                        {
                            latestTime = t;
                            defaultDocPath = entry.path().wstring();
                        }
                    }
                }
            }

            StackPanel body;
            body.Spacing(8);
            TextBox pathBox;
            pathBox.Header(box_value(L"待 Review 文档绝对路径"));
            pathBox.Text(hstring{ defaultDocPath });
            TextBox focusBox;
            focusBox.Header(box_value(L"关注点（可选）"));
            focusBox.PlaceholderText(L"例如：检查并发边界、架构合理性或遗漏场景");
            body.Children().Append(pathBox);
            body.Children().Append(focusBox);

            ContentDialog dialog;
            dialog.Title(box_value(L"发给助手 Review"));
            dialog.Content(body);
            dialog.PrimaryButtonText(L"发送");
            dialog.CloseButtonText(L"取消");
            if (co_await presenter.ShowDialog(dialog) != ContentDialogResult::Primary) co_return;

            const auto docPath = std::wstring{ pathBox.Text() };
            std::error_code ec;
            if (docPath.empty() || !std::filesystem::is_regular_file(docPath, ec))
            {
                sidebar->StatusText().Text(L"文档路径无效或文件不存在");
                co_return;
            }
            const auto queueDir = agent_dock::DockServiceHosts::Shared().InstructionsPath().parent_path() / L"review-queue";
            agent_dock::ReviewQueueItem item;
            const auto now = agent_dock::review_detail::NowMs();
            item.requestId = "rev_" + std::to_string(now) + "_ui";
            item.title = agent_dock::review_detail::WideToUtf8(std::filesystem::path(docPath).filename().wstring());
            item.docType = "design";
            item.docPath = agent_dock::review_detail::WideToUtf8(docPath);
            item.workspaceId = agent_dock::review_detail::WideToUtf8(workspaceId);
            item.workspacePath = agent_dock::review_detail::WideToUtf8(workspacePath);
            item.sourceSessionId = agent_dock::review_detail::WideToUtf8(sessionId);
            item.focus = agent_dock::review_detail::WideToUtf8(std::wstring{ focusBox.Text() });
            item.status = "pending";
            item.createdAtMs = now;
            item.updatedAtMs = now;
            if (agent_dock::SaveReviewQueueItem(queueDir, item))
            {
                sidebar->StatusText().Text(L"已加入助手 Review 队列，等待投递");
                _DockPollReviewQueue();
            }
        }
        catch (...)
        {
            sidebar->StatusText().Text(L"创建 Review 请求失败");
        }
    }

    // 打开左侧栏「自动化」双 Tab 统一管理弹窗（定时任务 + 消息队列）。
    // Args: initialQueueTab 为 true 时默认切换到「消息队列」Tab。
    // Returns: 异步协程。
    // Raises: 无；异常记录至侧栏状态。
    safe_void_coroutine TerminalPage::_DockShowAutomationDialog(bool initialQueueTab)
    {
        const auto lifetime = get_strong();
        using namespace Windows::UI::Xaml;
        using namespace Windows::UI::Xaml::Controls;
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        try
        {
            const auto presenter = _dialogPresenter.get();
            if (!presenter) co_return;
            const auto queueDir = agent_dock::DockServiceHosts::Shared().InstructionsPath().parent_path() / L"review-queue";
            const auto dispatcher = Windows::System::DispatcherQueue::GetForCurrentThread();

            struct AutomationDialogState
            {
                std::atomic<bool> closed{ false };
                std::atomic<uint64_t> scheduleGen{ 0 };
                std::atomic<uint64_t> queueGen{ 0 };
                bool editing{ false };
                std::string editingTaskId;
                std::vector<Json::Value> tasks;
                std::vector<agent_dock::ReviewQueueItem> queueItems;
                std::unordered_set<std::string> expandedTaskIds;
            };
            auto state = std::make_shared<AutomationDialogState>();

            ContentDialog dialog;
            dialog.Title(box_value(L"自动化 · 定时任务与消息队列"));
            dialog.CloseButtonText(L"关闭");
            dialog.DefaultButton(ContentDialogButton::Close);

            StackPanel root;
            root.Spacing(10);
            root.MinWidth(560);
            root.MaxWidth(640);

            // 顶部双 Tab 切换栏
            StackPanel tabBar;
            tabBar.Orientation(Orientation::Horizontal);
            tabBar.Spacing(8);
            Button schedTabBtn;
            schedTabBtn.Content(box_value(L"定时任务"));
            Button queueTabBtn;
            queueTabBtn.Content(box_value(L"消息队列"));
            tabBar.Children().Append(schedTabBtn);
            tabBar.Children().Append(queueTabBtn);
            root.Children().Append(tabBar);

            // ================= Tab 1: 定时任务 =================
            StackPanel schedPanel;
            schedPanel.Spacing(8);

            Grid schedToolbar;
            ColumnDefinition st0, st1, st2;
            st0.Width(Windows::UI::Xaml::GridLength{ 1, Windows::UI::Xaml::GridUnitType::Star });
            st1.Width(Windows::UI::Xaml::GridLength{ 0, Windows::UI::Xaml::GridUnitType::Auto });
            st2.Width(Windows::UI::Xaml::GridLength{ 0, Windows::UI::Xaml::GridUnitType::Auto });
            schedToolbar.ColumnDefinitions().Append(st0);
            schedToolbar.ColumnDefinitions().Append(st1);
            schedToolbar.ColumnDefinitions().Append(st2);

            TextBlock schedSummary;
            schedSummary.VerticalAlignment(Windows::UI::Xaml::VerticalAlignment::Center);
            schedSummary.Opacity(0.8);
            schedSummary.FontSize(12);
            Grid::SetColumn(schedSummary, 0);
            schedToolbar.Children().Append(schedSummary);

            Button newTaskBtn;
            newTaskBtn.Content(box_value(L"+ 新建任务"));
            newTaskBtn.Margin(Windows::UI::Xaml::Thickness{ 6, 0, 0, 0 });
            Grid::SetColumn(newTaskBtn, 1);
            schedToolbar.Children().Append(newTaskBtn);

            Button refreshSchedBtn;
            refreshSchedBtn.Content(box_value(L"刷新"));
            refreshSchedBtn.Margin(Windows::UI::Xaml::Thickness{ 6, 0, 0, 0 });
            Grid::SetColumn(refreshSchedBtn, 2);
            schedToolbar.Children().Append(refreshSchedBtn);
            schedPanel.Children().Append(schedToolbar);

            // 内嵌新建/编辑表单（打开时不覆盖用户草稿）
            Border formCard;
            formCard.Visibility(Visibility::Collapsed);
            formCard.Padding(Windows::UI::Xaml::Thickness{ 10, 8, 10, 8 });
            formCard.CornerRadius(Windows::UI::Xaml::CornerRadius{ 6, 6, 6, 6 });
            formCard.BorderThickness(Windows::UI::Xaml::Thickness{ 1, 1, 1, 1 });
            formCard.BorderBrush(Application::Current().Resources().Lookup(box_value(L"CardStrokeColorDefaultBrush")).as<Media::Brush>());

            StackPanel formStack;
            formStack.Spacing(6);
            TextBlock formHeader;
            formHeader.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
            formStack.Children().Append(formHeader);

            TextBox titleBox;
            titleBox.Header(box_value(L"任务名称（可选）"));
            titleBox.PlaceholderText(L"例如：工作日早间日志巡检");
            formStack.Children().Append(titleBox);

            Grid typeGrid;
            typeGrid.ColumnSpacing(8);
            ColumnDefinition tg0, tg1;
            tg0.Width(Windows::UI::Xaml::GridLength{ 1, Windows::UI::Xaml::GridUnitType::Star });
            tg1.Width(Windows::UI::Xaml::GridLength{ 1, Windows::UI::Xaml::GridUnitType::Star });
            typeGrid.ColumnDefinitions().Append(tg0);
            typeGrid.ColumnDefinitions().Append(tg1);

            ComboBox modeCombo;
            modeCombo.Header(box_value(L"触发方式"));
            modeCombo.HorizontalAlignment(HorizontalAlignment::Stretch);
            modeCombo.Items().Append(box_value(L"每天 (daily)"));
            modeCombo.Items().Append(box_value(L"工作日 (weekdays)"));
            modeCombo.Items().Append(box_value(L"每小时 (hourly)"));
            modeCombo.Items().Append(box_value(L"每周一 (weekly)"));
            modeCombo.Items().Append(box_value(L"自定义 Cron"));
            modeCombo.Items().Append(box_value(L"一次性定时 (once)"));
            modeCombo.SelectedIndex(0);
            Grid::SetColumn(modeCombo, 0);
            typeGrid.Children().Append(modeCombo);

            TextBox exprBox;
            exprBox.Header(box_value(L"时间 / Cron 表达式"));
            exprBox.PlaceholderText(L"HH:MM 或 5段Cron 或 YYYY-MM-DD HH:MM");
            exprBox.Text(L"09:00");
            Grid::SetColumn(exprBox, 1);
            typeGrid.Children().Append(exprBox);
            formStack.Children().Append(typeGrid);

            Grid optGrid;
            optGrid.ColumnSpacing(8);
            ColumnDefinition og0, og1;
            og0.Width(Windows::UI::Xaml::GridLength{ 1, Windows::UI::Xaml::GridUnitType::Star });
            og1.Width(Windows::UI::Xaml::GridLength{ 1, Windows::UI::Xaml::GridUnitType::Star });
            optGrid.ColumnDefinitions().Append(og0);
            optGrid.ColumnDefinitions().Append(og1);

            TextBox graceBox;
            graceBox.Header(box_value(L"错过宽限期（分钟）"));
            graceBox.Text(L"30");
            Grid::SetColumn(graceBox, 0);
            optGrid.Children().Append(graceBox);

            CheckBox enabledBox;
            enabledBox.Content(box_value(L"启用该定时任务"));
            enabledBox.IsChecked(true);
            enabledBox.VerticalAlignment(VerticalAlignment::Bottom);
            Grid::SetColumn(enabledBox, 1);
            optGrid.Children().Append(enabledBox);
            formStack.Children().Append(optGrid);

            TextBox promptBox;
            promptBox.Header(box_value(L"执行指令（Prompt）"));
            promptBox.PlaceholderText(L"输入任务到期后交由「我的助手」执行的自然语言指令");
            promptBox.AcceptsReturn(true);
            promptBox.TextWrapping(TextWrapping::Wrap);
            promptBox.MinHeight(72);
            promptBox.MaxHeight(140);
            formStack.Children().Append(promptBox);

            TextBlock formError;
            formError.Foreground(Media::SolidColorBrush{ Windows::UI::Colors::OrangeRed() });
            formError.FontSize(12);
            formError.Visibility(Visibility::Collapsed);
            formStack.Children().Append(formError);

            StackPanel formBtns;
            formBtns.Orientation(Orientation::Horizontal);
            formBtns.Spacing(8);
            Button saveTaskBtn;
            saveTaskBtn.Content(box_value(L"保存任务"));
            Button cancelTaskBtn;
            cancelTaskBtn.Content(box_value(L"取消"));
            formBtns.Children().Append(saveTaskBtn);
            formBtns.Children().Append(cancelTaskBtn);
            formStack.Children().Append(formBtns);

            formCard.Child(formStack);
            schedPanel.Children().Append(formCard);

            ListView schedList;
            schedList.SelectionMode(ListViewSelectionMode::None);
            schedList.MaxHeight(360);
            schedPanel.Children().Append(schedList);

            // ================= Tab 2: 消息队列 =================
            StackPanel queuePanel;
            queuePanel.Spacing(8);

            Grid queueToolbar;
            ColumnDefinition qt0, qt1, qt2, qt3;
            qt0.Width(Windows::UI::Xaml::GridLength{ 1, Windows::UI::Xaml::GridUnitType::Star });
            qt1.Width(Windows::UI::Xaml::GridLength{ 0, Windows::UI::Xaml::GridUnitType::Auto });
            qt2.Width(Windows::UI::Xaml::GridLength{ 0, Windows::UI::Xaml::GridUnitType::Auto });
            qt3.Width(Windows::UI::Xaml::GridLength{ 0, Windows::UI::Xaml::GridUnitType::Auto });
            queueToolbar.ColumnDefinitions().Append(qt0);
            queueToolbar.ColumnDefinitions().Append(qt1);
            queueToolbar.ColumnDefinitions().Append(qt2);
            queueToolbar.ColumnDefinitions().Append(qt3);

            TextBlock queueSummary;
            queueSummary.VerticalAlignment(VerticalAlignment::Center);
            queueSummary.Opacity(0.8);
            queueSummary.FontSize(12);
            Grid::SetColumn(queueSummary, 0);
            queueToolbar.Children().Append(queueSummary);

            Button clearDoneBtn;
            clearDoneBtn.Content(box_value(L"清理已完成"));
            clearDoneBtn.Margin(Windows::UI::Xaml::Thickness{ 6, 0, 0, 0 });
            Grid::SetColumn(clearDoneBtn, 1);
            queueToolbar.Children().Append(clearDoneBtn);

            Button forceClearBtn;
            forceClearBtn.Content(box_value(L"强制清空"));
            forceClearBtn.Margin(Windows::UI::Xaml::Thickness{ 6, 0, 0, 0 });
            Grid::SetColumn(forceClearBtn, 2);
            queueToolbar.Children().Append(forceClearBtn);

            Button refreshQueueBtn;
            refreshQueueBtn.Content(box_value(L"刷新"));
            refreshQueueBtn.Margin(Windows::UI::Xaml::Thickness{ 6, 0, 0, 0 });
            Grid::SetColumn(refreshQueueBtn, 3);
            queueToolbar.Children().Append(refreshQueueBtn);
            queuePanel.Children().Append(queueToolbar);

            ListView queueList;
            queueList.SelectionMode(ListViewSelectionMode::None);
            queueList.MaxHeight(360);
            queuePanel.Children().Append(queueList);

            root.Children().Append(schedPanel);
            root.Children().Append(queuePanel);

            auto switchTab = [schedPanel, queuePanel, schedTabBtn, queueTabBtn](bool showQueue) {
                schedPanel.Visibility(showQueue ? Visibility::Collapsed : Visibility::Visible);
                queuePanel.Visibility(showQueue ? Visibility::Visible : Visibility::Collapsed);
                schedTabBtn.FontWeight(showQueue ? Windows::UI::Text::FontWeights::Normal() : Windows::UI::Text::FontWeights::SemiBold());
                queueTabBtn.FontWeight(showQueue ? Windows::UI::Text::FontWeights::SemiBold() : Windows::UI::Text::FontWeights::Normal());
            };
            switchTab(initialQueueTab);

            // 使用独立刷新回调指针，弹窗关闭时置空防引用环泄漏。
            auto refreshSchedules = std::make_shared<std::function<void()>>();
            auto refreshQueue = std::make_shared<std::function<void()>>();
            std::weak_ptr<std::function<void()>> weakRefreshSched = refreshSchedules;
            std::weak_ptr<std::function<void()>> weakRefreshQueue = refreshQueue;

            auto openForm = [state, formCard, formHeader, titleBox, modeCombo, exprBox, graceBox, enabledBox, promptBox, formError](const Json::Value* existing) {
                state->editing = true;
                formError.Visibility(Visibility::Collapsed);
                if (!existing)
                {
                    state->editingTaskId.clear();
                    formHeader.Text(L"新建定时任务");
                    titleBox.Text(L"");
                    modeCombo.SelectedIndex(0);
                    exprBox.Text(L"09:00");
                    graceBox.Text(L"30");
                    enabledBox.IsChecked(true);
                    promptBox.Text(L"");
                }
                else
                {
                    state->editingTaskId = existing->get("id", "").asString();
                    formHeader.Text(L"编辑定时任务");
                    titleBox.Text(hstring{ agent_dock::review_detail::Utf8ToWide(existing->get("title", "").asString()) });
                    const auto stype = existing->get("scheduleType", "cron").asString();
                    const auto preset = existing->isMember("preset") && (*existing)["preset"].isString() ? (*existing)["preset"].asString() : "";
                    if (stype == "once")
                    {
                        modeCombo.SelectedIndex(5);
                        const auto nextLocal = existing->get("nextRunAtLocal", "").asString();
                        exprBox.Text(hstring{ agent_dock::review_detail::Utf8ToWide(nextLocal) });
                    }
                    else if (preset == "daily")
                    {
                        modeCombo.SelectedIndex(0);
                        exprBox.Text(L"09:00");
                    }
                    else if (preset == "weekdays")
                    {
                        modeCombo.SelectedIndex(1);
                        exprBox.Text(L"09:00");
                    }
                    else if (preset == "hourly")
                    {
                        modeCombo.SelectedIndex(2);
                        exprBox.Text(L"00:00");
                    }
                    else if (preset == "weekly")
                    {
                        modeCombo.SelectedIndex(3);
                        exprBox.Text(L"09:00");
                    }
                    else
                    {
                        modeCombo.SelectedIndex(4);
                        exprBox.Text(hstring{ agent_dock::review_detail::Utf8ToWide(existing->get("cronExpr", "").asString()) });
                    }
                    graceBox.Text(hstring{ std::to_wstring(existing->get("missedRunGraceMinutes", 30).asUInt64()) });
                    enabledBox.IsChecked(existing->get("enabled", true).asBool());
                    promptBox.Text(hstring{ agent_dock::review_detail::Utf8ToWide(existing->get("prompt", "").asString()) });
                }
                formCard.Visibility(Visibility::Visible);
            };

            *refreshSchedules = [weak = get_weak(), state, dispatcher, schedSummary, schedList, weakRefreshSched, weakRefreshQueue, openForm]() {
                if (state->closed.load(std::memory_order_acquire)) return;
                const uint64_t gen = ++state->scheduleGen;
                std::thread([weak, state, dispatcher, schedSummary, schedList, weakRefreshSched, weakRefreshQueue, openForm, gen]() {
                    const auto res = CallDockScheduleRpc("schedule.list", Json::Value(Json::objectValue));
                    std::vector<Json::Value> tasks;
                    if (res.ok() && res.response["result"]["tasks"].isArray())
                    {
                        for (const auto& t : res.response["result"]["tasks"]) tasks.push_back(t);
                    }
                    dispatcher.TryEnqueue([weak, state, dispatcher, schedSummary, schedList, weakRefreshSched, weakRefreshQueue, openForm, gen, tasks = std::move(tasks)]() mutable {
                        if (state->closed.load(std::memory_order_acquire) || gen != state->scheduleGen.load()) return;
                        state->tasks = std::move(tasks);
                        size_t enabledCount = 0;
                        for (const auto& t : state->tasks) if (t.get("enabled", false).asBool()) ++enabledCount;
                        schedSummary.Text(hstring{
                            L"共 " + std::to_wstring(state->tasks.size()) + L" 条任务 | 已启用 " + std::to_wstring(enabledCount) + L" 条" });

                        schedList.Items().Clear();
                        if (state->tasks.empty())
                        {
                            TextBlock empty;
                            empty.Text(L"暂无定时任务。可点击「+ 新建任务」或在任意会话用自然语言创建。");
                            empty.Opacity(0.7);
                            empty.Margin(Windows::UI::Xaml::Thickness{ 0, 10, 0, 10 });
                            schedList.Items().Append(empty);
                            return;
                        }
                        for (const auto& task : state->tasks)
                        {
                            const auto taskId = task.get("id", "").asString();
                            const bool isEnabled = task.get("enabled", false).asBool();
                            Border card;
                            card.HorizontalAlignment(HorizontalAlignment::Stretch);
                            card.Padding(Windows::UI::Xaml::Thickness{ 10, 8, 10, 8 });
                            card.Margin(Windows::UI::Xaml::Thickness{ 0, 0, 0, 6 });
                            card.CornerRadius(Windows::UI::Xaml::CornerRadius{ 6, 6, 6, 6 });
                            card.BorderThickness(Windows::UI::Xaml::Thickness{ 1, 1, 1, 1 });
                            card.BorderBrush(Application::Current().Resources().Lookup(box_value(L"CardStrokeColorDefaultBrush")).as<Media::Brush>());

                            StackPanel body;
                            body.Spacing(4);

                            Grid topRow;
                            ColumnDefinition c0, c1;
                            c0.Width(Windows::UI::Xaml::GridLength{ 1, Windows::UI::Xaml::GridUnitType::Star });
                            c1.Width(Windows::UI::Xaml::GridLength{ 0, Windows::UI::Xaml::GridUnitType::Auto });
                            topRow.ColumnDefinitions().Append(c0);
                            topRow.ColumnDefinitions().Append(c1);

                            TextBlock titleText;
                            const std::wstring prefix = isEnabled ? L"[启用] " : L"[暂停] ";
                            titleText.Text(hstring{ prefix + agent_dock::review_detail::Utf8ToWide(task.get("title", taskId).asString()) });
                            titleText.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
                            titleText.TextTrimming(TextTrimming::CharacterEllipsis);
                            Grid::SetColumn(titleText, 0);
                            topRow.Children().Append(titleText);

                            StackPanel actions;
                            actions.Orientation(Orientation::Horizontal);
                            actions.Spacing(4);

                            Button toggleBtn;
                            toggleBtn.Content(box_value(isEnabled ? L"暂停" : L"启用"));
                            toggleBtn.Click([state, taskId, isEnabled, dispatcher, weakRefreshSched](auto&&, auto&&) {
                                std::thread([state, taskId, isEnabled, dispatcher, weakRefreshSched]() {
                                    Json::Value p(Json::objectValue);
                                    p["task_id"] = taskId;
                                    p["enabled"] = !isEnabled;
                                    CallDockScheduleRpc("schedule.update", p);
                                    dispatcher.TryEnqueue([state, weakRefreshSched]() {
                                        if (!state->closed.load()) if (auto fn = weakRefreshSched.lock()) (*fn)();
                                    });
                                }).detach();
                            });
                            actions.Children().Append(toggleBtn);

                            Button runNowBtn;
                            runNowBtn.Content(box_value(L"立即执行"));
                            runNowBtn.Click([weak, state, taskId, dispatcher, weakRefreshSched, weakRefreshQueue](auto&&, auto&&) {
                                std::thread([weak, state, taskId, dispatcher, weakRefreshSched, weakRefreshQueue]() {
                                    Json::Value p(Json::objectValue);
                                    p["task_id"] = taskId;
                                    const auto r = CallDockScheduleRpc("schedule.run_now", p);
                                    dispatcher.TryEnqueue([weak, state, ok = r.ok(), weakRefreshSched, weakRefreshQueue]() {
                                        if (state->closed.load()) return;
                                        if (const auto page = weak.get())
                                        {
                                            if (ok) page->_DockPollReviewQueue();
                                            get_self<implementation::DockSidebar>(page->DockNavigation())->StatusText().Text(
                                                ok ? L"已将定时任务加入执行队列" : L"立即执行失败（可能已有同任务在途）");
                                        }
                                        if (auto fn = weakRefreshSched.lock()) (*fn)();
                                        if (auto qfn = weakRefreshQueue.lock()) (*qfn)();
                                    });
                                }).detach();
                            });
                            actions.Children().Append(runNowBtn);

                            Button editBtn;
                            editBtn.Content(box_value(L"编辑"));
                            editBtn.Click([task, openForm](auto&&, auto&&) { openForm(&task); });
                            actions.Children().Append(editBtn);

                            Button delBtn;
                            delBtn.Content(box_value(L"删除"));
                            delBtn.Click([state, taskId, dispatcher, weakRefreshSched](auto&&, auto&&) {
                                std::thread([state, taskId, dispatcher, weakRefreshSched]() {
                                    Json::Value p(Json::objectValue);
                                    p["task_id"] = taskId;
                                    CallDockScheduleRpc("schedule.delete", p);
                                    dispatcher.TryEnqueue([state, weakRefreshSched]() {
                                        if (!state->closed.load()) if (auto fn = weakRefreshSched.lock()) (*fn)();
                                    });
                                }).detach();
                            });
                            actions.Children().Append(delBtn);

                            Grid::SetColumn(actions, 1);
                            topRow.Children().Append(actions);
                            body.Children().Append(topRow);

                            const auto stype = task.get("scheduleType", "cron").asString();
                            const auto ruleText = stype == "once"
                                ? std::string("一次性")
                                : ("Cron: " + task.get("cronExpr", "").asString());
                            const auto nextText = task.isMember("nextRunAtLocal") && task["nextRunAtLocal"].isString()
                                ? task["nextRunAtLocal"].asString()
                                : std::string("无");
                            const auto lastStatus = task.get("lastStatus", "idle").asString();
                            TextBlock meta;
                            meta.FontSize(11);
                            meta.Opacity(0.8);
                            meta.Text(hstring{
                                agent_dock::review_detail::Utf8ToWide(ruleText + "  |  下次: " + nextText + "  |  上次状态: " + lastStatus) });
                            body.Children().Append(meta);

                            const auto lastSummary = task.get("lastSummary", "").asString();
                            if (!lastSummary.empty())
                            {
                                TextBlock sumBlock;
                                sumBlock.FontSize(11);
                                sumBlock.Opacity(0.75);
                                sumBlock.TextTrimming(TextTrimming::CharacterEllipsis);
                                sumBlock.Text(hstring{ L"摘要: " + agent_dock::review_detail::Utf8ToWide(lastSummary) });
                                body.Children().Append(sumBlock);
                            }

                            if (task.isMember("recentRuns") && task["recentRuns"].isArray() && !task["recentRuns"].empty())
                            {
                                const bool expanded = state->expandedTaskIds.contains(taskId);
                                Button histBtn;
                                histBtn.Content(box_value(hstring{
                                    (expanded ? L"收起执行历史 (" : L"展开执行历史 (") +
                                    std::to_wstring(task["recentRuns"].size()) + L")" }));
                                histBtn.FontSize(11);
                                histBtn.Padding(Windows::UI::Xaml::Thickness{ 6, 2, 6, 2 });
                                histBtn.Click([state, taskId, weakRefreshSched](auto&&, auto&&) {
                                    if (state->expandedTaskIds.contains(taskId)) state->expandedTaskIds.erase(taskId);
                                    else state->expandedTaskIds.insert(taskId);
                                    if (auto fn = weakRefreshSched.lock()) (*fn)();
                                });
                                body.Children().Append(histBtn);

                                if (expanded)
                                {
                                    StackPanel histStack;
                                    histStack.Spacing(2);
                                    histStack.Margin(Windows::UI::Xaml::Thickness{ 8, 2, 0, 2 });
                                    for (const auto& run : task["recentRuns"])
                                    {
                                        TextBlock rLine;
                                        rLine.FontSize(11);
                                        rLine.Opacity(0.75);
                                        rLine.TextTrimming(TextTrimming::CharacterEllipsis);
                                        rLine.Text(hstring{ agent_dock::review_detail::Utf8ToWide(
                                            "• [" + run.get("trigger", "scheduled").asString() + "] " +
                                            run.get("status", "").asString() + " — " +
                                            run.get("summary", "").asString()) });
                                        histStack.Children().Append(rLine);
                                    }
                                    body.Children().Append(histStack);
                                }
                            }

                            card.Child(body);
                            schedList.Items().Append(card);
                        }
                    });
                }).detach();
            };

            *refreshQueue = [weak = get_weak(), state, queueDir, dispatcher, queueSummary, queueList, clearDoneBtn, forceClearBtn, weakRefreshQueue]() {
                if (state->closed.load(std::memory_order_acquire)) return;
                const uint64_t gen = ++state->queueGen;
                std::thread([weak, state, queueDir, dispatcher, queueSummary, queueList, clearDoneBtn, forceClearBtn, weakRefreshQueue, gen]() {
                    auto items = agent_dock::LoadReviewQueue(queueDir);
                    std::reverse(items.begin(), items.end());
                    dispatcher.TryEnqueue([weak, state, queueDir, queueSummary, queueList, clearDoneBtn, forceClearBtn, weakRefreshQueue, gen, items = std::move(items)]() mutable {
                        if (state->closed.load(std::memory_order_acquire) || gen != state->queueGen.load()) return;
                        state->queueItems = std::move(items);
                        size_t activeCount = 0, reviewedCount = 0, doneCount = 0;
                        for (const auto& item : state->queueItems)
                        {
                            if (item.status == "pending" || item.status == "dispatched") ++activeCount;
                            else if (item.status == "reviewed") ++reviewedCount;
                            else ++doneCount;
                        }
                        queueSummary.Text(hstring{
                            L"共 " + std::to_wstring(state->queueItems.size()) +
                            L" 条 | 待处理/处理中 " + std::to_wstring(activeCount) +
                            L" | 待回推 " + std::to_wstring(reviewedCount) +
                            L" | 已完成/失败 " + std::to_wstring(doneCount) });
                        clearDoneBtn.IsEnabled(doneCount > 0);
                        forceClearBtn.IsEnabled(!state->queueItems.empty());

                        queueList.Items().Clear();
                        if (state->queueItems.empty())
                        {
                            TextBlock empty;
                            empty.Text(L"当前消息队列为空。");
                            empty.Opacity(0.7);
                            empty.Margin(Windows::UI::Xaml::Thickness{ 0, 10, 0, 10 });
                            queueList.Items().Append(empty);
                            return;
                        }
                        for (const auto& item : state->queueItems)
                        {
                            Border card;
                            card.HorizontalAlignment(HorizontalAlignment::Stretch);
                            card.Padding(Windows::UI::Xaml::Thickness{ 10, 8, 10, 8 });
                            card.Margin(Windows::UI::Xaml::Thickness{ 0, 0, 0, 6 });
                            card.CornerRadius(Windows::UI::Xaml::CornerRadius{ 6, 6, 6, 6 });
                            card.BorderThickness(Windows::UI::Xaml::Thickness{ 1, 1, 1, 1 });
                            card.BorderBrush(Application::Current().Resources().Lookup(box_value(L"CardStrokeColorDefaultBrush")).as<Media::Brush>());

                            Grid row;
                            ColumnDefinition col0, col1;
                            col0.Width(Windows::UI::Xaml::GridLength{ 1, Windows::UI::Xaml::GridUnitType::Star });
                            col1.Width(Windows::UI::Xaml::GridLength{ 0, Windows::UI::Xaml::GridUnitType::Auto });
                            row.ColumnDefinitions().Append(col0);
                            row.ColumnDefinitions().Append(col1);

                            StackPanel info;
                            info.Spacing(3);
                            const std::wstring kindLabel = item.kind == "message"
                                ? L"[消息] "
                                : (item.kind == "scheduled_task" ? L"[定时任务] " : L"[Review] ");
                            const std::wstring titleText = !item.title.empty()
                                ? agent_dock::review_detail::Utf8ToWide(item.title)
                                : agent_dock::review_detail::Utf8ToWide(item.requestId);
                            TextBlock header;
                            header.Text(hstring{ kindLabel + titleText });
                            header.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
                            header.TextTrimming(TextTrimming::CharacterEllipsis);
                            info.Children().Append(header);

                            TextBlock meta;
                            meta.FontSize(11);
                            meta.Opacity(0.75);
                            meta.Text(hstring{
                                L"状态: " + agent_dock::review_detail::Utf8ToWide(item.status) +
                                L"  |  ID: " + agent_dock::review_detail::Utf8ToWide(item.requestId) });
                            meta.TextTrimming(TextTrimming::CharacterEllipsis);
                            info.Children().Append(meta);

                            const std::string& preview = !item.reply.empty() ? item.reply : (!item.message.empty() ? item.message : item.comments);
                            if (!preview.empty())
                            {
                                TextBlock bodyPreview;
                                bodyPreview.FontSize(11);
                                bodyPreview.Opacity(0.7);
                                bodyPreview.TextTrimming(TextTrimming::CharacterEllipsis);
                                bodyPreview.Text(hstring{ agent_dock::review_detail::Utf8ToWide(agent_dock::review_detail::FlattenLine(preview.substr(0, 160))) });
                                info.Children().Append(bodyPreview);
                            }

                            Grid::SetColumn(info, 0);
                            row.Children().Append(info);

                            Button removeBtn;
                            removeBtn.Content(box_value(item.status == "dispatched" ? L"强制取消" : (item.status == "pending" ? L"取消" : L"删除")));
                            removeBtn.VerticalAlignment(VerticalAlignment::Center);
                            removeBtn.Margin(Windows::UI::Xaml::Thickness{ 8, 0, 0, 0 });
                            const auto reqId = item.requestId;
                            const auto itemKind = item.kind;
                            const auto itemScheduleId = item.scheduleId;
                            const auto itemStatus = item.status;
                            removeBtn.Click([weak, queueDir, reqId, itemKind, itemScheduleId, itemStatus, weakRefreshQueue](auto&&, auto&&) {
                                if (agent_dock::DeleteReviewQueueItem(queueDir, reqId))
                                {
                                    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-review", "queue-item-deleted",
                                        L"request_id=" + agent_dock::review_detail::Utf8ToWide(reqId));
                                    if (itemKind == "scheduled_task" && !itemScheduleId.empty() && (itemStatus == "dispatched" || itemStatus == "pending"))
                                    {
                                        std::thread([itemScheduleId, reqId]() {
                                            Json::Value recParams(Json::objectValue);
                                            recParams["schedule_id"] = itemScheduleId;
                                            recParams["request_id"] = reqId;
                                            recParams["verdict"] = "failed";
                                            recParams["summary"] = "用户手动强制取消在途任务";
                                            recParams["completed_at_ms"] = Json::UInt64(agent_dock::review_detail::NowMs());
                                            CallDockScheduleRpc("schedule.record_result", recParams);
                                        }).detach();
                                    }
                                    if (const auto self = weak.get())
                                    {
                                        self->_dockReviewWakePendingId.clear();
                                        self->_dockAutomationWakePendingId.clear();
                                        self->_dockLastReviewDeferKey.clear();
                                        self->_dockLastAutomationDeferKey.clear();
                                    }
                                    if (auto fn = weakRefreshQueue.lock()) (*fn)();
                                }
                            });
                            Grid::SetColumn(removeBtn, 1);
                            row.Children().Append(removeBtn);

                            card.Child(row);
                            queueList.Items().Append(card);
                        }
                    });
                }).detach();
            };

            schedTabBtn.Click([switchTab, weakRefreshSched](auto&&, auto&&) {
                switchTab(false);
                if (auto fn = weakRefreshSched.lock()) (*fn)();
            });
            queueTabBtn.Click([switchTab, weakRefreshQueue](auto&&, auto&&) {
                switchTab(true);
                if (auto fn = weakRefreshQueue.lock()) (*fn)();
            });
            newTaskBtn.Click([openForm](auto&&, auto&&) { openForm(nullptr); });
            refreshSchedBtn.Click([weakRefreshSched](auto&&, auto&&) { if (auto fn = weakRefreshSched.lock()) (*fn)(); });
            refreshQueueBtn.Click([weakRefreshQueue](auto&&, auto&&) { if (auto fn = weakRefreshQueue.lock()) (*fn)(); });
            cancelTaskBtn.Click([state, formCard](auto&&, auto&&) {
                state->editing = false;
                formCard.Visibility(Visibility::Collapsed);
            });
            saveTaskBtn.Click([state, formCard, titleBox, modeCombo, exprBox, graceBox, enabledBox, promptBox, formError, dispatcher, weakRefreshSched](auto&&, auto&&) {
                const auto promptText = agent_dock::review_detail::WideToUtf8(std::wstring{ promptBox.Text() });
                const auto exprText = agent_dock::review_detail::WideToUtf8(std::wstring{ exprBox.Text() });
                const auto titleText = agent_dock::review_detail::WideToUtf8(std::wstring{ titleBox.Text() });
                const int modeIdx = modeCombo.SelectedIndex();
                uint64_t graceVal = 30;
                try { graceVal = std::stoull(std::wstring{ graceBox.Text() }); } catch (...) { graceVal = 30; }
                const bool isEnabled = enabledBox.IsChecked() ? enabledBox.IsChecked().GetBoolean() : true;

                Json::Value params(Json::objectValue);
                const bool isEdit = !state->editingTaskId.empty();
                if (isEdit) params["task_id"] = state->editingTaskId;
                if (!titleText.empty()) params["title"] = titleText;
                params["prompt"] = promptText;
                params["missed_run_grace_minutes"] = Json::UInt64(graceVal);
                params["enabled"] = isEnabled;
                if (modeIdx == 0) { params["schedule_type"] = "cron"; params["preset"] = "daily"; params["time"] = exprText; }
                else if (modeIdx == 1) { params["schedule_type"] = "cron"; params["preset"] = "weekdays"; params["time"] = exprText; }
                else if (modeIdx == 2) { params["schedule_type"] = "cron"; params["preset"] = "hourly"; params["time"] = exprText; }
                else if (modeIdx == 3) { params["schedule_type"] = "cron"; params["preset"] = "weekly"; params["weekday"] = 1; params["time"] = exprText; }
                else if (modeIdx == 4) { params["schedule_type"] = "cron"; params["cron_expr"] = exprText; }
                else { params["schedule_type"] = "once"; params["run_at"] = exprText; }

                formError.Visibility(Visibility::Collapsed);
                std::thread([state, isEdit, params, dispatcher, formCard, formError, weakRefreshSched]() {
                    const auto res = CallDockScheduleRpc(isEdit ? "schedule.update" : "schedule.create", params);
                    const bool ok = res.ok() && res.response.isMember("result") && !res.response.isMember("error");
                    dispatcher.TryEnqueue([state, ok, formCard, formError, weakRefreshSched]() {
                        if (state->closed.load()) return;
                        if (ok)
                        {
                            state->editing = false;
                            formCard.Visibility(Visibility::Collapsed);
                            if (auto fn = weakRefreshSched.lock()) (*fn)();
                        }
                        else
                        {
                            formError.Text(L"保存失败：请检查指令非空、时间/Cron 表达式合法且一次性时间晚于当前时间。");
                            formError.Visibility(Visibility::Visible);
                        }
                    });
                }).detach();
            });

            clearDoneBtn.Click([queueDir, weakRefreshQueue](auto&&, auto&&) {
                const auto removed = agent_dock::ClearCompletedReviewQueue(queueDir);
                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-review", "queue-completed-cleared",
                    L"removed=" + std::to_wstring(removed));
                if (auto fn = weakRefreshQueue.lock()) (*fn)();
            });

            forceClearBtn.Click([weak = get_weak(), state, queueDir, weakRefreshQueue](auto&&, auto&&) {
                // 仅按当前快照 ID 删除，不误删确认期间新入队的任务。
                std::vector<std::string> snapshotIds;
                snapshotIds.reserve(state->queueItems.size());
                for (const auto& item : state->queueItems) snapshotIds.push_back(item.requestId);
                if (snapshotIds.empty()) return;
                const auto removed = agent_dock::DeleteReviewQueueItemsByIds(queueDir, snapshotIds);
                agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-review", "queue-force-cleared",
                    L"removed=" + std::to_wstring(removed));
                if (const auto self = weak.get())
                {
                    self->_dockReviewWakePendingId.clear();
                    self->_dockLastReviewDeferKey.clear();
                    self->_dockLastReviewDeliverDeferKey.clear();
                }
                if (auto fn = weakRefreshQueue.lock()) (*fn)();
            });

            (*refreshSchedules)();
            (*refreshQueue)();

            dialog.Content(root);
            co_await presenter.ShowDialog(dialog);

            // 弹窗关闭后立即断环与取消在途刷新，防止内存泄漏。
            state->closed.store(true, std::memory_order_release);
            *refreshSchedules = nullptr;
            *refreshQueue = nullptr;
            _DockPollReviewQueue(true);
        }
        catch (...)
        {
            sidebar->StatusText().Text(L"无法打开自动化管理窗口");
        }
    }

    safe_void_coroutine TerminalPage::_DockShowBotQueueDialog()
    {
        _DockShowAutomationDialog(true);
        co_return;
    }

    // 清理「我的助手」已完成/失败的历史队列任务单（保护 pending / dispatched / reviewed 在途项）。
    // Args: 无。
    // Returns: 异步协程。
    // Raises: 无；异常记录至侧栏状态。
    safe_void_coroutine TerminalPage::_DockClearBotQueueDialog()
    {
        const auto lifetime = get_strong();
        using namespace Windows::UI::Xaml::Controls;
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        try
        {
            const auto presenter = _dialogPresenter.get();
            if (!presenter) co_return;
            const auto queueDir = agent_dock::DockServiceHosts::Shared().InstructionsPath().parent_path() / L"review-queue";
            const auto items = agent_dock::LoadReviewQueue(queueDir);
            std::vector<std::string> doneIds;
            for (const auto& item : items)
            {
                if (item.status == "delivered" || item.status == "failed" || item.status == "deliver_failed")
                {
                    doneIds.push_back(item.requestId);
                }
            }
            if (doneIds.empty())
            {
                sidebar->StatusText().Text(L"没有可清理的已完成队列记录（在途任务请在「自动化」弹窗处理）");
                co_return;
            }
            ContentDialog confirm;
            confirm.Title(box_value(L"确认清理已完成队列"));
            confirm.Content(box_value(hstring{ L"将清理 " + std::to_wstring(doneIds.size()) + L" 条已完成/失败记录（不会影响待投递或处理中的在途任务）。是否继续？" }));
            confirm.PrimaryButtonText(L"确认清理");
            confirm.CloseButtonText(L"取消");
            confirm.DefaultButton(ContentDialogButton::Close);
            if (co_await presenter.ShowDialog(confirm) != ContentDialogResult::Primary)
            {
                co_return;
            }
            const auto removed = agent_dock::DeleteReviewQueueItemsByIds(queueDir, doneIds);
            agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Info, "bot-review", "queue-completed-cleared",
                L"removed=" + std::to_wstring(removed));
            sidebar->StatusText().Text(hstring{ L"已清理已完成队列记录（移除 " + std::to_wstring(removed) + L" 条）" });
            _DockPollReviewQueue();
        }
        catch (...)
        {
            sidebar->StatusText().Text(L"清理助手消息队列失败");
        }
    }
    // 将设置表单与保存的连接绑定，并在菜单展开时读取最新配置。
    // Raises: XAML 事件注册失败。
    void TerminalPage::_DockInitializeSsh()
    {
        using namespace Windows::UI::Xaml;
        using namespace Windows::UI::Xaml::Controls;
        using agent_dock::ssh::Connection;
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        const auto weak = get_weak();
        const auto loadMergedSsh = [](implementation::DockSidebar* nav) {
            const auto& sshSettings = nav->Settings().ssh;
            std::vector<Connection> systemProfiles;
            if (sshSettings.syncSystemConfig)
            {
                try
                {
                    const auto cfg = agent_dock::ssh::SystemConfigPath();
                    systemProfiles = agent_dock::ssh::LoadSystemConfig(cfg, cfg.parent_path().parent_path());
                }
                catch (...) { LogSshFailure("system-config-load-failed"); }
            }
            return agent_dock::ssh::MergeProfiles(sshSettings.profiles, systemProfiles, sshSettings.syncSystemConfig);
        };
        const auto selectedProfileName = [](const Windows::Foundation::IInspectable& selected) -> std::wstring {
            if (!selected) return {};
            if (const auto item = selected.try_as<ComboBoxItem>(); item && item.Tag())
                return std::wstring{ unbox_value<hstring>(item.Tag()) };
            if (const auto text = selected.try_as<hstring>()) return std::wstring{ *text };
            return {};
        };
        const auto showFields = [weak](const Connection& profile) {
            if (const auto page = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
                nav->SshName().Text(hstring{ profile.name });
                nav->SshHost().Text(hstring{ profile.host });
                nav->SshUser().Text(hstring{ profile.user });
                nav->SshPort().Text(hstring{ profile.port });
                nav->SshKey().Text(hstring{ profile.key });
                nav->SshAuth().SelectedIndex(profile.useKey ? 1 : 0);
                nav->SshPassword().Password(L"");
                const bool stored = !profile.fromSystemConfig && !profile.useKey && !profile.name.empty() &&
                                    agent_dock::ssh::HasPassword(agent_dock::ssh::PasswordTarget(profile));
                nav->SshPassword().PlaceholderText(stored ? L"已保存，留空保留" : L"留空可在连接时输入");
                nav->SshClearPassword().IsEnabled(stored);
                nav->SshDeleteButton().IsEnabled(!profile.name.empty() && !profile.fromSystemConfig);
            }
        };
        const auto refresh = [weak, showFields, loadMergedSsh](const std::wstring& selected) {
            if (const auto page = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
                const auto profiles = nav->SshProfiles();
                const auto saved = loadMergedSsh(nav);
                profiles.Items().Clear();
                showFields({ {}, {}, {}, L"22" });
                for (const auto& entry : saved)
                {
                    ComboBoxItem item;
                    item.Content(box_value(hstring{ entry.fromSystemConfig ? (entry.name + L"（系统 .ssh/config）") : entry.name }));
                    item.Tag(box_value(hstring{ entry.name }));
                    profiles.Items().Append(item);
                    if (entry.name == selected) profiles.SelectedItem(item);
                }
            }
        };
        const auto showSshSettings = [weak, refresh] {
            if (const auto page = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
                nav->SettingsContent().Visibility(Visibility::Collapsed);
                nav->TerminalToolsPanel().Visibility(Visibility::Collapsed);
                nav->RemoteSyncPanel().Visibility(Visibility::Collapsed);
                nav->SshSettingsPanel().Visibility(Visibility::Visible);
                nav->SelectSettingsNav(nav->SshSettingsButton());
                nav->SshStatus().Text(L"");
                try { refresh({}); }
                catch (...) { LogSshFailure("profile-load-failed"); nav->SshStatus().Text(L"无法读取 SSH 连接配置"); }
                const auto name = nav->SshName();
                name.UpdateLayout();
                name.Focus(FocusState::Programmatic);
            }
        };
        sidebar->SshSettingsButton().Click([showSshSettings](auto&&, auto&&) { showSshSettings(); });
        sidebar->SshProfiles().SelectionChanged([weak, showFields, loadMergedSsh, selectedProfileName](auto&&, auto&&) {
            if (const auto page = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
                const auto name = selectedProfileName(nav->SshProfiles().SelectedItem());
                if (name.empty()) return;
                try
                {
                    const auto saved = loadMergedSsh(nav);
                    const auto entry = std::ranges::find(saved, name, &Connection::name);
                    if (entry == saved.end()) throw std::invalid_argument("SSH profile missing");
                    showFields(*entry);
                    nav->SshStatus().Text(entry->fromSystemConfig ? L"来自系统 ~/.ssh/config（只读）；保存将写入本地覆盖配置" : L"");
                }
                catch (...) { LogSshFailure("profile-load-failed"); nav->SshStatus().Text(L"无法读取所选 SSH 连接"); }
            }
        });
        sidebar->SshNewButton().Click([weak, showFields](auto&&, auto&&) {
            if (const auto page = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
                nav->SshProfiles().SelectedIndex(-1);
                showFields({ {}, {}, {}, L"22" });
                nav->SshStatus().Text(L"");
                nav->SshName().Focus(FocusState::Programmatic);
            }
        });
        sidebar->SshAuth().SelectionChanged([weak](auto&&, auto&&) {
            if (const auto page = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
                const bool key = nav->SshAuth().SelectedIndex() == 1;
                nav->SshKey().Visibility(key ? Visibility::Visible : Visibility::Collapsed);
                nav->SshPassword().Visibility(key ? Visibility::Collapsed : Visibility::Visible);
                if (key) nav->SshPassword().Password(L"");
            }
        });
        sidebar->SshClearPassword().Click([weak, refresh, selectedProfileName](auto&&, auto&&) {
            if (const auto page = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
                const auto name = selectedProfileName(nav->SshProfiles().SelectedItem());
                if (name.empty()) return;
                try
                {
                    const auto& saved = nav->Settings().ssh.profiles;
                    const auto entry = std::ranges::find(saved, name, &Connection::name);
                    if (entry == saved.end()) return;
                    agent_dock::ssh::RemovePassword(agent_dock::ssh::PasswordTarget(*entry));
                    agent_dock::diagnostics::Log(Level::Info, "ssh", "password-cleared");
                    refresh(name);
                    nav->SshStatus().Text(L"已清除保存的密码");
                }
                catch (...) { LogSshFailure("password-clear-failed"); nav->SshStatus().Text(L"无法清除保存的密码"); }
            }
        });
        const auto update = [weak, refresh, selectedProfileName](bool remove) {
            const auto page = weak.get();
            if (!page) return;
            const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
            try
            {
                auto saved = nav->Settings().ssh.profiles;
                const auto previous = selectedProfileName(nav->SshProfiles().SelectedItem());
                const auto existing = std::ranges::find(saved, previous, &Connection::name);
                if (remove && existing == saved.end())
                {
                    agent_dock::diagnostics::Log(Level::Warn, "ssh", "profile-delete-failed", L"reason=readonly");
                    nav->SshStatus().Text(L"系统 ~/.ssh/config 条目为只读，无法在此删除");
                    return;
                }
                std::wstring previousPasswordTarget;
                if (existing != saved.end())
                {
                    previousPasswordTarget = agent_dock::ssh::PasswordTarget(*existing);
                    saved.erase(existing);
                }
                std::wstring name;
                std::wstring passwordTarget;
                if (!remove)
                {
                    const bool useKey = nav->SshAuth().SelectedIndex() == 1;
                    Connection profile{ std::wstring{ nav->SshName().Text() }, std::wstring{ nav->SshHost().Text() },
                                        std::wstring{ nav->SshUser().Text() }, std::wstring{ nav->SshPort().Text() },
                                        useKey ? std::wstring{ nav->SshKey().Text() } : std::wstring{}, useKey, false };
                    try { agent_dock::ssh::Validate(profile); }
                    catch (const std::invalid_argument& error)
                    {
                        agent_dock::diagnostics::Log(Level::Warn, "ssh", "profile-save-rejected", std::format(L"detail={}", to_hstring(error.what()).c_str()));
                        throw;
                    }
                    if (std::ranges::find(saved, profile.name, &Connection::name) != saved.end())
                    {
                        agent_dock::diagnostics::Log(Level::Warn, "ssh", "profile-save-rejected", L"reason=duplicate_name");
                        nav->SshStatus().Text(L"连接名称已存在");
                        return;
                    }
                    name = profile.name;
                    if (!useKey)
                    {
                        passwordTarget = agent_dock::ssh::PasswordTarget(profile);
                        const auto password = nav->SshPassword().Password();
                        if (!password.empty()) agent_dock::ssh::SavePassword(passwordTarget, password);
                    }
                    saved.push_back(std::move(profile));
                }
                nav->UpdateSettings([&](agent_dock::DockSettings& s) { s.ssh.profiles = saved; });
                if (!previousPasswordTarget.empty() && previousPasswordTarget != passwordTarget)
                    agent_dock::ssh::RemovePassword(previousPasswordTarget);
                agent_dock::diagnostics::Log(Level::Info, "ssh", remove ? "profile-deleted" : "profile-saved");
                refresh(name);
                nav->SshStatus().Text(remove ? L"连接已删除" : L"连接已保存");
            }
            catch (const std::invalid_argument&) { nav->SshStatus().Text(L"请检查名称、主机、账号、端口和私钥绝对路径"); }
            catch (...) { LogSshFailure(remove ? "profile-delete-failed" : "profile-save-failed"); nav->SshStatus().Text(L"无法保存 SSH 连接配置"); }
        };
        sidebar->SshSaveButton().Click([update](auto&&, auto&&) { update(false); });
        sidebar->SshDeleteButton().Click([update](auto&&, auto&&) { update(true); });

        sidebar->AddSshMenuItem().Click([weak](auto&&, auto&&) {
            if (const auto page = weak.get()) page->_DockChooseSsh();
        });
    }

    void TerminalPage::_DockEnsureRemoteSyncRegistered()
    {
        if (!_dockRemoteSync)
        {
            _dockRemoteSync = (_dockWorkbench ? _dockWorkbench : agent_dock::DockWorkbenchServices::Shared())->RemoteSync();
        }
        const auto windowId = WindowProperties().WindowId();
        if (!_dockRemoteSync || windowId == 0 || (_dockRemoteSyncRegistration && _dockRemoteSyncRegisteredWindow == windowId))
        {
            return;
        }
        _dockRemoteSyncRegistration.reset();
        _dockRemoteSyncRegisteredWindow = windowId;
        const auto dispatcher = Dispatcher();
        const auto weak = get_weak();
        _dockRemoteSync->RegisterWindow(windowId, [weak, dispatcher](std::wstring sessionId, std::string utf8Input, std::wstring runId, uint64_t epoch) {
            if (!dispatcher || utf8Input.empty())
            {
                return;
            }
            dispatcher.RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
                                [weak, sessionId = std::move(sessionId), utf8Input = std::move(utf8Input), runId = std::move(runId), epoch]() {
                                    if (const auto self = weak.get())
                                    {
                                        if (const auto control = self->_DockFindRunningControl(sessionId))
                                        {
                                            const auto it = self->_dockRemoteOutputRevokers.find(sessionId);
                                            if (it != self->_dockRemoteOutputRevokers.end() &&
                                                it->second.contentId == control.ContentId() &&
                                                agent_dock::remote_sync::AcceptRun(runId, it->second.runId) &&
                                                control.Connection() && runId == agent_dock::remote_sync::TerminalRunId(
                                                    control.ContentId(), winrt::to_hstring(control.Connection().SessionId())) &&
                                                (!epoch || self->_dockRemoteSync->AllowsDesktopInput(epoch)))
                                                control.SendInput(winrt::to_hstring(utf8Input));
                                        }
                                    }
                                });
        });
        auto nav = get_self<implementation::DockSidebar>(DockNavigation());
        nav->RemoteService = _dockRemoteSync;
        const auto profile = _settings.FindProfile(_currentWindowSettings().DefaultProfile());
        const auto config = Microsoft::Terminal::Settings::TerminalSettings::CreateWithProfile(_settings, _currentWindowSettings(), profile);
        auto views = agent_dock::remote_projects::CreateViews(Root(), *config.DefaultSettings(), _dockRemoteSync);
        nav->OpenRemoteSession = [weak, views](const auto& session, const auto& title) {
            if (auto page = weak.get()) page->_HideDockHome(false);
            OpenView(*views, session, title);
        };
        nav->RemoveRemoteViews = [weak](const auto& key) {
            agent_dock::remote_projects::RemoveViews(key);
            if (auto page = weak.get())
                get_self<implementation::DockSidebar>(page->DockNavigation())->ClearActiveRemoteSession();
        };
        _dockHideRemote = [weak, views] {
            HideViews(*views);
            if (auto page = weak.get())
                get_self<implementation::DockSidebar>(page->DockNavigation())->ClearActiveRemoteSession();
        };
        _tabView.SelectionChanged([weak](auto&&, auto&&) {
            if (auto page = weak.get())
            {
                if (page->_dockHideRemote) page->_dockHideRemote();
                page->_DockSyncTopNavSelection();
            }
        });
        _tabView.Tapped([weak](auto&&, auto&&) {
            if (auto page = weak.get())
            {
                if (page->_dockHideRemote) page->_dockHideRemote();
                page->_DockSyncTopNavSelection();
            }
        });
        nav->RemoteFrame = [views](uint64_t epoch, const auto& frame) { Receive(*views, epoch, frame); };
        auto mailbox = std::make_shared<agent_dock::remote_sync::DesktopMailbox>();
        _dockRemoteSync->ListenDesktop(windowId, [weak, dispatcher, mailbox, views](uint64_t epoch, std::string_view type, const std::string& frame) {
            if (!mailbox->Push(epoch, type, frame)) return;
            dispatcher.RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal, [weak, mailbox, views] {
                const auto batch = mailbox->Take();
                const auto page = weak.get();
                if (!page || !page->_dockRemoteSync || page->_dockRemoteSync->Desktop().epoch != batch.epoch) return;
                const auto sidebar = get_self<implementation::DockSidebar>(page->DockNavigation());
                if (batch.refresh)
                {
                    sidebar->RefreshRemoteProjects();
                    Receive(*views, batch.epoch, {});
                }
                for (const auto& message : batch.frames) Receive(*views, batch.epoch, message);
                if (batch.recover) RecoverViews(*views, batch.close);
            });
        });
        nav->RefreshRemoteProjects();
        _dockRemoteSyncRegistration = std::shared_ptr<uint64_t>(
            new uint64_t{ windowId },
            [weakSync = std::weak_ptr<agent_dock::remote_sync::DockRemoteSync>{ _dockRemoteSync }](uint64_t* id) {
                if (const auto sync = weakSync.lock())
                {
                    sync->UnregisterWindow(*id);
                }
                delete id;
            });
    }

    void TerminalPage::_DockBindRemoteSyncStatusCallback()
    {
        if (!_dockRemoteSync)
        {
            return;
        }
        const auto dispatcher = Dispatcher();
        const auto weak = get_weak();
        _dockRemoteSync->SetStatusCallback(
            [weak, dispatcher](agent_dock::remote_sync::RemoteSyncState state, size_t syncedSessions, std::wstring detail) {
                if (!dispatcher)
                {
                    return;
                }
                dispatcher.RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
                                    [weak, state, syncedSessions, detail = std::move(detail)]() {
                                        if (const auto self = weak.get())
                                        {
                                            const auto nav = get_self<implementation::DockSidebar>(self->DockNavigation());
                                            nav->UpdateRemoteSyncStatus(state, syncedSessions, detail);
                                            self->_DockSyncAutoLogUploadTimer();
                                        }
                                    });
            });
    }

    void TerminalPage::_DockTeardownRemoteSync() noexcept
    {
        try
        {
            if (_dockAutoLogUploadTimer)
            {
                _dockAutoLogUploadTimer.Stop();
                _dockAutoLogUploadTimer = nullptr;
            }
            _dockRemoteOutputRevokers.clear();
            _dockRemoteSyncRegistration.reset();
            _dockRemoteSyncRegisteredWindow = 0;
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
        }
    }

    void TerminalPage::_DockApplyRemoteSyncSettings(const agent_dock::DockSettings& settings)
    {
        try
        {
            if (!_dockRemoteSync)
            {
                _dockRemoteSync = (_dockWorkbench ? _dockWorkbench : agent_dock::DockWorkbenchServices::Shared())->RemoteSync();
            }
            if (!_dockRemoteSync)
            {
                return;
            }
            _DockEnsureRemoteSyncRegistered();

            auto effective = settings.remoteSync;
            const auto ensuredDeviceId = agent_dock::remote_sync::EnsureDeviceId(effective.deviceId);
            if (ensuredDeviceId != effective.deviceId)
            {
                effective.deviceId = ensuredDeviceId;
                try
                {
                    const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
                    sidebar->UpdateSettings([&](agent_dock::DockSettings& s) {
                        s.remoteSync.deviceId = ensuredDeviceId;
                    });
                    return;
                }
                catch (...)
                {
                    LOG_CAUGHT_EXCEPTION();
                }
            }

            _dockRemoteSync->Configure(effective);
            _DockSyncRemoteSessions();
        _DockSyncSessionActivity();
            const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
            const auto syncStatus = _dockRemoteSync->CurrentStatus();
            sidebar->UpdateRemoteSyncStatus(syncStatus.state, syncStatus.syncedSessions, syncStatus.detail);
            _DockSyncAutoLogUploadTimer();
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
        }
    }

    bool TerminalPage::_DockIsSessionBusy(const agent_dock::SessionView& session) const noexcept
    {
        if (session.status.phase == agent_dock::InstancePhase::Opening) return true;
        if (session.status.phase != agent_dock::InstancePhase::Running) return false;
        if (session.status.work == agent_dock::WorkPhase::Busy) return true;
        if (session.status.work == agent_dock::WorkPhase::Idle) return false;
        if (const auto it = _dockActivitySubscriptions.find(session.key.appSessionId); it != _dockActivitySubscriptions.end() && it->second)
        {
            return it->second->lastBusy.load(std::memory_order_relaxed);
        }
        return false;
    }

    void TerminalPage::_DockApplySessionBusyBadge(const std::wstring& sessionId, bool busy)
    {
        if (const auto it = _dockSessionLoadingBadges.find(sessionId); it != _dockSessionLoadingBadges.end())
        {
            if (const auto badge = it->second.get())
            {
                const auto next = busy ? Windows::UI::Xaml::Visibility::Visible : Windows::UI::Xaml::Visibility::Collapsed;
                if (badge.Visibility() != next) badge.Visibility(next);
            }
        }
    }

    void TerminalPage::_DockEnsureActivityTimer()
    {
        bool anyNeedsTimer{};
        for (const auto& [id, sub] : _dockActivitySubscriptions)
        {
            if (sub && sub->tracker && sub->tracker->NeedsIdleTimer())
            {
                anyNeedsTimer = true;
                break;
            }
        }
        if (!anyNeedsTimer)
        {
            if (_dockActivityTimer && _dockActivityTimer.IsEnabled()) _dockActivityTimer.Stop();
            return;
        }
        if (!_dockActivityTimer)
        {
            _dockActivityTimer = Windows::UI::Xaml::DispatcherTimer{};
            _dockActivityTimer.Interval(std::chrono::milliseconds{ 500 });
            _dockActivityTimer.Tick([weak = get_weak()](auto&&, auto&&) {
                const auto self = weak.get();
                if (!self) return;
                const uint64_t nowMs = GetTickCount64();
                bool anyStillNeeds{};
                for (const auto& [id, sub] : self->_dockActivitySubscriptions)
                {
                    if (!sub || !sub->tracker) continue;
                    const bool nextBusy = sub->tracker->OnTick(nowMs);
                    if (sub->lastBusy.exchange(nextBusy, std::memory_order_relaxed) != nextBusy)
                    {
                        self->_DockApplySessionBusyBadge(id, nextBusy);
                    }
                    anyStillNeeds = anyStillNeeds || sub->tracker->NeedsIdleTimer();
                }
                if (!anyStillNeeds && self->_dockActivityTimer && self->_dockActivityTimer.IsEnabled())
                {
                    self->_dockActivityTimer.Stop();
                }
            });
        }
        if (!_dockActivityTimer.IsEnabled()) _dockActivityTimer.Start();
    }

    void TerminalPage::_DockSyncSessionActivity() noexcept
    {
        try
        {
            std::set<std::wstring> activeIds;
            const auto queue = make_weak(Windows::System::DispatcherQueue::GetForCurrentThread());
            for (const auto& workspace : _dockWorkbenchSnapshot.workspaces)
                for (const auto& agent : workspace.agents)
                    for (const auto& session : agent.sessions)
                    {
                        if (session.status.phase != agent_dock::InstancePhase::Running || agent_dock::BotOwns(session.owner)) continue;
                        const auto& sessionId = session.key.appSessionId;
                        const auto control = _DockFindRunningControl(sessionId);
                        if (!control) continue;
                        const uint64_t contentId = control.ContentId();
                        activeIds.insert(sessionId);

                        std::optional<bool> structured;
                        if (session.status.work == agent_dock::WorkPhase::Busy) structured = true;
                        else if (session.status.work == agent_dock::WorkPhase::Idle) structured = false;

                        auto it = _dockActivitySubscriptions.find(sessionId);
                        if (it != _dockActivitySubscriptions.end() && it->second && it->second->contentId == contentId)
                        {
                            const bool nextBusy = it->second->tracker->SetStructuredBusy(structured);
                            if (it->second->lastBusy.exchange(nextBusy, std::memory_order_relaxed) != nextBusy)
                            {
                                _DockApplySessionBusyBadge(sessionId, nextBusy);
                            }
                            continue;
                        }
                        if (it != _dockActivitySubscriptions.end() && it->second)
                        {
                            it->second->outputRevoker.revoke();
                            it->second->progressRevoker.revoke();
                        }

                        auto sub = std::make_shared<DockSessionActivitySubscription>();
                        sub->contentId = contentId;
                        sub->tracker = std::make_shared<agent_dock::SessionActivityTracker>();
                        sub->tracker->SetStructuredBusy(structured);
                        const auto initialState = control.TaskbarState();
                        sub->tracker->SetProgressBusy(initialState == 1 || initialState == 3);
                        sub->lastBusy.store(sub->tracker->IsBusy(), std::memory_order_relaxed);

                        const auto notify = [weak = get_weak(), queue, sessionId, sub](bool nextBusy) {
                            const bool changed = sub->lastBusy.exchange(nextBusy, std::memory_order_relaxed) != nextBusy;
                            if (!changed && !sub->tracker->NeedsIdleTimer()) return;
                            if (const auto dispatcher = queue.get())
                            {
                                dispatcher.TryEnqueue([weak, sessionId, nextBusy, changed] {
                                    if (const auto self = weak.get())
                                    {
                                        if (changed) self->_DockApplySessionBusyBadge(sessionId, nextBusy);
                                        self->_DockEnsureActivityTimer();
                                    }
                                });
                            }
                        };

                        sub->outputRevoker = control.TerminalOutput(
                            winrt::auto_revoke,
                            [sub, notify](auto&&, winrt::hstring const& chunk) {
                                if (chunk.empty()) return;
                                const bool nextBusy = sub->tracker->OnOutput(chunk, GetTickCount64());
                                notify(nextBusy);
                            });

                        sub->progressRevoker = control.SetTaskbarProgress(
                            winrt::auto_revoke,
                            [sub, notify, weakControl = make_weak(control)](auto&&, auto&&) {
                                if (const auto live = weakControl.get())
                                {
                                    const auto state = live.TaskbarState();
                                    const bool nextBusy = sub->tracker->SetProgressBusy(state == 1 || state == 3);
                                    notify(nextBusy);
                                }
                            });

                        _dockActivitySubscriptions[sessionId] = sub;
                        _DockApplySessionBusyBadge(sessionId, sub->lastBusy.load(std::memory_order_relaxed));
                    }

            for (auto it = _dockActivitySubscriptions.begin(); it != _dockActivitySubscriptions.end();)
            {
                if (!activeIds.contains(it->first))
                {
                    if (it->second)
                    {
                        it->second->outputRevoker.revoke();
                        it->second->progressRevoker.revoke();
                    }
                    it = _dockActivitySubscriptions.erase(it);
                }
                else
                {
                    ++it;
                }
            }
            _DockEnsureActivityTimer();
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
        }
    }

    void TerminalPage::_DockSyncRemoteSessions() noexcept
    {
        try
        {
            if (!_dockRemoteSync)
            {
                return;
            }
            const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
            const bool enabled = sidebar->Settings().remoteSync.enabled;
            if (!enabled)
            {
                for (auto& entry : _dockRemoteOutputRevokers)
                    entry.second.revoker.revoke();
                if (_dockRemoteSyncRegisteredWindow != 0)
                {
                    _dockRemoteSync->UpdateWindowSessions(_dockRemoteSyncRegisteredWindow, {});
                }
                return;
            }

            _DockEnsureRemoteSyncRegistered();
            const auto windowId = _dockRemoteSyncRegisteredWindow;
            if (windowId == 0)
            {
                return;
            }

            struct OwnedSession
            {
                std::wstring runId;
                std::wstring sessionId;
                winrt::Microsoft::Terminal::Control::TermControl control{ nullptr };
                int32_t cols{ 120 };
                int32_t rows{ 36 };
            };

            std::vector<agent_dock::remote_sync::RemoteSessionDescriptor> descriptors;
            std::vector<OwnedSession> ownedSessions;
            std::set<std::wstring> activeSessionIds;

            const auto running = agent_dock::CollectRunningSessions(_dockWorkbenchSnapshot);
            descriptors.reserve(running.size());
            ownedSessions.reserve(running.size());

            for (const auto& session : running)
            {
                const auto control = _DockFindRunningControl(session.appSessionId);
                if (!control)
                {
                    continue;
                }

                int32_t cols = 120;
                int32_t rows = 36;
                try
                {
                    const auto charDims = control.CharacterDimensions();
                    const auto actualW = control.ActualWidth();
                    const auto actualH = control.ActualHeight();
                    if (std::isfinite(charDims.Width) && charDims.Width > 0.5 &&
                        std::isfinite(actualW) && actualW > 0.0)
                    {
                        cols = std::clamp(static_cast<int32_t>(std::floor(actualW / charDims.Width)), 20, 400);
                    }
                    if (std::isfinite(charDims.Height) && charDims.Height > 0.5 &&
                        std::isfinite(actualH) && actualH > 0.0)
                    {
                        rows = std::clamp(static_cast<int32_t>(std::floor(actualH / charDims.Height)), 10, 120);
                    }
                }
                catch (...)
                {
                }

                const auto connection = control.Connection();
                if (!connection) continue;
                const auto runId = agent_dock::remote_sync::TerminalRunId(control.ContentId(), winrt::to_hstring(connection.SessionId()));
                descriptors.push_back({
                    session.appSessionId,
                    session.workspaceId,
                    session.workspaceName,
                    session.agentId,
                    session.agentName,
                    session.name,
                    cols,
                    rows,
                    runId
                });
                activeSessionIds.insert(session.appSessionId);
                ownedSessions.push_back({ runId, session.appSessionId, control, cols, rows });
            }

            _dockRemoteSync->UpdateWindowSessions(windowId, std::move(descriptors));

            for (auto it = _dockRemoteOutputRevokers.begin(); it != _dockRemoteOutputRevokers.end();)
            {
                if (!activeSessionIds.contains(it->first))
                {
                    it = _dockRemoteOutputRevokers.erase(it);
                }
                else
                {
                    ++it;
                }
            }

            for (const auto& owned : ownedSessions)
            {
                const auto contentId = owned.control.ContentId();
                const auto existing = _dockRemoteOutputRevokers.find(owned.sessionId);
                if (existing != _dockRemoteOutputRevokers.end() && existing->second.runId == owned.runId && existing->second.revoker)
                {
                    continue;
                }

                std::string utf8Snapshot;
                try
                {
                    const auto rawBuffer = owned.control.ReadEntireBuffer();
                    if (!rawBuffer.empty())
                    {
                        const auto fullUtf8 = winrt::to_string(rawBuffer);
                        agent_dock::remote_sync::AppendUtf8RingBuffer(
                            utf8Snapshot,
                            fullUtf8,
                            agent_dock::remote_sync::DefaultSessionBufferBytes);
                    }
                }
                catch (...)
                {
                    LOG_CAUGHT_EXCEPTION();
                }

                _dockRemoteSync->SeedSessionSnapshot(owned.sessionId, owned.cols, owned.rows, utf8Snapshot, owned.runId);
                auto revoker = owned.control.TerminalOutput(
                    winrt::auto_revoke,
                    [remoteSync = _dockRemoteSync, sessionId = owned.sessionId, runId = owned.runId](auto&&, winrt::hstring const& chunk) {
                        if (!chunk.empty())
                        {
                            remoteSync->PushSessionOutput(sessionId, winrt::to_string(chunk), runId);
                        }
                    });
                _dockRemoteOutputRevokers[owned.sessionId] = { contentId, std::move(revoker), owned.runId };
            }
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
        }
    }

    void TerminalPage::_DockInitializeRemoteSync()
    {
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        const auto weak = get_weak();

        _dockRemoteSync = (_dockWorkbench ? _dockWorkbench : agent_dock::DockWorkbenchServices::Shared())->RemoteSync();
        _DockEnsureRemoteSyncRegistered();
        _DockBindRemoteSyncStatusCallback();

        Unloaded([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->_DockTeardownRemoteSync();
            }
        });

        sidebar->RemoteSyncButton().Click([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(self->DockNavigation());
                bool hasToken = false;
                try { hasToken = agent_dock::remote_sync::HasToken(); } catch (...) { }
                nav->SyncRemoteSyncFields(nav->Settings().remoteSync, hasToken);
                self->_DockBindRemoteSyncStatusCallback();
                if (self->_dockRemoteSync)
                {
                    const auto syncStatus = self->_dockRemoteSync->CurrentStatus();
                    nav->UpdateRemoteSyncStatus(syncStatus.state, syncStatus.syncedSessions, syncStatus.detail);
                }
            }
        });

        sidebar->RemoteSyncUrlBox().TextChanged([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(self->DockNavigation());
                const std::wstring currentUrl{ nav->RemoteSyncUrlBox().Text() };
                if (currentUrl != nav->Settings().remoteSync.serverUrl)
                {
                    nav->AllowDesktopBox().IsChecked(false);
                }
            }
        });
        sidebar->RemoteSyncSaveButton().Click([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(self->DockNavigation());
                const bool enabled = nav->RemoteSyncToggle().IsOn();
                const std::wstring serverUrl{ nav->RemoteSyncUrlBox().Text() };
                const std::wstring deviceName{ nav->RemoteSyncDeviceNameBox().Text() };
                std::wstring newToken{ nav->RemoteSyncTokenBox().Password() };
                const bool allowDesktop = nav->AllowDesktopBox().IsChecked().Value();
                const auto wipeToken = wil::scope_exit([&] {
                    if (!newToken.empty())
                    {
                        SecureZeroMemory(newToken.data(), newToken.size() * sizeof(wchar_t));
                    }
                });

                try
                {
                    const auto target = agent_dock::remote_sync::DesktopTarget(serverUrl);
                    if (allowDesktop && target.empty())
                        return nav->RemoteSyncStatusText().Text(L"桌面访问需要 HTTPS 或 WSS 地址");
                    if (!newToken.empty())
                    {
                        agent_dock::remote_sync::SaveToken(newToken);
                        nav->RemoteSyncTokenBox().Password(L"");
                    }
                }
                catch (...)
                {
                    nav->RemoteSyncStatusText().Text(L"状态：接入密钥格式不合法或无法写入凭据管理器");
                    return;
                }

                try
                {
                    const auto deviceId = agent_dock::remote_sync::EnsureDeviceId(nav->Settings().remoteSync.deviceId);
                    nav->UpdateSettings([&](agent_dock::DockSettings& s) {
                        s.remoteSync.enabled = enabled;
                        s.remoteSync.allowDesktop = allowDesktop;
                        s.remoteSync.autoUploadLogs = nav->RemoteSyncAutoUploadLogsBox().IsChecked().Value();
                        s.remoteSync.serverUrl = serverUrl;
                        s.remoteSync.deviceName = deviceName;
                        s.remoteSync.deviceId = deviceId;
                    });
                    if (self->_dockRemoteSync)
                    {
                        const auto syncStatus = self->_dockRemoteSync->CurrentStatus();
                        nav->UpdateRemoteSyncStatus(syncStatus.state, syncStatus.syncedSessions, syncStatus.detail);
                    }
                }
                catch (...)
                {
                    nav->RemoteSyncStatusText().Text(L"状态：无法保存远程同步配置");
                }
            }
        });

        sidebar->RemoteSyncReconnectButton().Click([weak](auto&&, auto&&) {
            if (const auto self = weak.get(); self && self->_dockRemoteSync)
            {
                const auto nav = get_self<implementation::DockSidebar>(self->DockNavigation());
                self->_DockEnsureRemoteSyncRegistered();
                self->_DockBindRemoteSyncStatusCallback();
                self->_dockRemoteSync->ReconnectNow();
                const auto syncStatus = self->_dockRemoteSync->CurrentStatus();
                nav->UpdateRemoteSyncStatus(syncStatus.state, syncStatus.syncedSessions, syncStatus.detail);
            }
        });

        sidebar->RemoteSyncAutoUploadLogsBox().Click([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(self->DockNavigation());
                const bool autoUpload = nav->RemoteSyncAutoUploadLogsBox().IsChecked().Value();
                try
                {
                    nav->UpdateSettings([autoUpload](agent_dock::DockSettings& s) {
                        s.remoteSync.autoUploadLogs = autoUpload;
                    });
                }
                catch (...)
                {
                    nav->RemoteSyncStatusText().Text(L"状态：无法保存自动上传日志设置");
                }
                self->_DockSyncAutoLogUploadTimer();
            }
        });

        sidebar->UploadLogButton().Click([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->_DockUploadLogs(false);
            }
        });

        sidebar->RemoteSyncClearTokenButton().Click([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                const auto nav = get_self<implementation::DockSidebar>(self->DockNavigation());
                try
                {
                    agent_dock::remote_sync::RemoveToken();
                    nav->RemoteSyncTokenBox().Password(L"");
                    nav->SyncRemoteSyncFields(nav->Settings().remoteSync, false);
                    if (self->_dockRemoteSync)
                    {
                        self->_dockRemoteSync->Configure(nav->Settings().remoteSync);
                        const auto syncStatus = self->_dockRemoteSync->CurrentStatus();
                        nav->UpdateRemoteSyncStatus(syncStatus.state, syncStatus.syncedSessions, syncStatus.detail);
                    }
                }
                catch (...)
                {
                    nav->RemoteSyncStatusText().Text(L"状态：无法清除接入密钥");
                }
            }
        });

        _DockApplyRemoteSyncSettings(sidebar->Settings());
    }

    // 根据远程同步连接状态与勾选配置，启停每小时自动上传日志定时器。
    void TerminalPage::_DockSyncAutoLogUploadTimer()
    {
        try
        {
            const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
            const auto& remote = sidebar->Settings().remoteSync;
            const bool connected = _dockRemoteSync &&
                _dockRemoteSync->CurrentState() == agent_dock::remote_sync::RemoteSyncState::Connected;
            const bool shouldRun = remote.enabled && remote.autoUploadLogs && connected;
            if (!shouldRun)
            {
                if (_dockAutoLogUploadTimer && _dockAutoLogUploadTimer.IsEnabled())
                {
                    _dockAutoLogUploadTimer.Stop();
                }
                return;
            }
            if (!_dockAutoLogUploadTimer)
            {
                _dockAutoLogUploadTimer = Windows::UI::Xaml::DispatcherTimer{};
                _dockAutoLogUploadTimer.Interval(std::chrono::hours(1));
                const auto weak = get_weak();
                _dockAutoLogUploadTimer.Tick([weak](auto&&, auto&&) {
                    if (const auto self = weak.get())
                    {
                        self->_DockUploadLogs(true);
                    }
                });
            }
            if (!_dockAutoLogUploadTimer.IsEnabled())
            {
                _dockAutoLogUploadTimer.Start();
            }
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
        }
    }

    // 在后台线程将当前程序目录下的 logs/agent-dock.log 上传至已配置的 agent-dock-server。
    // Args: silent 为 true 时表示每小时定时静默上传，不覆盖界面状态栏文案。
    void TerminalPage::_DockUploadLogs(bool silent)
    {
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        if (silent)
        {
            const auto& remote = sidebar->Settings().remoteSync;
            const bool connected = _dockRemoteSync &&
                _dockRemoteSync->CurrentState() == agent_dock::remote_sync::RemoteSyncState::Connected;
            if (!remote.enabled || !remote.autoUploadLogs || !connected)
            {
                return;
            }
        }
        bool expected = false;
        if (!_dockLogUploadInFlight.compare_exchange_strong(expected, true))
        {
            return;
        }
        auto releaseGuard = wil::scope_exit([&] {
            _dockLogUploadInFlight.store(false, std::memory_order_release);
            if (!silent)
            {
                sidebar->UploadLogButton().IsEnabled(true);
            }
        });

        std::wstring serverUrl;
        if (silent)
        {
            serverUrl = sidebar->Settings().remoteSync.serverUrl;
        }
        else
        {
            serverUrl = std::wstring{ sidebar->RemoteSyncUrlBox().Text() };
            if (serverUrl.empty())
            {
                serverUrl = sidebar->Settings().remoteSync.serverUrl;
            }
        }
        const auto endpoint = agent_dock::BuildLogUploadEndpoint(serverUrl);
        if (endpoint.empty())
        {
            if (!silent)
            {
                sidebar->RemoteSyncStatusText().Text(L"状态：请先填写并保存有效的远程同步服务端地址");
            }
            return;
        }

        std::wstring token;
        if (!silent)
        {
            token = std::wstring{ sidebar->RemoteSyncTokenBox().Password() };
        }
        if (token.empty())
        {
            if (const auto savedToken = agent_dock::remote_sync::ReadToken(); savedToken && !savedToken->empty())
            {
                token = til::u8u16(*savedToken);
            }
        }
        if (token.empty())
        {
            if (!silent)
            {
                sidebar->RemoteSyncStatusText().Text(L"状态：请先配置远程同步接入密钥");
            }
            return;
        }

        std::wstring deviceName;
        if (silent)
        {
            deviceName = sidebar->Settings().remoteSync.deviceName;
        }
        else
        {
            deviceName = std::wstring{ sidebar->RemoteSyncDeviceNameBox().Text() };
            if (deviceName.empty())
            {
                deviceName = sidebar->Settings().remoteSync.deviceName;
            }
        }
        if (deviceName.empty())
        {
            wchar_t hostBuf[256]{};
            DWORD len = ARRAYSIZE(hostBuf);
            if (GetComputerNameW(hostBuf, &len) && len > 0)
            {
                deviceName.assign(hostBuf, len);
            }
            else
            {
                deviceName = L"unknown-device";
            }
        }
        const auto version = agent_dock::NormalizeUploadVersion(ReadCurrentDockVersion());
        SYSTEMTIME localTime{};
        GetLocalTime(&localTime);
        wchar_t dateBuf[16]{};
        swprintf_s(dateBuf, L"%04u-%02u-%02u", localTime.wYear, localTime.wMonth, localTime.wDay);
        const std::wstring logDate{ dateBuf };

        std::filesystem::path logPath;
        try
        {
            logPath = std::filesystem::path{ wil::GetModuleFileNameW<std::wstring>(nullptr) }.parent_path() / L"logs" / L"agent-dock.log";
        }
        catch (...)
        {
            if (!silent)
            {
                sidebar->RemoteSyncStatusText().Text(L"状态：无法定位当前日志文件路径");
            }
            return;
        }

        releaseGuard.release();
        if (!silent)
        {
            sidebar->UploadLogButton().IsEnabled(false);
            sidebar->RemoteSyncStatusText().Text(L"状态：正在上传日志…");
        }

        const auto queue = make_weak(Windows::System::DispatcherQueue::GetForCurrentThread());
        std::thread([weak = get_weak(), queue, silent, endpoint, token, deviceName, version, logDate, logPath]() mutable {
            std::wstring statusMessage;
            bool ok = false;
            try
            {
                const auto read = agent_dock::ReadLogTailForUpload(logPath);
                if (!read.ok)
                {
                    statusMessage = L"状态：" + read.error;
                }
                else
                {
                    const auto deviceEncoded = til::u8u16(agent_dock::PercentEncodeUtf8(til::u16u8(deviceName)));
                    const auto resp = agent_dock::UploadLogViaWinHttp(endpoint, token, deviceEncoded, version, logDate, read.data);
                    if (!resp.ok)
                    {
                        statusMessage = L"状态：" + resp.error;
                    }
                    else
                    {
                        ok = true;
                        std::wstring savedPath;
                        try
                        {
                            Json::Value parsed;
                            Json::CharReaderBuilder builder;
                            std::unique_ptr<Json::CharReader> reader{ builder.newCharReader() };
                            std::string errs;
                            if (reader->parse(resp.body.data(), resp.body.data() + resp.body.size(), &parsed, &errs) &&
                                parsed.isObject() && parsed["savedPath"].isString())
                            {
                                savedPath = til::u8u16(parsed["savedPath"].asString());
                            }
                        }
                        catch (...) {}
                        const double mb = static_cast<double>(read.data.size()) / (1024.0 * 1024.0);
                        wchar_t sizeBuf[32]{};
                        swprintf_s(sizeBuf, L"%.2f MB", mb);
                        statusMessage = L"状态：日志已上传（" + std::wstring{ sizeBuf } +
                            (read.truncated ? L"，已截取最新 20 MB" : L"") + L"）";
                        if (!savedPath.empty())
                        {
                            statusMessage += L"：" + savedPath;
                        }
                    }
                }
            }
            catch (...)
            {
                statusMessage = L"状态：上传日志时发生异常";
            }

            if (silent)
            {
                agent_dock::diagnostics::Log(
                    ok ? agent_dock::diagnostics::Level::Info : agent_dock::diagnostics::Level::Warn,
                    "log-upload",
                    ok ? "auto-upload-complete" : "auto-upload-failed",
                    statusMessage);
            }

            if (const auto dispatcher = queue.get())
            {
                dispatcher.TryEnqueue([weak, silent, statusMessage = std::move(statusMessage)] {
                    const auto page = weak.get();
                    if (!page) return;
                    page->_dockLogUploadInFlight.store(false, std::memory_order_release);
                    if (!silent)
                    {
                        try
                        {
                            const auto nav = get_self<implementation::DockSidebar>(page->DockNavigation());
                            nav->UploadLogButton().IsEnabled(true);
                            nav->RemoteSyncStatusText().Text(hstring{ statusMessage });
                        }
                        catch (...) {}
                    }
                });
            }
            else if (const auto page = weak.get())
            {
                page->_dockLogUploadInFlight.store(false, std::memory_order_release);
            }
        }).detach();
    }

    // 显示已保存的连接名称。Args: ephemeral 为 true 时创建的 SSH 标签标记为临时，不参与窗口持久化。Returns: 选中后打开终端。
    safe_void_coroutine TerminalPage::_DockChooseSsh(bool ephemeral)
    {
        const auto lifetime = get_strong();
        using namespace Windows::UI::Xaml::Controls;
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        try
        {
            const auto presenter = _dialogPresenter.get();
            agent_dock::diagnostics::Log(Level::Info, "ssh", "choose-start");
            if (!presenter)
            {
                agent_dock::diagnostics::Log(Level::Warn, "ssh", "choose-skipped", L"reason=no_presenter");
                co_return;
            }
            const auto& sshSettings = sidebar->Settings().ssh;
            std::vector<agent_dock::ssh::Connection> systemProfiles;
            if (sshSettings.syncSystemConfig)
            {
                try
                {
                    const auto cfg = agent_dock::ssh::SystemConfigPath();
                    systemProfiles = agent_dock::ssh::LoadSystemConfig(cfg, cfg.parent_path().parent_path());
                }
                catch (...) { LogSshFailure("system-config-load-failed"); }
            }
            const auto saved = agent_dock::ssh::MergeProfiles(sshSettings.profiles, systemProfiles, sshSettings.syncSystemConfig);
            ContentDialog dialog;
            dialog.Title(box_value(L"连接 SSH"));
            dialog.CloseButtonText(L"取消");
            ComboBox choices;
            if (saved.empty())
            {
                dialog.Content(box_value(L"请先在设置的 SSH 页面保存连接，或在 ~/.ssh/config 中配置主机。"));
            }
            else
            {
                choices.Header(box_value(L"连接名称"));
                for (const auto& profile : saved)
                {
                    ComboBoxItem item;
                    item.Content(box_value(hstring{ profile.fromSystemConfig ? (profile.name + L"（系统 .ssh/config）") : profile.name }));
                    item.Tag(box_value(hstring{ profile.name }));
                    choices.Items().Append(item);
                }
                choices.SelectedIndex(0);
                dialog.Content(choices);
                dialog.PrimaryButtonText(L"连接");
            }
            if (co_await presenter.ShowDialog(dialog) == ContentDialogResult::Primary && choices.SelectedItem())
            {
                const auto selected = choices.SelectedItem().as<ComboBoxItem>();
                agent_dock::diagnostics::Log(Level::Info, "ssh", "choose-selected");
                _DockOpenSsh(unbox_value<hstring>(selected.Tag()), ephemeral);
            }
            else agent_dock::diagnostics::Log(Level::Info, "ssh", saved.empty() ? "choose-skipped" : "choose-cancelled");
        }
        catch (...) { LogSshFailure("choose-failed"); sidebar->StatusText().Text(L"无法读取 SSH 连接配置"); }
    }

    // 重新读取所选连接并启动系统 OpenSSH。
    // Args: name: 已保存的连接名称；ephemeral: 是否标记为临时会话。Raises: 在侧栏显示启动错误。
    void TerminalPage::_DockOpenSsh(const hstring& name, bool ephemeral)
    {
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        try
        {
            agent_dock::diagnostics::Log(Level::Info, "ssh", "open-start");
            const auto& sshSettings = sidebar->Settings().ssh;
            std::vector<agent_dock::ssh::Connection> systemProfiles;
            if (sshSettings.syncSystemConfig)
            {
                try
                {
                    const auto cfg = agent_dock::ssh::SystemConfigPath();
                    systemProfiles = agent_dock::ssh::LoadSystemConfig(cfg, cfg.parent_path().parent_path());
                }
                catch (...) { LogSshFailure("system-config-load-failed"); }
            }
            const auto profiles = agent_dock::ssh::MergeProfiles(sshSettings.profiles, systemProfiles, sshSettings.syncSystemConfig);
            const auto saved = std::ranges::find(profiles, std::wstring{ name }, &agent_dock::ssh::Connection::name);
            if (saved == profiles.end())
            {
                agent_dock::diagnostics::Log(Level::Warn, "ssh", "open-failed", L"reason=profile_not_found");
                sidebar->StatusText().Text(L"所选 SSH 连接已被删除");
                return;
            }
            wchar_t directory[MAX_PATH]{};
            const auto size = GetSystemDirectoryW(directory, ARRAYSIZE(directory));
            THROW_LAST_ERROR_IF(size == 0 || size >= ARRAYSIZE(directory));
            const auto executable = std::filesystem::path{ directory } / L"OpenSSH" / L"ssh.exe";
            if (!std::filesystem::is_regular_file(executable))
            {
                agent_dock::diagnostics::Log(Level::Warn, "ssh", "open-failed", L"reason=openssh_missing");
                sidebar->StatusText().Text(L"请先安装 Windows OpenSSH 客户端");
                return;
            }
            if (!saved->fromSystemConfig && saved->useKey && !std::filesystem::is_regular_file(saved->key))
            {
                agent_dock::diagnostics::Log(Level::Warn, "ssh", "open-failed", L"reason=key_file_missing");
                sidebar->StatusText().Text(L"找不到配置的 SSH 私钥文件");
                return;
            }
            Microsoft::Terminal::Settings::Model::NewTerminalArgs args;
            const auto target = agent_dock::ssh::PasswordTarget(*saved);
            const bool savedPassword = !saved->fromSystemConfig && !saved->useKey && agent_dock::ssh::HasPassword(target);
            args.Commandline(hstring{ agent_dock::ssh::Commandline(executable.wstring(), *saved, savedPassword) });
            args.TabTitle(name);
            args.SuppressApplicationTitle(true);
            const auto reset = wil::scope_exit([&] { _dockSshLaunchEnvironment = nullptr; });
            if (savedPassword)
            {
                wchar_t helper[32768]{};
                const auto length = GetModuleFileNameW(nullptr, helper, ARRAYSIZE(helper));
                THROW_LAST_ERROR_IF(length == 0 || length >= ARRAYSIZE(helper));
                const auto environment = winrt::single_threaded_map<hstring, hstring>();
                environment.Insert(L"SSH_ASKPASS", helper);
                environment.Insert(L"SSH_ASKPASS_REQUIRE", L"force");
                environment.Insert(agent_dock::ssh::CredentialVariable, target);
                environment.Insert(agent_dock::ssh::PromptVariable, saved->user + L"@" + saved->host + L"'s password:");
                _dockSshLaunchEnvironment = environment.GetView();
            }
            const auto details = std::wstring{ saved->fromSystemConfig ? L"source=system" : L"source=local" } +
                L" host=" + saved->host + L" port=" + saved->port +
                (saved->fromSystemConfig ? L" auth=config" : saved->useKey ? L" auth=key" : L" auth=password") +
                (savedPassword ? L" askpass=true" : L" askpass=false");
            agent_dock::diagnostics::Log(Level::Info, "ssh", "open-launching", details);
            winrt::TerminalApp::Tab created{ nullptr };
            const auto result = _OpenNewTab(args, &created);
            if (FAILED(result) || result == S_FALSE)
            {
                agent_dock::diagnostics::Log(Level::Warn, "ssh", "open-failed",
                    result == S_FALSE ? L"reason=open_tab_returned_false" : std::format(L"reason=open_tab_hresult hresult=0x{:08X}", static_cast<unsigned>(result)));
                sidebar->StatusText().Text(L"无法打开 SSH 终端");
                return;
            }
            if (ephemeral && created)
            {
                _DockMarkEphemeralTab(created);
            }
            agent_dock::diagnostics::Log(Level::Info, "ssh", "open-succeeded");
        }
        catch (...) { LogSshFailure("open-failed"); sidebar->StatusText().Text(L"无法打开 SSH 连接"); }
    }

    // 为当前控件绑定本窗口的会话选择入口；只从真实内容归属解析项目和 Agent。
    // Args: control: 当前窗口控件。Returns: 无。Raises: WinRT 事件错误。
    void TerminalPage::_DockAttachResumeControl(const Microsoft::Terminal::Control::TermControl& control)
    {
        if (control.DockResumeEnabled()) return;
        control.DockResumeEnabled(true);
        control.DockResumeRequested([weak = get_weak(), weakControl = make_weak(control)](auto&&, auto&&) {
            const auto self = weak.get();
            const auto source = weakControl.get();
            if (!self || !source) return;
            if (const auto found = self->_dockHostInstances.find(source.ContentId()); found != self->_dockHostInstances.end())
            {
                const auto context = self->_dockWorkbench ? self->_dockWorkbench->Contexts()->Find(found->second) : nullptr;
                if (context) self->_DockShowWorkbenchResumePicker(context->operation.target.workspaceId, context->operation.target.agentId);
                return;
            }

        });
    }

    safe_void_coroutine TerminalPage::_DockShowWorkbenchResumePicker(std::wstring workspace, std::wstring agent)
    {
        const auto weak = get_weak();
        const auto presenter = _dialogPresenter.get();
        if (!presenter) co_return;
        using namespace Windows::UI::Xaml::Controls;
        ListView choices;
        choices.SelectionMode(ListViewSelectionMode::Single);
        choices.MaxHeight(420);
        choices.MinWidth(320);
        for (const auto& project : _dockWorkbenchSnapshot.workspaces)
            if (project.id == workspace)
                for (const auto& client : project.agents)
                    if (client.agentId == agent)
                        for (const auto& session : client.sessions)
                        {
                            if (session.nativeId.empty()) continue;
                            ListViewItem item;
                            item.Content(box_value(session.name));
                            item.Tag(box_value(session.key.appSessionId));
                            choices.Items().Append(item);
                        }
        if (!choices.Items().Size()) co_return;
        choices.SelectedIndex(0);
        ContentDialog dialog;
        dialog.Title(box_value(L"切换会话"));dialog.Content(choices);
        dialog.PrimaryButtonText(L"切换");dialog.CloseButtonText(L"取消");
        if (co_await presenter.ShowDialog(dialog) != ContentDialogResult::Primary) co_return;
        const auto selected = choices.SelectedItem().try_as<ListViewItem>();
        if (const auto self = weak.get(); self && selected && self->_dockWorkbench)
            self->_DockActivate({workspace, agent, std::wstring{unbox_value<hstring>(selected.Tag())}});
    }

    // 展示当前 Agent 的原生会话目录，选择后统一导航到其独立终端。
    // Args: workspaceId/clientId: 来源项目及 Agent。Returns: 异步完成，取消保留原终端。Raises: 错误显示于侧栏。
    safe_void_coroutine TerminalPage::_DockShowResumePicker(std::wstring workspaceId, std::wstring clientId)
    {
        _DockShowWorkbenchResumePicker(std::move(workspaceId), std::move(clientId));
        co_return;
    }

    // 验证登记工具并在原项目中打开新终端，先保存会话再发布模型。
    // Args: clientId: 来源 Agent；resumeSessionId: 已有会话或空；sourceWorkspaceId: 点击来源项目或空。
    // Returns: 异步完成；检测或保存失败显示中文提示。
    // Raises: 无；异常转换为侧栏状态。
    safe_void_coroutine TerminalPage::_DockNewAgentSession(std::wstring clientId, std::wstring resumeSessionId, std::wstring sourceWorkspaceId)
    {
        if (!_dockWorkbench) co_return;
        const auto workspace = sourceWorkspaceId.empty() ? _dockActiveWorkspace : sourceWorkspaceId;
        _dockProjectExpansion[workspace] = true;
        if (resumeSessionId.empty()) _DockSubmit({agent_dock::SessionAction::Create, {{}, {workspace, clientId, {}}, 0}});
        else _DockActivate({workspace, clientId, resumeSessionId});
        co_return;
    }





    void TerminalPage::_DockRestartManaged(const TerminalApp::TerminalPaneContent& content)
    {
        const auto marker = agent_dock::DockManagedContents::Get(content.GetTermControl().ContentId());
        if (!marker || marker->retired) return;
        const auto descriptor = agent_dock::DockLayoutRestore::Decode(marker->descriptor);
        _DockActivate({descriptor.workspaceId, descriptor.clientId, descriptor.appSessionId});
    }






    // 打开、聚焦或配置「我的助手」，供侧栏与首页快捷动作共用。
    void TerminalPage::_DockTriggerBot()
    {
        using namespace agent_dock;
        const auto nav = get_self<implementation::DockSidebar>(DockNavigation());
        const auto notify = [weak = get_weak()](std::wstring message) {
            if (const auto page = weak.get())
            {
                const auto sb = get_self<implementation::DockSidebar>(page->DockNavigation());
                if (!message.empty()) sb->StatusText().Text(message);
            }
        };
        try
        {
            if (_dockCandidate)
            {
                nav->BotAgentSwitchMenu().ShowAt(nav->BotButton());
                return;
            }
            if (!_dockBot && RequestBotFocus())
            {
                _HideDockHome(false);
                return;
            }
            const auto state = LoadBotState();
            const auto& paths = _dockWorkbenchSnapshot.botExecutables;
            switch (DecideBot(!!_dockBot, paths.contains(state.agent)))
            {
            case BotAction::Focus:
                _HideDockHome(false);
                _DockOpenBot({}, notify);
                break;
            case BotAction::Open:
                _HideDockHome(false);
                _DockOpenBot(paths.at(state.agent), notify, {}, state.agent);
                break;
            case BotAction::Configure:
                nav->BotAgentSwitchMenu().ShowAt(nav->BotButton());
                break;
            }
        }
        catch (...)
        {
            notify(L"助手打开失败，请检查 CLI 和助手配置。");
        }
    }

    // 左键点击「自动化」：打开或聚焦独立的自动化终端会话，查看定时任务上下文。
    void TerminalPage::_DockTriggerAutomation()
    {
        using namespace agent_dock;
        const auto nav = get_self<implementation::DockSidebar>(DockNavigation());
        const auto notify = [weak = get_weak()](std::wstring message) {
            if (const auto page = weak.get())
            {
                const auto sb = get_self<implementation::DockSidebar>(page->DockNavigation());
                if (!message.empty()) sb->StatusText().Text(message);
            }
        };
        try
        {
            if (!_dockAutomationBot && RequestAutomationBotFocus())
            {
                _HideDockHome(false);
                return;
            }
            const auto state = LoadAutomationBotState();
            const auto& paths = _dockWorkbenchSnapshot.botExecutables;
            switch (DecideBot(!!_dockAutomationBot, paths.contains(state.agent)))
            {
            case BotAction::Focus:
                _HideDockHome(false);
                _DockOpenAutomationBot({}, notify, {}, true);
                break;
            case BotAction::Open:
                _HideDockHome(false);
                _DockOpenAutomationBot(paths.at(state.agent), notify, state.agent, true);
                break;
            case BotAction::Configure:
                nav->AutomationAgentSwitchMenu().ShowAt(nav->AutomationButton());
                break;
            }
        }
        catch (...)
        {
            notify(L"自动化会话打开失败，请检查 CLI 和自动化配置。");
        }
    }

    // 一次性绑定首页快捷动作与列表点击事件，避免重复刷新叠加处理器。
    void TerminalPage::_WireDockHomeEvents()
    {
        using namespace Windows::UI::Xaml;
        using namespace Windows::UI::Xaml::Controls;
        if (_dockHomeEventsWired)
        {
            return;
        }
        _dockHomeEventsWired = true;
        const auto weak = get_weak();
        const auto clickedId = [](const ItemClickEventArgs& args) {
            const auto element = args.ClickedItem().try_as<FrameworkElement>();
            return element ? unbox_value_or<hstring>(element.Tag(), hstring{}) : hstring{};
        };

        DockHomeAddWorkspaceButton().Click([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->_DockAddWorkspace();
            }
        });
        DockHomeBotButton().Click([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->_DockTriggerBot();
            }
        });
        DockHomeSshButton().Click([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->_DockChooseSsh();
            }
        });
        DockHomeAutomationButton().Click([weak](auto&&, auto&&) {
            if (const auto self = weak.get())
            {
                self->_DockShowAutomationDialog(false);
            }
        });

        DockHomeProjects().ItemClick([weak, clickedId](auto&&, const ItemClickEventArgs& args) {
            if (const auto self = weak.get())
            {
                if (const auto id = clickedId(args); !id.empty() && self->_dockWorkbench)
                {
                    self->_dockProjectExpansion[std::wstring{ id }] = true;
                    self->_dockWorkbench->SelectWorkspaceView(self->WindowProperties().WindowId(), std::wstring{ id });
                }
            }
        });
        DockHomeSessions().ItemClick([weak, clickedId](auto&&, const ItemClickEventArgs& args) {
            if (const auto self = weak.get())
            {
                const auto id = clickedId(args);
                if (id.empty()) return;
                for (const auto& project : self->_dockWorkbenchSnapshot.workspaces)
                    for (const auto& agent : project.agents)
                        for (const auto& session : agent.sessions)
                            if (session.key.appSessionId == std::wstring_view{ id })
                            {
                                self->_DockActivate(session.key);
                                return;
                            }
            }
        });
    }

    // 展示常驻首页并刷新实时项目与会话数据，不关闭后台已打开的标签页。
    void TerminalPage::_ShowDockHome()
    {
        using namespace Windows::UI::Xaml;
        _WireDockHomeEvents();
        _DockDismissSessionOpening();
        if (_dockHideRemote) _dockHideRemote();
        DockHome().Visibility(Visibility::Visible);
        _DockSyncTopNavSelection();
        _RefreshDockHome(true);
    }

    // 隐藏首页并同步侧栏顶级菜单高亮；需要时恢复当前选中标签页的焦点。
    void TerminalPage::_HideDockHome(bool focusActiveTab)
    {
        using namespace Windows::UI::Xaml;
        const bool wasVisible = DockHome().Visibility() == Visibility::Visible;
        DockHome().Visibility(Visibility::Collapsed);
        _DockSyncTopNavSelection();
        if (focusActiveTab && wasVisible)
        {
            if (const auto tab = _GetFocusedTab())
            {
                if (_tabContent.Children().Size() == 0 && tab.Content())
                {
                    _tabContent.Children().Append(tab.Content());
                }
                if (!_dockSettingsOpen && !_dockPendingSession)
                {
                    tab.Focus(FocusState::Programmatic);
                }
            }
        }
    }

    // 填充或刷新首页的概览、快捷按钮状态、项目与最近会话列表。
    // Raises: XAML 控件访问失败。
    void TerminalPage::_RefreshDockHome(bool force)
    {
        using namespace Windows::UI::Xaml;
        using namespace Windows::UI::Xaml::Controls;

        if ((!force && _dockHomeLoaded) || DockHome().Visibility() != Visibility::Visible || !_dockWorkbench)
        {
            return;
        }
        _WireDockHomeEvents();

        const bool ready = _dockWorkbenchSnapshot.modelPhase == agent_dock::WorkbenchModelPhase::Ready;
        DockHomeAddWorkspaceButton().IsEnabled(ready);
        if (!ready)
        {
            if (_dockWorkbenchSnapshot.modelError)
            {
                DockHomeSummary().Text(L"工作台加载失败");
                DockHomeProjectsStatus().Text(_dockWorkbenchSnapshot.modelError->message);
                DockHomeSessionsStatus().Text(L"无法读取会话");
            }
            return;
        }

        const auto startup = _dockWorkbench->StartupWorkspaces();
        if (!startup)
        {
            return;
        }

        const auto projects = DockHomeProjects();
        const auto sessions = DockHomeSessions();
        projects.Items().Clear();
        sessions.Items().Clear();

        const auto lookupBrush = [home = DockHome()](const wchar_t* key, Windows::UI::Color fallback) -> Media::Brush {
            try
            {
                if (home.Resources().HasKey(box_value(key)))
                {
                    return home.Resources().Lookup(box_value(key)).as<Media::Brush>();
                }
            }
            catch (...) {}
            return Media::SolidColorBrush{ fallback };
        };
        const auto runningBg = lookupBrush(L"DockHomeRunningBgBrush", Windows::UI::Color{ 0x29, 0x38, 0xBD, 0xF8 });
        const auto runningFg = lookupBrush(L"DockHomeRunningFgBrush", Windows::UI::Color{ 0xFF, 0x38, 0xBD, 0xF8 });

        const auto appendProject = [&](const std::wstring& id, const std::wstring& label, const std::wstring& detail, bool pinned) {
            ListViewItem item;
            item.HorizontalContentAlignment(HorizontalAlignment::Stretch);
            item.Padding({ 8, 6, 8, 6 });

            Grid row;
            row.ColumnSpacing(10);
            ColumnDefinition iconCol;
            iconCol.Width(GridLengthHelper::FromPixels(20));
            row.ColumnDefinitions().Append(iconCol);
            row.ColumnDefinitions().Append(ColumnDefinition{});

            const auto folder = agent_dock::CreateDockFolderIcon();
            folder.VerticalAlignment(VerticalAlignment::Center);
            row.Children().Append(folder);

            StackPanel lines;
            lines.VerticalAlignment(VerticalAlignment::Center);
            TextBlock title;
            title.Text(hstring{ label });
            title.FontWeight(Windows::UI::Text::FontWeights::Medium());
            title.TextTrimming(TextTrimming::CharacterEllipsis);
            lines.Children().Append(title);
            TextBlock subtitle;
            subtitle.Text(hstring{ detail });
            subtitle.TextTrimming(TextTrimming::CharacterEllipsis);
            subtitle.FontSize(12);
            subtitle.Opacity(0.68);
            lines.Children().Append(subtitle);
            Grid::SetColumn(lines, 1);
            row.Children().Append(lines);

            if (pinned)
            {
                ColumnDefinition pinColumn;
                pinColumn.Width(GridLengthHelper::FromPixels(20));
                row.ColumnDefinitions().Append(pinColumn);
                const auto pin = agent_dock::CreateDockStandardSvgIcon(agent_dock::DockPinPath, L"DockWorkspacePin");
                pin.HorizontalAlignment(HorizontalAlignment::Right);
                pin.VerticalAlignment(VerticalAlignment::Center);
                Grid::SetColumn(pin, 2);
                row.Children().Append(pin);
            }

            item.Content(row);
            const auto identity = box_value(hstring{ id });
            item.Tag(identity);
            row.Tag(identity);
            ToolTipService::SetToolTip(item, box_value(hstring{ label + L"\n" + detail }));
            Automation::AutomationProperties::SetName(item, hstring{ label + L"，" + detail + (pinned ? L"，已固定" : L"") });
            projects.Items().Append(item);
        };

        const auto appendSession = [&](const std::wstring& id,
                                       const std::wstring& label,
                                       const std::wstring& detail,
                                       agent_dock::AgentKind agentKind,
                                       bool running) {
            ListViewItem item;
            item.HorizontalContentAlignment(HorizontalAlignment::Stretch);
            item.Padding({ 8, 6, 8, 6 });

            Grid row;
            row.ColumnSpacing(10);
            ColumnDefinition iconCol;
            iconCol.Width(GridLengthHelper::FromPixels(24));
            row.ColumnDefinitions().Append(iconCol);
            row.ColumnDefinitions().Append(ColumnDefinition{});

            const auto icon = agent_dock::CreateDockRecentSessionAgentIcon(agentKind);
            icon.VerticalAlignment(VerticalAlignment::Center);
            row.Children().Append(icon);

            StackPanel lines;
            lines.VerticalAlignment(VerticalAlignment::Center);
            TextBlock title;
            title.Text(hstring{ label });
            title.FontWeight(Windows::UI::Text::FontWeights::Medium());
            title.TextTrimming(TextTrimming::CharacterEllipsis);
            lines.Children().Append(title);
            TextBlock subtitle;
            subtitle.Text(hstring{ detail });
            subtitle.TextTrimming(TextTrimming::CharacterEllipsis);
            subtitle.FontSize(12);
            subtitle.Opacity(0.68);
            lines.Children().Append(subtitle);
            Grid::SetColumn(lines, 1);
            row.Children().Append(lines);

            if (running)
            {
                ColumnDefinition badgeCol;
                badgeCol.Width(GridLengthHelper::Auto());
                row.ColumnDefinitions().Append(badgeCol);
                Border badge;
                badge.CornerRadius({ 4, 4, 4, 4 });
                badge.Padding({ 6, 2, 6, 2 });
                badge.VerticalAlignment(VerticalAlignment::Center);
                badge.Background(runningBg);
                TextBlock badgeText;
                badgeText.Text(L"运行中");
                badgeText.FontSize(11);
                badgeText.Foreground(runningFg);
                badge.Child(badgeText);
                Grid::SetColumn(badge, 2);
                row.Children().Append(badge);
            }

            item.Content(row);
            const auto identity = box_value(hstring{ id });
            item.Tag(identity);
            row.Tag(identity);
            ToolTipService::SetToolTip(item, box_value(hstring{ label + L"\n" + detail }));
            Automation::AutomationProperties::SetName(item, hstring{ label + L"，" + detail + (running ? L"，运行中" : L"") });
            sessions.Items().Append(item);
        };

        const auto formatDisplayPath = [](std::wstring_view raw) -> std::wstring {
            if (raw.starts_with(L"\\\\?\\UNC\\") || raw.starts_with(L"\\\\?\\unc\\"))
            {
                return L"\\\\" + std::wstring{ raw.substr(8) };
            }
            if (raw.starts_with(L"\\\\?\\"))
            {
                return std::wstring{ raw.substr(4) };
            }
            return std::wstring{ raw };
        };

        for (const auto& project : *startup)
        {
            appendProject(project.id, project.name, formatDisplayPath(project.path), project.pinned);
        }

        // 先收集当前运行中的会话，再合并持久化最近活跃会话并去重（上限 10 条）。
        constexpr size_t kMaxHomeSessions = 10;
        std::unordered_set<std::wstring> seenSessionIds;
        size_t runningCount = 0;
        for (const auto& workspace : _dockWorkbenchSnapshot.workspaces)
        {
            for (const auto& agent : workspace.agents)
            {
                for (const auto& session : agent.sessions)
                {
                    if (session.status.phase == agent_dock::InstancePhase::Running ||
                        session.status.phase == agent_dock::InstancePhase::Opening)
                    {
                        ++runningCount;
                        if (sessions.Items().Size() < kMaxHomeSessions &&
                            seenSessionIds.insert(session.key.appSessionId).second)
                        {
                            appendSession(session.key.appSessionId,
                                          session.name,
                                          workspace.name + L" · " + agent.name,
                                          agent.kind,
                                          true);
                        }
                    }
                }
            }
        }

        const auto savedActive = agent_dock::LoadActiveSessions(agent_dock::ActiveSessionsPath());
        const auto validActive = agent_dock::FilterValidActiveSessions(savedActive, _dockWorkbenchSnapshot);
        for (const auto& session : validActive)
        {
            if (sessions.Items().Size() >= kMaxHomeSessions) break;
            if (!seenSessionIds.insert(session.appSessionId).second) continue;
            auto kind = agent_dock::AgentKind::Codex;
            for (const auto& ws : _dockWorkbenchSnapshot.workspaces)
                if (ws.id == session.workspaceId)
                    for (const auto& ag : ws.agents)
                        if (ag.agentId == session.agentId) kind = ag.kind;
            appendSession(session.appSessionId,
                          session.name,
                          session.workspaceName + L" · " + session.agentName,
                          kind,
                          false);
        }

        const auto projectCount = projects.Items().Size();
        const auto sessionCount = sessions.Items().Size();
        DockHomeProjectsCount().Text(hstring{ std::to_wstring(projectCount) + L" 个" });
        DockHomeSessionsCount().Text(hstring{ std::to_wstring(sessionCount) + L" 条" });
        std::wstring summary = std::to_wstring(projectCount) + L" 个项目";
        if (runningCount > 0)
        {
            summary += L" · " + std::to_wstring(runningCount) + L" 个运行中会话";
        }
        else if (sessionCount > 0)
        {
            summary += L" · " + std::to_wstring(sessionCount) + L" 个最近会话";
        }
        DockHomeSummary().Text(hstring{ summary });

        DockHomeProjectsStatus().Text(L"暂无项目，点击上方「添加项目」开始");
        DockHomeSessionsStatus().Text(L"暂无最近会话");
        DockHomeProjectsStatus().Visibility(projectCount ? Visibility::Collapsed : Visibility::Visible);
        DockHomeSessionsStatus().Visibility(sessionCount ? Visibility::Collapsed : Visibility::Visible);
        _dockHomeLoaded = true;

        // 进程首个窗口启动且用户配置为“恢复活跃会话”时，自动恢复上次保存的有效活跃会话；无有效快照时回退展示首页。
        static std::atomic_bool startupRestoreAttempted{ false };
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        if (sidebar && sidebar->StartupBehavior() == L"restoreActiveSessions" && !validActive.empty() &&
            !startupRestoreAttempted.exchange(true))
        {
            if (_dockWorkbench)
            {
                _dockWorkbench->BeginStartupRestore(validActive);
            }
            for (size_t i = 0; i < validActive.size(); ++i)
            {
                const auto& session = validActive[i];
                const bool isLast = (i + 1 == validActive.size());
                _DockActivate({ session.workspaceId, session.agentId, session.appSessionId }, isLast, isLast);
            }
        }
    }

    void TerminalPage::_DockCancelProjectDrag()
    {
        if (!_dockProjectDrag) return;
        const auto pointer = _dockProjectDrag->pointer;
        _dockProjectDrag.reset();
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        sidebar->ProjectDropLine().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
        if (pointer) sidebar->AgentTree().ReleasePointerCapture(pointer);
    }

    std::optional<agent_dock::WorkspaceMove> TerminalPage::_DockProjectDropAt(Windows::Foundation::Point point)
    {
        using namespace Windows::UI::Xaml;
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        const auto tree = sidebar->AgentTree();
        sidebar->ProjectDropLine().Visibility(Visibility::Collapsed);
        if (!_dockProjectDrag || point.X < 0 || point.X >= tree.ActualWidth() || point.Y < 0 || point.Y >= tree.ActualHeight())
            return std::nullopt;
        auto& drag = *_dockProjectDrag;
        const auto dx = point.X - drag.start.X;
        const auto dy = point.Y - drag.start.Y;
        if (!drag.moving && dx * dx + dy * dy < 12.f * 12.f) return std::nullopt;
        drag.moving = true;
        for (const auto& [node, id] : _dockAgentNodes)
        {
            const auto item = tree.ContainerFromNode(node).try_as<FrameworkElement>();
            if (!item || !item.XamlRoot() || !item.ActualHeight()) continue;
            const auto top = item.TransformToVisual(tree).TransformPoint({ 0, 0 }).Y;
            const auto bottom = top + item.ActualHeight();
            if (point.Y < top || point.Y >= bottom) continue;
            const auto& projects = _dockWorkbenchSnapshot.workspaces;
            const auto target = std::ranges::find(projects, id, &agent_dock::WorkspaceView::id);
            if (target == projects.end() || id == drag.id || target->pinned != drag.pinned) return std::nullopt;
            const bool after = point.Y >= (top + bottom) / 2;
            sidebar->ProjectDropOffset().Y(std::clamp((after ? bottom : top) - 1., 0., (std::max)(0., tree.ActualHeight() - 2.)));
            sidebar->ProjectDropLine().Visibility(Visibility::Visible);
            return agent_dock::WorkspaceMove{ id, after, drag.pinned };
        }
        return std::nullopt;
    }

    void TerminalPage::_DockFinishProjectDrag(Windows::Foundation::Point point)
    {
        using namespace Windows::UI::Xaml;
        if (!_dockProjectDrag) return;
        const auto move = _DockProjectDropAt(point);
        const auto drag = *_dockProjectDrag;
        _DockCancelProjectDrag();
        if (move)
        {
            agent_dock::SessionCommand command{ agent_dock::SessionAction::MoveWorkspace, { {}, { drag.id, {}, {} }, 0 } };
            command.workspaceMove = move;
            _DockSubmit(std::move(command));
        }
        else if (!drag.moving)
        {
            const auto tree = get_self<implementation::DockSidebar>(DockNavigation())->AgentTree();
            for (const auto& [node, id] : _dockAgentNodes)
                if (id == drag.id)
                {
                    const auto header = node.Content().try_as<FrameworkElement>();
                    if (!header || !header.IsLoaded()) return;
                    const auto local = tree.TransformToVisual(header).TransformPoint(point);
                    if (local.X >= 0 && local.X < header.ActualWidth() && local.Y >= 0 && local.Y < header.ActualHeight())
                        _DockSessionInvoked(node);
                    return;
                }
        }
    }

    void TerminalPage::_DockInitProjectDrag()
    {
        using namespace Windows::UI::Xaml;
        const auto tree = get_self<implementation::DockSidebar>(DockNavigation())->AgentTree();
        tree.PointerMoved([weak = get_weak()](auto&& sender, const Input::PointerRoutedEventArgs& args) {
            const auto self = weak.get();
            if (!self || !self->_dockProjectDrag || self->_dockProjectDrag->pointer.PointerId() != args.Pointer().PointerId()) return;
            const auto point = args.GetCurrentPoint(sender.template as<UIElement>());
            if (!point.Properties().IsLeftButtonPressed()) self->_DockCancelProjectDrag();
            else self->_DockProjectDropAt(point.Position());
            args.Handled(true);
        });
        tree.PointerReleased([weak = get_weak()](auto&& sender, const Input::PointerRoutedEventArgs& args) {
            const auto self = weak.get();
            if (!self || !self->_dockProjectDrag || self->_dockProjectDrag->pointer.PointerId() != args.Pointer().PointerId()) return;
            args.Handled(true);
            self->_DockFinishProjectDrag(args.GetCurrentPoint(sender.template as<UIElement>()).Position());
        });
        const auto lost = [weak = get_weak()](auto&&, const Input::PointerRoutedEventArgs& args) {
            if (const auto self = weak.get(); self && self->_dockProjectDrag &&
                self->_dockProjectDrag->pointer.PointerId() == args.Pointer().PointerId())
                self->_DockCancelProjectDrag();
        };
        tree.PointerCanceled(lost);
        tree.PointerCaptureLost(lost);
        PreviewKeyDown([weak = get_weak()](auto&&, const Input::KeyRoutedEventArgs& args) {
            if (const auto self = weak.get(); self && self->_dockProjectDrag && args.Key() == Windows::System::VirtualKey::Escape)
            {
                self->_DockCancelProjectDrag();
                args.Handled(true);
            }
        });
    }

    Microsoft::UI::Xaml::Controls::TreeViewNode TerminalPage::_DockProjectNode(const agent_dock::WorkspaceView& workspace, bool visible)
    {
        using namespace Windows::UI::Xaml;
        using namespace Windows::UI::Xaml::Controls;
        using Node = Microsoft::UI::Xaml::Controls::TreeViewNode;
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        const auto& id = workspace.id;
        const auto prefix = L"project/" + id;
        Node node;
        const agent_dock::ProjectRowSignature projectSig{ id, workspace.name, workspace.path, workspace.pinned, id == _dockActiveWorkspace };
        _dockVisitedRowKeys.insert(prefix);
        Grid header{ nullptr };
        if (const auto cached = _dockProjectRowCache.find(prefix); cached != _dockProjectRowCache.end() && cached->second.first == projectSig)
        {
            header = cached->second.second;
        }
        else
        {
            header = agent_dock::CreateDockFolderHeader(hstring{ workspace.name }, agent_dock::DockHeaderIcon::Folder, workspace.pinned);
            if (id == _dockActiveWorkspace)
                header.Children().GetAt(1).as<TextBlock>().FontWeight(Windows::UI::Text::FontWeights::SemiBold());
            Automation::AutomationProperties::SetName(header, hstring{ workspace.name + (workspace.pinned ? L"，已置顶" : L"") });
            ToolTipService::SetToolTip(header, box_value(hstring{ workspace.path }));
            // 懒加载项目右键菜单，避免每次 _RefreshDock() 急切构造全部子菜单与 SVG 图标。
            header.ContextRequested([weak = get_weak(), id](auto&& sender, auto&& args) {
                if (const auto page = weak.get())
                {
                    page->_DockMetadataMenu(id, {}).ShowAt(sender.template as<FrameworkElement>());
                    args.Handled(true);
                }
            });
            header.Background(Windows::UI::Xaml::Media::SolidColorBrush{ Windows::UI::Colors::Transparent() });
            header.PointerPressed([weak = get_weak(), id, pinned = workspace.pinned](auto&& sender, const Input::PointerRoutedEventArgs& args) {
                const auto self = weak.get();
                if (!self || self->_dockProjectDrag || args.Pointer().PointerDeviceType() != Windows::Devices::Input::PointerDeviceType::Mouse) return;
                const auto row = sender.template as<Grid>();
                auto source = args.OriginalSource().try_as<DependencyObject>();
                while (source && source != row)
                {
                    if (source.try_as<Controls::Primitives::ButtonBase>()) return;
                    source = Media::VisualTreeHelper::GetParent(source);
                }
                const auto tree = get_self<implementation::DockSidebar>(self->DockNavigation())->AgentTree();
                const auto point = args.GetCurrentPoint(tree);
                if (!point.Properties().IsLeftButtonPressed() || !tree.CapturePointer(args.Pointer())) return;
                self->_dockProjectDrag = ProjectDrag{ args.Pointer(), point.Position(), id, pinned };
                args.Handled(true);
            });
            ColumnDefinition action;
            action.Width(GridLengthHelper::FromPixels(28));
            header.ColumnDefinitions().Append(action);
            Button create;
            create.Width(28);
            create.Height(28);
            create.MinWidth(28);
            create.MinHeight(28);
            create.Padding({ 0, 0, 0, 0 });
            create.BorderThickness({ 0, 0, 0, 0 });
            create.Background(Windows::UI::Xaml::Media::SolidColorBrush{ Windows::UI::Colors::Transparent() });
            create.CornerRadius({ 4, 4, 4, 4 });
            create.HorizontalContentAlignment(HorizontalAlignment::Center);
            create.VerticalContentAlignment(VerticalAlignment::Center);
            create.VerticalAlignment(VerticalAlignment::Center);
            create.Content(agent_dock::CreateDockEditIcon());
            ToolTipService::SetToolTip(create, box_value(L"新建会话"));
            Automation::AutomationProperties::SetName(create, hstring{ workspace.name + L"，新建会话" });
            Automation::AutomationProperties::SetAutomationId(create, L"DockProjectNewSession");
            Grid::SetColumn(create, 2);
            create.Opacity(0);
            create.IsHitTestVisible(false);
            header.PointerEntered([create](auto&&, auto&&) { create.Opacity(1); create.IsHitTestVisible(true); });
            header.PointerExited([create](auto&&, auto&&) {
                if (create.FocusState() == FocusState::Unfocused) create.Opacity(0);
                create.IsHitTestVisible(false);
            });
            create.GotFocus([](auto&& sender, auto&&) { sender.template as<Button>().Opacity(1); });
            create.LostFocus([](auto&& sender, auto&&) {
                const auto button = sender.template as<Button>();
                if (!button.IsHitTestVisible()) button.Opacity(0);
            });
            create.Click([weak = get_weak(), id](auto&& sender, auto&&) {
                if (const auto page = weak.get())
                {
                    page->_dockMenuWorkspace = id;
                    get_self<implementation::DockSidebar>(page->DockNavigation())->AddSessionMenu().ShowAt(sender.template as<Button>());
                }
            });
            header.Children().Append(create);
            _dockProjectRowCache[prefix] = { projectSig, header };
        }
        node.Content(header);
        node.HasUnrealizedChildren(!visible);
        node.IsExpanded(visible);
        _dockSidebarPresenter.Stage(prefix, node);
        _dockAgentNodes.emplace_back(node, id);
        if (!visible) return node;

        const auto limit = sidebar->SessionPreviewLimit();
        const auto all = _dockExpandedSessionLists.contains(id);
        const auto selected = _dockWorkbenchSnapshot.selectedSession;
        const auto current = _dockPendingSession ? _dockPendingSession->context.target.appSessionId :
                             selected ? selected->appSessionId : std::wstring{};
        const auto list = agent_dock::ProjectSessions(workspace, limit, current);
        for (const auto& row : list.rows)
        {
            const auto& session = *row.session;
            if (!all && node.Children().Size() >= limit && !session.pinOrder && !row.Active() && session.key.appSessionId != current) continue;
            Node child;
            const auto sessionRowKey = prefix + L"/" + session.key.agentId + L"/" + session.key.appSessionId;
            _dockVisitedRowKeys.insert(sessionRowKey);
            const bool busy = _DockIsSessionBusy(session);
            const bool showClose = session.status.phase == agent_dock::InstancePhase::Running ||
                                   session.status.phase == agent_dock::InstancePhase::Opening ||
                                   session.status.phase == agent_dock::InstancePhase::Closing;
            const bool closeEnabled = session.status.phase != agent_dock::InstancePhase::Closing;
            const agent_dock::SessionRowSignature sessionSig{
                session.key.appSessionId,
                session.key.agentId,
                session.name,
                workspace.path,
                static_cast<int32_t>(row.kind),
                session.pinOrder != 0,
                showClose,
                closeEnabled
            };

            UserControl label{ nullptr };
            if (auto cached = _dockSessionRowCache.find(sessionRowKey);
                cached != _dockSessionRowCache.end() && cached->second.signature == sessionSig && cached->second.control)
            {
                label = cached->second.control;
                if (cached->second.badge.get())
                {
                    _dockSessionLoadingBadges[session.key.appSessionId] = cached->second.badge;
                }
                if (cached->second.lastBusy != busy)
                {
                    cached->second.lastBusy = busy;
                    _DockApplySessionBusyBadge(session.key.appSessionId, busy);
                    const auto description = std::wstring{ agent_dock::DockAgentName(row.kind) } + L" · " + session.name +
                                             (session.pinOrder ? L"，已置顶" : L"") + (busy ? L"（工作中）" : L"");
                    Automation::AutomationProperties::SetName(label, hstring{ description });
                    ToolTipService::SetToolTip(label, box_value(hstring{ description + L"\n" + workspace.path }));
                }
            }
            else
            {
                label = _DockTabLabel(hstring{ session.name }, nullptr, L"", false).as<UserControl>();
                const auto icon = agent_dock::CreateDockRecentSessionAgentIcon(row.kind);
                if (session.pinOrder) agent_dock::AppendDockPin(icon, false);
                agent_dock::SetDockSessionHeader(label, session, _dockSidebarPresenter.IconHost, [weak = get_weak(), key = session.key] {
                    if (const auto page = weak.get())
                        page->_DockSubmit({ agent_dock::SessionAction::Close, { {}, key, 0 } });
                }, icon, busy);
                winrt::weak_ref<FrameworkElement> badgeWeak;
                if (const auto grid = label.Content().try_as<Grid>())
                    if (const auto left = grid.Children().Size() ? grid.Children().GetAt(0).try_as<StackPanel>() : nullptr; left && left.Children().Size())
                        if (const auto slot = left.Children().GetAt(0).try_as<Grid>(); slot && slot.Children().Size())
                        {
                            badgeWeak = make_weak(slot.Children().GetAt(0).as<FrameworkElement>());
                            _dockSessionLoadingBadges[session.key.appSessionId] = badgeWeak;
                        }
                const auto description = std::wstring{ agent_dock::DockAgentName(row.kind) } + L" · " + session.name +
                                         (session.pinOrder ? L"，已置顶" : L"") + (busy ? L"（工作中）" : L"");
                Automation::AutomationProperties::SetName(label, hstring{ description });
                ToolTipService::SetToolTip(label, box_value(hstring{ description + L"\n" + workspace.path }));
                label.ContextRequested([weak = get_weak(), key = session.key](auto&& sender, auto&& args) {
                    if (const auto page = weak.get())
                    {
                        page->_DockMetadataMenu(key.workspaceId, key.appSessionId).ShowAt(sender.template as<FrameworkElement>());
                        args.Handled(true);
                    }
                });
                _dockSessionRowCache[sessionRowKey] = DockCachedSessionRow{ sessionSig, label, badgeWeak, busy };
            }
            child.Content(label);
            node.Children().Append(child);
            _dockSessionNodes.emplace_back(child, session.key.appSessionId);
            _dockRecentSessionNodes.emplace_back(child, session.key);
            _dockSidebarPresenter.Stage(sessionRowKey, child);
        }
        if (list.hidden)
        {
            Node more;
            const auto expandKey = prefix + L"/expand";
            _dockVisitedRowKeys.insert(expandKey);
            const agent_dock::ExpandButtonSignature expandSig{ id, all, list.hidden };
            Button button{ nullptr };
            if (const auto cached = _dockExpandRowCache.find(expandKey);
                cached != _dockExpandRowCache.end() && cached->second.first == expandSig && cached->second.second)
            {
                button = cached->second.second;
            }
            else
            {
                button = agent_dock::CreateDockExpandSessionsButton(all, list.hidden);
                button.Click([weak = get_weak(), id, all](auto&&, auto&&) {
                    if (const auto page = weak.get())
                    {
                        if (all) page->_dockExpandedSessionLists.erase(id);
                        else page->_dockExpandedSessionLists.insert(id);
                        page->_QueueDockRefresh();
                    }
                });
                _dockExpandRowCache[expandKey] = { expandSig, button };
            }
            more.Content(button);
            node.Children().Append(more);
            _dockSidebarPresenter.Stage(expandKey, more);
        }
        if (list.rows.empty())
        {
            Node empty;
            TextBlock hint;
            hint.Text(L"暂无会话");
            hint.Opacity(0.65);
            empty.Content(hint);
            node.Children().Append(empty);
            _dockSidebarPresenter.Stage(prefix + L"/empty", empty);
        }
        return node;
    }

    // 刷新登记快照，使用递归保护避免程序选择再次触发刷新。
    void TerminalPage::_RefreshDock()
    {
        const auto snapshot = _DockSnapshot();
        if (!snapshot || _dockRefreshing)
        {
            return;
        }
        _dockRefreshing = true;
        const auto cleanup = wil::scope_exit([&] { _dockRefreshing = false; });
        if (_dockPendingSession && _dockPendingSession->context.target.appSessionId.empty())
            for (const auto& workspace : _dockWorkbenchSnapshot.workspaces)
                for (const auto& agent : workspace.agents)
                    for (const auto& session : agent.sessions)
                        if (session.openingOperationId == _dockPendingSession->context.operationId)
                            _dockPendingSession->context.target = session.key;
        _RefreshDockHome(DockHome().Visibility() == Windows::UI::Xaml::Visibility::Visible);
        const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
        const bool ready = _dockWorkbenchSnapshot.modelPhase == agent_dock::WorkbenchModelPhase::Ready;
        sidebar->AddWorkspaceButton().IsEnabled(ready);
        sidebar->AgentTree().IsEnabled(ready);
        if (!ready) {
            sidebar->StatusText().Text(_dockWorkbenchSnapshot.modelError ? hstring{_dockWorkbenchSnapshot.modelError->message} : L"正在加载项目…");
            return;
        }
        _dockSidebarPresenter.Begin();
        _dockSessionLoadingBadges.clear();
        _dockVisitedRowKeys.clear();
        std::vector<agent_dock::DockSidebarPresenter::Node> roots;
        _dockActiveWorkspace = _dockWorkbenchSnapshot.selectedWorkspaceId;
        _DockClearTitleSubscriptions();

        _dockSessionNodes.clear();
        _dockRecentSessionNodes.clear();
        _dockAgentNodes.clear();
        _dockNativeNodes.clear();
        const auto workspaces = snapshot->Workspaces();
        if (_dockActiveWorkspace.empty() && !workspaces.empty())
        {
            _dockActiveWorkspace = workspaces.front().id;
        }
        bool activeFound = false;
        sidebar->StatusText().Text(L"");
        for (const auto& workspace : _dockWorkbenchSnapshot.workspaces)
        {
            const bool active = workspace.id == _dockActiveWorkspace;
            if (active)
            {
                activeFound = true;
                sidebar->ExtensionProject = workspace.path;
            }
            const auto saved = sidebar->ProjectExpansion.find(workspace.id);
            const auto expanded = _dockProjectExpansion.try_emplace(workspace.id,
                saved != sidebar->ProjectExpansion.end() ? saved->second : active).first->second;
            roots.push_back(_DockProjectNode(workspace, expanded));
        }
        if (!activeFound) sidebar->ExtensionProject.clear();
        sidebar->NewTerminalButton().IsEnabled(activeFound);
        Microsoft::UI::Xaml::Controls::TreeViewNode others;
        others.Content(agent_dock::CreateDockFolderHeader(L"终端", agent_dock::DockHeaderIcon::Terminal));
        others.IsExpanded(true);
        Microsoft::UI::Xaml::Controls::TreeViewNode ssh;
        ssh.Content(agent_dock::CreateDockFolderHeader(L"SSH", agent_dock::DockHeaderIcon::Terminal));
        ssh.IsExpanded(true);
        for (const auto& tab : _tabs)
        {
            bool agentTab = false;
            bool sshTab = false;
            if (const auto impl = _GetTabImpl(tab); impl && impl->GetRootPane())
                impl->GetRootPane()->WalkTree([&](const auto& pane) {
                    if (const auto control = pane->GetTerminalControl())
                    {
                        if (_dockHostInstances.contains(control.ContentId())) agentTab = true;
                        if (!sshTab) sshTab = agent_dock::ssh::IsSshCommandline(control.Settings().Commandline());
                    }
                });
            if (agentTab) continue;
            Microsoft::UI::Xaml::Controls::TreeViewNode node;
            node.Content(_DockTabLabel(tab.Title(), tab));
            (sshTab ? ssh : others).Children().Append(node);
            _dockNativeNodes.emplace_back(node, tab);
            _dockSidebarPresenter.Stage(L"native/" + std::to_wstring(reinterpret_cast<uintptr_t>(get_abi(tab))), node);
        }
        if (others.Children().Size()) roots.push_back(others);
        if (ssh.Children().Size()) roots.push_back(ssh);
        _dockSidebarPresenter.Stage(L"window/terminal", others);
        _dockSidebarPresenter.Stage(L"window/ssh", ssh);
        _dockSidebarPresenter.Render(sidebar->AgentTree(), roots);
        std::erase_if(_dockProjectRowCache, [&](const auto& entry) { return !_dockVisitedRowKeys.contains(entry.first); });
        std::erase_if(_dockSessionRowCache, [&](const auto& entry) { return !_dockVisitedRowKeys.contains(entry.first); });
        std::erase_if(_dockExpandRowCache, [&](const auto& entry) { return !_dockVisitedRowKeys.contains(entry.first); });
        for (auto& entry : _dockAgentNodes) entry.first = _dockSidebarPresenter.Resolve(entry.first);
        for (auto& entry : _dockSessionNodes) entry.first = _dockSidebarPresenter.Resolve(entry.first);
        for (auto& entry : _dockRecentSessionNodes) entry.first = _dockSidebarPresenter.Resolve(entry.first);
        for (auto& entry : _dockNativeNodes) entry.first = _dockSidebarPresenter.Resolve(entry.first);
        if (_tabView) _DockPaintSelectedTab(_GetFocusedTab());
        _DockSyncRemoteSessions();
        _DockSyncSessionActivity();
        _DockRefreshGitBranch();

    }

    // 将当前原生标签投影为树选择，不调用 FocusTab 或改变终端焦点。
    // Args: tab: 当前标签（可空）；followWorkspace: 原生选择事件；forceWorkspace: 显式揭示所在项目。
    // Returns: 无。
    // Raises: 不抛出；视图错误仅记录日志。
    bool TerminalPage::_DockRevealNavigationHeader(const winrt::TerminalApp::Tab& tab) noexcept
    {
        try
        {
            _DockSyncSelectedTab(tab, true, true);
            const auto tree = get_self<implementation::DockSidebar>(DockNavigation())->AgentTree();
            const auto node = _dockSidebarPresenter.SelectedNode();
            if (!node) return false;
            for (auto parent = node.Parent(); parent; parent = parent.Parent()) parent.IsExpanded(true);
            if (const auto header = node.Content().try_as<winrt::TerminalApp::TabHeaderControl>())
            {
                if (const auto impl = _GetTabImpl(tab)) impl->NavigationHeader(header);
                header.StartBringIntoView();
                Dispatcher().RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal, [weak = make_weak(header)] {
                    if (const auto visible = weak.get()) visible.StartBringIntoView();
                });
                return true;
            }
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
        return false;
    }

    void TerminalPage::_DockPaintSelectedTab(const winrt::TerminalApp::Tab& tab)
    {
        auto refreshBranch = wil::scope_exit([this] { _DockRefreshGitBranch(); });
        Microsoft::UI::Xaml::Controls::TreeViewNode selected{nullptr};
        if (_dockPendingSession)
        {
            for (const auto& [node, key] : _dockRecentSessionNodes)
                if (key.appSessionId == _dockPendingSession->context.target.appSessionId) { selected = node; break; }
            _dockSidebarPresenter.Select(selected);
            return;
        }
        if (_dockWorkbenchSnapshot.selectedSession)
        {
            const auto& expected = *_dockWorkbenchSnapshot.selectedSession;
            for (const auto& project : _dockWorkbenchSnapshot.workspaces)
                for (const auto& agent : project.agents)
                    for (const auto& session : agent.sessions)
                        if (session.key.appSessionId == expected.appSessionId && !session.instance)
                            for (const auto& [node, id] : _dockSessionNodes)
                                if (id == expected.appSessionId)
                                {
                                    _dockSidebarPresenter.Select(node);
                                    return;
                                }
        }
        // 普通终端优先于仍在异步交付的 Agent 选择，刷新不发 Focus/Activate。
        for (const auto& [node, native] : _dockNativeNodes)
            if (native == tab) { selected = node; break; }
        if (!selected)
        {
            const auto impl = _GetTabImpl(tab);
            const auto pane = impl ? impl->GetActivePane() : nullptr;
            const auto control = pane ? pane->GetTerminalControl() : Microsoft::Terminal::Control::TermControl{nullptr};
            if (control && _dockHostInstances.contains(control.ContentId()))
            {
                const auto& actual = _dockHostInstances.at(control.ContentId());
                // 仅在已展开的项目中定位当前终端。
                for (const auto& [node, key] : _dockRecentSessionNodes)
                    if (key.appSessionId == actual.id) { selected = node; break; }
                if (!selected && _dockWorkbenchSnapshot.selectedSession)
                {
                    const auto& expected = *_dockWorkbenchSnapshot.selectedSession;
                    bool matches = false;
                    for (const auto& project : _dockWorkbenchSnapshot.workspaces)
                        for (const auto& agent : project.agents)
                            for (const auto& session : agent.sessions)
                                if (session.key.appSessionId == expected.appSessionId && session.instance &&
                                    session.instance->id == actual.id && session.instance->generation == actual.generation) matches = true;
                    if (matches)
                        for (const auto& [node, id] : _dockSessionNodes)
                            if (id == expected.appSessionId) { selected = node; break; }
                }
            }
        }
        _dockSidebarPresenter.Select(selected);
        if (selected)
            if (const auto header = selected.Content().try_as<winrt::TerminalApp::TabHeaderControl>())
                if (const auto impl = _GetTabImpl(tab)) impl->NavigationHeader(header);
    }

    void TerminalPage::_DockSyncSelectedTab(const winrt::TerminalApp::Tab& tab, bool followWorkspace, bool forceWorkspace) noexcept
    {
        (void)followWorkspace;
        (void)forceWorkspace;
        if (_dockHostOpening) return;
        try
        {
            if (const auto host = _dockTerminalHost.lock())
            {
                const auto impl = _GetTabImpl(tab);
                const auto pane = impl ? impl->GetActivePane() : nullptr;
                const auto control = pane ? pane->GetTerminalControl() : Microsoft::Terminal::Control::TermControl{nullptr};
                if (control && _dockHostInstances.contains(control.ContentId()))
                    host->ObserveFocused(_dockHostInstances.at(control.ContentId()), _WindowProperties.WindowId());
                else host->ObserveFocusCleared(_WindowProperties.WindowId());
            }
            _DockPaintSelectedTab(tab);
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }

    // 排队刷新失败仅记录日志，不能从关闭清理器抛出异常。
    // Raises: 不抛出；调度和视图错误不阻断原生标签操作。
    void TerminalPage::_QueueDockRefresh() noexcept
    {
        try
        {
            Dispatcher().RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal, [weak = get_weak()] {
                try { if (const auto self = weak.get()) self->_RefreshDock(); }
                catch (...) { LOG_CAUGHT_EXCEPTION(); }
            });
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }

    // 为原生传输协议补充只在本进程登记的随机凭证。
    // Args: data: 拖动数据；tab: 本窗口标签。Returns: 无。Raises: WinRT 错误。
    void TerminalPage::_DockBeginDrag(const Windows::ApplicationModel::DataTransfer::DataPackage& data, const winrt::TerminalApp::Tab& tab)
    {
        GUID token{};
        check_hresult(CoCreateGuid(&token));
        const auto id = _WindowProperties.WindowId();
        {
            std::lock_guard lock{ dockDragMutex };
            dockDragTickets.insert_or_assign(id, DockDragTicket{ winrt::guid{ token } });
        }
        _stashed.draggedTab = _GetTabImpl(tab);
        data.Properties().Insert(L"windowId", box_value(id));
        data.Properties().Insert(L"pid", box_value<uint32_t>(GetCurrentProcessId()));
        data.Properties().Insert(L"agentDockDrag", box_value(winrt::guid{ token }));
        data.RequestedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Move);
    }

    // 验证活跃随机凭证，拒绝外进程、伪造类型和已消费的数据包。
    // Args: data: 数据视图；request: 消费凭证。Returns: 来源窗口或空。Raises: 不抛出。
    std::optional<uint64_t> TerminalPage::_DockValidateDrag(const Windows::ApplicationModel::DataTransfer::DataPackageView& data, bool request) noexcept
    {
        try
        {
            if (!_tabDragDropEnabled()) return std::nullopt;
            const auto props = data.Properties();
            if (unbox_value<uint32_t>(props.Lookup(L"pid")) != GetCurrentProcessId()) return std::nullopt;
            const auto source = unbox_value<uint64_t>(props.Lookup(L"windowId"));
            const auto token = unbox_value<winrt::guid>(props.Lookup(L"agentDockDrag"));
            std::lock_guard lock{ dockDragMutex };
            const auto found = dockDragTickets.find(source);
            if (found == dockDragTickets.end() || found->second.token != token || found->second.requested) return std::nullopt;
            if (request) found->second.requested = true;
            return source;
        }
        catch (...) { return std::nullopt; }
    }

    // 完成侧栏拖动；异步接收请求由原生发送流程释放暂存标签。
    // Args: 无。Returns: 无。Raises: 不抛出。
    void TerminalPage::_DockCompleteDrag() noexcept
    {
        try
        {
            bool requested = false;
            {
                std::lock_guard lock{ dockDragMutex };
                const auto found = dockDragTickets.find(_WindowProperties.WindowId());
                if (found != dockDragTickets.end())
                {
                    requested = found->second.requested;
                    dockDragTickets.erase(found);
                }
            }
            if (!requested) _stashed.draggedTab = nullptr;
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }

    // 自定义放置同时更新两个标签集合，不再留下原生完成事件的待处理重排。
    // Args: from: 当前序号；to: 目标序号。Returns: 无。Raises: WinRT 错误。
    void TerminalPage::_DockMoveTab(uint32_t from, int32_t to)
    {
        const auto wasRearranging = _rearranging;
        const auto wasMoving = _dockMovingTab;
        const auto tab = _tabs.GetAt(from);
        {
            _rearranging = true;
            _dockMovingTab = true;
            const auto cleanup = wil::scope_exit([&] {
                _rearranging = wasRearranging;
                _dockMovingTab = wasMoving;
                _rearrangeFrom = std::nullopt;
                _rearrangeTo = std::nullopt;
            });
            _TryMoveTab(from, to);
            // 原地放置也必须同步选中项；原生移动帮助方法在序号不变时不设置选择。
            _tabView.SelectedItem(tab.TabViewItem());
        }
        // 集合修改期间抑制选择回调，两个集合一致后再更新内容与焦点。
        _UpdatedSelectedTab(tab);
    }

    // 接收侧栏放置，仅改变原生标签序号或调用原生跨窗口内容迁移。
    // Args: target: 放置元素；tab: 目标标签或末尾。Returns: 无。Raises: WinRT 错误。
    void TerminalPage::_DockDropTarget(const Windows::UI::Xaml::FrameworkElement& target, const winrt::TerminalApp::Tab& tab)
    {
        target.AllowDrop(true);
        target.DragOver([weak = get_weak()](auto&&, const Windows::UI::Xaml::DragEventArgs& args) {
            if (const auto self = weak.get())
            {
                if (self->_DockValidateDrag(args.DataView(), false))
                {
                    args.AcceptedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Move);
                    args.Handled(true);
                }
            }
        });
        target.Drop([weak = get_weak(), weakTab = tab ? make_weak(tab) : winrt::weak_ref<winrt::TerminalApp::Tab>{}, hasTab = !!tab](auto&&, const Windows::UI::Xaml::DragEventArgs& args) {
            try
            {
                const auto self = weak.get();
                if (!self) return;
                uint32_t index = self->_tabs.Size();
                if (hasTab)
                {
                    const auto live = weakTab.get();
                    if (!live || !self->_tabs.IndexOf(live, index)) return;
                }
                const auto source = self->_DockValidateDrag(args.DataView(), false);
                if (!source) return;
                if (*source == self->_WindowProperties.WindowId())
                {
                    uint32_t from{};
                    if (!self->_stashed.draggedTab || !self->_tabs.IndexOf(*self->_stashed.draggedTab, from)) return;
                    if (!self->_DockValidateDrag(args.DataView(), true)) return;
                    self->_DockMoveTab(from, gsl::narrow_cast<int32_t>(index));
                    self->_stashed.draggedTab = nullptr;
                    self->_QueueDockRefresh();
                }
                else
                {
                    if (!self->_DockValidateDrag(args.DataView(), true)) return;
                    const auto request = winrt::make_self<RequestReceiveContentArgs>(*source, self->_WindowProperties.WindowId(), index);
                    self->RequestReceiveContent.raise(*self, *request);
                }
                args.AcceptedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Move);
                args.Handled(true);
            }
            catch (...) { LOG_CAUGHT_EXCEPTION(); }
        });
    }

    // 标签仅持有原生 Tab 的弱引用，菜单继续调用既有关闭、复制和移动动作。
    // Args: title: 显示名称；tab: 活标签或历史记录的空引用；state: 来源会话状态。
    // Returns: 带可访问名称的菜单锚点。
    // Raises: Windows Runtime 或资源分配错误。
    Windows::UI::Xaml::FrameworkElement TerminalPage::_DockTabLabel(const hstring& title, const winrt::TerminalApp::Tab& tab, const hstring& state, bool followTabTitle)
    {
        Windows::UI::Xaml::FrameworkElement label{ nullptr };
        winrt::TerminalApp::TabHeaderControl header{ nullptr };
        if (tab)
        {
            header = winrt::TerminalApp::TabHeaderControl{};
            header.NavigationMode(true);
            header.Title(followTabTitle ? tab.Title() : title);
            header.NavigationState(state);
            header.HorizontalAlignment(Windows::UI::Xaml::HorizontalAlignment::Stretch);
            header.RenamerMaxWidth(125);
            if (tab.TabViewItem().IconSource())
                header.NavigationIcon(Microsoft::Terminal::UI::IconPathConverter::IconWUX(tab.Icon()));
            header.TabStatus(tab.TabStatus());
            if (const auto impl = _GetTabImpl(tab))
            {
                impl->NavigationHeader(header);
                impl->RevealNavigationHeader = [weak = get_weak(), weakTab = make_weak(tab)] {
                    if (const auto self = weak.get())
                        if (const auto live = weakTab.get()) return self->_DockRevealNavigationHeader(live);
                    return false;
                };
            }
            label = header;
        }
        else
        {
            header=winrt::TerminalApp::TabHeaderControl{};
            header.NavigationMode(true);
            header.Title(title);
            header.TabStatus(winrt::TerminalApp::TerminalTabStatus{});
            header.HorizontalAlignment(Windows::UI::Xaml::HorizontalAlignment::Stretch);
            label=header;
        }
        // 侧栏标题保持单行；状态由前导图标和工具提示表达，避免额外状态行挤占列表。
        const auto headerGrid = header.Content().as<Windows::UI::Xaml::Controls::Grid>();
        headerGrid.Children().GetAt(headerGrid.Children().Size() - 1).as<Windows::UI::Xaml::Controls::TextBlock>().Visibility(Windows::UI::Xaml::Visibility::Collapsed);
        if (followTabTitle)
        {
        // 侧栏前导槽固定 24 DIP，原生状态在标题尾部顺排且保留绑定和可访问对象。
        const auto nativeLeading = headerGrid.Children().GetAt(0).as<Windows::UI::Xaml::Controls::StackPanel>();
        Windows::UI::Xaml::Controls::Grid leading;
        leading.Width(24); leading.Height(24);
        header.BorderThickness({2,0,0,0});
        const auto navigation = nativeLeading.Children().GetAt(0).as<Windows::UI::Xaml::Controls::StackPanel>();
        const auto profile = navigation.Children().GetAt(1).as<Windows::UI::Xaml::Controls::ContentControl>();
        profile.Width(12); profile.Height(12); profile.Margin({3,0,0,0});
        navigation.Children().GetAt(0).as<Windows::UI::Xaml::FrameworkElement>().Margin({0,0,0,0});
        navigation.VerticalAlignment(Windows::UI::Xaml::VerticalAlignment::Center);
        Windows::UI::Xaml::Controls::ColumnDefinition indicatorsColumn;
        indicatorsColumn.Width(Windows::UI::Xaml::GridLengthHelper::Auto());
        headerGrid.ColumnDefinitions().Append(indicatorsColumn);
        Windows::UI::Xaml::Controls::StackPanel indicators;
        indicators.Orientation(Windows::UI::Xaml::Controls::Orientation::Horizontal);
        indicators.VerticalAlignment(Windows::UI::Xaml::VerticalAlignment::Center);
        Windows::UI::Xaml::Controls::Grid::SetColumn(indicators, 2);
        while (nativeLeading.Children().Size())
        {
            const auto indicator = nativeLeading.Children().GetAt(0).as<Windows::UI::Xaml::FrameworkElement>();
            nativeLeading.Children().RemoveAt(0);
            if (indicator != navigation)
            {
                indicator.Margin({2,0,0,0});
                indicators.Children().Append(indicator);
            }
            else leading.Children().Append(indicator);
        }
        headerGrid.Children().RemoveAt(0);
        headerGrid.Children().InsertAt(0, leading);
        headerGrid.Children().Append(indicators);
        // 无个人图标的普通终端不占前导槽；图标更新仍复用原生通知。
        const auto updateLeading = [weakHeader=make_weak(header),weakLeading=make_weak(leading),weakNavigation=make_weak(navigation)] {
            if(const auto current=weakHeader.get())
                if(const auto slot=weakLeading.get())
                    if(const auto icons=weakNavigation.get())
                    {
                        const bool hasIcon=static_cast<bool>(current.NavigationIcon());
                        slot.Width(hasIcon?24:0);
                        icons.Visibility(hasIcon?Windows::UI::Xaml::Visibility::Visible:Windows::UI::Xaml::Visibility::Collapsed);
                    }
        };
        updateLeading();
        header.PropertyChanged([updateLeading](auto&&,const Windows::UI::Xaml::Data::PropertyChangedEventArgs& args){if(args.PropertyName()==L"NavigationIcon")updateLeading();});

        }
        header.Height(24);
        const auto displayTitle = tab ? tab.Title() : title;
        Windows::UI::Xaml::Automation::AutomationProperties::SetName(label, displayTitle);
        if (tab)
        {
            if (followTabTitle)
            {
                using namespace Windows::UI::Xaml;
                // 标题行可拖拽，直接处理点按，整行空白区域也可命中。
                header.Background(Media::SolidColorBrush{ Windows::UI::Colors::Transparent() });
                header.Tapped([weak = get_weak(), weakTab = make_weak(tab)](const IInspectable& sender, const Input::TappedRoutedEventArgs& args) {
                    if (sender.as<winrt::TerminalApp::TabHeaderControl>().InRename()) return;
                    if (const auto self = weak.get())
                        if (const auto live = weakTab.get(); live && self->FocusTab(live))
                            args.Handled(true);
                });
            }
            label.CanDrag(true);
            _DockDropTarget(label, tab);
            label.DragStarting([weak = get_weak(), weakTab = make_weak(tab)](auto&&, const Windows::UI::Xaml::DragStartingEventArgs& args) {
                try
                {
                    if (const auto self = weak.get())
                    {
                        if (const auto live = weakTab.get())
                        {
                            uint32_t index{};
                            if (self->_tabDragDropEnabled() && self->_tabs.IndexOf(live, index))
                            {
                                self->_DockBeginDrag(args.Data(), live);
                                return;
                            }
                        }
                    }
                }
                catch (...) { LOG_CAUGHT_EXCEPTION(); }
                args.Cancel(true);
            });
            label.DropCompleted([weak = get_weak()](auto&&, auto&&) {
                if (const auto self = weak.get()) self->_DockCompleteDrag();
            });
            const auto token = tab.PropertyChanged([weakLabel = make_weak(label), weakTab = make_weak(tab), followTabTitle](auto&&, const Windows::UI::Xaml::Data::PropertyChangedEventArgs& args) {
                try
                {
                    if (!args.PropertyName().empty() && args.PropertyName() != L"Title" && args.PropertyName() != L"Icon") return;
                    if (const auto target = weakLabel.get())
                    {
                        if (const auto live = weakTab.get())
                        {
                            const auto currentTitle = live.Title();
                            const auto nativeHeader = target.as<winrt::TerminalApp::TabHeaderControl>();
                            if (followTabTitle) nativeHeader.Title(currentTitle);
                            if (followTabTitle) if (const auto impl = _GetTabImpl(live))
                                nativeHeader.NavigationIcon(impl->NavigationIcon());
                            else
                                nativeHeader.NavigationIcon(live.TabViewItem().IconSource() ? Microsoft::Terminal::UI::IconPathConverter::IconWUX(live.Icon()) : nullptr);
                            if (followTabTitle) Windows::UI::Xaml::Automation::AutomationProperties::SetName(target, nativeHeader.Title());
                        }
                    }
                }
                catch (...) { LOG_CAUGHT_EXCEPTION(); }
            });
            try { _dockTitleTokens.emplace_back(make_weak(tab), token); }
            catch (...) { tab.PropertyChanged(token); throw; }
            label.ContextRequested([weak = get_weak(), weakTab = make_weak(tab)](auto&& sender, auto&& args) {
                if (const auto self = weak.get())
                {
                    if (const auto live = weakTab.get())
                    {
                        uint32_t index{};
                        if (self->_tabs.IndexOf(live, index))
                        {
                            const auto anchor = sender.template as<Windows::UI::Xaml::FrameworkElement>();
                            if (const auto impl = self->_GetTabImpl(live))
                                impl->NavigationHeader(anchor.as<winrt::TerminalApp::TabHeaderControl>());
                            if (const auto menu = live.TabViewItem().ContextFlyout())
                            {
                                menu.ShowAt(sender.template as<Windows::UI::Xaml::FrameworkElement>());
                                args.Handled(true);
                            }
                        }
                    }
                }
            });
        }
        return label;
    }

    // 撤销全部或指定标签的标题订阅，各项失败独立记录。
    // Args: tab: 待移除标签；空值表示全部订阅。
    // Returns: 无。
    // Raises: 不抛出；失效对象及 COM 错误仅记录日志。
    void TerminalPage::_DockClearTitleSubscriptions(const winrt::TerminalApp::Tab& tab) noexcept
    {
        std::erase_if(_dockTitleTokens, [&](const auto& entry) {
            try
            {
                const auto live = entry.first.get();
                if (tab && live && get_abi(live) != get_abi(tab)) return false;
                if (live) live.PropertyChanged(entry.second);
            }
            catch (...) { LOG_CAUGHT_EXCEPTION(); }
            return true;
        });
    }
    // 获取一致的登记快照，调用方可在不持锁时显示界面。
    // Args: 无。Returns: 登记快照；未初始化时为空。Raises: 内存分配错误。
    std::shared_ptr<const agent_dock::DockReadView> TerminalPage::_DockSnapshot() const
    {
        return std::make_shared<const agent_dock::DockReadView>(_dockWorkbenchSnapshot);
    }

    // 将实际内容身份投影回窗口标签，迁移不创建新进程。
    // Args: 无。Returns: 无。Raises: 不抛出。
    void TerminalPage::_DockRebindTabs() noexcept
    {
        if (_dockHostOpening) return;
        try
        {
            for (const auto& tab : _tabs)
            {
                const auto impl = _GetTabImpl(tab);
                if (!impl || !impl->GetRootPane()) continue;
                impl->GetRootPane()->WalkTree([&](const auto& pane) {
                    if (const auto control = pane->GetTerminalControl())
                    {
                        const auto id = control.ContentId();
                        if (_dockHostRollbackContent == id || _dockHostInstances.contains(id)) return;
                        if (const auto router = _dockTerminalRouter.lock())
                        {
                            if (const auto incoming = router->PendingFor(id, WindowProperties().WindowId()))
                            {
                                if (pane->IsConnectionClosed())
                                {
                                    if (const auto host = _dockTerminalHost.lock()) host->Exited(incoming->instance);
                                    router->OwnedClosed(incoming->instance);
                                    router->AttachFailed(id, WindowProperties().WindowId());
                                    return;
                                }
                                agent_dock::DockPageTerminalOwnership::Attach(id, _dockHostTabs, _dockHostInstances, _dockHostPurposes,
                                    tab, incoming->instance, incoming->purpose);
                                if (_dockHostPurposes.at(id) == agent_dock::TerminalPurpose::AgentSession) _DockAttachResumeControl(control);
                                if (!router->AttachConfirmed(id, WindowProperties().WindowId()))
                                    agent_dock::DockPageTerminalOwnership::Erase(id, _dockHostTabs, _dockHostInstances, _dockHostPurposes);
                                return;
                            }
                        }

                    }
                });

            }
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }


    // 确认关闭后、销毁内容前记录精确关闭树，保存失败不阻断原生关闭。
    // Args: pane: 即将关闭的面板树。Returns: 无。Raises: 不抛出。
    void TerminalPage::_DockClosePane(const std::shared_ptr<Pane>& pane) noexcept
    {
        if (!pane) return;
        try
        {
            const auto router = _dockTerminalRouter.lock();
            pane->WalkTree([&](const auto& node) {
                if (const auto control = node->GetTerminalControl())
                    if (!router || !router->IsTransferring(control.ContentId())) agent_dock::DockManagedContents::Erase(control.ContentId());
            });
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }


    // 累计全部内容状态，任一面板退出不会提前结束会话。
    // Args: contentId: 内容身份；closed: 真实关闭状态。Returns: 无。Raises: 不抛出。
    void TerminalPage::_DockContentState(uint64_t contentId, bool closed) noexcept
    {
        if (closed) _DockBotExited(contentId);
        if (const auto entry = _dockHostInstances.find(contentId); entry != _dockHostInstances.end())
        {
            if (closed)
            {
                for (auto it = _dockRemoteOutputRevokers.begin(); it != _dockRemoteOutputRevokers.end();)
                {
                    if (it->second.contentId == contentId)
                        it = _dockRemoteOutputRevokers.erase(it);
                    else
                        ++it;
                }
                try
                {
                    if (const auto host = _dockTerminalHost.lock()) host->Exited(entry->second);
                    if (const auto router = _dockTerminalRouter.lock()) router->OwnedClosed(entry->second);
                }
                catch (...) { LOG_CAUGHT_EXCEPTION(); }
            }
            return;
        }
    }

    // 关闭内容记录；迁移仅释放本窗绑定并保留会话。
    // Args: tab: 移除的标签。Returns: 无。Raises: 不抛出。
    void TerminalPage::_DockForgetTab(const winrt::TerminalApp::Tab& tab) noexcept
    {
        agent_dock::DockPageTerminalOwnership::ForgetTab(tab, _dockHostTabs, _dockHostInstances, _dockHostPurposes, [&](uint64_t id) {
            _DockBotExited(id);
            try
            {
                const auto impl = _GetTabImpl(tab);
                const auto root = impl ? impl->GetRootPane() : nullptr;
                const auto router = _dockTerminalRouter.lock();
                if (root && root->IsConnectionClosed() && !(router && router->IsTransferring(id))) _DockContentState(id, true);
            }
            catch (...) { LOG_CAUGHT_EXCEPTION(); }
        });
        _DockClearTitleSubscriptions(tab);
        try
        {
            std::erase_if(_dockNativeNodes, [&](const auto& entry) { return get_abi(entry.second) == get_abi(tab); });
        }
        catch (...) { LOG_CAUGHT_EXCEPTION(); }
    }

    // 激活当前窗口仍存在的终端，历史记录仅显示退出提示。
    // Args: node: 用户调用的树节点。
    void TerminalPage::_DockSessionInvoked(const Microsoft::UI::Xaml::Controls::TreeViewNode& node)
    {
        if (_dockRefreshing) return;
        if (_dockHideRemote) _dockHideRemote();
        if (node && agent_dock::IsDockFolderHeader(node.Content()))
        {
            for (const auto& [projectNode, id] : _dockAgentNodes)
                if (projectNode == node)
                {
                    const bool expanded = !node.IsExpanded();
                    node.IsExpanded(expanded);
                    _dockProjectExpansion[id] = expanded;
                    get_self<implementation::DockSidebar>(DockNavigation())->SetProjectExpanded(id, expanded);
                    if (_dockWorkbench && id != _dockActiveWorkspace)
                        _dockWorkbench->SelectWorkspaceView(WindowProperties().WindowId(), id);
                    _QueueDockRefresh();
                    return;
                }
            agent_dock::DockSidebarPresenter::ToggleAgent(node);
            return;
        }
        for (const auto& [nativeNode, tab] : _dockNativeNodes)
            if (nativeNode == node) { _DockDismissSessionOpening(); FocusTab(tab); return; }
        for (const auto& [recent, key] : _dockRecentSessionNodes)
            if (recent == node)
            {
                if (_dockPendingSession && _dockPendingSession->context.target.appSessionId == key.appSessionId) return;
                _DockActivate(key);
                return;
            }
    }
}

namespace winrt::TerminalApp::implementation
{
    // 按当前窗口大小在主视觉树模态浮层中显示设置和预览，避开 Win11 XAML Islands 下 ContentDialog 丢失 WM_CHAR 的平台缺陷。
    // Args: 无。 Returns: 浮层异步完成。 Raises: 错误显示于侧栏。
    safe_void_coroutine TerminalPage::_DockShowSettings()
    {
        if (_dockSettingsOpen) co_return;
        const auto lifetime = get_strong();
        try
        {
            using namespace Windows::UI::Xaml;
            using namespace Windows::UI::Xaml::Controls;

            const auto rootGrid = Content().try_as<Controls::Grid>();
            const auto sidebar = get_self<implementation::DockSidebar>(DockNavigation());
            const auto root = DockNavigation().XamlRoot();
            const auto panel = sidebar->SettingsPanel();
            const auto dialog = sidebar->SettingsDialog();
            if (!rootGrid || !root || !panel || !dialog) co_return;

            const auto size = root.Size();
            const auto width = std::clamp(static_cast<double>(size.Width) * 0.72, 640.0, 1040.0);
            const auto height = std::clamp(static_cast<double>(size.Height) - 96.0, 420.0, 740.0);
            if (width <= 0 || height <= 0) co_return;

            panel.Width(std::max(0.0, width - 48.0));
            panel.Height(std::max(120.0, height - 116.0));
            if (dialog.Content() == panel)
            {
                dialog.Content(nullptr);
            }

            const auto overlay = Markup::XamlReader::Load(LR"(
                <Grid xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
                      xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
                      Background="#80000000"
                      HorizontalAlignment="Stretch"
                      VerticalAlignment="Stretch"
                      AutomationProperties.AutomationId="DockSettingsOverlay">
                    <Border x:Name="SettingsCard"
                            HorizontalAlignment="Center"
                            VerticalAlignment="Center"
                            Padding="24,20,24,20"
                            CornerRadius="8"
                            BorderThickness="1"
                            Background="{ThemeResource ApplicationPageBackgroundThemeBrush}"
                            BorderBrush="{ThemeResource SystemControlForegroundBaseLowBrush}"
                            AutomationProperties.AutomationId="DockSettingsDialog">
                        <Grid RowSpacing="14">
                            <Grid.RowDefinitions>
                                <RowDefinition Height="Auto" />
                                <RowDefinition Height="*" />
                                <RowDefinition Height="Auto" />
                            </Grid.RowDefinitions>
                            <TextBlock Grid.Row="0" Text="设置与工具" FontSize="20" FontWeight="SemiBold" />
                            <ContentPresenter x:Name="SettingsHost" Grid.Row="1" />
                            <Button x:Name="SettingsCloseButton"
                                    Grid.Row="2"
                                    Content="关闭"
                                    MinWidth="96"
                                    HorizontalAlignment="Right"
                                    AutomationProperties.AutomationId="DockSettingsCloseButton" />
                        </Grid>
                    </Border>
                </Grid>)").as<Controls::Grid>();
            Controls::Grid::SetColumnSpan(overlay, (std::max)(1, static_cast<int32_t>(rootGrid.ColumnDefinitions().Size())));
            Controls::Grid::SetRowSpan(overlay, (std::max)(1, static_cast<int32_t>(rootGrid.RowDefinitions().Size())));

            const auto card = overlay.FindName(L"SettingsCard").as<Controls::Border>();
            const auto settingsHost = overlay.FindName(L"SettingsHost").as<Controls::ContentPresenter>();
            const auto closeButton = overlay.FindName(L"SettingsCloseButton").as<Controls::Button>();
            card.Width(width);
            card.MaxHeight(height);
            card.RequestedTheme(dialog.RequestedTheme());
            settingsHost.Content(panel);

            struct SettingsWait
            {
                wil::unique_handle done{ CreateEventW(nullptr, TRUE, FALSE, nullptr) };
                std::atomic_bool completed{};
            };
            const auto wait = std::make_shared<SettingsWait>();
            THROW_LAST_ERROR_IF(!wait->done);
            const auto finish = [wait]() {
                if (!wait->completed.exchange(true))
                {
                    SetEvent(wait->done.get());
                }
            };
            closeButton.Click([finish](auto&&, auto&&) { finish(); });
            overlay.Tapped([](auto&&, const Input::TappedRoutedEventArgs& args) { args.Handled(true); });
            overlay.KeyDown([finish](auto&&, const Input::KeyRoutedEventArgs& args) {
                if (args.Key() == Windows::System::VirtualKey::Escape)
                {
                    args.Handled(true);
                    finish();
                }
            });

            const auto dispatcher = Dispatcher();
            _dockSettingsOpen = true;
            _dockCloseSettingsOverlay = finish;
            _dockSettingsOverlayCard = card;
            rootGrid.Children().Append(overlay);

            const auto cleanupOverlay = wil::scope_exit([this, rootGrid, overlay, settingsHost, dialog, panel] {
                _dockSettingsOpen = false;
                _dockCloseSettingsOverlay = nullptr;
                _dockSettingsOverlayCard = nullptr;
                try
                {
                    settingsHost.Content(nullptr);
                    dialog.Content(panel);
                }
                catch (...)
                {
                    LOG_CAUGHT_EXCEPTION();
                }
                uint32_t idx{};
                if (rootGrid.Children().IndexOf(overlay, idx))
                {
                    rootGrid.Children().RemoveAt(idx);
                }
                if (_dockOnSettingsClosed)
                {
                    try { _dockOnSettingsClosed(); }
                    catch (...) { LOG_CAUGHT_EXCEPTION(); }
                }
            });

            co_await winrt::resume_on_signal(wait->done.get());
            co_await wil::resume_foreground(dispatcher);
        }
        catch (...)
        {
            get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"设置界面不可用，请重试");
        }
    }

    // 显示原生聊天历史；服务请求全部位于工作线程。
    // Args: 无。Returns: 对话框异步完成。Raises: 错误显示于侧栏。
    safe_void_coroutine TerminalPage::_DockShowHistory()
    {
        const auto lifetime = get_strong();
        try
        {
            const auto presenter = _dialogPresenter.get();
            if (!presenter) co_return;
            std::vector<std::pair<std::string, std::wstring>> clients;
            if (const auto snapshot = _DockSnapshot())
                for (const auto& workspace : snapshot->Workspaces())
                    for (const auto& client : snapshot->Clients(workspace.id))
                        clients.emplace_back(to_string(hstring{ client.id }), workspace.name + L" / " + agent_dock::DockAgentName(client.kind));
            const auto view = agent_dock::history_ui::View::Create(to_string(hstring{ _dockActiveWorkspace }), clients,
                [weak = get_weak()](const auto& workspace, const auto& session) {
                    if (const auto self = weak.get()) return self->_DockLocateHistorySession(to_hstring(workspace), to_hstring(session));
                    return false;
                },[model=_DockSnapshot()](Json::Value& row){ agent_dock::history_ui::ApplyModelLabels(row,*model); });
            co_await presenter.ShowDialog(view->dialog);
            view->closed = true;
            ++view->generation;
        }
        catch (...) { get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"聊天历史界面不可用，请重试"); }
    }
    // 仅定位本窗口真实绑定及其窗格，不恢复或重新创建会话。
    // Args: workspace: 历史项目身份；session: 会话身份。 Returns: 是否定位成功。 Raises: 无。
    bool TerminalPage::_DockLocateHistorySession(const hstring& workspace, const hstring& session) noexcept
    {
        try {
            for (const auto& project : _dockWorkbenchSnapshot.workspaces)
                if (project.id == std::wstring{workspace})
                    for (const auto& agent : project.agents)
                        for (const auto& row : agent.sessions)
                            if (row.key.appSessionId == std::wstring{session} && row.status.phase == agent_dock::InstancePhase::Running) {
                                _DockActivate(row.key); return true;
                            }
        } catch (...) { LOG_CAUGHT_EXCEPTION(); }
        return false;
    }

}
namespace winrt::TerminalApp::implementation
{
    // 显示原生长期记忆管理；关闭后撤销已有能力，不启动新服务。
    // Args: 无。 Returns: 异步完成。 Raises: 错误显示于侧栏。
    safe_void_coroutine TerminalPage::_DockShowMemory()
    {
        const auto lifetime = get_strong();
        std::shared_ptr<agent_dock::memory_ui::View> view;
        try
        {
            const auto presenter = _dialogPresenter.get();
            if (!presenter || !_hostingHwnd) co_return;
            view = agent_dock::memory_ui::View::Create(to_string(hstring{_dockActiveWorkspace}), *_hostingHwnd);
            co_await presenter.ShowDialog(view->dialog);
        }
        catch (...) { get_self<implementation::DockSidebar>(DockNavigation())->StatusText().Text(L"记忆管理界面不可用，请重试"); }
        if (view) agent_dock::memory_ui::View::Close(view);
    }
}

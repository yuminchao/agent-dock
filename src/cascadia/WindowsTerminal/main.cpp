// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WindowEmperor.h"
#include "resource.h"
#include "../types/inc/User32Utils.hpp"
#include <WilErrorReporting.h>
#include "../TerminalApp/DockSshCredentials.h"

using namespace winrt;
using namespace winrt::Windows::UI;
using namespace winrt::Windows::UI::Composition;
using namespace winrt::Windows::UI::Xaml::Hosting;
using namespace winrt::Windows::Foundation::Numerics;

// Note: Generate GUID using TlgGuid.exe tool - seriously, it won't work if you
// just generate an arbitrary GUID
TRACELOGGING_DEFINE_PROVIDER(
    g_hWindowsTerminalProvider,
    "Microsoft.Windows.Terminal.Win32Host",
    // {56c06166-2e2e-5f4d-7ff3-74f4b78c87d6}
    (0x56c06166, 0x2e2e, 0x5f4d, 0x7f, 0xf3, 0x74, 0xf4, 0xb7, 0x8c, 0x87, 0xd6),
    TraceLoggingOptionMicrosoftTelemetry());

// !! BODGY !!
// Manually use the resources from TerminalApp as our resources.
// The WindowsTerminal project doesn't actually build a Resources.resw file, but
// we still need to be able to localize strings for the notification icon menu. Anything
// you want localized for WindowsTerminal.exe should be stuck in
// ...\TerminalApp\Resources\en-US\Resources.resw
UTILS_DEFINE_LIBRARY_RESOURCE_SCOPE(L"TerminalApp/Resources");

// Routine Description:
// - Takes an image architecture and locates a string resource that maps to that architecture.
// Arguments:
// - imageArchitecture - An IMAGE_FILE_MACHINE architecture enum value
//                     - See https://docs.microsoft.com/en-us/windows/win32/sysinfo/image-file-machine-constants
// Return Value:
// - A string value representing the human-readable name of this architecture.
static std::wstring ImageArchitectureToString(USHORT imageArchitecture)
{
    // clang-format off
    const auto id = imageArchitecture == IMAGE_FILE_MACHINE_I386 ? IDS_X86_ARCHITECTURE :
                    imageArchitecture == IMAGE_FILE_MACHINE_AMD64 ? IDS_AMD64_ARCHITECTURE :
                    imageArchitecture == IMAGE_FILE_MACHINE_ARM64 ? IDS_ARM64_ARCHITECTURE :
                    imageArchitecture == IMAGE_FILE_MACHINE_ARM ? IDS_ARM_ARCHITECTURE :
                    IDS_UNKNOWN_ARCHITECTURE;
    // clang-format on

    return GetStringResource(id);
}

// Routine Description:
// - Blocks the user from launching the application with a message box dialog and early exit
//   if the process architecture doesn't match the system platform native architecture.
// - This is because the conhost.exe must match the condrv.sys on the system and the PTY
//   infrastructure that powers everything won't work if we have a mismatch.
// Arguments:
// - <none>
// Return Value:
// - <none>
static void EnsureNativeArchitecture()
{
    USHORT processMachine{};
    USHORT nativeMachine{};
    THROW_IF_WIN32_BOOL_FALSE(IsWow64Process2(GetCurrentProcess(), &processMachine, &nativeMachine));
    if (processMachine != IMAGE_FILE_MACHINE_UNKNOWN && processMachine != nativeMachine)
    {
        const auto formatPattern = GetStringResource(IDS_ERROR_ARCHITECTURE_FORMAT);

        const auto nativeArchitecture = ImageArchitectureToString(nativeMachine);
        const auto processArchitecture = ImageArchitectureToString(processMachine);

        auto buffer{ wil::str_printf<std::wstring>(formatPattern.data(), nativeArchitecture.data(), processArchitecture.data()) };

        MessageBoxW(nullptr,
                    buffer.data(),
                    GetStringResource(IDS_ERROR_DIALOG_TITLE).data(),
                    MB_OK | MB_ICONERROR);

        ExitProcess(0);
    }
}

namespace
{
    // 处理 OpenSSH 启动的凭据子进程。Args: prompt: OpenSSH 提示。Returns: 未启用时为空，否则为退出码。
    std::optional<int> TrySshAskpass(std::wstring_view prompt)
    {
        using namespace agent_dock::ssh;
        wchar_t target[1024]{};
        const auto length = GetEnvironmentVariableW(CredentialVariable, target, ARRAYSIZE(target));
        if (!length) return std::nullopt;
        using namespace agent_dock::diagnostics;
        Log(Level::Info, "ssh", "askpass-start");
        const auto reject = [](std::wstring_view detail) {
            Log(Level::Warn, "ssh", "askpass-rejected", detail);
            return 1;
        };
        const auto complete = [&](bool ok) {
            if (!ok) return reject(L"reason=write_failed");
            Log(Level::Info, "ssh", "askpass-succeeded");
            return 0;
        };
        if (length >= ARRAYSIZE(target) || !std::wstring_view{ target }.starts_with(CredentialPrefix)) return reject(L"reason=invalid_target");
        const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
        if (GetFileType(output) != FILE_TYPE_PIPE) return reject(L"reason=invalid_pipe");
        const auto last = prompt.find_last_not_of(L" \t\r\n");
        prompt = last == std::wstring_view::npos ? std::wstring_view{} : prompt.substr(0, last + 1);
        wchar_t expected[768]{};
        wchar_t hint[16]{};
        DWORD written{};
        if (GetEnvironmentVariableW(L"SSH_ASKPASS_PROMPT", hint, ARRAYSIZE(hint)) && std::wstring_view{ hint } == L"confirm")
        {
            Log(Level::Info, "ssh", "askpass-confirm");
            if (MessageBoxW(nullptr, std::wstring{ prompt }.c_str(), L"SSH 主机指纹确认", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
                return reject(L"reason=declined");
            return complete(WriteFile(output, "yes\n", 4, &written, nullptr) && written == 4);
        }
        const auto expectedLength = GetEnvironmentVariableW(PromptVariable, expected, ARRAYSIZE(expected));
        if (!expectedLength || expectedLength >= ARRAYSIZE(expected) || prompt != expected)
        {
            wchar_t detail[128]{};
            swprintf_s(detail, L"reason=prompt_mismatch expected_length=%lu actual_length=%zu", expectedLength, prompt.size());
            return reject(detail);
        }
        try
        {
            const auto credential = ReadPassword(target);
            if (!credential) return reject(L"reason=missing_credential");
            const auto record = credential.get();
            const auto clear = wil::scope_exit([&] { SecureZeroMemory(record->CredentialBlob, record->CredentialBlobSize); });
            if (!WriteFile(output, record->CredentialBlob, record->CredentialBlobSize, &written, nullptr) ||
                written != record->CredentialBlobSize)
                return reject(L"reason=write_failed");
            return complete(WriteFile(output, "\n", 1, &written, nullptr) && written == 1);
        }
        catch (...) { return reject(L"reason=credential_error"); }
    }

    LPTOP_LEVEL_EXCEPTION_FILTER previousExceptionFilter{};
    // 未处理异常尽力保存代码后交回系统和原异常处理器。
    // Args: exception 为系统异常上下文。Returns: 原处理器结果或继续系统处理。Raises: 无。
    LONG WINAPI LogUnhandledException(EXCEPTION_POINTERS* exception) noexcept
    {
        wchar_t details[80]{};
        swprintf_s(details, L"code=0x%08X", exception && exception->ExceptionRecord ? exception->ExceptionRecord->ExceptionCode : 0);
        agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Error, "application", "unhandled-exception", details);
        return previousExceptionFilter ? previousExceptionFilter(exception) : EXCEPTION_CONTINUE_SEARCH;
    }
}

int __stdcall wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int nCmdShow)
{
    if (GetEnvironmentVariableW(agent_dock::ssh::CredentialVariable, nullptr, 0))
    {
        int argc{};
        wil::unique_any<LPWSTR*, decltype(&::LocalFree), ::LocalFree> argv{ CommandLineToArgvW(GetCommandLineW(), &argc) };
        return argv && argc == 2 ? TrySshAskpass(argv.get()[1]).value_or(1) : 1;
    }
    agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "application", "startup");
    previousExceptionFilter = SetUnhandledExceptionFilter(LogUnhandledException);
    const auto logExit = wil::scope_exit([] { agent_dock::diagnostics::Log(agent_dock::diagnostics::Level::Debug, "application", "shutdown"); });
    TraceLoggingRegister(g_hWindowsTerminalProvider);
    ::Microsoft::Console::ErrorReporting::EnableFallbackFailureReporting(g_hWindowsTerminalProvider);

    TraceLoggingWrite(
        g_hWindowsTerminalProvider,
        "ExeCreated",
        TraceLoggingDescription("Event emitted when the terminal process is started"),
        TraceLoggingKeyword(MICROSOFT_KEYWORD_MEASURES),
        TelemetryPrivacyDataTag(PDT_ProductAndServiceUsage));

    // If Terminal is spawned by a shortcut that requests that it run in a new process group
    // while attached to a console session, that request is nonsense. That request will, however,
    // cause WT to start with Ctrl-C disabled. This wouldn't matter, because it's a Windows-subsystem
    // application. Unfortunately, that state is heritable. In short, if you start WT using cmd in
    // a weird way, ^C stops working _inside_ the terminal. Mad.
    SetConsoleCtrlHandler(NULL, FALSE);

    // Block the user from starting if they launched the incorrect architecture version of the project.
    // This should only be applicable to developer versions. The package installation process
    // should choose and install the correct one from the bundle.
    EnsureNativeArchitecture();

    // Make sure to call this so we get WM_POINTER messages.
    EnableMouseInPointer(true);

    // !!! LOAD BEARING !!!
    // We must initialize the main thread as a single-threaded apartment before
    // constructing any Xaml objects. Failing to do so will cause some issues
    // in accessibility somewhere down the line when a UIAutomation object will
    // be queried on the wrong thread at the wrong time.
    // We used to initialize as STA only _after_ initializing the application
    // host, which loaded the settings. The settings needed to be loaded in MTA
    // because we were using the Windows.Storage APIs. Since we're no longer
    // doing that, we can safely init as STA before any WinRT dispatches.
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    const auto emperor = std::make_shared<::WindowEmperor>();
    emperor->HandleCommandlineArgs(nCmdShow);
    return 0;
}

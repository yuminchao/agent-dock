// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "ConptyConnection.g.h"
#include "BaseTerminalConnection.h"
#include "ITerminalHandoff.h"
#include "../inc/ConptyWriteCompletion.h"

#include <til/env.h>
#include <til/ticket_lock.h>

namespace winrt::Microsoft::Terminal::TerminalConnection::implementation
{
    struct ConptyConnection : ConptyConnectionT<ConptyConnection, ::IConptyWriteCompletion>, BaseTerminalConnection<ConptyConnection>
    {
        explicit ConptyConnection();
        // 成员销毁前取消并排空仍绑定的写入观察器。Args: 无。Returns: 无。Raises: 无。
        ~ConptyConnection();
        void Initialize(const Windows::Foundation::Collections::ValueSet& settings);
        void InitializeFromHandoff(HANDLE* in, HANDLE* out, HANDLE signal, HANDLE reference, HANDLE server, HANDLE client, const TERMINAL_STARTUP_INFO* startupInfo);

        static safe_void_coroutine final_release(std::unique_ptr<ConptyConnection> connection);

        void Start();
        void WriteInput(const winrt::array_view<const char16_t> buffer);
        // 尝试输入一次并返回传输凭据；跟踪失败不授权调用方重发。
        // Args: text/length: 临时输入；receipt: 结果输出。Returns: 跟踪 HRESULT。Raises: 无。
        HRESULT STDMETHODCALLTYPE WriteInputWithReceipt(const WCHAR* text, UINT32 length, ::IConptyWriteReceipt** receipt) noexcept override;
        void Resize(uint32_t rows, uint32_t columns);
        void ResetSize();
        void Close() noexcept;
        void ClearBuffer(bool keepCursorRow);

        void ShowHide(const bool show);

        void ReparentWindow(const uint64_t newParent);
        uint64_t RootProcessHandle() noexcept;

        winrt::hstring Commandline() const;
        winrt::hstring StartingTitle() const;
        WORD ShowWindow() const noexcept;
        // 查询是否抑制默认颜色回包。Args: 无。Returns: 当前连接的兼容设置。Raises: 无。
        bool SuppressDefaultColorReplies() const noexcept { return _suppressDefaultColorReplies; }
        // 查询是否抑制同步输出模式 DECRPM 2026 回包。Args: 无。Returns: 当前连接的兼容设置。Raises: 无。
        bool SuppressSyncOutputModeReplies() const noexcept { return _suppressSyncOutputModeReplies; }

        static void StartInboundListener();

        static winrt::event_token NewConnection(const NewConnectionHandler& handler);
        static void NewConnection(const winrt::event_token& token);

        static Windows::Foundation::Collections::ValueSet CreateSettings(const winrt::hstring& cmdline,
                                                                         const winrt::hstring& startingDirectory,
                                                                         const winrt::hstring& startingTitle,
                                                                         bool reloadEnvironmentVariables,
                                                                         const winrt::hstring& initialEnvironment,
                                                                         const Windows::Foundation::Collections::IMapView<hstring, hstring>& environmentOverrides,
                                                                         uint32_t rows,
                                                                         uint32_t columns,
                                                                         const winrt::guid& guid,
                                                                         const winrt::guid& profileGuid);

        til::event<TerminalOutputHandler> TerminalOutput;

    private:
        // 尝试原输入一次；跟踪失败不阻断输入，也不授权重发。
        // Args: buffer 原输入，receipt 可选凭据输出。Returns: 跟踪状态。Raises: 原写入异常。
        HRESULT _WriteInput(const winrt::array_view<const char16_t> buffer, ::IConptyWriteReceipt** receipt);
        // 取消并 drain 原 pending 写，锁外注销完成回调。
        // Args: 无。Returns: 无。Raises: 无。
        void _CloseWriteTracking() noexcept;
        static void closePseudoConsoleAsync(HPCON hPC) noexcept;
        static HRESULT NewHandoff(HANDLE* in, HANDLE* out, HANDLE signal, HANDLE reference, HANDLE server, HANDLE client, const TERMINAL_STARTUP_INFO* startupInfo) noexcept;
        static winrt::hstring _commandlineFromProcess(HANDLE process);

        void _LaunchAttachedClient();
        void _indicateExitWithStatus(unsigned int status) noexcept;
        static std::wstring _formatStatus(uint32_t status);
        void _LastConPtyClientDisconnected() noexcept;

        til::CoordType _rows = 120;
        til::CoordType _cols = 30;
        uint64_t _initialParentHwnd{ 0 };
        hstring _commandline{};
        hstring _startingDirectory{};
        hstring _startingTitle{};
        bool _initialVisibility{ true };
        Windows::Foundation::Collections::ValueSet _environment{ nullptr };
        hstring _clientName{}; // The name of the process hosted by this ConPTY connection (as of launch).

        bool _receivedFirstByte{ false };
        std::chrono::high_resolution_clock::time_point _startTime{};

        wil::unique_hfile _pipe;
        wil::unique_handle _hOutputThread;
        wil::unique_process_information _piClient;
        bool _maintenanceOwnedProcessTree{};
        bool _suppressDefaultColorReplies{};
        bool _suppressSyncOutputModeReplies{};
        wil::unique_handle _maintenanceJob;
        wil::unique_any<HPCON, decltype(closePseudoConsoleAsync), closePseudoConsoleAsync> _hPC;

        til::ticket_lock _writeLock;
        wil::unique_event _writeOverlappedEvent;
        OVERLAPPED _writeOverlapped{};
        std::string _writeBuffer;
        bool _writePending = false;
        GUID _writeInstance{};
        UINT64 _writeSequence{};
        std::atomic<bool> _writeClosing{ false };
        std::unique_ptr<conpty::WriteTracker<til::ticket_lock>> _writeTracker;

        DWORD _flags{ 0 };

        til::env _initialEnv{};
        guid _profileGuid{};

        struct StartupInfoFromDefTerm
        {
            winrt::hstring title{};
            winrt::hstring iconPath{};
            int32_t iconIndex{};
            WORD showWindow{};

        } _startupInfo{};

        DWORD _OutputThread();
    };
}

namespace winrt::Microsoft::Terminal::TerminalConnection::factory_implementation
{
    BASIC_FACTORY(ConptyConnection);
}

// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
#pragma once
#include <Windows.h>
#include <Unknwn.h>
#include <atomic>
#include <mutex>
#include <new>
#include <memory>

struct ConptyWriteStatus
{
    GUID connection;
    UINT64 sequence;
    DWORD requested;
    DWORD completed;
    HRESULT result;
    BOOL finished;
};

// 仅报告传输，不证明键盘来源；未完成时不读取最终字段。
// Args: status 接收快照。Returns: 参数状态。Raises: 无。
struct __declspec(uuid("726DC5E0-6A90-4D6D-966C-35A48640C389")) IConptyWriteReceipt : IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE GetStatus(ConptyWriteStatus* status) noexcept = 0;
};

// 每次调用仅尝试输入一次，失败也不得重发；只有 QI 不支持才能回退 WriteInput。
// Args: text 临时 UTF16 输入，length 字符数，receipt 可为空的返回凭据。
// Returns: 跟踪初始化状态；输入仍按原语义尝试。Raises: 无。
struct __declspec(uuid("126DEAA2-13CF-46A9-A60D-19593149EE3B")) IConptyWriteCompletion : IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE WriteInputWithReceipt(const WCHAR* text, UINT32 length, IConptyWriteReceipt** receipt) noexcept = 0;
};

namespace conpty
{
    class WriteReceipt final : public IConptyWriteReceipt
    {
    public:
        // 固定结果所属连接实例和单次写序号。Args: connection/sequence: 宿主身份。Returns: 新对象。Raises: 无。
        WriteReceipt(GUID connection, UINT64 sequence) noexcept : _connection(connection), _sequence(sequence) {}
        // 仅公开只读结果接口及 COM 身份。Args: iid/result: 查询与输出。Returns: HRESULT。Raises: 无。
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) noexcept override
        {
            if (!result) return E_POINTER;
            *result = nullptr;
            if (iid != __uuidof(IUnknown) && iid != __uuidof(IConptyWriteReceipt)) return E_NOINTERFACE;
            *result = static_cast<IConptyWriteReceipt*>(this); AddRef(); return S_OK;
        }
        // 保持结果生命期。Args: 无。Returns: 引用数。Raises: 无。
        ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++_references; }
        // 归还引用并在最后一次释放结果。Args: 无。Returns: 引用数。Raises: 无。
        ULONG STDMETHODCALLTYPE Release() noexcept override { const auto count = --_references; if (!count) delete this; return count; }
        // 以 acquire 读取不可变终态；pending 不暴露未发布字段。Args: status: 输出。Returns: HRESULT。Raises: 无。
        HRESULT STDMETHODCALLTYPE GetStatus(ConptyWriteStatus* status) noexcept override
        {
            if (!status) return E_POINTER;
            const auto finished = _finished.load(std::memory_order_acquire);
            *status = { _connection, _sequence, finished ? _requested : 0, finished ? _completed : 0, finished ? _result : E_PENDING, finished };
            return S_OK;
        }
        // 调用方由同一 writeLock 串行发布一次终态。
        // Args: requested/actual 字节数，result 完成状态。Returns: 无。Raises: 无。
        void Finish(DWORD requested, DWORD actual, HRESULT result) noexcept
        {
            if (_finished.load(std::memory_order_relaxed)) return;
            _requested = requested; _completed = actual; _result = result;
            _finished.store(TRUE, std::memory_order_release);
        }
    private:
        std::atomic<ULONG> _references{1};
        const GUID _connection;
        const UINT64 _sequence;
        std::atomic<BOOL> _finished{FALSE};
        DWORD _requested{};
        DWORD _completed{};
        HRESULT _result{E_PENDING};
    };

    // 必须先取消并 drain 原 OVERLAPPED，再在 writeLock 外 Stop，最后销毁引用的成员。
    template<typename Lock>
    class WriteTracker final
    {
    public:
        // 绑定原写锁及 OVERLAPPED，创建单个完成等待器。Args: lock/overlapped: 原生状态。Returns: 新对象。Raises: 分配失败。
        WriteTracker(Lock& lock, OVERLAPPED& overlapped) : _lock(lock), _overlapped(overlapped)
        {
            _wait = CreateThreadpoolWait(&_Callback, this, nullptr);
            if (!_wait) throw std::bad_alloc{};
        }
        // 锁外排空回调并注销等待器。Args: 无。Returns: 无。Raises: 无。
        ~WriteTracker() { Stop(); }
        // 禁止复制拥有等待器的状态。Args: 原对象。Returns: 不可调用。Raises: 不可调用。
        WriteTracker(const WriteTracker&) = delete;
        // 禁止覆盖拥有等待器的状态。Args: 原对象。Returns: 不可调用。Raises: 不可调用。
        WriteTracker& operator=(const WriteTracker&) = delete;
        // 在写锁内发送，保留唯一原 OVERLAPPED 和调用方 buffer 的生命期。
        // Args: pipe 原管道，data/size 原编码，receipt 新凭据。Returns: Win32 写入状态。Raises: 无。
        DWORD Write(HANDLE pipe, const char* data, DWORD size, WriteReceipt* receipt) noexcept
        {
            _receipt = receipt; _receipt->AddRef(); _requested = size; _pipe = pipe;
            if (WriteFile(pipe, data, size, nullptr, &_overlapped))
            {
                DWORD actual{};
                const auto error = GetOverlappedResult(pipe, &_overlapped, &actual, FALSE) ? ERROR_SUCCESS : GetLastError();
                Complete(error, actual);
                return ERROR_SUCCESS;
            }
            const auto error = GetLastError();
            if (error == ERROR_IO_PENDING) SetThreadpoolWait(_wait, _overlapped.hEvent, nullptr);
            else Complete(error, 0);
            return error;
        }
        // 与原下一次写入 drain 共用，写锁内调用；完整字节数才成功。
        // Args: error Win32结果，actual 完成字节。Returns: 无。Raises: 无。
        void Complete(DWORD error, DWORD actual) noexcept
        {
            if (!_receipt) return;
            const auto result = error ? HRESULT_FROM_WIN32(error) : actual == _requested ? S_OK : HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
            _receipt->Finish(_requested, actual, result); _receipt->Release(); _receipt = nullptr;
        }
        // 在原写锁内终结尚未完成的结果。Args: 无。Returns: 无。Raises: 无。
        void Abort() noexcept { Complete(ERROR_OPERATION_ABORTED, 0); }
        // 不持 writeLock 调用；回调只访问 tracker，不获取 connection 引用。
        // Args: 无。Returns: 无。Raises: 无。
        void Stop() noexcept
        {
            std::lock_guard guard(_stopLock);
            if (_wait) { SetThreadpoolWait(_wait, nullptr, nullptr); WaitForThreadpoolWaitCallbacks(_wait, TRUE); CloseThreadpoolWait(_wait); _wait = nullptr; }
        }
    private:
        // 在原写锁内核实实际 I/O 结果，未完成时继续等待。Args: context: 本等待器。Returns: 无。Raises: 无。
        static void CALLBACK _Callback(PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT) noexcept
        {
            auto& self = *static_cast<WriteTracker*>(context);
            std::lock_guard guard(self._lock);
            if (!self._receipt) return;
            DWORD actual{};
            const auto error = GetOverlappedResult(self._pipe, &self._overlapped, &actual, FALSE) ? ERROR_SUCCESS : GetLastError();
            if (error != ERROR_IO_INCOMPLETE) self.Complete(error, actual);
            else SetThreadpoolWait(self._wait, self._overlapped.hEvent, nullptr);
        }
        Lock& _lock;
        OVERLAPPED& _overlapped;
        PTP_WAIT _wait{};
        HANDLE _pipe{};
        WriteReceipt* _receipt{};
        DWORD _requested{};
        std::mutex _stopLock;
    };

    // 关闭写边界与生产连接共用；停止回调前保证原 OVERLAPPED 已排空。
    // Args: lock 原写锁，closing 关闭门闩，pipe/overlapped/pending 原写状态，tracker 可选观察器。
    // Returns: 无。Raises: 无。
    template<typename Lock>
    void CloseWrites(Lock& lock, std::atomic<bool>& closing, HANDLE pipe, OVERLAPPED& overlapped, bool& pending, std::unique_ptr<WriteTracker<Lock>>& tracker) noexcept
    {
        closing.store(true, std::memory_order_release);
        // 先取消持锁 writer 正在等待的旧 I/O，不能先等待同一写锁。
        CancelIoEx(pipe, &overlapped);
        WriteTracker<Lock>* finalTracker{};
        {
            std::lock_guard guard(lock);
            // writer 可能在第一次取消后才发出新 I/O；此时它已释放锁，必须再取消。
            if (pending)
            {
                CancelIoEx(pipe, &overlapped);
                DWORD actual{};
                GetOverlappedResult(pipe, &overlapped, &actual, TRUE);
                pending = false;
            }
            if (tracker) tracker->Abort();
            finalTracker = tracker.get();
        }
        if (finalTracker) finalTracker->Stop();
    }
}

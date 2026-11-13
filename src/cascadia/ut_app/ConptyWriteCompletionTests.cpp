#ifndef CONPTY_WRITE_COMPLETION_STANDALONE
#include "precomp.h"
#include <winrt/Microsoft.Terminal.TerminalConnection.h>
#include <winrt/Windows.ApplicationModel.Resources.Core.h>
#include <winrt/Windows.Storage.h>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#endif
#include "../inc/ConptyWriteCompletion.h"
#include <stdexcept>
#include <iostream>
#include <thread>
#include <string>
#include <source_location>

namespace
{
    void Check(bool value, const std::source_location location=std::source_location::current())
    {
        if(!value)throw std::runtime_error("Conpty completion assertion at line "+std::to_string(location.line()));
    }
    struct Pipe
    {
        HANDLE writer = INVALID_HANDLE_VALUE;
        HANDLE reader = INVALID_HANDLE_VALUE;
        OVERLAPPED overlapped{};
        HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::mutex lock;
        bool pending = false;
        DWORD writeResult{};
        std::unique_ptr<conpty::WriteTracker<std::mutex>> tracker;
        Pipe()
        {
            const auto name = L"\\\\.\\pipe\\conpty-receipt-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
            writer = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr);
            Check(writer != INVALID_HANDLE_VALUE && event);
            reader = CreateFileW(name.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            Check(reader != INVALID_HANDLE_VALUE);
            Check(ConnectNamedPipe(writer, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED);
            overlapped.hEvent = event;
            tracker = std::make_unique<conpty::WriteTracker<std::mutex>>(lock, overlapped);
        }
        ~Pipe()
        {
            { std::lock_guard guard(lock); if (pending) { CancelIoEx(writer, &overlapped); DWORD bytes; GetOverlappedResult(writer, &overlapped, &bytes, TRUE); } tracker->Abort(); }
            tracker.reset();
            CloseHandle(reader); CloseHandle(writer); CloseHandle(event);
        }
        conpty::WriteReceipt* Write(const std::string& bytes)
        {
            std::lock_guard guard(lock);
            auto receipt = new conpty::WriteReceipt(GUID{}, 1);
            writeResult = tracker->Write(writer, bytes.data(), static_cast<DWORD>(bytes.size()), receipt);
            pending = writeResult == ERROR_IO_PENDING;
            return receipt;
        }
    };
    ConptyWriteStatus Wait(IConptyWriteReceipt* receipt)
    {
        ConptyWriteStatus result{};
        const auto deadline = GetTickCount64() + 5000;
        do { receipt->GetStatus(&result); if (result.finished) return result; Sleep(1); } while (GetTickCount64() < deadline);
        throw std::runtime_error("completion timeout");
    }
    // A 背压 pending，B 持锁等待 A，关闭必须先解除等待才能取得锁。
    // Args: tracked 是否安装观察器。Returns: 无。Raises: 关闭超时或输入重复。
    void BackpressureClose(bool tracked)
    {
        Pipe pipe;
        std::atomic<bool> closing{false};
        std::atomic<bool> waiterLocked{false};
        std::atomic<bool> waiterDone{false};
        std::atomic<bool> closeDone{false};
        const std::string bytes(65536, 'z');
        conpty::WriteReceipt* receipt = nullptr;
        if (tracked) receipt = pipe.Write(bytes);
        else { Check(!WriteFile(pipe.writer, bytes.data(), static_cast<DWORD>(bytes.size()), nullptr, &pipe.overlapped)); Check(GetLastError() == ERROR_IO_PENDING); pipe.pending = true; }
        std::thread waiter([&] {
            std::lock_guard guard(pipe.lock);
            if (!closing.load(std::memory_order_acquire))
            {
                pipe.pending = false;
                waiterLocked = true;
                DWORD actual{};
                const auto ok = GetOverlappedResult(pipe.writer, &pipe.overlapped, &actual, TRUE);
                const auto error = ok ? ERROR_SUCCESS : GetLastError();
                if (tracked) pipe.tracker->Complete(error, actual);
            }
            waiterDone = true;
        });
        while (!waiterLocked.load()) Sleep(1);
        std::unique_ptr<conpty::WriteTracker<std::mutex>> absent;
        std::thread closer([&] { conpty::CloseWrites(pipe.lock, closing, pipe.writer, pipe.overlapped, pipe.pending, tracked ? pipe.tracker : absent); closeDone = true; });
        const auto deadline = GetTickCount64() + 1000;
        while (!closeDone.load() && GetTickCount64() < deadline) Sleep(1);
        const bool bounded = closeDone.load();
        if (!bounded) CancelIoEx(pipe.writer, &pipe.overlapped); // 仅超时救援，不作为被测关闭成功。
        waiter.join(); closer.join();
        Check(waiterDone);
        if (receipt) { Check(FAILED(Wait(receipt).result)); receipt->Release(); }
        if (!bounded) throw std::runtime_error(tracked ? "tracked Close blocked behind writer" : "ordinary Close blocked behind writer");
    }
    void Run()
    {
        BackpressureClose(false);
        BackpressureClose(true);
        { Pipe pipe; const std::string bytes = "synthetic\r"; auto receipt = pipe.Write(bytes); Check(pipe.writeResult == ERROR_SUCCESS); auto result = Wait(receipt); Check(result.result == S_OK && result.completed == bytes.size()); receipt->Release(); }
        { Pipe pipe; const std::string bytes(65536, 's'); auto receipt = pipe.Write(bytes); ConptyWriteStatus initial{}; receipt->GetStatus(&initial); Check(!initial.finished);
          std::thread reader([&] { std::string received(bytes.size(), '\0'); DWORD count; size_t total = 0; while (total < received.size()) { Check(ReadFile(pipe.reader, received.data() + total, static_cast<DWORD>(received.size() - total), &count, nullptr)); total += count; } Check(received == bytes); });
          const auto result = Wait(receipt); reader.join(); Check(result.result == S_OK && result.completed == bytes.size()); receipt->Release(); }
        { Pipe pipe; const std::string bytes(65536, 'c'); auto receipt = pipe.Write(bytes); { std::lock_guard guard(pipe.lock); CancelIoEx(pipe.writer, &pipe.overlapped); DWORD count; GetOverlappedResult(pipe.writer, &pipe.overlapped, &count, TRUE); pipe.tracker->Abort(); } Check(FAILED(Wait(receipt).result)); receipt->Release(); }
        { Pipe pipe; CloseHandle(pipe.reader); pipe.reader = INVALID_HANDLE_VALUE; auto receipt = pipe.Write("broken"); Check(FAILED(Wait(receipt).result)); receipt->Release(); }
        { Pipe pipe; const std::string bytes(65536, 'b'); auto receipt = pipe.Write(bytes); Check(pipe.pending); CloseHandle(pipe.reader); pipe.reader = INVALID_HANDLE_VALUE; Check(FAILED(Wait(receipt).result)); receipt->Release(); }
        // 普通下一写复用同一 OVERLAPPED 前 drain，已完成旧凭据不可被新写覆盖。
        { Pipe pipe; const std::string bytes = "first"; auto receipt = pipe.Write(bytes);
          { std::lock_guard guard(pipe.lock); DWORD count{}; Check(GetOverlappedResult(pipe.writer, &pipe.overlapped, &count, TRUE)); pipe.tracker->Complete(ERROR_SUCCESS, count); Check(WriteFile(pipe.writer, "second", 6, nullptr, &pipe.overlapped)); pipe.pending = false; }
          const auto result = Wait(receipt); Check(result.requested == 5 && result.completed == 5); char output[11]{}; DWORD read{}; Check(ReadFile(pipe.reader, output, 11, &read, nullptr)); Check(read == 11 && std::string(output, 11) == "firstsecond"); receipt->Release(); }
    }
}
#ifdef CONPTY_WRITE_COMPLETION_STANDALONE
int main(int argc, char**) { try { if (argc > 1) BackpressureClose(true); else Run(); std::cout << "Conpty real named-pipe completion passed\n"; return 0; } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; } }
#else
namespace
{
    // 固定本轮 checkout 产物，单模块 PIN 到测试进程退出，覆盖异步 final_release。
    // Args: 无。Returns: 直接导出 factory 激活的真实连接。Raises: Win32/WinRT 错误。
    winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection ActivateBuiltConnection()
    {
        static const HMODULE module = [] {
            const auto source = std::filesystem::path{__FILE__};
            Check(source.is_absolute());
            const auto root = source.parent_path().parent_path().parent_path().parent_path();
            const auto path = std::filesystem::canonical(root / L"bin/x64/Debug/TerminalConnection/TerminalConnection.dll");
            const auto host=path.parent_path()/L"OpenConsole.exe";
            Check(std::filesystem::is_regular_file(host));
            WEX::Logging::Log::Comment((L"Matching ConPTY host: "+host.wstring()).c_str());
            std::ifstream file(path, std::ios::binary);
            Check(file.good());
            const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>{file}, {}};
            unsigned char hash[32]{};
            Check(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), hash, sizeof(hash)) >= 0);
            std::wstring digest;
            for (const auto byte : hash) { wchar_t hex[3]{}; swprintf_s(hex, L"%02X", byte); digest += hex; }
            WEX::Logging::Log::Comment((L"Built Connection DLL: " + path.wstring()).c_str());
            WEX::Logging::Log::Comment((L"SHA256: " + digest).c_str());
            WEX::Logging::Log::Comment((L"mtime ticks: " + std::to_wstring(std::filesystem::last_write_time(path).time_since_epoch().count())).c_str());
            const auto loaded = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            winrt::check_bool(loaded != nullptr);
            wchar_t actual[32768]{};
            Check(GetModuleFileNameW(loaded, actual, ARRAYSIZE(actual)) > 0);
            Check(std::filesystem::equivalent(path, std::filesystem::path{actual}));
            HMODULE pinned{};
            winrt::check_bool(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(loaded), &pinned));
            return loaded;
        }();
        using GetFactory = HRESULT(WINAPI*)(HSTRING, void**);
        const auto getFactory = reinterpret_cast<GetFactory>(GetProcAddress(module, "DllGetActivationFactory"));
        winrt::check_bool(getFactory != nullptr);
        const winrt::hstring className{L"Microsoft.Terminal.TerminalConnection.ConptyConnection"};
        winrt::Windows::Foundation::IActivationFactory factory{nullptr};
        winrt::check_hresult(getFactory(reinterpret_cast<HSTRING>(winrt::get_abi(className)), winrt::put_abi(factory)));
        return factory.ActivateInstance<winrt::Microsoft::Terminal::TerminalConnection::ConptyConnection>();
    }

    struct ConnectedState
    {
        wil::unique_event done{wil::EventOptions::ManualReset};
        std::mutex lock;
        wil::unique_handle root;
        std::exception_ptr failure;
    };

    // 按终端实际协商的 Win32 输入协议构造合成按键，避免把裸字符当作键盘事件。
    // Args: text: 已知合成 ASCII nonce。Returns: 含回车的协议字节对应 UTF16 字符串。Raises: 分配或按键映射失败。
    std::wstring SyntheticWin32Input(std::wstring_view text)
    {
        std::wstring wire;
        const auto append=[&](wchar_t value, WORD vk, WORD scan, DWORD modifiers, bool down){
            wire+=L"\x1b["+std::to_wstring(vk)+L";"+std::to_wstring(scan)+L";"+
                std::to_wstring(static_cast<unsigned int>(value))+L";"+(down?L"1":L"0")+L";"+
                std::to_wstring(modifiers)+L";1_";
        };
        for(const auto value:text)
        {
            const auto mapping=VkKeyScanW(value);Check(mapping!=-1);
            const auto vk=static_cast<WORD>(mapping&0xff);
            const auto scan=static_cast<WORD>(MapVirtualKeyW(vk,MAPVK_VK_TO_VSC));
            const DWORD modifiers=(mapping&0x100)?SHIFT_PRESSED:0;
            append(value,vk,scan,modifiers,true);append(value,vk,scan,modifiers,false);
        }
        const auto enterScan=static_cast<WORD>(MapVirtualKeyW(VK_RETURN,MAPVK_VK_TO_VSC));
        append(L'\r',VK_RETURN,enterScan,0,true);append(L'\r',VK_RETURN,enterScan,0,false);
        return wire;
    }

    // 仅加载本轮合并 PRI；成功验证与生产完全相同的资源树后才能启动连接。
    // Args: 无。Returns: 无。Raises: 资源依赖的真实 HRESULT 或缺键断言。
    void EnsureBuiltResources()
    {
        static const bool loaded = [] {
            const auto source = std::filesystem::path{__FILE__};
            Check(source.is_absolute());
            const auto root = source.parent_path().parent_path().parent_path().parent_path();
            const auto path = std::filesystem::canonical(root / L"bin/x64/Debug/WindowsTerminal/resources.pri");
            std::ifstream file(path, std::ios::binary);
            Check(file.good());
            const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>{file}, {}};
            unsigned char hash[32]{};
            Check(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), hash, sizeof(hash)) >= 0);
            std::wstring digest;
            for (const auto byte : hash) { wchar_t hex[3]{}; swprintf_s(hex, L"%02X", byte); digest += hex; }
            WEX::Logging::Log::Comment((L"Built merged PRI: " + path.wstring()).c_str());
            WEX::Logging::Log::Comment((L"PRI SHA256: " + digest).c_str());
            WEX::Logging::Log::Comment((L"PRI mtime ticks: " + std::to_wstring(std::filesystem::last_write_time(path).time_since_epoch().count())).c_str());
            WEX::Logging::Log::Comment(L"PRI preflight: StorageFile::GetFileFromPathAsync");
            const auto pri = winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(path.wstring()).get();
            WEX::Logging::Log::Comment(L"PRI preflight: ResourceManager::Current");
            const auto manager = winrt::Windows::ApplicationModel::Resources::Core::ResourceManager::Current();
            Check(static_cast<bool>(manager));
            WEX::Logging::Log::Comment(L"PRI preflight: LoadPriFiles");
            manager.LoadPriFiles({pri});
            const auto mainMap = manager.MainResourceMap();
            Check(static_cast<bool>(mainMap));
            const auto map = mainMap.GetSubtree(L"Microsoft.Terminal.TerminalConnection/Resources");
            Check(static_cast<bool>(map) && map.HasKey(L"ProcessExited"));
            const auto context = winrt::Windows::ApplicationModel::Resources::Core::ResourceContext::GetForViewIndependentUse();
            Check(!map.GetValue(L"ProcessExited", context).ValueAsString().empty());
            WEX::Logging::Log::Comment(L"PRI preflight HRESULT=0x00000000; actual ProcessExited resource resolved");
            return true;
        }();
        Check(loaded); // 保留已加载资源直到测试进程退出，不在 Close/异步析构前卸载。
    }

    // 隔离脚本只读一行合成 nonce，并输出反转值以区别终端 echo。
    // Args: state 超时取消所需进程句柄。Returns: 无。Raises: 完成/转换输出断言失败。
    void RunConnected(const std::shared_ptr<ConnectedState>& state)
    {
        EnsureBuiltResources();
        auto connection = ActivateBuiltConnection();
        GUID nonceGuid{};
        winrt::check_hresult(CoCreateGuid(&nonceGuid));
        wchar_t guidText[40]{};
        Check(StringFromGUID2(nonceGuid, guidText, ARRAYSIZE(guidText)) > 0);
        const std::wstring nonce = L"SYNTHETIC_" + std::wstring{guidText};
        const auto directory = std::filesystem::temp_directory_path() / (L"conpty-receipt-" + std::wstring{guidText});
        std::filesystem::create_directories(directory);
        const auto cleanup = wil::scope_exit([&] { std::error_code error; std::filesystem::remove_all(directory, error); });
        const auto close = wil::scope_exit([&] { connection.Close(); });
        const auto script = directory / L"read-synthetic.cjs";
        { std::ofstream file(script); file << "const lifetime=setTimeout(()=>process.exit(2),25000);process.stdin.setRawMode(true);process.stdin.setEncoding('utf8');let text='';process.stdin.on('end',()=>process.stdout.write('FIXTURE_STDIN_ENDED\\r\\n'));process.stdin.on('error',e=>process.stdout.write('FIXTURE_STDIN_ERROR:'+e.code+'\\r\\n'));process.stdin.on('data',chunk=>{for(const c of chunk){if(c==='\\r'||c==='\\n'){process.stdout.write('TRANSFORMED:'+Array.from(text).reverse().join('')+'\\r\\n');process.stdin.pause();return;}text+=c;}});process.stdout.write('READY_FOR_SYNTHETIC_INPUT\\r\\n');\n"; Check(file.good()); }
        wchar_t node[32768]{};
        Check(SearchPathW(nullptr,L"node.exe",nullptr,ARRAYSIZE(node),node,nullptr)>0);
        const auto command = L"\"" + std::wstring{node} + L"\" \"" + script.wstring() + L"\"";
        winrt::Windows::Foundation::Collections::ValueSet settings;
        settings.Insert(L"commandline", winrt::box_value(command));
        settings.Insert(L"startingDirectory", winrt::box_value(directory.wstring()));
        settings.Insert(L"initialRows", winrt::box_value(uint32_t{30}));
        settings.Insert(L"initialCols", winrt::box_value(uint32_t{120}));
        auto output = std::make_shared<std::pair<std::mutex, std::wstring>>();
        const auto logOnFailure=wil::scope_exit([&]{if(std::uncaught_exceptions()){std::lock_guard guard(output->first);WEX::Logging::Log::Comment(output->second.c_str());}});
        connection.TerminalOutput([output](const winrt::array_view<const char16_t> text) {
            std::lock_guard guard(output->first);
            if (output->second.size() + text.size() <= 65536) output->second.append(reinterpret_cast<const wchar_t*>(text.data()), text.size());
        });
        connection.Initialize(settings);
        connection.ShowHide(false);
        connection.Start();
        if (connection.State() != winrt::Microsoft::Terminal::TerminalConnection::ConnectionState::Connected)
        {
            std::lock_guard guard(output->first);
            WEX::Logging::Log::Comment(output->second.c_str());
            throw std::runtime_error("real Connection did not reach Connected");
        }
        {
            std::lock_guard guard(state->lock);
            HANDLE duplicate{};
            winrt::check_bool(DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(connection.RootProcessHandle()), GetCurrentProcess(), &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS));
            state->root.reset(duplicate);
        }
        const auto readyDeadline=GetTickCount64()+10000;
        bool ready{};
        while(GetTickCount64()<readyDeadline)
        {
            {std::lock_guard guard(output->first);ready=output->second.find(L"READY_FOR_SYNTHETIC_INPUT")!=std::wstring::npos;}
            if(ready)break;
            Sleep(10);
        }
        if(!ready){std::lock_guard guard(output->first);WEX::Logging::Log::Comment(output->second.c_str());}
        Check(ready);
        {std::lock_guard guard(output->first);Check(output->second.find(L"\x1b[?9001h")!=std::wstring::npos);}
        const auto seam = connection.as<IConptyWriteCompletion>();
        const auto identity=connection.as<::IUnknown>();
        winrt::com_ptr<::IUnknown> privateIdentity;
        winrt::check_hresult(seam->QueryInterface(__uuidof(::IUnknown),privateIdentity.put_void()));
        Check(identity.get()==privateIdentity.get());
        const auto input = SyntheticWin32Input(nonce);
        winrt::com_ptr<IConptyWriteReceipt> receipt;
        const auto writeResult=seam->WriteInputWithReceipt(input.data(), static_cast<UINT32>(input.size()), receipt.put());
        winrt::check_hresult(writeResult);
        Check(static_cast<bool>(receipt));
        const auto result = Wait(receipt.get());
        Check(result.result == S_OK && result.sequence != 0 && result.connection != GUID{});
        Check(result.requested == input.size() && result.completed == input.size());
        auto reversed = nonce;
        std::reverse(reversed.begin(), reversed.end());
        const auto expected = L"TRANSFORMED:" + reversed;
        const auto deadline = GetTickCount64() + 15000;
        bool transformed = false;
        while (GetTickCount64() < deadline)
        {
            { std::lock_guard guard(output->first); transformed = output->second.find(expected) != std::wstring::npos; }
            if (transformed) break;
            Sleep(10);
        }
        if(!transformed){std::lock_guard guard(output->first);WEX::Logging::Log::Comment(output->second.c_str());}
        Check(transformed);
        WEX::Logging::Log::Comment(L"Real Connected receipt complete; isolated child TTY transformed the nonce");
    }
}
class ConptyWriteCompletionTests
{
    TEST_CLASS(ConptyWriteCompletionTests);
    TEST_METHOD(RealPipeCompletion) { Run(); }
    TEST_METHOD(PrivateConnectionAbi)
    try
    {
        WEX::Logging::Log::Comment(L"ABI: activating through this build's DLL export");
        auto connection = ActivateBuiltConnection();
        const auto seam = connection.as<IConptyWriteCompletion>();
        IConptyWriteReceipt* receipt = nullptr;
        Check(FAILED(seam->WriteInputWithReceipt(L"synthetic", 9, &receipt)) && !receipt);
        connection.Close();
    }
    catch (const winrt::hresult_error& error)
    {
        wchar_t code[32]{};
        swprintf_s(code, L"HRESULT=0x%08X", static_cast<unsigned int>(error.code().value));
        WEX::Logging::Log::Comment(code);
        WEX::Logging::Log::Comment(error.message().c_str());
        throw;
    }
    catch (const std::exception& error)
    {
        WEX::Logging::Log::Comment(winrt::to_hstring(error.what()).c_str());
        throw;
    }
    TEST_METHOD(ConnectedConptyReceipt)
    try
    {
        auto state = std::make_shared<ConnectedState>();
        std::thread worker([state] {
            try { winrt::init_apartment(winrt::apartment_type::multi_threaded); const auto apartment = wil::scope_exit([] { winrt::uninit_apartment(); }); RunConnected(state); }
            catch (...) { state->failure = std::current_exception(); }
            state->done.SetEvent();
        });
        const auto completed = WaitForSingleObject(state->done.get(), 30000) == WAIT_OBJECT_0;
        if (!completed)
        {
            { std::lock_guard guard(state->lock); if (state->root) TerminateProcess(state->root.get(), ERROR_TIMEOUT); }
            if (WaitForSingleObject(state->done.get(), 5000) == WAIT_OBJECT_0) worker.join(); else worker.detach();
            throw std::runtime_error("real Connected fixture exceeded bounded wait");
        }
        worker.join();
        if (state->failure) std::rethrow_exception(state->failure);
    }
    catch (const winrt::hresult_error& error)
    {
        wchar_t code[32]{}; swprintf_s(code, L"Connected HRESULT=0x%08X", static_cast<unsigned int>(error.code().value));
        WEX::Logging::Log::Comment(code); WEX::Logging::Log::Comment(error.message().c_str()); throw;
    }
    catch (const std::exception& error)
    {
        WEX::Logging::Log::Comment(winrt::to_hstring(error.what()).c_str()); throw;
    }
};
#endif

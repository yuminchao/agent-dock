#include "pch.h"
#include "DockProcessRunner.h"
#include <filesystem>
#include <vector>
#include <algorithm>
namespace agent_dock
{
    // 在受控 Job 中同步执行探测子进程并有界收集合并输出。
    // Args:
    //     executable: 精确绝对可执行路径；commandLine: 调用方准备的完整命令行。
    //     timeoutMs: 非零执行期限，调用方必须使用后台线程。
    // Returns:
    //     真实启动／退出／超时状态及最多 64 KiB 输出；失败携带 Windows 错误码。
    // Raises:
    //     std::bad_alloc: 缓冲区分配失败。
    ProcessResult DockProcessRunner::Run(const std::wstring& executable, const std::wstring& commandLine, uint32_t timeoutMs) const
    {
        ProcessResult result;
        if (!timeoutMs || !std::filesystem::path(executable).is_absolute())
        {
            result.error = ERROR_INVALID_PARAMETER;
            return result;
        }
        const auto deadline = GetTickCount64() + timeoutMs;
        wil::unique_handle job{ CreateJobObjectW(nullptr, nullptr) };
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        {
            result.error = GetLastError();
            return result;
        }
        SECURITY_ATTRIBUTES security{ sizeof(security), nullptr, TRUE };
        wil::unique_handle reader, writer;
        if (!CreatePipe(reader.put(), writer.put(), &security, 0) || !SetHandleInformation(reader.get(), HANDLE_FLAG_INHERIT, 0))
        {
            result.error = GetLastError();
            return result;
        }
        wil::unique_handle input{ CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, 0, nullptr) };
        if (!input) { result.error = GetLastError(); return result; }
        SIZE_T size{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<unsigned char> storage(size);
        auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size)) { result.error = GetLastError(); return result; }
        auto cleanup = wil::scope_exit([&] { DeleteProcThreadAttributeList(attributes); });
        HANDLE handles[]{ writer.get(), input.get() };
        if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr))
        { result.error = GetLastError(); return result; }
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdOutput = startup.StartupInfo.hStdError = writer.get();
        startup.StartupInfo.hStdInput = input.get();
        startup.lpAttributeList = attributes;
        std::vector<wchar_t> command(commandLine.begin(), commandLine.end());
        command.push_back(0);
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
            CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &info))
        { result.error = GetLastError(); return result; }
        wil::unique_handle process{ info.hProcess }, thread{ info.hThread };
        auto terminate = wil::scope_exit([&] { TerminateProcess(process.get(), ERROR_PROCESS_ABORTED); });
        if (!AssignProcessToJobObject(job.get(), process.get()) || ResumeThread(thread.get()) == static_cast<DWORD>(-1))
        { result.error = GetLastError(); return result; }
        result.started = true;
        writer.reset();
        bool exited = false;
        for (;;)
        {
            DWORD available{};
            if (PeekNamedPipe(reader.get(), nullptr, 0, nullptr, &available, nullptr) && available)
            {
                char buffer[4096];
                DWORD count{};
                if (ReadFile(reader.get(), buffer, (std::min)(available, static_cast<DWORD>(sizeof(buffer))), &count, nullptr))
                {
                    const auto keep = (std::min)(static_cast<size_t>(count), size_t{65536} - result.output.size());
                    result.output.append(buffer, keep);
                    result.truncated |= keep < count;
                }
            }
            else if (exited) break;
            if (!exited && WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0)
            {
                exited = true;
                DWORD exitCode{};
                if (!GetExitCodeProcess(process.get(), &exitCode)) result.error = GetLastError();
                result.exitCode = exitCode;
                job.reset();
            }
            if (GetTickCount64() >= deadline)
            {
                if (!exited) { result.timedOut = true; job.reset(); }
                else if (available) { result.truncated = true; }
                break;
            }
            if (!available && !exited) WaitForSingleObject(process.get(), 10);
        }
        terminate.release();
        return result;
    }
}

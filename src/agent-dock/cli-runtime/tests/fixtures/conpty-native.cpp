#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <tlhelp32.h>
#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <fstream>
#include <filesystem>
#include <stdexcept>
#include <iostream>

// 检查原生调用并保留系统错误。Args: ok 为调用结果。Returns: 无。Raises: Win32 错误。
void check(bool ok) { if (!ok) throw std::runtime_error("Win32 " + std::to_string(GetLastError())); }
// 用真实根句柄启动隔离伪终端并记录关闭前后的进程身份。
// Args: 命令行、输出路径、输入路径、模式。Returns: 测试退出码。Raises: 错误写 stderr。
int wmain(int argc, wchar_t** argv)
{
    if (argc != 5) return 2;
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    try {
        HANDLE inRead{}, inWrite{}, outRead{}, outWrite{};
        check(CreatePipe(&inRead, &inWrite, nullptr, 0)); check(CreatePipe(&outRead, &outWrite, nullptr, 0));
        HPCON pc{}; check(SUCCEEDED(CreatePseudoConsole({120, 40}, inRead, outWrite, 0, &pc)));
        CloseHandle(inRead); CloseHandle(outWrite);
        SIZE_T size{}; InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<char> attrs(size); auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.data());
        check(InitializeProcThreadAttributeList(list, 1, 0, &size));
        check(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, pc, sizeof(pc), nullptr, nullptr));
        STARTUPINFOEXW si{}; si.StartupInfo.cb = sizeof(si); si.lpAttributeList = list;
        PROCESS_INFORMATION pi{}; std::wstring cmd = argv[1];
        const HANDLE savedInput=GetStdHandle(STD_INPUT_HANDLE), savedOutput=GetStdHandle(STD_OUTPUT_HANDLE), savedError=GetStdHandle(STD_ERROR_HANDLE);
        SetStdHandle(STD_INPUT_HANDLE,nullptr); SetStdHandle(STD_OUTPUT_HANDLE,nullptr); SetStdHandle(STD_ERROR_HANDLE,nullptr);
        check(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED, nullptr, nullptr, &si.StartupInfo, &pi));
        SetStdHandle(STD_INPUT_HANDLE,savedInput); SetStdHandle(STD_OUTPUT_HANDLE,savedOutput); SetStdHandle(STD_ERROR_HANDLE,savedError);
        check(AssignProcessToJobObject(job, pi.hProcess));
        std::mutex lock; std::string output;
        std::thread drain([&] { char buffer[4096]; DWORD n; while (ReadFile(outRead, buffer, sizeof(buffer), &n, nullptr) && n) { std::lock_guard guard(lock); output.append(buffer, n); } });
        ResumeThread(pi.hThread); CloseHandle(pi.hThread); DeleteProcThreadAttributeList(list);
        const bool closeMode = std::wstring(argv[4]) == L"close";
        bool ready = false;
        for (int i=0; i<1500; ++i) { { std::lock_guard guard(lock); ready=output.find("FIXTURE_READY")!=std::string::npos; } if (ready || WaitForSingleObject(pi.hProcess, 0)==WAIT_OBJECT_0) break; Sleep(10); }
        std::vector<std::pair<DWORD,HANDLE>> processes{{pi.dwProcessId,pi.hProcess}};
        std::ofstream identities(std::filesystem::path(argv[2]).string()+".processes");
        // 只从 OS 快照追踪根进程的后代，句柄保持到验证结束以避免 PID 复用。
        for (size_t index=0; index<processes.size(); ++index) {
            HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); PROCESSENTRY32W e{sizeof(e)};
            if (Process32FirstW(snapshot, &e)) do { if (e.th32ParentProcessID==processes[index].first) { HANDLE h=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,e.th32ProcessID); if(h) processes.emplace_back(e.th32ProcessID,h); } } while(Process32NextW(snapshot,&e));
            CloseHandle(snapshot);
            FILETIME created{}, exited{}, kernel{}, user{}; GetProcessTimes(processes[index].second,&created,&exited,&kernel,&user);
            identities << processes[index].first << " " << created.dwHighDateTime << ":" << created.dwLowDateTime << "\n";
        }
        if (ready) { std::ifstream input(std::filesystem::path(argv[3]),std::ios::binary); std::string bytes((std::istreambuf_iterator<char>(input)),{}); DWORD written{}; WriteFile(inWrite,bytes.data(),static_cast<DWORD>(bytes.size()),&written,nullptr); }
        bool rootExited = false;
        if (closeMode) Sleep(500);
        else rootExited = WaitForSingleObject(pi.hProcess,10000)==WAIT_OBJECT_0;
        ClosePseudoConsole(pc); CloseHandle(inWrite);
        bool allExited=true;
        for (auto [pid,h]:processes) { bool exited=WaitForSingleObject(h,5000)==WAIT_OBJECT_0; allExited &= exited; DWORD code{}; GetExitCodeProcess(h,&code); identities << "exit " << pid << " " << exited << " " << code << "\n"; }
        DWORD rootCode{}; GetExitCodeProcess(pi.hProcess,&rootCode);
        // Job 仅在上述真实关闭断言之后兜底清理，不能改变测试结果。
        CloseHandle(job); job=nullptr; drain.join(); CloseHandle(outRead);
        std::ofstream(std::filesystem::path(argv[2]),std::ios::binary) << output;
        for(auto [pid,h]:processes) CloseHandle(h);
        std::cout << "ready=" << ready << " descendants=" << processes.size()-1 << " allExitedBeforeJobCleanup=" << allExited << " rootExit=" << rootCode << "\n";
        return ready && allExited && (closeMode ? processes.size()>=3 : rootExited && rootCode==23) ? 0 : 1;
    } catch(const std::exception& e) { std::cerr<<e.what()<<"\n"; if(job)CloseHandle(job); return 2; }
}

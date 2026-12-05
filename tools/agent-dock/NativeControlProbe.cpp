#include <windows.h>
#include <cstdio>
#include <cstring>
#include <dbghelp.h>
// 为本测试进程的未处理异常记录实际故障符号。Args: 异常上下文。Returns: 继续系统处理。Raises: 无。
LONG WINAPI RecordFault(EXCEPTION_POINTERS* exception)
{
    SymInitialize(GetCurrentProcess(),nullptr,TRUE);
    char storage[sizeof(SYMBOL_INFO)+1024]{};auto symbol=reinterpret_cast<SYMBOL_INFO*>(storage);symbol->SizeOfStruct=sizeof(SYMBOL_INFO);symbol->MaxNameLen=1024;DWORD64 displacement{};
    const auto address=reinterpret_cast<DWORD64>(exception->ExceptionRecord->ExceptionAddress);
    const bool resolved=SymFromAddr(GetCurrentProcess(),address,&displacement,symbol);
    std::printf("UnhandledException=%08lx Fault=%p Symbol=%s Offset=%llu\n",exception->ExceptionRecord->ExceptionCode,exception->ExceptionRecord->ExceptionAddress,resolved?symbol->Name:"unknown",displacement);std::fflush(stdout);
    IMAGEHLP_LINE64 line{}; line.SizeOfStruct=sizeof(line); DWORD lineOffset{};
    if(SymGetLineFromAddr64(GetCurrentProcess(),address,&lineOffset,&line))std::printf("FaultSource=%s:%lu\n",line.FileName,line.LineNumber);
    std::printf("ExceptionParameters=%lu Access=%llu Target=%p\n",exception->ExceptionRecord->NumberParameters,exception->ExceptionRecord->ExceptionInformation[0],reinterpret_cast<void*>(exception->ExceptionRecord->ExceptionInformation[1]));
    DWORD64 stack[48]{};SIZE_T copied{};
    if(ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(exception->ContextRecord->Rsp),stack,sizeof(stack),&copied))
        for(size_t i=0;i<copied/sizeof(DWORD64);++i)if(SymFromAddr(GetCurrentProcess(),stack[i],&displacement,symbol))std::printf("StackWord[%zu]=%s+%llu\n",i,symbol->Name,displacement);
    std::fflush(stdout);
    return EXCEPTION_EXECUTE_HANDLER;
}
// 调用测试 DLL 内的真实控件探针。Args: 无。Returns: 探针退出码。Raises: 无。
int main(int argc, char** argv)
{
    if(argc>1 && std::strcmp(argv[1],"--version")==0) {std::puts("1.19.5");return 0;}
    if(argc>1 && std::strcmp(argv[1],"--help")==0) {std::puts("opencode [project] start tui --session");return 0;}
    SetUnhandledExceptionFilter(RecordFault);
    auto dll=LoadLibraryW(L"Terminal.App.Unit.Tests.dll");
    if(!dll){std::printf("LoadLibrary error=%lu\n",GetLastError());return 2;}
    auto name=argc<=1?"RunDockNativeControl":std::strcmp(argv[1],"--chat")==0?"RunDockNativeChat":std::strcmp(argv[1],"--views")==0?"RunDockNativeViews":std::strcmp(argv[1],"--bootstrap")==0?"RunDockNativeBootstrap":std::strcmp(argv[1],"--threads")==0?"RunDockNativeCrossThread":std::strcmp(argv[1],"--quick")==0?"RunDockNativeQuick":std::strcmp(argv[1],"--confirm")==0?"RunDockNativeDuringConfirm":"RunDockNativePage";
    auto run=reinterpret_cast<int(*)()>(GetProcAddress(dll,name));
    if(!run)return 3;
    const int result=run();std::printf("NativeProbeReturned=%d\n",result);std::fflush(stdout);
    // 与 WindowEmperor 的 unpackaged 退出一致：规避已知 XAML DllMain 卸载崩溃（GH#15410）。
    // 探针已返回且完成其窗口／根进程关闭断言；原样保留失败码，不将异常或未完成测试转换为成功。
    TerminateProcess(GetCurrentProcess(),static_cast<UINT>(result));
    return result;
}

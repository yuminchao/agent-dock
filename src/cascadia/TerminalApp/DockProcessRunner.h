#pragma once
#include <cstdint>
#include <string>
namespace agent_dock
{
    struct ProcessResult
    {
        bool started{}, timedOut{}, truncated{};
        uint32_t exitCode{}, error{};
        std::string output;
    };
    class DockProcessRunner
    {
    public:
        // 同步执行精确绝对路径；调用方必须在后台线程调用。
        // Args: executable: 可执行文件绝对路径；commandLine: 完整命令行；timeoutMs: 非零总期限。
        // Returns: 启动、超时、退出码、系统错误与最多 64 KiB 合并输出。
        // Raises: 内存分配失败。
        ProcessResult Run(const std::wstring& executable, const std::wstring& commandLine, uint32_t timeoutMs = 5000) const;
    };
}

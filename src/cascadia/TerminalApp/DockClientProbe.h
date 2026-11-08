#pragma once
#include "DockTypes.h"
namespace agent_dock
{
    struct ProbeRequest { AgentKind kind; std::wstring explicitPath, distribution; };
    // found 仅表示路径存在；不得据此登记客户端，仍须执行版本验证。
    struct ResolveResult { bool found{}; std::wstring executable, reason; };
    struct ProbeResult { bool available{}; std::wstring executable, version, reason; };
    class DockClientProbe
    {
    public:
        // 解析本地客户端路径，不执行命令，也不搜索当前目录。
        // Args: request: 客户端类型及可选绝对路径；pathEnvironment: 显式提供的 PATH。
        // Returns: 规范绝对路径和解析状态。
        // Raises: 内存分配失败。
        ResolveResult Resolve(const ProbeRequest& request, const std::wstring& pathEnvironment) const;
        // 同步验证版本及 dsh 固定 TUI 帮助契约，每个命令最多五秒；调用方必须在后台线程调用。
        // Args: request: 客户端及绝对路径；pathEnvironment: 显式 PATH。
        // Returns: 可用状态、规范客户端路径、版本输出行或失败原因；不证明安装来源或记忆能力。
        // Raises: 内存分配失败。
        ProbeResult Probe(const ProbeRequest& request, const std::wstring& pathEnvironment) const;
    };
}

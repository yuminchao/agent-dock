#pragma once
#include "DockTypes.h"
namespace agent_dock
{
    struct ProbeRequest { AgentKind kind; std::wstring explicitPath, distribution; };
    // found 仅表示路径存在；不得据此登记客户端，仍须执行版本验证。
    struct ResolveResult { bool found{}; std::wstring executable, reason; };
    class DockClientProbe
    {
    public:
        // 解析本地客户端路径，不执行命令，也不搜索当前目录。
        // Args: request: 客户端类型及可选绝对路径；pathEnvironment: 显式提供的 PATH。
        // Returns: 规范绝对路径和解析状态。
        // Raises: 内存分配失败。
        ResolveResult Resolve(const ProbeRequest& request, const std::wstring& pathEnvironment) const;
    };
}

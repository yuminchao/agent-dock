#pragma once
#include "DockTypes.h"
#include <vector>
#include <Windows.h>
namespace agent_dock
{
    class DockStore
    {
    public:
        // 保存未来持久化使用的路径，当前仅维护内存。
        // Args: statePath: 状态文件路径。
        explicit DockStore(std::wstring statePath);
        // 登记目录，目录文件身份相同时返回已登记项。
        // Args: path: 已存在目录。name: 非空名称。
        // Returns: 登记的工作区。
        // Raises: std::invalid_argument 或 Windows API 错误。
        Workspace AddWorkspace(const std::wstring& path, const std::wstring& name);
        // 返回登记项快照。
        // Returns: 工作区列表。
        std::vector<Workspace> Workspaces() const;
    private:
        std::wstring _statePath;
        std::vector<Workspace> _workspaces;
        std::vector<FILE_ID_INFO> _identities;
    };
}

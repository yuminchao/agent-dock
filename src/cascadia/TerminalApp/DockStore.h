#pragma once
#include "DockTypes.h"
#include <vector>
#include <Windows.h>
namespace agent_dock
{
    class DockStore
    {
    public:
        // 读取版本一登记；不存在的状态文件保持空集合，活动会话恢复为退出状态。
        // Args: statePath: 状态文件路径。
        // Raises: std::invalid_argument: 格式或绑定无效；std::length_error: 超限；Windows API 错误。
        explicit DockStore(std::wstring statePath);
        // 将当前登记快照原子保存为版本一 JSON，不修改内存。
        // Returns: 成功后目标文件包含完整快照。
        // Raises: std::invalid_argument: 路径为空；Windows API 或序列化错误。
        void Save() const;
        // 登记目录，目录文件身份相同时返回已登记项。
        // Args: path: 已存在目录。name: 非空名称。
        // Returns: 登记的工作区。
        // Raises: std::invalid_argument 或 Windows API 错误。
        Workspace AddWorkspace(const std::wstring& path, const std::wstring& name);
        // 重命名工作区，保留身份和目录路径。
        // Args: id: 已登记工作区 ID。name: 非空名称。
        // Raises: std::invalid_argument: 工作区不存在或名称为空。
        void RenameWorkspace(const std::wstring& id, const std::wstring& name);
        // 移除工作区及下属登记，不修改磁盘目录和历史数据库。
        // Args: id: 已登记工作区 ID。
        // Raises: std::invalid_argument: 工作区不存在；std::logic_error: 存在活动会话。
        void RemoveWorkspace(const std::wstring& id);
        // 返回登记项快照。
        // Returns: 工作区列表。
        std::vector<Workspace> Workspaces() const;
        // 登记工作区的客户端，同种类返回原登记项。
        // Args: client: 工作区存在、路径非空且 ID 全局唯一的客户端。
        // Returns: 新建或已有客户端。
        // Raises: std::invalid_argument 或 Windows API 错误。
        Client AddClient(Client client);
        // 移除指定项目的 Agent 及其会话登记，保留磁盘原生会话和历史数据库。
        // Args: workspaceId/clientId: 已登记的项目和客户端身份。
        // Returns: 无。Raises: invalid_argument: 归属不匹配；logic_error: 存在活动会话。
        void RemoveClient(const std::wstring& workspaceId, const std::wstring& clientId);
        // 查询指定工作区的客户端快照。
        // Args: workspaceId: 已登记工作区 ID。
        // Returns: 此工作区的客户端列表。
        // Raises: std::invalid_argument: 工作区不存在。
        std::vector<Client> Clients(const std::wstring& workspaceId) const;
        // 按目标顺序重排指定工作区的 Agent 分组，要求与现有集合一一对应。
        // Args: workspaceId: 工作区 ID；orderedClientIds: 目标顺序。
        // Raises: std::invalid_argument: 工作区不存在或客户端集合不匹配。
        void ReorderClients(const std::wstring& workspaceId, const std::vector<std::wstring>& orderedClientIds);
        // 登记会话并返回快照。
        // Args: session: 工作区存在、名称非空、状态合法且 ID 全局唯一的会话；非空客户端须属于同一工作区。
        // Returns: 已登记会话，空 ID 自动生成。
        // Raises: std::invalid_argument: 参数无效或活动会话被归档；Windows API 错误。
        Session AddSession(Session session);
        // 查询指定工作区的会话快照。
        // Args: workspaceId: 已登记工作区 ID。
        // Returns: 此工作区的会话列表。
        // Raises: std::invalid_argument: 工作区不存在。
        std::vector<Session> Sessions(const std::wstring& workspaceId) const;
        // 重命名会话，保留身份与状态。
        // Args: id: 已登记会话 ID。name: 非空名称。
        // Raises: std::invalid_argument: 会话不存在或名称为空。
        void RenameSession(const std::wstring& id, const std::wstring& name);
        // 设置项目的固定状态。Args: id 为项目身份，pinned 为目标状态。Raises: 项目不存在。
        void SetWorkspacePinned(const std::wstring& id, bool pinned);
        // 将项目移动到同组目标行前后，保留置顶项目原有的普通位置。
        // Args: id 为源项目，anchor 为目标项目，after 表示插入其后，pinned 为拖动时所在组。
        // Returns: 顺序是否变化。Raises: 项目不存在或所在组已改变。
        bool MoveWorkspace(const std::wstring& id, const std::wstring& anchor, bool after, bool pinned);
        // 设置项目内会话置顶顺序，重复置顶保持原位。
        // Args: workspaceId、clientId、id 为登记身份，pinned 为目标状态。Returns: 无。Raises: 目标不存在或顺序溢出。
        void SetSessionPinned(const std::wstring& workspaceId, const std::wstring& clientId, const std::wstring& id, bool pinned);
        // 记录原生目录提供的时间。Args: id 为会话身份，createdAt/updatedAt 为 UTC 毫秒，0 表示缺失。Raises: 会话不存在。
        void SetSessionTimes(const std::wstring& id, uint64_t createdAt, uint64_t updatedAt);
        // 将正式 source 身份一次绑定到固定应用会话；拒绝跨项目、客户端或重新绑定。
        // Args: id/workspaceId/clientId: 原绑定；nativeId: 正式来源 ID。 Returns: 无。 Raises: invalid_argument 身份不符。
        void BindNativeSession(const std::wstring& id, const std::wstring& workspaceId, const std::wstring& clientId, const std::wstring& nativeId);
        // 原子合并同来源非活动历史，保留原创建身份。Args: 参数为精确绑定。Returns: 被合并 ID。Raises: 身份错误或活动冲突，失败不修改。
        std::vector<std::wstring> MergeNativeSession(const std::wstring& id, const std::wstring& workspaceId, const std::wstring& clientId, const std::wstring& nativeId);
        // 更新会话状态，归档会话不可恢复活动状态。
        // Args: id: 已登记会话 ID。state: 合法状态。
        // Raises: std::invalid_argument: 参数无效；std::logic_error: 归档会话请求活动状态。
        void SetState(const std::wstring& id, SessionState state);
        // 移除未绑定原生身份的临时会话。Args: id: 会话身份。Returns: 是否移除。
        bool DiscardUnboundSession(const std::wstring& id);
        // 归档退出或失败的会话，重复归档幂等。
        // Args: id: 已登记会话 ID；catalogHidden: 是否由完整同步隐藏。
        // Raises: std::invalid_argument: 会话不存在；std::logic_error: 会话活动中。
        void Archive(const std::wstring& id, bool catalogHidden = false);
        // 恢复调用者确认由目录扫描隐藏的非活动历史，保留身份和名称。
        // Args: id/workspaceId/clientId/nativeId: 精确原绑定。Returns: 无。Raises: invalid_argument 绑定不符；logic_error 活动或未归档。
        void RestoreCatalogSession(const std::wstring& id, const std::wstring& workspaceId, const std::wstring& clientId, const std::wstring& nativeId);
    private:
        // 读取并验证版本一快照，成功后一次替换登记。
        // Raises: std::invalid_argument: 快照无效；Windows API 错误。
        void Load();
        std::vector<Session> _sessions;
        std::vector<Client> _clients;
        std::wstring _statePath;
        std::vector<Workspace> _workspaces;
        std::vector<FILE_ID_INFO> _identities;
    };
}

#include "pch.h"
#include "DockStore.h"
#include <stdexcept>
using namespace agent_dock;
DockStore::DockStore(std::wstring statePath) : _statePath(std::move(statePath)) { Load(); }
// 打开实际目录并按卷与文件标识登记，解析最终路径作为显示路径。
// Args: path: 现有目录路径。name: 非空工作区名称。
// Returns: 新建或已经登记的工作区。
// Raises: std::invalid_argument 或 wil::ResultException。
Workspace DockStore::AddWorkspace(const std::wstring& path, const std::wstring& name)
{
    if (name.empty())
    {
        throw std::invalid_argument("Workspace name must not be empty");
    }
    wil::unique_handle directory{ CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr) };
    THROW_LAST_ERROR_IF(!directory);
    FILE_STANDARD_INFO standard{};
    THROW_IF_WIN32_BOOL_FALSE(GetFileInformationByHandleEx(directory.get(), FileStandardInfo, &standard, sizeof(standard)));
    if (!standard.Directory)
    {
        throw std::invalid_argument("Workspace path must be a directory");
    }
    FILE_ID_INFO identity{};
    THROW_IF_WIN32_BOOL_FALSE(GetFileInformationByHandleEx(directory.get(), FileIdInfo, &identity, sizeof(identity)));
    for (size_t i = 0; i < _identities.size(); ++i)
    {
        if (_identities[i].VolumeSerialNumber == identity.VolumeSerialNumber &&
            memcmp(&_identities[i].FileId, &identity.FileId, sizeof(identity.FileId)) == 0)
        {
            return _workspaces[i];
        }
    }
    const auto length = GetFinalPathNameByHandleW(directory.get(), nullptr, 0, FILE_NAME_NORMALIZED);
    THROW_LAST_ERROR_IF(length == 0);
    std::wstring normalized(length, L'\0');
    const auto written = GetFinalPathNameByHandleW(directory.get(), normalized.data(), length, FILE_NAME_NORMALIZED);
    THROW_LAST_ERROR_IF(written == 0);
    THROW_HR_IF(E_UNEXPECTED, written >= length);
    normalized.resize(written);
    GUID guid{};
    THROW_IF_FAILED(CoCreateGuid(&guid));
    wchar_t id[39]{};
    THROW_HR_IF(E_UNEXPECTED, StringFromGUID2(guid, id, ARRAYSIZE(id)) == 0);
    Workspace workspace{ id, name, std::move(normalized) };
    _identities.reserve(_identities.size() + 1);
    _workspaces.push_back(workspace);
    _identities.push_back(identity);
    return workspace;
}
std::vector<Workspace> DockStore::Workspaces() const
{
    auto result = _workspaces;
    std::stable_sort(result.begin(), result.end(), [](const Workspace& left, const Workspace& right) {
        if (left.pinned != right.pinned) return left.pinned;
        return left.pinOrder > right.pinOrder;
    });
    return result;
}
// 校验会话归属、状态及唯一身份，必要时生成会话 ID。
// Args: session: 待登记会话。
// Returns: 已登记会话快照。
// Raises: std::invalid_argument: 参数无效；wil::ResultException: 生成身份失败。
Session DockStore::AddSession(Session session)
{
    const auto clients = Clients(session.workspaceId);
    if (!session.clientId.empty() && std::none_of(clients.begin(), clients.end(), [&](const auto& client) { return client.id == session.clientId; }))
    {
        throw std::invalid_argument("Unknown workspace client");
    }
    if (session.name.empty())
    {
        throw std::invalid_argument("Session name must not be empty");
    }
    switch (session.state)
    {
    case SessionState::Starting:
    case SessionState::Running:
        if (session.archived)
        {
            throw std::invalid_argument("Active session must not be archived");
        }
        break;
    case SessionState::Exited:
    case SessionState::Failed:
        break;
    default:
        throw std::invalid_argument("Unknown session state");
    }
    if (!session.id.empty() && std::any_of(_sessions.begin(), _sessions.end(), [&](const auto& existing) { return existing.id == session.id; }))
    {
        throw std::invalid_argument("Session ID already exists");
    }
    if (session.id.empty())
    {
        GUID guid{};
        THROW_IF_FAILED(CoCreateGuid(&guid));
        wchar_t id[39]{};
        THROW_HR_IF(E_UNEXPECTED, StringFromGUID2(guid, id, ARRAYSIZE(id)) == 0);
        session.id = id;
    }
    _sessions.push_back(session);
    return session;
}
void DockStore::SetWorkspacePinned(const std::wstring& id, bool pinned)
{
    const auto workspace = std::find_if(_workspaces.begin(), _workspaces.end(), [&](const auto& item) { return item.id == id; });
    if (workspace == _workspaces.end()) throw std::invalid_argument("Unknown workspace");
    if (workspace->pinned == pinned) return;
    const auto newest = std::ranges::max_element(_workspaces, {}, &Workspace::pinOrder)->pinOrder;
    if (pinned && newest == UINT64_MAX) throw std::overflow_error("Workspace pin order");
    workspace->pinOrder = pinned ? newest + 1 : 0;
    workspace->pinned = pinned;
}

bool DockStore::MoveWorkspace(const std::wstring& id, const std::wstring& anchor, bool after, bool pinned)
{
    std::vector<size_t> slots;
    for (size_t i = 0; i < _workspaces.size(); ++i)
        if (_workspaces[i].pinned == pinned) slots.push_back(i);
    if (pinned)
        std::stable_sort(slots.begin(), slots.end(), [&](size_t a, size_t b) {
            return _workspaces[a].pinOrder > _workspaces[b].pinOrder;
        });
    const auto identity = [&](size_t slot) -> const std::wstring& { return _workspaces[slot].id; };
    const auto source = std::ranges::find(slots, id, identity);
    const auto target = std::ranges::find(slots, anchor, identity);
    if (source == slots.end() || target == slots.end()) throw std::invalid_argument("Workspace group changed");
    if (source == target) return false;
    const auto destination = target + (after ? 1 : 0) - (source < target ? 1 : 0);
    if (source == destination) return false;
    // 置顶组仅调整显示次序，普通组连同对应的目录身份在原槽位间交换。
    for (auto it = source; it != destination;)
    {
        const auto next = it + (it < destination ? 1 : -1);
        if (pinned) std::iter_swap(it, next);
        else
        {
            std::swap(_workspaces[*it], _workspaces[*next]);
            std::swap(_identities[*it], _identities[*next]);
        }
        it = next;
    }
    if (pinned)
        for (size_t i = 0; i < slots.size(); ++i) _workspaces[slots[i]].pinOrder = slots.size() - i;
    return true;
}
void DockStore::SetSessionPinned(const std::wstring& workspaceId, const std::wstring& clientId, const std::wstring& id, bool pinned)
{
    const auto target = std::ranges::find(_sessions, id, &Session::id);
    if (target == _sessions.end() || target->workspaceId != workspaceId || target->clientId != clientId || target->archived)
        throw std::invalid_argument("Unknown session");
    if (!pinned)
    {
        target->pinOrder = 0;
        return;
    }
    if (target->pinOrder) return;
    uint64_t newest{};
    for (const auto& item : _sessions)
        if (item.workspaceId == workspaceId) newest = (std::max)(newest, item.pinOrder);
    if (newest == UINT64_MAX) throw std::overflow_error("Session pin order");
    target->pinOrder = newest + 1;
}
void DockStore::SetSessionTimes(const std::wstring& id, uint64_t createdAt, uint64_t updatedAt)
{
    const auto session = std::find_if(_sessions.begin(), _sessions.end(), [&](const auto& item) { return item.id == id; });
    if (session == _sessions.end()) throw std::invalid_argument("Unknown session");
    if (createdAt) session->createdAt = createdAt;
    if (updatedAt) session->updatedAt = updatedAt;
}
void DockStore::RenameSession(const std::wstring& id, const std::wstring& name)
{
    const auto session = std::find_if(_sessions.begin(), _sessions.end(), [&](const auto& item) { return item.id == id; });
    if (session == _sessions.end() || name.empty())
    {
        throw std::invalid_argument("Unknown session or empty name");
    }
    session->name = name;
}
// 校验状态与归档约束后更新会话，不限制其他状态转换。
// Args: id: 已登记会话 ID。state: Starting、Running、Exited 或 Failed。
// Raises: std::invalid_argument: 会话或状态无效；std::logic_error: 归档会话请求活动状态。
void DockStore::BindNativeSession(const std::wstring& id, const std::wstring& workspaceId, const std::wstring& clientId, const std::wstring& nativeId)
{
    auto session = std::find_if(_sessions.begin(), _sessions.end(), [&](const auto& item) { return item.id == id; });
    if (nativeId.empty() || nativeId.size() > 128 || session == _sessions.end() || session->workspaceId != workspaceId || session->clientId != clientId ||
        (!session->nativeId.empty() && session->nativeId != nativeId)) throw std::invalid_argument{"Native session binding mismatch"};
    session->nativeId = nativeId;
}
std::vector<std::wstring> DockStore::MergeNativeSession(const std::wstring& id, const std::wstring& workspaceId, const std::wstring& clientId, const std::wstring& nativeId)
{
    auto candidate = *this;
    candidate.BindNativeSession(id, workspaceId, clientId, nativeId);
    const auto anchor = std::ranges::find(candidate._sessions, id, &Session::id);
    std::vector<std::wstring> removed;
    for (const auto& s : candidate._sessions)
        if (s.id != id && s.workspaceId == workspaceId && s.clientId == clientId && s.nativeId == nativeId)
        {
            if (s.state == SessionState::Starting || s.state == SessionState::Running)
                throw std::logic_error{"Active native identity conflict"};
            anchor->updatedAt = (std::max)(anchor->updatedAt, s.updatedAt);
            anchor->pinOrder = (std::max)(anchor->pinOrder, s.pinOrder);
            removed.push_back(s.id);
        }
    std::erase_if(candidate._sessions, [&](const auto& s) { return std::find(removed.begin(), removed.end(), s.id) != removed.end(); });
    _sessions = std::move(candidate._sessions);
    return removed;
}
void DockStore::SetState(const std::wstring& id, SessionState state)
{
    const auto session = std::find_if(_sessions.begin(), _sessions.end(), [&](const auto& item) { return item.id == id; });
    if (session == _sessions.end())
    {
        throw std::invalid_argument("Unknown session");
    }
    switch (state)
    {
    case SessionState::Starting:
    case SessionState::Running:
        if (session->archived)
        {
            throw std::logic_error("Archived session cannot become active");
        }
        break;
    case SessionState::Exited:
    case SessionState::Failed:
        break;
    default:
        throw std::invalid_argument("Unknown session state");
    }
    session->state = state;
}
bool DockStore::DiscardUnboundSession(const std::wstring& id)
{
    return std::erase_if(_sessions, [&](const auto& session) { return session.id == id && session.nativeId.empty(); }) != 0;
}
void DockStore::RestoreCatalogSession(const std::wstring& id, const std::wstring& workspaceId, const std::wstring& clientId, const std::wstring& nativeId)
{
    const auto session=std::find_if(_sessions.begin(),_sessions.end(),[&](const auto& item){return item.id==id;});
    if(session==_sessions.end() || nativeId.empty() || session->workspaceId!=workspaceId || session->clientId!=clientId || session->nativeId!=nativeId)
        throw std::invalid_argument("Catalog binding mismatch");
    if(!session->archived || (session->state!=SessionState::Exited && session->state!=SessionState::Failed))
        throw std::logic_error("Catalog session is not archived history");
    session->archived=false;
    session->catalogHidden=false;
}
void DockStore::Archive(const std::wstring& id, bool catalogHidden)
{
    const auto session = std::find_if(_sessions.begin(), _sessions.end(), [&](const auto& item) { return item.id == id; });
    if (session == _sessions.end())
    {
        throw std::invalid_argument("Unknown session");
    }
    if (session->state != SessionState::Exited && session->state != SessionState::Failed)
    {
        throw std::logic_error("Active session cannot be archived");
    }
    session->archived = true;
    session->catalogHidden = catalogHidden;
}
std::vector<Session> DockStore::Sessions(const std::wstring& workspaceId) const
{
    if (std::none_of(_workspaces.begin(), _workspaces.end(), [&](const auto& workspace) { return workspace.id == workspaceId; }))
    {
        throw std::invalid_argument("Unknown workspace");
    }
    std::vector<Session> result;
    for (const auto& session : _sessions)
    {
        if (session.workspaceId == workspaceId)
        {
            result.push_back(session);
        }
    }
    return result;
}
// 校验登记请求并保持工作区内客户端种类唯一。
// Args: client: 待登记客户端。
// Returns: 新建或原有客户端。
// Raises: std::invalid_argument: 工作区、种类、路径或 ID 无效。
Client DockStore::AddClient(Client client)
{
    Clients(client.workspaceId);
    switch (client.kind)
    {
    case AgentKind::Codex:
    case AgentKind::ClaudeCode:
    case AgentKind::OpenCode:
    case AgentKind::Pi:
    case AgentKind::Dsh:
    case AgentKind::Antigravity:
        break;
    default:
        throw std::invalid_argument("Unknown client kind");
    }
    if (client.executable.empty())
    {
        throw std::invalid_argument("Client executable must not be empty");
    }
    for (const auto& existing : _clients)
    {
        if (!client.id.empty() && existing.id == client.id &&
            (existing.workspaceId != client.workspaceId || existing.kind != client.kind))
        {
            throw std::invalid_argument("Client ID already exists");
        }
    }
    for (const auto& existing : _clients)
    {
        if (existing.workspaceId == client.workspaceId && existing.kind == client.kind)
        {
            return existing;
        }
    }
    if (client.id.empty())
    {
        GUID guid{};
        THROW_IF_FAILED(CoCreateGuid(&guid));
        wchar_t id[39]{};
        THROW_HR_IF(E_UNEXPECTED, StringFromGUID2(guid, id, ARRAYSIZE(id)) == 0);
        client.id = id;
    }
    _clients.push_back(client);
    return client;
}
// 验证归属和会话状态后移除登记，不访问原生 CLI 的磁盘文件。
// Args: workspaceId/clientId: 项目与 Agent 身份。Returns: 无。Raises: 参数或活动状态错误。
void DockStore::RemoveClient(const std::wstring& workspaceId, const std::wstring& clientId)
{
    const auto client = std::find_if(_clients.begin(), _clients.end(), [&](const auto& entry) {
        return entry.id == clientId && entry.workspaceId == workspaceId;
    });
    if (client == _clients.end()) throw std::invalid_argument{"Unknown workspace client"};
    if (std::any_of(_sessions.begin(), _sessions.end(), [&](const auto& session) {
        return session.clientId == clientId && (session.state == SessionState::Starting || session.state == SessionState::Running);
    })) throw std::logic_error{"Client has active sessions"};
    std::erase_if(_sessions, [&](const auto& session) { return session.clientId == clientId; });
    _clients.erase(client);
}

std::vector<Client> DockStore::Clients(const std::wstring& workspaceId) const
{
    const auto workspace = std::find_if(_workspaces.begin(), _workspaces.end(), [&](const auto& item) { return item.id == workspaceId; });
    if (workspace == _workspaces.end())
    {
        throw std::invalid_argument("Unknown workspace");
    }
    std::vector<Client> result;
    for (const auto& client : _clients)
    {
        if (client.workspaceId == workspaceId)
        {
            result.push_back(client);
        }
    }
    return result;
}
void DockStore::ReorderClients(const std::wstring& workspaceId, const std::vector<std::wstring>& orderedClientIds)
{
    const auto workspace = std::find_if(_workspaces.begin(), _workspaces.end(), [&](const auto& item) { return item.id == workspaceId; });
    if (workspace == _workspaces.end())
    {
        throw std::invalid_argument("Unknown workspace");
    }
    std::vector<size_t> slots;
    for (size_t i = 0; i < _clients.size(); ++i)
    {
        if (_clients[i].workspaceId == workspaceId) slots.push_back(i);
    }
    if (slots.size() != orderedClientIds.size())
    {
        throw std::invalid_argument("Client reorder count mismatch");
    }
    std::vector<Client> reordered;
    reordered.reserve(slots.size());
    for (const auto& id : orderedClientIds)
    {
        if (std::ranges::any_of(reordered, [&](const auto& item) { return item.id == id; }))
        {
            throw std::invalid_argument("Duplicate client ID in reorder");
        }
        const auto found = std::find_if(slots.begin(), slots.end(), [&](size_t slot) { return _clients[slot].id == id; });
        if (found == slots.end())
        {
            throw std::invalid_argument("Unknown client ID in reorder");
        }
        reordered.push_back(_clients[*found]);
    }
    for (size_t i = 0; i < slots.size(); ++i)
    {
        _clients[slots[i]] = std::move(reordered[i]);
    }
}
void DockStore::RenameWorkspace(const std::wstring& id, const std::wstring& name)
{
    const auto workspace = std::find_if(_workspaces.begin(), _workspaces.end(), [&](const auto& item) { return item.id == id; });
    if (workspace == _workspaces.end() || name.empty())
    {
        throw std::invalid_argument("Unknown workspace or empty name");
    }
    workspace->name = name;
}
// 先校验活动会话，再以不分配内存的擦除维护登记和目录身份索引。
// Args: id: 已登记工作区 ID。
// Raises: std::invalid_argument: 工作区不存在；std::logic_error: 存在活动会话。
void DockStore::RemoveWorkspace(const std::wstring& id)
{
    const auto workspace = std::find_if(_workspaces.begin(), _workspaces.end(), [&](const auto& item) { return item.id == id; });
    if (workspace == _workspaces.end())
    {
        throw std::invalid_argument("Unknown workspace");
    }
    if (std::any_of(_sessions.begin(), _sessions.end(), [&](const auto& session) {
        return session.workspaceId == id && (session.state == SessionState::Starting || session.state == SessionState::Running);
    }))
    {
        throw std::logic_error("Workspace is busy");
    }
    static_assert(std::is_nothrow_move_assignable_v<Session>);
    static_assert(std::is_nothrow_move_assignable_v<Client>);
    static_assert(std::is_nothrow_move_assignable_v<Workspace>);
    const auto index = std::distance(_workspaces.begin(), workspace);
    std::erase_if(_sessions, [&](const auto& session) { return session.workspaceId == id; });
    std::erase_if(_clients, [&](const auto& client) { return client.workspaceId == id; });
    _identities.erase(_identities.begin() + index);
    _workspaces.erase(workspace);
}

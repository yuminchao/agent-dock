#include "pch.h"
#include "DockStore.h"
#include <AgentDockLog.h>
#include <stdexcept>
#include <filesystem>
#include <json/json.h>

namespace
{
    // 判断是否为尚未保存到 Codex 原生目录的临时会话。
    // Args: session: 会话记录。clients: 对应的 Agent 登记。Returns: 是否只应保留在内存。
    bool IsUnboundCodexSession(const agent_dock::Session& session, const std::vector<agent_dock::Client>& clients)
    {
        return session.nativeId.empty() && std::any_of(clients.begin(), clients.end(), [&](const auto& client) {
            return client.kind == agent_dock::AgentKind::Codex && client.id == session.clientId &&
                   client.workspaceId == session.workspaceId;
        });
    }
}

// 序列化当前登记并在同一目录原子替换状态文件。
// Returns:
//     完整快照已保存，内存登记不变。
// Raises:
//     std::invalid_argument: 路径为空；std::length_error: 快照超过 16 MiB；
//     wil::ResultException: 创建、写入、同步或替换失败。
void agent_dock::DockStore::Save() const
{
    diagnostics::Log(diagnostics::Level::Debug, "store", "save-start", L"workspaces=" + std::to_wstring(_workspaces.size()) + L" agents=" + std::to_wstring(_clients.size()) + L" sessions=" + std::to_wstring(_sessions.size()));
    if (_statePath.empty())
    {
        throw std::invalid_argument("State path must not be empty");
    }
    Json::Value snapshot{ Json::objectValue };
    snapshot["version"] = 1;
    snapshot["workspaces"] = Json::Value{ Json::arrayValue };
    snapshot["clients"] = Json::Value{ Json::arrayValue };
    snapshot["sessions"] = Json::Value{ Json::arrayValue };
    static constexpr char digits[] = "0123456789abcdef";
    for (size_t index = 0; index < _workspaces.size(); ++index)
    {
        const auto& workspace = _workspaces[index];
        const auto& identity = _identities.at(index);
        Json::Value item{ Json::objectValue };
        item["id"] = winrt::to_string(workspace.id);
        item["name"] = winrt::to_string(workspace.name);
        item["path"] = winrt::to_string(workspace.path);
        item["volume"] = static_cast<Json::UInt64>(identity.VolumeSerialNumber);
        std::string fileId;
        fileId.reserve(32);
        for (const auto byte : identity.FileId.Identifier)
        {
            fileId.push_back(digits[byte >> 4]);
            fileId.push_back(digits[byte & 15]);
        }
        item["fileId"] = std::move(fileId);
        if (workspace.pinned) item["pinned"] = true;
        snapshot["workspaces"].append(std::move(item));
    }
    for (const auto& client : _clients)
    {
        Json::Value item{ Json::objectValue };
        item["id"] = winrt::to_string(client.id);
        item["workspaceId"] = winrt::to_string(client.workspaceId);
        item["executable"] = winrt::to_string(client.executable);
        item["distribution"] = winrt::to_string(client.distribution);
        item["kind"] = static_cast<int>(client.kind);
        snapshot["clients"].append(std::move(item));
    }
    for (const auto& session : _sessions)
    {
        if (IsUnboundCodexSession(session, _clients)) continue;
        Json::Value item{ Json::objectValue };
        item["id"] = winrt::to_string(session.id);
        item["workspaceId"] = winrt::to_string(session.workspaceId);
        item["clientId"] = winrt::to_string(session.clientId);
        item["name"] = winrt::to_string(session.name);
        item["nativeId"] = winrt::to_string(session.nativeId);
        item["state"] = static_cast<int>(session.state);
        item["archived"] = session.archived;
        if (session.catalogHidden) item["catalogHidden"] = true;
        if (session.createdAt) item["createdAt"] = Json::UInt64{session.createdAt};
        if (session.updatedAt) item["updatedAt"] = Json::UInt64{session.updatedAt};
        if (session.surface == SessionSurface::CodexChat) item["surface"] = "codexChat";
        if (!session.memoryReceipt.empty()) item["memoryReceipt"] = session.memoryReceipt;
        snapshot["sessions"].append(std::move(item));
    }
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    writer["emitUTF8"] = true;
    const auto bytes = Json::writeString(writer, snapshot);
    constexpr size_t maximumBytes = 16 * 1024 * 1024;
    if (bytes.size() > maximumBytes)
    {
        throw std::length_error("State snapshot exceeds 16 MiB");
    }
    const auto target = std::filesystem::absolute(std::filesystem::path{ _statePath });
    GUID guid{};
    THROW_IF_FAILED(CoCreateGuid(&guid));
    wchar_t suffix[39]{};
    THROW_HR_IF(E_UNEXPECTED, StringFromGUID2(guid, suffix, ARRAYSIZE(suffix)) == 0);
    const auto temporary = target.parent_path() / (std::wstring{ suffix } + L".tmp");
    wil::unique_handle output{ CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr) };
    THROW_LAST_ERROR_IF(!output);
    const auto cleanup = wil::scope_exit([&] {
        output.reset();
        DeleteFileW(temporary.c_str());
    });
    size_t offset = 0;
    while (offset < bytes.size())
    {
        DWORD written{};
        const auto remaining = static_cast<DWORD>(bytes.size() - offset);
        THROW_IF_WIN32_BOOL_FALSE(WriteFile(output.get(), bytes.data() + offset, remaining, &written, nullptr));
        THROW_HR_IF(E_FAIL, written == 0);
        offset += written;
    }
    THROW_IF_WIN32_BOOL_FALSE(FlushFileBuffers(output.get()));
    output.reset();
    if (ReplaceFileW(target.c_str(), temporary.c_str(), nullptr, 0, nullptr, nullptr))
    {
        return;
    }
    const auto replaceError = GetLastError();
    if (replaceError != ERROR_FILE_NOT_FOUND)
    {
        THROW_WIN32(replaceError);
    }
    // 不覆盖并发创建的目标；存在时只走有旧文件保障的 ReplaceFile。
    THROW_IF_WIN32_BOOL_FALSE(MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH));
}

// 验证完整快照后恢复登记；活动状态转为退出，不写回文件。
// Raises: std::invalid_argument: 格式或关系无效；std::length_error: 文件过大；Windows API 错误。
void agent_dock::DockStore::Load()
{
    diagnostics::Log(diagnostics::Level::Debug, "store", "load-start");
    if (_statePath.empty()) return;
    wil::unique_handle input{ CreateFileW(_statePath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr) };
    if (!input)
    {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return;
        THROW_WIN32(error);
    }
    LARGE_INTEGER size{};
    THROW_IF_WIN32_BOOL_FALSE(GetFileSizeEx(input.get(), &size));
    if (size.QuadPart > 16 * 1024 * 1024) throw std::length_error("State exceeds 16 MiB");
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD count{};
    THROW_IF_WIN32_BOOL_FALSE(ReadFile(input.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr));
    if (count != bytes.size()) throw std::invalid_argument("Incomplete state read");
    if (!bytes.empty() && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0) == 0)
        throw std::invalid_argument("Invalid UTF8");
    Json::CharReaderBuilder builder;
    builder["rejectDupKeys"] = true;
    builder["failIfExtra"] = true;
    builder["allowComments"] = false;
    builder["allowTrailingCommas"] = false;
    builder["strictRoot"] = true;
    Json::Value root;
    std::string errors;
    const auto reader = std::unique_ptr<Json::CharReader>(builder.newCharReader());
    const auto require = [](bool valid) { if (!valid) throw std::invalid_argument("Invalid state snapshot"); };
    const auto integer = [](const Json::Value& value) { return value.type() == Json::intValue || value.type() == Json::uintValue; };
    require(reader->parse(bytes.data(), bytes.data() + bytes.size(), &root, &errors));
    require(root.isObject() && integer(root["version"]) && root["version"].isInt() && root["version"].asInt() == 1);
    for (const auto key : { "workspaces", "clients", "sessions" }) require(root[key].isArray());
    const auto string = [&](const Json::Value& value, const char* key, bool nonempty = true) {
        require(value.isObject() && value[key].isString());
        const auto text = value[key].asString();
        require(text.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0) != 0);
        const auto result = winrt::to_hstring(text);
        require(!nonempty || !result.empty());
        return std::wstring{ result };
    };
    std::vector<Workspace> workspaces;
    std::vector<FILE_ID_INFO> identities;
    std::vector<Client> clients;
    std::vector<Session> sessions;
    std::vector<std::wstring> ids;
    const auto unique = [&](const std::wstring& id) { require(std::find(ids.begin(), ids.end(), id) == ids.end()); ids.push_back(id); };
    const auto workspaceExists = [&](const std::wstring& id) { return std::any_of(workspaces.begin(), workspaces.end(), [&](const auto& w) { return w.id == id; }); };
    for (const auto& item : root["workspaces"])
    {
        Workspace workspace{ string(item, "id"), string(item, "name"), string(item, "path") };
        require(!item.isMember("pinned") || item["pinned"].isBool());
        workspace.pinned = item.get("pinned", false).asBool();
        unique(workspace.id);
        require(integer(item["volume"]) && item["volume"].isUInt64());
        const auto hex = string(item, "fileId");
        require(hex.size() == 32);
        FILE_ID_INFO identity{};
        identity.VolumeSerialNumber = item["volume"].asUInt64();
        const auto nibble = [&](wchar_t c) -> unsigned char { require((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F')); return static_cast<unsigned char>(c <= L'9' ? c - L'0' : (c | 32) - L'a' + 10); };
        for (size_t i = 0; i < 16; ++i) identity.FileId.Identifier[i] = static_cast<unsigned char>((nibble(hex[i * 2]) << 4) | nibble(hex[i * 2 + 1]));
        require(std::none_of(identities.begin(), identities.end(), [&](const auto& old) { return old.VolumeSerialNumber == identity.VolumeSerialNumber && memcmp(&old.FileId, &identity.FileId, sizeof(identity.FileId)) == 0; }));
        workspaces.push_back(std::move(workspace));
        identities.push_back(identity);
    }
    ids.clear();
    for (const auto& item : root["clients"])
    {
        require(item.isObject());
        require(integer(item["kind"]) && item["kind"].isInt() && item["kind"].asInt() >= 0 && item["kind"].asInt() <= static_cast<int>(AgentKind::Antigravity));
        Client client{ string(item, "id"), string(item, "workspaceId"), string(item, "executable"), string(item, "distribution", false), static_cast<AgentKind>(item["kind"].asInt()) };
        unique(client.id);
        require(workspaceExists(client.workspaceId));
        require(std::none_of(clients.begin(), clients.end(), [&](const auto& old) { return old.workspaceId == client.workspaceId && old.kind == client.kind; }));
        clients.push_back(std::move(client));
    }
    ids.clear();
    for (const auto& item : root["sessions"])
    {
        require(item.isObject());
        require(integer(item["state"]) && item["state"].isInt() && item["state"].asInt() >= 0 && item["state"].asInt() <= 3 && item["archived"].isBool());
        Session session{ string(item, "id"), string(item, "workspaceId"), string(item, "clientId", false), string(item, "name"), string(item, "nativeId", false), static_cast<SessionState>(item["state"].asInt()), item["archived"].asBool() };
        const auto created = item.get("createdAt", Json::UInt64{0});
        require(created.isUInt64());
        session.createdAt = created.asUInt64();
        const auto updated = item.get("updatedAt", Json::UInt64{0});
        require(updated.isUInt64());
        session.updatedAt = updated.asUInt64();
        const auto hidden = item.get("catalogHidden", false);
        require(hidden.isBool() && (!hidden.asBool() || session.archived));
        session.catalogHidden = hidden.asBool();
        if (item.isMember("surface"))
        {
            require(item["surface"].isString() && item["surface"].asString() == "codexChat");
            require(std::any_of(clients.begin(), clients.end(), [&](const auto& client) {
                return client.id == session.clientId && client.workspaceId == session.workspaceId && client.kind == AgentKind::Codex;
            }));
            session.surface = SessionSurface::CodexChat;
        }
        if (item.isMember("memoryReceipt"))
        {
            require(session.surface == SessionSurface::CodexChat && !session.nativeId.empty() && item["memoryReceipt"].isString());
            session.memoryReceipt = item["memoryReceipt"].asString();
            require(IsChatMemoryReceipt(session.memoryReceipt));
        }
        unique(session.id);
        require(workspaceExists(session.workspaceId));
        require(session.clientId.empty() || std::any_of(clients.begin(), clients.end(), [&](const auto& client) { return client.id == session.clientId && client.workspaceId == session.workspaceId; }));
        const auto active = session.state == SessionState::Starting || session.state == SessionState::Running;
        require(!session.archived || !active);
        if (IsUnboundCodexSession(session, clients)) continue;
        if (active) session.state = SessionState::Exited;
        sessions.push_back(std::move(session));
    }
    _workspaces.swap(workspaces);
    _identities.swap(identities);
    _clients.swap(clients);
    _sessions.swap(sessions);
}

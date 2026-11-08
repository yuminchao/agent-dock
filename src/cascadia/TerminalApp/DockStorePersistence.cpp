#include "pch.h"
#include "DockStore.h"
#include <stdexcept>
#include <filesystem>
#include <json/json.h>

// 序列化当前登记并在同一目录原子替换状态文件。
// Returns:
//     完整快照已保存，内存登记不变。
// Raises:
//     std::invalid_argument: 路径为空；std::length_error: 快照超过 16 MiB；
//     wil::ResultException: 创建、写入、同步或替换失败。
void agent_dock::DockStore::Save() const
{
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
        Json::Value item{ Json::objectValue };
        item["id"] = winrt::to_string(session.id);
        item["workspaceId"] = winrt::to_string(session.workspaceId);
        item["clientId"] = winrt::to_string(session.clientId);
        item["name"] = winrt::to_string(session.name);
        item["nativeId"] = winrt::to_string(session.nativeId);
        item["state"] = static_cast<int>(session.state);
        item["archived"] = session.archived;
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

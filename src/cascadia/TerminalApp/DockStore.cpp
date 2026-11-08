#include "pch.h"
#include "DockStore.h"
#include <stdexcept>
using namespace agent_dock;
DockStore::DockStore(std::wstring statePath) : _statePath(std::move(statePath)) {}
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
std::vector<Workspace> DockStore::Workspaces() const { return _workspaces; }

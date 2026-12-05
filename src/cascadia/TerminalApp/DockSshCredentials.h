#pragma once

#include <wincred.h>

#pragma comment(lib, "Advapi32.lib")

namespace agent_dock::ssh
{
    inline constexpr wchar_t CredentialPrefix[] = L"AgentDock/SSH/";
    inline constexpr wchar_t CredentialVariable[] = L"AGENT_DOCK_SSH_CREDENTIAL";
    inline constexpr wchar_t PromptVariable[] = L"AGENT_DOCK_SSH_PASSWORD_PROMPT";

    // 读取当前用户的 SSH 凭据。Args: target: 凭据名。Returns: 由系统分配的记录或空值。
    inline auto ReadPassword(const std::wstring& target)
    {
        PCREDENTIALW record{};
        if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &record) && GetLastError() != ERROR_NOT_FOUND)
            THROW_LAST_ERROR();
        return wil::unique_any<PCREDENTIALW, decltype(&CredFree), CredFree>{ record };
    }

    // 查询密码是否存在。Args: target: 凭据名。Returns: 是否已保存。
    inline bool HasPassword(const std::wstring& target)
    {
        const auto record = ReadPassword(target);
        if (!record) return false;
        SecureZeroMemory(record.get()->CredentialBlob, record.get()->CredentialBlobSize);
        return true;
    }

    // 保存密码的 UTF-8 字节。Args: target: 凭据名。password: SSH 密码。Raises: 格式或系统存储错误。
    inline void SavePassword(const std::wstring& target, std::wstring_view password)
    {
        auto bytes = winrt::to_string(password);
        const auto clear = wil::scope_exit([&] { SecureZeroMemory(bytes.data(), bytes.size()); });
        if (bytes.empty() || bytes.size() > 1022 || bytes.find_first_of("\r\n") != std::string::npos ||
            bytes.find('\0') != std::string::npos)
            throw std::invalid_argument("SSH password");
        CREDENTIALW credential{};
        credential.Type = CRED_TYPE_GENERIC;
        credential.TargetName = const_cast<wchar_t*>(target.c_str());
        credential.CredentialBlobSize = static_cast<DWORD>(bytes.size());
        credential.CredentialBlob = reinterpret_cast<LPBYTE>(bytes.data());
        credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
        THROW_IF_WIN32_BOOL_FALSE(CredWriteW(&credential, 0));
    }

    // 清除 SSH 凭据。Args: target: 凭据名。Raises: 系统删除错误。
    inline void RemovePassword(const std::wstring& target)
    {
        if (!CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) && GetLastError() != ERROR_NOT_FOUND)
            THROW_LAST_ERROR();
    }
}

#pragma once

// 远程会话同步的 Windows 凭据管理、WebSocket 地址规范化与设备标识辅助工具。

#include <cstdio>
#include <objbase.h>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <wincred.h>

#pragma comment(lib, "Advapi32.lib")

namespace agent_dock::remote_sync
{
    inline constexpr wchar_t TokenCredentialTarget[] = L"AgentDock/RemoteSync/Token";

    namespace detail
    {
        inline std::wstring_view TrimWhitespace(std::wstring_view input) noexcept
        {
            const auto first = input.find_first_not_of(L" \t\r\n");
            if (first == std::wstring_view::npos)
                return {};
            const auto last = input.find_last_not_of(L" \t\r\n");
            return input.substr(first, last - first + 1);
        }
    }

    // 从 Windows 凭据管理器读取远程同步接入密钥的 UTF-8 内容，并在释放系统记录前擦除敏感内存。
    // Args: target: Windows 凭据目标名，默认为 TokenCredentialTarget。
    // Returns: 若凭据存在则返回 UTF-8 密钥字符串；未找到时返回 std::nullopt。
    // Raises: wil::ResultException（除 ERROR_NOT_FOUND 外的 Win32 读取错误）。
    inline std::optional<std::string> ReadToken(const std::wstring& target = TokenCredentialTarget)
    {
        PCREDENTIALW rawRecord{};
        if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &rawRecord))
        {
            if (GetLastError() == ERROR_NOT_FOUND)
                return std::nullopt;
            THROW_LAST_ERROR();
        }
        const wil::unique_any<PCREDENTIALW, decltype(&CredFree), CredFree> record{ rawRecord };
        const auto zeroBlob = wil::scope_exit([&] {
            if (record && record.get()->CredentialBlob && record.get()->CredentialBlobSize > 0)
                SecureZeroMemory(record.get()->CredentialBlob, record.get()->CredentialBlobSize);
        });
        if (!record || !record.get()->CredentialBlob || record.get()->CredentialBlobSize == 0)
            return std::nullopt;
        return std::string{
            reinterpret_cast<const char*>(record.get()->CredentialBlob),
            static_cast<size_t>(record.get()->CredentialBlobSize)
        };
    }

    // 查询远程同步接入密钥是否已保存在 Windows 凭据管理器中。
    // Args: target: Windows 凭据目标名，默认为 TokenCredentialTarget。
    // Returns: 已存在且非空返回 true，否则返回 false。
    // Raises: wil::ResultException（除 ERROR_NOT_FOUND 外的 Win32 读取错误）。
    inline bool HasToken(const std::wstring& target = TokenCredentialTarget)
    {
        PCREDENTIALW rawRecord{};
        if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &rawRecord))
        {
            if (GetLastError() == ERROR_NOT_FOUND)
                return false;
            THROW_LAST_ERROR();
        }
        const wil::unique_any<PCREDENTIALW, decltype(&CredFree), CredFree> record{ rawRecord };
        const auto exists = record && record.get()->CredentialBlob && record.get()->CredentialBlobSize > 0;
        if (exists)
            SecureZeroMemory(record.get()->CredentialBlob, record.get()->CredentialBlobSize);
        return exists;
    }

    // 校验并将远程同步接入密钥以 UTF-8 字节写入 Windows 凭据管理器，退出前擦除临时明文缓冲。
    // Args: token: 明文接入密钥（非空、UTF-8 长度不超过 1022 字节、不含换行与空字符）；target: 凭据目标名。
    // Returns: 无。
    // Raises: std::invalid_argument（密钥格式不合法）；wil::ResultException（系统写入失败）。
    inline void SaveToken(std::wstring_view token, const std::wstring& target = TokenCredentialTarget)
    {
        auto bytes = winrt::to_string(token);
        const auto clear = wil::scope_exit([&] {
            if (!bytes.empty())
                SecureZeroMemory(bytes.data(), bytes.size());
        });
        if (bytes.empty() || bytes.size() > 1022 ||
            bytes.find_first_of("\r\n") != std::string::npos ||
            bytes.find('\0') != std::string::npos)
        {
            throw std::invalid_argument("Remote sync token");
        }
        CREDENTIALW credential{};
        credential.Type = CRED_TYPE_GENERIC;
        credential.TargetName = const_cast<wchar_t*>(target.c_str());
        credential.CredentialBlobSize = static_cast<DWORD>(bytes.size());
        credential.CredentialBlob = reinterpret_cast<LPBYTE>(bytes.data());
        credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
        THROW_IF_WIN32_BOOL_FALSE(CredWriteW(&credential, 0));
    }

    // 从 Windows 凭据管理器删除远程同步接入密钥；若凭据原本不存在则静默忽略。
    // Args: target: Windows 凭据目标名，默认为 TokenCredentialTarget。
    // Returns: 无。
    // Raises: wil::ResultException（除 ERROR_NOT_FOUND 外的 Win32 删除错误）。
    inline void RemoveToken(const std::wstring& target = TokenCredentialTarget)
    {
        if (!CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) && GetLastError() != ERROR_NOT_FOUND)
            THROW_LAST_ERROR();
    }

    // 规范化用户输入的远程同步服务端地址为 Agent WebSocket 接入地址（自动转换协议并补齐 /ws/agent）。
    // Args: rawServerUrl: 原始服务端地址（支持 https://、http://、wss://、ws://）。
    // Returns: 规范化后的 wss:// 或 ws:// 地址；输入非法或缺少主机名时返回 std::nullopt。
    // Raises: 无。
    inline std::optional<std::wstring> NormalizeAgentWsUrl(std::wstring_view rawServerUrl)
    {
        const auto trimmed = detail::TrimWhitespace(rawServerUrl);
        if (trimmed.empty())
            return std::nullopt;

        const auto schemeSep = trimmed.find(L"://");
        if (schemeSep == std::wstring_view::npos || schemeSep == 0)
            return std::nullopt;

        std::wstring scheme;
        scheme.reserve(schemeSep);
        for (const wchar_t ch : trimmed.substr(0, schemeSep))
        {
            if (ch >= L'A' && ch <= L'Z')
                scheme.push_back(static_cast<wchar_t>(ch - L'A' + L'a'));
            else
                scheme.push_back(ch);
        }

        std::wstring wsScheme;
        if (scheme == L"https" || scheme == L"wss")
            wsScheme = L"wss";
        else if (scheme == L"http" || scheme == L"ws")
            wsScheme = L"ws";
        else
            return std::nullopt;

        auto rest = trimmed.substr(schemeSep + 3);
        if (rest.empty() || rest.find_first_of(L" \t\r\n") != std::wstring_view::npos)
            return std::nullopt;

        const auto slashPos = rest.find(L'/');
        const auto authority = slashPos == std::wstring_view::npos ? rest : rest.substr(0, slashPos);
        if (authority.empty() || authority.front() == L':')
            return std::nullopt;

        while (!rest.empty() && rest.back() == L'/')
            rest.remove_suffix(1);
        if (rest.empty())
            return std::nullopt;

        std::wstring normalized = wsScheme + L"://" + std::wstring{ rest };
        constexpr std::wstring_view agentPath{ L"/ws/agent" };
        if (!std::wstring_view{ normalized }.ends_with(agentPath))
            normalized += agentPath;

        return normalized;
    }

    // 为安全端点生成凭据名，十六进制保留路径大小写。
    // Args: url 为服务器地址。Returns: 凭据名，非安全地址返回空串。
    inline std::wstring DesktopTarget(std::wstring_view url)
    {
        const auto ws = NormalizeAgentWsUrl(url);
        if (!ws || !ws->starts_with(L"wss://") || ws->find_first_of(L"@?#\\") != ws->npos ||
            ws->find(L'\0') != ws->npos || ws->size() > 8000)
            return {};
        std::wstring target = L"AgentDock/Desktop/";
        for (const auto ch : *ws)
            for (int shift = 12; shift >= 0; shift -= 4)
                target += L"0123456789abcdef"[(ch >> shift) & 15];
        return target;
    }

    // 返回已有的非空设备标识，若为空则通过 CoCreateGuid 生成小写连字符格式 UUID。
    // Args: existing: 既有设备标识字符串。
    // Returns: 去空白后的已有标识或新生成的 36 字符小写 UUID。
    // Raises: wil::ResultException（CoCreateGuid 调用失败）。
    inline std::wstring EnsureDeviceId(std::wstring_view existing)
    {
        const auto trimmed = detail::TrimWhitespace(existing);
        if (!trimmed.empty())
            return std::wstring{ trimmed };

        GUID guid{};
        THROW_IF_FAILED(CoCreateGuid(&guid));
        wchar_t buffer[37]{};
        std::swprintf(
            buffer,
            ARRAYSIZE(buffer),
            L"%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
            guid.Data1,
            guid.Data2,
            guid.Data3,
            guid.Data4[0],
            guid.Data4[1],
            guid.Data4[2],
            guid.Data4[3],
            guid.Data4[4],
            guid.Data4[5],
            guid.Data4[6],
            guid.Data4[7]);
        return std::wstring{ buffer };
    }

    // 判断是否追加桌面头并禁用重定向。Args: token 为凭据值。Returns: 是否可发送。
    inline bool HasDesktopHeader(std::string_view token) noexcept
    {
        return !token.empty() && token.find_first_of("\r\n") == token.npos && token.find('\0') == token.npos;
    }

    // 生成跨窗口稳定的实例标识。Args: content 为终端内容编号，session 为连接标识。Returns: 进程内稳定的标识。
    inline std::wstring TerminalRunId(uint64_t content, std::wstring_view session)
    {
        static const auto process = EnsureDeviceId(L"");
        return process + L"/" + std::to_wstring(content) + L"/" + std::wstring{ session };
    }
}

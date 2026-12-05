#pragma once

#include <filesystem>
#include <fstream>
#include <json/json.h>
#include <shlobj.h>
#include <shellapi.h>
#include "DockSshCredentials.h"

namespace agent_dock::ssh
{
    struct Connection
    {
        std::wstring name, host, user, port, key;
        bool useKey{};
    };

    // 将凭据绑定到连接名称及端点。Args: connection: SSH 配置。Returns: Windows 凭据名。
    inline std::wstring PasswordTarget(const Connection& connection)
    {
        return CredentialPrefix + connection.host + L"/" + connection.port + L"/" + connection.user + L"/" + connection.name;
    }

    // 校验表单和磁盘记录。Args: connection: 待校验配置。Raises: 配置无效。
    inline void Validate(const Connection& connection)
    {
        const auto validToken = [](std::wstring_view value, std::wstring_view extra) {
            return !value.empty() && value.size() <= 253 && value.front() != L'-' &&
                   value.find_first_not_of(std::wstring{ L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789" } + std::wstring{ extra }) == std::wstring_view::npos;
        };
        if (connection.name.size() > 100 || connection.name.find_first_not_of(L" \t") == std::wstring::npos ||
            std::any_of(connection.name.begin(), connection.name.end(), [](wchar_t ch) { return ch < 32; }) ||
            !validToken(connection.host, L".-_:") || !validToken(connection.user, L".-_@\\") || connection.user.ends_with(L'\\') ||
            connection.port.empty() || connection.port.size() > 5 ||
            connection.port.find_first_not_of(L"0123456789") != std::wstring::npos)
            throw std::invalid_argument("SSH connection fields");
        const auto port = std::stoi(connection.port);
        if (port < 1 || port > 65535 ||
            (connection.useKey && (!std::filesystem::path{ connection.key }.is_absolute() ||
                                  std::any_of(connection.key.begin(), connection.key.end(), [](wchar_t ch) { return ch < 32 || ch == L'"'; }) ||
                                  connection.key.ends_with(L'\\') || connection.key.ends_with(L'/'))))
            throw std::invalid_argument("SSH port or identity file");
    }

    // 定位当前用户的连接配置。Returns: JSON 路径。Raises: 无法定位用户目录。
    inline std::filesystem::path ProfilePath()
    {
        wchar_t overrideRoot[32768]{};
        const auto length = GetEnvironmentVariableW(L"AGENT_DOCK_UI_PREFS_ROOT", overrideRoot, ARRAYSIZE(overrideRoot));
        if (length && length < ARRAYSIZE(overrideRoot) && std::filesystem::path{ overrideRoot }.is_absolute())
            return std::filesystem::path{ overrideRoot } / L"ssh.json";
        PWSTR profile{};
        THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
        const auto release = wil::scope_exit([&] { CoTaskMemFree(profile); });
        return std::filesystem::path{ profile } / L".agent-dock" / L"ssh.json";
    }

    // 从磁盘重载命名连接。Args: path: 配置路径。Returns: 已验证记录。Raises: 文件无法读取或格式错误。
    inline std::vector<Connection> Load(const std::filesystem::path& path)
    {
        if (!std::filesystem::exists(path)) return {};
        if (std::filesystem::file_size(path) > 1024 * 1024) throw std::length_error("SSH profile file");
        std::ifstream input{ path, std::ios::binary };
        Json::Value document;
        if (!input || !Json::parseFromStream(Json::CharReaderBuilder{}, input, &document, nullptr) || !document.isObject())
            throw std::invalid_argument("SSH profile file");
        std::vector<Connection> result;
        for (const auto& name : document.getMemberNames())
        {
            const auto& record = document[name];
            if (!record.isObject() || !record["host"].isString() || !record["user"].isString() ||
                !record["port"].isString() || !record["key"].isString() || !record["useKey"].isBool())
                throw std::invalid_argument("SSH profile record");
            Connection connection{ std::wstring{ winrt::to_hstring(name) },
                                   std::wstring{ winrt::to_hstring(record["host"].asString()) },
                                   std::wstring{ winrt::to_hstring(record["user"].asString()) },
                                   std::wstring{ winrt::to_hstring(record["port"].asString()) },
                                   std::wstring{ winrt::to_hstring(record["key"].asString()) },
                                   record["useKey"].asBool() };
            Validate(connection);
            result.push_back(std::move(connection));
        }
        return result;
    }

    // 原子替换连接配置。Args: path: 配置路径。connections: 完整列表。Raises: 配置无效或写入失败。
    inline void Save(const std::filesystem::path& path, const std::vector<Connection>& connections)
    {
        Json::Value document{ Json::objectValue };
        for (const auto& connection : connections)
        {
            Validate(connection);
            const auto name = winrt::to_string(connection.name);
            if (document.isMember(name)) throw std::invalid_argument("Duplicate SSH profile");
            auto& record = document[name];
            record["host"] = winrt::to_string(connection.host);
            record["user"] = winrt::to_string(connection.user);
            record["port"] = winrt::to_string(connection.port);
            record["key"] = connection.useKey ? winrt::to_string(connection.key) : "";
            record["useKey"] = connection.useKey;
        }
        std::filesystem::create_directories(path.parent_path());
        GUID id{};
        THROW_IF_FAILED(CoCreateGuid(&id));
        const auto temporary = path.parent_path() / (std::wstring{ winrt::to_hstring(id) } + L".tmp");
        const auto cleanup = wil::scope_exit([&] { DeleteFileW(temporary.c_str()); });
        std::ofstream output{ temporary, std::ios::binary };
        output << document;
        output.close();
        if (!output) throw std::runtime_error("SSH profile write");
        THROW_IF_WIN32_BOOL_FALSE(MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
    }

    // 构造直接启动 OpenSSH 的参数。Args: executable: 客户端路径。connection: 命名连接。Returns: 命令行。Raises: 配置无效。
    inline std::wstring Commandline(std::wstring_view executable, const Connection& connection, bool savedPassword = false)
    {
        Validate(connection);
        std::wstring command = L"\"" + std::wstring{ executable } + L"\" -o BatchMode=no -p " + connection.port + L" -l \"" + connection.user + L"\"";
        if (connection.useKey)
            command += L" -o PreferredAuthentications=publickey -o IdentitiesOnly=yes -i \"" + connection.key + L"\"";
        else if (savedPassword)
            command += L" -F none -o StrictHostKeyChecking=ask -o PreferredAuthentications=password -o PasswordAuthentication=yes -o NumberOfPasswordPrompts=1";
        else
            command += L" -o PreferredAuthentications=password,keyboard-interactive -o PasswordAuthentication=yes -o KbdInteractiveAuthentication=yes";
        return command + L" -- " + connection.host;
    }

    // 从已打开终端的命令行识别 OpenSSH。Args: command: Win32 命令行。Returns: 首个参数是否为 SSH 客户端。
    inline bool IsSshCommandline(const winrt::hstring& command)
    {
        if (command.empty()) return false;
        int count{};
        wil::unique_any<LPWSTR*, decltype(&::LocalFree), ::LocalFree> args{ CommandLineToArgvW(command.c_str(), &count) };
        if (!args || count == 0) return false;
        const auto executable = std::filesystem::path{ args.get()[0] }.filename();
        return _wcsicmp(executable.c_str(), L"ssh.exe") == 0 || _wcsicmp(executable.c_str(), L"ssh") == 0;
    }
}

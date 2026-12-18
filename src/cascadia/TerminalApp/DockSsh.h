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
        bool fromSystemConfig{};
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
            std::any_of(connection.name.begin(), connection.name.end(), [](wchar_t ch) { return ch < 32; }))
            throw std::invalid_argument("name");
        if (!validToken(connection.host, L".-_:")) throw std::invalid_argument("host");
        if (!validToken(connection.user, L".-_@\\") || connection.user.ends_with(L'\\'))
            throw std::invalid_argument("user");
        if (connection.port.empty() || connection.port.size() > 5 ||
            connection.port.find_first_not_of(L"0123456789") != std::wstring::npos)
            throw std::invalid_argument("port");
        const auto port = std::stoi(connection.port);
        if (port < 1 || port > 65535) throw std::invalid_argument("port");
        if (connection.useKey && (!std::filesystem::path{ connection.key }.is_absolute() ||
                                  std::any_of(connection.key.begin(), connection.key.end(), [](wchar_t ch) { return ch < 32 || ch == L'"'; }) ||
                                  connection.key.ends_with(L'\\') || connection.key.ends_with(L'/')))
            throw std::invalid_argument("key_path");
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

    // 定位当前用户的系统 OpenSSH 配置文件。Returns: ~/.ssh/config 路径。Raises: 无法定位用户目录。
    inline std::filesystem::path SystemConfigPath()
    {
        PWSTR profile{};
        THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
        const auto release = wil::scope_exit([&] { CoTaskMemFree(profile); });
        return std::filesystem::path{ profile } / L".ssh" / L"config";
    }

    // 校验系统 .ssh/config 中的 Host 别名，避免注入命令行参数。
    inline bool IsValidSystemAlias(std::wstring_view alias)
    {
        if (alias.empty() || alias.size() > 100 || alias.front() == L'-') return false;
        return std::all_of(alias.begin(), alias.end(), [](wchar_t ch) {
            return ch > 32 && ch != L'*' && ch != L'?' && ch != L'!' && ch != L'"' && ch != L'\'';
        });
    }

    // 单向只读解析系统 OpenSSH 配置文件，跳过通配符、否定模式和 Match 块。
    // Args: configPath: ~/.ssh/config 路径；homeDir: 用于展开 ~ 的用户目录。
    // Returns: 有效系统连接列表。Raises: 无，读取失败或不存在时返回空列表。
    inline std::vector<Connection> LoadSystemConfig(const std::filesystem::path& configPath,
                                                    const std::filesystem::path& homeDir) noexcept
    {
        std::vector<Connection> result;
        try
        {
            std::error_code ec;
            if (!std::filesystem::exists(configPath, ec) || !std::filesystem::is_regular_file(configPath, ec))
                return result;
            const auto size = std::filesystem::file_size(configPath, ec);
            if (ec || size > 1024 * 1024) return result;
            std::ifstream input{ configPath, std::ios::binary };
            if (!input) return result;

            const auto trim = [](std::string_view s) {
                const auto first = s.find_first_not_of(" \t\r\n");
                if (first == std::string_view::npos) return std::string_view{};
                const auto last = s.find_last_not_of(" \t\r\n");
                return s.substr(first, last - first + 1);
            };
            const auto unquote = [](std::string_view s) {
                if (s.size() >= 2 && s.front() == '"' && s.back() == '"') return s.substr(1, s.size() - 2);
                return s;
            };
            const auto toLower = [](std::string_view s) {
                std::string out{ s };
                for (auto& ch : out)
                    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                return out;
            };
            const auto toWide = [](std::string_view s) {
                return std::wstring{ winrt::to_hstring(std::string{ s }) };
            };

            std::vector<size_t> activeIndices;
            bool inMatch = false;
            std::string line;
            while (std::getline(input, line))
            {
                auto view = trim(line);
                if (view.empty() || view.front() == '#') continue;
                // 去除未加引号的行尾注释。
                bool inQuotes = false;
                for (size_t i = 0; i < view.size(); ++i)
                {
                    if (view[i] == '"') inQuotes = !inQuotes;
                    else if (view[i] == '#' && !inQuotes) { view = trim(view.substr(0, i)); break; }
                }
                if (view.empty()) continue;

                const auto sep = view.find_first_of(" \t=");
                if (sep == std::string_view::npos) continue;
                const auto key = toLower(view.substr(0, sep));
                auto rest = trim(view.substr(sep + 1));
                if (!rest.empty() && rest.front() == '=') rest = trim(rest.substr(1));
                if (rest.empty()) continue;

                if (key == "match")
                {
                    inMatch = true;
                    activeIndices.clear();
                    continue;
                }
                if (key == "host")
                {
                    inMatch = false;
                    activeIndices.clear();
                    size_t pos = 0;
                    while (pos < rest.size())
                    {
                        while (pos < rest.size() && (rest[pos] == ' ' || rest[pos] == '\t')) ++pos;
                        if (pos >= rest.size()) break;
                        size_t end = pos;
                        if (rest[pos] == '"')
                        {
                            end = rest.find('"', pos + 1);
                            if (end == std::string_view::npos) break;
                            ++end;
                        }
                        else
                        {
                            while (end < rest.size() && rest[end] != ' ' && rest[end] != '\t') ++end;
                        }
                        const auto token = unquote(rest.substr(pos, end - pos));
                        pos = end;
                        const auto alias = toWide(token);
                        if (!IsValidSystemAlias(alias)) continue;
                        auto existing = std::ranges::find(result, alias, &Connection::name);
                        if (existing == result.end())
                        {
                            activeIndices.push_back(result.size());
                            result.push_back(Connection{ alias, alias, {}, L"22", {}, false, true });
                        }
                        else
                        {
                            activeIndices.push_back(static_cast<size_t>(existing - result.begin()));
                        }
                    }
                    continue;
                }
                if (inMatch || activeIndices.empty()) continue;

                const auto value = toWide(unquote(rest));
                for (const auto idx : activeIndices)
                {
                    auto& conn = result[idx];
                    if (key == "hostname" && conn.host == conn.name) conn.host = value;
                    else if (key == "port" && conn.port == L"22")
                    {
                        if (!value.empty() && value.size() <= 5 && value.find_first_not_of(L"0123456789") == std::wstring::npos)
                        {
                            const auto p = std::stoi(value);
                            if (p >= 1 && p <= 65535) conn.port = value;
                        }
                    }
                    else if (key == "user" && conn.user.empty()) conn.user = value;
                    else if (key == "identityfile" && !conn.useKey && !value.empty())
                    {
                        std::filesystem::path expanded;
                        if (value == L"~") expanded = homeDir;
                        else if (value.starts_with(L"~/") || value.starts_with(L"~\\"))
                            expanded = homeDir / value.substr(2);
                        else
                            expanded = value;
                        conn.key = expanded.lexically_normal().wstring();
                        conn.useKey = true;
                    }
                }
            }
        }
        catch (...)
        {
            result.clear();
        }
        return result;
    }

    // 合并自定义 SSH 配置与系统 .ssh/config（同名以自定义配置优先）。
    inline std::vector<Connection> MergeProfiles(const std::vector<Connection>& customProfiles,
                                                 const std::vector<Connection>& systemProfiles,
                                                 bool syncSystemConfig)
    {
        std::vector<Connection> merged = customProfiles;
        if (!syncSystemConfig) return merged;
        for (const auto& sys : systemProfiles)
        {
            if (std::ranges::none_of(merged, [&](const auto& item) { return item.name == sys.name; }))
                merged.push_back(sys);
        }
        return merged;
    }

    // 构造直接启动 OpenSSH 的参数。Args: executable: 客户端路径。connection: 命名连接。Returns: 命令行。Raises: 配置无效。
    inline std::wstring Commandline(std::wstring_view executable, const Connection& connection, bool savedPassword = false)
    {
        if (connection.fromSystemConfig)
        {
            if (!IsValidSystemAlias(connection.name)) throw std::invalid_argument("SSH system alias");
            return L"\"" + std::wstring{ executable } + L"\" -- " + connection.name;
        }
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

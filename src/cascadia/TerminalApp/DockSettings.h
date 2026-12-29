#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <json/json.h>
#include <shlobj.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include "DockRemoteProjects.h"
#include "DockSsh.h"

namespace agent_dock
{
    inline constexpr uint32_t DefaultSessionPreviewLimit = 5;
    inline constexpr uint32_t MinSessionPreviewLimit = 1;
    inline constexpr uint32_t MaxSessionPreviewLimit = 50;

    struct DockAppearanceSettings
    {
        std::wstring theme{ L"default" };
        uint32_t sessionPreviewLimit{ DefaultSessionPreviewLimit };
    };

    struct DockStartupSettings
    {
        std::wstring behavior{ L"home" };
    };

    struct DockUpdateSettings
    {
        std::wstring proxyHost;
        std::wstring proxyPort;
    };

    struct DockSshSettings
    {
        bool syncSystemConfig{ true };
        std::vector<ssh::Connection> profiles;
    };

    struct DockRemoteSyncSettings
    {
        bool enabled{ false };
        std::wstring serverUrl;
        std::wstring deviceName;
        std::wstring deviceId;
        bool allowDesktop{};
        bool autoUploadLogs{ false };
    };

    struct DockSettings
    {
        DockAppearanceSettings appearance;
        DockStartupSettings startup;
        DockUpdateSettings update;
        DockSshSettings ssh;
        DockRemoteSyncSettings remoteSync;
        remote_projects::References remoteProjects;
    };

    // 定位统一配置文件路径，兼容 AGENT_DOCK_UI_PREFS_ROOT 覆盖。
    // 使用 dock-settings.json 避免与 memory-service 的 settings.json 冲突。
    // Returns: dock-settings.json 绝对路径。Raises: 无法定位用户目录。
    inline std::filesystem::path SettingsPath()
    {
        wchar_t overrideRoot[32768]{};
        const auto length = GetEnvironmentVariableW(L"AGENT_DOCK_UI_PREFS_ROOT", overrideRoot, ARRAYSIZE(overrideRoot));
        if (length > 0 && length < ARRAYSIZE(overrideRoot) && std::filesystem::path{ overrideRoot }.is_absolute())
            return std::filesystem::path{ overrideRoot } / L"dock-settings.json";
        PWSTR profile{};
        THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
        const auto release = wil::scope_exit([&] { CoTaskMemFree(profile); });
        return std::filesystem::path{ profile } / L".agent-dock" / L"dock-settings.json";
    }

    namespace detail
    {
        inline std::string EscapeJsonString(std::string_view input)
        {
            std::string out;
            out.reserve(input.size() + 2);
            out.push_back('"');
            for (const unsigned char ch : input)
            {
                switch (ch)
                {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (ch < 0x20)
                    {
                        char buf[7]{};
                        snprintf(buf, sizeof(buf), "\\u%04x", ch);
                        out += buf;
                    }
                    else
                    {
                        out.push_back(static_cast<char>(ch));
                    }
                    break;
                }
            }
            out.push_back('"');
            return out;
        }

        inline std::wstring NormalizeTheme(std::string_view raw)
        {
            if (raw == "dark") return L"dark";
            if (raw == "light") return L"light";
            return L"default";
        }

        inline std::wstring NormalizeStartupBehavior(std::string_view raw)
        {
            if (raw == "restoreActiveSessions") return L"restoreActiveSessions";
            return L"home";
        }

        inline uint32_t ClampPreviewLimit(int64_t value)
        {
            if (value < static_cast<int64_t>(MinSessionPreviewLimit)) return MinSessionPreviewLimit;
            if (value > static_cast<int64_t>(MaxSessionPreviewLimit)) return MaxSessionPreviewLimit;
            return static_cast<uint32_t>(value);
        }

        inline void ParseLegacyProxyEndpoint(std::wstring_view endpoint, DockUpdateSettings& update)
        {
            const auto separator = endpoint.rfind(L':');
            if (!endpoint.starts_with(L"http://") || separator == std::wstring_view::npos || separator <= 7 || separator + 1 >= endpoint.size())
                return;
            auto address = endpoint.substr(7, separator - 7);
            if (address.starts_with(L"[") && address.ends_with(L"]") && address.size() > 2)
                address = address.substr(1, address.size() - 2);
            update.proxyHost = std::wstring{ address };
            update.proxyPort = std::wstring{ endpoint.substr(separator + 1) };
        }
    }

    // 序列化为带完整中文 // 注释的 JSONC 文本并原子写入磁盘。
    // Args: settingsPath: 目标文件路径；settings: 待写入配置。Raises: IO 或校验错误。
    inline void SaveSettings(const std::filesystem::path& settingsPath, const DockSettings& settings)
    {
        for (const auto& profile : settings.ssh.profiles)
            ssh::Validate(profile);

        const auto themeUtf8 = winrt::to_string(settings.appearance.theme == L"dark" || settings.appearance.theme == L"light"
                                                    ? settings.appearance.theme
                                                    : std::wstring{ L"default" });
        const auto limit = std::clamp(settings.appearance.sessionPreviewLimit, MinSessionPreviewLimit, MaxSessionPreviewLimit);
        const auto startupBehaviorUtf8 = winrt::to_string(
            settings.startup.behavior == L"restoreActiveSessions" ? L"restoreActiveSessions" : L"home");

        std::ostringstream out;
        out << "{\n"
            << "  // Agent Dock 设置配置文件（支持 // 注释；修改保存后自动生效）\n\n"
            << "  // 外观设置\n"
            << "  \"appearance\": {\n"
            << "    // 侧栏与设置弹窗主题：\"default\"（跟随默认）、\"dark\"（黑色）、\"light\"（白色）\n"
            << "    \"theme\": " << detail::EscapeJsonString(themeUtf8) << ",\n"
            << "    // 每个 Agent 分组默认显示的会话数量（超出部分折叠，范围 1~50）\n"
            << "    \"sessionPreviewLimit\": " << limit << "\n"
            << "  },\n\n"
            << "  // 启动设置\n"
            << "  \"startup\": {\n"
            << "    // 每次打开 Agent Dock 时的默认行为：\"home\"（展示首页）、\"restoreActiveSessions\"（恢复上次活跃会话）\n"
            << "    \"behavior\": " << detail::EscapeJsonString(startupBehaviorUtf8) << "\n"
            << "  },\n\n"
            << "  // 更新设置\n"
            << "  \"update\": {\n"
            << "    // 检查和下载更新使用的 HTTP 代理 IP（留空表示使用系统代理）\n"
            << "    \"proxyHost\": " << detail::EscapeJsonString(winrt::to_string(settings.update.proxyHost)) << ",\n"
            << "    // HTTP 代理端口（1~65535；与 proxyHost 同时填写或同时留空）\n"
            << "    \"proxyPort\": " << detail::EscapeJsonString(winrt::to_string(settings.update.proxyPort)) << "\n"
            << "  },\n\n"
            << "  // SSH 连接配置（密码仅保存在 Windows 凭据管理器，不写入此文件）\n"
            << "  \"ssh\": {\n"
            << "    // 是否单向只读同步系统 %USERPROFILE%\\.ssh\\config 中的 SSH 连接（不会修改系统文件）\n"
            << "    \"syncSystemConfig\": " << (settings.ssh.syncSystemConfig ? "true" : "false") << ",\n"
            << "    // 按连接名称索引的自定义连接字典（与系统 .ssh/config 同名时优先使用此处配置），示例：\n"
            << "    // \"my-server\": {\n"
            << "    //   \"host\": \"127.0.0.1\",\n"
            << "    //   \"port\": \"22\",\n"
            << "    //   \"user\": \"root\",\n"
            << "    //   \"useKey\": false,\n"
            << "    //   \"key\": \"\"\n"
            << "    // }\n"
            << "    \"profiles\": {";

        if (!settings.ssh.profiles.empty())
        {
            out << "\n";
            for (size_t i = 0; i < settings.ssh.profiles.size(); ++i)
            {
                const auto& p = settings.ssh.profiles[i];
                out << "      " << detail::EscapeJsonString(winrt::to_string(p.name)) << ": {\n"
                    << "        \"host\": " << detail::EscapeJsonString(winrt::to_string(p.host)) << ",\n"
                    << "        \"port\": " << detail::EscapeJsonString(winrt::to_string(p.port)) << ",\n"
                    << "        \"user\": " << detail::EscapeJsonString(winrt::to_string(p.user)) << ",\n"
                    << "        \"useKey\": " << (p.useKey ? "true" : "false") << ",\n"
                    << "        \"key\": " << detail::EscapeJsonString(p.useKey ? winrt::to_string(p.key) : std::string{}) << "\n"
                    << "      }" << (i + 1 < settings.ssh.profiles.size() ? "," : "") << "\n";
            }
            out << "    ";
        }
        out << "}\n"
            << "  },\n\n"
            << "  // 远程会话同步设置（接入密钥仅保存在 Windows 凭据管理器，不写入此文件）\n"
            << "  \"remoteProjects\": " << Json::writeString(Json::StreamWriterBuilder{}, remote_projects::Encode(settings.remoteProjects)) << ",\n"
            << "  \"remoteSync\": {\n"
            << "    // 是否启用远程会话同步（true 开启，false 关闭）\n"
            << "    \"enabled\": " << (settings.remoteSync.enabled ? "true" : "false") << ",\n"
            << "    \"allowDesktop\": " << (settings.remoteSync.allowDesktop ? "true" : "false") << ",\n"
            << "    // 是否在连接远程同步服务端后每小时自动上传日志\n"
            << "    \"autoUploadLogs\": " << (settings.remoteSync.autoUploadLogs ? "true" : "false") << ",\n"
            << "    // 中转服务端地址（支持 https://、http://、wss://、ws://）\n"
            << "    \"serverUrl\": " << detail::EscapeJsonString(winrt::to_string(settings.remoteSync.serverUrl)) << ",\n"
            << "    // 当前设备在远端展示的名称\n"
            << "    \"deviceName\": " << detail::EscapeJsonString(winrt::to_string(settings.remoteSync.deviceName)) << ",\n"
            << "    // 当前设备的稳定唯一标识（UUID）\n"
            << "    \"deviceId\": " << detail::EscapeJsonString(winrt::to_string(settings.remoteSync.deviceId)) << "\n"
            << "  }\n"
            << "}\n";

        std::filesystem::create_directories(settingsPath.parent_path());
        GUID id{};
        THROW_IF_FAILED(CoCreateGuid(&id));
        wchar_t suffix[40]{};
        StringFromGUID2(id, suffix, ARRAYSIZE(suffix));
        auto temporary = settingsPath;
        temporary += suffix;
        temporary += L".tmp";
        const auto cleanup = wil::scope_exit([&] {
            std::error_code ec;
            std::filesystem::remove(temporary, ec);
        });
        {
            std::ofstream file{ temporary, std::ios::binary | std::ios::trunc };
            file.exceptions(std::ios::badbit | std::ios::failbit);
            const auto payload = out.str();
            file.write(payload.data(), static_cast<std::streamsize>(payload.size()));
            file.close();
        }
        THROW_IF_WIN32_BOOL_FALSE(MoveFileExW(temporary.c_str(), settingsPath.c_str(),
                                              MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
    }

    // 解析带 // 注释的 settings.json；语法或结构非法时抛 invalid_argument，不修改原文件。
    // Args: settingsPath: 配置文件路径。Returns: 已规范化设置。Raises: std::invalid_argument / std::length_error。
    inline DockSettings ParseSettingsFile(const std::filesystem::path& settingsPath)
    {
        if (!std::filesystem::exists(settingsPath))
            throw std::invalid_argument("Settings file missing");
        if (std::filesystem::file_size(settingsPath) > 2 * 1024 * 1024)
            throw std::length_error("Settings file too large");

        std::ifstream input{ settingsPath, std::ios::binary };
        if (!input) throw std::invalid_argument("Settings file unreadable");

        Json::CharReaderBuilder builder;
        builder["allowComments"] = true;
        builder["collectComments"] = false;
        builder["strictRoot"] = true;
        Json::Value root;
        std::string errors;
        if (!Json::parseFromStream(builder, input, &root, &errors) || !root.isObject())
            throw std::invalid_argument("Invalid settings JSON: " + errors);

        DockSettings result;
        if (const auto& appearance = root["appearance"]; appearance.isObject())
        {
            if (appearance["theme"].isString())
                result.appearance.theme = detail::NormalizeTheme(appearance["theme"].asString());
            if (appearance["sessionPreviewLimit"].isIntegral())
                result.appearance.sessionPreviewLimit = detail::ClampPreviewLimit(appearance["sessionPreviewLimit"].asInt64());
        }
        if (const auto& startup = root["startup"]; startup.isObject())
        {
            if (startup["behavior"].isString())
                result.startup.behavior = detail::NormalizeStartupBehavior(startup["behavior"].asString());
        }
        if (const auto& update = root["update"]; update.isObject())
        {
            if (update["proxyHost"].isString())
                result.update.proxyHost = std::wstring{ winrt::to_hstring(update["proxyHost"].asString()) };
            if (update["proxyPort"].isString())
                result.update.proxyPort = std::wstring{ winrt::to_hstring(update["proxyPort"].asString()) };
        }
        if (const auto& sshNode = root["ssh"]; sshNode.isObject())
        {
            if (sshNode["syncSystemConfig"].isBool())
                result.ssh.syncSystemConfig = sshNode["syncSystemConfig"].asBool();
            if (const auto& profiles = sshNode["profiles"]; profiles.isObject())
            {
                for (const auto& name : profiles.getMemberNames())
                {
                    const auto& record = profiles[name];
                    if (!record.isObject() || !record["host"].isString() || !record["user"].isString() ||
                        !record["port"].isString() || !record["key"].isString() || !record["useKey"].isBool())
                        throw std::invalid_argument("Invalid SSH profile entry");
                    ssh::Connection conn{
                        std::wstring{ winrt::to_hstring(name) },
                        std::wstring{ winrt::to_hstring(record["host"].asString()) },
                        std::wstring{ winrt::to_hstring(record["user"].asString()) },
                        std::wstring{ winrt::to_hstring(record["port"].asString()) },
                        std::wstring{ winrt::to_hstring(record["key"].asString()) },
                        record["useKey"].asBool(),
                        false
                    };
                    ssh::Validate(conn);
                    result.ssh.profiles.push_back(std::move(conn));
                }
            }
        }
        result.remoteProjects = remote_projects::Decode(root["remoteProjects"]);
        if (const auto& remoteSync = root["remoteSync"]; remoteSync.isObject())
        {
            if (remoteSync["enabled"].isBool())
                result.remoteSync.enabled = remoteSync["enabled"].asBool();
            if (remoteSync["allowDesktop"].isBool())
                result.remoteSync.allowDesktop = remoteSync["allowDesktop"].asBool();
            if (remoteSync["autoUploadLogs"].isBool())
                result.remoteSync.autoUploadLogs = remoteSync["autoUploadLogs"].asBool();
            if (remoteSync["serverUrl"].isString())
                result.remoteSync.serverUrl = std::wstring{ winrt::to_hstring(remoteSync["serverUrl"].asString()) };
            if (remoteSync["deviceName"].isString())
                result.remoteSync.deviceName = std::wstring{ winrt::to_hstring(remoteSync["deviceName"].asString()) };
            if (remoteSync["deviceId"].isString())
                result.remoteSync.deviceId = std::wstring{ winrt::to_hstring(remoteSync["deviceId"].asString()) };
        }
        return result;
    }

    // 在同一登录会话的窗口和进程间串行更新设置。Raises: 超时或系统调用失败。
    struct SettingsGuard
    {
        wil::unique_handle handle{ CreateMutexW(nullptr, FALSE, L"Local\\AgentDock.Settings.Write.v1") };
        SettingsGuard()
        {
            THROW_LAST_ERROR_IF_NULL(handle.get());
            const auto result = WaitForSingleObject(handle.get(), 5000);
            THROW_HR_IF(HRESULT_FROM_WIN32(ERROR_BUSY), result != WAIT_OBJECT_0 && result != WAIT_ABANDONED);
        }
        ~SettingsGuard() { ReleaseMutex(handle.get()); }
    };

    // 只修改指定字段。Args: mutate 在锁内修改最新设置。Returns: 写入结果。Raises: 读写错误。
    template<typename F>
    inline DockSettings EditSettings(const std::filesystem::path& path, F&& mutate)
    {
        SettingsGuard guard;
        auto current = ParseSettingsFile(path);
        mutate(current);
        SaveSettings(path, current);
        return current;
    }

    // 加载 settings.json；若不存在则从旧配置迁移并写出带中文注释的默认配置文件。
    // Args: settingsPath: 目标路径；legacyDir: 旧 appearance.json/ssh.json 目录；legacyUpdateProxy: 旧注册表代理串。
    // Returns: 生效设置。Raises: 解析或写入错误。
    inline DockSettings LoadOrInitializeSettings(const std::filesystem::path& settingsPath,
                                                 const std::filesystem::path& legacyDir,
                                                 const std::wstring& legacyUpdateProxy = {})
    {
        SettingsGuard guard;
        if (std::filesystem::exists(settingsPath))
            return ParseSettingsFile(settingsPath);

        DockSettings migrated;
        try
        {
            const auto legacyAppearance = legacyDir / L"appearance.json";
            if (std::filesystem::exists(legacyAppearance))
            {
                std::ifstream input{ legacyAppearance, std::ios::binary };
                Json::Value value;
                Json::CharReaderBuilder reader;
                if (input && Json::parseFromStream(reader, input, &value, nullptr) && value.isObject() && value["theme"].isString())
                    migrated.appearance.theme = detail::NormalizeTheme(value["theme"].asString());
            }
        }
        catch (...) { }

        if (!legacyUpdateProxy.empty())
            detail::ParseLegacyProxyEndpoint(legacyUpdateProxy, migrated.update);

        try
        {
            const auto legacySsh = legacyDir / L"ssh.json";
            if (std::filesystem::exists(legacySsh))
                migrated.ssh.profiles = ssh::Load(legacySsh);
        }
        catch (...) { }

        try
        {
            SaveSettings(settingsPath, migrated);
        }
        catch (...) { }

        return migrated;
    }
}

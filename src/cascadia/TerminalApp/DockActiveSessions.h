#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <json/json.h>
#include <shlobj.h>
#include <string>
#include <vector>
#include "DockSessionContracts.h"
#include "DockBotState.h"

namespace agent_dock
{
    struct SavedActiveSession
    {
        std::wstring workspaceId;
        std::wstring agentId;
        std::wstring appSessionId;
        std::wstring name;
        std::wstring workspaceName;
        std::wstring agentName;
    };

    // 定位最近活跃会话快照路径（与 dock-settings.json 解耦，避免守护线程干扰手改配置）。
    // Returns: last-active-sessions.json 绝对路径。Raises: 无法定位用户目录。
    inline std::filesystem::path ActiveSessionsPath()
    {
        wchar_t overrideRoot[32768]{};
        const auto length = GetEnvironmentVariableW(L"AGENT_DOCK_UI_PREFS_ROOT", overrideRoot, ARRAYSIZE(overrideRoot));
        if (length > 0 && length < ARRAYSIZE(overrideRoot) && std::filesystem::path{ overrideRoot }.is_absolute())
            return std::filesystem::path{ overrideRoot } / L"last-active-sessions.json";
        PWSTR profile{};
        THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
        const auto release = wil::scope_exit([&] { CoTaskMemFree(profile); });
        return std::filesystem::path{ profile } / L".agent-dock" / L"last-active-sessions.json";
    }

    // 从工作台快照收集当前所有运行中的活跃会话，排序规则与侧栏「最近活跃会话」保持一致。
    // Args: snapshot: 当前工作台快照。Returns: 排序后的活跃会话列表。
    inline std::vector<SavedActiveSession> CollectRunningSessions(const WorkbenchSnapshot& snapshot)
    {
        struct ActiveRow
        {
            const SessionView* session;
            const AgentView* agent;
            const WorkspaceView* workspace;
        };
        std::vector<ActiveRow> active;
        for (const auto& workspace : snapshot.workspaces)
            for (const auto& agent : workspace.agents)
                for (const auto& session : agent.sessions)
                    if (session.status.phase == InstancePhase::Running && !BotOwns(session.owner))
                        active.push_back({ &session, &agent, &workspace });
        std::ranges::stable_sort(active, [](const ActiveRow& left, const ActiveRow& right) {
            if (left.workspace->name != right.workspace->name)
                return left.workspace->name < right.workspace->name;
            if (left.workspace->id != right.workspace->id)
                return left.workspace->id < right.workspace->id;
            return left.session->openedOrder < right.session->openedOrder;
        });
        std::vector<SavedActiveSession> result;
        result.reserve(active.size());
        for (const auto& row : active)
        {
            result.push_back({
                row.workspace->id,
                row.agent->agentId,
                row.session->key.appSessionId,
                row.session->name,
                row.workspace->name,
                row.agent->name
            });
        }
        return result;
    }

    // 原子保存最近活跃会话快照到磁盘。
    // Args: path: 快照文件路径；sessions: 当前活跃会话列表。Raises: 文件系统或写入错误。
    inline void SaveActiveSessions(const std::filesystem::path& path, const std::vector<SavedActiveSession>& sessions)
    {
        Json::Value root{ Json::objectValue };
        root["version"] = 1;
        const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        root["savedAtUtcMs"] = static_cast<Json::UInt64>(nowMs > 0 ? nowMs : 0);
        Json::Value items{ Json::arrayValue };
        for (const auto& session : sessions)
        {
            Json::Value item{ Json::objectValue };
            item["workspaceId"] = winrt::to_string(session.workspaceId);
            item["agentId"] = winrt::to_string(session.agentId);
            item["appSessionId"] = winrt::to_string(session.appSessionId);
            item["name"] = winrt::to_string(session.name);
            item["workspaceName"] = winrt::to_string(session.workspaceName);
            item["agentName"] = winrt::to_string(session.agentName);
            items.append(std::move(item));
        }
        root["sessions"] = std::move(items);

        std::filesystem::create_directories(path.parent_path());
        GUID id{};
        THROW_IF_FAILED(CoCreateGuid(&id));
        wchar_t suffix[40]{};
        StringFromGUID2(id, suffix, ARRAYSIZE(suffix));
        auto temporary = path;
        temporary += suffix;
        temporary += L".tmp";
        const auto cleanup = wil::scope_exit([&] {
            std::error_code ec;
            std::filesystem::remove(temporary, ec);
        });
        Json::StreamWriterBuilder writer;
        writer["indentation"] = "  ";
        {
            std::ofstream output{ temporary, std::ios::binary | std::ios::trunc };
            output.exceptions(std::ios::badbit | std::ios::failbit);
            output << Json::writeString(writer, root);
            output.close();
        }
        THROW_IF_WIN32_BOOL_FALSE(MoveFileExW(temporary.c_str(), path.c_str(),
                                              MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
    }

    // 只读加载最近活跃会话快照；文件缺失或格式损坏时返回空列表。
    // Args: path: 快照文件路径。Returns: 已保存的活跃会话列表。
    inline std::vector<SavedActiveSession> LoadActiveSessions(const std::filesystem::path& path) noexcept
    {
        std::vector<SavedActiveSession> result;
        try
        {
            std::error_code ec;
            if (!std::filesystem::exists(path, ec) || !std::filesystem::is_regular_file(path, ec))
                return result;
            if (std::filesystem::file_size(path, ec) > 2 * 1024 * 1024 || ec)
                return result;
            std::ifstream input{ path, std::ios::binary };
            if (!input) return result;
            Json::Value root;
            Json::CharReaderBuilder builder;
            if (!Json::parseFromStream(builder, input, &root, nullptr) || !root.isObject() || !root["sessions"].isArray())
                return result;
            for (const auto& item : root["sessions"])
            {
                if (!item.isObject() || !item["workspaceId"].isString() || !item["agentId"].isString() || !item["appSessionId"].isString())
                    continue;
                SavedActiveSession entry{
                    std::wstring{ winrt::to_hstring(item["workspaceId"].asString()) },
                    std::wstring{ winrt::to_hstring(item["agentId"].asString()) },
                    std::wstring{ winrt::to_hstring(item["appSessionId"].asString()) },
                    item["name"].isString() ? std::wstring{ winrt::to_hstring(item["name"].asString()) } : std::wstring{},
                    item["workspaceName"].isString() ? std::wstring{ winrt::to_hstring(item["workspaceName"].asString()) } : std::wstring{},
                    item["agentName"].isString() ? std::wstring{ winrt::to_hstring(item["agentName"].asString()) } : std::wstring{}
                };
                if (!entry.workspaceId.empty() && !entry.agentId.empty() && !entry.appSessionId.empty())
                    result.push_back(std::move(entry));
            }
        }
        catch (...)
        {
            result.clear();
        }
        return result;
    }

    // 核对已保存快照与当前工作台登记，过滤已删除或失效项并刷新为最新名称。
    // Args: saved: 磁盘加载的快照；snapshot: 当前就绪的工作台快照。Returns: 仍有效的活跃会话列表。
    inline std::vector<SavedActiveSession> FilterValidActiveSessions(const std::vector<SavedActiveSession>& saved,
                                                                     const WorkbenchSnapshot& snapshot)
    {
        std::vector<SavedActiveSession> valid;
        for (const auto& item : saved)
        {
            for (const auto& workspace : snapshot.workspaces)
            {
                if (workspace.id != item.workspaceId) continue;
                for (const auto& agent : workspace.agents)
                {
                    if (agent.agentId != item.agentId) continue;
                    for (const auto& session : agent.sessions)
                    {
                        if (session.key.appSessionId == item.appSessionId)
                        {
                            if (std::ranges::none_of(valid, [&](const auto& existing) {
                                return existing.appSessionId == session.key.appSessionId;
                            }))
                            {
                                valid.push_back({
                                    workspace.id,
                                    agent.agentId,
                                    session.key.appSessionId,
                                    session.name,
                                    workspace.name,
                                    agent.name
                                });
                            }
                            break;
                        }
                    }
                }
            }
        }
        return valid;
    }

    // 守护线程防误覆盖保护器：启动后尚未观测到任何运行中会话时不覆盖已有快照，且仅在内容变化时触发写入。
    struct ActiveSessionSnapshotGuard
    {
        bool hasObservedRunning{};
        bool hasWritten{};
        std::wstring lastDigest;

        bool ShouldPersist(const std::vector<SavedActiveSession>& current)
        {
            if (!current.empty())
                hasObservedRunning = true;
            else if (!hasObservedRunning)
                return false;

            std::wstring digest;
            for (const auto& item : current)
            {
                digest += item.workspaceId;
                digest.push_back(L'\x1f');
                digest += item.agentId;
                digest.push_back(L'\x1f');
                digest += item.appSessionId;
                digest.push_back(L'\x1f');
                digest += item.name;
                digest.push_back(L'\n');
            }
            if (hasWritten && digest == lastDigest)
                return false;
            hasWritten = true;
            lastDigest = std::move(digest);
            return true;
        }
    };
}

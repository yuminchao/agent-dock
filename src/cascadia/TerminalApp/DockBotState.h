#pragma once

#include <windows.h>
#include <sddl.h>
#include <shlobj.h>
#include <wil/resource.h>
#include <wil/result_macros.h>
#include <winrt/base.h>
#include <json/json.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace agent_dock
{
    inline constexpr std::wstring_view DefaultBotOwner{ L"bot:default" };

    // Args: owner 为宿主登记的归属。Returns: 是否属于默认 Bot。
    inline bool BotOwns(std::wstring_view owner) noexcept
    {
        return owner == DefaultBotOwner;
    }

    // Args: idle、stored、ready、received 分别表示空闲、入库、就绪和已确认接收。
    // Returns: 所有条件成立时允许切换。
    inline bool CanTransfer(bool idle, bool stored, bool ready, bool received) noexcept
    {
        return idle && stored && ready && received;
    }

    struct BotBinding
    {
        std::wstring nativeId;
        uint64_t appliedThrough{};
    };

    enum class BotAction { Focus, Open, Configure };

    // Args: running 表示已有助手，configured 表示已选择 Agent。Returns: 入口操作。
    inline BotAction DecideBot(bool running, bool configured) noexcept
    {
        return running ? BotAction::Focus : configured ? BotAction::Open : BotAction::Configure;
    }

    struct BotState
    {
        std::wstring agent;
        std::map<std::wstring, BotBinding> bindings;
        std::wstring pendingAgent;

        // Args: target 为目标 Agent，failed 为已确认恢复失败的会话。Returns: 是否仍匹配。
        bool CanReplace(const std::wstring& target, const std::wstring& failed) const
        {
            const auto it = bindings.find(target);
            return !failed.empty() && it != bindings.end() && it->second.nativeId == failed;
        }

        // Args: expected 为解析可执行路径时的 Agent。Returns: 获得所有权后是否仍然匹配。
        bool AcceptsLaunch(std::wstring_view expected) const noexcept
        {
            return !expected.empty() && agent == expected;
        }

        // Args: target 为下次使用的 Agent。已有历史时保留原选择，待交接成功再提交。
        void Select(std::wstring target)
        {
            if (bindings.empty()) agent = target;
            pendingAgent = target == agent ? L"" : target;
        }

        // 直接切换当前默认助手 Agent，保留各 Agent 各自的会话绑定以便切回恢复。
        // Args: target 为目标 Agent 标识。Returns: 无。Raises: 无。
        void SwitchDirectly(std::wstring target)
        {
            agent = std::move(target);
            pendingAgent.clear();
        }
    };

    namespace bot_detail
    {
        // Args: purpose 为受信任的对象名称后缀。Returns: 按 Windows 用户 SID 隔离的名称。
        // Raises: 无法获取当前进程的用户 SID。
        inline std::wstring ObjectName(std::wstring_view purpose)
        {
            wil::unique_handle token;
            THROW_IF_WIN32_BOOL_FALSE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put()));
            DWORD size{};
            GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
            std::vector<BYTE> buffer(size);
            THROW_IF_WIN32_BOOL_FALSE(GetTokenInformation(token.get(), TokenUser, buffer.data(), size, &size));
            LPWSTR sid{};
            THROW_IF_WIN32_BOOL_FALSE(ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid));
            const auto freeSid = wil::scope_exit([&] { LocalFree(sid); });
            return std::wstring{ L"Global\\AgentDock.DefaultBot." } + sid + L"." + std::wstring{ purpose };
        }

        // Args: path 为配置文件路径。Returns: 验证后的配置。Raises: 读取失败或内容损坏。
        inline BotState Read(const std::filesystem::path& path)
        {
            std::ifstream input{ path, std::ios::binary };
            Json::CharReaderBuilder reader;
            reader["failIfExtra"] = true;
            reader["rejectDupKeys"] = true;
            Json::Value root;
            if (!input || !Json::parseFromStream(reader, input, &root, nullptr) ||
                !root.isObject() || root["version"] != 1 || !root["agent"].isString() || !root["bindings"].isObject())
                throw std::runtime_error{ "无法读取 Bot 配置。请检查 bot.json。" };

            BotState state;
            state.agent = winrt::to_hstring(root["agent"].asString());
            state.pendingAgent = winrt::to_hstring(root.get("pendingAgent", "").asString());
            for (auto it = root["bindings"].begin(); it != root["bindings"].end(); ++it)
            {
                const auto& binding = *it;
                if (it.name().empty() || !binding.isObject() || !binding["nativeId"].isString() ||
                    binding["nativeId"].asString().empty() || !binding["appliedThrough"].isUInt64())
                    throw std::runtime_error{ "Bot 原生会话绑定损坏。请检查 bot.json。" };
                state.bindings.emplace(std::wstring{ winrt::to_hstring(it.name()) },
                                       BotBinding{ std::wstring{ winrt::to_hstring(binding["nativeId"].asString()) },
                                                   binding["appliedThrough"].asUInt64() });
            }
            return state;
        }

        // Args: path 为配置路径，state 为待保存状态。Raises: 验证或文件写入失败。
        inline void Write(const std::filesystem::path& path, const BotState& state)
        {
            Json::Value root{ Json::objectValue };
            root["version"] = 1;
            root["agent"] = winrt::to_string(state.agent);
            if (!state.pendingAgent.empty()) root["pendingAgent"] = winrt::to_string(state.pendingAgent);
            auto& bindings = root["bindings"] = Json::Value{ Json::objectValue };
            for (const auto& [agent, binding] : state.bindings)
            {
                if (agent.empty() || binding.nativeId.empty())
                    throw std::invalid_argument{ "Bot binding requires agent and native ID" };
                auto& value = bindings[winrt::to_string(agent)];
                value["nativeId"] = winrt::to_string(binding.nativeId);
                value["appliedThrough"] = Json::UInt64{ binding.appliedThrough };
            }
            std::filesystem::create_directories(path.parent_path());
            GUID id{};
            THROW_IF_FAILED(CoCreateGuid(&id));
            wchar_t suffix[40]{};
            StringFromGUID2(id, suffix, ARRAYSIZE(suffix));
            auto temporary = path;
            temporary += suffix;
            temporary += L".tmp";
            const auto cleanup = wil::scope_exit([&] {
                std::error_code error;
                std::filesystem::remove(temporary, error);
            });
            {
                std::ofstream output{ temporary, std::ios::binary | std::ios::trunc };
                output.exceptions(std::ios::badbit | std::ios::failbit);
                output << Json::writeString(Json::StreamWriterBuilder{}, root);
                output.close();
            }
            THROW_IF_WIN32_BOOL_FALSE(MoveFileExW(temporary.c_str(), path.c_str(),
                                                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
        }
    }

    // Returns: 默认 Bot 的独立目录。Raises: 无法定位用户目录。
    inline std::filesystem::path DefaultBotDirectory()
    {
        PWSTR profile{};
        THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
        const auto freeProfile = wil::scope_exit([&] { CoTaskMemFree(profile); });
        return std::filesystem::path{ profile } / L".agent-dock" / L"bots" / L"default";
    }

    // Returns: 自动化独立会话的目录（与默认 Bot 隔离）。Raises: 无法定位用户目录。
    inline std::filesystem::path AutomationBotDirectory()
    {
        PWSTR profile{};
        THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
        const auto freeProfile = wil::scope_exit([&] { CoTaskMemFree(profile); });
        return std::filesystem::path{ profile } / L".agent-dock" / L"bots" / L"automation";
    }

    // Args: directory 为 Bot 目录，edit 在锁内编辑最新状态并返回是否写入。
    // Returns: 当前状态，缺失时初始化。Raises: 锁、验证或持久化失败。
    template<typename Edit>
    BotState UpdateBotState(const std::filesystem::path& directory, Edit&& edit)
    {
        const bool isAutomation = directory.filename() == L"automation";
        const auto name = bot_detail::ObjectName(isAutomation ? L"AutomationConfig" : L"Config");
        wil::unique_handle mutex{ CreateMutexW(nullptr, FALSE, name.c_str()) };
        THROW_LAST_ERROR_IF_NULL(mutex.get());
        const auto result = WaitForSingleObject(mutex.get(), 5000);
        THROW_LAST_ERROR_IF(result == WAIT_FAILED);
        if (result != WAIT_OBJECT_0 && result != WAIT_ABANDONED)
            throw std::runtime_error{ "等待 Bot 配置锁超时。" };
        const auto unlock = wil::scope_exit([&] { ReleaseMutex(mutex.get()); });
        const auto path = directory / L"bot.json";
        const auto exists = std::filesystem::exists(path);
        auto state = exists ? bot_detail::Read(path) : BotState{};
        auto draft = state;
        if (edit(draft))
        {
            bot_detail::Write(path, draft);
            return draft;
        }
        if (!exists)
            bot_detail::Write(path, state);
        return state;
    }

    // Args: directory 为 Bot 目录。Returns: 当前配置。Raises: 配置损坏或无法初始化。
    inline BotState LoadBotState(const std::filesystem::path& directory = DefaultBotDirectory())
    {
        return UpdateBotState(directory, [](const BotState&) { return false; });
    }

    // 读取自动化独立会话配置；若尚未单独配置 Agent，默认继承「我的助手」当前 Agent。
    inline BotState LoadAutomationBotState()
    {
        auto state = LoadBotState(AutomationBotDirectory());
        if (state.agent.empty())
        {
            try
            {
                const auto fallback = LoadBotState(DefaultBotDirectory());
                if (!fallback.agent.empty())
                {
                    state = UpdateBotState(AutomationBotDirectory(), [&](BotState& draft) {
                        if (!draft.agent.empty()) return false;
                        draft.SwitchDirectly(fallback.agent);
                        return true;
                    });
                }
            }
            catch (...) {}
        }
        return state;
    }

    // Returns: 窗口所有权句柄，已有窗口持有时为空。Raises: 无法登记系统对象。
    // 宿主在终端实际关闭后释放句柄，进程退出时由系统回收。
    inline wil::unique_handle TryClaimDefaultBotWindow()
    {
        const auto name = bot_detail::ObjectName(L"Window");
        wil::unique_handle claim{ CreateEventW(nullptr, FALSE, FALSE, name.c_str()) };
        const auto error = GetLastError();
        THROW_HR_IF(HRESULT_FROM_WIN32(error), !claim.get());
        if (error == ERROR_ALREADY_EXISTS)
            return {};
        return claim;
    }

    // Returns: 自动化独立会话窗口所有权句柄，已有窗口持有时为空。
    inline wil::unique_handle TryClaimAutomationBotWindow()
    {
        const auto name = bot_detail::ObjectName(L"AutomationWindow");
        wil::unique_handle claim{ CreateEventW(nullptr, FALSE, FALSE, name.c_str()) };
        const auto error = GetLastError();
        THROW_HR_IF(HRESULT_FROM_WIN32(error), !claim.get());
        if (error == ERROR_ALREADY_EXISTS)
            return {};
        return claim;
    }

    // Returns: 配置写入期间是否已有助手所有者。Raises: 无法读取事件状态。
    inline bool BotWindowOwned()
    {
        const auto name = bot_detail::ObjectName(L"Window");
        wil::unique_handle owner{ OpenEventW(SYNCHRONIZE, FALSE, name.c_str()) };
        if (owner) return true;
        const auto error = GetLastError();
        THROW_HR_IF(HRESULT_FROM_WIN32(error), error != ERROR_FILE_NOT_FOUND);
        return false;
    }

    // Returns: 自动化会话是否已被某窗口持有。
    inline bool AutomationBotWindowOwned()
    {
        const auto name = bot_detail::ObjectName(L"AutomationWindow");
        wil::unique_handle owner{ OpenEventW(SYNCHRONIZE, FALSE, name.c_str()) };
        if (owner) return true;
        const auto error = GetLastError();
        THROW_HR_IF(HRESULT_FROM_WIN32(error), error != ERROR_FILE_NOT_FOUND);
        return false;
    }

    // Returns: 是否已通知同一用户的助手窗口。Raises: 无法获取用户身份。
    inline bool RequestBotFocus()
    {
        const auto name = bot_detail::ObjectName(L"Window");
        wil::unique_handle owner{ OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str()) };
        return owner && SetEvent(owner.get());
    }

    // Returns: 是否已通知同一用户的自动化会话窗口。
    inline bool RequestAutomationBotFocus()
    {
        const auto name = bot_detail::ObjectName(L"AutomationWindow");
        wil::unique_handle owner{ OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str()) };
        return owner && SetEvent(owner.get());
    }
}

#pragma once
#include "DockMemoryHost.h"
#include <filesystem>
#include <shlobj.h>

namespace agent_dock
{
    // 进程唯一服务及启动门；用户视图和 Agent 端点共享同一锁与服务世代。
    struct DockServiceHosts
    {
        std::shared_ptr<DockMemoryHost> host{std::make_shared<DockMemoryHost>()};
        std::mutex gate;
        bool started{};
        std::filesystem::path dataRoot;
        uint64_t sequence{}, epoch{1};
        // 取得进程期共享状态。 Args: 无。 Returns: 共享状态。 Raises: 内存分配失败。
        static DockServiceHosts& Shared() { static auto state = new DockServiceHosts{}; return *state; }
        // 获取全局记忆配置与服务共用的数据目录。
        // Args: 无。Returns: 用户数据目录。Raises: Windows 目录查询失败。
        static std::filesystem::path MemoryRoot()
        {
            wil::unique_cotaskmem_string profile;
            THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
            return std::filesystem::path{profile.get()} / L".agent-dock";
        }
        // 返回当前记忆服务使用的说明文件，供外部编辑器打开。
        // Args: 无。Returns: 说明文件的绝对路径。Raises: 用户目录查询错误。
        std::filesystem::path InstructionsPath()
        {
            std::lock_guard lock{gate};
            return (dataRoot.empty() ? MemoryRoot() : dataRoot) / L"memory-instructions.md";
        }
        // 持有 gate 后启动唯一服务，不改变既有能力；仅供后台线程。
        // Args: 无。 Returns: 服务状态。 Raises: 文件系统或路径错误。
        HistoryHostResult Ensure()
        {
            if (!started)
            {
                wchar_t executable[32768]{};
                const auto length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
                if (!length || length == ARRAYSIZE(executable)) return {HistoryHostError::Unavailable, {}, L"无法确定服务路径"};
                if (dataRoot.empty()) dataRoot = MemoryRoot();
                std::filesystem::create_directories(dataRoot);
                auto response = host->Start(std::filesystem::path{executable}.parent_path().wstring(), dataRoot.wstring());
                if (!response.ok()) return response;
                started = true;
            }
            return {};
        }
    };
}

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
        uint64_t sequence{}, epoch{1};
        // 取得进程期共享状态。 Args: 无。 Returns: 共享状态。 Raises: 内存分配失败。
        static DockServiceHosts& Shared() { static auto state = new DockServiceHosts{}; return *state; }
        // 持有 gate 后启动唯一服务，不改变既有能力；仅供后台线程。
        // Args: 无。 Returns: 服务状态。 Raises: 文件系统或路径错误。
        HistoryHostResult Ensure()
        {
            if (!started)
            {
                wchar_t executable[32768]{};
                const auto length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
                if (!length || length == ARRAYSIZE(executable)) return {HistoryHostError::Unavailable, {}, L"无法确定服务路径"};
                PWSTR profile{};
                THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
                auto cleanup = wil::scope_exit([&] { CoTaskMemFree(profile); });
                auto root = std::filesystem::path{profile} / L".agent-dock";
                std::filesystem::create_directories(root);
                auto response = host->Start(std::filesystem::path{executable}.parent_path().wstring(), root.wstring());
                if (!response.ok()) return response;
                started = true;
            }
            return {};
        }
    };
}

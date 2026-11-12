#pragma once
#include "DockHistoryHost.h"
#include <filesystem>
#include <shlobj.h>
namespace agent_dock::history_ui
{
    // 应用进程共用宿主；退出时由系统关闭 Job，避免静态析构等待 UI。
    // Args: 无。 Returns: 唯一宿主。 Raises: 内存分配失败。
    inline DockHistoryHost& Host()
    {
        static auto host = new DockHistoryHost{};
        return *host;
    }
    // 在工作线程独占启动与请求；错误保留真实传输分类。
    // Args: method: 协议操作；params: 可信 UI 参数。 Returns: 服务响应。 Raises: 文件系统错误。
    inline HistoryHostResult Exchange(const std::string& method, Json::Value params, const std::shared_ptr<HistoryQueryCancellation>& cancellation = {})
    {
        const auto cancelled = [&] { return cancellation && cancellation->IsCancelled(); };
        const auto cancelResult = [] { return HistoryHostResult{HistoryHostError::Cancelled, {}, L"查询已取消"}; };
        if (cancelled()) return cancelResult();
        static std::mutex gate;
        std::unique_lock lock{ gate, std::try_to_lock };
        if (!lock.owns_lock()) return { HistoryHostError::Busy, {}, L"历史服务正在处理其他窗口请求，请重试" };
        if (cancelled()) return cancelResult();
        auto& host = Host();
        if (!host.IsRunning())
        {
            host.Stop();
            wchar_t executable[32768]{};
            const auto length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
            if (!length || length == ARRAYSIZE(executable)) return { HistoryHostError::Unavailable, {}, L"无法确定历史服务路径" };
            PWSTR profile{};
            THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
            const auto release = wil::scope_exit([&] { CoTaskMemFree(profile); });
            const auto directory = std::filesystem::path{ profile } / L".agent-dock" / L"history";
            std::filesystem::create_directories(directory);
            if (cancelled()) return cancelResult();
            auto started = host.Start((std::filesystem::path{ executable }.parent_path() / L"history-service.exe").wstring(), directory.wstring());
            if (!started.ok()) return started;
        }
        if (cancelled()) return cancelResult();
        static uint64_t sequence{};
        Json::Value request{ Json::objectValue };
        request["request_id"] = "history-ui-" + std::to_string(++sequence);
        request["method"] = method;
        request["params"] = std::move(params);
        if (cancellation && (method == "search" || method == "list_sessions" || method == "context")) return host.RequestQuery(request, cancellation);
        return host.Request(request);
    }

}

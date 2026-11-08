#include "pch.h"
#include "DockClientProbe.h"
#include <filesystem>
#include <algorithm>
#include <cwctype>
namespace agent_dock
{
    namespace
    {
        std::wstring Unquote(std::wstring value)
        {
            if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
                return value.substr(1, value.size() - 2);
            return value;
        }
        // 检查候选文件，不调用 Shell 或搜索 API。
        // Args: path: 绝对候选路径。
        // Returns: 规范路径，或包含系统错误码的失败原因。
        ResolveResult Check(const std::filesystem::path& path)
        {
            if (!path.is_absolute()) return {false, {}, L"路径必须为绝对路径"};
            auto extension = path.extension().wstring();
            std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
            if (extension != L".exe" && extension != L".cmd" && extension != L".bat")
                return {false, {}, L"仅支持 .exe、.cmd、.bat 文件"};
            std::error_code error;
            const auto regular = std::filesystem::is_regular_file(path, error);
            if (error) return {false, {}, L"读取文件失败，Windows 错误码 " + std::to_wstring(error.value())};
            if (!regular) return {false, {}, L"路径不存在或不是普通文件"};
            const auto canonical = std::filesystem::canonical(path, error);
            if (error) return {false, {}, L"规范化路径失败，Windows 错误码 " + std::to_wstring(error.value())};
            extension = canonical.extension().wstring();
            std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
            if (extension != L".exe" && extension != L".cmd" && extension != L".bat")
                return {false, {}, L"最终目标仅支持 .exe、.cmd、.bat 文件"};
            return {true, canonical.wstring(), L"路径已找到，尚待版本检测"};
        }
    }
    ResolveResult DockClientProbe::Resolve(const ProbeRequest& request, const std::wstring& pathEnvironment) const
    {
        const wchar_t* command{};
        switch (request.kind)
        {
        case AgentKind::Codex: command = L"codex"; break;
        case AgentKind::ClaudeCode: command = L"claude"; break;
        case AgentKind::OpenCode: command = L"opencode"; break;
        case AgentKind::Pi: command = L"pi"; break;
        case AgentKind::Dsh: command = L"dsh"; break;
        default: return {false, {}, L"未知客户端类型"};
        }
        if (!request.distribution.empty()) return {false, {}, L"本地路径解析不支持 WSL 发行版"};
        if (!request.explicitPath.empty()) return Check(Unquote(request.explicitPath));
        size_t start = 0;
        while (start < pathEnvironment.size())
        {
            const auto end = pathEnvironment.find(L';', start);
            const std::filesystem::path directory{Unquote(pathEnvironment.substr(start, end - start))};
            if (directory.is_absolute())
            {
                for (const auto extension : {L".exe", L".cmd", L".bat"})
                {
                    auto result = Check(directory / (std::wstring{command} + extension));
                    if (result.found) return result;
                }
            }
            if (end == std::wstring::npos) break;
            start = end + 1;
        }
        return {false, {}, L"给定 PATH 的绝对目录中未找到客户端文件"};
    }
}

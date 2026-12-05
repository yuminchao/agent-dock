#include "pch.h"
#include "DockClientProbe.h"
#include "DockProcessRunner.h"
#include <filesystem>
#include <algorithm>
#include <cwctype>
#include <regex>
#include <fstream>
namespace agent_dock
{
    // 解析客户端并以固定参数验证版本及已支持的终端入口，仅供后台调用。
    // Args:
    //     request: 客户端类型及可选路径；pathEnvironment: 显式 PATH。
    // Returns:
    //     仅完整、成功且包含版本号的输出返回 available；不证明安装来源。
    // Raises:
    //     std::bad_alloc: 缓冲区分配失败；std::regex_error: 版本模式初始化失败。
    ProbeResult DockClientProbe::Probe(const ProbeRequest& request, const std::wstring& pathEnvironment) const
    {
        const auto resolved = Resolve(request, pathEnvironment);
        if (!resolved.found) return {false, {}, {}, resolved.reason};
        auto executable = resolved.executable;
        auto commandLine = L"\"" + executable + L"\" --version";
        auto extension = std::filesystem::path{executable}.extension().wstring();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        if (extension == L".cmd" || extension == L".bat")
        {
            if (executable.find_first_of(L"%\r\n\"") != std::wstring::npos)
                return {false, resolved.executable, {}, L"批处理路径不支持百分号、换行或双引号"};
            wchar_t systemDirectory[MAX_PATH]{};
            const auto length = GetSystemDirectoryW(systemDirectory, ARRAYSIZE(systemDirectory));
            if (!length || length >= ARRAYSIZE(systemDirectory))
                return {false, resolved.executable, {}, L"无法读取系统命令解释器目录"};
            executable = (std::filesystem::path{systemDirectory} / L"cmd.exe").wstring();
            commandLine = L"\"" + executable + L"\" /d /v:off /s /c \"\"" + resolved.executable + L"\" --version\"";
        }
        const auto result = DockProcessRunner{}.Run(executable, commandLine, 5000);
        if (!result.started)
            return {false, resolved.executable, {}, L"无法启动客户端，Windows 错误码 " + std::to_wstring(result.error)};
        if (result.error)
            return {false, resolved.executable, {}, L"无法读取客户端版本结果，Windows 错误码 " + std::to_wstring(result.error)};
        if (result.timedOut)
            return {false, resolved.executable, {}, L"客户端版本检测超时（5 秒）"};
        if (result.truncated)
            return {false, resolved.executable, {}, L"客户端版本输出过长或未完整读取"};
        if (result.exitCode)
            return {false, resolved.executable, {}, L"客户端版本命令失败，退出码 " + std::to_wstring(result.exitCode)};
        const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, result.output.data(), static_cast<int>(result.output.size()), nullptr, 0);
        if (!length) return {false, resolved.executable, {}, L"版本输出为空或不是有效 UTF-8"};
        std::wstring output(length, L'\0');
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, result.output.data(), static_cast<int>(result.output.size()), output.data(), length))
            return {false, resolved.executable, {}, L"版本输出 UTF-8 转换失败"};
        const std::wregex versionPattern{LR"([0-9]+\.[0-9]+)"};
        size_t start = 0;
        while (start < output.size())
        {
            const auto end = output.find_first_of(L"\r\n", start);
            const auto line = output.substr(start, end - start);
            if (std::regex_search(line, versionPattern))
            {
                if (line.size() > 1024) return {false, resolved.executable, {}, L"版本行超过 1024 字符"};
                if (request.kind == AgentKind::Dsh)
                {
                    // 以另一固定公开参数检测，避免无参数启动默认 Web 或终端会话入口。
                    // 版本成功不等于默认入口可交互；新版 dsh 的 Web 启动器不满足终端要求。
                    auto helpCommand = commandLine;
                    helpCommand.replace(helpCommand.rfind(L"--version"), std::wstring{L"--version"}.size(), L"--help");
                    const auto help = DockProcessRunner{}.Run(executable, helpCommand, 5000);
                    if (!help.started || help.error || help.timedOut || help.truncated || help.exitCode)
                        return {false, resolved.executable, line, L"dsh TUI 帮助检测失败，请检查终端交互客户端路径"};
                    const auto helpLength = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, help.output.data(), static_cast<int>(help.output.size()), nullptr, 0);
                    if (!helpLength) return {false, resolved.executable, line, L"dsh TUI 帮助为空或不是有效 UTF-8"};
                    std::wstring helpText(helpLength, L'\0');
                    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, help.output.data(), static_cast<int>(help.output.size()), helpText.data(), helpLength))
                        return {false, resolved.executable, line, L"dsh TUI 帮助转换失败"};
                    if (helpText.find(L"interactive coding agent for your terminal") == std::wstring::npos || helpText.find(L"--resume") == std::wstring::npos)
                        return {false, resolved.executable, line, L"需要已验证的 dsh TUI 客户端；当前入口不具备已支持的终端交互与恢复能力"};
                }
                return {true, resolved.executable, line, L"版本验证成功"};
            }
            if (end == std::wstring::npos) break;
            start = end + 1;
        }
        return {false, resolved.executable, {}, L"输出未包含版本号"};
    }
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
        // 官方 npm shim 只用于定位安装目录，带配置引号的启动参数直接交给原生程序。
        // Args: resolved: 已验证入口。Returns: 原生目标或原入口。Raises: 文件系统或内存错误。
        const auto nativeCodex = [&](ResolveResult resolved) {
            if (!resolved.found || request.kind != AgentKind::Codex) return resolved;
            const std::filesystem::path shim{resolved.executable};
            auto extension = shim.extension().wstring();
            std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
            if (extension != L".cmd" && extension != L".bat") return resolved;
            std::ifstream input{shim, std::ios::binary};
            std::string content(65536, '\0');
            input.read(content.data(), static_cast<std::streamsize>(content.size()));
            content.resize(static_cast<size_t>(input.gcount()));
            if (content.find("@openai\\codex\\bin\\codex.js") == std::string::npos &&
                content.find("@openai/codex/bin/codex.js") == std::string::npos) return resolved;
            const auto package = shim.parent_path() / L"node_modules/@openai/codex";
            for (const auto& vendor : {package / L"node_modules/@openai/codex-win32-x64/vendor", shim.parent_path() / L"node_modules/@openai/codex-win32-x64/vendor", package / L"vendor"})
                for (const auto* binary : {L"x86_64-pc-windows-msvc/bin/codex.exe", L"x86_64-pc-windows-msvc/codex/codex.exe"})
                {
                    auto native = Check(vendor / binary);
                    if (native.found) return native;
                }
            return resolved;
        };
        if (!request.explicitPath.empty()) return nativeCodex(Check(Unquote(request.explicitPath)));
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
                    if (result.found) return nativeCodex(std::move(result));
                }
            }
            if (end == std::wstring::npos) break;
            start = end + 1;
        }
        return {false, {}, L"给定 PATH 的绝对目录中未找到客户端文件"};
    }
}

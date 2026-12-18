// Copyright (c) Microsoft Corporation. Licensed under the MIT License.
#pragma once
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <stdexcept>

namespace agent_dock::diagnostics
{
    enum class Level { Debug, Info, Warn, Error };
    inline constexpr const char* DefaultConfig = "[logging]\r\n; debug records debug, info, warn and error. Restart after editing.\r\nlevel=debug\r\n";

    // 从宿主进程路径定位配置与日志根，不使用当前工作目录。
    // Args: 无。Returns: 可执行文件父目录。Raises: Win32 查询或分配失败时抛出标准异常。
    inline std::filesystem::path ExecutableRoot()
    {
        std::wstring buffer(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (!length || length >= buffer.size()) throw std::runtime_error("Executable path unavailable");
        buffer.resize(length);
        return std::filesystem::path{buffer}.parent_path();
    }

    inline std::string Utf8(std::wstring_view text)
    {
        if (text.empty()) return {};
        text = text.substr(0, 8192);
        const auto length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
        std::string result(static_cast<size_t>(length), '\0');
        if (length) WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length, nullptr, nullptr);
        return result;
    }

    inline std::string Trim(std::string value)
    {
        const auto start = value.find_first_not_of(" \r\n\t");
        return start == value.npos ? std::string{} : value.substr(start, value.find_last_not_of(" \r\n\t") - start + 1);
    }
    inline std::string Lower(std::string value)
    {
        for (auto& c : value) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        return value;
    }
    // 转义控制字符并限制单条字段长度，截断后保持 UTF-8 边界。
    // Args: value 为 UTF-8 元数据，limit 为输出字节预算。Returns: 单行安全字段。Raises: 分配失败。
    inline std::string SingleLine(std::string_view value, size_t limit)
    {
        std::string output;
        size_t consumed{};
        for (const auto c : value)
        {
            if (output.size() + 4 > limit) break;
            if (c == '\n') output += "\\n";
            else if (c == '\r') output += "\\r";
            else if (c == '\t') output += "\\t";
            else if (static_cast<unsigned char>(c) < 32 || c == 127) output += '?';
            else output += c;
            ++consumed;
        }
        // 不留下截断的 UTF-8 多字节字符。
        if (consumed < value.size())
        {
            while (!output.empty() && (static_cast<unsigned char>(output.back()) & 0xc0) == 0x80) output.pop_back();
            if (!output.empty() && static_cast<unsigned char>(output.back()) >= 0xc0) output.pop_back();
            output += "...";
        }
        return output;
    }

    class Logger
    {
    public:
        // 初始化一次级别快照，只在配置缺失时创建默认配置。
        // Args: root 为程序根或显式隔离测试根。Returns: 日志器。Raises: 无；文件失败回退调试输出。
        explicit Logger(std::filesystem::path root) noexcept : _root(std::move(root))
        {
            try
            {
                const auto file = _root / L"config.ini";
                const auto handle = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (handle != INVALID_HANDLE_VALUE)
                {
                    DWORD written{};
                    const auto success = WriteFile(handle, DefaultConfig, static_cast<DWORD>(strlen(DefaultConfig)), &written, nullptr);
                    CloseHandle(handle);
                    if (!success || written != strlen(DefaultConfig)) Failure();
                }
                else if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS) Failure();
                std::ifstream input{file, std::ios::binary};
                if (!input) Failure();
                std::string section, selected, line;
                bool selectedPresent{};
                size_t total{};
                while (std::getline(input, line))
                {
                    total += line.size();
                    if (total > 65536) { selected = "invalid"; selectedPresent = true; break; }
                    if (line.starts_with("\xef\xbb\xbf")) line.erase(0, 3);
                    line = Lower(Trim(std::move(line)));
                    if (line.empty() || line[0] == ';' || line[0] == '#') continue;
                    if (line.front() == '[' && line.back() == ']') { section = Trim(line.substr(1, line.size() - 2)); continue; }
                    const auto equal = line.find('=');
                    if (section == "logging" && equal != line.npos && Trim(line.substr(0, equal)) == "level") { selected = Trim(line.substr(equal + 1)); selectedPresent = true; }
                }
                if (selected == "info") _level = Level::Info;
                else if (selected == "warn") _level = Level::Warn;
                else if (selected == "error") _level = Level::Error;
                std::error_code error;
                std::filesystem::create_directories(_root / L"logs", error);
                if (error) Failure();
                if (selectedPresent && selected != "debug" && selected != "info" && selected != "warn" && selected != "error")
                    Write(Level::Warn, "logging", "invalid-level", "fallback=debug");
            }
            catch (...) { Failure(); }
        }

        bool Enabled(Level level) const noexcept { return level >= _level; }

        // 向统一日志一次追加有界 UTF-8 单行。
        // Args: level 为严重度，component/event 为固定名称，details 只传诊断元数据。
        // Returns: 无。Raises: 无；不得因日志失败阻断业务。
        void Write(Level level, std::string_view component, std::string_view event, std::string_view details = {}) noexcept
        {
            if (!Enabled(level)) return;
            try
            {
                std::lock_guard lock{_gate};
                SYSTEMTIME now{};
                GetSystemTime(&now);
                char stamp[40]{};
                sprintf_s(stamp, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
                const auto label = level == Level::Error ? "error" : level == Level::Warn ? "warn" : level == Level::Info ? "info" : "debug";
                std::string record = std::string{stamp} + " [" + label + "] pid=" + std::to_string(GetCurrentProcessId()) + " tid=" + std::to_string(GetCurrentThreadId()) + " [" + SingleLine(component, 120) + "] " + SingleLine(event, 120);
                if (!details.empty()) record += " " + SingleLine(details, 7600);
                record += '\n';
                const auto path = _root / L"logs" / L"agent-dock.log";
                const auto handle = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (handle == INVALID_HANDLE_VALUE) { Failure(); return; }
                DWORD written{};
                const auto success = WriteFile(handle, record.data(), static_cast<DWORD>(record.size()), &written, nullptr);
                CloseHandle(handle);
                if (!success || written != record.size()) Failure();
            }
            catch (...) { Failure(); }
        }

    private:
        void Failure() noexcept { if (!_reported.exchange(true)) OutputDebugStringW(L"Agent Dock: log/config file unavailable; application continues.\n"); }
        std::filesystem::path _root;
        Level _level{Level::Debug};
        std::mutex _gate;
        std::atomic_bool _reported{};
    };

    // 写入当前宿主程序目录，所有参数仅用于诊断，不输出敏感正文。
    // Args: level/component/event/details 为结构化诊断元数据。Returns: 无。Raises: 无。
    inline void Log(Level level, std::string_view component, std::string_view event, std::wstring_view details = {}) noexcept
    {
        try { static Logger logger{ExecutableRoot()}; logger.Write(level, component, event, Utf8(details)); }
        catch (...) { OutputDebugStringW(L"Agent Dock: logger initialization failed.\n"); }
    }
}

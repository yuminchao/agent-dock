#pragma once

#include <string_view>

namespace agent_dock
{
    // 判断终端自动生成的输入回包是否为 OSC 颜色查询响应（OSC 4/10/11/12/17）。
    // Args: wstr 为终端 WriteInputCallback 待写入 ConPTY 的原始序列。
    // Returns: 命中 7-bit（ST/BEL）或 8-bit（C1）封装的 OSC 颜色查询回包时返回 true。
    // Raises: 无异常。
    constexpr bool IsOscColorQueryReply(std::wstring_view wstr) noexcept
    {
        auto stripOsc = [&](std::wstring_view prefix, std::wstring_view suffix) noexcept -> std::wstring_view {
            if (wstr.size() <= prefix.size() + suffix.size())
            {
                return {};
            }
            if (!wstr.starts_with(prefix) || !wstr.ends_with(suffix))
            {
                return {};
            }
            return wstr.substr(prefix.size(), wstr.size() - prefix.size() - suffix.size());
        };

        auto body = stripOsc(L"\x1b]", L"\x1b\\");
        if (body.empty())
        {
            body = stripOsc(L"\x1b]", L"\x07");
        }
        if (body.empty())
        {
            body = stripOsc(L"\x9d", L"\x9c");
        }
        if (body.empty())
        {
            return false;
        }

        if (body.starts_with(L"10;rgb:") ||
            body.starts_with(L"11;rgb:") ||
            body.starts_with(L"12;rgb:") ||
            body.starts_with(L"17;rgb:"))
        {
            return true;
        }

        // OSC 4 调色板索引颜色回包：4;<0-255>;rgb:xxxx/xxxx/xxxx
        if (body.starts_with(L"4;"))
        {
            const auto rest = body.substr(2);
            size_t digits = 0;
            while (digits < rest.size() && digits < 3 && rest[digits] >= L'0' && rest[digits] <= L'9')
            {
                ++digits;
            }
            if (digits > 0 && rest.substr(digits).starts_with(L";rgb:"))
            {
                return true;
            }
        }

        return false;
    }

    // 判断终端自动生成的输入回包是否为 DECRPM 2026 同步输出模式查询响应。
    // Args: wstr 为终端 WriteInputCallback 待写入 ConPTY 的原始序列。
    // Returns: 命中 7-bit 或 8-bit DECRPM 2026 响应（状态码 0~4）时返回 true。
    // Raises: 无异常。
    constexpr bool IsSyncOutputModeReply(std::wstring_view wstr) noexcept
    {
        auto match = [&](std::wstring_view prefix) noexcept {
            if (wstr.size() != prefix.size() + 3)
            {
                return false;
            }
            if (!wstr.starts_with(prefix) || !wstr.ends_with(L"$y"))
            {
                return false;
            }
            const auto code = wstr[prefix.size()];
            return code >= L'0' && code <= L'4';
        };
        return match(L"\x1b[?2026;") || match(L"\x9b?2026;");
    }
}

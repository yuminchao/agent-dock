#pragma once
#include <Windows.h>
#include <json/json.h>
#include <string>
#include <stdexcept>
#include <cstdio>
namespace agent_dock::history_ui
{
    // 将用户本地日期时间转换为 UTC 毫秒，拒绝不存在的日期和格式。
    // Args: text: YYYY-MM-DD HH:MM。 Returns: UTC 毫秒。 Raises: invalid_argument: 输入无效。
    inline Json::Int64 LocalTime(const std::string& text)
    {
        int y{}, m{}, d{}, h{}, n{}; char tail{};
        if (text.size() != 16 || text[4] != '-' || text[7] != '-' || text[10] != ' ' || text[13] != ':' || sscanf_s(text.c_str(), "%4d-%2d-%2d %2d:%2d%c", &y, &m, &d, &h, &n, &tail, 1u) != 5 ||
            y < 1601 || y > 9999 || m < 1 || m > 12 || d < 1 || d > 31 || h < 0 || h > 23 || n < 0 || n > 59) throw std::invalid_argument("local time");
        SYSTEMTIME local{}; local.wYear = static_cast<WORD>(y); local.wMonth = static_cast<WORD>(m); local.wDay = static_cast<WORD>(d);
        local.wHour = static_cast<WORD>(h); local.wMinute = static_cast<WORD>(n);
        SYSTEMTIME utc{}; FILETIME ft{};
        if (!TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc) || !SystemTimeToFileTime(&utc, &ft)) throw std::invalid_argument("local time");
        SYSTEMTIME roundtrip{};
        if (!SystemTimeToTzSpecificLocalTime(nullptr, &utc, &roundtrip) || roundtrip.wYear != local.wYear || roundtrip.wMonth != local.wMonth ||
            roundtrip.wDay != local.wDay || roundtrip.wHour != local.wHour || roundtrip.wMinute != local.wMinute) throw std::invalid_argument("local time");
        ULARGE_INTEGER ticks{}; ticks.LowPart = ft.dwLowDateTime; ticks.HighPart = ft.dwHighDateTime;
        return static_cast<Json::Int64>(ticks.QuadPart / 10000) - 11644473600000LL;
    }
    // 将 UTC 毫秒格式化为本地日期时间；异常历史时间不暴露原始 epoch 输入。
    // Args: value: UTC 毫秒。 Returns: 本地日期时间文本。 Raises: 无。
    inline std::string DisplayTime(Json::Int64 value)
    {
        if (value < -11644473600000LL || value > 253402300799999LL) return "时间超出可显示范围";
        ULARGE_INTEGER ticks{}; ticks.QuadPart = static_cast<unsigned long long>(value + 11644473600000LL) * 10000;
        FILETIME ft{ticks.LowPart, ticks.HighPart}; SYSTEMTIME utc{}, local{};
        if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return "时间不可用";
        char buffer[40]{};
        sprintf_s(buffer, "%04u-%02u-%02u %02u:%02u:%02u", local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute, local.wSecond);
        return buffer;
    }
    // 将本地时间与角色过滤绑定到搜索快照，不替换原有项目及分页。
    // Args: params: 请求参数；role: 原样角色；from/to: 可选本地日期时间。
    // Returns: 无。 Raises: invalid_argument: 时间无效或起止倒置。
    inline void Filters(Json::Value& params, const std::string& role, const std::string& from, const std::string& to)
    {
        if (!role.empty()) params["role"] = role;
        if (!from.empty()) params["from_ms"] = LocalTime(from);
        if (!to.empty()) params["to_ms"] = LocalTime(to);
        if (params.isMember("from_ms") && params.isMember("to_ms") && params["from_ms"].asInt64() > params["to_ms"].asInt64()) throw std::invalid_argument("range");
    }
}

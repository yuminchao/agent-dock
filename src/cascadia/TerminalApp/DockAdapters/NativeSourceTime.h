#pragma once
#include <Windows.h>
#include <optional>
#include <string_view>
namespace agent_dock
{
    // 解析固定来源的 UTC ISO 毫秒时间，不用采集时间冒充原生事件时间。
    // Args: value: YYYY-MM-DDTHH:mm:ss.sssZ。 Returns: UTC 毫秒或空。 Raises: 无。
    inline std::optional<int64_t> NativeSourceTime(std::string_view value)
    {
        if(value.size()!=24 || value[4]!='-' || value[7]!='-' || value[10]!='T' || value[13]!=':' || value[16]!=':' || value[19]!='.' || value[23]!='Z') return {};
        const auto number=[&](size_t start,size_t length)->std::optional<WORD>{WORD result{};for(size_t i=start;i<start+length;++i){if(value[i]<'0'||value[i]>'9')return {};result=static_cast<WORD>(result*10+value[i]-'0');}return result;};
        const auto year=number(0,4), month=number(5,2),day=number(8,2),hour=number(11,2),minute=number(14,2),second=number(17,2),millisecond=number(20,3);
        if(!year||!month||!day||!hour||!minute||!second||!millisecond)return {};
        SYSTEMTIME time{};time.wYear=*year;time.wMonth=*month;time.wDay=*day;time.wHour=*hour;time.wMinute=*minute;time.wSecond=*second;time.wMilliseconds=*millisecond;
        FILETIME file{};if(!SystemTimeToFileTime(&time,&file))return {};
        const auto ticks=(static_cast<uint64_t>(file.dwHighDateTime)<<32)|file.dwLowDateTime;
        if(ticks<116444736000000000ull)return {};
        return static_cast<int64_t>((ticks-116444736000000000ull)/10000);
    }
}

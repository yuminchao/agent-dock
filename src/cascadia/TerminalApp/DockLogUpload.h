#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#endif

namespace agent_dock
{
    inline constexpr size_t kMaxLogUploadBytes = 20u * 1024u * 1024u;

    // 将配置的远程同步服务端地址规范化为 HTTP(S) 日志上传端点。
    // Args: serverUrl 为配置的服务端根地址（支持 https/http/wss/ws）。
    // Returns: 合法上传地址，如 https://host:port/dock/api/agent/logs；地址无效时返回空串。
    // Raises: 分配异常。
    inline std::wstring BuildLogUploadEndpoint(std::wstring_view serverUrl)
    {
        auto trim = [](std::wstring_view s) {
            while (!s.empty() && (s.front() == L' ' || s.front() == L'\t' || s.front() == L'\r' || s.front() == L'\n')) s.remove_prefix(1);
            while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'\r' || s.back() == L'\n')) s.remove_suffix(1);
            return s;
        };
        serverUrl = trim(serverUrl);
        if (serverUrl.empty()) return {};

        std::wstring normalized{ serverUrl };
        if (normalized.starts_with(L"wss://") || normalized.starts_with(L"WSS://"))
        {
            normalized.replace(0, 6, L"https://");
        }
        else if (normalized.starts_with(L"ws://") || normalized.starts_with(L"WS://"))
        {
            normalized.replace(0, 5, L"http://");
        }
        else if (!normalized.starts_with(L"https://") && !normalized.starts_with(L"http://") &&
                 !normalized.starts_with(L"HTTPS://") && !normalized.starts_with(L"HTTP://"))
        {
            return {};
        }

        if (const auto q = normalized.find_first_of(L"?#"); q != std::wstring::npos)
        {
            normalized.erase(q);
        }
        while (!normalized.empty() && normalized.back() == L'/')
        {
            normalized.pop_back();
        }
        if (normalized == L"http:" || normalized == L"https:" || normalized.size() <= 8)
        {
            return {};
        }
        return normalized + L"/api/agent/logs";
    }

    // 规范化上传请求头中的客户端版本号（开发构建归一化为 dev）。
    // Args: rawVersion 为 ReadCurrentDockVersion() 返回的版本文本。
    // Returns: 适合作为目录段的版本号字符串。
    // Raises: 分配异常。
    inline std::wstring NormalizeUploadVersion(std::wstring_view rawVersion)
    {
        while (!rawVersion.empty() && rawVersion.front() == L' ') rawVersion.remove_prefix(1);
        while (!rawVersion.empty() && rawVersion.back() == L' ') rawVersion.remove_suffix(1);
        if (rawVersion.empty() || rawVersion.find(L"开发") != std::wstring_view::npos)
        {
            return L"dev";
        }
        return std::wstring{ rawVersion };
    }

    // 对 UTF-8 字符串执行 RFC 3986 百分号编码，便于安全放入 ASCII HTTP 请求头。
    // Args: utf8 为待编码 UTF-8 字符串。
    // Returns: 百分号编码后的 ASCII 字符串。
    // Raises: 分配异常。
    inline std::string PercentEncodeUtf8(std::string_view utf8)
    {
        static constexpr char kHex[] = "0123456789ABCDEF";
        std::string out;
        out.reserve(utf8.size() * 3);
        for (const unsigned char c : utf8)
        {
            const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
            if (unreserved)
            {
                out.push_back(static_cast<char>(c));
            }
            else
            {
                out.push_back('%');
                out.push_back(kHex[(c >> 4) & 0x0F]);
                out.push_back(kHex[c & 0x0F]);
            }
        }
        return out;
    }

    struct LogTailReadResult
    {
        bool ok{};
        bool truncated{};
        uint64_t originalBytes{};
        std::string data;
        std::wstring error;
    };

    // 共享只读方式读取本地日志文件，超过 maxBytes 时截取最新尾部字节，不阻塞运行期日志写入。
    // Args: logPath 为日志文件路径；maxBytes 为最大读取字节数。
    // Returns: 读取结果及是否截断标记。
    // Raises: 分配异常。
    inline LogTailReadResult ReadLogTailForUpload(const std::filesystem::path& logPath, size_t maxBytes = kMaxLogUploadBytes)
    {
        LogTailReadResult result;
#ifdef _WIN32
        HANDLE handle = CreateFileW(
            logPath.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (handle == INVALID_HANDLE_VALUE)
        {
            result.error = L"当前目录下暂无可上传的日志文件";
            return result;
        }
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(handle, &size) || size.QuadPart <= 0)
        {
            CloseHandle(handle);
            result.error = L"日志文件为空，无需上传";
            return result;
        }
        result.originalBytes = static_cast<uint64_t>(size.QuadPart);
        uint64_t offset = 0;
        size_t toRead = static_cast<size_t>(std::min<uint64_t>(result.originalBytes, maxBytes));
        if (result.originalBytes > maxBytes)
        {
            offset = result.originalBytes - maxBytes;
            result.truncated = true;
        }
        if (offset > 0)
        {
            LARGE_INTEGER move{};
            move.QuadPart = static_cast<LONGLONG>(offset);
            if (!SetFilePointerEx(handle, move, nullptr, FILE_BEGIN))
            {
                CloseHandle(handle);
                result.error = L"无法定位日志文件末尾";
                return result;
            }
        }
        result.data.resize(toRead);
        size_t totalRead = 0;
        while (totalRead < toRead)
        {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(toRead - totalRead, 1024u * 1024u));
            DWORD readNow = 0;
            if (!ReadFile(handle, result.data.data() + totalRead, chunk, &readNow, nullptr))
            {
                CloseHandle(handle);
                result.data.clear();
                result.error = L"读取日志文件失败";
                return result;
            }
            if (readNow == 0) break;
            totalRead += readNow;
        }
        CloseHandle(handle);
        result.data.resize(totalRead);
        if (result.data.empty())
        {
            result.error = L"日志文件为空，无需上传";
            return result;
        }
        result.ok = true;
        return result;
#else
        std::ifstream in{ logPath, std::ios::binary };
        if (!in)
        {
            result.error = L"当前目录下暂无可上传的日志文件";
            return result;
        }
        in.seekg(0, std::ios::end);
        const auto len = static_cast<uint64_t>(in.tellg());
        if (len == 0)
        {
            result.error = L"日志文件为空，无需上传";
            return result;
        }
        result.originalBytes = len;
        size_t toRead = static_cast<size_t>(std::min<uint64_t>(len, maxBytes));
        if (len > maxBytes)
        {
            in.seekg(static_cast<std::streamoff>(len - maxBytes), std::ios::beg);
            result.truncated = true;
        }
        else
        {
            in.seekg(0, std::ios::beg);
        }
        result.data.resize(toRead);
        in.read(result.data.data(), static_cast<std::streamsize>(toRead));
        result.data.resize(static_cast<size_t>(in.gcount()));
        result.ok = !result.data.empty();
        return result;
#endif
    }

#ifdef _WIN32
    struct LogUploadResponse
    {
        bool ok{};
        DWORD statusCode{};
        std::string body;
        std::wstring error;
    };

    // 通过 WinHTTP 向 agent-dock-server 上传原始日志字节流。
    // Args: endpointUrl 为规范化上传 URL；bearerToken 为接入密钥；deviceNameUtf8Encoded 为百分号编码机器名；
    //       version 为规范化版本号；logDate 为 YYYY-MM-DD；payload 为日志字节内容。
    // Returns: HTTP 状态码与响应正文。
    // Raises: 分配异常。
    inline LogUploadResponse UploadLogViaWinHttp(
        const std::wstring& endpointUrl,
        const std::wstring& bearerToken,
        const std::wstring& deviceNameEncoded,
        const std::wstring& version,
        const std::wstring& logDate,
        const std::string& payload)
    {
        LogUploadResponse resp;
        URL_COMPONENTS comps{};
        comps.dwStructSize = sizeof(comps);
        comps.dwHostNameLength = static_cast<DWORD>(-1);
        comps.dwUrlPathLength = static_cast<DWORD>(-1);
        comps.dwExtraInfoLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(endpointUrl.c_str(), static_cast<DWORD>(endpointUrl.size()), 0, &comps))
        {
            resp.error = L"服务端地址格式无效";
            return resp;
        }
        const std::wstring host{ comps.lpszHostName, comps.dwHostNameLength };
        std::wstring path{ comps.lpszUrlPath, comps.dwUrlPathLength };
        if (comps.dwExtraInfoLength > 0 && comps.lpszExtraInfo)
        {
            path.append(comps.lpszExtraInfo, comps.dwExtraInfoLength);
        }
        const bool isHttps = comps.nScheme == INTERNET_SCHEME_HTTPS;

        HINTERNET hSession = WinHttpOpen(L"AgentDock-LogUpload/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSession)
        {
            resp.error = L"无法初始化 HTTP 会话";
            return resp;
        }
        WinHttpSetTimeouts(hSession, 10000, 15000, 60000, 60000);
        HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), comps.nPort, 0);
        if (!hConnect)
        {
            WinHttpCloseHandle(hSession);
            resp.error = L"无法连接远程同步服务端";
            return resp;
        }
        HINTERNET hRequest = WinHttpOpenRequest(
            hConnect,
            L"POST",
            path.c_str(),
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            isHttps ? WINHTTP_FLAG_SECURE : 0);
        if (!hRequest)
        {
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            resp.error = L"无法创建日志上传请求";
            return resp;
        }

        std::wstring headers;
        headers += L"Authorization: Bearer " + bearerToken + L"\r\n";
        headers += L"Content-Type: application/octet-stream\r\n";
        headers += L"X-Agent-Device-Name: " + deviceNameEncoded + L"\r\n";
        headers += L"X-Agent-Version: " + version + L"\r\n";
        headers += L"X-Agent-Log-Date: " + logDate + L"\r\n";

        const BOOL sent = WinHttpSendRequest(
            hRequest,
            headers.c_str(),
            static_cast<DWORD>(headers.size()),
            const_cast<char*>(payload.data()),
            static_cast<DWORD>(payload.size()),
            static_cast<DWORD>(payload.size()),
            0);
        if (!sent || !WinHttpReceiveResponse(hRequest, nullptr))
        {
            WinHttpCloseHandle(hRequest);
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            resp.error = L"上传日志失败，请检查网络连接与服务端状态";
            return resp;
        }

        DWORD statusSize = sizeof(resp.statusCode);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &resp.statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0)
        {
            std::string chunk(avail, '\0');
            DWORD got = 0;
            if (!WinHttpReadData(hRequest, chunk.data(), avail, &got) || got == 0) break;
            chunk.resize(got);
            resp.body.append(chunk);
            if (resp.body.size() >= 64 * 1024) break;
        }

        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);

        resp.ok = resp.statusCode >= 200 && resp.statusCode < 300;
        if (!resp.ok)
        {
            if (resp.statusCode == 401) resp.error = L"上传日志被拒绝：接入密钥无效";
            else if (resp.statusCode == 413) resp.error = L"上传日志超过服务端体积限制";
            else if (resp.statusCode == 404) resp.error = L"服务端暂未升级日志上传接口（404）";
            else resp.error = L"上传日志失败（HTTP " + std::to_wstring(resp.statusCode) + L"）";
        }
        return resp;
    }
#endif
}

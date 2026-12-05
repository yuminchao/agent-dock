#pragma once

#include <filesystem>
#include <fstream>
#include <json/json.h>
#include <optional>
#include <string>

namespace agent_dock
{
    struct BatBootstrapResult
    {
        bool ok{};
        std::wstring executable;
        std::wstring version;
    };

    // 解析并校验交互式 .bat 检测脚本写出的结果 JSON。
    // Args: resultFile 为本次检测专用的结果文件路径。
    // Returns: 有效且指向真实存在绝对文件的检测结果，否则返回 std::nullopt。
    inline std::optional<BatBootstrapResult> ReadBatBootstrapResult(const std::filesystem::path& resultFile) noexcept
    {
        try
        {
            std::error_code ec;
            if (resultFile.empty() || !std::filesystem::exists(resultFile, ec) ||
                std::filesystem::is_symlink(resultFile, ec) || !std::filesystem::is_regular_file(resultFile, ec))
                return std::nullopt;
            if (std::filesystem::file_size(resultFile, ec) > 65536 || ec)
                return std::nullopt;

            std::ifstream input{ resultFile, std::ios::binary };
            if (!input) return std::nullopt;
            Json::CharReaderBuilder builder;
            builder["strictRoot"] = true;
            Json::Value root;
            if (!Json::parseFromStream(builder, input, &root, nullptr) || !root.isObject())
                return std::nullopt;
            if (!root["ok"].isBool() || !root["ok"].asBool() || !root["executable"].isString())
                return std::nullopt;

            const std::wstring executable{ winrt::to_hstring(root["executable"].asString()) };
            const std::filesystem::path execPath{ executable };
            if (executable.empty() || !execPath.is_absolute() || !std::filesystem::is_regular_file(execPath, ec) || ec)
                return std::nullopt;

            BatBootstrapResult result;
            result.ok = true;
            result.executable = executable;
            if (root["version"].isString())
                result.version = std::wstring{ winrt::to_hstring(root["version"].asString()) };
            if (result.version.empty())
                result.version = L"verified";
            return result;
        }
        catch (...)
        {
            return std::nullopt;
        }
    }
}

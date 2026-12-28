#pragma once

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#ifdef _WIN32
#include <windows.h>
#endif

namespace agent_dock
{
    struct GitBranchInfo
    {
        std::wstring branch;
        std::wstring repoRoot;
        bool detached{};
    };

    struct GitBranchProbeResult
    {
        std::optional<GitBranchInfo> info;
        std::wstring reason;
        std::wstring normalizedDir;
    };

    namespace git_detail
    {
        inline std::string TrimAscii(std::string value)
        {
            const auto first = value.find_first_not_of(" \t\r\n");
            if (first == std::string::npos) return {};
            const auto last = value.find_last_not_of(" \t\r\n");
            return value.substr(first, last - first + 1);
        }

        inline std::wstring Utf8ToWide(std::string_view text)
        {
            if (text.empty()) return {};
#ifdef _WIN32
            const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            if (len <= 0) return {};
            std::wstring out(static_cast<size_t>(len), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), len);
            return out;
#else
            return std::wstring(text.begin(), text.end());
#endif
        }

        inline std::wstring StripWin32Prefix(std::wstring path)
        {
            if (path.compare(0, 8, LR"(\\?\UNC\)") == 0)
            {
                return LR"(\\)" + path.substr(8);
            }
            if (path.compare(0, 4, LR"(\\?\)") == 0)
            {
                path.erase(0, 4);
            }
            return path;
        }

        inline std::optional<std::string> ReadFirstLine(const std::filesystem::path& file)
        {
            std::ifstream input(file, std::ios::binary);
            if (!input.is_open()) return std::nullopt;
            std::string line;
            if (!std::getline(input, line)) return std::nullopt;
            return TrimAscii(std::move(line));
        }

        inline bool IsHexSha(std::string_view text)
        {
            if (text.size() < 7 || text.size() > 64) return false;
            return std::all_of(text.begin(), text.end(), [](unsigned char ch) {
                return std::isxdigit(ch) != 0;
            });
        }
    }

    // 零子进程解析指定目录所在 Git 仓库的当前分支并返回诊断原因（兼容普通仓库、Worktree/Submodule 与 detached HEAD）。
    // Args: directory 为目标目录路径。
    // Returns: GitBranchProbeResult，包含解析结果、标准化路径及未命中原因。
    // Raises: 无；文件系统异常由 error_code 吸收。
    inline GitBranchProbeResult ResolveGitBranchWithDiag(std::wstring directory)
    {
        GitBranchProbeResult result;
        directory = git_detail::StripWin32Prefix(std::move(directory));
        result.normalizedDir = directory;
        if (directory.empty())
        {
            result.reason = L"empty_dir";
            return result;
        }

        std::error_code ec;
        std::filesystem::path current(directory);
        if (!std::filesystem::exists(current, ec))
        {
            result.reason = ec ? L"stat_error" : L"not_found";
            return result;
        }
        ec.clear();
        if (std::filesystem::is_regular_file(current, ec))
        {
            current = current.parent_path();
        }
        ec.clear();
        if (!std::filesystem::is_directory(current, ec))
        {
            result.reason = ec ? L"stat_error" : L"not_directory";
            return result;
        }

        for (int depth = 0; depth < 64; ++depth)
        {
            const auto dotGit = current / L".git";
            std::filesystem::path headPath;
            ec.clear();
            if (std::filesystem::is_directory(dotGit, ec))
            {
                headPath = dotGit / L"HEAD";
            }
            else if (ec.clear(), std::filesystem::is_regular_file(dotGit, ec))
            {
                const auto line = git_detail::ReadFirstLine(dotGit);
                if (line && line->rfind("gitdir:", 0) == 0)
                {
                    const auto rawGitDir = git_detail::TrimAscii(line->substr(7));
                    if (!rawGitDir.empty())
                    {
                        std::filesystem::path resolved(git_detail::Utf8ToWide(rawGitDir));
                        if (resolved.is_relative())
                        {
                            resolved = (current / resolved).lexically_normal();
                        }
                        headPath = resolved / L"HEAD";
                    }
                }
                if (headPath.empty())
                {
                    result.reason = L"invalid_gitdir_file";
                    return result;
                }
            }

            if (!headPath.empty())
            {
                const auto headLine = git_detail::ReadFirstLine(headPath);
                if (!headLine || headLine->empty())
                {
                    result.reason = L"head_unreadable";
                    return result;
                }
                constexpr std::string_view refHeads = "ref: refs/heads/";
                constexpr std::string_view refPrefix = "ref: ";
                GitBranchInfo info;
                info.repoRoot = current.wstring();
                if (headLine->rfind(refHeads, 0) == 0)
                {
                    info.branch = git_detail::Utf8ToWide(headLine->substr(refHeads.size()));
                    info.detached = false;
                }
                else if (headLine->rfind(refPrefix, 0) == 0)
                {
                    info.branch = git_detail::Utf8ToWide(headLine->substr(refPrefix.size()));
                    info.detached = false;
                }
                else if (git_detail::IsHexSha(*headLine))
                {
                    info.branch = L"@" + git_detail::Utf8ToWide(headLine->substr(0, 7));
                    info.detached = true;
                }
                else
                {
                    result.reason = L"head_unrecognized";
                    return result;
                }
                if (info.branch.empty())
                {
                    result.reason = L"head_empty_branch";
                    return result;
                }
                result.info = std::move(info);
                result.reason = L"ok";
                return result;
            }

            const auto parent = current.parent_path();
            if (parent.empty() || parent == current) break;
            current = parent;
        }
        result.reason = L"no_dot_git";
        return result;
    }

    // 零子进程解析指定目录所在 Git 仓库的当前分支（兼容普通仓库、Worktree/Submodule 与 detached HEAD）。
    // Args: directory 为目标目录路径。
    // Returns: GitBranchInfo，非 Git 目录或读取失败返回空。
    // Raises: 无。
    inline std::optional<GitBranchInfo> ResolveGitBranch(std::wstring directory)
    {
        return ResolveGitBranchWithDiag(std::move(directory)).info;
    }
}

#pragma once
#include "DockTypes.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <json/json.h>
#include <map>
#include <sstream>
#include <vector>
#include <winrt/base.h>

namespace agent_dock::extensions
{
    namespace fs = std::filesystem;
    struct Entry
    {
        std::wstring name, source, detail;
    };
    struct Inventory
    {
        std::vector<Entry> skills, servers;
        bool incomplete{};
    };
    using Catalog = std::map<AgentKind, Inventory>;

    // 读取指定长度的 UTF-8 文件。Args: file 为源文件，limit 为最大字节数。
    // Returns: 去除 BOM 的内容。Raises: 文件读取失败。
    inline std::string Read(const fs::path& file, size_t limit)
    {
        std::ifstream stream(file, std::ios::binary);
        if (!stream) throw std::runtime_error("open");
        std::string data(limit, '\0');
        stream.read(data.data(), static_cast<std::streamsize>(limit));
        if (stream.bad()) throw std::runtime_error("read");
        data.resize(static_cast<size_t>(stream.gcount()));
        if (data.starts_with("\xef\xbb\xbf")) data.erase(0, 3);
        return data;
    }

    // 去掉空白和成对引号。Args: value 为单行标量。Returns: 文本。Raises: 内存不足。
    inline std::string Scalar(std::string value)
    {
        const auto first = value.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return {};
        value = value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
        if (value.size() >= 2 && (value.front() == '\'' || value.front() == '"') && value.front() == value.back())
            return value.substr(1, value.size() - 2);
        return value;
    }

    // 遍历技能及插件目录，跳过重解析点。Args: pluginDepth 为插件根到 skills 的最大层数。
    // Returns: 将技能加入 inventory。Raises: 分配失败，单个文件错误标为未完整扫描。
    inline void Skills(Inventory& inventory, const fs::path& root, const std::wstring& source, int pluginDepth = 0, int depth = 0)
    {
        const auto attributes = GetFileAttributesW(root.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return;
        std::error_code ec;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        {
            try
            {
                const auto& file = it->path();
                if (GetFileAttributesW(file.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                if (it->is_directory())
                {
                    if (pluginDepth && file.filename() == L"skills") Skills(inventory, file, source);
                    else if (pluginDepth > 1) Skills(inventory, file, source, pluginDepth - 1);
                    else if (!pluginDepth && depth < 3) Skills(inventory, file, source, 0, depth + 1);
                }
                else if (!pluginDepth && file.filename() == L"SKILL.md" && it->is_regular_file())
                {
                    Entry skill{ root.filename().wstring(), source, {} };
                    std::istringstream input(Read(file, 8192));
                    std::string line;
                    if (std::getline(input, line) && Scalar(line) == "---")
                    {
                        bool multiline = false;
                        while (std::getline(input, line) && Scalar(line) != "---")
                        {
                            if (multiline && !line.empty() && (line.front() == ' ' || line.front() == '\t'))
                            {
                                if (!skill.detail.empty()) skill.detail += L" ";
                                skill.detail += winrt::to_hstring(Scalar(line));
                                continue;
                            }
                            multiline = false;
                            if (line.starts_with("name:") && !Scalar(line.substr(5)).empty())
                                skill.name = winrt::to_hstring(Scalar(line.substr(5)));
                            if (line.starts_with("description:"))
                            {
                                auto description = Scalar(line.substr(12));
                                multiline = description.starts_with('|') || description.starts_with('>');
                                if (!multiline) skill.detail = winrt::to_hstring(description);
                            }
                        }
                    }
                    inventory.skills.push_back(std::move(skill));
                }
            }
            catch (...) { inventory.incomplete = true; }
        }
        if (ec) inventory.incomplete = true;
    }

    // 只收集顶层服务与允许展示的字段。Args: input 为配置内容，toml 指示 Codex 格式。
    // Returns: MCP 服务映射。Raises: 无效节标题。
    inline Json::Value Services(std::istream& input, bool toml)
    {
        Json::Value result(Json::objectValue);
        std::string line, name;
        bool section = false;
        size_t serviceIndent = 0, fieldIndent = 0;
        while (std::getline(input, line))
        {
            const auto indent = line.find_first_not_of(" \t\r");
            if (indent == std::string::npos || line[indent] == '#') continue;
            line.erase(0, indent);
            if (toml && line.front() == '[')
            {
                name.clear();
                if (!line.starts_with("[mcp_servers.")) continue;
                const auto close = line.find(']');
                if (close == std::string::npos) throw std::runtime_error("toml");
                const auto key = line.substr(13, close - 13);
                if (key.find('.') == std::string::npos || (key.size() > 1 && key.front() == '"' && key.find('"', 1) == key.size() - 1))
                    name = Scalar(key);
                continue;
            }
            if (!toml)
            {
                if (!indent)
                {
                    section = Scalar(line.substr(0, line.find('#'))) == "mcp:" || Scalar(line.substr(0, line.find('#'))) == "mcpServers:";
                    name.clear();
                    serviceIndent = 0;
                    continue;
                }
                if (!section) continue;
                if (!serviceIndent) serviceIndent = indent;
                if (indent == serviceIndent)
                {
                    const auto colon = line.find(':');
                    if (colon == std::string::npos) throw std::runtime_error("yaml");
                    name = Scalar(line.substr(0, colon));
                    fieldIndent = 0;
                    continue;
                }
                if (!fieldIndent) fieldIndent = indent;
                if (indent != fieldIndent) continue;
            }
            if (name.empty()) continue;
            const auto sep = line.find(toml ? '=' : ':');
            if (sep == std::string::npos) continue;
            const auto key = Scalar(line.substr(0, sep));
            if (key != "command" && key != "url" && key != "enabled" && key != "type" && key != "transport") continue;
            auto value = Scalar(line.substr(sep + 1));
            if (key == "enabled") result[name][key] = !value.starts_with("false");
            else result[name][key] = value;
        }
        return result;
    }

    // 仅生成安全摘要。Args: servers 为服务映射、source 为来源。Returns: 写入列表。Raises: 配置结构错误。
    inline void Append(Inventory& inventory, const Json::Value& servers, const std::wstring& source)
    {
        if (servers.isNull()) return;
        for (const auto& name : servers.getMemberNames())
        {
            const auto& server = servers[name];
            if (!server.isObject()) { inventory.incomplete = true; continue; }
            const auto& cmd = server["command"];
            const auto& executable = cmd.isArray() && !cmd.empty() ? cmd[0] : cmd;
            std::string summary;
            if (server["url"].isString())
            {
                const auto url = server["url"].asString();
                summary = server["type"] == "sse" || server["transport"] == "sse" ? "sse" : "http";
                const auto start = url.find("://");
                if (url.starts_with("http://") || url.starts_with("https://"))
                {
                    const auto authority = url.substr(0, url.find_first_of("/?# \t\r\n", start + 3));
                    if (authority.find('@') == std::string::npos) summary += " · " + authority;
                }
            }
            else if (executable.isString())
            {
                auto command = executable.asString();
                command = command.substr(0, command.find_first_of(" \t\r\n?#"));
                summary = "stdio · " + command.substr(command.find_last_of("/\\") + 1);
            }
            if (server["enabled"] == false || server["disabled"] == true) summary += " · 已禁用";
            inventory.servers.push_back({ winrt::to_hstring(name).c_str(), source, winrt::to_hstring(summary).c_str() });
        }
    }

    // 独立读取一份配置。Args: project 用于匹配 Claude 项目键。Returns: 更新清单。Raises: 配置错误仅标记该清单。
    inline void Config(Inventory& inventory, const fs::path& file, const std::wstring& source, const fs::path& project = {})
    {
        try
        {
            if (!fs::exists(file)) return;
            constexpr size_t limit = 1024 * 1024;
            const auto data = Read(file, limit + 1);
            if (data.size() > limit) throw std::runtime_error("size");
            std::istringstream input(data);
            if (file.extension() != L".json")
            {
                Append(inventory, Services(input, file.extension() == L".toml"), source);
                return;
            }
            Json::Value parsed;
            Json::CharReaderBuilder reader;
            reader["failIfExtra"] = true;
            reader["stackLimit"] = 64;
            if (!Json::parseFromStream(reader, input, &parsed, nullptr) || !parsed.isObject()) throw std::runtime_error("json");
            const auto& config = parsed;
            Append(inventory, config[file.filename() == L"opencode.json" ? "mcp" : "mcpServers"], source);
            if (!project.empty() && config["projects"].isObject())
            {
                for (const auto& key : config["projects"].getMemberNames())
                {
                    const fs::path path{ winrt::to_hstring(key).c_str() };
                    if (!_wcsicmp(path.lexically_normal().c_str(), project.lexically_normal().c_str()))
                        Append(inventory, config["projects"][key]["mcpServers"], L"项目");
                }
            }
        }
        catch (...) { inventory.incomplete = true; }
    }

    // 收集五种客户端的静态配置。Args: profile 为用户目录，project 为空时只扫描全局。
    // Returns: 按 Agent 分类的只读数据。Raises: 分配失败。
    inline Catalog Scan(const fs::path& profile, const fs::path& project)
    {
        Catalog result;
        Inventory shared;
        Skills(shared, profile / L".agents/skills", L"共享");
        for (auto kind : { AgentKind::Codex, AgentKind::Dsh, AgentKind::Antigravity, AgentKind::OpenCode })
            result[kind] = shared;
        auto& agy = result[AgentKind::Antigravity];
        auto& claude = result[AgentKind::ClaudeCode];
        auto& open = result[AgentKind::OpenCode];
        Skills(agy, profile / L".gemini/antigravity-cli/builtin/skills", L"内置");
        Skills(agy, profile / L".gemini/config/plugins", L"插件", 2);
        Skills(claude, profile / L".claude/plugins/cache", L"插件", 6);
        Skills(open, profile / L".config/opencode/skills", L"用户");
        Config(agy, profile / L".gemini/config/mcp_config.json", L"全局");
        Config(agy, profile / L".gemini/antigravity/mcp_config.json", L"全局");
        Config(claude, profile / L".claude.json", L"全局", project);
        Config(open, profile / L".config/opencode/opencode.json", L"全局");
        const auto sameRoot = !_wcsicmp(profile.lexically_normal().c_str(), project.lexically_normal().c_str());
        for (const auto local : { false, true })
        {
            if (local && (sameRoot || project.empty())) continue;
            const auto& root = local ? project : profile;
            const auto label = local ? L"项目" : L"用户";
            Skills(result[AgentKind::Codex], root / L".codex/skills", label);
            Skills(result[AgentKind::Dsh], root / L".dsh/skills", label);
            Skills(claude, root / L".claude/skills", label);
            Config(result[AgentKind::Codex], root / L".codex/config.toml", local ? L"项目" : L"全局");
            Config(result[AgentKind::Dsh], root / L".dsh/settings.yaml", local ? L"项目" : L"全局");
        }
        if (!project.empty())
        {
            if (!sameRoot)
            {
                Skills(agy, project / L".agents/skills", L"项目");
                Skills(result[AgentKind::Codex], project / L".agents/skills", L"项目");
            }
            Skills(open, project / L".opencode/skills", L"项目");
            Config(agy, project / L".agy/mcp.json", L"项目");
            Config(claude, project / L".mcp.json", L"项目");
            Config(open, project / L"opencode.json", L"项目");
        }
        return result;
    }
}

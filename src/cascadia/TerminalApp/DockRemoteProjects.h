#pragma once
#include <json/json.h>
#include <winrt/base.h>
#include <map>
#include <tuple>
#include <vector>
#include <sstream>

namespace agent_dock::remote_projects
{
    // 判断回复资格。Args: 依次为焦点、快照、在线状态与实例匹配。Returns: 是否允许发送。
    inline bool CanReply(bool focused, bool snapshot, bool active, bool sameRun) noexcept
    {
        return focused && snapshot && active && sameRun;
    }

    // 仅保留常用绘制指令，跨帧保存未完序列。Args: text 为解码文本。Returns: 供本地终端解析的安全输出。
    struct DisplayFilter
    {
        enum class State { Plain, Escape, Intermediate, Csi, SkipCsi, String, StringEscape };
        State state{};
        bool osc{};
        std::wstring pending;

        // 跨帧消费控制串直到终止符，避免将控制载荷显示为正文。
        std::wstring Feed(std::wstring_view text)
        {
            std::wstring result;
            for (const wchar_t ch : text)
            {
                if (ch == 24 || ch == 26 || ch == 156)
                    state = State::Plain;
                else if (state == State::String || state == State::StringEscape)
                {
                    if ((osc && ch == 7) || (state == State::StringEscape && ch == '\\')) state = State::Plain;
                    else state = ch == 27 ? State::StringEscape : State::String;
                }
                else if (ch == 27) state = State::Escape;
                else if (ch == 155 || (state == State::Escape && ch == '['))
                {
                    pending = L"\033[";
                    state = State::Csi;
                }
                else if (ch == 144 || ch == 152 || (ch >= 157 && ch <= 159) ||
                         (state == State::Escape && std::wstring_view{ L"]PX^_" }.find(ch) != std::wstring_view::npos))
                {
                    osc = ch == 157 || ch == ']';
                    state = State::String;
                }
                else if (state == State::Escape || state == State::Intermediate)
                    state = ch >= 32 && ch <= 47 ? State::Intermediate : State::Plain;
                else if (state == State::Csi || state == State::SkipCsi)
                {
                    if (ch >= 64 && ch <= 126)
                    {
                        if (state == State::Csi && std::wstring_view{ L"ABCDEFGHJKLMPSTXdfm" }.find(ch) != std::wstring_view::npos)
                            result += pending + ch;
                        state = State::Plain;
                    }
                    else if (pending.size() < 128 && ch >= '0' && ch <= ';') pending += ch;
                    else state = State::SkipCsi;
                }
                else if ((ch >= 32 && (ch < 127 || ch >= 160)) || ch == '\r' || ch == '\n' || ch == '\t' || ch == '\b')
                    result += ch;
            }
            return result;
        }
    };
    using ProjectKey = std::tuple<std::wstring, std::wstring, std::wstring>;
    struct RemoteRef
    {
        std::wstring deviceName, workspaceName;
        uint64_t order{}, machineOrder{};
        bool expanded{ true }, machineExpanded{ true };
        bool operator==(const RemoteRef&) const = default;
    };
    using References = std::map<ProjectKey, RemoteRef>;
    using Names = std::map<std::wstring, std::wstring>;
    struct Session
    {
        ProjectKey key;
        std::wstring id, runId, name, agent;
    };
    struct Catalog
    {
        Names devices;
        std::map<std::wstring, Names> projects;
        std::map<ProjectKey, std::vector<Session>> sessions;
    };

    // 读取字符串。Args: row 为目录对象，field 为字段名。Returns: 无效字段返回空串。
    inline std::wstring Field(const Json::Value& row, const char* field)
    {
        if (!row.isObject() || !row[field].isString()) return {};
        auto value = std::wstring{ winrt::to_hstring(row[field].asString()) };
        return value.find(L'\0') == value.npos ? value : std::wstring{};
    }

    // 从完整目录生成候选。Args: local 为本机标识。Returns: 排除本机和无运行实例的项目。
    inline Catalog Discover(const std::wstring& server, const std::wstring& local, const std::string& frame)
    {
        Catalog result;
        std::istringstream input{ frame };
        Json::Value root;
        if (server.empty() || frame.empty() || !Json::parseFromStream(Json::CharReaderBuilder{}, input, &root, nullptr) ||
            Field(root, "type") != L"desktop_catalog" || !root["devices"].isArray()) return result;
        for (const auto& device : root["devices"])
        {
            const auto id = Field(device, "deviceId");
            if (id.empty() || id == local || !device["sessions"].isArray()) continue;
            const auto name = Field(device, "deviceName");
            result.devices[id] = name.empty() ? id : name;
            for (const auto& item : device["sessions"])
            {
                const auto workspace = Field(item, "workspaceId");
                Session session{ { server, id, workspace }, Field(item, "sessionId"), Field(item, "runId"), Field(item, "name"), Field(item, "agentName") };
                if (session.agent.find_first_not_of(L" \t\r\n") == std::wstring::npos || session.agent == Field(item, "agentId"))
                    session.agent = L"Agent";
                if (workspace.empty() || session.id.empty() || session.runId.find_first_not_of(L" \r\n\t") == std::wstring::npos) continue;
                const auto label = Field(item, "workspaceName");
                result.projects[id][workspace] = label.empty() ? workspace : label;
                result.sessions[session.key].push_back(session);
            }
        }
        return result;
    }

    // 添加时复核项目身份。Returns: 目录失效返回 false，重复添加保持原顺序。
    inline bool Add(References& refs, const Catalog& catalog, const ProjectKey& key)
    {
        if (!catalog.sessions.contains(key)) return false;
        if (refs.contains(key)) return true;
        const auto& [server, device, workspace] = key;
        RemoteRef next{ catalog.devices.at(device), catalog.projects.at(device).at(workspace), 1 };
        for (auto& [other, ref] : refs)
        {
            next.order = (std::max)(next.order, ref.order + 1);
            if (std::get<0>(other) == server && std::get<1>(other) == device)
            {
                next.machineOrder = ref.machineOrder;
                ref.machineExpanded = true;
            }
        }
        if (!next.machineOrder) next.machineOrder = next.order;
        refs.emplace(key, next);
        return true;
    }

    // 同名时追加足够区分的标识后缀。Returns: 显示名。
    inline std::wstring Label(const Names& names, const std::wstring& id)
    {
        const auto& name = names.at(id);
        size_t length{};
        for (const auto& [other, text] : names)
        {
            if (other == id || name != text) continue;
            length = (std::max)(length, size_t{ 4 });
            while (length < id.size() && length <= other.size() &&
                   id.substr(id.size() - length) == other.substr(other.size() - length)) ++length;
        }
        return length ? name + L" · " + id.substr(id.size() - (std::min)(id.size(), length)) : name;
    }

    // 序列化本地引用。Returns: 不含会话内容的 JSON 数组。
    inline Json::Value Encode(const References& refs)
    {
        Json::Value rows{ Json::arrayValue };
        for (const auto& [key, ref] : refs)
        {
            Json::Value row;
            row["server"] = winrt::to_string(std::get<0>(key));
            row["deviceId"] = winrt::to_string(std::get<1>(key));
            row["workspaceId"] = winrt::to_string(std::get<2>(key));
            row["deviceName"] = winrt::to_string(ref.deviceName);
            row["workspaceName"] = winrt::to_string(ref.workspaceName);
            row["order"] = Json::UInt64(ref.order);
            row["machineOrder"] = Json::UInt64(ref.machineOrder);
            row["expanded"] = ref.expanded;
            row["machineExpanded"] = ref.machineExpanded;
            rows.append(row);
        }
        return rows;
    }

    // 从设置恢复引用。Returns: 仅保留字段完整的条目。
    inline References Decode(const Json::Value& rows)
    {
        References refs;
        if (!rows.isArray()) return refs;
        for (const auto& row : rows)
        {
            const auto server = Field(row, "server"), device = Field(row, "deviceId"), workspace = Field(row, "workspaceId");
            if (server.empty() || device.empty() || workspace.empty() || !row["order"].isUInt64() ||
                !row["machineOrder"].isUInt64() || !row["expanded"].isBool() || !row["machineExpanded"].isBool()) continue;
            refs.emplace(ProjectKey{ server, device, workspace }, RemoteRef{ Field(row, "deviceName"), Field(row, "workspaceName"),
                row["order"].asUInt64(), row["machineOrder"].asUInt64(), row["expanded"].asBool(), row["machineExpanded"].asBool() });
        }
        return refs;
    }
}

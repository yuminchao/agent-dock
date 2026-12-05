#pragma once
#include <json/json.h>
#include <winrt/base.h>
#include <sstream>
#include <stdexcept>
#include <map>
#include <memory>
#include <cstdint>
#include <mutex>
#include <optional>
#include "DockTypes.h"
#include "DockStore.h"
#include <filesystem>
#include <set>

namespace agent_dock
{
    class DockAgentLaunch;
    struct DockLayoutLaunch
    {
        std::shared_ptr<DockAgentLaunch> runtime;
        Workspace workspace;
        Client client;
        Session session, sourceSession;
        std::shared_ptr<void> reservation;
        std::wstring descriptor;
        uint64_t contentId{},generation{};
    };
    // 真实 ContentId 的进程内标记；移动窗口仍共享，退出内容退役独立于 wrapper。
    class DockManagedContents
    {
    public:
        struct Entry { std::wstring descriptor; bool retired{}; winrt::guid bufferSessionId{}; uint64_t generation{}; bool restarting{}; bool pending{}; std::wstring reservedSession; bool deferred{}; };
        inline static std::mutex gate;
        inline static std::map<uint64_t, Entry> entries;
        inline static uint64_t nextGeneration{};
        // 登记已验证宿主内容。Args: id: 真实内容；descriptor: 描述。Returns: 无。Raises: 分配错误。
        static void Set(uint64_t id, std::wstring descriptor, winrt::guid bufferSessionId = {}) { std::lock_guard lock{gate}; entries[id] = {std::move(descriptor),false,bufferSessionId,++nextGeneration,false}; }
        // 标记 Resume 旧输出，保留原缓冲但不再恢复旧源。Args: id: 已托管内容。Returns: 无。Raises: 无。
        static void Retire(uint64_t id) { std::lock_guard lock{gate}; if(auto it=entries.find(id);it!=entries.end())it->second.retired=true; }
        // 查询真实内容标记，不信任外部启动文本。Args: id: 真实内容。Returns: 标记。Raises: 分配错误。
        static std::optional<Entry> Get(uint64_t id) { std::lock_guard lock{gate}; const auto it=entries.find(id);return it==entries.end()?std::nullopt:std::optional<Entry>{it->second}; }
        // 保留失败占位符的原生缓冲身份，真实连接身份始终优先。
        // Args: id: 内容；actual: 当前连接 GUID。Returns: 应持久化的 GUID。Raises: 无。
        static winrt::guid BufferSessionId(uint64_t id,winrt::guid actual) { if(actual!=winrt::guid{})return actual;const auto entry=Get(id);return entry?entry->bufferSessionId:winrt::guid{}; }
        // 内容关闭后释放标记。Args: id: 真实内容。Returns: 无。Raises: 无。
        // 校验内容代次，关闭或替换使旧准备失效。
        // Args: id/generation: 真实内容及代次。Returns: 有效性。Raises: 无。
        static bool Current(uint64_t id,uint64_t generation) {const auto entry=Get(id);return entry&&!entry->retired&&entry->generation==generation;}
        // 仅宿主显式重启提升代次并标记待替换。Args: id/buffer: 本内容和缓冲。Returns: 无。Raises: 内容不存在。
        static void BeginRestart(uint64_t id,winrt::guid buffer) {std::lock_guard lock{gate};auto& entry=entries.at(id);entry.generation=++nextGeneration;entry.bufferSessionId=buffer;entry.restarting=true;entry.pending=true;entry.deferred=false;}
        // 校验精确代次的替换授权。Args: id/generation: 本内容和代次。Returns: 允许。Raises: 无。
        static bool MayReplace(uint64_t id,uint64_t generation) {const auto entry=Get(id);return entry&&!entry->retired&&entry->restarting&&entry->generation==generation;}
        // 状态回调把旧输出标为活动时，只豁免精确本内容，不豁免同会话别处。
        // Args: owner/closed: 真实owner状态；target/generation: 本次替换。Returns: 冲突。Raises: 无。
        static bool ActiveConflict(uint64_t owner,bool closed,uint64_t target,uint64_t generation) {return !closed&&!(owner==target&&MayReplace(target,generation));}
        // 登记尚未绑定runtime的真实layout内容。Args: id/descriptor/buffer: 内容绑定。Returns: 无。Raises: 分配错误。
        static void SetPending(uint64_t id,std::wstring descriptor,winrt::guid buffer) {std::lock_guard lock{gate};entries[id]={std::move(descriptor),false,buffer,++nextGeneration,false,true,{}};}
        // 持久布局仅恢复缓冲占位，显式激活前不启动 Agent。
        // Args: id/descriptor/buffer: 真实内容及持久身份。Returns: 无。Raises: 分配错误。
        static void SetDeferred(uint64_t id,std::wstring descriptor,winrt::guid buffer) {std::lock_guard lock{gate};entries[id]={std::move(descriptor),false,buffer,++nextGeneration,false,true,{},true};}
        // 仅pending内容在attach接续；已有runtime不得重绑。Args: id: 真实内容。Returns: 新代次。Raises: 分配错误。
        static std::optional<Entry> ContinueOnAttach(uint64_t id) {std::lock_guard lock{gate};auto found=entries.find(id);if(found==entries.end()||found->second.retired||!found->second.pending||found->second.deferred)return {};found->second.generation=++nextGeneration;return found->second;}
        // 源wrapper拆离时撤销旧准备，保留目标窗口接续所需的逻辑身份。
        // Args: id: 尚未拆离的真实内容。Returns: 无。Raises: 无。
        static void SuspendPendingOnDetach(uint64_t id)
        {
            std::lock_guard lock{gate};
            const auto found=entries.find(id);
            if(found!=entries.end()&&!found->second.retired&&found->second.pending)
                found->second.generation=++nextGeneration;
        }
        // pending迁移保留已分配的逻辑会话，只替换私有scope。Args: id/generation/proposed: 准备身份。Returns: 固定会话。Raises: 旧代次失效。
        static std::wstring ReserveSession(uint64_t id,uint64_t generation,const std::wstring& proposed) {std::lock_guard lock{gate};auto& entry=entries.at(id);if(entry.generation!=generation||entry.retired)throw std::runtime_error{"Superseded layout preparation"};if(entry.reservedSession.empty())entry.reservedSession=proposed;return entry.reservedSession;}
        // 内容真正关闭后释放标记。Args: id: 内容身份。Returns: 无。Raises: 锁获取错误。
        static void Erase(uint64_t id) { std::lock_guard lock{gate};entries.erase(id); }
    };

    // 仅保存托管语义身份，不包含临时脚本、端口、票、pipe 或缓冲 SessionId。
    struct DockLayoutRestore
    {
        std::wstring workspaceId, clientId, appSessionId, workspacePath;

        // 序列化宿主确认的托管内容绑定。
        // Args: 无。Returns: 可持久化 JSON。Raises: invalid_argument 字段无效。
        std::wstring Encode() const
        {
            Validate();
            Json::Value json{Json::objectValue};
            json["version"] = 1;
            json["workspaceId"] = winrt::to_string(workspaceId);
            json["clientId"] = winrt::to_string(clientId);
            json["appSessionId"] = winrt::to_string(appSessionId);
            json["workspacePath"] = winrt::to_string(workspacePath);
            Json::StreamWriterBuilder writer;
            writer["indentation"] = "";
            return std::wstring{winrt::to_hstring(Json::writeString(writer, json))};
        }

        // 严格解码恢复描述；无效数据不得回退到 profile 默认命令。
        // Args: value: 原生启动参数 JSON 字符串。Returns: 描述。Raises: invalid_argument 格式或版本无效。
        static DockLayoutRestore Decode(const std::wstring& value)
        {
            if (value.size() > 65536) throw std::invalid_argument{"Managed layout descriptor too large"};
            Json::CharReaderBuilder reader;
            reader["rejectDupKeys"] = true;
            reader["failIfExtra"] = true;
            std::istringstream stream{winrt::to_string(value)};
            Json::Value json;
            std::string errors;
            if (!Json::parseFromStream(reader, stream, &json, &errors) || !json.isObject() ||
                !json["version"].isInt() || json["version"].asInt() != 1)
                throw std::invalid_argument{"Invalid managed layout descriptor"};
            for (const auto* key : {"workspaceId", "clientId", "appSessionId", "workspacePath"})
                if (!json[key].isString()) throw std::invalid_argument{"Invalid managed layout binding"};
            DockLayoutRestore result{
                std::wstring{winrt::to_hstring(json["workspaceId"].asString())},
                std::wstring{winrt::to_hstring(json["clientId"].asString())},
                std::wstring{winrt::to_hstring(json["appSessionId"].asString())},
                std::wstring{winrt::to_hstring(json["workspacePath"].asString())}};
            result.Validate();
            return result;
        }
        // 对原生重放重新解析当前登记，失败时禁止运行错误项目或客户端。
        // Args: store: 当前快照；active: 活动应用会话。Returns: 稳定绑定。Raises: invalid_argument 登记不符。
        DockLayoutLaunch Resolve(const DockStore& store, const std::set<std::wstring>& active) const
        {
            Validate();DockLayoutLaunch result;
            bool workspaceFound{},clientFound{},sessionFound{};
            for(const auto& row:store.Workspaces())if(row.id==workspaceId&&std::filesystem::equivalent(row.path,workspacePath)){result.workspace=row;workspaceFound=true;}
            if(!workspaceFound)throw std::invalid_argument{"Agent layout workspace missing or changed"};
            for(const auto& row:store.Clients(workspaceId))if(row.id==clientId){result.client=row;clientFound=true;}
            for(const auto& row:store.Sessions(workspaceId))if(row.id==appSessionId&&row.clientId==clientId&&!row.archived){result.session=row;sessionFound=true;}
            if(!clientFound||!sessionFound)throw std::invalid_argument{"Agent layout client or session missing"};
            if(active.contains(appSessionId))throw std::invalid_argument{"Agent layout session already active"};
            if(!std::filesystem::is_directory(result.workspace.path)||!std::filesystem::is_regular_file(result.client.executable))throw std::invalid_argument{"Agent layout directory or CLI missing"};
            result.sourceSession=result.session;
            return result;
        }
    private:
        // 校验稳定字段，避免空绑定和被截断的路径。
        // Args: 无。Returns: 无。Raises: invalid_argument 字段为空、超限或含 NUL。
        void Validate() const
        {
            for (const auto* value : {&workspaceId, &clientId, &appSessionId, &workspacePath})
                if (value->empty() || value->size() > 32768 || value->find(L'\0') != std::wstring::npos)
                    throw std::invalid_argument{"Invalid managed layout binding"};
        }
    };
}

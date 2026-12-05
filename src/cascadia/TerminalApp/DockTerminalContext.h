#pragma once
#include "DockAgentLaunch.h"
#include <map>

namespace agent_dock
{
    struct TerminalPreparation
    {
        InstanceKey instance;
        CliHostIntegration hostIntegration;
        std::wstring resourceDirectory;
    };
    struct TerminalCaptureCallbacks
    {
        std::function<void(const CapturedEvent&)> memory;
        std::function<void(const std::string&)> nativeBound, status;
        std::function<HistoryHostResult(const std::string&, Json::Value)> history;
        std::function<void(const DockSourceMetadata&)> metadata;
    };
    // 固定来源快照；仅宿主适配器持有，不包含页面或 XAML 引用。
    struct TerminalContext
    {
        const Client client;
        const Workspace workspace;
        const OperationContext operation;
        const InstanceKey instance;
        const std::shared_ptr<DockAgentLaunch> launch;
        const TerminalCaptureCallbacks callbacks;
    };
    class DockTerminalContextRegistry
    {
        struct Entry { std::shared_ptr<const TerminalContext> context; uint64_t owner; std::filesystem::path directory, checkpoint; };
        std::mutex _gate;
        std::map<std::pair<std::wstring, uint64_t>, Entry> _entries;
    public:
        // 在准备前捕获来源并分配端点。Args: 来源、实例、私有目录、检查点及回调。Returns: 准备 DTO。Raises: 身份、重复实例或资源分配错误。
        TerminalPreparation Allocate(Client client, Workspace workspace, OperationContext operation, InstanceKey instance,
            const std::filesystem::path& directory, const std::filesystem::path& checkpoint, TerminalCaptureCallbacks callbacks = {})
        {
            if (!operation.originWindowId || client.id != operation.target.agentId || workspace.id != operation.target.workspaceId ||
                client.workspaceId != workspace.id || workspace.path.empty()) throw std::invalid_argument{"Context source mismatch"};
            std::lock_guard lock{_gate};
            const auto key = std::make_pair(instance.id, instance.generation);
            if (const auto found = _entries.find(key); found != _entries.end())
            {
                const auto& saved = *found->second.context;
                if (saved.client.id != client.id || saved.client.workspaceId != client.workspaceId || saved.client.executable != client.executable ||
                    saved.client.distribution != client.distribution || saved.client.kind != client.kind || saved.workspace.id != workspace.id ||
                    saved.workspace.path != workspace.path || saved.workspace.name != workspace.name || saved.operation.operationId != operation.operationId ||
                    saved.operation.originWindowId != operation.originWindowId || saved.operation.target.appSessionId != operation.target.appSessionId ||
                    found->second.directory != directory.lexically_normal() || found->second.checkpoint != checkpoint.lexically_normal())
                    throw std::invalid_argument{"Terminal context source changed"};
                return {instance, saved.launch->ScriptHostIntegration(), saved.launch->PrivateResourceDirectory()};
            }
            auto launch = DockAgentLaunch::AllocateForScript(directory, checkpoint, operation, instance);
            auto context = std::make_shared<const TerminalContext>(TerminalContext{std::move(client), std::move(workspace),
                std::move(operation), instance, launch, std::move(callbacks)});
            _entries.emplace(key, Entry{context, context->operation.originWindowId, directory.lexically_normal(), checkpoint.lexically_normal()});
            return {instance, launch->ScriptHostIntegration(), launch->PrivateResourceDirectory()};
        }
        // 查找精确代次。Args: instance 为实例。Returns: 来源快照或空。Raises: 无。
        std::shared_ptr<const TerminalContext> Find(const InstanceKey& instance)
        {
            std::lock_guard lock{_gate};
            const auto it = _entries.find({instance.id, instance.generation});
            return it == _entries.end() ? nullptr : it->second.context;
        }
        // 在登记锁内核验并应用计划，避免退休后接受迟到计划。Args: plan 为可信消费结果。Returns: 固定上下文。Raises: 未登记或计划不匹配。
        std::shared_ptr<const TerminalContext> Apply(const ConsumedPlan& plan)
        {
            std::lock_guard lock{_gate};
            const auto it = _entries.find({plan.instance.id, plan.instance.generation});
            if (it == _entries.end()) throw std::invalid_argument{"Retired terminal context"};
            it->second.context->launch->ApplyScriptPlan(plan);
            return it->second.context;
        }
        // 接收窗口完成挂接后交换 owner，来源窗口保持不变。Args: instance/current/next 为代次与拥有窗口。Returns: 是否成功。Raises: 无。
        bool TransferOwner(const InstanceKey& instance, uint64_t current, uint64_t next)
        {
            std::lock_guard lock{_gate};
            const auto it = _entries.find({instance.id, instance.generation});
            if (!next || it == _entries.end() || it->second.owner != current) return false;
            it->second.owner = next; return true;
        }
        // 查询实际 owner。Args: instance 为代次。Returns: 拥有窗口，退休返回空。Raises: 无。
        std::optional<uint64_t> Owner(const InstanceKey& instance)
        {
            std::lock_guard lock{_gate};
            const auto it = _entries.find({instance.id, instance.generation});
            return it == _entries.end() ? std::nullopt : std::optional<uint64_t>{it->second.owner};
        }
        // 撤销登记并停止端点；脚本文件由计划清理负责。Args: instance 为精确代次。Returns: 是否退休。Raises: 无。
        bool Retire(const InstanceKey& instance)
        {
            std::shared_ptr<const TerminalContext> context;
            { std::lock_guard lock{_gate}; const auto it = _entries.find({instance.id, instance.generation});
              if (it == _entries.end()) return false; context = it->second.context; _entries.erase(it); }
            context->launch->Stop(); return true;
        }
    };
}

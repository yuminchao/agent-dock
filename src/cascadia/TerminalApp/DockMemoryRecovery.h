#pragma once
#include "DockHistoryHost.h"
#include <string>
namespace agent_dock::memory_ui
{
    class MutationRecovery
    {
    public:
        // 识别会变更磁盘或开关的操作。 Args: method: RPC。 Returns: 是否变更。 Raises: 无。
        static bool Mutation(const std::string& method) { return method == "memory.write" || method == "memory.delete" || method == "memory.restore" || method == "memory.create_adr" || method == "memory.set_enabled"; }
        // 判断已派发变更的传输失败是否必须人工核对。 Args: method/attempted/error/serverTimeout: 调用结果。 Returns: 结果未知。 Raises: 无。
        static bool Unknown(const std::string& method, bool attempted, HistoryHostError error, bool serverTimeout)
        {
            return Mutation(method) && attempted && (serverTimeout || error == HistoryHostError::Timeout || error == HistoryHostError::Unavailable || error == HistoryHostError::InvalidFrame);
        }
        // 固定原请求目标。 Args: method/scope/name: 可信快照。 Returns: 无。 Raises: 内存分配失败。
        void Mark(std::string method, std::string scope, std::string name) { _method=std::move(method); _scope=std::move(scope); _name=std::move(name); _inventoryEpoch=0; }
        // 仅重读原文件解除已知文件变更的未知状态。 Args: scope/name: 目标。 Returns: 无。 Raises: 无。
        void Read(const std::string& scope, const std::string& name) { if (_method != "memory.create_adr" && _method != "memory.set_enabled" && scope==_scope && name==_name) _method.clear(); }
        // 记录原范围成功清单及服务代数。 Args: scope/epoch: 清单来源。 Returns: 无。 Raises: 无。
        void Inventory(const std::string& scope, uint64_t epoch) { if (scope==_scope && Pending()) _inventoryEpoch=epoch; }
        // ADR创建与开关确认绑定当前范围和服务代数；文件变更必须重读原文件。 Args: scope/epoch: 当前来源。 Returns: 可确认。 Raises: 无。
        bool CanAcknowledge(const std::string& scope, uint64_t epoch) const { return (_method == "memory.create_adr" || _method == "memory.set_enabled") && scope==_scope && epoch!=0 && epoch==_inventoryEpoch; }
        // 用户明确核对后允许新操作。 Args: scope/epoch: 当前来源。 Returns: 是否解除。 Raises: 无。
        bool Acknowledge(const std::string& scope, uint64_t epoch) { if (!CanAcknowledge(scope,epoch)) return false; _method.clear(); return true; }
        // 检查是否仍有未知变更。 Args: 无。 Returns: 是否阻断。 Raises: 无。
        bool Pending() const noexcept { return !_method.empty(); }
    private:
        std::string _method, _scope, _name;
        uint64_t _inventoryEpoch{};
    };
}

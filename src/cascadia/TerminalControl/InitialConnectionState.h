#pragma once
#include <cstdint>

namespace Microsoft::Terminal::Control
{
    // 调用方持有内容阶段锁；状态跟随真实core，不随wrapper重置。
    class InitialConnectionState
    {
        bool _ready{}, _closed{}, _loaded{}, _claimed{}, _attached{};
        uint64_t _attachment{};
    public:
        // 返回原恢复及初始启动阶段是否已经完成。Args: 无。Returns: 状态。Raises: 无。
        bool Ready() const noexcept { return _ready; }
        // 完成阶段并仅通知一次；关闭后不得发布。Args: 无。Returns: 应通知。Raises: 无。
        bool Complete() noexcept { if(_closed||_ready)return false;_ready=true;return true; }
        // 关闭撤销未来完成通知。Args: 无。Returns: 无。Raises: 无。
        void Close() noexcept { _closed=true; }
        // 新wrapper继承同一阶段，仅推进通知目标代次。Args: 无。Returns: 代次。Raises: 无。
        uint64_t Attach() noexcept { _attached=true;return ++_attachment; }
        // 当前附着代次用于排队时冻结目标。Args: 无。Returns: 代次。Raises: 无。
        uint64_t Attachment() const noexcept {return _attachment;}
        // 撤旧调度目标但保留加载结果。Args: 无。Returns: 无。Raises: 无。
        void Detach() noexcept { _attached=false;++_attachment; }
        // 文件已完成加载，不表示已经启动。Args: 无。Returns: 无。Raises: 无。
        void Loaded() noexcept { _loaded=true; }
        // 仅当前附着目标可启动一次。Args: epoch: 排队时目标代次。Returns: 可认领。Raises: 无。
        bool Claim(uint64_t epoch) noexcept {if(_closed||_ready||!_attached||!_loaded||_claimed||epoch!=_attachment)return false;_claimed=true;return true;}
    };
}

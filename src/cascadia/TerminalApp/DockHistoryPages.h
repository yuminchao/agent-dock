#pragma once
#include <json/json.h>
#include <optional>
namespace agent_dock::history_ui
{
    // 持有当前搜索意图的真实请求快照；只允许成功页继续翻页。
    class SearchPages
    {
    public:
        // 清除旧项目或旧过滤的请求。Args: 无。 Returns: 无。 Raises: 无。
        void Invalidate() { _params = Json::Value{}; _ready = false; _count = 0; }
        // 开始一个新意图。Args: params: 完整授权过滤。 Returns: 首页请求。 Raises: 分配失败。
        Json::Value Begin(Json::Value params) { Invalidate(); params["offset"] = 0; _params = std::move(params); return _params; }
        // 接受当前请求的真实结果。Args: count: 实际页长。 Returns: 无。 Raises: 无。
        void Complete(unsigned count) { if (!_params.isNull()) { _count = count; _ready = true; } }
        // 判断当前成功快照是否可移动。Args: forward: 是否下一页。 Returns: 是否可翻页。 Raises: 无。
        bool CanMove(bool forward) const { return _ready && !_params.isNull() && (forward ? _count == 20 : Offset() >= 20); }
        // 生成同一意图的分页请求，失效后绝不复用旧项目授权。
        // Args: forward: 是否下一页。 Returns: 请求或空。 Raises: 分配失败。
        std::optional<Json::Value> Move(bool forward)
        {
            if (!CanMove(forward)) return std::nullopt;
            _params["offset"] = forward ? Offset() + 20 : Offset() - 20;
            _ready = false;
            return _params;
        }
        // 读取当前快照页码。Args: 无。 Returns: 偏移，失效为零。 Raises: 无。
        unsigned Offset() const { return _params.isNull() ? 0 : _params["offset"].asUInt(); }
    private:
        Json::Value _params;
        bool _ready{};
        unsigned _count{};
    };
}

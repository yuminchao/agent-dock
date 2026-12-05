#pragma once
#include "DockCliRuntime.h"
#include <map>
#include <set>
namespace agent_dock
{
    // 仅持有正在扫描的元数据；业务会话身份始终属于 Store。
    class DockSessionCatalogCache
    {
    public:
        struct Ticket { uint64_t generation{}, page{}; CatalogRequest request; };
        struct Result
        {
            bool accepted{}, finished{}, complete{};
            std::vector<CatalogEntry> entries;
            std::optional<Ticket> next;
            std::wstring error;
        };
        // 开始固定来源扫描并取代同来源旧扫描。Args: request 来源。Returns: 首页面票据。Raises: length_error 超过256个在途来源。
        Ticket Begin(CatalogRequest request);
        // 接收精确页面，返回下一页或整轮变更。Args: ticket 请求，page 元数据。Returns: 有界扫描结果。
        Result Accept(const Ticket& ticket, CatalogPage page);
        // 放弃当前代次，不触碰业务历史。Args: ticket 代次。Returns: 无。
        void Cancel(const Ticket& ticket);
    private:
        struct Scan
        {
            Ticket ticket;
            std::map<std::wstring, CatalogEntry> entries;
            std::set<std::wstring> cursors;
            std::wstring revision;
            size_t restarts{}, pages{};
            bool errors{};
        };
        uint64_t _generation{};
        std::map<std::pair<std::wstring,std::wstring>, Scan> _scans;
    };
}

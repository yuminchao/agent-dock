#include "pch.h"
#include "DockSessionCatalogCache.h"
using namespace agent_dock;
DockSessionCatalogCache::Ticket DockSessionCatalogCache::Begin(CatalogRequest request)
{
    if(_scans.size()>=256 && !_scans.contains({request.workspaceId,request.agentId}))
        throw std::length_error("catalog_scope_limit");
    request.cursor.reset(); request.sourceRevision.reset();
    Ticket ticket{++_generation,0,std::move(request)};
    Scan scan; scan.ticket=ticket;
    _scans[{ticket.request.workspaceId,ticket.request.agentId}]=std::move(scan);
    return ticket;
}
DockSessionCatalogCache::Result DockSessionCatalogCache::Accept(const Ticket& ticket, CatalogPage page)
{
    const auto key=std::make_pair(ticket.request.workspaceId,ticket.request.agentId);
    auto it=_scans.find(key);
    if(it==_scans.end() || it->second.ticket.generation!=ticket.generation || it->second.ticket.page!=ticket.page) return {};
    auto& scan=it->second;
    Result result; result.accepted=true;
    // 完成前仅发布元数据集合，调用者决定是否可以删除历史投影。
    const auto finish=[&](bool complete, std::wstring error) {
        result.finished=true;result.complete=complete;result.error=std::move(error);
        for(auto& [id,entry]:scan.entries) result.entries.push_back(std::move(entry));
        _scans.erase(it);return result;
    };
    if(page.workspaceId!=ticket.request.workspaceId || page.agentId!=ticket.request.agentId)
        return finish(false,L"catalog_source_mismatch");
    if(++scan.pages>512) return finish(false,L"catalog_page_limit");
    if(!scan.revision.empty() && scan.revision!=page.sourceRevision)
    {
        scan.entries.clear();scan.cursors.clear();scan.revision.clear();scan.errors=false;
        if(++scan.restarts>2) return finish(false,L"catalog_revision_unstable");
        ++scan.ticket.page;scan.ticket.request.cursor.reset();scan.ticket.request.sourceRevision.reset();
        result.next=scan.ticket;return result;
    }
    scan.revision=page.sourceRevision;
    scan.errors=scan.errors || !page.ok || !page.errors.empty() || page.sourceRevision.empty();
    for(auto& entry:page.entries)
    {
        if(entry.isSubagent) continue;
        if(entry.nativeId.empty() || CompareStringOrdinal(entry.projectPath.c_str(),-1,ticket.request.projectPath.c_str(),-1,TRUE)!=CSTR_EQUAL)
        { scan.errors=true;continue; }
        if(scan.entries.size()>=100000 && !scan.entries.contains(entry.nativeId)) return finish(false,L"catalog_entry_limit");
        auto existing=scan.entries.find(entry.nativeId);
        if(existing!=scan.entries.end() && (entry.title.empty() || entry.title==entry.nativeId)) continue;
        scan.entries[entry.nativeId]=std::move(entry);
    }
    if(page.sourceRevision.empty()) return finish(false,L"catalog_revision_missing");
    if(page.nextCursor)
    {
        if(page.complete || page.nextCursor->empty() || !scan.cursors.insert(*page.nextCursor).second)
            return finish(false,L"catalog_cursor_loop");
        ++scan.ticket.page;scan.ticket.request.cursor=page.nextCursor;scan.ticket.request.sourceRevision=scan.revision;
        result.next=scan.ticket;return result;
    }
    const auto complete=page.complete && !scan.errors;
    return finish(complete,complete?L"":L"catalog_partial");
}
void DockSessionCatalogCache::Cancel(const Ticket& ticket)
{
    const auto it=_scans.find({ticket.request.workspaceId,ticket.request.agentId});
    if(it!=_scans.end() && it->second.ticket.generation==ticket.generation) _scans.erase(it);
}

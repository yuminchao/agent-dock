#include "precomp.h"
#include "../TerminalApp/DockSessionCatalogCache.h"
using namespace agent_dock;
class DockSessionCatalogCacheTests
{
    TEST_CLASS(DockSessionCatalogCacheTests);
    TEST_METHOD(ConcurrentScopesAreBoundedAndCompletionReleasesCapacity)
    {
        DockSessionCatalogCache c;auto first=c.Begin(Source());
        for(int n=1;n<256;++n) c.Begin(Source(std::to_wstring(n)));
        VERIFY_THROWS(c.Begin(Source(L"overflow")),std::length_error);
        c.Cancel(first);auto t=c.Begin(Source(L"replacement"));VERIFY_IS_TRUE(c.Accept(t,Page(t)).complete);
    }
    TEST_METHOD(MissingRevisionCannotContinueAndUniqueCursorsAreBounded)
    {
        DockSessionCatalogCache c;auto t=c.Begin(Source());auto p=Page(t,false);p.sourceRevision.clear();p.nextCursor=L"next";
        auto r=c.Accept(t,p);VERIFY_IS_TRUE(r.finished);VERIFY_IS_FALSE(r.complete);VERIFY_IS_FALSE(r.next.has_value());
        t=c.Begin(Source());p=Page(t,false);p.nextCursor=L"0";r=c.Accept(t,p);
        for(int n=1;n<600 && r.next;++n){p=Page(*r.next,false);p.nextCursor=std::to_wstring(n);r=c.Accept(*r.next,p);}
        VERIFY_IS_TRUE(r.finished);VERIFY_IS_FALSE(r.complete);VERIFY_IS_TRUE(r.error==L"catalog_page_limit");
    }
    TEST_METHOD(ErrorOnEarlierPagePreventsCompleteDeletion)
    {
        DockSessionCatalogCache c;auto t=c.Begin(Source());auto p=Page(t,false);p.nextCursor=L"next";
        p.errors.push_back({L"io",L"catalog",L"io",true});auto r=c.Accept(t,p);VERIFY_IS_TRUE(r.next.has_value());
        p=Page(*r.next);p.entries[0].nativeId=L"last";r=c.Accept(*r.next,p);
        VERIFY_IS_TRUE(r.finished);VERIFY_IS_FALSE(r.complete);VERIFY_ARE_EQUAL(size_t{2},r.entries.size());
    }
    static CatalogRequest Source(std::wstring workspace=L"w") { return {{AgentKind::Codex,L"cli"},workspace,L"a",L"E:\\project",{},{}}; }
    static CatalogPage Page(const DockSessionCatalogCache::Ticket& t, bool complete=true)
    { return {true,t.request.workspaceId,t.request.agentId,{{L"native",L"title",t.request.projectPath,false}},{},complete,L"r1",{}}; }
    TEST_METHOD(PaginationKeeps201EntriesUntilComplete)
    {
        DockSessionCatalogCache c; auto t=c.Begin(Source()); auto p=Page(t,false); p.entries.clear();
        for(int n=0;n<200;++n) p.entries.push_back({std::to_wstring(n),L"title",t.request.projectPath,false});
        p.nextCursor=L"200"; auto first=c.Accept(t,p);
        VERIFY_IS_TRUE(first.accepted); VERIFY_IS_FALSE(first.finished); VERIFY_IS_TRUE(first.entries.empty());
        VERIFY_IS_TRUE(first.next.has_value()); auto last=c.Accept(*first.next,Page(*first.next));
        VERIFY_IS_TRUE(last.complete); VERIFY_ARE_EQUAL(size_t{201},last.entries.size());
    }
    TEST_METHOD(SupersedeCancelAndWorkspaceIsolation)
    {
        DockSessionCatalogCache c; auto old=c.Begin(Source()); auto other=c.Begin(Source(L"other")); auto fresh=c.Begin(Source());
        VERIFY_IS_FALSE(c.Accept(old,Page(old)).accepted);
        VERIFY_ARE_EQUAL(size_t{1},c.Accept(other,Page(other)).entries.size());
        c.Cancel(fresh); VERIFY_IS_FALSE(c.Accept(fresh,Page(fresh)).accepted);
        fresh=c.Begin(Source()); VERIFY_ARE_EQUAL(size_t{1},c.Accept(fresh,Page(fresh)).entries.size());
    }
    TEST_METHOD(PartialErrorsRetainValidEntriesAndRejectForeignRows)
    {
        DockSessionCatalogCache c; auto t=c.Begin(Source()); auto p=Page(t,false);
        p.errors.push_back({L"io",L"catalog",L"io",true});
        p.entries.push_back({L"foreign",L"title",L"elsewhere",false});
        p.entries.push_back({L"child",L"title",t.request.projectPath,true});
        auto r=c.Accept(t,p); VERIFY_IS_TRUE(r.finished); VERIFY_IS_FALSE(r.complete); VERIFY_ARE_EQUAL(size_t{1},r.entries.size());
    }
    TEST_METHOD(RevisionChangeRestartsWithoutMixingAndIsBounded)
    {
        DockSessionCatalogCache c; auto t=c.Begin(Source()); auto p=Page(t,false); p.nextCursor=L"next";
        auto r=c.Accept(t,p); VERIFY_IS_TRUE(r.next.has_value());
        p=Page(*r.next); p.sourceRevision=L"r2"; p.entries[0].nativeId=L"new";
        r=c.Accept(*r.next,p); VERIFY_IS_TRUE(r.next.has_value()); VERIFY_IS_FALSE(r.next->request.cursor.has_value());
        p=Page(*r.next); p.sourceRevision=L"r2"; p.entries[0].nativeId=L"new";
        r=c.Accept(*r.next,p); VERIFY_IS_TRUE(r.complete); VERIFY_ARE_EQUAL(size_t{1},r.entries.size()); VERIFY_IS_TRUE(r.entries[0].nativeId==L"new");
        t=c.Begin(Source()); p=Page(t,false); p.nextCursor=L"x"; r=c.Accept(t,p);
        for(int n=0;n<8 && r.next;++n) { p=Page(*r.next,false); p.sourceRevision=std::to_wstring(n);p.nextCursor=L"x";r=c.Accept(*r.next,p); }
        VERIFY_IS_TRUE(r.finished); VERIFY_IS_FALSE(r.complete); VERIFY_IS_FALSE(r.error.empty());
    }
    TEST_METHOD(RepeatedCursorStopsAndDuplicateCallbackIsRejected)
    {
        DockSessionCatalogCache c; auto t=c.Begin(Source()); auto p=Page(t,false);p.nextCursor=L"x";
        auto r=c.Accept(t,p); VERIFY_IS_TRUE(r.next.has_value()); VERIFY_IS_FALSE(c.Accept(t,p).accepted);
        r=c.Accept(*r.next,p); VERIFY_IS_TRUE(r.finished); VERIFY_IS_FALSE(r.complete); VERIFY_IS_FALSE(r.error.empty());
    }
};

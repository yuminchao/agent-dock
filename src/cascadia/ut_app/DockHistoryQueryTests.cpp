#include "precomp.h"
#include "../TerminalApp/DockHistoryQuery.h"
#include "../TerminalApp/DockHistoryFilters.h"
#include "../TerminalApp/DockHistoryPages.h"
using namespace WEX::TestExecution;
class DockHistoryQueryTests
{
    TEST_CLASS(DockHistoryQueryTests);
    TEST_METHOD(InvalidatingGlobalPagePreventsCrossProjectPaging)
    {
        agent_dock::history_ui::SearchPages pages;
        pages.Begin(agent_dock::history_ui::Search("中文", "", true, "", 0));
        pages.Complete(20);
        const auto second = pages.Move(true);
        VERIFY_IS_TRUE(second.has_value());
        VERIFY_ARE_EQUAL(20u, (*second)["offset"].asUInt());
        pages.Complete(20);
        pages.Invalidate();
        VERIFY_ARE_EQUAL(0u, pages.Offset());
        VERIFY_IS_FALSE(pages.Move(false).has_value());
        VERIFY_IS_FALSE(pages.Move(true).has_value());
        const auto current = pages.Begin(agent_dock::history_ui::Search("新查询", "project-b", false, "client-b", 0));
        VERIFY_ARE_EQUAL(std::string("project-b"), current["workspace_id"].asString());
        VERIFY_IS_FALSE(pages.Move(true).has_value());
        pages.Complete(20);
        const auto next = pages.Move(true);
        VERIFY_ARE_EQUAL(std::string("project-b"), (*next)["workspace_id"].asString());
        VERIFY_ARE_EQUAL(std::string("新查询"), (*next)["query"].asString());
    }
    TEST_METHOD(LocalTimeAndRoleFiltersValidateRange)
    {
        auto params = agent_dock::history_ui::Search("中文", "project-a", false, "client-a", 20);
        agent_dock::history_ui::Filters(params, "assistant", "2026-11-09 10:00", "2026-11-09 11:00");
        VERIFY_ARE_EQUAL(std::string("assistant"), params["role"].asString());
        VERIFY_ARE_EQUAL(3600000LL, params["to_ms"].asInt64() - params["from_ms"].asInt64());
        VERIFY_ARE_EQUAL(20u, params["offset"].asUInt());
        VERIFY_THROWS(agent_dock::history_ui::Filters(params, "", "2026-11-09 12:00", "2026-11-09 11:00"), std::invalid_argument);
        VERIFY_THROWS(agent_dock::history_ui::LocalTime("2026-02-30 10:00"), std::invalid_argument);
        VERIFY_THROWS(agent_dock::history_ui::LocalTime("1762730000"), std::invalid_argument);
    }
    TEST_METHOD(ScopeAndPagingRemainExplicit)
    {
        const auto page = agent_dock::history_ui::Search("中文%_", "project-a", false, "client-a", 20);
        VERIFY_ARE_EQUAL(std::string("project-a"), page["workspace_id"].asString());
        VERIFY_ARE_EQUAL(20u, page["offset"].asUInt());
        VERIFY_ARE_EQUAL(std::string("中文%_"), page["query"].asString());
        VERIFY_IS_FALSE(agent_dock::history_ui::Search("", "project-a", true, "", 0).isMember("workspace_id"));
        VERIFY_THROWS(agent_dock::history_ui::Search("", "", false, "", 0), std::invalid_argument);
    }
    TEST_METHOD(RowIdentityPreservesLargeIntegersAndRejectsMalformedHit)
    {
        Json::Value hit;
        for (auto key : { "workspace_id", "workspace_name", "client_id", "agent_kind", "session_id", "session_name", "snippet" }) hit[key] = "text";
        hit["occurred_at_ms"] = Json::Int64{ 1 };
        hit["message_row_id"] = Json::Int64{ 9007199254740993LL };
        VERIFY_ARE_EQUAL(Json::Int64{ 9007199254740993LL }, agent_dock::history_ui::RowId(hit));
        hit["message_row_id"] = "9007199254740993";
        VERIFY_THROWS(agent_dock::history_ui::RowId(hit), std::invalid_argument);
        hit["message_row_id"] = 12.0;
        VERIFY_THROWS(agent_dock::history_ui::RowId(hit), std::invalid_argument);
    }
};

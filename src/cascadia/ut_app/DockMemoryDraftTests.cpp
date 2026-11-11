#include "precomp.h"
#include "../TerminalApp/DockMemoryDrafts.h"
#include "../TerminalApp/DockMemoryRecovery.h"
using namespace WEX::TestExecution;
class DockMemoryDraftTests
{
    TEST_CLASS(DockMemoryDraftTests);
    TEST_METHOD(RepeatedReadAndStashCannotUpgradeOldDraftCas)
    {
        agent_dock::memory_ui::DraftStore drafts;
        drafts.Stash("project","topic.md","old user draft","disk v1",1);
        drafts.Stash("project","topic.md","continued old draft","external disk v2",2);
        drafts.Stash("project","topic.md","continued old draft","external disk v2",2);
        const auto draft = drafts.Find("project","topic.md");
        VERIFY_IS_NOT_NULL(draft);
        VERIFY_ARE_EQUAL(uint64_t{1},draft->version);
        VERIFY_ARE_EQUAL(std::string("disk v1"),draft->baseline);
        VERIFY_ARE_EQUAL(std::string("continued old draft"),draft->content);
        VERIFY_IS_TRUE(draft->version != uint64_t{2});
    }
    TEST_METHOD(ExplicitDiscardAllowsNewBaseAndScopeRemainsIndependent)
    {
        agent_dock::memory_ui::DraftStore drafts;
        drafts.Stash("personal","topic.md","personal draft","personal disk",7);
        drafts.Stash("project","topic.md","old draft","disk v1",1);
        drafts.Forget("project","topic.md");
        drafts.Stash("project","topic.md","fresh edit of v2","disk v2",2);
        VERIFY_ARE_EQUAL(uint64_t{2},drafts.Find("project","topic.md")->version);
        VERIFY_ARE_EQUAL(uint64_t{7},drafts.Find("personal","topic.md")->version);
        VERIFY_IS_FALSE(drafts.Empty());
        drafts.Forget("project","topic.md");
        VERIFY_IS_FALSE(drafts.Empty());
        drafts.Forget("personal","topic.md");
        VERIFY_IS_TRUE(drafts.Empty());
    }

    TEST_METHOD(OnlyAttemptedMutationsWithUnknownTransportResultBlockReplay)
    {
        using agent_dock::memory_ui::MutationRecovery;
        using agent_dock::HistoryHostError;
        for (const auto error : {HistoryHostError::Timeout,HistoryHostError::Unavailable,HistoryHostError::InvalidFrame})
        {
            VERIFY_IS_TRUE(MutationRecovery::Unknown("memory.create_adr",true,error,false));
            VERIFY_IS_FALSE(MutationRecovery::Unknown("memory.create_adr",false,error,false));
            VERIFY_IS_FALSE(MutationRecovery::Unknown("memory.read",true,error,false));
        }
        VERIFY_IS_FALSE(MutationRecovery::Unknown("memory.write",true,HistoryHostError::None,false));
        VERIFY_IS_FALSE(MutationRecovery::Unknown("memory.write",true,HistoryHostError::Busy,false));
        VERIFY_IS_FALSE(MutationRecovery::Unknown("memory.write",true,HistoryHostError::Unauthorized,false));
    }
    TEST_METHOD(UnknownAdrRequiresSameScopeInventoryCurrentEpochAndExplicitAcknowledgement)
    {
        agent_dock::memory_ui::MutationRecovery recovery;
        recovery.Mark("memory.create_adr","project","");
        recovery.Read("project","other.md");
        VERIFY_IS_TRUE(recovery.Pending());
        recovery.Inventory("personal",3);
        VERIFY_IS_FALSE(recovery.Acknowledge("project",3));
        recovery.Inventory("project",3);
        VERIFY_IS_TRUE(recovery.Pending());
        VERIFY_IS_FALSE(recovery.Acknowledge("personal",3));
        VERIFY_IS_FALSE(recovery.Acknowledge("project",4));
        VERIFY_IS_TRUE(recovery.Acknowledge("project",3));
        VERIFY_IS_FALSE(recovery.Pending());
        recovery.Mark("memory.write","project","topic.md");
        recovery.Read("project","other.md");
        VERIFY_IS_TRUE(recovery.Pending());
        recovery.Read("project","topic.md");
        VERIFY_IS_FALSE(recovery.Pending());
    }

    TEST_METHOD(UnknownFileMutationCannotUseInventoryAcknowledgement)
    {
        agent_dock::memory_ui::MutationRecovery recovery;
        for (const auto method : {"memory.write","memory.delete","memory.restore"})
        {
            recovery.Mark(method,"project","topic.md");
            recovery.Inventory("project",3);
            VERIFY_IS_FALSE(recovery.CanAcknowledge("project",3));
            VERIFY_IS_FALSE(recovery.Acknowledge("project",3));
            VERIFY_IS_TRUE(recovery.Pending());
            recovery.Read("personal","topic.md");
            recovery.Read("project","other.md");
            VERIFY_IS_TRUE(recovery.Pending());
            recovery.Read("project","topic.md");
            VERIFY_IS_FALSE(recovery.Pending());
        }
    }
};

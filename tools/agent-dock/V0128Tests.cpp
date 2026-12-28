#include "../../src/cascadia/TerminalApp/DockGitBranch.h"
#include "../../src/cascadia/TerminalApp/DockReviewBridge.h"
#include "../../src/cascadia/TerminalApp/DockBotTurns.h"
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

static void TestGitBranchResolution()
{
    const auto base = fs::temp_directory_path() / L"agent_dock_v0128_git_test";
    std::error_code ec;
    fs::remove_all(base, ec);

    // 1. 普通仓库 + 子目录 + 含 '/' 分支名
    const auto repo = base / L"normal_repo";
    const auto sub = repo / L"src" / L"nested";
    fs::create_directories(repo / L".git");
    fs::create_directories(sub);
    {
        std::ofstream head(repo / L".git" / L"HEAD");
        head << "ref: refs/heads/fix/v0.1.28-session-loading-indent\n";
    }
    const auto normalInfo = agent_dock::ResolveGitBranch(sub.wstring());
    assert(normalInfo.has_value());
    assert(normalInfo->branch == L"fix/v0.1.28-session-loading-indent");
    assert(!normalInfo->detached);

    // 2. Worktree (.git 文件 gitdir 指向) + detached HEAD
    const auto wt = base / L"worktree_repo";
    const auto gitdir = base / L"real_gitdir";
    fs::create_directories(wt);
    fs::create_directories(gitdir);
    {
        std::ofstream dotGit(wt / L".git");
        dotGit << "gitdir: ../real_gitdir\n";
    }
    {
        std::ofstream head(gitdir / L"HEAD");
        head << "ed0c4ba931234567890abcdef1234567890abcde\n";
    }
    const auto wtInfo = agent_dock::ResolveGitBranch(wt.wstring());
    assert(wtInfo.has_value());
    assert(wtInfo->branch == L"@ed0c4ba");
    assert(wtInfo->detached);

    // 3. 非 Git 目录返回空并携带诊断原因
    const auto nonGit = base / L"no_git_dir";
    fs::create_directories(nonGit);
    assert(!agent_dock::ResolveGitBranch(nonGit.wstring()).has_value());
    const auto nonGitDiag = agent_dock::ResolveGitBranchWithDiag(nonGit.wstring());
    assert(!nonGitDiag.info.has_value());
    assert(nonGitDiag.reason == L"no_dot_git");

    // 4. 空路径与不存在目录返回明确诊断原因
    assert(agent_dock::ResolveGitBranchWithDiag(L"").reason == L"empty_dir");
    assert(agent_dock::ResolveGitBranchWithDiag((base / L"does_not_exist").wstring()).reason == L"not_found");

    fs::remove_all(base, ec);
}

static void TestReviewBridgeQueue()
{
    const auto queue = fs::temp_directory_path() / L"agent_dock_v0128_review_test";
    std::error_code ec;
    fs::remove_all(queue, ec);

    agent_dock::ReviewQueueItem a;
    a.requestId = "rev_100_a";
    a.title = "Design A";
    a.docPath = "E:\\repo\\docs\\a.md";
    a.status = "pending";
    a.createdAtMs = 100;
    a.updatedAtMs = 100;
    assert(agent_dock::SaveReviewQueueItem(queue, a));

    agent_dock::ReviewQueueItem b;
    b.requestId = "rev_200_b";
    b.title = "Design B";
    b.docPath = "E:\\repo\\docs\\b.md";
    b.status = "pending";
    b.createdAtMs = 200;
    b.updatedAtMs = 200;
    assert(agent_dock::SaveReviewQueueItem(queue, b));

    // FIFO 先选 rev_100_a
    auto items = agent_dock::LoadReviewQueue(queue);
    assert(items.size() == 2);
    const auto next1 = agent_dock::SelectNextPendingReview(items);
    assert(next1.has_value() && next1->requestId == "rev_100_a");

    // 标记 rev_100_a 为 dispatched 后，串行排队不再投递 rev_200_b
    a.status = "dispatched";
    assert(agent_dock::SaveReviewQueueItem(queue, a));
    items = agent_dock::LoadReviewQueue(queue);
    assert(!agent_dock::SelectNextPendingReview(items).has_value());

    // 助手提交 reviewed 后，可筛选回推，且超长意见自动提示调用 get_review_result
    a.status = "reviewed";
    a.verdict = "changes_requested";
    a.comments = std::string(4000, 'x');
    assert(agent_dock::SaveReviewQueueItem(queue, a));
    items = agent_dock::LoadReviewQueue(queue);
    const auto reviewed = agent_dock::SelectReviewedItems(items);
    assert(reviewed.size() == 1 && reviewed[0].requestId == "rev_100_a");
    const auto feedback = agent_dock::FormatSourceReviewFeedback(reviewed[0]);
    assert(feedback.find(L"get_review_result") != std::wstring::npos);

    // rev_100_a 变为 reviewed 后，队列继续投递 rev_200_b
    const auto next2 = agent_dock::SelectNextPendingReview(items);
    assert(next2.has_value() && next2->requestId == "rev_200_b");

    // 跨会话普通消息 Prompt 组装、单删与清空队列
    agent_dock::ReviewQueueItem msg;
    msg.requestId = "msg_300_c";
    msg.kind = "message";
    msg.title = "问候";
    msg.workspaceId = "ws-1";
    msg.sourceSessionId = "sess-1";
    msg.message = "hi，帮我看下当前状态";
    msg.status = "pending";
    msg.createdAtMs = 300;
    msg.updatedAtMs = 300;
    assert(agent_dock::SaveReviewQueueItem(queue, msg));
    const auto botMsgPrompt = agent_dock::FormatBotReviewPrompt(msg);
    assert(botMsgPrompt.find(L"reply_bot_message") != std::wstring::npos);
    assert(botMsgPrompt.find(L"不是新的用户直接指令") != std::wstring::npos);
    msg.status = "reviewed";
    msg.verdict = "completed";
    msg.reply = "一切正常";
    const auto srcReplyPrompt = agent_dock::FormatSourceReviewFeedback(msg);
    assert(srcReplyPrompt.find(L"我的助手已回复你的消息") != std::wstring::npos);
    assert(srcReplyPrompt.find(L"一切正常") != std::wstring::npos);
    assert(agent_dock::DeleteReviewQueueItem(queue, "msg_300_c"));
    assert(!agent_dock::DeleteReviewQueueItem(queue, "../escape"));
    assert(agent_dock::ClearReviewQueue(queue) == 2);
    assert(agent_dock::LoadReviewQueue(queue).empty());

    fs::remove_all(queue, ec);
}

static void TestCodexBotTurnsFallback()
{
    agent_dock::BotTurns turns;
    Json::Value started(Json::objectValue);
    started["type"] = "event_msg";
    started["payload"]["type"] = "task_started";
    started["payload"]["turn_id"] = "t1";
    assert(turns.Accept(started, 100, "codex", "nat-1").isNull());

    // 新版 Codex 仅写 response_item(role=user)，不发 event_msg/user_message
    Json::Value respUser(Json::objectValue);
    respUser["type"] = "response_item";
    respUser["payload"]["type"] = "message";
    respUser["payload"]["role"] = "user";
    respUser["payload"]["id"] = "msg_u1";
    Json::Value part(Json::objectValue);
    part["type"] = "input_text";
    part["text"] = "hello codex";
    respUser["payload"]["content"].append(part);
    assert(turns.Accept(respUser, 200, "codex", "nat-1").isNull());

    Json::Value complete(Json::objectValue);
    complete["type"] = "event_msg";
    complete["payload"]["type"] = "task_complete";
    complete["payload"]["turn_id"] = "t1";
    complete["payload"]["last_agent_message"] = "hi back";
    const auto completed = turns.Accept(complete, 300, "codex", "nat-1");
    assert(!completed.isNull());
    assert(completed["messages"].size() == 2);
    assert(completed["messages"][0]["text"] == "hello codex");
    assert(completed["messages"][1]["text"] == "hi back");
    assert(turns.Idle());

    // 孤立 task_complete 不抛 Missing bot prompt，安全跳过并保持 Idle
    Json::Value orphan(Json::objectValue);
    orphan["type"] = "event_msg";
    orphan["payload"]["type"] = "task_complete";
    orphan["payload"]["turn_id"] = "t2";
    orphan["payload"]["last_agent_message"] = "orphan reply";
    assert(turns.Accept(orphan, 400, "codex", "nat-1").isNull());
    assert(turns.Idle());
}

static void TestV0133SubmitAndScheduleBridge()
{
    assert(agent_dock::StripTrailingLineBreaks(L"").empty());
    assert(agent_dock::StripTrailingLineBreaks(L"hello") == L"hello");
    assert(agent_dock::StripTrailingLineBreaks(L"hello\r") == L"hello");
    assert(agent_dock::StripTrailingLineBreaks(L"hello\r\n\n") == L"hello");
    assert(agent_dock::StripTrailingLineBreaks(L"line1\nline2\r\n") == L"line1\nline2");

    const auto tempDir = std::filesystem::temp_directory_path() / L"agent-dock-v0133-test";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);

    agent_dock::ReviewQueueItem sched;
    sched.requestId = "sched_sch1_1798506000000";
    sched.kind = "scheduled_task";
    sched.title = "早间巡检";
    sched.message = "检查日志";
    sched.status = "pending";
    sched.createdAtMs = 1000;
    sched.updatedAtMs = 1000;
    sched.scheduleId = "sch1";
    sched.scheduledForMs = 1798506000000;
    sched.trigger = "scheduled";
    assert(agent_dock::SaveReviewQueueItem(tempDir, sched));

    const auto loaded = agent_dock::LoadReviewQueueItem(tempDir, sched.requestId);
    assert(loaded.has_value());
    assert(loaded->scheduleId == "sch1");
    assert(loaded->scheduledForMs == 1798506000000);
    assert(loaded->trigger == "scheduled");
    const auto prompt = agent_dock::FormatBotReviewPrompt(*loaded);
    assert(prompt.find(L"Agent Dock 定时任务") != std::wstring::npos);
    assert(prompt.find(L"reply_bot_message") != std::wstring::npos);

    agent_dock::ReviewQueueItem done = sched;
    done.requestId = "msg_done_1";
    done.kind = "message";
    done.status = "delivered";
    assert(agent_dock::SaveReviewQueueItem(tempDir, done));

    // ClearCompletedReviewQueue 仅清 delivered/failed，不破坏 pending
    assert(agent_dock::ClearCompletedReviewQueue(tempDir) == 1);
    assert(agent_dock::LoadReviewQueueItem(tempDir, sched.requestId).has_value());
    assert(!agent_dock::LoadReviewQueueItem(tempDir, done.requestId).has_value());

    // DeleteReviewQueueItemsByIds 仅删指定快照 ID
    assert(agent_dock::DeleteReviewQueueItemsByIds(tempDir, { sched.requestId }) == 1);
    assert(agent_dock::LoadReviewQueue(tempDir).empty());

    std::filesystem::remove_all(tempDir, ec);
}

int main()
{
    TestGitBranchResolution();
    TestReviewBridgeQueue();
    TestCodexBotTurnsFallback();
    TestV0133SubmitAndScheduleBridge();
    std::puts("V0128Tests=PASS");
    return 0;
}

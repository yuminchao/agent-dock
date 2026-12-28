#include "../../src/cascadia/TerminalApp/DockGitBranch.h"
#include "../../src/cascadia/TerminalApp/DockReviewBridge.h"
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

    fs::remove_all(queue, ec);
}

int main()
{
    TestGitBranchResolution();
    TestReviewBridgeQueue();
    std::puts("V0128Tests=PASS");
    return 0;
}

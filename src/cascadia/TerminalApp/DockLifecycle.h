#pragma once
#include "DockStore.h"
#include <algorithm>
#include <cstdint>
#include <map>
#include <set>

namespace agent_dock
{
    struct DockContentOwner
    {
        std::wstring session;
        void* tab{};
        bool transferring{ false };
        bool closed{ false };
        bool closing{ false };
    };

    // 调用方持有进程状态锁；运行时草稿不提前发布到持久模型。
    class DockLifecycle
    {
    public:
        std::map<uint64_t, DockContentOwner> contents;
        std::map<std::wstring, Session> pending;

        // 累计会话的全部内容，不将空集合解释为真实关闭。
        // Args: session: 会话身份。Returns: 已观察内容全部关闭。Raises: 无。
        bool AllClosed(const std::wstring& session) const
        {
            bool seen = false;
            for (const auto& [id, owner] : contents)
            {
                if (owner.session != session) continue;
                seen = true;
                if (!owner.closed) return false;
            }
            return seen;
        }

        // 查询同一原生标签中的所有来源会话。
        // Args: tab: 原生标签身份。Returns: 去重会话集合。Raises: 内存分配错误。
        std::set<std::wstring> SessionsForTab(void* tab) const
        {
            std::set<std::wstring> result;
            for (const auto& [id, owner] : contents)
                if (owner.tab == tab) result.insert(owner.session);
            return result;
        }

        // 解除已释放标签的借用身份，保留历史内容及迁移状态用于累计。
        // Args: tab: 已移除标签身份。Returns: 无。Raises: 无。
        void ForgetTab(void* tab) noexcept
        {
            for (auto& [id, owner] : contents)
                if (owner.tab == tab) owner.tab = nullptr;
        }

        // 判断迁移后同一来源是否仍有实际面板，已退出但保留的面板也计入。
        // Args: session: 来源；actual: 实际树内容；moving: 迁移内容。Returns: 是否保留内容。Raises: 无。
        bool HasRetainedContent(const std::wstring& session, const std::set<uint64_t>& actual, const std::set<uint64_t>& moving) const
        {
            for (const auto id : actual)
                if (const auto found = contents.find(id); found != contents.end() && found->second.session == session && !moving.contains(id)) return true;
            return false;
        }

        // 记录已经确认的显式关闭树；拆离中的内容不解释为关闭。
        // Args: ids: 即将真正关闭的内容。Returns: 无。Raises: 无。
        void CloseContents(const std::set<uint64_t>& ids) noexcept
        {
            for (const auto id : ids)
                if (auto found = contents.find(id); found != contents.end() && !found->second.transferring) { found->second.closed = true; found->second.closing = true; }
        }

        // 基于最新共享模型合并草稿，生成只供读取或提交的候选。
        // Args: shared: 当前共享模型。Returns: 含草稿的副本。Raises: 登记验证或内存错误。
        DockStore Snapshot(const DockStore& shared) const
        {
            auto candidate = shared;
            for (const auto& [id, session] : pending) candidate.AddSession(session);
            for (const auto& workspace : candidate.Workspaces())
                for (const auto& session : candidate.Sessions(workspace.id))
                    if (!session.archived && AllClosed(session.id)) candidate.SetState(session.id, SessionState::Exited);
            return candidate;
        }

        // 保存成功后才发布；失败保留全部草稿，重试始终基于最新共享模型。
        // Args: shared: 共享模型；save: 候选保存函数。Returns: 无。Raises: 保存或验证错误。
        template<typename Save>
        void Commit(DockStore& shared, Save save)
        {
            auto candidate = Snapshot(shared);
            save(candidate);
            shared = std::move(candidate);
            pending.clear();
        }
    };
}

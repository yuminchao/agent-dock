#pragma once
#include "DockStore.h"
#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <optional>
#include <functional>
#include <stdexcept>

namespace agent_dock
{
    struct DockContentOwner
    {
        std::wstring session;
        void* tab{};
        bool transferring{ false };
        bool closed{ false };
        bool closing{ false };
        uint64_t generation{};
    };

    // 调用方持有进程状态锁；运行时草稿不提前发布到持久模型。
    class DockLifecycle
    {
    public:
        enum class NativeClaimRejectionReason { MissingSession, ImmutableMismatch, Superseded };
        struct RejectedNativeClaim
        {
            std::wstring sessionId, workspaceId, clientId, nativeId;
            NativeClaimRejectionReason reason;
        };
    private:
        struct ResumeState { uint64_t token; Session prior; };
        std::map<std::wstring,ResumeState> _resumes;
        uint64_t _nextResume{};
        uint64_t _nextContentGeneration{};
        struct PendingState
        {
            std::optional<Session> base;
            std::map<uint64_t, uint64_t> owners;
            std::function<bool()> stillCurrent;
        };
        std::map<std::wstring, PendingState> _pendingStates;

        // 捕获会话内容的运行时代次，迁移不改变代次。
        // Args: sessionId: 会话身份。Returns: 内容及代次。Raises: 分配错误。
        std::map<uint64_t, uint64_t> ContentGenerations(const std::wstring& sessionId) const
        {
            std::map<uint64_t, uint64_t> result;
            for (const auto& [id, owner] : contents)
                if (owner.session == sessionId) result.emplace(id, owner.generation);
            return result;
        }
        struct NativeDraft
        {
            std::wstring sessionId, workspaceId, clientId, nativeId;
        };
        std::vector<NativeDraft> _nativeDrafts;
        std::vector<RejectedNativeClaim> _rejectedNativeClaims;
        uint64_t _additionalRejectedNativeClaims{};

        // 判断已准入身份声明是否被当前持久身份取代；运行时退出不撤销已核验的元数据。
        // Args: candidate: 最新候选；draft: 已准入字段声明。Returns: 拒绝原因或空。Raises: 模型查询或分配错误。
        std::optional<NativeClaimRejectionReason> NativeClaimConflict(const DockStore& candidate, const NativeDraft& draft) const
        {
            for (const auto& workspace : candidate.Workspaces())
                for (const auto& session : candidate.Sessions(workspace.id))
                    if (session.id == draft.sessionId)
                    {
                        if (session.workspaceId != draft.workspaceId || session.clientId != draft.clientId)
                            return NativeClaimRejectionReason::ImmutableMismatch;
                        if (!session.nativeId.empty() && session.nativeId != draft.nativeId)
                            return NativeClaimRejectionReason::Superseded;
                        return {};
                    }
            return NativeClaimRejectionReason::MissingSession;
        }

        // 只投影已准入且固定身份一致的原生字段，不覆盖共享名称、归档或状态。
        // Args: candidate: 最新候选；draft: 字段草稿。Returns: 是否已应用。Raises: 模型查询或分配错误。
        bool ApplyNativeDraft(DockStore& candidate, const NativeDraft& draft) const
        {
            if (NativeClaimConflict(candidate, draft)) return false;
            candidate.BindNativeSession(draft.sessionId, draft.workspaceId, draft.clientId, draft.nativeId);
            return true;
        }
    public:
        struct ResumeReservation { uint64_t token{}; Session prior; std::set<uint64_t> retired; };
        std::map<uint64_t, DockContentOwner> contents;
        std::map<std::wstring, Session> pending;

        // 为真实内容的新运行时分配代次，旧终态草稿不能影响替换后的运行时。
        // Args: contentId: 已登记内容。Returns: 无。Raises: 溢出或内容不存在。
        void AdvanceContentGeneration(uint64_t contentId)
        {
            auto& owner = contents.at(contentId);
            if (_nextContentGeneration == UINT64_MAX) throw std::overflow_error("Content generation exhausted");
            owner.generation = ++_nextContentGeneration;
        }

        // 捕获共享基线；已有会话只暂存状态增量，新会话保留完整创建字段。
        // Args: shared: 未修改的共享模型；desired: 目标；stillCurrent: 可选运行时代次检查，不持有视图。
        // Returns: 无。Raises: 查询或分配错误。
        void StagePending(const DockStore& shared, const Session& desired, std::function<bool()> stillCurrent = {})
        {
            std::optional<Session> base;
            for (const auto& workspace : shared.Workspaces())
                for (const auto& session : shared.Sessions(workspace.id))
                    if (session.id == desired.id) base = session;
            pending[desired.id] = desired;
            _pendingStates.erase(desired.id);
            _pendingStates.emplace(desired.id, PendingState{std::move(base), ContentGenerations(desired.id), std::move(stillCurrent)});
        }

        // 仅允许内容当前运行时准入原生身份声明；保存失败后按已验证字段重试，不再依赖运行时存活。
        // Args: shared: 共享模型；runtimes: 内容运行时登记；contentId/expected: 原内容及运行时；
        //       sessionId/workspaceId/clientId/nativeId: 固定来源身份；save: 保存候选函数。
        //       调用方在同一进程状态锁内访问登记表与草稿；声明不授予正文采集权限。
        // Returns: 是否仍拥有绑定权并已保存。Raises: 保存、身份验证或分配错误。
        template<typename Runtime, typename Save>
        bool BindNativeSession(DockStore& shared, const std::map<uint64_t, std::shared_ptr<Runtime>>& runtimes,
                               uint64_t contentId, const std::shared_ptr<Runtime>& expected,
                               const std::wstring& sessionId, const std::wstring& workspaceId,
                               const std::wstring& clientId, const std::wstring& nativeId, Save save)
        {
            const auto owner = runtimes.find(contentId);
            if (!expected || owner == runtimes.end() || owner->second != expected) return false;
            auto candidate = Snapshot(shared);
            candidate.BindNativeSession(sessionId, workspaceId, clientId, nativeId);
            _nativeDrafts.push_back({sessionId, workspaceId, clientId, nativeId});
            save(candidate);
            shared = std::move(candidate);
            AcknowledgeCommittedDrafts(shared);
            return true;
        }

        // 查询未提交的新会话或已准入原生字段声明，拒绝终态不阻止会话管理。
        // Args: sessionId: 可选会话身份，空值查询全部。Returns: 是否存在草稿。Raises: 无。
        bool HasPending(const std::wstring& sessionId = {}) const
        {
            if (sessionId.empty()) return !pending.empty() || !_nativeDrafts.empty();
            return pending.contains(sessionId) || std::any_of(_nativeDrafts.begin(), _nativeDrafts.end(),
                [&](const auto& draft) { return draft.sessionId == sessionId; });
        }

        // 查询不再重试的元数据身份声明诊断，不授予采集权限也不阻止会话管理。
        // Args: 无。Returns: 本生命周期内拒绝记录。Raises: 无。
        const std::vector<RejectedNativeClaim>& RejectedNativeClaims() const noexcept { return _rejectedNativeClaims; }

        // 查询超过固定诊断容量的拒绝数量；超限只累计数量，不保留额外身份记录。
        // Args: 无。Returns: 超过前64条记录的拒绝数量。Raises: 无。
        uint64_t AdditionalRejectedNativeClaims() const noexcept { return _additionalRejectedNativeClaims; }

        // 共享模型已成功保存后确认声明；身份冲突或已删除声明移入可检查的拒绝终态。
        // Args: shared: 已成功发布的持久候选。Returns: 无。Raises: 查询或分配错误。
        void AcknowledgeCommittedDrafts(const DockStore& shared)
        {
            pending.clear();
            _pendingStates.clear();
            std::erase_if(_nativeDrafts, [&](const auto& draft) {
                if (const auto conflict = NativeClaimConflict(shared, draft))
                {
                    if (_rejectedNativeClaims.size() < 64)
                        _rejectedNativeClaims.push_back({draft.sessionId, draft.workspaceId, draft.clientId, draft.nativeId, *conflict});
                    else if (_additionalRejectedNativeClaims != UINT64_MAX) ++_additionalRejectedNativeClaims;
                    return true;
                }
                for (const auto& workspace : shared.Workspaces())
                    for (const auto& session : shared.Sessions(workspace.id))
                        if (session.id == draft.sessionId && session.workspaceId == draft.workspaceId &&
                            session.clientId == draft.clientId && session.nativeId == draft.nativeId) return true;
                return false;
            });
        }

        // 为同一原生身份预留下一代运行时，并把旧输出退役为普通终端。
        // Args: candidate: 最新候选；expected: 调用者已核对的来源。Returns: 本次独有预留或空。Raises: 分配或登记错误。
        std::optional<ResumeReservation> BeginResume(DockStore& candidate,const Session& expected)
        {
            if(_resumes.contains(expected.id)||expected.nativeId.empty())return {};
            std::optional<Session> current;
            for(const auto& session:candidate.Sessions(expected.workspaceId))
                if(session.id==expected.id&&session.clientId==expected.clientId&&session.nativeId==expected.nativeId&&!session.archived&&
                    (session.state==SessionState::Exited||session.state==SessionState::Failed))current=session;
            if(!current)return {};
            for(const auto& [id,owner]:contents)if(owner.session==expected.id&&(!owner.closed||owner.transferring))return {};
            ResumeReservation result{++_nextResume,*current,{}};
            for(const auto& [id,owner]:contents)if(owner.session==expected.id)result.retired.insert(id);
            _resumes.emplace(expected.id,ResumeState{result.token,*current});
            candidate.SetState(expected.id,SessionState::Starting);
            for(const auto id:result.retired){auto& owner=contents.at(id);owner.session.clear();owner.transferring=false;}
            return result;
        }

        // 只认本代 Starting 预留，名称更新不会改变归属。
        // Args: reservation: 本次预留。Returns: 代次仍有效。Raises: 无。
        bool IsResumeCurrent(const ResumeReservation& reservation) const
        {
            const auto found = _resumes.find(reservation.prior.id);
            return found != _resumes.end() && found->second.token == reservation.token;
        }

        // 只认本代 Starting 预留，名称更新不会改变归属。
        // Args: candidate: 最新模型；reservation: 原预留。Returns: 是否仍可提交。Raises: 登记查询错误。
        bool OwnsResume(const DockStore& candidate,const ResumeReservation& reservation) const
        {
            const auto found=_resumes.find(reservation.prior.id);
            if(found==_resumes.end()||found->second.token!=reservation.token)return false;
            for(const auto& workspace:candidate.Workspaces())if(workspace.id==reservation.prior.workspaceId)
                for(const auto& session:candidate.Sessions(workspace.id))
                    if(session.id==reservation.prior.id&&session.clientId==reservation.prior.clientId&&session.nativeId==reservation.prior.nativeId&&!session.archived&&session.state==SessionState::Starting)return true;
            return false;
        }

        // 新内容已就绪后发布 Running，旧预留不能提交到下一代。
        // Args: candidate: 最新模型；reservation: 本次预留。Returns: 是否提交成功。Raises: 登记错误。
        bool CompleteResume(DockStore& candidate,const ResumeReservation& reservation)
        {
            if(!OwnsResume(candidate,reservation))return false;
            candidate.SetState(reservation.prior.id,SessionState::Running);_resumes.erase(reservation.prior.id);return true;
        }

        // 仅撤销本次预留；其他窗口已发布的状态和名称保持原值。
        // Args: candidate: 最新模型；reservation: 原预留。Returns: 是否回滚了 Starting。Raises: 登记错误。
        bool CancelResume(DockStore& candidate,const ResumeReservation& reservation)
        {
            const auto found=_resumes.find(reservation.prior.id);
            if(found==_resumes.end()||found->second.token!=reservation.token)return false;
            const bool owns=OwnsResume(candidate,reservation);_resumes.erase(found);
            if(owns)candidate.SetState(reservation.prior.id,reservation.prior.state);
            return owns;
        }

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
                if (owner.tab == tab && !owner.session.empty()) result.insert(owner.session);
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
            for (const auto& [id, desired] : pending)
            {
                std::optional<Session> current;
                for (const auto& workspace : shared.Workspaces())
                    for (const auto& session : shared.Sessions(workspace.id))
                        if (session.id == id) current = session;
                const auto staged = _pendingStates.find(id);
                if (!current)
                {
                    // 已有记录被移除后不复活；只有创建草稿可以插入。
                    if (staged == _pendingStates.end()) candidate.AddSession(desired);
                    else if (!staged->second.base)
                    {
                        auto created = desired;
                        const auto& claim = staged->second;
                        if ((created.state == SessionState::Running || created.state == SessionState::Starting) &&
                            (ContentGenerations(id) != claim.owners || (claim.stillCurrent && !claim.stillCurrent())))
                        {
                            // 保留历史身份；缺少关闭证据仅表示首次运行绑定提交失效。
                            created.state = AllClosed(id) ? SessionState::Exited : SessionState::Failed;
                        }
                        candidate.AddSession(std::move(created));
                    }
                    continue;
                }
                if (staged == _pendingStates.end() || !staged->second.base) continue;
                const auto& delta = staged->second;
                const auto& base = *delta.base;
                if (current->workspaceId != base.workspaceId || current->clientId != base.clientId ||
                    (!base.nativeId.empty() && current->nativeId != base.nativeId) || desired.workspaceId != base.workspaceId ||
                    desired.clientId != base.clientId || desired.nativeId != base.nativeId ||
                    current->archived || current->state != base.state ||
                    ContentGenerations(id) != delta.owners || (delta.stillCurrent && !delta.stillCurrent())) continue;
                candidate.SetState(id, desired.state);
            }
            for (const auto& draft : _nativeDrafts) ApplyNativeDraft(candidate, draft);
            for (const auto& workspace : candidate.Workspaces())
                for (const auto& session : candidate.Sessions(workspace.id))
                    if (!session.archived && !_resumes.contains(session.id) && AllClosed(session.id)) candidate.SetState(session.id, SessionState::Exited);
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
            AcknowledgeCommittedDrafts(shared);
        }
    };
}

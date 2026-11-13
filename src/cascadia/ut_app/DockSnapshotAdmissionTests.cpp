#include "precomp.h"
#include "../TerminalApp/DockSnapshotAdmission.h"
using namespace agent_dock;
class DockSnapshotAdmissionTests
{
    TEST_CLASS(DockSnapshotAdmissionTests);
    // 本次可信版本仅用于登记，不污染严格 capture 请求，也不把版本作为消息身份。
    // Args: 无。Returns: 请求字段断言。Raises: 测试失败。
    TEST_METHOD(CurrentClientVersionIsRegistrationMetadataOnly)
    {
        EventBindings binding;binding.workspaceId="w";binding.clientId="c";binding.sessionId="s";binding.paneId="p";binding.nativeSessionId="native";binding.clientVersion="fixture-probed-version";
        unsigned registrations{},captures{};
        auto history=[&](const std::string& method,Json::Value params){Json::Value response;
            if(method=="ensure_registered"){++registrations;VERIFY_IS_TRUE(params["client_version"]=="fixture-probed-version");}
            if(method=="capture_session"){++captures;VERIFY_IS_FALSE(params.isMember("client_version"));response["error"]["code"]="Disabled";}
            return HistoryHostResult{HistoryHostError::None,response,{}};};
        DockSnapshotAdmission admission{binding,AgentKind::Dsh,{},{},history};
        auto frame=admission.BeginFrame();VERIFY_IS_NOT_NULL(frame.get());
        VERIFY_ARE_EQUAL(1u,registrations);VERIFY_ARE_EQUAL(1u,captures);
    }
    // 完成帧只留下去重身份；两路关闭的长会话不累计正文配额，身份满额明确报告。
    // Args: 无。Returns: 正文释放和可见容量状态断言。Raises: 测试失败。
    TEST_METHOD(CompletedFramesReleaseBodyBudgetAndCapacityIsVisible)
    {
        auto history=[](const std::string& method,Json::Value){Json::Value r;if(method=="capture_session")r["error"]["code"]="Disabled";return HistoryHostResult{HistoryHostError::None,r,{}};};
        DockSnapshotAdmission admission{{"w","c","s","p","native"},AgentKind::Dsh,{},{},history};CapturedEvent e;e.sourceProtocol="test";
        auto& row=e.historyEvent;row["workspace_id"]="w";row["client_id"]="c";row["session_id"]="s";row["pane_id"]="p";row["native_session_id"]="native";row["role"]="user";row["occurred_at_ms"]=1;row["quoted_or_pasted"]=true;row["text"]=std::string(256*1024,'x');
        for(unsigned i=0;i<4096;++i){
            if(i==80)row["text"]="small";e.sourceEventId=std::to_string(i);row["message_id"]=e.sourceEventId;row["revision"]=i+1;
            VERIFY_IS_TRUE(admission.Submit(admission.BeginFrame(),{e})["capture_outcome"]=="Accepted");
        }
        e.sourceEventId="beyond-capacity";row["message_id"]=e.sourceEventId;row["revision"]=4097;
        const auto result=admission.Submit(admission.BeginFrame(),{e});VERIFY_IS_TRUE(result["capture_outcome"]=="Rejected");VERIFY_IS_TRUE(result["capture_error"]=="CaptureCapacity");
    }
    // 正文前未取得 History 票时明确报告缺口，服务恢复也不为旧正文重新授权。
    // Args: 无。Returns: 注册与 capture 两个 Busy 分支断言。Raises: 测试失败。
    TEST_METHOD(HistoryCaptureMissIsVisibleAndNeverFreshGranted)
    {
        for(const auto* failedMethod:{"ensure_registered","capture_session"}){
            bool failing=true;unsigned writes{},grants{};
            auto history=[&](const std::string& method,Json::Value){
                if(failing&&method==failedMethod)return HistoryHostResult{HistoryHostError::Busy,{},L"local busy"};
                Json::Value r;if(method=="capture_session")r["result"]["ticket"]=std::to_string(++grants);
                if(method=="ingest_captured"){++writes;r["result"]["outcome"]="Saved";r["result"]["source_ref"]["message_row_id"]=Json::Int64{1};}
                if(method=="release_capture")r["result"]["released"]=true;return HistoryHostResult{HistoryHostError::None,r,{}};
            };
            DockSnapshotAdmission admission{{"w","c","s","p","native"},AgentKind::Dsh,{},{},history};CapturedEvent e;e.sourceProtocol="test";e.sourceEventId="event";
            auto& row=e.historyEvent;row["workspace_id"]="w";row["client_id"]="c";row["session_id"]="s";row["pane_id"]="p";row["native_session_id"]="native";row["message_id"]="message";row["revision"]=1;row["role"]="user";row["text"]="body";row["occurred_at_ms"]=1;row["quoted_or_pasted"]=true;
            auto original=admission.BeginFrame();const auto first=admission.Submit(original,{e});VERIFY_IS_TRUE(first["capture_outcome"]=="Accepted");VERIFY_IS_TRUE(first["history_admission"]=="NotDelivered");
            failing=false;auto candidate=admission.BeginFrame();const auto replay=admission.Submit(candidate,{e});VERIFY_IS_TRUE(replay["history_admission"]=="NotDelivered");VERIFY_ARE_EQUAL(0u,writes);VERIFY_ARE_EQUAL(1u,grants);
            original.reset();candidate.reset();VERIFY_IS_TRUE(admission.FlushReleases());
        }
    }
    // 验证读取前票、未知 History 重试、已完成重放与候选票释放使用原始身份。
    // Args: 无。Returns: 断言。Raises: 测试失败。
    TEST_METHOD(OriginalTicketRetryReplayAndCandidateRelease)
    {
        int grants{},writes{},releases{};bool busy=true,releaseBusy=true;std::string original;
        auto exchange=[&](const std::string& method,Json::Value q){
            Json::Value r;
            if(method=="capture_session")r["result"]["ticket"]=std::to_string(++grants);
            if(method=="ingest_captured"){
                ++writes;
                if(original.empty())original=q["ticket"].asString();
                VERIFY_ARE_EQUAL(original,q["ticket"].asString());
                if(busy){busy=false;return HistoryHostResult{HistoryHostError::Timeout,{},L"unknown"};}
                r["result"]["outcome"]="Saved";r["result"]["source_ref"]["message_row_id"]=Json::Int64{1};
            }
            if(method=="release_capture"){
                ++releases;
                if(releaseBusy){releaseBusy=false;return HistoryHostResult{HistoryHostError::Busy,{},L"busy"};}
                r["result"]["released"]=true;
            }
            return HistoryHostResult{HistoryHostError::None,r,{}};
        };
        EventBindings binding{"w","c","s","p","native",{}, {},1,1};
        DockSnapshotAdmission admission{binding,AgentKind::Dsh,{},{},exchange};
        CapturedEvent e;e.sourceProtocol="test";e.sourceEventId="event";
        auto& row=e.historyEvent;row["workspace_id"]="w";row["client_id"]="c";row["session_id"]="s";row["pane_id"]="p";row["native_session_id"]="native";row["message_id"]="message";row["revision"]=1;row["role"]="user";row["text"]="body";row["occurred_at_ms"]=1;row["quoted_or_pasted"]=true;
        auto ticket=admission.BeginFrame(42);
        e.peerPid=43;VERIFY_IS_TRUE(admission.Submit(ticket,{e})["capture_outcome"]=="Rejected");VERIFY_ARE_EQUAL(0,writes);e.peerPid=42;
        VERIFY_IS_TRUE(admission.Submit(ticket,{e})["capture_outcome"]=="Retry");
        auto candidate=admission.BeginFrame(42);
        VERIFY_IS_TRUE(admission.Submit(candidate,{e})["capture_outcome"]=="Accepted");
        VERIFY_ARE_EQUAL(2,writes);VERIFY_ARE_EQUAL(2,grants);
        VERIFY_ARE_EQUAL(1,releases);
        VERIFY_IS_TRUE(admission.Submit(ticket,{e})["capture_outcome"]=="Accepted");VERIFY_ARE_EQUAL(2,writes);
        row["text"]="changed";VERIFY_IS_TRUE(admission.Submit(ticket,{e})["capture_outcome"]=="Rejected");VERIFY_ARE_EQUAL(2,writes);
        ticket.reset();candidate.reset();
        VERIFY_IS_TRUE(admission.FlushReleases());VERIFY_ARE_EQUAL(3,releases);
    }
};

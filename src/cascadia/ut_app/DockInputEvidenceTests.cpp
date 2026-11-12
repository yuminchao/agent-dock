#ifndef DOCK_INPUT_EVIDENCE_STANDALONE
#include "precomp.h"
#endif
#include "../TerminalApp/DockInputEvidence.h"
#include <stdexcept>
#include <iostream>

namespace
{
    void Check(bool value) { if (!value) throw std::runtime_error{"InputEvidence assertion"}; }
    agent_dock::InputEvidenceScope Scope()
    {
        return {true, "input-v1", "workspace", "client", "app-session", 42, "native", 100, 123456, 7};
    }
    // 合成操作直接验证生产状态模块，不接触真实终端输入。
    // Args: 无。Returns: 无。Raises: 合成断言失败。
    void Run()
    {
        using namespace agent_dock;
        const auto scope = Scope();
        // 单次晚绑定保持原作用域与时限；未完成的发送不得授予来源资格。
        auto pendingScope=scope;pendingScope.nativeSessionId.clear();pendingScope.launchNonce="launch-one";
        auto boundScope=pendingScope;boundScope.nativeSessionId="late-native";
        DockInputEvidence pending{pendingScope,true};pending.SetMemoryEnabled(true,0);
        pending.Provisional(InputEvidenceOrigin::DirectKeyboard,u"first",1,false,1);
        pending.Provisional(InputEvidenceOrigin::DirectKeyboard,u"",2,true,2);
        Check(pending.BindNativeOnce(boundScope,true,3));
        Check(pending.Match(boundScope,"late-first",1,true,true,u"first",4)==InputEvidenceResult::Unknown);
        pending.Confirm(1,5);pending.Confirm(2,6);
        Check(pending.MatchConfirmed(boundScope,"late-first",1,true,true,u"first",7,2)==InputEvidenceResult::VerifiedDirectOrigin);
        pending.Reset(10020);pending.Append(InputEvidenceOrigin::DirectKeyboard,u"new",10021);pending.Submit(10022);
        Check(pending.Match(boundScope,"late-first",2,true,true,u"new",10023)==InputEvidenceResult::Unknown);
        pending.SetMemoryEnabled(false,10024);pending.SetMemoryEnabled(true,10025);
        pending.Append(InputEvidenceOrigin::DirectKeyboard,u"new",10026);pending.Submit(10027);
        Check(pending.Match(boundScope,"late-first",3,true,true,u"new",10028)==InputEvidenceResult::Unknown);
        Check(!pending.BindNativeOnce(boundScope,true,10029));
        auto wrongBound=boundScope;wrongBound.generation++;
        DockInputEvidence wrongLate{pendingScope,true};wrongLate.SetMemoryEnabled(true,0);
        Check(!wrongLate.BindNativeOnce(boundScope,false,1));Check(!wrongLate.BindNativeOnce(wrongBound,true,2));
        Check(!wrongLate.BindNativeOnce(boundScope,true,3));
        DockInputEvidence ordered{scope};ordered.SetMemoryEnabled(true,0);
        ordered.Provisional(InputEvidenceOrigin::DirectKeyboard,u"ordered",1,false,1);
        ordered.Provisional(InputEvidenceOrigin::DirectKeyboard,u"",2,true,2);ordered.Confirm(2,3);
        Check(ordered.MatchConfirmed(scope,"ordered",1,true,true,u"ordered",4,2)==InputEvidenceResult::Unknown);
        ordered.Confirm(1,5);
        Check(ordered.MatchConfirmed(scope,"ordered",1,true,true,u"ordered",6,0)==InputEvidenceResult::Unknown);
        Check(ordered.MatchConfirmed(scope,"ordered",1,true,true,u"ordered",7,1)==InputEvidenceResult::Unknown);
        ordered.Reset(8);ordered.Provisional(InputEvidenceOrigin::DirectKeyboard,u"good",3,false,9);
        ordered.Provisional(InputEvidenceOrigin::DirectKeyboard,u"",4,true,10);ordered.Confirm(3,11);ordered.Confirm(4,12);
        Check(ordered.MatchConfirmed(scope,"good-order",1,true,true,u"good",13,4)==InputEvidenceResult::VerifiedDirectOrigin);
        DockInputEvidence aborted{scope};aborted.SetMemoryEnabled(true,0);
        aborted.Provisional(InputEvidenceOrigin::DirectKeyboard,u"failed",1,false,1);
        aborted.Provisional(InputEvidenceOrigin::DirectKeyboard,u"",2,true,2);aborted.Abort(1,3);aborted.Confirm(2,4);
        Check(aborted.Match(scope,"abort",1,true,true,u"failed",5)==InputEvidenceResult::Unknown);
        DockInputEvidence lateExpired{pendingScope,true};lateExpired.SetMemoryEnabled(true,0);
        lateExpired.Append(InputEvidenceOrigin::DirectKeyboard,u"late",1);lateExpired.Submit(2);
        Check(lateExpired.BindNativeOnce(boundScope,true,10003));
        Check(lateExpired.Match(boundScope,"late-expired",1,true,true,u"late",10004)==InputEvidenceResult::Unknown);

        DockInputEvidence evidence{scope};
        evidence.SetMemoryEnabled(true, 0);
        evidence.Append(InputEvidenceOrigin::DirectKeyboard, u"project UTF-8", 1);
        evidence.Submit(2);
        Check(evidence.Match(scope, "message1", 1, true, true, u"project UTF-8", 3) == InputEvidenceResult::VerifiedDirectOrigin);
        Check(evidence.Match(scope, "message1", 2, true, true, u"project UTF-8", 4) == InputEvidenceResult::Unknown);
        // 失败匹配不能迁移已消费消息的身份，也不能让旧消息用另一正文再次获资格。
        evidence.Reset(0); evidence.Append(InputEvidenceOrigin::DirectKeyboard,u"A",1); evidence.Submit(2);
        Check(evidence.Match(scope,"m1",1,true,true,u"A",3)==InputEvidenceResult::VerifiedDirectOrigin);
        Check(evidence.Match(scope,"m2",1,true,true,u"A",4)==InputEvidenceResult::Unknown);
        evidence.Append(InputEvidenceOrigin::DirectKeyboard,u"B",5); evidence.Submit(6);
        if (evidence.Match(scope,"m1",2,true,true,u"B",7)!=InputEvidenceResult::Unknown)
            throw std::runtime_error{"Rejected match rewrote accepted message binding"};
        // 文本receipt过期后，消费时开始计时的消息账本仍独立有效。
        evidence.Reset(0);evidence.Append(InputEvidenceOrigin::DirectKeyboard,u"A",1);evidence.Submit(2);
        Check(evidence.Match(scope,"ledger-m1",1,true,true,u"A",5)==InputEvidenceResult::VerifiedDirectOrigin);
        Check(evidence.Match(scope,"unrelated",1,true,true,u"A",6)==InputEvidenceResult::Unknown);
        evidence.Append(InputEvidenceOrigin::DirectKeyboard,u"B",10000);evidence.Submit(10001);
        Check(evidence.Match(scope,"ledger-m1",2,true,true,u"B",10003)==InputEvidenceResult::Unknown);
        // 歧义耗用不登记未被接受的消息身份。
        evidence.Reset(0);evidence.Append(InputEvidenceOrigin::DirectKeyboard,u"A",1);evidence.Submit(2);
        evidence.Append(InputEvidenceOrigin::DirectKeyboard,u"A",3);evidence.Submit(4);
        Check(evidence.Match(scope,"ambiguous-unaccepted",1,true,true,u"A",5)==InputEvidenceResult::Unknown);
        evidence.Append(InputEvidenceOrigin::DirectKeyboard,u"B",6);evidence.Submit(7);
        Check(evidence.Match(scope,"ambiguous-unaccepted",2,true,true,u"B",8)==InputEvidenceResult::VerifiedDirectOrigin);
        // 容量清理只清文本候选，不移除已经接受的消息身份。
        evidence.Reset(0);evidence.Append(InputEvidenceOrigin::DirectKeyboard,u"A",1);evidence.Submit(2);
        Check(evidence.Match(scope,"capacity-m1",1,true,true,u"A",3)==InputEvidenceResult::VerifiedDirectOrigin);
        for(uint64_t i=0;i<4;++i){evidence.Append(InputEvidenceOrigin::DirectKeyboard,u"fill",4+i*2);evidence.Submit(5+i*2);}
        evidence.Submit(13);evidence.Append(InputEvidenceOrigin::DirectKeyboard,u"B",14);evidence.Submit(15);
        Check(evidence.Match(scope,"capacity-m1",2,true,true,u"B",16)==InputEvidenceResult::Unknown);
        for (const auto origin : {InputEvidenceOrigin::Paste, InputEvidenceOrigin::Programmatic, InputEvidenceOrigin::Broadcast,
                                 InputEvidenceOrigin::Edit, InputEvidenceOrigin::Ime, InputEvidenceOrigin::Unknown})
        {
            evidence.Reset(10); evidence.Append(origin, u"synthetic", 11); evidence.Append(InputEvidenceOrigin::DirectKeyboard, u"suffix", 12); evidence.Submit(13);
            Check(evidence.Match(scope, "tainted", 1, true, true, u"syntheticsuffix", 14) == InputEvidenceResult::Unknown);
        }
        evidence.Reset(20);
        evidence.Append(InputEvidenceOrigin::DirectKeyboard, u"same", 21); evidence.Submit(22);
        evidence.Append(InputEvidenceOrigin::DirectKeyboard, u"same", 23); evidence.Submit(24);
        Check(evidence.Match(scope, "ambiguous", 1, true, true, u"same", 25) == InputEvidenceResult::Unknown);
        evidence.Reset(30); evidence.Append(InputEvidenceOrigin::DirectKeyboard, u"scope", 31); evidence.Submit(32);
        auto other = scope; other.contentId++;
        Check(evidence.Match(other, "wrong", 1, true, true, u"scope", 33) == InputEvidenceResult::Unknown);
        Check(evidence.Match(scope, "valid", 1, true, true, u"scope", 34) == InputEvidenceResult::VerifiedDirectOrigin);
        evidence.Reset(40); evidence.Append(InputEvidenceOrigin::DirectKeyboard, std::u16string_view{u"\xD83D", 1}, 41);
        evidence.Append(InputEvidenceOrigin::DirectKeyboard, std::u16string_view{u"\xDE42", 1}, 42); evidence.Submit(43);
        Check(evidence.Match(scope, "unicode", 1, true, true, u"🙂", 44) == InputEvidenceResult::VerifiedDirectOrigin);
        evidence.Reset(50); evidence.Append(InputEvidenceOrigin::DirectKeyboard, u"ttl", 51); evidence.Submit(52);
        Check(evidence.Match(scope, "expired", 1, true, true, u"ttl", 10053) == InputEvidenceResult::Unknown);
        evidence.Reset(11000); evidence.Append(InputEvidenceOrigin::DirectKeyboard, u"off", 11001); evidence.Submit(11002);
        evidence.SetMemoryEnabled(false, 11003); evidence.SetMemoryEnabled(true, 11004);
        Check(evidence.Match(scope, "off", 1, true, true, u"off", 11005) == InputEvidenceResult::Unknown);
        evidence.Append(InputEvidenceOrigin::DirectKeyboard, u"root", 11006); evidence.Submit(11007); evidence.RootExited();
        Check(evidence.Match(scope, "root", 1, true, true, u"root", 11008) == InputEvidenceResult::Unknown);
        auto unmanaged=scope; unmanaged.managed=false; DockInputEvidence disabled{unmanaged}; disabled.SetMemoryEnabled(true, 0);
        disabled.Append(InputEvidenceOrigin::DirectKeyboard,u"no",1);disabled.Submit(2);
        Check(disabled.Match(unmanaged,"no",1,true,true,u"no",3)==InputEvidenceResult::Unknown);
        DockInputEvidence boundaries{scope}; boundaries.SetMemoryEnabled(true, 0);
        uint64_t scopeCase{};
        auto verifyScope = [&](InputEvidenceScope altered)
        {
            boundaries.Reset(0); boundaries.Append(InputEvidenceOrigin::DirectKeyboard,u"bound",1); boundaries.Submit(2);
            Check(boundaries.Match(altered,"wrong-scope",1,true,true,u"bound",3)==InputEvidenceResult::Unknown);
            Check(boundaries.Match(scope,"right-scope"+std::to_string(++scopeCase),1,true,true,u"bound",4)==InputEvidenceResult::VerifiedDirectOrigin);
        };
        other=scope;other.protocol="different";verifyScope(other);
        other=scope;other.workspaceId="different";verifyScope(other);
        other=scope;other.clientId="different";verifyScope(other);
        other=scope;other.appSessionId="different";verifyScope(other);
        other=scope;other.nativeSessionId="different";verifyScope(other);
        other=scope;other.rootPid++;verifyScope(other);
        other=scope;other.rootCreatedAt++;verifyScope(other);
        other=scope;other.generation++;verifyScope(other);
        boundaries.Reset(0);boundaries.Append(InputEvidenceOrigin::DirectKeyboard,u"final",1);boundaries.Submit(2);
        Check(boundaries.Match(scope,"final",1,false,true,u"final",3)==InputEvidenceResult::Unknown);
        Check(boundaries.Match(scope,"final",1,true,false,u"final",4)==InputEvidenceResult::Unknown);
        Check(boundaries.Match(scope,"final",1,true,true,u"final",5)==InputEvidenceResult::VerifiedDirectOrigin);
        boundaries.Reset(0);boundaries.Append(InputEvidenceOrigin::DirectKeyboard,std::u16string(4097,u'x'),1);boundaries.Submit(2);
        Check(boundaries.Match(scope,"limit",1,true,true,u"x",3)==InputEvidenceResult::Unknown);
        boundaries.Reset(0);boundaries.Append(InputEvidenceOrigin::DirectKeyboard,std::u16string_view{u"\xD83D",1},1);boundaries.Submit(2);
        Check(boundaries.Match(scope,"bad-unicode",1,true,true,u"🙂",3)==InputEvidenceResult::Unknown);
        boundaries.Reset(0);boundaries.Append(InputEvidenceOrigin::DirectKeyboard,u"draft-timeout",1);boundaries.Expire(30001);boundaries.Submit(30002);
        Check(boundaries.Match(scope,"timeout",1,true,true,u"draft-timeout",30003)==InputEvidenceResult::Unknown);
        boundaries.Reset(0);
        for(uint64_t i=0;i<5;++i){boundaries.Append(InputEvidenceOrigin::DirectKeyboard,u"capacity",i*2+1);boundaries.Submit(i*2+2);}
        Check(boundaries.Match(scope,"overflow",1,true,true,u"capacity",11)==InputEvidenceResult::Unknown);
        boundaries.RootExited();boundaries.SetMemoryEnabled(true,12);boundaries.Append(InputEvidenceOrigin::DirectKeyboard,u"dead",13);boundaries.Submit(14);
        Check(boundaries.Match(scope,"dead",1,true,true,u"dead",15)==InputEvidenceResult::Unknown);
        std::cout << "InputEvidence synthetic behavior passed\n";
    }
}
#ifdef DOCK_INPUT_EVIDENCE_STANDALONE
int main() { try { Run(); return 0; } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; } }
#else
class DockInputEvidenceTests
{
    TEST_CLASS(DockInputEvidenceTests);
    TEST_METHOD(SyntheticInputEvidence) { Run(); }
};
#endif

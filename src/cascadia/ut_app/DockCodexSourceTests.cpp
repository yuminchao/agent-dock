#include "precomp.h"
#include "DockLegacyTestLaunch.h"
#include "../TerminalApp/DockAdapters/CodexDiscovery.h"
#include "../TerminalApp/DockStructuredCapture.h"
#include <fstream>
#include "../TerminalApp/DockAgentLaunch.h"
using namespace agent_dock;
class DockCodexSourceTests
{
    TEST_CLASS(DockCodexSourceTests);
    // 无恢复 hook 时仅使用宿主既有精确来源，旧 offset 之后的既有正文也不导入。
    // Args: 无。Returns: 原生身份、文件身份和新 EOF 断言。Raises: 测试或文件系统错误。
    TEST_METHOD(KnownResumeUsesCurrentEofAndRejectsForeignCheckpoint)
    {
        const auto root=std::filesystem::temp_directory_path()/(L"known-codex-"+std::to_wstring(GetTickCount64()));std::filesystem::create_directory(root);auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        const std::string native="11111111-2222-4333-8444-555555555555";const auto path=root/(std::wstring{L"rollout-"}+winrt::to_hstring(native).c_str()+L".jsonl"),checkpoint=root/L"cursor.json";
        Json::Value header;header["type"]="session_meta";header["timestamp"]="1970-01-01T00:00:01.600Z";auto& meta=header["payload"];meta["id"]=native;meta["cwd"]=winrt::to_string(root.wstring());meta["cli_version"]="0.157.1";meta["source"]="cli";meta["timestamp"]="1970-01-01T00:00:01.500Z";
        Json::StreamWriterBuilder w;w["indentation"]="";{std::ofstream file{path};file<<Json::writeString(w,header)<<'\n';}DockNativeTranscript writer{checkpoint};writer.Attach(path,native);
        Json::Value row;row["type"]="response_item";row["timestamp"]="1970-01-01T00:00:02.500Z";row["ordinal"]=Json::UInt64{1};row["metadata"]["user_input_order"]=Json::UInt64{1};row["payload"]["type"]="message";row["payload"]["role"]="user";row["payload"]["id"]="old-message";Json::Value block;block["type"]="input_text";block["text"]="OLD_BODY_MUST_NOT_IMPORT";row["payload"]["content"].append(block);
        {std::ofstream file{path,std::ios::app};file<<Json::writeString(w,row)<<'\n';}
        unsigned writes{};auto history=[&](const std::string& method,Json::Value params){Json::Value result;if(method=="capture_session")result["result"]["ticket"]="ticket";if(method=="release_capture")result["result"]["released"]=true;if(method=="ingest_captured"){++writes;VERIFY_IS_TRUE(params["event"]["text"]=="NEW_BODY");result["result"]["outcome"]="Saved";result["result"]["source_ref"]["message_row_id"]=Json::Int64{1};}return HistoryHostResult{HistoryHostError::None,result,{}};};
        EventBindings binding{"w","c","s","p",native};DockStructuredCapture capture{binding,AgentKind::Codex,root.wstring(),{},{},2000,{},{},checkpoint,history};capture.UseRootProcess(GetCurrentProcess());VERIFY_IS_TRUE(capture.RestoreKnownResume());capture.Poll();VERIFY_ARE_EQUAL(0u,writes);
        row["payload"]["id"]="new-message";row["payload"]["content"][0]["text"]="NEW_BODY";row["ordinal"]=Json::UInt64{2};row["metadata"]["user_input_order"]=Json::UInt64{2};{std::ofstream file{path,std::ios::app};file<<Json::writeString(w,row)<<'\n';}capture.Poll();VERIFY_ARE_EQUAL(1u,writes);
        binding.nativeSessionId="other";DockStructuredCapture foreign{binding,AgentKind::Codex,root.wstring(),{},{},2000,{},{},checkpoint,history};foreign.UseRootProcess(GetCurrentProcess());VERIFY_IS_FALSE(foreign.RestoreKnownResume());
        Json::Value bad;{std::ifstream file{checkpoint};file>>bad;}bad["file_identity"]="not-the-original-file";const auto badCheckpoint=root/L"bad.json";{std::ofstream file{badCheckpoint};file<<Json::writeString(w,bad);}binding.nativeSessionId=native;DockStructuredCapture replaced{binding,AgentKind::Codex,root.wstring(),{},{},2000,{},{},badCheckpoint,history};replaced.UseRootProcess(GetCurrentProcess());VERIFY_IS_FALSE(replaced.RestoreKnownResume());VERIFY_ARE_EQUAL(1u,writes);
    }
    // 文件头的 scope/version/时间必须逐项匹配，MCP 自报不能替代这些证据。
    // Args: 无。Returns: 固定时间断言。Raises: 测试断言失败。
    TEST_METHOD(DiscoveryRequiresFreshExactMetadata)
    {
        Json::Value header;header["type"]="session_meta";header["timestamp"]="1970-01-01T00:00:01.600Z";
        auto& meta=header["payload"];meta["id"]="native";meta["cwd"]="C:/fixture";meta["cli_version"]="0.157.1";meta["source"]="cli";meta["timestamp"]="1970-01-01T00:00:01.500Z";
        VERIFY_IS_TRUE(CodexDiscoveryMatches(header,"native",L"C:\\fixture",1000,2000));
        VERIFY_IS_TRUE(CodexDiscoveryMatches(header,"native",LR"(\\?\c:\fixture\)",1000,2000));
        VERIFY_IS_TRUE(CodexProjectPathMatches(LR"(\\?\UNC\server\share\work)",LR"(\\SERVER\share\work)"));
        VERIFY_IS_FALSE(CodexDiscoveryMatches(header,"other-root",L"C:\\fixture",1000,2000));
        VERIFY_IS_FALSE(CodexDiscoveryMatches(header,"native",L"C:\\other",1000,2000));
        VERIFY_IS_FALSE(CodexDiscoveryMatches(header,"native",L"C:\\fixture",1501,2000));
        VERIFY_IS_FALSE(CodexDiscoveryMatches(header,"native",L"C:\\fixture",1000,1499));
        meta["source"]="vscode";meta["cli_version"]="0.154.0-alpha.6.2";
        VERIFY_IS_TRUE(CodexDiscoveryMatches(header,"native",L"C:\\fixture",0,2000));
        VERIFY_IS_FALSE(CodexDiscoveryMatches(header,"native",L"C:\\fixture",1000,2000));
        meta["source"]="unknown";VERIFY_IS_FALSE(CodexDiscoveryMatches(header,"native",L"C:\\fixture",0,2000));
        meta["source"]="cli";
        meta["cli_version"]="";VERIFY_IS_FALSE(CodexDiscoveryMatches(header,"native",L"C:\\fixture",0,2000));
        meta["cli_version"]="0.172.0";VERIFY_IS_TRUE(CodexDiscoveryMatches(header,"native",L"C:\\fixture",1000,2000));
    }
    // 恢复仅接受宿主预绑定身份，并以当前 EOF 为前沿，旧文件不能首帧自授恢复权限。
    // Args: 无。Returns: 断言。Raises: 文件系统或测试失败。
    TEST_METHOD(ResumeRequiresPreboundIdentityAndStartsAtEof)
    {
        const auto directory=std::filesystem::temp_directory_path()/(L"codex-resume-"+std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(directory);auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(directory);});
        const std::string native="11111111-2222-4333-8444-555555555555";
        const auto path=directory/(std::wstring{L"rollout-"}+winrt::to_hstring(native).c_str()+L".jsonl");
        Json::Value header;header["type"]="session_meta";header["timestamp"]="1970-01-01T00:00:01.600Z";
        auto& meta=header["payload"];meta["id"]=native;meta["cwd"]=winrt::to_string(directory.wstring());meta["cli_version"]="0.157.1";meta["source"]="cli";meta["timestamp"]="1970-01-01T00:00:01.500Z";
        Json::StreamWriterBuilder w;w["indentation"]="";{std::ofstream file{path};file<<Json::writeString(w,header)<<"\n";}
        Json::Value frame;frame["protocol"]="agent-dock-codex-source-v1";frame["event_id"]="opening";auto& event=frame["event"];event["source_version"]="0.157.1";event["request"]="opening";
        auto& input=event["native_event"];input["hook_event_name"]="SessionStart";input["session_id"]=native;input["cwd"]=meta["cwd"];input["transcript_path"]=winrt::to_string(path.wstring());input["source"]="resume";
        EventBindings binding{"w","c","s","p",native};
        const auto checkpoint=directory/L"cursor.json";
        DockStructuredCapture capture{binding,AgentKind::Codex,directory.wstring(),{},{},2000,{},{},checkpoint};
        VERIFY_IS_FALSE(capture.Receive(frame,GetCurrentProcessId()).isMember("capture_error"));
        Json::Value cursor;{std::ifstream file{checkpoint};file>>cursor;}VERIFY_ARE_EQUAL(std::filesystem::file_size(path),cursor["offset"].asUInt64());
        binding.nativeSessionId.clear();DockStructuredCapture unbound{binding,AgentKind::Codex,directory.wstring(),{},{},2000,{},{},directory/L"other.json"};
        VERIFY_IS_TRUE(unbound.Receive(frame,GetCurrentProcessId()).isMember("capture_error"));
        input["session_id"]="other";VERIFY_IS_TRUE(capture.Receive(frame,GetCurrentProcessId()).isMember("capture_error"));
    }
    // 四个客户端的恢复命令保留精确原生 ID，私有配置不能覆盖原生恢复参数。
    // Args: 无。Returns: 启动契约断言；不启动 CLI。Raises: 文件系统或测试失败。
    TEST_METHOD(PreparePreservesExactResumeIdentityAcrossClients)
    {
        const auto directory=std::filesystem::temp_directory_path()/(L"resume-launch-"+std::to_wstring(GetTickCount64()));std::filesystem::create_directory(directory);
        auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(directory);});
        const Workspace workspace{L"workspace",L"fixture",directory.wstring()};
        int index{};
        for(const auto kind:{AgentKind::Codex,AgentKind::ClaudeCode,AgentKind::OpenCode,AgentKind::Dsh}){
            const std::wstring native=kind==AgentKind::OpenCode?L"ses_e3561b902ffeEYtcsEsl9FHGcE":L"11111111-2222-4333-8444-555555555555";
            Client client{L"client",L"workspace",(directory/L"fixture.exe").wstring(),L"fixture",kind};
            auto runtime=DockLegacyTestLaunch::Prepare(client,workspace,directory,directory/std::to_wstring(++index),{},ResumeRequest{native});
            VERIFY_ARE_EQUAL(native,runtime->nativeSessionId);
            const auto& args=runtime->launch.args;VERIFY_IS_TRUE(std::find(args.begin(),args.end(),native)!=args.end());
            const std::wstring option=kind==AgentKind::Codex?L"resume":kind==AgentKind::OpenCode?L"--session":L"--resume";
            VERIFY_IS_TRUE(std::find(args.begin(),args.end(),option)!=args.end());
            VERIFY_IS_TRUE(std::none_of(args.begin(),args.end(),[](const auto& arg){return arg.find(L"bypass")!=std::wstring::npos||arg.find(L"skip-trust")!=std::wstring::npos;}));
            if(kind==AgentKind::ClaudeCode)VERIFY_IS_TRUE(std::find(args.begin(),args.end(),L"--session-id")==args.end());
        }
    }
};

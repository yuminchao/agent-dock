#include "precomp.h"
#include "../TerminalApp/DockNativeTranscript.h"
#include <fstream>
using namespace agent_dock;
class DockNativeTranscriptTests
{
    TEST_CLASS(DockNativeTranscriptTests);
    // EOF 基线排除旧正文，重复文本保留不同原生记录，未完成行延后到 newline。
    // Args: 无。 Returns: cursor 与身份断言。 Raises: 测试断言或文件系统错误。
    TEST_METHOD(ExplicitFileCursorAndReconnect)
    {
        const auto root=std::filesystem::temp_directory_path()/(L"native-cursor-"+std::to_wstring(GetTickCount64()));
        std::filesystem::create_directory(root);
        auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        const auto file=root/L"native.jsonl", cursor=root/L"cursor.json";
        {std::ofstream stream{file};stream<<R"({"uuid":"old","body":"excluded"})"<<'\n';}
        DockNativeTranscript source{cursor}; source.Attach(file,"native");
        VERIFY_IS_TRUE(source.Read(file).empty());
        {std::ofstream stream{file,std::ios::app};stream<<R"({"uuid":"new-a","body":"same"})"<<'\n'<<R"({"uuid":"new-b","body":"same"})";}
        const auto first=source.Read(file); VERIFY_ARE_EQUAL(size_t{1},first.size()); VERIFY_IS_TRUE(first[0].valid);
        VERIFY_IS_TRUE(first[0].value["uuid"]=="new-a"); source.Commit(first[0]);
        DockNativeTranscript reconnected{cursor}; reconnected.ResumeAttached(file,"native");
        VERIFY_IS_TRUE(reconnected.Read(file).empty());
        {std::ofstream stream{file,std::ios::app};stream<<'\n';}
        const auto second=reconnected.Read(file); VERIFY_ARE_EQUAL(size_t{1},second.size());
        VERIFY_IS_TRUE(second[0].value["uuid"]=="new-b"); reconnected.Commit(second[0]);
        // 普通 resume 重新从接入时 EOF 开始，不把历史 cursor 当默认导入授权。
        DockNativeTranscript resumed{cursor}; resumed.Attach(file,"native"); VERIFY_IS_TRUE(resumed.Read(file).empty());
        VERIFY_THROWS(resumed.Read(root/L"other.jsonl"),std::runtime_error);
        {std::ofstream stream{file,std::ios::trunc};stream<<"{}\n";}
        VERIFY_THROWS(resumed.Read(file),std::runtime_error);
    }
    // 原始 JSON 重复键不丢失校验，绑定后的文件不能被重命名替换为另一个文件。
    // Args: 无。 Returns: 拒绝断言。 Raises: 测试断言或文件系统错误。
    TEST_METHOD(RejectsDuplicateKeysAndReplacement)
    {
        const auto root=std::filesystem::temp_directory_path()/(L"native-replace-"+std::to_wstring(GetTickCount64()));
        std::filesystem::create_directory(root); auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        const auto file=root/L"native.jsonl";
        {std::ofstream stream{file};}
        DockNativeTranscript source{root/L"cursor.json"};source.Attach(file,"native");
        {std::ofstream stream{file,std::ios::app};stream<<R"({"uuid":"one","uuid":"two"})"<<'\n';}
        const auto records=source.Read(file);VERIFY_ARE_EQUAL(size_t{1},records.size());VERIFY_IS_FALSE(records[0].valid);source.Commit(records[0]);
        std::filesystem::rename(file,root/L"old.jsonl");{std::ofstream stream{file};stream<<"{}\n";}
        VERIFY_THROWS(source.Read(file),std::runtime_error);
        VERIFY_THROWS(source.Attach(root/L"other.jsonl","native"),std::runtime_error);
    }
    // 最终文件与父目录链接都拒绝，绝不跟随链接读取目标内容。
    // Args: 无。 Returns: 链接拒绝断言；平台无权限时明确跳过。 Raises: 测试断言或文件系统错误。
    TEST_METHOD(RejectsSourceLinks)
    {
        const auto root=std::filesystem::temp_directory_path()/(L"native-links-"+std::to_wstring(GetTickCount64()));
        std::filesystem::create_directory(root);auto cleanup=wil::scope_exit([&]{std::filesystem::remove_all(root);});
        std::filesystem::create_directory(root/L"real");const auto target=root/L"real/native.jsonl";
        {std::ofstream stream{target};stream<<"{}\n";}
        const auto linked=root/L"native.jsonl";
        if (!CreateSymbolicLinkW(linked.c_str(),target.c_str(),SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE))
        { WEX::Logging::Log::Result(WEX::Logging::TestResults::Skipped,L"当前平台未授予创建测试链接权限");return; }
        DockNativeTranscript fileSource{root/L"file.cursor.json"};VERIFY_THROWS(fileSource.Attach(linked,"native"),std::runtime_error);
        const auto linkDir=root/L"alias";
        VERIFY_IS_TRUE(CreateSymbolicLinkW(linkDir.c_str(),(root/L"real").c_str(),SYMBOLIC_LINK_FLAG_DIRECTORY|SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)!=FALSE);
        DockNativeTranscript dirSource{root/L"dir.cursor.json"};VERIFY_THROWS(dirSource.Attach(linkDir/L"native.jsonl","native"),std::runtime_error);
    }
};

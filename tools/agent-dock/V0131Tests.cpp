#include "../../src/cascadia/TerminalApp/DockSidebarRowKey.h"
#include "../../src/cascadia/TerminalApp/DockLogUpload.h"
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using namespace agent_dock;

static void TestRowSignatures()
{
    ProjectRowSignature p1{ L"ws-1", L"Agent Dock", L"E:\\java\\agent-dock", false, true };
    ProjectRowSignature p2 = p1;
    assert(p1 == p2);
    p2.activeWorkspace = false;
    assert(p1 != p2);

    SessionRowSignature s1{ L"sess-1", L"ag-1", L"修复侧栏卡顿", L"E:\\java\\agent-dock", 1, false, true, true };
    SessionRowSignature s2 = s1;
    assert(s1 == s2);
    s2.name = L"修复侧栏卡顿 v2";
    assert(s1 != s2);

    ExpandButtonSignature e1{ L"ws-1", false, 12 };
    ExpandButtonSignature e2 = e1;
    assert(e1 == e2);
    e2.hiddenCount = 10;
    assert(e1 != e2);
}

static void TestLogUploadHelpers()
{
    assert(BuildLogUploadEndpoint(L"https://ymc.pub:8080/dock") == L"https://ymc.pub:8080/dock/api/agent/logs");
    assert(BuildLogUploadEndpoint(L"https://ymc.pub:8080/dock///") == L"https://ymc.pub:8080/dock/api/agent/logs");
    assert(BuildLogUploadEndpoint(L"wss://ymc.pub:8080/dock?foo=1") == L"https://ymc.pub:8080/dock/api/agent/logs");
    assert(BuildLogUploadEndpoint(L"ws://127.0.0.1:3080/dock/") == L"http://127.0.0.1:3080/dock/api/agent/logs");
    assert(BuildLogUploadEndpoint(L"ftp://invalid") == L"");
    assert(BuildLogUploadEndpoint(L"") == L"");

    assert(NormalizeUploadVersion(L"v0.1.31") == L"v0.1.31");
    assert(NormalizeUploadVersion(L"开发构建（未打包）") == L"dev");
    assert(NormalizeUploadVersion(L"   ") == L"dev");

    assert(PercentEncodeUtf8("NUC-01_test.a~b") == "NUC-01_test.a~b");
    assert(PercentEncodeUtf8("a b") == "a%20b");

    const auto tmpFile = std::filesystem::temp_directory_path() / L"agent_dock_v0131_upload_test.log";
    std::error_code ec;
    std::filesystem::remove(tmpFile, ec);

    // 缺失文件
    const auto missing = ReadLogTailForUpload(tmpFile, 16);
    assert(!missing.ok);

    // 正常小文件
    {
        std::ofstream out{ tmpFile, std::ios::binary };
        out << "0123456789ABCDEF";
    }
    const auto full = ReadLogTailForUpload(tmpFile, 32);
    assert(full.ok);
    assert(!full.truncated);
    assert(full.data == "0123456789ABCDEF");

    // 超过上限截取最新尾部
    const auto tail = ReadLogTailForUpload(tmpFile, 6);
    assert(tail.ok);
    assert(tail.truncated);
    assert(tail.originalBytes == 16);
    assert(tail.data == "ABCDEF");

    std::filesystem::remove(tmpFile, ec);
}

int main()
{
    TestRowSignatures();
    TestLogUploadHelpers();
    std::puts("V0131Tests=PASS");
    return 0;
}

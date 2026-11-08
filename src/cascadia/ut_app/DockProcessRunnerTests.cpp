#include "precomp.h"
#include "../TerminalApp/DockProcessRunner.h"
#include <filesystem>

using namespace WEX::TestExecution;

class DockProcessRunnerTests
{
    TEST_CLASS(DockProcessRunnerTests);

    TEST_METHOD(CaptureExitAndBoundOutput)
    {
        wchar_t system[MAX_PATH]{};
        VERIFY_IS_TRUE(GetSystemDirectoryW(system, ARRAYSIZE(system)) != 0);
        const auto executable = (std::filesystem::path{system} / L"cmd.exe").wstring();
        agent_dock::DockProcessRunner runner;
        const auto success = runner.Run(executable, L"\"" + executable + L"\" /d /s /c \"echo runner-token & echo stderr-token 1>&2\"");
        VERIFY_IS_TRUE(success.started);
        VERIFY_IS_FALSE(success.timedOut || success.truncated);
        VERIFY_ARE_EQUAL(uint32_t{0}, success.error);
        VERIFY_ARE_EQUAL(uint32_t{0}, success.exitCode);
        VERIFY_IS_TRUE(success.output.find("runner-token") != std::string::npos);
        VERIFY_IS_TRUE(success.output.find("stderr-token") != std::string::npos);
        const auto failed = runner.Run(executable, L"\"" + executable + L"\" /d /s /c \"exit /b 7\"");
        VERIFY_IS_TRUE(failed.started);
        VERIFY_ARE_EQUAL(uint32_t{7}, failed.exitCode);
        const auto large = runner.Run(executable, L"\"" + executable + L"\" /d /s /c \"for /L %i in (1,1,10000) do @echo 0123456789abcdef\"");
        VERIFY_IS_TRUE(large.started && large.truncated);
        VERIFY_IS_FALSE(large.timedOut);
        VERIFY_ARE_EQUAL(size_t{65536}, large.output.size());
        VERIFY_ARE_EQUAL(uint32_t{0}, large.exitCode);
    }

    TEST_METHOD(TimeoutAndStartFailure)
    {
        wchar_t system[MAX_PATH]{};
        VERIFY_IS_TRUE(GetSystemDirectoryW(system, ARRAYSIZE(system)) != 0);
        const auto executable = (std::filesystem::path{system} / L"cmd.exe").wstring();
        agent_dock::DockProcessRunner runner;
        const auto startedAt = GetTickCount64();
        const auto slow = runner.Run(executable, L"\"" + executable + L"\" /d /s /c \"ping -n 30 127.0.0.1 >nul\"", 30);
        VERIFY_IS_TRUE(slow.started && slow.timedOut);
        VERIFY_IS_TRUE(GetTickCount64() - startedAt < 5000);
        const auto missing = runner.Run(executable + L".missing", L"missing");
        VERIFY_IS_FALSE(missing.started);
        VERIFY_IS_TRUE(missing.error != 0);
        const auto invalid = runner.Run(executable, L"unused", 0);
        VERIFY_IS_FALSE(invalid.started);
        VERIFY_ARE_EQUAL(uint32_t{ERROR_INVALID_PARAMETER}, invalid.error);
    }
};

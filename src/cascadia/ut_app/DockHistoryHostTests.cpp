#include "precomp.h"
#include "../TerminalApp/DockHistoryHost.h"
#include <filesystem>
#include <thread>
using namespace WEX::TestExecution;
class DockHistoryHostTests
{
    TEST_CLASS(DockHistoryHostTests);
    TEST_METHOD(FragmentedResponseHonorsTotalDeadline)
    {
        const auto name = L"\\\\.\\pipe\\history-deadline-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        wil::unique_handle server{CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr)};
        VERIFY_IS_TRUE(static_cast<bool>(server));
        wil::unique_handle client{CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr)};
        VERIFY_IS_TRUE(static_cast<bool>(client));
        VERIFY_IS_TRUE(ConnectNamedPipe(server.get(), nullptr) || GetLastError() == ERROR_PIPE_CONNECTED);
        std::atomic<bool> done{};
        std::thread fragments([&] {
            char request[1024];
            DWORD n{};
            if (!ReadFile(server.get(), request, sizeof(request), &n, nullptr)) return;
            const std::string response = "{\"request_id\":\"r\",\"result\":{\"enabled\":true}}\n";
            LARGE_INTEGER frequency{};
            QueryPerformanceFrequency(&frequency);
            for (auto c : response)
            {
                if (done || !WriteFile(server.get(), &c, 1, &n, nullptr)) break;
                LARGE_INTEGER start{}, now{};
                QueryPerformanceCounter(&start);
                do { QueryPerformanceCounter(&now); } while (!done && now.QuadPart - start.QuadPart < frequency.QuadPart / 1000);
            }
        });
        agent_dock::DockHistoryHost host;
        host.AttachTestPipe(client.release());
        Json::Value request;
        request["request_id"] = "r";
        request["method"] = "status";
        request["params"] = Json::Value{Json::objectValue};
        const auto start = GetTickCount64();
        const auto response = host.Request(request, 1);
        done = true;
        CancelSynchronousIo(fragments.native_handle());
        fragments.join();
        VERIFY_IS_TRUE(response.error == agent_dock::HistoryHostError::Timeout);
        VERIFY_IS_TRUE(GetTickCount64() - start < 1000);
        VERIFY_IS_FALSE(host.IsRunning());
    }
    TEST_METHOD(RealServiceLifecycle)
    {
        auto root = std::filesystem::current_path();
        while (!std::filesystem::exists(root / L"src/agent-dock/history-service/Cargo.toml") && root != root.parent_path()) root = root.parent_path();
        const auto exe = root / L"src/agent-dock/history-service/target/release/history-service.exe";
        VERIFY_IS_TRUE(std::filesystem::exists(exe), L"BLOCKED: 必须先构建真实 history-service.exe");
        wchar_t temp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, temp);
        const auto directory = std::filesystem::path(temp) / (L"历史 host test " + std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(directory);
        auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(directory); });
        agent_dock::DockHistoryHost host;
        VERIFY_IS_TRUE(host.Start(exe.wstring(), directory.wstring()).ok());
        VERIFY_IS_TRUE(host.IsRunning());
        agent_dock::DockHistoryHost duplicate;
        VERIFY_IS_FALSE(duplicate.Start(exe.wstring(), directory.wstring()).ok());
        VERIFY_IS_TRUE(host.IsRunning());
        auto request = Json::Value{Json::objectValue};
        request["request_id"] = "status-1";
        request["method"] = "status";
        request["params"] = Json::Value{Json::objectValue};
        auto response = host.Request(request);
        VERIFY_IS_TRUE(response.ok());
        VERIFY_IS_TRUE(response.response["result"]["enabled"].isBool());
        Json::Reader parser;
        Json::Value action;
        VERIFY_IS_TRUE(parser.parse(R"({"request_id":"r","method":"register","params":{"workspace_id":"w","workspace_name":"项目","client_id":"c","agent_kind":"test","session_id":"s","session_name":"会话","native_session_id":"n"}})", action));
        VERIFY_IS_TRUE(host.Request(action).response["result"]["registered"].asBool());
        VERIFY_IS_TRUE(parser.parse(R"({"request_id":"i","method":"ingest","params":{"event":{"event_id":"e","workspace_id":"w","client_id":"c","session_id":"s","pane_id":"p","native_session_id":"n","message_id":"m","role":"assistant","revision":1,"operation":"snapshot","text":"native真实历史","content_blocks":[],"occurred_at_ms":100,"is_final":true,"quoted_or_pasted":false}}})", action));
        VERIFY_IS_TRUE(host.Request(action).response["result"]["outcome"] == "Saved");
        VERIFY_IS_TRUE(parser.parse(R"({"request_id":"q","method":"search","params":{"query":"真实历史","offset":0,"limit":10}})", action));
        VERIFY_ARE_EQUAL(Json::ArrayIndex{1}, host.Request(action).response["result"]["hits"].size());
        VERIFY_IS_TRUE(parser.parse(R"({"request_id":"d","method":"delete_session","params":{"session_id":"s"}})", action));
        VERIFY_IS_TRUE(host.Request(action).response["result"]["deleted"].asBool());
        action["method"] = "messages";
        VERIFY_ARE_EQUAL(Json::ArrayIndex{0}, host.Request(action).response["result"]["messages"].size());
        request["method"] = "set_recording";
        request["params"]["enabled"] = false;
        VERIFY_IS_TRUE(host.Request(request).response["result"]["enabled"] == false);
        host.Stop();
        VERIFY_IS_FALSE(host.IsRunning());
        VERIFY_IS_FALSE(host.Request(request).ok());
        VERIFY_IS_FALSE(host.Start((exe.wstring() + L".missing"), directory.wstring()).ok());
        VERIFY_IS_TRUE(host.Start(exe.wstring(), (directory.wstring() + L"\\")).ok());
        std::atomic<bool> entered{};
        std::thread caller([&] {
            entered = true;
            for (unsigned i = 0; i < 50 && host.IsRunning(); ++i) host.Request(request);
        });
        while (!entered) SwitchToThread();
        const auto stoppedAt = GetTickCount64();
        host.Stop();
        caller.join();
        VERIFY_IS_TRUE(GetTickCount64() - stoppedAt < 3000);
        VERIFY_IS_FALSE(host.IsRunning());
    }
};

#include "precomp.h"
#include "../TerminalApp/DockHistoryHost.h"
#include <filesystem>
#include <thread>
using namespace WEX::TestExecution;
class DockHistoryHostTests
{
    TEST_CLASS(DockHistoryHostTests);
    TEST_METHOD(QueryCancellationIsolatedAndLatched)
    {
        auto first = agent_dock::HistoryQueryCancellation::Create();
        auto second = agent_dock::HistoryQueryCancellation::Create();
        VERIFY_IS_TRUE(first && second);
        VERIFY_IS_TRUE(first->EventName() != second->EventName());
        wil::unique_handle observer{OpenEventW(SYNCHRONIZE, FALSE, first->EventName().c_str())};
        VERIFY_IS_TRUE(static_cast<bool>(observer));
        VERIFY_ARE_EQUAL(DWORD{WAIT_TIMEOUT}, WaitForSingleObject(observer.get(), 0));
        first->Cancel(); first->Cancel();
        VERIFY_IS_TRUE(first->IsCancelled());
        VERIFY_ARE_EQUAL(DWORD{WAIT_OBJECT_0}, WaitForSingleObject(observer.get(), 0));
        VERIFY_IS_FALSE(second->IsCancelled());
        second->Complete(); second->Cancel();
        VERIFY_IS_FALSE(second->IsCancelled());
    }
    TEST_METHOD(QueryPreCancelDoesNotRequireService)
    {
        agent_dock::DockHistoryHost host;
        auto token = agent_dock::HistoryQueryCancellation::Create();
        VERIFY_IS_TRUE(static_cast<bool>(token));
        token->Cancel();
        Json::Value request; request["request_id"] = "pre"; request["method"] = "search";
        request["params"] = Json::Value{Json::objectValue};
        VERIFY_IS_TRUE(host.RequestQuery(request, token).error == agent_dock::HistoryHostError::Cancelled);
        request["method"] = "delete_session";
        VERIFY_IS_TRUE(host.RequestQuery(request, token).error == agent_dock::HistoryHostError::InvalidFrame);
    }
    TEST_METHOD(QueryCancellationDrainsAndKeepsNextRequest)
    {
        const auto name = L"\\\\.\\pipe\\history-cancel-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        wil::unique_handle server{CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr)};
        VERIFY_IS_TRUE(static_cast<bool>(server));
        wil::unique_handle client{CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr)};
        VERIFY_IS_TRUE(static_cast<bool>(client));
        VERIFY_IS_TRUE(ConnectNamedPipe(server.get(), nullptr) || GetLastError() == ERROR_PIPE_CONNECTED);
        auto token = agent_dock::HistoryQueryCancellation::Create();
        VERIFY_IS_TRUE(static_cast<bool>(token));
        std::atomic<bool> observed{}, ordinary{};
        std::thread responder([&] {
            const auto read = [&] {
                std::string bytes; char ch{}; DWORD count{};
                while (ReadFile(server.get(), &ch, 1, &count, nullptr) && count && ch != '\n') bytes += ch;
                Json::Value frame; Json::Reader parser; parser.parse(bytes, frame); return frame;
            };
            const auto send = [&](const char* bytes) { DWORD count{}; WriteFile(server.get(), bytes, static_cast<DWORD>(strlen(bytes)), &count, nullptr); };
            const auto frame = read();
            const auto eventName = frame["cancel_event"].asString();
            const std::wstring wide(eventName.begin(), eventName.end());
            wil::unique_handle event{OpenEventW(SYNCHRONIZE, FALSE, wide.c_str())};
            token->Cancel();
            observed = frame["transport_version"] == 1 && frame["body"]["request_id"] == "query" && event && WaitForSingleObject(event.get(), 1000) == WAIT_OBJECT_0;
            send("{\"request_id\":\"query\",\"error\":{\"code\":\"Cancelled\",\"message\":\"cancelled\"}}\n");
            const auto next = read();
            ordinary = next["request_id"] == "next" && !next.isMember("cancel_event") && !next.isMember("body");
            send("{\"request_id\":\"next\",\"result\":{\"enabled\":true}}\n");
        });
        agent_dock::DockHistoryHost host; host.AttachTestPipe(client.release());
        Json::Value request; request["request_id"] = "query"; request["method"] = "search"; request["params"] = Json::Value{Json::objectValue};
        const auto cancelled = host.RequestQuery(request, token);
        const auto running = host.IsRunning();
        token->Cancel();
        request["request_id"] = "next"; request["method"] = "status";
        const auto next = host.Request(request);
        CancelSynchronousIo(responder.native_handle()); responder.join();
        VERIFY_IS_TRUE(observed.load()); VERIFY_IS_TRUE(ordinary.load());
        VERIFY_IS_TRUE(cancelled.ok()); VERIFY_IS_TRUE(cancelled.response["error"]["code"] == "Cancelled");
        VERIFY_IS_TRUE(running); VERIFY_IS_TRUE(next.ok()); VERIFY_IS_TRUE(next.response["result"]["enabled"].asBool());
    }
    TEST_METHOD(RealQueryCancellationProtocol)
    {
        wchar_t executable[32768]{};
        const auto length = GetEnvironmentVariableW(L"AGENT_DOCK_HISTORY_CANCEL_TEST_EXE", executable, ARRAYSIZE(executable));
        VERIFY_IS_TRUE(length && length < ARRAYSIZE(executable), L"必须指定隔离构建的新取消协议服务，禁止使用旧target");
        VERIFY_IS_TRUE(std::filesystem::is_regular_file(executable));
        wchar_t temp[MAX_PATH]{}; GetTempPathW(MAX_PATH, temp);
        const auto directory = std::filesystem::path(temp) / (L"history-cancel-protocol-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(directory);
        auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(directory); });
        agent_dock::DockHistoryHost host;
        VERIFY_IS_TRUE(host.Start(executable, directory.wstring()).ok());
        Json::Value request; request["request_id"] = "cancel-protocol"; request["method"] = "list_sessions"; request["params"] = Json::Value{Json::objectValue};
        const auto result = host.RequestQuery(request, agent_dock::HistoryQueryCancellation::Create());
        VERIFY_IS_TRUE(result.ok()); VERIFY_IS_TRUE(result.response["result"]["sessions"].isArray());
        auto cancelled = agent_dock::HistoryQueryCancellation::Create(); cancelled->Cancel();
        VERIFY_IS_TRUE(host.RequestQuery(request, cancelled).error == agent_dock::HistoryHostError::Cancelled);
        request["request_id"] = "after";
        VERIFY_IS_TRUE(host.RequestQuery(request, agent_dock::HistoryQueryCancellation::Create()).response["result"]["sessions"].isArray());
        VERIFY_IS_TRUE(host.IsRunning()); host.Stop();
    }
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

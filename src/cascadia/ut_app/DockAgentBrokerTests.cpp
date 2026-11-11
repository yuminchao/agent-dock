#include "precomp.h"
#include "../TerminalApp/DockAgentBroker.h"
#include <filesystem>
#include <fstream>
using namespace WEX::TestExecution;
class DockAgentBrokerTests
{
    TEST_CLASS(DockAgentBrokerTests);
    // 启动独立 PowerShell fixture；脚本只访问随机临时目录，不读取用户配置。
    // Args: script/endpoint/output: fixture 路径；child: 是否再创建后代。 Returns: 根进程句柄。 Raises: 无。
    static wil::unique_handle Launch(const std::filesystem::path& script, const std::filesystem::path& endpoint, const std::filesystem::path& output, bool child)
    {
        auto command = L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" + script.wstring() + L"\" -EndpointFile \"" + endpoint.wstring() + L"\" -OutputFile \"" + output.wstring() + L"\"" + (child ? L" -LaunchChild" : L"");
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info)) return {};
        CloseHandle(info.hThread);
        return wil::unique_handle{info.hProcess};
    }
    TEST_METHOD(RealRootAndChildAuthorization)
    {
        auto source = std::filesystem::current_path();
        while (!std::filesystem::exists(source / L"src/agent-dock/memory-service/Cargo.toml") && source != source.parent_path()) source = source.parent_path();
        const auto service = source / L"src/agent-dock/memory-service/target/release";
        VERIFY_IS_TRUE(std::filesystem::exists(service / L"memory-service.exe"));
        wchar_t temp[MAX_PATH]{}; GetTempPathW(MAX_PATH, temp);
        const auto directory = std::filesystem::path(temp) / (L"broker-native-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(directory / L"memory");
        auto cleanup = wil::scope_exit([&] { std::filesystem::remove_all(directory); });
        auto host = std::make_shared<agent_dock::DockMemoryHost>();
        VERIFY_IS_TRUE(host->Start(service.wstring(), (directory / L"memory").wstring()).ok());
        auto user = host->Bind("broker-project", agent_dock::MemoryActor::User).channel;
        VERIFY_IS_TRUE(static_cast<bool>(user));
        const auto fixture = source / L"src/cascadia/ut_app/DockAgentBrokerClient.ps1";
        for (bool child : {false, true})
        {
            Json::Value toggle;
            toggle["id"] = "toggle";
            toggle["method"] = "memory.set_enabled";
            toggle["params"]["enabled"] = !child;
            VERIFY_IS_TRUE(host->Call(user, toggle).response.isMember("result"));
            const auto endpoint = directory / (child ? L"child.pipe" : L"root.pipe");
            const auto output = directory / (child ? L"child.json" : L"root.json");
            auto root = Launch(fixture, endpoint, output, child);
            VERIFY_IS_TRUE(static_cast<bool>(root));
            agent_dock::DockAgentBroker broker;
            VERIFY_IS_TRUE(broker.Start(host, "broker-project", root.get()).ok());
            {
                std::ofstream stream{endpoint};
                const auto name = broker.PipeName();
                stream << winrt::to_string(name);
            }
            VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(root.get(), 20000));
            std::ifstream stream{output};
            const std::string response{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
            Json::Value parsed; Json::Reader reader;
            VERIFY_IS_TRUE(reader.parse(response, parsed));
            if (child) VERIFY_IS_TRUE(parsed["error"]["code"] == "Disabled");
            else VERIFY_IS_TRUE(parsed.isMember("result"));
            // 根已退出，后续连接必须在有界期限内失败；不会结束其他普通终端。
            Sleep(100);
            wil::unique_handle pipe{CreateFileW(broker.PipeName().c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
            VERIFY_IS_TRUE(pipe.get() == INVALID_HANDLE_VALUE);
            broker.Stop();
        }
        // 精确暂停在响应序列化之后、实际发起写入之前，证明 Stop 后不会发旧成功帧。
        {
            Json::Value toggle;
            toggle["id"] = "enabled";
            toggle["method"] = "memory.set_enabled";
            toggle["params"]["enabled"] = true;
            VERIFY_IS_TRUE(host->Call(user, toggle).response.isMember("result"));
            const auto endpoint = directory / L"barrier.pipe";
            const auto output = directory / L"barrier.json";
            auto root = Launch(fixture, endpoint, output, false);
            VERIFY_IS_TRUE(static_cast<bool>(root));
            auto entered = std::make_shared<wil::unique_handle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            auto resume = std::make_shared<wil::unique_handle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            agent_dock::DockAgentBroker broker;
            broker._beforeWriteForTest = [entered, resume] {
                SetEvent(entered->get());
                WaitForSingleObject(resume->get(), 15000);
            };
            VERIFY_IS_TRUE(broker.Start(host, "broker-project", root.get()).ok());
            { std::ofstream stream{endpoint}; const auto name = broker.PipeName(); stream << winrt::to_string(name); }
            VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(entered->get(), 15000));
            const auto before = GetTickCount64();
            broker.Stop();
            VERIFY_IS_TRUE(GetTickCount64() - before < 500);
            SetEvent(resume->get());
            VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(root.get(), 15000));
            std::ifstream stream{output};
            const std::string result{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
            VERIFY_IS_TRUE(result == "DENIED");
        }
        // 测试进程为可信根；另一个独立根的子进程不能冒充已绑定根。
        const auto endpoint = directory / L"sibling.pipe";
        const auto output = directory / L"sibling.json";
        auto unrelatedRoot = Launch(fixture, directory / L"never.pipe", directory / L"never.json", false);
        VERIFY_IS_TRUE(static_cast<bool>(unrelatedRoot));
        agent_dock::DockAgentBroker broker;
        VERIFY_IS_TRUE(broker.Start(host, "broker-project", unrelatedRoot.get()).ok());
        {
            std::ofstream stream{endpoint}; const auto name = broker.PipeName(); stream << winrt::to_string(name);
        }
        auto sibling = Launch(fixture, endpoint, output, false);
        VERIFY_IS_TRUE(static_cast<bool>(sibling));
        VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(sibling.get(), 15000));
        std::ifstream rejected{output};
        const std::string denied{std::istreambuf_iterator<char>{rejected}, std::istreambuf_iterator<char>{}};
        VERIFY_IS_TRUE(denied == "DENIED");
        const auto stoppedAt = GetTickCount64();
        broker.Stop();
        VERIFY_IS_TRUE(GetTickCount64() - stoppedAt < 500);
        VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_TIMEOUT), WaitForSingleObject(unrelatedRoot.get(), 0));
        // fixture 自行按 15 秒 deadline 退出，无需终止普通终端。
        VERIFY_ARE_EQUAL(static_cast<DWORD>(WAIT_OBJECT_0), WaitForSingleObject(unrelatedRoot.get(), 18000));
        host->Stop();
    }
};

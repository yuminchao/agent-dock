#pragma once
#include "DockAgentBroker.h"
#include "DockTypes.h"
#include <filesystem>

namespace agent_dock
{
    class DockCodexChatMemory final
    {
    public:
        using Receipt = std::function<void(const std::wstring&, const std::string&)>;

        // 创建一个仅服务指定工作区和运行代次的记忆桥。
        // Args: host 为记忆宿主，workspace 为已验证项目，bridge 为可信可执行文件，persist 为收据处理。
        // Returns: 记忆桥。Raises: 内存分配失败。
        DockCodexChatMemory(std::shared_ptr<DockMemoryHost> host, std::string workspace, std::filesystem::path bridge,
                            std::function<bool()> enabled, Receipt persist) :
            _host{ std::move(host) }, _workspace{ std::move(workspace) }, _bridge{ std::move(bridge) },
            _enabled{ std::move(enabled) }, _persist{ std::move(persist) } {}

        // 处理专属标准输入输出上收到的宿主请求。
        // Args: driver 为 Windows 宿主持有的进程句柄，request 为驱动发出的请求。
        // Returns: hostReply 的参数。Raises: 内存分配失败。
        Json::Value Reply(HANDLE driver, const Json::Value& request)
        {
            Json::Value response{ Json::objectValue };
            response["id"] = request["id"];
            try
            {
                response["result"] = _call(driver, request["method"].asString(), request["params"]);
            }
            catch (...)
            {
                response["error"] = "ChatHostUnavailable";
            }
            return response;
        }

    private:
        // 等待其他记忆请求释放宿主，超过期限时返回原始忙碌状态。
        // Args: action 执行一次宿主调用，status 读取调用状态。
        // Returns: 宿主结果。Raises: 宿主调用异常。
        template<typename Action, typename Status>
        static auto _retryBusy(Action action, Status status)
        {
            const auto deadline = GetTickCount64() + 500;
            auto result = action();
            while (status(result) == HistoryHostError::Busy && GetTickCount64() < deadline)
            {
                Sleep(10);
                result = action();
            }
            return result;
        }

        // 使用固定项目身份处理记忆端点、摘要与收据。
        // Args: driver 为驱动句柄，method 和 params 为已关联本代次的请求。
        // Returns: 操作应答。Raises: 进程、记忆服务或收据错误。
        Json::Value _call(HANDLE driver, const std::string& method, const Json::Value& params)
        {
            const auto enabled = _enabled();
            if (!enabled) _broker.Stop();
            if (method == "bindProcess")
            {
                Json::Value result{ Json::objectValue };
                auto& config = result["config"]["mcp_servers"]["agent_dock_memory"];
                config["enabled"] = false;
                if (enabled && _host && params["pid"].isUInt() && _bridge.is_absolute() &&
                    _retryBusy([&] { return _broker.StartForChild(_host, _workspace, driver, params["pid"].asUInt()); },
                               [](const HistoryHostResult& reply) { return reply.error; }).ok())
                {
                    config["enabled"] = true;
                    config["command"] = winrt::to_string(_bridge.wstring());
                    auto& args = config["args"];
                    args.append("--pipe");
                    args.append(winrt::to_string(_broker.PipeName()));
                    args.append("--host-pid");
                    args.append(std::to_string(GetCurrentProcessId()));
                }
                return result;
            }
            if (method == "readMemory")
            {
                Json::Value result{ Json::objectValue };
                result["enabled"] = enabled;
                if (enabled)
                {
                    if (!_host) throw std::runtime_error("Memory host unavailable");
                    const auto hostStatus = [](const HistoryHostResult& reply) { return reply.error; };
                    auto bound = _retryBusy([&] { return _host->Bind(_workspace, MemoryActor::Agent); },
                                            [](const auto& result) { return result.result.error; });
                    if (!bound.result.ok() || !bound.channel) throw std::runtime_error("Memory binding unavailable");
                    const auto release = wil::scope_exit([&] { _retryBusy([&] { return _host->Release(bound.channel); }, hostStatus); });
                    Json::Value opening;
                    opening["id"] = "chat-opening";
                    opening["method"] = "memory.opening";
                    opening["params"] = Json::Value{ Json::objectValue };
                    const auto reply = _retryBusy([&] { return _host->Call(bound.channel, opening, 3500); }, hostStatus);
                    if (!reply.ok() || !reply.response["result"].isObject()) throw std::runtime_error("Memory opening unavailable");
                    result["opening"] = reply.response["result"];
                }
                return result;
            }
            if (method == "saveMemory" && params["threadId"].isString() && params["fingerprint"].isString())
            {
                const auto thread = params["threadId"].asString();
                const auto fingerprint = params["fingerprint"].asString();
                if (thread.empty() || thread.size() > 128 || !IsChatMemoryReceipt(fingerprint))
                    throw std::invalid_argument("Invalid memory receipt");
                _persist(winrt::to_hstring(thread).c_str(), fingerprint);
                return {};
            }
            throw std::invalid_argument("Unknown Chat host operation");
        }

        std::shared_ptr<DockMemoryHost> _host;
        std::string _workspace;
        std::filesystem::path _bridge;
        std::function<bool()> _enabled;
        Receipt _persist;
        DockAgentBroker _broker;
    };
}

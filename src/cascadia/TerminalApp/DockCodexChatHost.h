#pragma once
#include "DockCliRuntime.h"
#include "DockCodexChatMemory.h"
#include <deque>
#include <mutex>

namespace agent_dock
{
    class DockCodexChatHost final
    {
    public:
        using Receive = std::function<void(Json::Value)>;

        // 将宿主命令放入当前会话输入队列。
        // Args: command 为 JSON 命令。Returns: 是否成功排队。Raises: JSON 编码或内存分配失败。
        bool Send(const Json::Value& command)
        {
            Json::StreamWriterBuilder writer;
            writer["indentation"] = "";
            writer["emitUTF8"] = true;
            auto frame = Json::writeString(writer, command) + '\n';
            std::lock_guard lock{ _mutex };
            if (_cancel.IsCancelled() || frame.size() > 1048576 - _queuedBytes) return false;
            _queuedBytes += frame.size();
            _pending.push_back(std::move(frame));
            return true;
        }

        // 从后台运行此会话的独立 Codex 驱动，直到停止或进程退出。
        // Args: root 为可信发行目录，workspace 为可信项目目录，memory 为本代记忆宿主，receive 处理聊天事件。
        // Returns: 驱动退出状态。Raises: 内存分配或宿主回调失败。
        CliProcessReply Run(const std::wstring& root, const std::wstring& workspace,
                            DockCodexChatMemory& memory, const Receive& receive)
        {
            CliProcessRequest process{ root + L"/runtime/node/node.exe", root + L"/cli-runtime/codex-chat-driver.mjs", workspace };
            process.nextInput = [this]() -> std::optional<std::string> {
                if (_cancel.IsCancelled()) return std::nullopt;
                std::lock_guard lock{ _mutex };
                if (_pending.empty()) return std::string{};
                auto frame = std::move(_pending.front());
                _pending.pop_front();
                _queuedBytes -= frame.size();
                return frame;
            };
            process.onOutput = [&](HANDLE driver, std::string_view frame) {
                Json::CharReaderBuilder builder;
                builder["rejectDupKeys"] = true;
                builder["failIfExtra"] = true;
                builder["allowComments"] = false;
                const auto reader = std::unique_ptr<Json::CharReader>{ builder.newCharReader() };
                Json::Value message;
                std::string errors;
                if (!reader->parse(frame.data(), frame.data() + frame.size(), &message, &errors) || !message.isObject())
                    throw std::runtime_error("Invalid Codex Chat driver response");
                if (message["event"] == "hostRequest")
                {
                    Json::Value reply{ Json::objectValue };
                    // 驱动保留负数请求 ID 对应宿主应答。
                    const auto& payload = message["payload"];
                    if (!payload["id"].isInt() || payload["id"].asInt() <= 0)
                        throw std::runtime_error("Invalid Codex Chat host request ID");
                    reply["id"] = -payload["id"].asInt();
                    reply["method"] = "hostReply";
                    reply["params"] = memory.Reply(driver, payload);
                    if (!Send(reply)) throw std::runtime_error("Codex Chat command queue unavailable");
                }
                else if (!message["id"].isInt64() || message["id"].asInt64() >= 0)
                {
                    receive(std::move(message));
                }
            };
            const auto stopped = wil::scope_exit([this] { Stop(); });
            return RunCliProcess(process, _cancel);
        }

        // 通知后台进程停止接受新命令并终止会话。
        // Args: 无。Returns: 无。Raises: 无。
        void Stop() const noexcept { _cancel.Cancel(); }

    private:
        CancelToken _cancel;
        std::mutex _mutex;
        std::deque<std::string> _pending;
        size_t _queuedBytes{};
    };
}

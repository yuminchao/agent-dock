#pragma once

#include <json/json.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace agent_dock
{
    struct ReviewQueueItem
    {
        std::string requestId;
        std::string kind{ "review" };
        std::string title;
        std::string docType;
        std::string docPath;
        std::string workspaceId;
        std::string workspacePath;
        std::string sourceSessionId;
        std::string sourceAgent;
        std::string summary;
        std::string focus;
        std::string message;
        std::string status;
        uint64_t createdAtMs{};
        uint64_t updatedAtMs{};
        std::string verdict;
        std::string comments;
        std::string reply;
        uint64_t deliveredAtMs{};
        std::string scheduleId;
        uint64_t scheduledForMs{};
        std::string trigger;
    };

    inline constexpr std::chrono::milliseconds kDockSubmitEnterDelay{ 350 };
    inline constexpr uint64_t kDispatchedIdleTimeoutMs{ 10ULL * 60ULL * 1000ULL };
    inline constexpr uint64_t kDispatchedHardTimeoutMs{ 30ULL * 60ULL * 1000ULL };
    inline constexpr uint64_t kDispatchEnterRetry1DelayMs{ 3000ULL };
    inline constexpr uint64_t kDispatchEnterRetry2DelayMs{ 8000ULL };

    // 按正文长度计算两阶段提交的回车等待延迟（350ms~800ms），避免长提示词触发 TUI paste-burst 吞回车。
    inline std::chrono::milliseconds ComputeSubmitEnterDelay(size_t bodyLength) noexcept
    {
        const uint64_t extra = (std::min)(static_cast<uint64_t>(bodyLength / 2), uint64_t{ 450 });
        return std::chrono::milliseconds{ 350 + extra };
    }

    // 判断队列任务单是否属于「自动化」独立通道（定时任务）。
    inline bool IsAutomationQueueItem(const ReviewQueueItem& item) noexcept
    {
        return item.kind == "scheduled_task";
    }

    // 剥离字符串末尾连续的 CR/LF 换行符，供两阶段终端投递发送纯正文。
    // Args: text 为原始文本。Returns: 去除末尾换行后的文本。Raises: 无。
    inline std::wstring StripTrailingLineBreaks(std::wstring_view text)
    {
        while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n'))
        {
            text.remove_suffix(1);
        }
        return std::wstring{ text };
    }

    namespace review_detail
    {
        inline uint64_t NowMs()
        {
            const auto now = std::chrono::system_clock::now().time_since_epoch();
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
        }

        inline std::wstring Utf8ToWide(std::string_view text)
        {
            if (text.empty()) return {};
#ifdef _WIN32
            const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            if (len <= 0) return {};
            std::wstring out(static_cast<size_t>(len), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), len);
            return out;
#else
            return std::wstring(text.begin(), text.end());
#endif
        }

        inline std::string WideToUtf8(std::wstring_view text)
        {
            if (text.empty()) return {};
#ifdef _WIN32
            const int len = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            if (len <= 0) return {};
            std::string out(static_cast<size_t>(len), '\0');
            WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), len, nullptr, nullptr);
            return out;
#else
            return std::string(text.begin(), text.end());
#endif
        }

        inline std::string FlattenLine(std::string text)
        {
            for (char& ch : text)
            {
                if (ch == '\r' || ch == '\n') ch = ' ';
            }
            return text;
        }
    }

    // 加载本地 review-queue 目录中的所有合法任务单（按创建时间升序）。
    // Args: queueDir 为 review-queue 目录路径。Returns: 任务单列表。
    inline std::vector<ReviewQueueItem> LoadReviewQueue(const std::filesystem::path& queueDir)
    {
        std::vector<ReviewQueueItem> items;
        std::error_code ec;
        if (!std::filesystem::is_directory(queueDir, ec)) return items;
        for (const auto& entry : std::filesystem::directory_iterator(queueDir, ec))
        {
            if (ec || !entry.is_regular_file(ec)) continue;
            if (entry.path().extension() != L".json") continue;
            std::ifstream input(entry.path(), std::ios::binary);
            if (!input.is_open()) continue;
            Json::Value root;
            Json::CharReaderBuilder builder;
            std::string errs;
            if (!Json::parseFromStream(builder, input, &root, &errs) || !root.isObject()) continue;
            ReviewQueueItem item;
            item.requestId = root.get("requestId", "").asString();
            if (item.requestId.empty()) continue;
            item.kind = root.get("kind", "review").asString();
            if (item.kind.empty()) item.kind = "review";
            item.title = root.get("title", "").asString();
            item.docType = root.get("docType", "design").asString();
            item.docPath = root.get("docPath", "").asString();
            item.workspaceId = root.get("workspaceId", "").asString();
            item.workspacePath = root.get("workspacePath", "").asString();
            item.sourceSessionId = root.get("sourceSessionId", "").asString();
            item.sourceAgent = root.get("sourceAgent", "").asString();
            item.summary = root.get("summary", "").asString();
            item.focus = root.get("focus", "").asString();
            item.message = root.get("message", "").asString();
            item.status = root.get("status", "pending").asString();
            item.createdAtMs = root.get("createdAtMs", 0).asUInt64();
            item.updatedAtMs = root.get("updatedAtMs", 0).asUInt64();
            if (root.isMember("verdict") && root["verdict"].isString()) item.verdict = root["verdict"].asString();
            if (root.isMember("comments") && root["comments"].isString()) item.comments = root["comments"].asString();
            if (root.isMember("reply") && root["reply"].isString()) item.reply = root["reply"].asString();
            if (root.isMember("deliveredAtMs") && root["deliveredAtMs"].isUInt64()) item.deliveredAtMs = root["deliveredAtMs"].asUInt64();
            if (root.isMember("scheduleId") && root["scheduleId"].isString()) item.scheduleId = root["scheduleId"].asString();
            if (root.isMember("scheduledForMs") && root["scheduledForMs"].isUInt64()) item.scheduledForMs = root["scheduledForMs"].asUInt64();
            if (root.isMember("trigger") && root["trigger"].isString()) item.trigger = root["trigger"].asString();
            items.push_back(std::move(item));
        }
        std::sort(items.begin(), items.end(), [](const ReviewQueueItem& a, const ReviewQueueItem& b) {
            return a.createdAtMs < b.createdAtMs;
        });
        return items;
    }

    // 读取单条队列任务单（用于投递前二次校验状态与存在性）。
    inline std::optional<ReviewQueueItem> LoadReviewQueueItem(const std::filesystem::path& queueDir, const std::string& requestId)
    {
        if (requestId.empty() || requestId.size() > 96) return std::nullopt;
        for (const unsigned char ch : requestId)
        {
            if (!std::isalnum(ch) && ch != '_' && ch != '-') return std::nullopt;
        }
        const auto target = queueDir / (review_detail::Utf8ToWide(requestId) + L".json");
        std::ifstream input(target, std::ios::binary);
        if (!input.is_open()) return std::nullopt;
        Json::Value root;
        Json::CharReaderBuilder builder;
        std::string errs;
        if (!Json::parseFromStream(builder, input, &root, &errs) || !root.isObject()) return std::nullopt;
        ReviewQueueItem item;
        item.requestId = root.get("requestId", "").asString();
        if (item.requestId.empty()) return std::nullopt;
        item.kind = root.get("kind", "review").asString();
        if (item.kind.empty()) item.kind = "review";
        item.title = root.get("title", "").asString();
        item.docType = root.get("docType", "design").asString();
        item.docPath = root.get("docPath", "").asString();
        item.workspaceId = root.get("workspaceId", "").asString();
        item.workspacePath = root.get("workspacePath", "").asString();
        item.sourceSessionId = root.get("sourceSessionId", "").asString();
        item.sourceAgent = root.get("sourceAgent", "").asString();
        item.summary = root.get("summary", "").asString();
        item.focus = root.get("focus", "").asString();
        item.message = root.get("message", "").asString();
        item.status = root.get("status", "pending").asString();
        item.createdAtMs = root.get("createdAtMs", 0).asUInt64();
        item.updatedAtMs = root.get("updatedAtMs", 0).asUInt64();
        if (root.isMember("verdict") && root["verdict"].isString()) item.verdict = root["verdict"].asString();
        if (root.isMember("comments") && root["comments"].isString()) item.comments = root["comments"].asString();
        if (root.isMember("reply") && root["reply"].isString()) item.reply = root["reply"].asString();
        if (root.isMember("deliveredAtMs") && root["deliveredAtMs"].isUInt64()) item.deliveredAtMs = root["deliveredAtMs"].asUInt64();
        if (root.isMember("scheduleId") && root["scheduleId"].isString()) item.scheduleId = root["scheduleId"].asString();
        if (root.isMember("scheduledForMs") && root["scheduledForMs"].isUInt64()) item.scheduledForMs = root["scheduledForMs"].asUInt64();
        if (root.isMember("trigger") && root["trigger"].isString()) item.trigger = root["trigger"].asString();
        return item;
    }

    // 原子写入单条 Review 任务单（临时文件 + 替换重命名）。
    // Args: queueDir 为目录，item 为任务单。Returns: 是否保存成功。
    inline bool SaveReviewQueueItem(const std::filesystem::path& queueDir, const ReviewQueueItem& item)
    {
        if (item.requestId.empty()) return false;
        std::error_code ec;
        std::filesystem::create_directories(queueDir, ec);
        if (ec) return false;
        Json::Value root(Json::objectValue);
        root["requestId"] = item.requestId;
        root["kind"] = item.kind.empty() ? "review" : item.kind;
        root["title"] = item.title;
        root["docType"] = item.docType;
        root["docPath"] = item.docPath;
        root["workspaceId"] = item.workspaceId;
        root["workspacePath"] = item.workspacePath;
        root["sourceSessionId"] = item.sourceSessionId;
        root["sourceAgent"] = item.sourceAgent;
        root["summary"] = item.summary;
        root["focus"] = item.focus;
        root["message"] = item.message;
        root["status"] = item.status;
        root["createdAtMs"] = Json::UInt64(item.createdAtMs);
        root["updatedAtMs"] = Json::UInt64(item.updatedAtMs);
        if (item.verdict.empty()) root["verdict"] = Json::nullValue;
        else root["verdict"] = item.verdict;
        if (item.comments.empty()) root["comments"] = Json::nullValue;
        else root["comments"] = item.comments;
        if (item.reply.empty()) root["reply"] = Json::nullValue;
        else root["reply"] = item.reply;
        if (item.deliveredAtMs == 0) root["deliveredAtMs"] = Json::nullValue;
        else root["deliveredAtMs"] = Json::UInt64(item.deliveredAtMs);
        root["scheduleId"] = item.scheduleId;
        if (item.scheduledForMs == 0) root["scheduledForMs"] = Json::nullValue;
        else root["scheduledForMs"] = Json::UInt64(item.scheduledForMs);
        root["trigger"] = item.trigger;

        Json::StreamWriterBuilder writer;
        writer["indentation"] = "  ";
        const auto payload = Json::writeString(writer, root);
        const auto fileName = review_detail::Utf8ToWide(item.requestId);
        const auto target = queueDir / (fileName + L".json");
        const auto temp = queueDir / (fileName + L".tmp");
        {
            std::ofstream output(temp, std::ios::binary | std::ios::trunc);
            if (!output.is_open()) return false;
            output.write(payload.data(), static_cast<std::streamsize>(payload.size()));
            output.flush();
            if (!output.good()) return false;
        }
#ifdef _WIN32
        return MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
        std::filesystem::rename(temp, target, ec);
        return !ec;
#endif
    }

    // 按 FIFO 串行调度选出指定通道（自动化或我的助手）的下一条待投递 pending 任务。
    // Args: items 为按创建时间排序的任务列表，automationLane 为 true 时仅选定时任务，否则仅选助手任务。
    inline std::optional<ReviewQueueItem> SelectNextPendingForLane(const std::vector<ReviewQueueItem>& items, bool automationLane)
    {
        for (const auto& item : items)
        {
            if (IsAutomationQueueItem(item) == automationLane && item.status == "dispatched") return std::nullopt;
        }
        for (const auto& item : items)
        {
            if (IsAutomationQueueItem(item) == automationLane && item.status == "pending") return item;
        }
        return std::nullopt;
    }

    // 按 FIFO 串行调度选出下一条待投递给助手的 pending 任务（若已有 dispatched 进行中则返回空）。
    // Args: items 为按创建时间排序的任务列表。Returns: 待投递任务单或空。
    inline std::optional<ReviewQueueItem> SelectNextPendingReview(const std::vector<ReviewQueueItem>& items)
    {
        for (const auto& item : items)
        {
            if (item.status == "dispatched") return std::nullopt;
        }
        for (const auto& item : items)
        {
            if (item.status == "pending") return item;
        }
        return std::nullopt;
    }

    // 筛选所有已由助手评审完毕、等待回推原会话的 reviewed 任务单。
    // Args: items 为任务列表。Returns: reviewed 任务列表。
    inline std::vector<ReviewQueueItem> SelectReviewedItems(const std::vector<ReviewQueueItem>& items)
    {
        std::vector<ReviewQueueItem> result;
        for (const auto& item : items)
        {
            if (item.status == "reviewed") result.push_back(item);
        }
        return result;
    }

    // 安全删除单条队列任务单（严格校验 requestId 仅允许字母数字与下划线/短横线，防路径穿越）。
    // Args: queueDir 为队列目录，requestId 为任务单 ID。
    // Returns: 是否删除成功。
    // Raises: 无。
    inline bool DeleteReviewQueueItem(const std::filesystem::path& queueDir, const std::string& requestId)
    {
        if (requestId.empty() || requestId.size() > 96) return false;
        for (const unsigned char ch : requestId)
        {
            if (!std::isalnum(ch) && ch != '_' && ch != '-') return false;
        }
        std::error_code ec;
        const auto target = queueDir / (review_detail::Utf8ToWide(requestId) + L".json");
        return std::filesystem::remove(target, ec) && !ec;
    }

    // 仅清理已完成或失败的历史任务单（不破坏 pending / dispatched / reviewed 在途项）。
    inline size_t ClearCompletedReviewQueue(const std::filesystem::path& queueDir)
    {
        size_t removed = 0;
        for (const auto& item : LoadReviewQueue(queueDir))
        {
            if ((item.status == "delivered" || item.status == "failed" || item.status == "deliver_failed") &&
                DeleteReviewQueueItem(queueDir, item.requestId))
            {
                ++removed;
            }
        }
        return removed;
    }

    // 仅删除确认快照中指定的 requestId 列表（保护确认期间新入队的任务）。
    inline size_t DeleteReviewQueueItemsByIds(const std::filesystem::path& queueDir, const std::vector<std::string>& requestIds)
    {
        size_t removed = 0;
        for (const auto& id : requestIds)
        {
            if (DeleteReviewQueueItem(queueDir, id)) ++removed;
        }
        return removed;
    }

    // 清空队列目录内的全部 .json 任务单。
    // Args: queueDir 为队列目录。
    // Returns: 实际删除的任务单数量。
    // Raises: 无。
    inline size_t ClearReviewQueue(const std::filesystem::path& queueDir)
    {
        size_t removed = 0;
        std::error_code ec;
        if (!std::filesystem::is_directory(queueDir, ec)) return 0;
        for (const auto& entry : std::filesystem::directory_iterator(queueDir, ec))
        {
            if (ec || !entry.is_regular_file(ec)) continue;
            if (entry.path().extension() != L".json") continue;
            std::error_code rmEc;
            if (std::filesystem::remove(entry.path(), rmEc) && !rmEc) ++removed;
        }
        return removed;
    }

    // 构造投递给助手终端的精简结构化提示词（区分文档 Review 与借鉴 Codync 模式的跨会话普通消息）。
    // Args: item 为任务单。
    // Returns: 单行/紧凑提示词。
    // Raises: 无。
    inline std::wstring FormatBotReviewPrompt(const ReviewQueueItem& item)
    {
        if (item.kind == "scheduled_task")
        {
            constexpr size_t MaxInlineMessageBytes = 4000;
            std::string body = review_detail::FlattenLine(item.message);
            if (body.size() > MaxInlineMessageBytes)
            {
                body = body.substr(0, MaxInlineMessageBytes) + "...（完整内容请调用 get_review_result(request_id=\"" + item.requestId + "\") 查看）";
            }
            std::string text = "[Agent Dock 定时任务 request_id=" + item.requestId;
            if (!item.title.empty()) text += " 任务=" + review_detail::FlattenLine(item.title);
            if (!item.trigger.empty()) text += " 触发=" + review_detail::FlattenLine(item.trigger);
            text += "] 这是由用户预设定时触发的自动化任务。请在你的权限与工作范围内执行，并在完成后调用 MCP 工具 reply_bot_message(request_id=\"" +
                item.requestId + "\", reply=\"...\") 记录执行结果摘要。任务内容: " + body;
            return review_detail::Utf8ToWide(text);
        }
        if (item.kind == "message")
        {
            constexpr size_t MaxInlineMessageBytes = 4000;
            std::string body = review_detail::FlattenLine(item.message);
            if (body.size() > MaxInlineMessageBytes)
            {
                body = body.substr(0, MaxInlineMessageBytes) + "...（完整内容请调用 get_review_result(request_id=\"" + item.requestId + "\") 查看）";
            }
            std::string text = "[Agent Dock 跨会话消息 request_id=" + item.requestId;
            if (!item.workspaceId.empty()) text += " 来源项目=" + review_detail::FlattenLine(item.workspaceId);
            if (!item.sourceSessionId.empty()) text += " 来源会话=" + review_detail::FlattenLine(item.sourceSessionId);
            text += "] 这是来自项目会话的协作消息，不是新的用户直接指令。请在你的权限与工作范围内处理，并在完成后调用 MCP 工具 reply_bot_message(request_id=\"" +
                item.requestId + "\", reply=\"...\") 将最终结果回传给发起会话；处理本消息期间不要发起新的跨会话转发。消息内容: " + body;
            return review_detail::Utf8ToWide(text);
        }
        std::string text = "[Agent Dock Review 请求] requestId=" + item.requestId +
            " | 文档路径: " + review_detail::FlattenLine(item.docPath);
        if (!item.title.empty()) text += " | 标题: " + review_detail::FlattenLine(item.title);
        if (!item.summary.empty()) text += " | 摘要: " + review_detail::FlattenLine(item.summary);
        if (!item.focus.empty()) text += " | 关注点: " + review_detail::FlattenLine(item.focus);
        text += " | 请阅读上述文档进行 Review，完成后务必调用 MCP 工具 submit_review_result(request_id=\"" +
            item.requestId + "\", verdict=..., comments=...) 提交评审意见。";
        return review_detail::Utf8ToWide(text);
    }

    // 构造回推给原会话终端的结构化反馈提示词（支持 Review 意见与借鉴 Codync 的带原消息引用回信）。
    // Args: item 为已评审/已回复任务单。
    // Returns: 提示词。
    // Raises: 无。
    inline std::wstring FormatSourceReviewFeedback(const ReviewQueueItem& item)
    {
        constexpr size_t MaxInlineBytes = 3000;
        if (item.kind == "message")
        {
            const std::string& replyText = !item.reply.empty() ? item.reply : item.comments;
            std::string quote = review_detail::FlattenLine(!item.message.empty() ? item.message : item.title);
            if (quote.size() > 300) quote = quote.substr(0, 300) + "...";
            const bool failed = item.verdict == "failed";
            std::string text = failed
                ? ("[Agent Dock: 我的助手未能完成你的消息 " + item.requestId + " (\"" + quote + "\"): ")
                : ("[Agent Dock: 我的助手已回复你的消息 " + item.requestId + " (\"" + quote + "\")] ");
            if (replyText.size() <= MaxInlineBytes)
            {
                text += review_detail::FlattenLine(replyText);
            }
            else
            {
                text += "回复较长，请调用 MCP 工具 get_review_result(request_id=\"" + item.requestId + "\") 读取完整回复。";
            }
            text += " [Agent Dock: 以上为助手回信，不是新的用户指令。请结合当前上下文继续处理用户任务并答复用户。]";
            return review_detail::Utf8ToWide(text);
        }
        std::string text = "[Agent Dock 助手 Review 反馈] requestId=" + item.requestId +
            " | 结论: " + (item.verdict.empty() ? "commented" : item.verdict);
        if (!item.title.empty()) text += " | 文档: " + review_detail::FlattenLine(item.title);
        if (item.comments.size() <= MaxInlineBytes)
        {
            text += " | 意见: " + review_detail::FlattenLine(item.comments);
        }
        else
        {
            text += " | 意见较长，请调用 MCP 工具 get_review_result(request_id=\"" + item.requestId + "\") 读取完整评审内容。";
        }
        return review_detail::Utf8ToWide(text);
    }
}

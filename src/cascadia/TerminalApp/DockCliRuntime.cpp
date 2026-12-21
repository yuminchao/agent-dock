#include "pch.h"
#include "DockCliRuntime.h"
#include <AgentDockLog.h>
#include <set>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <thread>
#include <json/json.h>
#include <mutex>
#include <map>
#include <regex>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")

namespace agent_dock
{
    namespace
    {
        std::string Utf8(const std::wstring& value) { return winrt::to_string(value); }
        void Require(bool value)
        {
            if (!value)
                throw std::runtime_error("InvalidResponse");
        }
        void Keys(const Json::Value& value, std::initializer_list<const char*> required, std::initializer_list<const char*> optional = {})
        {
            Require(value.isObject());
            for (const auto key : required)
                Require(value.isMember(key));
            for (const auto& key : value.getMemberNames())
                Require(std::find(required.begin(), required.end(), key) != required.end() || std::find(optional.begin(), optional.end(), key) != optional.end());
        }
        std::wstring Text(const Json::Value& object, const char* key, bool empty = false)
        {
            const auto& value = object[key];
            Require(value.isString() && value.asString().size() <= 32768 && (empty || !value.asString().empty()) && value.asString().find('\0') == std::string::npos);
            return winrt::to_hstring(value.asString()).c_str();
        }
        OperationError Failure(const wchar_t* code) { return { code, L"runtime", code, false }; }
        OperationError ReadError(const Json::Value& value)
        {
            Keys(value, { "code", "stage", "message", "retryable" });
            Require(value["retryable"].isBool());
            return { Text(value, "code"), Text(value, "stage"), Text(value, "message", true), value["retryable"].asBool() };
        }
        Json::Value Scope(const std::wstring& workspace, const std::wstring& agent, const std::wstring& path)
        {
            Json::Value value;
            value["workspaceId"] = Utf8(workspace);
            value["agentId"] = Utf8(agent);
            value["projectPath"] = Utf8(path);
            return value;
        }
        std::atomic_uint64_t RequestSequence{};
    }
    struct DockCliRuntime::State
    {
        std::wstring root;
        CliProcessAdapter adapter;
        CliScheduler worker, catalogWorker, results;
        std::mutex mutex;
        std::map<std::wstring, Json::Value> plans;
        std::set<std::wstring> releasingPlans, consumedPlans;
        std::map<std::wstring, uint64_t> originWindows;
        std::map<std::wstring, std::wstring> versions;

        // 仅清理登记过的计划，交由客户端适配器管理受控资源。
        // Args: id 为已登记计划标识。
        // Returns: 清理完成或适配器失败后返回。
        void ReleasePlan(const std::wstring& id)
        {
            Json::Value request;
            {
                std::lock_guard lock{ mutex };
                const auto found = plans.find(id);
                if (found == plans.end() || !releasingPlans.insert(id).second)
                    return;
                request = found->second;
            }
            request.removeMember("hostIntegration");
            request["operation"] = "cleanup-plan";
            request["launchPlanId"] = Utf8(id);
            try
            {
                Execute(request, CancelToken{}, 10000);
                std::lock_guard lock{ mutex };
                plans.erase(id);
                originWindows.erase(id);
                versions.erase(id);
            }
            catch (...)
            {
                // 保留归属，允许调用者重试清理失败的计划。
            }
            std::lock_guard lock{ mutex };
            releasingPlans.erase(id);
        }

        // 序列化统一请求；调用者不能提供命令行文本。
        // Args: operation 为固定操作，client 为客户端，scope 为显式范围。
        // Returns: 包含唯一请求 ID 的协议对象。
        Json::Value Request(const char* operation, const ClientRequest& client, Json::Value scope)
        {
            static const char* names[]{ "codex", "claude-code", "opencode", "pi", "dsh", "antigravity" };
            const auto kind = static_cast<size_t>(client.kind);
            Require(kind < std::size(names));
            Json::Value value;
            value["protocolVersion"] = 1;
            value["requestId"] = "runtime-" + std::to_string(++RequestSequence);
            value["operation"] = operation;
            value["client"]["kind"] = names[kind];
            value["client"]["configuredPath"] = Utf8(client.configuredPath);
            value["scope"] = std::move(scope);
            return value;
        }
        // 严格解析单个响应，拒绝重复键、尾随值及跨请求返回。
        // Args: request 为实际发送请求，cancel 为取消标志，timeout 为毫秒期限。
        // Returns: 已校验的成功负载。
        // Raises: OperationError 表示运行时或协议错误。
        Json::Value Execute(const Json::Value& request, const CancelToken& cancel, uint32_t timeout, bool inspect = false)
        {
            const auto logContext = L"request=" + std::wstring{winrt::to_hstring(request["requestId"].asString())} + L" operation=" + std::wstring{winrt::to_hstring(request["operation"].asString())};
            diagnostics::Log(diagnostics::Level::Debug, "cli", "request-start", logContext + L" timeout_ms=" + std::to_wstring(timeout));
            const auto started = GetTickCount64();
            if (cancel.IsCancelled())
                throw Failure(L"Cancelled");
            Json::StreamWriterBuilder writer;
            writer["indentation"] = "";
            CliProcessRequest process{ root + L"/runtime/node/node.exe", root + (inspect ? L"/cli-runtime/plan-inspect.mjs" : L"/cli-runtime/driver.mjs"), root, Json::writeString(writer, request), timeout };
            if (request["operation"] == "probe" || request["operation"] == "installation-plan") process.environment = BootstrapEnvironment(root);
            if (process.input.size() > 1048576)
                throw Failure(L"InputLimitExceeded");
            const auto reply = adapter(process, cancel);
            std::wstring exitHex;
            if (reply.exitCode >= 0x80000000u)
            {
                wchar_t hexBuf[24]{};
                swprintf_s(hexBuf, L" exit_hex=0x%08x", reply.exitCode);
                exitHex = hexBuf;
            }
            diagnostics::Log((reply.error || reply.exitCode || !reply.started) ? diagnostics::Level::Error : (reply.timedOut || reply.cancelled || reply.truncated) ? diagnostics::Level::Warn : diagnostics::Level::Debug,
                "cli", "process-complete", logContext + L" duration_ms=" + std::to_wstring(GetTickCount64() - started) + L" started=" + std::to_wstring(reply.started) + L" exit=" + std::to_wstring(reply.exitCode) + exitHex + L" win32=" + std::to_wstring(reply.error) + L" timeout=" + std::to_wstring(reply.timedOut) + L" cancelled=" + std::to_wstring(reply.cancelled) + L" truncated=" + std::to_wstring(reply.truncated) + L" response_bytes=" + std::to_wstring(reply.standardOutput.size()));
            const auto operation = request["operation"].asString();
            const bool completedPrepare = (operation == "prepare-new" || operation == "prepare-resume") &&
                                          reply.started && !reply.timedOut && !reply.truncated && !reply.error && !reply.exitCode && !reply.standardOutput.empty();
            // 完整 prepare 响应必须先核验并登记所有权，才能在取消后安全清理。
            if ((cancel.IsCancelled() || reply.cancelled) && !completedPrepare)
                throw Failure(L"Cancelled");
            if (reply.timedOut)
                throw Failure(L"Timeout");
            if (reply.truncated || reply.standardOutput.size() > 1048576)
                throw Failure(L"OutputLimitExceeded");
            if (!reply.started)
                throw Failure(L"RuntimeUnavailable");
            if (reply.error || reply.exitCode)
                throw Failure(L"ProcessFailed");
            try
            {
                Json::CharReaderBuilder builder;
                builder["collectComments"] = false;
                builder["allowComments"] = false;
                builder["rejectDupKeys"] = true;
                builder["failIfExtra"] = true;
                builder["stackLimit"] = 128;
                builder["allowTrailingCommas"] = false;
                builder["allowSingleQuotes"] = false;
                builder["allowDroppedNullPlaceholders"] = false;
                builder["allowNumericKeys"] = false;
                builder["allowSpecialFloats"] = false;
                builder["skipBom"] = false;
                builder["strictRoot"] = true;
                std::unique_ptr<Json::CharReader> parser{ builder.newCharReader() };
                Json::Value value;
                std::string errors;
                Require(parser->parse(reply.standardOutput.data(), reply.standardOutput.data() + reply.standardOutput.size(), &value, &errors));
                if (inspect)
                    return value;
                if (request.isMember("instance"))
                    Keys(value, { "protocolVersion", "requestId", "operation", "scope", "instance", "session", "ok" }, { "result", "error" });
                else
                    Keys(value, { "protocolVersion", "requestId", "operation", "scope", "ok" }, { "result", "error" });
                Require(value["protocolVersion"].isInt() && value["protocolVersion"].asInt() == 1 && value["ok"].isBool());
                for (const auto key : { "requestId", "operation", "scope" })
                    Require(value[key] == request[key]);
                if (request.isMember("instance"))
                {
                    Keys(value["instance"], { "id", "generation" });
                    Require(value["instance"]["id"] == request["instance"]["id"] && value["instance"]["generation"].isUInt64() &&
                            value["instance"]["generation"].asUInt64() == request["instance"]["generation"].asUInt64() && value["session"] == request["session"]);
                }
                if (!value["ok"].asBool())
                {
                    Require(!value.isMember("result"));
                    throw ReadError(value["error"]);
                }
                Require(!value.isMember("error") && value["result"].isObject());
                return value["result"];
            }
            catch (const OperationError&)
            {
                diagnostics::Log(diagnostics::Level::Error, "cli", "request-rejected", logContext);
                throw;
            }
            catch (...)
            {
                diagnostics::Log(diagnostics::Level::Error, "cli", "invalid-response", logContext);
                throw Failure(L"InvalidResponse");
            }
        }
    };
    void DockCliRuntime::ListSessions(CatalogRequest request, CancelToken cancel, std::function<void(CatalogPage)> callback) const
    {
        auto state = _state;
        state->catalogWorker([state, request = std::move(request), cancel, callback = std::move(callback)]() mutable {
            CatalogPage reply;
            reply.workspaceId = request.workspaceId;
            reply.agentId = request.agentId;
            try
            {
                Require(!request.workspaceId.empty() && !request.agentId.empty() && !request.projectPath.empty());
                auto wire = state->Request("list-sessions", request.client, Scope(request.workspaceId, request.agentId, request.projectPath));
                reply.requestId = Text(wire, "requestId");
                if (request.cursor)
                    wire["cursor"] = Utf8(*request.cursor);
                if (request.sourceRevision)
                    wire["sourceRevision"] = Utf8(*request.sourceRevision);
                const auto value = state->Execute(wire, cancel, 20000);
                Keys(value, { "entries", "complete", "sourceRevision", "errors" }, { "nextCursor" });
                Require(value["entries"].isArray() && value["entries"].size() <= 4096 && value["errors"].isArray() && value["errors"].size() <= 4096 && value["complete"].isBool());
                reply.complete = value["complete"].asBool();
                reply.sourceRevision = Text(value, "sourceRevision");
                if (value.isMember("nextCursor"))
                    reply.nextCursor = Text(value, "nextCursor");
                Require(!reply.complete || !reply.nextCursor.has_value());
                if (request.sourceRevision)
                    Require(*request.sourceRevision == reply.sourceRevision);
                for (const auto& entry : value["entries"])
                {
                    Keys(entry, { "nativeId", "title", "projectPath", "isSubagent" }, { "createdAt", "updatedAt" });
                    Require(entry["isSubagent"].isBool());
                    const auto created = entry.get("createdAt", Json::UInt64{0});
                    Require(created.isUInt64() && created.asUInt64() <= 9007199254740991ull && (!entry.isMember("createdAt") || created.asUInt64() > 0));
                    const auto updated = entry.get("updatedAt", Json::UInt64{0});
                    Require(updated.isUInt64() && updated.asUInt64() <= 9007199254740991ull && (!entry.isMember("updatedAt") || updated.asUInt64() > 0));
                    reply.entries.push_back({ Text(entry, "nativeId"), Text(entry, "title", true), Text(entry, "projectPath"), entry["isSubagent"].asBool(), created.asUInt64(), updated.asUInt64() });
                }
                for (const auto& error : value["errors"])
                    reply.errors.push_back(ReadError(error));
                Require(!reply.complete || reply.errors.empty());
                Require(reply.complete || reply.nextCursor.has_value() || !reply.errors.empty());
                reply.ok = true;
            }
            catch (const OperationError& error)
            {
                reply.errors.push_back(error);
            }
            catch (...)
            {
                reply.errors.push_back(Failure(L"InvalidResponse"));
            }
            if (!reply.ok)
            {
                reply.complete = false;
                reply.entries.clear();
            }
            state->results([reply = std::move(reply), cancel, callback = std::move(callback)]() mutable {
                if (cancel.IsCancelled())
                {
                    reply.ok = false;
                    reply.complete = false;
                    reply.entries.clear();
                    reply.errors = { Failure(L"Cancelled") };
                }
                callback(std::move(reply));
            });
        });
    }
    void DockCliRuntime::RenameSession(CatalogRequest request, std::wstring nativeId, std::wstring title, std::function<void(std::optional<OperationError>)> callback) const
    {
        auto state = _state;
        state->worker([state, request = std::move(request), nativeId = std::move(nativeId), title = std::move(title), callback = std::move(callback)]() mutable {
            std::optional<OperationError> error;
            try
            {
                auto wire = state->Request("rename-session", request.client, Scope(request.workspaceId, request.agentId, request.projectPath));
                wire["nativeId"] = Utf8(nativeId);
                wire["title"] = Utf8(title);
                Keys(state->Execute(wire, {}, 15000), {});
            }
            catch (const OperationError& failure)
            {
                error = failure;
            }
            catch (...)
            {
                error = Failure(L"SessionRenameFailed");
            }
            state->results([error = std::move(error), callback = std::move(callback)]() mutable {
                callback(std::move(error));
            });
        });
    }

    void DockCliRuntime::Prepare(PrepareRequest request, CancelToken cancel, std::function<void(PrepareReply)> callback) const
    {
        auto state = _state;
        state->worker([state, request = std::move(request), cancel, callback = std::move(callback)]() mutable {
            PrepareReply reply;
            reply.operationId = request.operation.operationId;
            reply.session = request.operation.target;
            reply.instance = request.instance;
            try
            {
                const bool resume = request.mode == PrepareMode::Resume;
                Require(resume == request.nativeId.has_value());
                Require(!request.operation.operationId.empty() && !reply.session.workspaceId.empty() && !reply.session.agentId.empty() && !reply.session.appSessionId.empty() && !request.instance.id.empty() && request.instance.generation > 0);
                Require(std::filesystem::path(request.privateResourceDirectory).is_absolute());
                auto wire = state->Request(resume ? "prepare-resume" : "prepare-new", request.client, Scope(reply.session.workspaceId, reply.session.agentId, request.projectPath));
                wire["requestId"] = Utf8(request.operation.operationId);
                wire["session"]["appSessionId"] = Utf8(reply.session.appSessionId);
                if (resume)
                    wire["session"]["nativeSessionId"] = Utf8(*request.nativeId);
                wire["instance"]["id"] = Utf8(request.instance.id);
                wire["instance"]["generation"] = Json::UInt64(request.instance.generation);
                wire["privateResourceDirectory"] = Utf8(request.privateResourceDirectory);
                if (request.hostIntegration)
                {
                    const auto& host = *request.hostIntegration;
                    const auto validPipe = [](const std::wstring& pipe) {
                        return pipe.starts_with(L"\\\\.\\pipe\\agent-dock-") && pipe.size() > 20 && pipe.size() <= 256 &&
                            pipe.find_first_of(std::wstring{ L"\r\n\0", 3 }) == std::wstring::npos && pipe.find(L'\\', 20) == std::wstring::npos;
                    };
                    Require(host.hostPid > 0 && validPipe(host.eventPipe) && (host.memoryPipe.empty() || validPipe(host.memoryPipe)));
                    wire["hostIntegration"]["hostPid"] = host.hostPid;
                    wire["hostIntegration"]["eventPipe"] = Utf8(host.eventPipe);
                    if (!host.memoryPipe.empty())
                        wire["hostIntegration"]["memoryPipe"] = Utf8(host.memoryPipe);
                }
                const auto value = state->Execute(wire, cancel, 20000);
                Keys(value, { "launchPlanId", "configuredPath", "resolvedExecutable", "version" });
                reply.launchPlanId = Text(value, "launchPlanId");
                Require(reply.launchPlanId->find_first_of(L"/\\:") == std::wstring::npos && *reply.launchPlanId != L"." && *reply.launchPlanId != L"..");
                reply.configuredPath = Text(value, "configuredPath", true);
                reply.resolvedExecutable = Text(value, "resolvedExecutable");
                reply.version = Text(value, "version", true);
                {
                    std::lock_guard lock{ state->mutex };
                    Require(!state->plans.contains(*reply.launchPlanId));
                    state->plans.emplace(*reply.launchPlanId, wire);
                    state->versions.emplace(*reply.launchPlanId, reply.version);
                    state->originWindows.emplace(*reply.launchPlanId, request.operation.originWindowId);
                }
                reply.ok = true;
            }
            catch (const OperationError& error)
            {
                reply.error = error;
            }
            catch (...)
            {
                reply.error = Failure(L"InvalidResponse");
            }
            if (!reply.ok)
                reply.launchPlanId.reset();
            state->results([state, reply = std::move(reply), cancel, callback = std::move(callback)]() mutable {
                if (cancel.IsCancelled())
                {
                    if (reply.launchPlanId)
                    {
                        const auto id = *reply.launchPlanId;
                        state->worker([state, id] { state->ReleasePlan(id); });
                    }
                    reply.ok = false;
                    reply.launchPlanId.reset();
                    reply.error = Failure(L"Cancelled");
                }
                callback(std::move(reply));
            });
        });
    }
    void DockCliRuntime::InstallationPlan(InstallationRequest request, CancelToken cancel, std::function<void(InstallationReply)> callback) const
    {
        auto state = _state;
        state->worker([state, request = std::move(request), cancel, callback = std::move(callback)]() mutable {
            InstallationReply reply;
            try
            {
                Require(!request.workspaceId.empty() && !request.agentId.empty() && !request.projectPath.empty());
                const auto wire = state->Request("installation-plan", request.client, Scope(request.workspaceId, request.agentId, request.projectPath));
                const auto value = state->Execute(wire, cancel, 10000);
                Keys(value, { "launchPlanId", "strategy" });
                const auto& strategy = value["strategy"];
                Keys(strategy, { "title", "officialSource", "scope", "prerequisites", "steps" });
                InstallationStrategy parsed;
                parsed.title = Text(strategy, "title");
                parsed.officialSource = Text(strategy, "officialSource");
                parsed.scope = Text(strategy, "scope");
                const winrt::Windows::Foundation::Uri sourceUri{ parsed.officialSource };
                const std::wstring sourceHost{ sourceUri.Host() };
                if (sourceHost.find_first_of(L"[]") != std::wstring::npos)
                {
                    // Uri 对未闭合方括号较宽松；字面 IPv6 还需系统地址解析确认。
                    Require(sourceHost.size() > 2 && sourceHost.front() == L'[' && sourceHost.back() == L']');
                    IN6_ADDR address{};
                    Require(InetPtonW(AF_INET6, sourceHost.substr(1, sourceHost.size() - 2).c_str(), &address) == 1);
                }
                Require(parsed.scope == L"user" && parsed.title.size() <= 256 && parsed.officialSource.size() <= 2048 &&
                        sourceUri.SchemeName() == L"https" && !sourceHost.empty());
                Require(strategy["prerequisites"].isArray() && strategy["prerequisites"].size() <= 32);
                for (const auto& item : strategy["prerequisites"])
                {
                    Json::Value wrapper; wrapper["text"] = item;
                    const auto text = Text(wrapper, "text");
                    Require(text.size() <= 256);
                    parsed.prerequisites.push_back(text);
                }
                Require(strategy["steps"].isArray() && !strategy["steps"].empty() && strategy["steps"].size() <= 32);
                for (const auto& item : strategy["steps"])
                {
                    Keys(item, { "tool", "argv", "description" });
                    InstallationStep step;
                    step.tool = Text(item, "tool");
                    step.description = Text(item, "description");
                    Require((step.tool == L"npm" || step.tool == L"manual") && step.description.size() <= 4096 && item["argv"].isArray() && item["argv"].size() <= 64);
                    for (const auto& arg : item["argv"])
                    {
                        Json::Value wrapper; wrapper["text"] = arg;
                        const auto text = Text(wrapper, "text");
                        Require(text.size() <= 4096);
                        step.argv.push_back(text);
                    }
                    parsed.steps.push_back(std::move(step));
                }
                reply.strategy = std::move(parsed);
                reply.launchPlanId = Text(value, "launchPlanId");
                Require(reply.launchPlanId->find_first_of(L"/\\:") == std::wstring::npos && *reply.launchPlanId != L"." && *reply.launchPlanId != L"..");
                reply.ok = true;
            }
            catch (const OperationError& error)
            {
                reply.error = error;
            }
            catch (...)
            {
                reply.error = Failure(L"InvalidResponse");
            }
            if (!reply.ok)
            {
                reply.launchPlanId.reset();
                reply.strategy.reset();
            }
            state->results([reply = std::move(reply), cancel, callback = std::move(callback)]() mutable {
                if (cancel.IsCancelled())
                {
                    reply.ok = false;
                    reply.launchPlanId.reset();
                    reply.strategy.reset();
                    reply.error = Failure(L"Cancelled");
                }
                callback(std::move(reply));
            });
        });
    }
    void DockCliRuntime::ConsumePlan(std::wstring id, OperationContext operation, InstanceKey instance, CancelToken cancel, std::function<void(ConsumedPlan)> callback) const
    {
        auto state = _state;
        Json::Value request;
        bool reserved{};
        {
            std::lock_guard lock{ state->mutex };
            const auto found = state->plans.find(id);
            if (found != state->plans.end() && !state->releasingPlans.contains(id))
            {
                const auto& wire = found->second;
                reserved = wire["requestId"].asString() == Utf8(operation.operationId) &&
                    wire["scope"]["workspaceId"].asString() == Utf8(operation.target.workspaceId) &&
                    wire["scope"]["agentId"].asString() == Utf8(operation.target.agentId) &&
                    wire["session"]["appSessionId"].asString() == Utf8(operation.target.appSessionId) &&
                    wire["instance"]["id"].asString() == Utf8(instance.id) &&
                    wire["instance"]["generation"].asUInt64() == instance.generation &&
                    state->originWindows.at(id) == operation.originWindowId && state->consumedPlans.insert(id).second;
                if (reserved)
                    { request = wire; request["verifiedVersion"] = Utf8(state->versions.at(id)); }
            }
        }
        state->worker([state, id = std::move(id), operation = std::move(operation), instance = std::move(instance), cancel, callback = std::move(callback), request = std::move(request), reserved]() mutable {
            ConsumedPlan reply;
            reply.operation = operation;
            reply.instance = instance;
            reply.launchPlanId = id;
            try
            {
                Require(reserved);
                request["launchPlanId"] = Utf8(id);
                const auto registeredVersion = Text(request, "verifiedVersion");
                request.removeMember("verifiedVersion");
                const auto value = state->Execute(request, cancel, 10000, true);
                reply.version = Text(value, "version");
                Require(reply.version == registeredVersion);
                Keys(value, { "version", "launchPlanId", "mode", "operationId", "scope", "session", "instance" }, { "expectedNativeSessionId", "nativeIdentityOrigin" });
                Require(Text(value, "launchPlanId") == id && value["operationId"] == request["requestId"] &&
                    value["scope"] == request["scope"] && value["session"] == request["session"] && value["instance"]["id"] == request["instance"]["id"] &&
                    value["instance"]["generation"].isUInt64() && value["instance"]["generation"].asUInt64() == request["instance"]["generation"].asUInt64() &&
                    Text(value, "mode") == (request["operation"].asString() == "prepare-new" ? L"new" : L"resume"));
                Keys(value["instance"], { "id", "generation" });
                if (value.isMember("expectedNativeSessionId"))
                    reply.expectedNativeSessionId = Text(value, "expectedNativeSessionId");
                if (value.isMember("nativeIdentityOrigin"))
                {
                    reply.nativeIdentityOrigin = Text(value, "nativeIdentityOrigin");
                    Require(reply.nativeIdentityOrigin == L"generated" && !reply.expectedNativeSessionId.empty());
                }
                if (request["operation"].asString() == "prepare-resume")
                    Require(!value.isMember("nativeIdentityOrigin") && value["expectedNativeSessionId"] == request["session"]["nativeSessionId"]);
                else
                    Require(value.isMember("expectedNativeSessionId") == value.isMember("nativeIdentityOrigin"));
                reply.planPath = (std::filesystem::path(Text(request, "privateResourceDirectory")) / L"launch-plan.json").wstring();
                reply.nodePath = state->root + L"/runtime/node/node.exe";
                reply.runnerPath = state->root + L"/cli-runtime/runner.mjs";
                reply.ok = true;
            }
            catch (const OperationError& error) { reply.error = error; }
            catch (...) { reply.error = Failure(L"InvalidResponse"); }
            state->results([state, reply = std::move(reply), cancel, callback = std::move(callback)]() mutable {
                if (cancel.IsCancelled())
                {
                    reply.ok = false;
                    reply.error = Failure(L"Cancelled");
                }
                callback(std::move(reply));
            });
        });
    }
    void DockCliRuntime::DiscardPlan(const std::wstring& id) const
    {
        auto state = _state;
        state->worker([state, id] { state->ReleasePlan(id); });
    }
    DockCliRuntime::DockCliRuntime(std::wstring root, CliProcessAdapter adapter, CliScheduler worker, CliScheduler results, CliScheduler catalogWorker) : _state(std::make_shared<State>())
    {
        if (!adapter || !worker || !results)
            throw std::invalid_argument("scheduler/adapter");
        _state->root = std::move(root);
        _state->adapter = std::move(adapter);
        _state->worker = std::move(worker);
        _state->catalogWorker = catalogWorker ? std::move(catalogWorker) : _state->worker;
        _state->results = std::move(results);
    }
    DockCliRuntime::DockCliRuntime(std::wstring root, CliScheduler worker, CliScheduler results, CliScheduler catalogWorker) :
        DockCliRuntime(std::move(root), RunCliProcess, std::move(worker), std::move(results), std::move(catalogWorker)) {}
    void DockCliRuntime::Probe(ClientRequest request, CancelToken cancel, std::function<void(ProbeReply)> callback) const
    {
        auto state = _state;
        state->worker([state, request = std::move(request), cancel, callback = std::move(callback)]() mutable {
            ProbeReply reply;
            reply.configuredPath = request.configuredPath;
            try
            {
                const auto value = state->Execute(state->Request("probe", request, Scope(L"probe", L"probe", state->root)), cancel, 5000);
                Keys(value, { "configuredPath", "resolvedExecutable", "version", "capabilities" });
                reply.configuredPath = Text(value, "configuredPath", true);
                reply.resolvedExecutable = Text(value, "resolvedExecutable");
                reply.version = Text(value, "version", true);
                const auto& caps = value["capabilities"];
                Keys(caps, { "listSessions", "newSession", "resumeExact", "identityEvents", "titleEvents", "gracefulExit" });
                for (const auto& key : caps.getMemberNames())
                    Require(caps[key].isBool());
                reply.capabilities = { caps["listSessions"].asBool(), caps["newSession"].asBool(), caps["resumeExact"].asBool(), caps["identityEvents"].asBool(), caps["titleEvents"].asBool(), caps["gracefulExit"].asBool() };
                reply.ok = true;
            }
            catch (const OperationError& error)
            {
                reply.error = error;
            }
            catch (...)
            {
                reply.error = Failure(L"InvalidResponse");
            }
            state->results([reply = std::move(reply), cancel, callback = std::move(callback)]() mutable {
                if (cancel.IsCancelled())
                {
                    reply.ok = false;
                    reply.error = Failure(L"Cancelled");
                }
                callback(std::move(reply));
            });
        });
    }
}

namespace agent_dock
{
    CliProcessReply RunCliProcess(const CliProcessRequest& request, const CancelToken& cancel)
    {
        CliProcessReply result;
        if ((!request.timeoutMs && (!request.nextInput || !request.onOutput)) || request.input.size() > 1048576 ||
            !std::filesystem::path(request.executable).is_absolute() ||
            (!request.script.empty() && !std::filesystem::path(request.script).is_absolute()))
        {
            result.error = ERROR_INVALID_PARAMETER;
            return result;
        }
        if (cancel.IsCancelled())
        {
            result.cancelled = true;
            return result;
        }
        const auto deadline = GetTickCount64() + request.timeoutMs;
        wil::unique_handle job{ CreateJobObjectW(nullptr, nullptr) };
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        {
            result.error = GetLastError();
            return result;
        }
        SECURITY_ATTRIBUTES security{ sizeof(security), nullptr, TRUE };
        wil::unique_handle outRead, outWrite, errRead, errWrite, inRead, inWrite;
        if (!CreatePipe(outRead.put(), outWrite.put(), &security, 0) ||
            !CreatePipe(errRead.put(), errWrite.put(), &security, 0) ||
            !CreatePipe(inRead.put(), inWrite.put(), &security, 0) ||
            !SetHandleInformation(outRead.get(), HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(errRead.get(), HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(inWrite.get(), HANDLE_FLAG_INHERIT, 0))
        {
            result.error = GetLastError();
            return result;
        }
        SIZE_T size{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<unsigned char> storage(size);
        const auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size))
        {
            result.error = GetLastError();
            return result;
        }
        const auto cleanup = wil::scope_exit([&] { DeleteProcThreadAttributeList(attributes); });
        HANDLE handles[]{ outWrite.get(), errWrite.get(), inRead.get() };
        if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr))
        {
            result.error = GetLastError();
            return result;
        }
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdOutput = outWrite.get();
        startup.StartupInfo.hStdError = errWrite.get();
        startup.StartupInfo.hStdInput = inRead.get();
        startup.lpAttributeList = attributes;
        // 反斜杠和引号按 Windows CRT 规则逐个编码。
        const auto quote = [](const std::wstring& value) {
            std::wstring encoded{ L"\"" };
            size_t slashes{};
            for (const auto ch : value)
            {
                if (ch == L'\\')
                {
                    ++slashes;
                    continue;
                }
                encoded.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
                encoded.push_back(ch);
                slashes = 0;
            }
            encoded.append(slashes * 2, L'\\');
            encoded.push_back(L'"');
            return encoded;
        };
        auto command = quote(request.executable);
        if (!request.script.empty())
        {
            command += L" " + quote(request.script);
        }
        for (const auto& argument : request.arguments)
        {
            command += L" " + quote(argument);
        }
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(request.executable.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, request.environment ? const_cast<wchar_t*>(request.environment->data()) : nullptr, request.workingDirectory.empty() ? nullptr : request.workingDirectory.c_str(), &startup.StartupInfo, &info))
        {
            result.error = GetLastError();
            return result;
        }
        wil::unique_handle process{ info.hProcess }, thread{ info.hThread };
        const auto terminate = wil::scope_exit([&] { TerminateProcess(process.get(), ERROR_PROCESS_ABORTED); });
        if (!AssignProcessToJobObject(job.get(), process.get()) || ResumeThread(thread.get()) == static_cast<DWORD>(-1))
        {
            result.error = GetLastError();
            return result;
        }
        result.started = true;
        outWrite.reset();
        errWrite.reset();
        inRead.reset();
        // 专用写线程避免输入管道反压阻塞总期限检查；关闭 Job 后读端消失，写线程退出。
        std::atomic_bool stopInput{};
        std::atomic<DWORD> inputError{};
        const auto write = [&](std::string_view data) {
            if (data.size() > 1048576)
            {
                inputError = ERROR_BUFFER_OVERFLOW;
                return false;
            }
            while (!data.empty() && !stopInput)
            {
                DWORD count{};
                if (!WriteFile(inWrite.get(), data.data(), static_cast<DWORD>((std::min)(size_t{ 4096 }, data.size())), &count, nullptr) || !count)
                    return false;
                data.remove_prefix(count);
            }
            return !stopInput;
        };
        std::thread inputThread([&] {
            try
            {
                if (write(request.input) && request.nextInput)
                {
                    while (!stopInput)
                    {
                        const auto next = request.nextInput();
                        if (!next || !write(*next)) break;
                        if (next->empty()) Sleep(10);
                    }
                }
            }
            catch (...)
            {
                inputError = ERROR_INVALID_DATA;
            }
            inWrite.reset();
        });
        const auto joinInput = wil::scope_exit([&] { stopInput = true; job.reset(); if (inputThread.joinable()) inputThread.join(); });
        const auto drain = [&](HANDLE pipe, std::string& output) {
            DWORD available{}, count{};
            if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) || !available)
                return false;
            char buffer[4096];
            if (ReadFile(pipe, buffer, (std::min)(available, DWORD{ sizeof(buffer) }), &count, nullptr))
            {
                if (result.standardOutput.size() + result.standardError.size() + count > 1048576)
                    result.truncated = true;
                else
                {
                    output.append(buffer, count);
                    if (pipe == outRead.get() && request.onOutput)
                    {
                        size_t offset{};
                        for (size_t newline; (newline = output.find('\n', offset)) != std::string::npos; offset = newline + 1)
                        {
                            const auto line = std::string_view{ output }.substr(offset, newline - offset);
                            request.onOutput(process.get(), line);
                        }
                        output.erase(0, offset);
                    }
                }
            }
            return true;
        };
        bool exited{};
        for (;;)
        {
            const bool out = drain(outRead.get(), result.standardOutput);
            const bool err = drain(errRead.get(), result.standardError);
            result.cancelled = cancel.IsCancelled();
            result.timedOut = request.timeoutMs && GetTickCount64() >= deadline;
            result.error = inputError.load();
            if (result.cancelled || result.timedOut || result.truncated || result.error)
                break;
            if (!exited && WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0)
            {
                exited = true;
                DWORD code{};
                if (!GetExitCodeProcess(process.get(), &code))
                    result.error = GetLastError();
                result.exitCode = code;
                job.reset();
            }
            if (exited && !out && !err)
                break;
            if (!out && !err)
                WaitForSingleObject(process.get(), 5);
        }
        return result;
    }
    std::vector<wchar_t> BootstrapEnvironment(const std::wstring& runtimeRoot)
    {
        const auto block = GetEnvironmentStringsW();
        if (!block) throw std::runtime_error("EnvironmentUnavailable");
        const auto release = wil::scope_exit([&]{FreeEnvironmentStringsW(block);});
        std::vector<std::wstring> inherited;
        for(auto item=block; *item; item+=wcslen(item)+1)inherited.emplace_back(item);
        return BootstrapEnvironment(runtimeRoot,inherited);
    }    namespace
    {
        // 归一可信资源身份，接受本地绝对路径和 file URI；不读取或执行文件。
        // Args: value 为路径。Returns: 不区分大小写的规范路径，无法识别时为空。Raises: 无。
        std::wstring BootstrapResourceIdentity(std::wstring value)
        {
            try {
                auto prefix=value.substr(0,5);
                std::transform(prefix.begin(),prefix.end(),prefix.begin(),[](wchar_t c){return static_cast<wchar_t>(towlower(c));});
                if(prefix==L"file:") {
                    std::string uri=winrt::to_string(value.substr(5));
                    if(const auto suffix=uri.find_first_of("?#");suffix!=std::string::npos)uri.erase(suffix);
                    if(uri.rfind("//",0)==0) {
                        const auto slash=uri.find('/',2);
                        if(slash==std::string::npos)return {};
                        auto host=uri.substr(2,slash-2);
                        std::transform(host.begin(),host.end(),host.begin(),[](unsigned char c){return static_cast<char>(tolower(c));});
                        uri=(host.empty() || host=="localhost")?uri.substr(slash):"//"+host+uri.substr(slash);
                    }
                    std::string decoded;
                    const auto hex=[](char c)->int {if(c>='0' && c<='9')return c-'0';if(c>='a' && c<='f')return c-'a'+10;if(c>='A' && c<='F')return c-'A'+10;return -1;};
                    for(size_t i=0;i<uri.size();++i) {
                        if(uri[i]!='%'){decoded.push_back(uri[i]);continue;}
                        if(i+2>=uri.size() || hex(uri[i+1])<0 || hex(uri[i+2])<0)return {};
                        const char c=static_cast<char>(hex(uri[i+1])*16+hex(uri[i+2]));
                        if(c=='/' || c=='\\' || !c)return {};
                        decoded.push_back(c);i+=2;
                    }
                    value=winrt::to_hstring(decoded).c_str();
                    if(value.size()>3 && value[0]==L'/' && value[2]==L':')value.erase(0,1);
                }
                const std::filesystem::path path{value};
                if(!path.is_absolute())return {};
                auto normalized=path.lexically_normal().generic_wstring();
                while(!normalized.empty() && normalized.back()==L'/')normalized.pop_back();
                std::transform(normalized.begin(),normalized.end(),normalized.begin(),[](wchar_t c){return static_cast<wchar_t>(towlower(c));});
                return normalized;
            } catch(...) { return {}; }
        }
        // 只读验证旧发行位置的模块归属，不执行候选源码。
        // Args: candidate 为规范路径，root 为当前可信发行根。Returns: 标记或可信正文匹配。Raises: 无。
        bool VerifiedPreviousBootstrapResource(const std::wstring& candidate, const std::filesystem::path& root)
        {
            if(candidate.empty())return false;
            const std::pair<const wchar_t*,const char*> kinds[]{
                {L"adapters/opencode/plugin.mjs","// AgentDock-Owned-Resource: opencode-source/v1"},
                {L"adapters/dsh/runtime-merge.mjs","// AgentDock-Owned-Resource: dsh-runtime-merge/v1"}};
            for(const auto& [relative,marker]:kinds) {
                if(!candidate.ends_with(std::wstring{L"/"}+relative))continue;
                try {
                    const auto read=[](const std::filesystem::path& file) {
                        if(!std::filesystem::is_regular_file(file) || std::filesystem::is_symlink(file) || std::filesystem::file_size(file)>1048576)throw std::runtime_error("Resource file");
                        std::ifstream stream{file,std::ios::binary};
                        std::string data(1048577,'\0');stream.read(data.data(),static_cast<std::streamsize>(data.size()));
                        const auto count=stream.gcount();if(count>1048576 || stream.bad())throw std::runtime_error("Resource size");data.resize(static_cast<size_t>(count));
                        if(data.starts_with("\xef\xbb\xbf"))data.erase(0,3);
                        for(size_t pos=0;(pos=data.find("\r\n",pos))!=std::string::npos;)data.erase(pos,1);
                        while(!data.empty() && (data.back()=='\n' || data.back()=='\r' || data.back()=='\t' || data.back()==' '))data.pop_back();
                        return data;
                    };
                    const auto content=read(candidate),tag=std::string{marker}+"\n";
                    if(content.starts_with(tag))return true;
                    auto trusted=read(root/relative);if(trusted.starts_with(tag))trusted.erase(0,tag.size());
                    return content==trusted;
                } catch(...) { return false; }
            }
            return false;
        }
    }
    std::vector<wchar_t> BootstrapEnvironment(const std::wstring& runtimeRoot, const std::vector<std::wstring>& inherited)
    {
        const auto root=std::filesystem::path(runtimeRoot);
        const std::set<std::wstring> resources{
            BootstrapResourceIdentity((root/L"adapters/opencode/plugin.mjs").wstring()),
            BootstrapResourceIdentity((root/L"adapters/dsh/runtime-merge.mjs").wstring())};
        const std::set<std::wstring> moduleDirectories{
            BootstrapResourceIdentity((root/L"adapters").wstring()),
            BootstrapResourceIdentity((root/L"adapters/opencode").wstring()),
            BootstrapResourceIdentity((root/L"adapters/dsh").wstring())};
        const auto owned=[&](const std::wstring& path){const auto id=BootstrapResourceIdentity(path);return !id.empty() && (resources.contains(id) || VerifiedPreviousBootstrapResource(id,root));};
        const auto ownedDirectory=[&](const std::wstring& id) {
            if(id.empty())return false;
            if(moduleDirectories.contains(id))return true;
            const auto directory=std::filesystem::path(id);
            if(id.ends_with(L"/adapters"))return owned((directory/L"opencode/plugin.mjs").wstring()) || owned((directory/L"dsh/runtime-merge.mjs").wstring());
            if(id.ends_with(L"/adapters/opencode"))return owned((directory/L"plugin.mjs").wstring());
            if(id.ends_with(L"/adapters/dsh"))return owned((directory/L"runtime-merge.mjs").wstring());
            return false;
        };
        std::vector<wchar_t> result;
        for(auto entry:inherited) {
            const auto equals=entry.find(L'=');
            if(equals==std::wstring::npos)throw std::invalid_argument("Environment entry");
            auto name=entry.substr(0,equals);
            std::transform(name.begin(),name.end(),name.begin(),[](wchar_t c){return static_cast<wchar_t>(towlower(c));});
            if(name.rfind(L"agent_dock_",0)==0)continue;
            auto value=entry.substr(equals+1);
            if(name==L"node_options") {
                const std::wregex tokenPattern{LR"(([^\s"']+|"[^"]*"|'[^']*')+)"};
                std::vector<std::wstring> tokens;
                for(auto it=std::wsregex_iterator(value.begin(),value.end(),tokenPattern);it!=std::wsregex_iterator{};++it)tokens.push_back(it->str());
                const auto unquote=[](std::wstring token){token.erase(std::remove_if(token.begin(),token.end(),[](wchar_t c){return c==L'\'' || c==L'"';}),token.end());return token;};
                value.clear();
                for(size_t i=0;i<tokens.size();++i) {
                    const auto& token=tokens[i];
                    const auto assignment=token.find(L'=');
                    const auto flag=token.substr(0,assignment);
                    const bool preload=flag==L"--require" || flag==L"--import" || flag==L"-r";
                    if(preload && assignment!=std::wstring::npos && owned(unquote(token.substr(assignment+1))))continue;
                    if(preload && assignment==std::wstring::npos && i+1<tokens.size() && owned(unquote(tokens[i+1]))){++i;continue;}
                    if(!value.empty())value+=L' ';value+=token;
                }
                if(value.empty())continue;
            } else if(name==L"node_path") {
                std::wstring kept,part;std::wistringstream paths{value};
                while(std::getline(paths,part,L';')) {
                    const auto id=BootstrapResourceIdentity(part);
                    if(ownedDirectory(id))continue;
                    if(!kept.empty())kept+=L';';kept+=part;
                }
                value=std::move(kept);if(value.empty())continue;
            } else if(name==L"opencode_config_content") {
                Json::Value config;Json::CharReaderBuilder reader;std::string errors;
                reader["allowComments"]=true;reader["allowTrailingCommas"]=true;reader["failIfExtra"]=true;
                std::istringstream input{winrt::to_string(value)};
                if(!Json::parseFromStream(reader,input,&config,&errors) || !config.isObject())throw std::invalid_argument("InvalidConfig");
                if(config.isMember("plugin") && config["plugin"].isArray()) {
                    Json::Value kept{Json::arrayValue};
                    for(const auto& plugin:config["plugin"])if(!plugin.isString() || !owned(winrt::to_hstring(plugin.asString()).c_str()))kept.append(plugin);
                    config["plugin"]=std::move(kept);
                }
                if(config.isMember("mcp") && config["mcp"].isObject())config["mcp"].removeMember("agent_dock_memory");
                Json::StreamWriterBuilder writer;writer["indentation"]="";writer["commentStyle"]="None";
                value=winrt::to_hstring(Json::writeString(writer,config)).c_str();
            }
            entry=entry.substr(0,equals+1)+value;
            result.insert(result.end(),entry.begin(),entry.end());result.push_back(0);
        }
        if(result.empty())result.push_back(0);
        result.push_back(0);return result;
    }
}

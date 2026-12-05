#include "pch.h"
#include "DockAgentBootstrap.h"
#include <algorithm>
#include <stdexcept>
#include "DockAgentLaunch.h"
#include <wincrypt.h>
#pragma comment(lib, "crypt32.lib")
namespace agent_dock
{
    struct DockAgentBootstrap::State : std::enable_shared_from_this<State>
    {
        struct Task { BootstrapView view; CancelToken cancel; };
        BootstrapPorts ports;
        std::map<std::wstring, Task> tasks;
        std::map<uint64_t, std::function<void(BootstrapView)>> subscribers;
        uint64_t subscription{};
        bool closed{};
        void Publish(const Task& task)
        {
            const auto view = task.view;
            const auto callbacks = subscribers;
            for (const auto& [_, callback] : callbacks) callback(view);
        }
        Task* Current(const std::wstring& id, uint64_t generation)
        {
            const auto it = tasks.find(id);
            return !closed && it != tasks.end() && it->second.view.generation == generation && !it->second.cancel.IsCancelled() ? &it->second : nullptr;
        }
        // 发起新一代只读探测并拒绝旧结果。Args: task 固定维护来源。Returns: 无。
        void Probe(Task& task)
        {
            task.cancel.Cancel(); task.cancel = {};
            auto& v = task.view;
            ++v.generation; v.phase = BootstrapPhase::Probing; v.installation.reset();
            const auto id = v.id; const auto generation = v.generation;
            const auto weak = weak_from_this();
            Publish(task);
            ports.probe(v, task.cancel, [weak,id,generation](ProbeReply reply) {
                const auto self = weak.lock(); if (!self) return;
                auto current = self->Current(id,generation); if (!current || current->view.phase != BootstrapPhase::Probing) return;
                if (reply.ok && !reply.capabilities.newSession) {
                    reply.ok = false;
                    reply.error = OperationError{L"UnsupportedCapability",L"probe",L"客户端不支持新建会话",false};
                }
                current->view.probe = reply;
                if (reply.ok) {
                    current->view.phase = BootstrapPhase::Ready;
                    if (self->ports.record) self->ports.record(current->view);
                    self->Publish(*current); return;
                }
                current->view.phase = BootstrapPhase::Failed;
                const auto code = reply.error ? reply.error->code : L"ProbeFailed";
                // 只有找不到客户端时才提供安装。
                if (code != L"ClientNotFound") { self->Publish(*current); return; }
                self->ports.plan(current->view,current->cancel,[weak,id,generation](InstallationReply plan) {
                    const auto owner = weak.lock(); if (!owner) return;
                    auto active = owner->Current(id,generation); if (!active || active->view.phase != BootstrapPhase::Failed) return;
                    if (plan.ok && plan.strategy && plan.launchPlanId) {
                        active->view.installation = std::move(plan);
                        active->view.phase = BootstrapPhase::NeedsConfirmation;
                    }
                    owner->Publish(*active);
                });
            });
        }
    };
    DockAgentBootstrap::DockAgentBootstrap(BootstrapPorts ports) : _state(std::make_shared<State>())
    {
        if (!ports.probe || !ports.plan || !ports.install || !ports.sourceExists || !ports.submit) throw std::invalid_argument("Bootstrap ports");
        _state->ports = std::move(ports);
    }
    DockAgentBootstrap::~DockAgentBootstrap()
    {
        _state->closed = true;
        for (auto& [_,task] : _state->tasks) task.cancel.Cancel();
    }
    std::wstring DockAgentBootstrap::BeginAdd(OperationContext source, AgentKind kind, std::wstring path)
    {
        if (source.operationId.empty() || source.target.workspaceId.empty() || !source.target.agentId.empty() || !source.target.appSessionId.empty() || !source.originWindowId || !_state->ports.sourceExists(source)) throw std::invalid_argument("Bootstrap source");
        for (auto& [id,task] : _state->tasks) for (const auto& existing : task.view.sources) if(existing.operation.operationId == source.operationId) {
            if(existing.operation.originWindowId != source.originWindowId || existing.operation.target.workspaceId != source.target.workspaceId || task.view.client.kind != kind || existing.requestedClientPath != path || existing.cancelled)throw std::invalid_argument("Bootstrap source replay");
            if (_state->ports.focus) _state->ports.focus(id);
            return id;
        }
        for (auto& [id,task] : _state->tasks) {
            if (task.view.client.kind != kind || task.view.phase == BootstrapPhase::Cancelled) continue;
            if (std::all_of(task.view.sources.begin(),task.view.sources.end(),[](const auto& s){return s.cancelled || s.submitted;})) continue;
            if (task.view.client.configuredPath != path) throw std::invalid_argument("Bootstrap entry conflict");
            const auto found = std::find_if(task.view.sources.begin(),task.view.sources.end(),[&](const auto& s){return s.operation.operationId == source.operationId;});
            const bool added = found == task.view.sources.end();
            if (added) task.view.sources.push_back({std::move(source),false,false,path});
            else if (found->operation.originWindowId != source.originWindowId || found->operation.target.workspaceId != source.target.workspaceId || found->cancelled) throw std::invalid_argument("Bootstrap source conflict");
            if (_state->ports.focus) _state->ports.focus(id);
            if (added && task.view.phase == BootstrapPhase::Ready) _state->Probe(task);
            _state->Publish(task); return id;
        }
        static std::atomic_uint64_t sequence{};
        const auto id = L"bootstrap-" + std::to_wstring(++sequence);
        auto& task = _state->tasks[id]; task.view.id = id; task.view.client = {kind,std::move(path)};
        task.view.sources.push_back({std::move(source),false,false,task.view.client.configuredPath});
        _state->Probe(task); return id;
    }
    bool DockAgentBootstrap::ConfirmInstall(const std::wstring& id, const std::wstring& hash, uint64_t generation)
    {
        auto task = _state->Current(id,generation);
        if (!task || task->view.phase != BootstrapPhase::NeedsConfirmation || !task->view.installation || task->view.installation->launchPlanId != hash) return false;
        if (std::none_of(task->view.sources.begin(),task->view.sources.end(),[&](const auto& source){return !source.cancelled && !source.submitted && _state->ports.sourceExists(source.operation);})) return false;
        const auto& strategy = *task->view.installation->strategy;
        if (strategy.scope != L"user" || strategy.officialSource.rfind(L"https://",0) != 0 || strategy.steps.size() != 1) return false;
        const auto tool = strategy.steps[0].tool;
        if (tool == L"manual") { task->view.phase = BootstrapPhase::ManualRequired; _state->Publish(*task); return true; }
        if (tool != L"npm") return false;
        task->view.phase = BootstrapPhase::Installing;
        _state->Publish(*task);
        const std::weak_ptr<State> weak = _state;
        _state->ports.install(task->view,task->cancel,[weak,id,generation](BootstrapInstallReply reply) {
            const auto state = weak.lock(); if (!state) return;
            auto current = state->Current(id,generation); if (!current || current->view.phase != BootstrapPhase::Installing) return;
            if (!reply.ok || reply.configuredPath.empty()) {
                current->view.phase = BootstrapPhase::Failed; current->view.probe.error = reply.error;
                state->Publish(*current); return;
            }
            current->view.client.configuredPath = reply.configuredPath;
            state->Probe(*current);
        });
        return true;
    }
    bool DockAgentBootstrap::Reprobe(const std::wstring& id)
    {
        const auto found = _state->tasks.find(id);
        if (found == _state->tasks.end() || found->second.view.phase == BootstrapPhase::Installing || found->second.view.phase == BootstrapPhase::Cancelled) return false;
        _state->Probe(found->second); return true;
    }
    bool DockAgentBootstrap::CompleteAdd(const std::wstring& id, uint64_t generation, const std::wstring& source)
    {
        auto task = _state->Current(id,generation);
        if (!task || task->view.phase != BootstrapPhase::Ready) return false;
        for (auto& item : task->view.sources) if (item.operation.operationId == source) {
            if (item.cancelled || item.submitted || !_state->ports.sourceExists(item.operation)) return false;
            item.submitted = true;
            _state->ports.submit({SessionAction::AddAgent,item.operation,AgentRegistration{task->view.client.kind,task->view.client.configuredPath},{}});
            _state->Publish(*task); return true;
        }
        return false;
    }
    void DockAgentBootstrap::Cancel(const std::wstring& id, const std::wstring& source)
    {
        const auto found = _state->tasks.find(id); if (found == _state->tasks.end()) return;
        auto& task = found->second;
        for (auto& item : task.view.sources) if (item.operation.operationId == source) item.cancelled = true;
        if (std::all_of(task.view.sources.begin(),task.view.sources.end(),[](const auto& s){return s.cancelled || s.submitted;})) {
            task.cancel.Cancel(); ++task.view.generation; task.view.phase = BootstrapPhase::Cancelled;
        }
        _state->Publish(task);
    }
    std::optional<BootstrapView> DockAgentBootstrap::Read(const std::wstring& id) const
    {
        const auto found = _state->tasks.find(id); if (found == _state->tasks.end()) return {};
        return found->second.view;
    }
    std::function<void()> DockAgentBootstrap::Subscribe(std::function<void(BootstrapView)> callback)
    {
        const auto id = ++_state->subscription;
        _state->subscribers[id] = std::move(callback);
        const std::weak_ptr<State> weak = _state;
        return [weak,id] { if (const auto state = weak.lock()) state->subscribers.erase(id); };
    }
    BootstrapExecution PrepareBootstrapExecution(const BootstrapView& view, const std::wstring& root, const std::wstring& parent, const std::wstring& operation, const CancelToken& cancel)
    {
        if(view.purpose!=TerminalPurpose::AgentBootstrap || view.sources.empty() || (operation!=L"probe" && operation!=L"plan" && operation!=L"install") ||
           (operation==L"install" && (view.phase!=BootstrapPhase::Installing || !view.installation || !view.installation->launchPlanId)))throw std::invalid_argument("Bootstrap state");
        BootstrapExecution result;
        result.nodePath=(std::filesystem::path(root)/L"runtime/node/node.exe").wstring();
        result.scriptPath=(std::filesystem::path(root)/L"cli-runtime/bootstrap.mjs").wstring();
        result.runtimeRoot=root; result.environment=BootstrapEnvironment(root);
        if(!std::filesystem::is_regular_file(result.nodePath) || !std::filesystem::is_regular_file(result.scriptPath))throw std::runtime_error("RuntimeResourceMissing");
        GUID guid{}; THROW_IF_FAILED(CoCreateGuid(&guid)); wchar_t name[40]{}; StringFromGUID2(guid,name,40);
        const auto directory=std::filesystem::path(parent)/name;
        if(!directory.is_absolute())throw std::invalid_argument("Bootstrap root");
        std::filesystem::create_directories(parent);
        if(!std::filesystem::create_directory(directory))throw std::runtime_error("Bootstrap collision");
        DockAgentLaunch::ProtectOwnedDirectory(directory);
        result.privateDirectory=directory.wstring(); result.requestFile=(directory/L"bootstrap-request.json").wstring();
        Json::Value request,owner;
        owner["bootstrapId"]=winrt::to_string(view.id); owner["generation"]=Json::UInt64(view.generation);
        owner["ownerWindowId"]=Json::UInt64(view.sources.front().operation.originWindowId);
        owner["sourceOperationId"]=winrt::to_string(view.sources.front().operation.operationId);
        owner["workspaceId"]=winrt::to_string(view.sources.front().operation.target.workspaceId);
        static const char* kinds[]{"codex","claude-code","opencode","pi","dsh","antigravity"};
        const auto kind=static_cast<size_t>(view.client.kind); if(kind>=std::size(kinds))throw std::invalid_argument("Bootstrap kind");
        owner["kind"]=kinds[kind]; request["owner"]=owner;
        request["root"]=winrt::to_string(result.privateDirectory); request["operation"]="prepare";
        request["execution"]["operation"]=winrt::to_string(operation); request["execution"]["configuredPath"]=winrt::to_string(view.client.configuredPath);
        if(operation==L"install")request["installationPlanId"]=winrt::to_string(*view.installation->launchPlanId);
        Json::StreamWriterBuilder writer; writer["indentation"]="";
        result.ownerJson=Json::writeString(writer,owner);
        CliProcessRequest process{result.nodePath,result.scriptPath,root,Json::writeString(writer,request),10000}; process.environment=result.environment;
        const auto prepared=RunCliProcess(process,cancel);
        if(!prepared.started || prepared.exitCode || prepared.error || prepared.timedOut || prepared.cancelled) {
            std::error_code error; std::filesystem::remove(directory,error);
            throw std::runtime_error(cancel.IsCancelled()?"Cancelled":"BootstrapPrepareFailed");
        }
        std::ifstream stream{std::filesystem::path(result.requestFile),std::ios::binary};
        Json::Value wire; stream>>wire;
        if(Json::writeString(writer,wire["owner"])!=result.ownerJson || wire["execution"]!=request["execution"] || wire["root"]!=request["root"] || !wire["installationPlanId"].isString())throw std::runtime_error("Bootstrap owner");
        result.installationPlanId=wire["installationPlanId"].asString();
        result.requestJson=Json::writeString(writer,wire);
        return result;
    }
    std::string ReadBootstrapResult(const BootstrapExecution& execution)
    {
        const auto file=std::filesystem::path(execution.privateDirectory)/L"bootstrap-result.json";
        if(!std::filesystem::is_regular_file(file) || std::filesystem::is_symlink(file) || std::filesystem::file_size(file)>65536)throw std::runtime_error("Bootstrap result");
        std::ifstream stream{file,std::ios::binary};
        Json::Value reply,owner; Json::CharReaderBuilder reader; reader["rejectDupKeys"]=true; reader["failIfExtra"]=true; std::string errors;
        std::istringstream identity{execution.ownerJson};
        if(!Json::parseFromStream(reader,identity,&owner,&errors) || !Json::parseFromStream(reader,stream,&reply,&errors) || reply["owner"]!=owner || reply["installationPlanId"]!=execution.installationPlanId || !reply["ok"].isBool())throw std::runtime_error("Bootstrap owner");
        Json::StreamWriterBuilder writer; writer["indentation"]="";
        return Json::writeString(writer,reply);
    }
    bool CleanupBootstrapExecution(const BootstrapExecution& execution)
    {
        try {
            Json::Value request; std::istringstream stream{execution.requestJson}; stream>>request;
            request["operation"]="cleanup";
            Json::StreamWriterBuilder writer; writer["indentation"]="";
            CliProcessRequest process{execution.nodePath,execution.scriptPath,execution.runtimeRoot,Json::writeString(writer,request),10000}; process.environment=execution.environment;
            // 先由脚本验证 plan/manifest，再清理自有固定文件。
            const auto reply=RunCliProcess(process,{});
            return reply.started && !reply.exitCode && !reply.error && !reply.timedOut;
        } catch(...) { return false; }
    }
    BootstrapInstallReply RunBootstrapInstall(const BootstrapView& view, const std::wstring& root, const std::wstring& parent, const CancelToken& cancel)
    {
        BootstrapInstallReply result;
        try {
            const auto execution=PrepareBootstrapExecution(view,root,parent,L"install",cancel);
            const auto cleanup=wil::scope_exit([&]{CleanupBootstrapExecution(execution);});
            CliProcessRequest request{execution.nodePath,execution.scriptPath,root,execution.requestJson,300000}; request.environment=execution.environment;
            const auto process=RunCliProcess(request,cancel);
            if(cancel.IsCancelled() || process.cancelled)result.error=OperationError{L"Cancelled",L"bootstrap",L"安装取消不回滚已写内容",false};
            else if(process.timedOut)result.error=OperationError{L"Timeout",L"bootstrap",L"Timeout",false};
            else if(!process.started || process.exitCode || process.error || process.truncated)result.error=OperationError{L"InstallerFailed",L"bootstrap",L"InstallerFailed",false};
            else {
                Json::Value reply; std::istringstream stream{ReadBootstrapResult(execution)}; stream>>reply;
                if(reply["ok"].asBool() && reply["configuredPath"].isString()) {
                    result.configuredPath=winrt::to_hstring(reply["configuredPath"].asString()).c_str(); result.ok=!result.configuredPath.empty();
                } else {
                    const auto code=reply["error"]["code"].asString();
                    const std::wstring known=code=="NpmUnavailable"?L"NpmUnavailable":code=="PolicyMismatch"?L"PolicyMismatch":L"InstallerFailed";
                    result.error=OperationError{known,L"bootstrap",known,false};
                }
            }
        } catch(const std::exception& error) {
            const std::string code=error.what();
            const std::wstring known=code=="RuntimeResourceMissing"?L"RuntimeResourceMissing":code=="Cancelled"?L"Cancelled":L"BootstrapFailed";
            result.error=OperationError{known,L"bootstrap",known,false};
        } catch(...) { result.error=OperationError{L"BootstrapFailed",L"bootstrap",L"BootstrapFailed",false}; }
        return result;
    }
    void SaveBootstrapRecord(const BootstrapView& view, const std::wstring& file)
    {
        const auto target=std::filesystem::path(file);
        if(!target.is_absolute())throw std::invalid_argument("Record path");
        std::filesystem::create_directories(target.parent_path());
        DockAgentLaunch::ProtectOwnedDirectory(target.parent_path());
        GUID guid{}; THROW_IF_FAILED(CoCreateGuid(&guid)); wchar_t name[40]{}; StringFromGUID2(guid,name,40);
        const auto temporary=target.parent_path()/(std::wstring{name}+L".tmp");
        const auto cleanup=wil::scope_exit([&]{std::error_code error;std::filesystem::remove(temporary,error);});
        Json::Value value;
        value["schemaVersion"]=2;value["strategy"]="read-only-reprobe-v1";
        value["kind"]=static_cast<int>(view.client.kind); value["configuredPath"]=winrt::to_string(view.client.configuredPath);
        value["requestedPath"]=winrt::to_string(view.sources.empty()?view.client.configuredPath:view.sources.front().requestedClientPath);
        if(view.client.configuredPath.empty())value["configuredPath"]=winrt::to_string(view.probe.configuredPath.empty()?view.probe.resolvedExecutable:view.probe.configuredPath);
        value["resolvedExecutable"]=winrt::to_string(view.probe.resolvedExecutable); value["version"]=winrt::to_string(view.probe.version);
        value["ok"]=view.probe.ok; value["checkedAt"]=Json::Int64(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
        if(view.probe.error)value["errorCode"]=winrt::to_string(view.probe.error->code);
        for(bool capability:{view.probe.capabilities.listSessions,view.probe.capabilities.newSession,view.probe.capabilities.resumeExact,view.probe.capabilities.identityEvents,view.probe.capabilities.titleEvents,view.probe.capabilities.gracefulExit})value["capabilities"].append(capability);
        Json::StreamWriterBuilder writer; writer["indentation"]="";
        auto payload=Json::writeString(writer,value);DATA_BLOB input{static_cast<DWORD>(payload.size()),reinterpret_cast<BYTE*>(payload.data())},sealed{};
        THROW_IF_WIN32_BOOL_FALSE(CryptProtectData(&input,L"AgentDock bootstrap record",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&sealed));
        auto freeSealed=wil::scope_exit([&]{LocalFree(sealed.pbData);});
        constexpr char digits[]{"0123456789abcdef"};std::string proof;proof.reserve(sealed.cbData*2);
        for(DWORD i=0;i<sealed.cbData;++i){proof.push_back(digits[sealed.pbData[i]>>4]);proof.push_back(digits[sealed.pbData[i]&15]);}value["proof"]=proof;
        std::ofstream stream{temporary,std::ios::binary}; stream.exceptions(std::ios::failbit|std::ios::badbit); stream << Json::writeString(writer,value); stream.close();
        THROW_IF_WIN32_BOOL_FALSE(MoveFileExW(temporary.c_str(),target.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH));
    }
    std::optional<BootstrapRecord> LoadBootstrapRecord(const std::wstring& file,AgentKind kind,const std::wstring& path) noexcept
    {
        try {
            const std::filesystem::path target{file};if(!target.is_absolute())return {};
            for(auto current=target;!current.empty();){const auto attributes=GetFileAttributesW(current.c_str());if(attributes==INVALID_FILE_ATTRIBUTES || (attributes&FILE_ATTRIBUTE_REPARSE_POINT))return {};const auto parent=current.parent_path();if(parent==current)break;current=parent;}
            wil::unique_handle handle{CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};if(!handle)return {};
            BY_HANDLE_FILE_INFORMATION info{};LARGE_INTEGER length{};
            if(!GetFileInformationByHandle(handle.get(),&info) || (info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)) || !GetFileSizeEx(handle.get(),&length) || length.QuadPart<=0 || length.QuadPart>131072)return {};
            std::string bytes(static_cast<size_t>(length.QuadPart),'\0');DWORD read{};if(!ReadFile(handle.get(),bytes.data(),static_cast<DWORD>(bytes.size()),&read,nullptr) || read!=bytes.size())return {};
            Json::CharReaderBuilder reader;reader["rejectDupKeys"]=true;reader["failIfExtra"]=true;Json::Value value;std::string errors;const std::unique_ptr<Json::CharReader> parser{reader.newCharReader()};
            if(!parser->parse(bytes.data(),bytes.data()+bytes.size(),&value,&errors) || !value.isObject() || value["schemaVersion"]!=2 || value["strategy"]!="read-only-reprobe-v1" || !value["kind"].isInt() || value["kind"].asInt()!=static_cast<int>(kind) || !value["ok"].isBool() || !value["ok"].asBool())return {};
            for(const auto* name:{"requestedPath","configuredPath","resolvedExecutable","version","proof"})if(!value[name].isString() || value[name].asString().find('\0')!=std::string::npos)return {};
            auto proof=value["proof"].asString();if(proof.empty() || proof.size()%2)return {};
            std::vector<BYTE> sealed(proof.size()/2);const auto digit=[](char c)->int{return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
            for(size_t i=0;i<sealed.size();++i){const auto high=digit(proof[i*2]),low=digit(proof[i*2+1]);if(high<0 || low<0)return {};sealed[i]=static_cast<BYTE>((high<<4)|low);}
            DATA_BLOB input{static_cast<DWORD>(sealed.size()),sealed.data()},plain{};
            if(!CryptUnprotectData(&input,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&plain))return {};
            auto freePlain=wil::scope_exit([&]{LocalFree(plain.pbData);});value.removeMember("proof");Json::StreamWriterBuilder writer;writer["indentation"]="";
            if(Json::writeString(writer,value)!=std::string{reinterpret_cast<char*>(plain.pbData),plain.cbData})return {};
            BootstrapRecord record;record.client={kind,std::wstring{winrt::to_hstring(value["configuredPath"].asString())}};record.requestedPath=winrt::to_hstring(value["requestedPath"].asString());record.resolvedExecutable=winrt::to_hstring(value["resolvedExecutable"].asString());record.version=winrt::to_hstring(value["version"].asString());
            if(record.requestedPath!=path || !std::filesystem::path{record.client.configuredPath}.is_absolute() || !std::filesystem::path{record.resolvedExecutable}.is_absolute() || record.version.empty() || record.version==L"unknown" || record.version.size()>128)return {};
            const auto& caps=value["capabilities"];if(!caps.isArray() || caps.size()!=6)return {};for(const auto& cap:caps)if(!cap.isBool())return {};
            record.capabilities={caps[0].asBool(),caps[1].asBool(),caps[2].asBool(),caps[3].asBool(),caps[4].asBool(),caps[5].asBool()};
            if(!record.capabilities.newSession)return {};
            return record;
        }catch(...){return {};}
    }
    bool MatchesBootstrapRecord(const BootstrapRecord& record,const ProbeReply& reply)
    {
        const auto configured=reply.configuredPath.empty()?reply.resolvedExecutable:reply.configuredPath;
        const auto& a=record.capabilities;const auto& b=reply.capabilities;
        return reply.ok && (record.requestedPath.empty() || std::filesystem::path{record.client.configuredPath}.lexically_normal()==std::filesystem::path{configured}.lexically_normal()) && std::filesystem::path{record.resolvedExecutable}.lexically_normal()==std::filesystem::path{reply.resolvedExecutable}.lexically_normal() && record.version==reply.version &&
            a.listSessions==b.listSessions && a.newSession==b.newSession && a.resumeExact==b.resumeExact && a.identityEvents==b.identityEvents && a.titleEvents==b.titleEvents && a.gracefulExit==b.gracefulExit;
    }
}

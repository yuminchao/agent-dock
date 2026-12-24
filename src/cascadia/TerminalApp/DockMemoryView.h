#pragma once
#include "DockServiceHosts.h"
#include "DockMemoryDrafts.h"
#include "DockMemoryRecovery.h"
#include "Utils.h"
#include <filesystem>
#include <shlobj.h>
#include <fstream>
#include <map>

namespace agent_dock::memory_ui
{
    using namespace winrt;
    using namespace winrt::Windows::UI::Xaml;
    using namespace winrt::Windows::UI::Xaml::Controls;

    // 共享服务与串行启动门；通道永久绑定每个视图的可信项目。
    // Args: workspace/channel: 可信绑定；closed: 生命周期；method/params: UI 快照。
    // Returns: 服务响应。 Raises: 文件系统错误。
    inline HistoryHostResult Exchange(const std::string& workspace, std::shared_ptr<MemoryChannel>& channel, uint64_t& channelEpoch,
        const std::atomic<bool>& closed, const std::string& method, Json::Value params, bool* attempted = nullptr)
    {
        auto& service = DockServiceHosts::Shared();
        auto& host = service.host;
        auto& gate = service.gate;
        auto& started = service.started;
        auto& sequence = service.sequence;
        auto& epoch = service.epoch;
        std::unique_lock lock{gate, std::defer_lock};
        if (method == "__release") lock.lock(); else if (!lock.try_lock()) return {HistoryHostError::Busy, {}, L"记忆服务忙，请重试"};
        if (!lock.owns_lock()) return {HistoryHostError::Busy, {}, L"记忆服务忙，请重试"};
        if (method == "__release") return channel ? host->Release(channel) : HistoryHostResult{};
        if (closed) return {HistoryHostError::Unavailable, {}, L"视图已关闭"};
        if (workspace.empty() && params["scope"] == "project") return {HistoryHostError::Unauthorized, {}, L"尚未选择项目"};
        const auto ready = service.Ensure();
        if (!ready.ok()) return ready;
        if (channelEpoch != epoch) channel.reset();
        if (!channel)
        {
            const auto bound = host->Bind(workspace.empty() ? "personal-ui" : workspace, MemoryActor::User);
            if (!bound.result.ok())
            {
                if (bound.result.error != HistoryHostError::Busy && bound.result.error != HistoryHostError::Unauthorized)
                {
                    host->Stop(); started = false; ++epoch; channel.reset();
                }
                return bound.result;
            }
            channel = bound.channel; channelEpoch = epoch;
        }
        HistoryHostResult response;
        if (attempted) *attempted = true;
        {
            Json::Value request{Json::objectValue};
            request["id"] = "memory-ui-" + std::to_string(++sequence);
            request["method"] = method; request["params"] = std::move(params);
            response = host->Call(channel, request);
        }
        if (!response.ok() && response.error != HistoryHostError::Busy && response.error != HistoryHostError::Unauthorized)
        {
            // 传输失败已撤销旧进程能力；仅下次显式请求重启，不重放本次操作。
            host->Stop(); started = false; ++epoch; channel.reset();
        }
        return response;
    }

    struct ProjectMemoryDetails
    {
        ContentDialog dialog;
        ListView notes;
        TextBlock status;
        TextBox preview;
        Button notepadButton;
        std::string previewContent;
        std::vector<std::string> noteNames;
        std::string pendingName;
        std::string workspace;
        std::shared_ptr<MemoryChannel> channel;
        uint64_t channelEpoch{};
        std::atomic<bool> closed{};
        bool busy{};
        HWND hwnd{};

        // 将服务返回的正文另存为 UTF-8 临时副本并交给记事本。
        // Args: owner 为窗口，content 为已读取的记忆。Returns: 无。Raises: 文件或进程启动失败。
        static void OpenNotepad(HWND owner, const std::string& content)
        {
            wchar_t system[MAX_PATH]{}, temp[MAX_PATH]{}, file[MAX_PATH]{};
            const auto systemSize = GetSystemDirectoryW(system, ARRAYSIZE(system));
            const auto tempSize = GetTempPathW(ARRAYSIZE(temp), temp);
            if (!systemSize || systemSize >= ARRAYSIZE(system) || !tempSize || tempSize >= ARRAYSIZE(temp))
                throw std::runtime_error("preview paths");
            const auto notepad = std::filesystem::path{system} / L"notepad.exe";
            if (!GetTempFileNameW(temp, L"adk", 0, file))
                throw std::runtime_error("preview file");
            try
            {
                std::ofstream output{std::filesystem::path{file}, std::ios::binary};
                output.exceptions(std::ios::failbit | std::ios::badbit);
                output.write("\xEF\xBB\xBF", 3);
                output.write(content.data(), static_cast<std::streamsize>(content.size()));
                output.close();
                const auto args = L"\"" + std::wstring{file} + L"\"";
                if (reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", notepad.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL)) <= 32)
                    throw std::runtime_error("notepad launch");
            }
            catch (...)
            {
                DeleteFileW(file);
                throw;
            }
        }

        // 读取固定项目的清单或文件快照，并回到窗口更新结果。
        // Args: self 为详情视图，name 为空时读取清单。Returns: 异步完成。
        static safe_void_coroutine Load(std::shared_ptr<ProjectMemoryDetails> self, std::string name = {})
        {
            if (self->closed) co_return;
            if (self->busy)
            {
                if (!name.empty()) self->pendingName = std::move(name);
                co_return;
            }
            self->busy = true;
            const bool listing = name.empty();
            if (listing) self->notes.IsEnabled(false);
            self->notepadButton.IsEnabled(false);
            self->previewContent.clear();
            self->preview.Text(L"");
            self->preview.Header(box_value(L"正文预览"));
            self->status.Text(listing ? L"正在加载项目记忆…" : L"正在读取正文…");
            const auto dispatcher = self->dialog.Dispatcher();
            HistoryHostResult response;
            co_await resume_background();
            try
            {
                Json::Value params{Json::objectValue};
                params["scope"] = "project";
                if (!listing) params["name"] = name;
                response = Exchange(self->workspace, self->channel, self->channelEpoch, self->closed,
                                    listing ? "memory.inventory" : "memory.read_raw", std::move(params));
            }
            catch (...)
            {
                response = {HistoryHostError::Unavailable, {}, L"记忆服务不可用"};
            }
            co_await resume_foreground(dispatcher);
            if (self->closed) co_return;
            self->busy = false;
            self->notes.IsEnabled(true);
            if (!listing && !self->pendingName.empty())
            {
                auto next = std::move(self->pendingName);
                self->pendingName.clear();
                Load(self, std::move(next));
                co_return;
            }
            try
            {
                if (!response.ok() || response.response.isMember("error"))
                    throw std::runtime_error("memory read");
                const auto& result = response.response["result"];
                if (listing)
                {
                    const auto& documents = result["documents"];
                    if (!documents.isArray()) throw std::invalid_argument("inventory");
                    self->noteNames.clear();
                    self->notes.Items().Clear();
                    for (const auto& document : documents)
                    {
                        if (!document["name"].isString()) throw std::invalid_argument("document name");
                        const auto documentName = document["name"].asString();
                        self->noteNames.push_back(documentName);
                        TextBlock label;
                        label.Text(to_hstring(documentName));
                        label.TextWrapping(TextWrapping::Wrap);
                        self->notes.Items().Append(label);
                    }
                    if (!self->noteNames.empty())
                    {
                        self->status.Text(L"");
                        self->notes.SelectedIndex(0);
                    }
                    else
                    {
                        self->status.Text(L"该项目暂无记忆");
                    }
                }
                else
                {
                    if (!result["exists"].isBool() || !result["exists"].asBool() || !result["content"].isString())
                        throw std::invalid_argument("document no longer exists");
                    self->previewContent = result["content"].asString();
                    self->preview.Header(box_value(to_hstring(name)));
                    self->preview.Text(to_hstring(self->previewContent));
                    self->notepadButton.IsEnabled(true);
                    self->status.Text(self->previewContent.empty() ? L"文件为空" : L"");
                }
            }
            catch (...)
            {
                self->status.Text(listing ? L"无法加载项目记忆" : L"无法读取此记忆");
            }
        }

        // 构造顶部标签页并加载项目记忆。Args: workspace 为固定项目，title/owner 标识窗口。Returns: 详情视图。
        static std::shared_ptr<ProjectMemoryDetails> Create(std::string workspace, const hstring& title, HWND owner)
        {
            auto self = std::make_shared<ProjectMemoryDetails>();
            self->workspace = std::move(workspace);
            self->hwnd = owner;
            self->dialog.Title(box_value(title));
            self->dialog.CloseButtonText(L"关闭");
            Pivot tabs;
            PivotItem memory;
            memory.Header(box_value(L"项目记忆"));
            StackPanel panel;
            panel.MaxWidth(460);
            panel.Spacing(8);
            self->notes.MaxHeight(132);
            self->notes.SelectionMode(ListViewSelectionMode::Single);
            self->notes.SelectionChanged([weak = std::weak_ptr{self}](const auto&, const SelectionChangedEventArgs&) {
                if (const auto view = weak.lock())
                {
                    const auto index = view->notes.SelectedIndex();
                    if (index >= 0 && static_cast<size_t>(index) < view->noteNames.size())
                        Load(view, view->noteNames[static_cast<size_t>(index)]);
                }
            });
            self->preview.IsReadOnly(true);
            self->preview.AcceptsReturn(true);
            self->preview.TextWrapping(TextWrapping::Wrap);
            self->preview.Height(190);
            ScrollViewer::SetVerticalScrollBarVisibility(self->preview, ScrollBarVisibility::Auto);
            self->notepadButton.Content(box_value(L"用记事本打开"));
            self->notepadButton.Click([weak = std::weak_ptr{self}](const auto&, const auto&) {
                if (const auto view = weak.lock())
                {
                    try
                    {
                        OpenNotepad(view->hwnd, view->previewContent);
                    }
                    catch (...)
                    {
                        view->status.Text(L"无法打开记事本");
                    }
                }
            });
            panel.Children().Append(self->status);
            panel.Children().Append(self->notes);
            panel.Children().Append(self->preview);
            panel.Children().Append(self->notepadButton);
            memory.Content(panel);
            tabs.Items().Append(memory);
            self->dialog.Content(tabs);
            Load(self);
            return self;
        }

        // 关闭后撤销当前视图的记忆服务通道。Args: self 为详情视图。Returns: 异步完成。
        static safe_void_coroutine Close(std::shared_ptr<ProjectMemoryDetails> self)
        {
            self->closed = true;
            co_await resume_background();
            try { Exchange(self->workspace, self->channel, self->channelEpoch, self->closed, "__release", {}); }
            catch (...) {}
        }
    };

    struct View : std::enable_shared_from_this<View>
    {
        ContentDialog dialog;
        TextBox instructionsPreview;
        TextBlock instructionsState;
        Button instructionsRefresh, instructionsOpen, instructionsReset;
        ComboBox scope, versions;
        ToggleSwitch enabled;
        ListView notes;
        TextBox name, editor, adrSlug, adrTitle;
        TextBlock status, target, preview;
        Button refresh, load, save, remove, confirm, history, restore, exportFile, discard, lesson, adr, acknowledge;
        std::vector<std::string> names;
        std::vector<Json::Value> revisions;
        std::string workspace, loadedScope, loadedName, baseline, confirmation;
        DraftStore drafts;
        MutationRecovery recovery;
        std::shared_ptr<MemoryChannel> channel;
        std::atomic<bool> closed{};
        uint64_t generation{}, version{}, channelEpoch{};
        bool busy{}, updating{}, known{}, uncertain{}, allowClose{};
        HWND hwnd{};

        // 构造普通文本与操作按钮。 Args: text: 可见文本。 Returns: 控件。 Raises: XAML 错误。
        static TextBlock Text(const hstring& text) { TextBlock t; t.Text(text); t.TextWrapping(TextWrapping::Wrap); t.IsTextSelectionEnabled(true); return t; }
        // 创建带可见文本的操作按钮。 Args: text: 标签。 Returns: 按钮。 Raises: XAML 错误。
        static Button ButtonFor(const wchar_t* text) { Button b; b.Content(box_value(text)); return b; }
        // 读取用户选定范围。 Args: 无。 Returns: personal/project。 Raises: 无。
        std::string Scope() const { return scope.SelectedIndex() == 1 ? "project" : "personal"; }
        // 固定已加载文件及其 CAS 版本。 Args: 无。 Returns: 参数快照。 Raises: 内存分配失败。
        Json::Value Params() const { Json::Value p{Json::objectValue}; p["scope"] = loadedScope; p["name"] = loadedName; const auto draft = drafts.Find(loadedScope,loadedName); p["expected"] = Json::UInt64(draft ? draft->version : version); return p; }
        // 比较完整编辑稿与读入正文。 Args: 无。 Returns: 是否修改。 Raises: XAML 错误。
        bool Dirty() const { return !loadedName.empty() && to_string(editor.Text()) != baseline; }
        // 保存完整草稿及其原始 CAS 版本，切换范围不丢失编辑。
        // Args: 无。 Returns: 无。 Raises: 内存分配失败。
        void Stash() { if (!loadedName.empty()) drafts.Stash(loadedScope,loadedName,to_string(editor.Text()),baseline,version); }
        // 同步操作可用状态，写操作必须匹配当前范围和名称。 Args: value: 请求中。 Returns: 无。 Raises: XAML 错误。
        void Busy(bool value)
        {
            busy = value;
            instructionsRefresh.IsEnabled(!value);
            instructionsOpen.IsEnabled(!value);
            instructionsReset.IsEnabled(!value);

            for (auto b : {refresh,load,history,exportFile,lesson,adr}) b.IsEnabled(!value);
            scope.IsEnabled(!value); notes.IsEnabled(!value); name.IsEnabled(!value); editor.IsEnabled(!value);
            versions.IsEnabled(!value); adrSlug.IsEnabled(!value); adrTitle.IsEnabled(!value);
            enabled.IsEnabled(!value && known && !uncertain && !recovery.Pending()); adr.IsEnabled(!value && !uncertain && !recovery.Pending());
            for (auto b : {save,remove,restore}) b.IsEnabled(!value && !loadedName.empty() && !uncertain && !recovery.Pending() && Scope() == loadedScope && to_string(name.Text()) == loadedName);
            acknowledge.IsEnabled(!value && recovery.CanAcknowledge(Scope(),channelEpoch));
            confirm.IsEnabled(!value && !confirmation.empty());
        }
        // 撤销精确目标确认。 Args: 无。 Returns: 无。 Raises: XAML 错误。
        void CancelConfirm() { confirmation.clear(); confirm.Visibility(Visibility::Collapsed); }
        // 二次确认绑定精确文件、版本与动作；编辑和选择改变立即撤销。
        // Args: action: delete/restore。 Returns: 无。 Raises: XAML 错误。
        void Ask(const std::string& action)
        {
            if (busy || loadedName.empty() || uncertain || recovery.Pending() || Scope() != loadedScope || to_string(name.Text()) != loadedName) return;
            if (action == "restore" && (versions.SelectedIndex() < 0 || static_cast<size_t>(versions.SelectedIndex()) >= revisions.size())) return;
            confirmation = action;
            confirm.Content(box_value(to_hstring("确认 " + action + " " + loadedScope + "/" + loadedName + " 当前版本 " + std::to_string(version))));
            confirm.Visibility(Visibility::Visible);
            status.Text(action == "delete" ? L"删除长期记忆正文并标记遗忘，保留版本记录；聊天历史独立，不会删除。确认前请检查目标。" : L"恢复所选旧版本会覆盖当前文件并重新记住内容。确认前请检查旧版本预览。");
            Busy(false);
        }
        // 后台调用真实服务并校验视图世代，不自动重复任何变更。
        // Args: self: 生命周期；method/params: 精确目标快照。 Returns: 异步完成。 Raises: 错误显示到状态。
        static safe_void_coroutine Run(std::shared_ptr<View> self, std::string method, Json::Value params)
        {
            if (self->closed || self->busy) co_return;
            if (self->recovery.Pending() && MutationRecovery::Mutation(method)) { self->status.Text(L"先前变更结果未知，请先核对后明确确认，禁止重复变更"); co_return; }
            const auto dispatcher = self->dialog.Dispatcher(); const auto generation = ++self->generation;
            self->Busy(true); self->status.Text(L"正在访问本地记忆…");
            HistoryHostResult response, state;
            bool attempted{};
            const auto requestedScope = params["scope"].isString() ? params["scope"].asString() : self->Scope();
            co_await resume_background();
            try {
                if (!self->closed) state = Exchange(self->workspace,self->channel,self->channelEpoch,self->closed,"memory.status",Json::Value{Json::objectValue});
                if (!self->closed && state.ok() && !state.response.isMember("error")) response = Exchange(self->workspace,self->channel,self->channelEpoch,self->closed,method,params,&attempted);
                else response = state;
            } catch (...) { response = {HistoryHostError::Unavailable,{},L"记忆服务或数据目录不可用"}; }
            co_await resume_foreground(dispatcher);
            if (self->closed || generation != self->generation) co_return;
            try {
                self->known = state.ok() && state.response["result"]["enabled"].isBool();
                if (self->known) { self->updating = true; self->enabled.IsOn(state.response["result"]["enabled"].asBool()); self->updating = false; }
                self->Busy(false);
                if (!response.ok() || response.response.isMember("error")) {
                    const auto code = response.response["error"]["code"].asString();
                    if (MutationRecovery::Unknown(method,attempted,response.error,code == "Timeout")) {
                        self->recovery.Mark(method,requestedScope,params["name"].asString());
                        self->uncertain = true; self->status.Text(L"变更已派发但结果未知。完整草稿保留。请重读原文件核对；ADR创建请刷新原范围清单检查编号，再明确确认允许新操作。不要直接重试。");
                    } else self->status.Text(to_hstring(code.empty() ? "记忆服务不可用或忙，请重试；完整草稿保留。" : code + "：操作未完成，完整草稿保留。Conflict 请重新读取比较；OverBudget 请手动精简。"));
                    if (code == "OverBudget") { const auto& d=response.response["error"]["details"]; self->status.Text(to_hstring("超过预算：测量 " + d["measured"].asString() + " / 限额 " + d["budget"].asString() + "。完整草稿保留，请手动精简或导出。")); }
                    self->Busy(false); co_return;
                }
                const auto& result = response.response["result"];
                if (method == "memory.inventory") {
                    if (!result["documents"].isArray()) throw std::invalid_argument("inventory");
                    self->names.clear(); self->notes.Items().Clear();
                    for (const auto& entry : result["documents"]) {
                        if (!entry["name"].isString()) throw std::invalid_argument("entry");
                        self->names.push_back(entry["name"].asString());
                        const auto category = entry["name"].asString() == "MEMORY.md" ? "摘要 / " : entry["name"].asString() == "lesson.md" ? "踩坑 / " : entry["name"].asString().starts_with("adr/") ? "决策 / " : "主题 / ";
                    self->notes.Items().Append(Text(to_hstring(category + entry["name"].asString() + "  " + (entry["description"].isString() ? entry["description"].asString() : std::string{}) + "  " + (entry["invalid_reason"].isString() ? entry["invalid_reason"].asString() : std::string{}))));
                    }
                    self->recovery.Inventory(params["scope"].asString(),self->channelEpoch);
                } else if (method == "memory.read" || method == "memory.write" || method == "memory.restore" || method == "memory.create_adr") {
                    if (!result["content"].isString() || !result["version"].isUInt64()) throw std::invalid_argument("document");
                    if (method == "memory.read") self->recovery.Read(params["scope"].asString(),params["name"].asString());
                    self->loadedScope = params["scope"].asString(); self->loadedName = method == "memory.create_adr" ? result["name"].asString() : params["name"].asString(); self->revisions.clear(); self->versions.Items().Clear(); self->preview.Text(L"");
                    self->baseline = result["content"].asString(); self->version = result["version"].asUInt64(); self->uncertain = false;
                    std::string content = self->baseline;
                    const auto draft = self->drafts.Find(self->loadedScope,self->loadedName);
                    if (method == "memory.read" && draft != nullptr) {
                        content = draft->content;
                        // 原版本已变化时不能把旧草稿自动升级为新版本写入。
                        if (draft->version != self->version) { self->uncertain = true; self->preview.Text(to_hstring("当前磁盘内容（编辑器保留旧草稿）：\n" + self->baseline)); }
                    } else self->drafts.Forget(self->loadedScope,self->loadedName);
                    self->updating = true; self->editor.Text(to_hstring(content)); self->updating = false;
                    self->name.Text(to_hstring(self->loadedName)); self->target.Text(to_hstring(self->loadedScope + "/" + self->loadedName + "  version=" + std::to_string(self->version)));
                } else if (method == "memory.versions") {
                    if (!result["versions"].isArray()) throw std::invalid_argument("versions");
                    self->revisions.clear(); self->versions.Items().Clear(); self->preview.Text(L"");
                    for (const auto& revision : result["versions"]) { self->revisions.push_back(revision); self->versions.Items().Append(box_value(to_hstring("版本 " + std::to_string(revision["version"].asUInt64())))); }
                } else if (method == "memory.delete") {
                    self->drafts.Forget(self->loadedScope,self->loadedName); self->loadedName.clear(); self->editor.Text(L""); self->target.Text(L"已删除；可输入原文件名读取后浏览保留版本");
                } else if (method == "memory.status") {
                    if (self->recovery.Acknowledge(params["scope"].asString(),self->channelEpoch)) self->uncertain=false;
                } else if (method == "memory.set_enabled") {
                    self->updating = true; self->enabled.IsOn(result["enabled"].asBool()); self->updating = false;
                } else if (method == "memory.templates") {
                    if (!result["content"].isString()) throw std::invalid_argument("template");
                    self->editor.Text(to_hstring(result["content"].asString()));
                }
                self->CancelConfirm(); self->Busy(false);
                self->status.Text(self->recovery.Pending() ? L"先前变更结果仍未知。写入／删除／恢复请重读原文件；ADR创建／开关请核对原范围清单后明确确认。" : self->uncertain ? L"磁盘版本已变化，旧草稿保留在编辑器。请导出草稿或明确放弃草稿后重新读取；禁止自动覆盖。" : L"操作完成。个人摘要约400 token、项目摘要约1200、笔记约2000；保存由服务严格校验，不截断。关闭记忆仍可手动管理。");
            } catch (...) { if (MutationRecovery::Unknown(method,attempted,HistoryHostError::InvalidFrame,false)) { self->recovery.Mark(method,requestedScope,params["name"].asString()); self->uncertain=true; } self->updating = false; self->Busy(false); self->status.Text(L"服务响应格式错误，编辑草稿保留；已派发变更需先核对结果再明确确认"); }
        }
        // 读取配置的只读预览，按需在记事本中打开同一文件。
        // Args: self 为当前视图；openFile 表示打开真实配置。Returns: 异步完成。Raises: 错误显示到状态。
        static safe_void_coroutine RunInstructions(std::shared_ptr<View> self, bool openFile = false, bool resetDefault = false)
        {
            if (self->closed || self->busy) co_return;
            const auto dispatcher = self->dialog.Dispatcher();
            const auto generation = ++self->generation;
            self->Busy(true);
            HistoryHostResult response;
            std::filesystem::path config;
            co_await resume_background();
            try
            {
                if (openFile) config = DockServiceHosts::Shared().InstructionsPath();
                response = Exchange(self->workspace, self->channel, self->channelEpoch, self->closed,
                                    resetDefault ? "memory.instructions.reset" : "memory.instructions.get",
                                    Json::Value{Json::objectValue});
            }
            catch (...) { response = {HistoryHostError::Unavailable, {}, L"记忆配置不可用"}; }
            co_await resume_foreground(dispatcher);
            if (self->closed || generation != self->generation) co_return;
            const bool success = response.ok() && response.response["result"]["content"].isString();
            self->instructionsPreview.Text(success ? to_hstring(response.response["result"]["content"].asString()) : hstring{});
            self->instructionsState.Text(success
                ? (resetDefault ? L"已更新到最新默认记忆说明（旧文件已自动备份）。" : L"修改配置文件后可刷新预览。")
                : (resetDefault ? L"更新默认记忆说明失败，请重试。" : L"无法读取有效的记忆配置。"));
            if (openFile)
            {
                try
                {
                    if (config.empty() || !std::filesystem::is_regular_file(config)) throw std::runtime_error("missing instructions");
                    wchar_t system[MAX_PATH]{};
                    const auto length = GetSystemDirectoryW(system, ARRAYSIZE(system));
                    if (!length || length >= ARRAYSIZE(system)) throw std::runtime_error("system directory");
                    const auto notepad = std::filesystem::path{system} / L"notepad.exe";
                    const auto args = L"\"" + config.wstring() + L"\"";
                    if (reinterpret_cast<INT_PTR>(ShellExecuteW(self->hwnd, L"open", notepad.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL)) <= 32)
                        throw std::runtime_error("notepad launch");
                    self->instructionsState.Text(L"已打开配置。保存后可刷新预览。");
                }
                catch (...) { self->instructionsState.Text(L"无法用记事本打开记忆配置文件。"); }
            }
            self->Busy(false);
            if (success && !self->known) {
                Json::Value inventory{Json::objectValue}; inventory["scope"] = self->Scope();
                Run(self,"memory.inventory",inventory);
            }
        }
        // 原生保存文件对话框兼容管理员；文件实际写入后台完成。
        // Args: self: 生命周期。 Returns: 异步完成。 Raises: 错误显示到状态。
        static safe_void_coroutine Export(std::shared_ptr<View> self)
        {
            if (self->busy || self->closed || self->loadedName.empty()) co_return;
            const auto dispatcher = self->dialog.Dispatcher();
            const auto content = to_string(self->editor.Text());
            self->Busy(true);
            bool failed{};
            try {
                const auto path = co_await SaveFilePicker(self->hwnd, [](auto&& picker) {
                    THROW_IF_FAILED(picker->SetDefaultExtension(L"md"));
                    THROW_IF_FAILED(picker->SetFileName(L"memory.md"));
                });
                if (!path.empty()) {
                    co_await resume_background();
                    std::ofstream output{std::filesystem::path{std::wstring{path}},std::ios::binary | std::ios::trunc};
                    output.exceptions(std::ios::failbit | std::ios::badbit); output.write(content.data(),static_cast<std::streamsize>(content.size())); output.close();
                    co_await resume_foreground(dispatcher);
                    if (!self->closed) self->status.Text(L"已导出编辑器完整内容（含未保存草稿）到所选文件");
                }
            } catch (...) { failed = true; }
            co_await resume_foreground(dispatcher);
            if (failed && !self->closed) self->status.Text(L"文件导出失败，编辑器内容保留");
            if (!self->closed) self->Busy(false);
        }
        // 关闭时仅撤销已有能力，不初始化服务。
        // Args: self: 已关闭视图。 Returns: 异步完成。 Raises: 无。
        static safe_void_coroutine Close(std::shared_ptr<View> self)
        {
            self->closed = true; ++self->generation;
            co_await resume_background();
            try { Exchange(self->workspace,self->channel,self->channelEpoch,self->closed,"__release",Json::Value{}); } catch (...) {}
        }
        // 创建独立管理视图；范围和文件仅取自可信选择与用户输入。
        // Args: workspace: 活动项目；hwnd: 原生窗口。 Returns: 视图。 Raises: XAML 错误。
        static std::shared_ptr<View> Create(std::string workspace, HWND hwnd)
        {
            auto self = std::make_shared<View>(); self->workspace = std::move(workspace); self->hwnd = hwnd;
            self->dialog.Title(box_value(L"长期记忆管理")); self->dialog.CloseButtonText(L"关闭");
            StackPanel panel; panel.Spacing(8); panel.Width(460);
            panel.Children().Append(Text(L"长期记忆与聊天历史独立。关闭不删除文件，也不能撤回已进入 CLI 的内容。笔记必须有非空 description；ADR 状态 proposed / accepted / deprecated / superseded。"));
            self->enabled.Header(box_value(L"自动记忆总开关")); panel.Children().Append(self->enabled);
            panel.Children().Append(Text(L"全局记忆要求"));
            self->instructionsPreview.IsReadOnly(true);
            self->instructionsPreview.AcceptsReturn(true);
            self->instructionsPreview.TextWrapping(TextWrapping::Wrap);
            self->instructionsPreview.Height(150);
            ScrollViewer::SetVerticalScrollBarVisibility(self->instructionsPreview, ScrollBarVisibility::Auto);
            panel.Children().Append(self->instructionsPreview);
            StackPanel instructionsActions;
            instructionsActions.Orientation(Orientation::Horizontal);
            instructionsActions.Spacing(8);
            self->instructionsOpen = ButtonFor(L"用记事本打开配置");
            self->instructionsRefresh = ButtonFor(L"刷新预览");
            self->instructionsReset = ButtonFor(L"更新到最新默认说明");
            instructionsActions.Children().Append(self->instructionsOpen);
            instructionsActions.Children().Append(self->instructionsRefresh);
            instructionsActions.Children().Append(self->instructionsReset);
            panel.Children().Append(instructionsActions);
            self->instructionsState = Text(L"");
            panel.Children().Append(self->instructionsState);
            self->scope.Items().Append(box_value(L"个人")); ComboBoxItem project; project.Content(box_value(L"当前项目")); project.IsEnabled(!self->workspace.empty()); self->scope.Items().Append(project); self->scope.SelectedIndex(0); panel.Children().Append(self->scope);
            self->refresh = ButtonFor(L"刷新列表及总开关"); panel.Children().Append(self->refresh);
            self->notes.Height(110); panel.Children().Append(self->notes);
            self->name.PlaceholderText(L"文件名：MEMORY.md、lesson.md、topic.md 或 adr/0001-slug.md"); panel.Children().Append(self->name);
            self->load = ButtonFor(L"读取／新建指定文件（不存在时版本为0）"); panel.Children().Append(self->load);
            self->target = Text(L"尚未读取文件"); panel.Children().Append(self->target);
            self->editor.AcceptsReturn(true); self->editor.TextWrapping(TextWrapping::Wrap); self->editor.Height(220); panel.Children().Append(self->editor);
            self->save=ButtonFor(L"保存（比较当前版本）"); self->remove=ButtonFor(L"删除…"); self->history=ButtonFor(L"浏览版本"); self->restore=ButtonFor(L"恢复所选版本…"); self->exportFile=ButtonFor(L"导出完整编辑内容到文件");
            for (auto b : {self->save,self->remove,self->history,self->restore,self->exportFile}) panel.Children().Append(b);
            panel.Children().Append(self->versions); self->preview = Text(L""); panel.Children().Append(self->preview);
            self->lesson=ButtonFor(L"填入 lesson.md 中文模板（先读取 lesson.md）"); panel.Children().Append(self->lesson);
            self->adrSlug.PlaceholderText(L"新 ADR ASCII slug"); self->adrTitle.PlaceholderText(L"新 ADR 中文标题"); panel.Children().Append(self->adrSlug); panel.Children().Append(self->adrTitle);
            self->adr=ButtonFor(L"服务分配编号并创建 proposed ADR"); panel.Children().Append(self->adr);
            self->confirm=ButtonFor(L"确认"); self->confirm.Visibility(Visibility::Collapsed); panel.Children().Append(self->confirm);
            self->discard=ButtonFor(L"明确放弃当前草稿并重新读取／再次关闭"); panel.Children().Append(self->discard);
            self->acknowledge=ButtonFor(L"已核对本范围清单中的变更结果，明确允许新操作"); panel.Children().Append(self->acknowledge);
            self->status = Text(L"请选择范围并刷新"); panel.Children().Append(self->status);
            ScrollViewer scroll; scroll.Content(panel); scroll.VerticalScrollBarVisibility(ScrollBarVisibility::Auto); self->dialog.Content(scroll);
            const std::weak_ptr<View> weak=self;
            self->instructionsRefresh.Click([weak](auto&&, auto&&) { if (auto s = weak.lock()) RunInstructions(s); });
            self->instructionsOpen.Click([weak](auto&&, auto&&) { if (auto s = weak.lock()) RunInstructions(s, true); });
            self->instructionsReset.Click([weak](auto&&, auto&&) { if (auto s = weak.lock()) RunInstructions(s, false, true); });
            self->dialog.Opened([weak](auto&&, auto&&) { if (auto s = weak.lock()) RunInstructions(s); });
            self->acknowledge.Click([weak](auto&&,auto&&) { if(auto s=weak.lock(); s && !s->busy && s->recovery.CanAcknowledge(s->Scope(),s->channelEpoch)) { Json::Value p; p["scope"]=s->Scope(); Run(s,"memory.status",p); } });
            self->refresh.Click([weak](auto&&,auto&&) { if(auto s=weak.lock()) { Json::Value p; p["scope"]=s->Scope(); Run(s,"memory.inventory",p); } });
            self->load.Click([weak](auto&&,auto&&) { if(auto s=weak.lock()) { s->Stash(); s->CancelConfirm(); Json::Value p; p["scope"]=s->Scope(); p["name"]=to_string(s->name.Text()); Run(s,"memory.read",p); } });
            self->save.Click([weak](auto&&,auto&&) { if(auto s=weak.lock()) { s->Stash(); auto p=s->Params(); p["content"]=to_string(s->editor.Text()); Run(s,"memory.write",p); } });
            self->remove.Click([weak](auto&&,auto&&) { if(auto s=weak.lock()) s->Ask("delete"); });
            self->restore.Click([weak](auto&&,auto&&) { if(auto s=weak.lock()) s->Ask("restore"); });
            self->confirm.Click([weak](auto&&,auto&&) { if(auto s=weak.lock()) { auto p=s->Params(); auto action=s->confirmation; if(action=="restore") p["version"]=s->revisions.at(s->versions.SelectedIndex())["version"]; s->CancelConfirm(); s->Stash(); Run(s,"memory."+action,p); } });
            self->history.Click([weak](auto&&,auto&&) { if(auto s=weak.lock()) Run(s,"memory.versions",s->Params()); });
            self->exportFile.Click([weak](auto&&,auto&&) { if(auto s=weak.lock()) Export(s); });
            self->versions.SelectionChanged([weak](auto&&,auto&&) { if(auto s=weak.lock()) { s->CancelConfirm(); auto i=s->versions.SelectedIndex(); if(i>=0 && static_cast<size_t>(i)<s->revisions.size()) s->preview.Text(s->revisions[i]["content"].isString() ? to_hstring(s->revisions[i]["content"].asString()) : L"此版本无可恢复正文"); } });
            self->notes.SelectionChanged([weak](auto&&,auto&&) { if(auto s=weak.lock()) { s->CancelConfirm(); auto i=s->notes.SelectedIndex(); if(i>=0 && static_cast<size_t>(i)<s->names.size()) s->name.Text(to_hstring(s->names[i])); } });
            self->scope.SelectionChanged([weak](auto&&,auto&&) { if(auto s=weak.lock()) { s->Stash(); s->CancelConfirm(); s->notes.Items().Clear(); s->names.clear(); s->Busy(false); } });
            self->name.TextChanged([weak](auto&&,auto&&) { if(auto s=weak.lock()) { s->CancelConfirm(); s->Busy(s->busy); } });
            self->editor.TextChanged([weak](auto&&,auto&&) { if(auto s=weak.lock(); s && !s->updating) { s->CancelConfirm(); s->allowClose=false; } });
            self->enabled.Toggled([weak](auto&&,auto&&) { if(auto s=weak.lock(); s && !s->updating && s->known && !s->busy) { Json::Value p; p["enabled"]=s->enabled.IsOn(); Run(s,"memory.set_enabled",p); } });
            self->lesson.Click([weak](auto&&,auto&&) { if(auto s=weak.lock()) { if(s->loadedName!="lesson.md" || s->Scope()!=s->loadedScope || to_string(s->name.Text())!=s->loadedName) { s->status.Text(L"请先读取目标范围 lesson.md，避免覆盖其他文件"); return; } if (!s->baseline.empty() || !s->editor.Text().empty()) { s->status.Text(L"模板只可填入空文件。现有正文或草稿已保留；请先导出，必要时明确删除该文件再读取空版本。"); return; } s->Stash(); Json::Value p; p["kind"]="lesson"; Run(s,"memory.templates",p); } });
            self->adr.Click([weak](auto&&,auto&&) { if(auto s=weak.lock()) { s->Stash(); Json::Value p; p["scope"]=s->Scope(); p["slug"]=to_string(s->adrSlug.Text()); p["title"]=to_string(s->adrTitle.Text()); Run(s,"memory.create_adr",p); } });
            self->discard.Click([weak](auto&&,auto&&) { if(auto s=weak.lock()) { if (s->busy) return; s->drafts.Forget(s->loadedScope,s->loadedName); s->editor.Text(to_hstring(s->baseline)); s->allowClose=s->drafts.Empty(); s->CancelConfirm(); s->Busy(false); s->status.Text(L"已明确放弃当前草稿；其他文件草稿仍保留，请逐一处理后关闭"); } });
            self->dialog.Closing([weak](auto&&,const ContentDialogClosingEventArgs& args) { if(auto s=weak.lock()) { s->Stash(); if(s->busy) { args.Cancel(true); s->status.Text(L"操作进行中，请稍后关闭。"); return; } if(!s->allowClose && !s->drafts.Empty()) { args.Cancel(true); s->status.Text(L"有未保存草稿，关闭已取消。请保存或导出后明确放弃每篇草稿，再关闭。"); } } });
            self->Busy(false);
            return self;
        }
    };
}

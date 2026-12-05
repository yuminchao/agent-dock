#pragma once
#include "DockWorkbenchServices.h"
#include "DockAgentLaunch.h"
#include "../TerminalSettingsAppAdapterLib/TerminalSettings.h"

namespace agent_dock
{
    // 组合式维护窗口；仅在所属 STA 创建和释放，不登记业务终端或录制上下文。
    class DockBootstrapView : public std::enable_shared_from_this<DockBootstrapView>
    {
        using Dialog = winrt::Windows::UI::Xaml::Controls::ContentDialog;
        using Control = winrt::Microsoft::Terminal::Control::TermControl;
        Dialog _dialog;
        winrt::Windows::UI::Xaml::Controls::TextBlock _status;
        winrt::Windows::UI::Xaml::Controls::StackPanel _terminals;
        std::vector<Control> _controls;
        std::shared_ptr<DockWorkbenchServices> _services;
        OperationContext _source;
        BootstrapView _view;
        bool _closed{}, _shuttingDown{};
        winrt::weak_ref<winrt::Windows::System::DispatcherQueue> _dispatcher;
        winrt::event_token _shutdownToken{};
    public:
        std::shared_ptr<BootstrapEndpoint> endpoint;
        // 建立维护弹窗。Args: services 为进程服务，source 为不可变来源。Returns: 未启动的视图。
        DockBootstrapView(std::shared_ptr<DockWorkbenchServices> services, OperationContext source) : _services(std::move(services)), _source(std::move(source))
        {
            using namespace winrt::Windows::UI::Xaml::Controls;
            _dialog.Title(winrt::box_value(L"Agent 检测"));
            _dialog.CloseButtonText(L"关闭");
            _dialog.SecondaryButtonText(L"重新检测"); _dialog.IsSecondaryButtonEnabled(false);
            _status.Text(L"正在检测。首次检测不会安装任何软件。");
            _status.TextWrapping(winrt::Windows::UI::Xaml::TextWrapping::Wrap);
            StackPanel content; content.Width(700); content.Children().Append(_status); content.Children().Append(_terminals);
            ScrollViewer scroll; scroll.MaxHeight(560); scroll.Content(content); _dialog.Content(scroll);
        }
        // 连接弱 UI 回调并开始真实检测。Args: kind/path 为选择的入口。Returns: 无。
        void Begin(AgentKind kind, std::wstring path)
        {
            const auto weak=weak_from_this(); const auto queue=winrt::make_weak(winrt::Windows::System::DispatcherQueue::GetForCurrentThread());
            _dispatcher=queue;
            if(auto dispatcher=queue.get())_shutdownToken=dispatcher.ShutdownStarting([weak](auto&&,auto&&) {
                if(auto self=weak.lock()) { self->Close(); self->_shuttingDown=true; self->ClearUi(); }
            });
            endpoint=std::make_shared<BootstrapEndpoint>();
            endpoint->dispatch=[queue](auto action){if(auto dispatcher=queue.get())return dispatcher.TryEnqueue([action]{action();});return false;};
            endpoint->run=[weak](auto execution,auto cancel,auto done){if(auto self=weak.lock())Run(self,std::move(execution),cancel,std::move(done));else done("{}");};
            endpoint->changed=[weak](auto view){if(auto self=weak.lock())self->Update(std::move(view));};
            endpoint->focus=[weak]{if(auto self=weak.lock())if(!self->_controls.empty())self->_controls.back().Focus(winrt::Windows::UI::Xaml::FocusState::Programmatic);};
            _dialog.PrimaryButtonClick([weak](auto&&,auto&& args){ args.Cancel(true); if(auto self=weak.lock()) {
                const auto view=self->_view; const auto source=self->_source.operationId;
                self->_services->BootstrapAction([view,source](auto& manager){if(view.phase==BootstrapPhase::Ready)manager.CompleteAdd(view.id,view.generation,source);else if(view.installation && view.installation->launchPlanId)manager.ConfirmInstall(view.id,*view.installation->launchPlanId,view.generation);});
            }});
            _dialog.SecondaryButtonClick([weak](auto&&,auto&& args){args.Cancel(true);if(auto self=weak.lock()){const auto id=self->_view.id; self->_services->BootstrapAction([id](auto& manager){manager.Reprobe(id);});}});
            _services->BeginBootstrap(_source,kind,std::move(path),endpoint);
        }
        ~DockBootstrapView()
        {
            if(!_shuttingDown) { if(auto dispatcher=_dispatcher.get())dispatcher.ShutdownStarting(_shutdownToken); ClearUi(); }
        }
        Dialog DialogControl() const { return _dialog; }
        // 关闭只取消当前来源；不会完成登记，也不会声称回滚安装。Returns: 无。
        void Close()
        {
            if (_closed) return;
            _closed = true;
            const auto submitted = std::any_of(_view.sources.begin(), _view.sources.end(), [&](const auto& source) {
                return source.operation.operationId == _source.operationId && source.submitted;
            });
            if (!submitted) _services->CancelBootstrap(_source.operationId);
        }
    private:
        // 在拥有者 STA 清理所有 XAML；关闭队列后后台只能持有纯状态和 agile connection。
        void ClearUi()
        {
            for(auto& control:_controls)control.Close(); _controls.clear();
            if(_terminals)_terminals.Children().Clear();
            _dialog=nullptr; _status=nullptr; _terminals=nullptr;
        }
        // 投影策略与状态。Args: view 为共享协调器快照。Returns: 无。
        void Update(BootstrapView view)
        {
            if(_closed || std::none_of(view.sources.begin(),view.sources.end(),[&](const auto& source){return source.operation.operationId==_source.operationId;}))return;
            _view=std::move(view);
            std::wstring text;
            switch(_view.phase) {
            case BootstrapPhase::Probing:text=L"正在检测 Agent，未执行安装。";break;
            case BootstrapPhase::Installing:text=L"正在安装。关闭会停止本次维护；已经安装的内容不会回滚。";break;
            case BootstrapPhase::Ready:text=L"检测通过："+_view.probe.version+L"\n"+_view.probe.resolvedExecutable;break;
            case BootstrapPhase::NeedsConfirmation:text=L"请确认以下安装策略，确认前不会安装。";break;
            case BootstrapPhase::ManualRequired:text=L"此客户端需要按官方说明手动安装，完成后请选择重新检测。";break;
            case BootstrapPhase::Cancelled:text=L"已取消维护；已经安装的内容不会回滚。";break;
            default:text=_view.probe.error && _view.probe.error->code==L"RuntimeResourceMissing"?L"发行包缺少随包 Node 或维护脚本。请修复或重新解压完整发行包，不会自动安装 Node。":L"检测或安装未成功，请检查终端输出后重新检测。";break;
            }
            if(_view.phase==BootstrapPhase::Failed && _view.probe.error && _view.probe.error->code==L"UnsupportedCapability")
                text=_view.probe.error->message;
            if(_view.installation && _view.installation->strategy) {
                const auto& strategy=*_view.installation->strategy;
                text+=L"\n"+strategy.title+L"\n官方来源："+strategy.officialSource+L"\n安装范围：当前用户\n依赖与支持版本：";
                for(const auto& item:strategy.prerequisites)text+=L"\n"+item;
                for(const auto& step:strategy.steps)text+=L"\n"+step.description;
            }
            bool submitted=false; for(const auto& source:_view.sources)if(source.operation.operationId==_source.operationId)submitted=source.submitted;
            if(submitted) {
                _dialog.Hide();
                return;
            }
            _status.Text(text);
            _dialog.PrimaryButtonText(_view.phase==BootstrapPhase::Ready?L"添加 Agent":_view.phase==BootstrapPhase::NeedsConfirmation?L"确认安装":L"");
            _dialog.IsPrimaryButtonEnabled(_view.phase==BootstrapPhase::Ready || _view.phase==BootstrapPhase::NeedsConfirmation);
            _dialog.IsSecondaryButtonEnabled(_view.phase!=BootstrapPhase::Installing && _view.phase!=BootstrapPhase::Probing && _view.phase!=BootstrapPhase::Cancelled);
        }
        // 使用实际 ConPTY 执行固定脚本；控制结果只读取私有文件，stdout 原样留在终端。
        // Args: self 为 STA 生命周期，execution 为归属 DTO，cancel 为共享任务令牌，done 返回控制 JSON。Returns: 异步完成。
        static winrt::fire_and_forget Run(std::shared_ptr<DockBootstrapView> self, BootstrapExecution execution, CancelToken cancel, std::function<void(std::string)> done)
        {
            const winrt::apartment_context ui;
            using namespace winrt::Microsoft::Terminal;
            TerminalConnection::ConptyConnection connection{nullptr};
            std::string result="{}";
            try {
                if(cancel.IsCancelled()) { done(result); co_return; }
                connection=TerminalConnection::ConptyConnection{};
                winrt::Windows::Foundation::Collections::ValueSet settings;
                settings.Insert(L"commandline",winrt::box_value(DockAgentLaunch::Quote(execution.nodePath)+L" "+DockAgentLaunch::Quote(execution.scriptPath)+L" --request-file "+DockAgentLaunch::Quote(execution.requestFile)));
                settings.Insert(L"startingDirectory",winrt::box_value(execution.runtimeRoot));
                settings.Insert(L"startingTitle",winrt::box_value(L"Agent 检测与安装"));
                settings.Insert(L"initialEnvironment",winrt::box_value(winrt::hstring{execution.environment.data(),static_cast<uint32_t>(execution.environment.size())}));
                settings.Insert(L"maintenanceOwnedProcessTree",winrt::box_value(true));
                settings.Insert(L"initialRows",winrt::box_value(16u));settings.Insert(L"initialCols",winrt::box_value(90u));
                connection.Initialize(settings);
                {
                    auto terminalSettings=winrt::make<Settings::TerminalSettings>();
                    auto content=Control::CreateContent(terminalSettings.as<winrt::Microsoft::Terminal::Control::IControlSettings>(),nullptr,connection);
                    Control control{content}; control.Height(300); self->_controls.push_back(control); self->_terminals.Children().Append(control);
                }
                const auto deadline=GetTickCount64()+300000;
                while(connection.State()!=TerminalConnection::ConnectionState::Closed && connection.State()!=TerminalConnection::ConnectionState::Failed && !cancel.IsCancelled() && GetTickCount64()<deadline) {
                    co_await winrt::resume_after(std::chrono::milliseconds{100}); co_await ui;
                }
                co_await winrt::resume_background();
                connection.Close();
                if(!cancel.IsCancelled())try { result=ReadBootstrapResult(execution); }catch(...) {}
                co_await ui;
            } catch(...) {}
            try { co_await ui; } catch(...) { done(std::move(result)); co_return; }
            done(std::move(result));
            if(self->_shuttingDown)co_return;
            if(self->_closed) { for(auto& control:self->_controls)control.Close(); self->_controls.clear(); self->_terminals.Children().Clear(); }
        }
    };
}

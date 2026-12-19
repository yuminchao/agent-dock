#pragma once
#include "DockRemoteProjects.h"
#include "DockRemoteSync.h"

namespace agent_dock::remote_projects
{
    struct RemoteWindow;
    // 创建窗口独立的视图集合。Args: host 为终端区域，settings 为控件配置，sync 为共享连接。
    std::shared_ptr<RemoteWindow> CreateViews(winrt::Windows::UI::Xaml::Controls::Grid host,
        winrt::Microsoft::Terminal::Control::IControlSettings settings, std::shared_ptr<remote_sync::DockRemoteSync> sync);
    // 打开或聚焦同一运行实例。Args: window 为窗口，session 为目标，title 为标题。
    void OpenView(RemoteWindow& window, const Session& session, const std::wstring& title);
    // 分派当前连接帧。Args: window 为窗口，epoch 为连接代号，frame 为协议正文。
    void Receive(RemoteWindow& window, uint64_t epoch, const std::string& frame);
    // Args: window 为当前窗口，close 表示控制消息溢出时撤销全部视图。
    void RecoverViews(RemoteWindow& window, bool close);
    // 跨窗口释放项目。Args: key 为移除的项目。
    void RemoveViews(const ProjectKey& key);
    // 切回本地内容并保留订阅。Args: window 为当前窗口。
    void HideViews(RemoteWindow& window);
}

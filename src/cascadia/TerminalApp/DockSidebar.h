// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
#pragma once
#include "winrt/Microsoft.UI.Xaml.Controls.h"
#include "DockSidebar.g.h"
namespace winrt::TerminalApp::implementation
{
    struct DockSidebar : DockSidebarT<DockSidebar>
    {
        // 初始化原生侧栏视图及其命名控件。
        // Returns: 控件可供宿主绑定项目、客户端及会话。
        // Raises: Windows Runtime 或 XAML 初始化错误。
        DockSidebar();
    };
}
namespace winrt::TerminalApp::factory_implementation
{
    BASIC_FACTORY(DockSidebar);
}

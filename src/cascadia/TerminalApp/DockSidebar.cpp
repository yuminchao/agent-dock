// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
#include "pch.h"
#include "DockSidebar.h"
#include "DockSidebar.g.cpp"
namespace winrt::TerminalApp::implementation
{
    // 加载原生侧栏 XAML；交互和模型由宿主接入。
    // Raises: Windows Runtime 或 XAML 初始化错误。
    DockSidebar::DockSidebar()
    {
        InitializeComponent();
    }
}

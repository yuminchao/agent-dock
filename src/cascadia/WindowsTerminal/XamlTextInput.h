// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <windows.h>

namespace agent_dock
{
    // 判断消息是否为普通或系统按键的按下/松开消息。
    // Args: message 为原生窗口消息编号。Returns: 是否为按下/松开消息。
    [[nodiscard]] constexpr bool IsTextInputKeyMessage(const UINT message) noexcept
    {
        return message == WM_KEYDOWN || message == WM_KEYUP ||
               message == WM_SYSKEYDOWN || message == WM_SYSKEYUP;
    }

    // 筛选由 XAML 文本编辑器预处理的导航、编辑键和 Ctrl 快捷键。
    // Args: message 为原生消息编号，key 为虚拟键，ctrlDown 与 altDown 为修饰键状态。
    // Returns: 是否应交给 XAML 预处理，返回 false 时走标准消息翻译和分派。
    [[nodiscard]] constexpr bool ShouldPreTranslateTextKey(const UINT message, const WPARAM key,
                                                          const bool ctrlDown, const bool altDown) noexcept
    {
        if (!IsTextInputKeyMessage(message) || key == VK_PROCESSKEY || (ctrlDown && altDown))
        {
            return false;
        }

        switch (key)
        {
        case VK_TAB:
        case VK_RETURN:
        case VK_ESCAPE:
        case VK_BACK:
        case VK_DELETE:
        case VK_INSERT:
        case VK_HOME:
        case VK_END:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_LEFT:
        case VK_RIGHT:
        case VK_UP:
        case VK_DOWN:
        case VK_APPS:
            return true;
        default:
            return ctrlDown;
        }
    }
}

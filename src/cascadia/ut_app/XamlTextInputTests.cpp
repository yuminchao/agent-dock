// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"
#include "../WindowsTerminal/XamlTextInput.h"

namespace TerminalAppLocalTests
{
    class XamlTextInputTests
    {
        TEST_CLASS(XamlTextInputTests);

        TEST_METHOD(PrintableKeysReachTranslateMessage)
        {
            using agent_dock::ShouldPreTranslateTextKey;

            // Shift 组合使用相同的数字和 OEM 虚拟键，字符由当前键盘布局决定。
            for (WPARAM key = '0'; key <= '9'; ++key)
            {
                VERIFY_IS_FALSE(ShouldPreTranslateTextKey(WM_KEYDOWN, key, false, false));
                VERIFY_IS_FALSE(ShouldPreTranslateTextKey(WM_KEYUP, key, false, false));
            }
            for (WPARAM key = VK_NUMPAD0; key <= VK_NUMPAD9; ++key)
            {
                VERIFY_IS_FALSE(ShouldPreTranslateTextKey(WM_KEYDOWN, key, false, false));
            }
            for (const WPARAM key : { 'A', 'Z' })
            {
                VERIFY_IS_FALSE(ShouldPreTranslateTextKey(WM_KEYDOWN, key, false, false));
            }
            VERIFY_IS_FALSE(ShouldPreTranslateTextKey(WM_KEYDOWN, VK_SPACE, false, false));
            for (const WPARAM key : { VK_OEM_1, VK_OEM_2, VK_OEM_3, VK_OEM_4, VK_OEM_5, VK_OEM_6,
                                      VK_OEM_7, VK_OEM_8, VK_OEM_102, VK_OEM_PLUS, VK_OEM_MINUS,
                                      VK_OEM_COMMA, VK_OEM_PERIOD, VK_ADD, VK_SUBTRACT, VK_MULTIPLY,
                                      VK_DIVIDE, VK_DECIMAL })
            {
                VERIFY_IS_FALSE(ShouldPreTranslateTextKey(WM_KEYDOWN, key, false, false));
            }
        }

        TEST_METHOD(CharactersAndImeMessagesReachDispatchMessage)
        {
            using agent_dock::ShouldPreTranslateTextKey;

            for (const UINT message : { WM_CHAR, WM_DEADCHAR, WM_SYSCHAR, WM_SYSDEADCHAR, WM_UNICHAR,
                                        WM_IME_STARTCOMPOSITION, WM_IME_COMPOSITION, WM_IME_ENDCOMPOSITION,
                                        WM_IME_CHAR, WM_IME_KEYDOWN, WM_IME_KEYUP })
            {
                VERIFY_IS_FALSE(ShouldPreTranslateTextKey(message, 'A', true, false));
            }
            VERIFY_IS_FALSE(ShouldPreTranslateTextKey(WM_KEYDOWN, VK_PROCESSKEY, false, false));
            VERIFY_IS_FALSE(ShouldPreTranslateTextKey(WM_KEYDOWN, VK_PROCESSKEY, true, false));
            VERIFY_IS_FALSE(ShouldPreTranslateTextKey(WM_KEYDOWN, 'Q', true, true));
            VERIFY_IS_FALSE(ShouldPreTranslateTextKey(WM_SYSKEYDOWN, VK_OEM_PLUS, true, true));
        }

        TEST_METHOD(EditingKeysAndControlShortcutsReachXamlPreTranslation)
        {
            using agent_dock::ShouldPreTranslateTextKey;

            for (const WPARAM key : { VK_TAB, VK_RETURN, VK_ESCAPE, VK_BACK, VK_DELETE, VK_INSERT,
                                      VK_HOME, VK_END, VK_PRIOR, VK_NEXT, VK_LEFT, VK_RIGHT,
                                      VK_UP, VK_DOWN, VK_APPS })
            {
                VERIFY_IS_TRUE(ShouldPreTranslateTextKey(WM_KEYDOWN, key, false, false));
                VERIFY_IS_TRUE(ShouldPreTranslateTextKey(WM_KEYUP, key, false, false));
            }
            for (const WPARAM key : { 'A', 'C', 'V', 'X', 'Z', 'Y' })
            {
                VERIFY_IS_TRUE(ShouldPreTranslateTextKey(WM_KEYDOWN, key, true, false));
                VERIFY_IS_TRUE(ShouldPreTranslateTextKey(WM_KEYUP, key, true, false));
            }
            VERIFY_IS_TRUE(ShouldPreTranslateTextKey(WM_SYSKEYDOWN, VK_LEFT, false, true));
            VERIFY_IS_TRUE(ShouldPreTranslateTextKey(WM_SYSKEYUP, VK_LEFT, false, true));
        }
    };
}

#pragma once
#include <windows.h>
#include <windows.ui.xaml.hosting.desktopwindowxamlsource.h>

// 自有线程窗口的非物理消息输入，不修改全局前台、光标或用户键盘状态。
// Args: child 为当前线程的 XAML HWND；native 为其 Native2 接口。
// Returns: 消息是否完成路由。Raises: 无。
inline bool OwnWindowMessage(HWND child, IDesktopWindowXamlSourceNative2* native, UINT kind, WPARAM key, LPARAM data)
{
    DWORD process{};
    if(!native || GetWindowThreadProcessId(child,&process)!=GetCurrentThreadId() || process!=GetCurrentProcessId())return false;
    const auto focused=GetFocus();
    if(focused && IsChild(child,focused) && GetWindowThreadProcessId(focused,&process)==GetCurrentThreadId() && process==GetCurrentProcessId())child=focused;
    MSG message{};message.hwnd=child;message.message=kind;message.wParam=key;message.lParam=data;message.time=GetTickCount();
    BOOL handled{};
    if(FAILED(native->PreTranslateMessage(&message,&handled)))return false;
    if(!handled){TranslateMessage(&message);DispatchMessageW(&message);}
    return true;
}

// 仅在当前线程临时设置修饰键，路由完成后恢复原始状态。
// Args: value 为虚拟键；shift 为 Shift 修饰。Returns: 两条消息是否路由。Raises: 无。
inline bool OwnWindowKey(HWND child, IDesktopWindowXamlSourceNative2* native, WORD value, bool shift=false)
{
    BYTE saved[256]{};if(!GetKeyboardState(saved))return false;
    BYTE state[256]{};state[value]=0x80;if(shift)state[VK_SHIFT]=state[VK_LSHIFT]=0x80;
    if(!SetKeyboardState(state))return false;
    const LPARAM scan=static_cast<LPARAM>(MapVirtualKeyW(value,MAPVK_VK_TO_VSC))<<16;
    const bool down=OwnWindowMessage(child,native,WM_KEYDOWN,value,scan|1);
    state[value]=0;SetKeyboardState(state);
    const bool up=OwnWindowMessage(child,native,WM_KEYUP,value,scan|1|0xc0000000);
    const bool restored=SetKeyboardState(saved)!=FALSE;
    return down && up && restored;
}

#pragma once
#include <string_view>

namespace agent_dock
{
    // 仅保留命令前缀长度，不保留任何提示词正文。
    class DockResumeCommand
    {
        size_t _prefix{};
        bool _uncertain{};
        static constexpr std::wstring_view Command{L"/resume"};
    public:
        // 重置空行状态。Args: 无。 Returns: 无。 Raises: 无。
        void Reset() noexcept { _prefix = 0; _uncertain = false; }
        // 光标移动、历史或未知编辑后停止推断。Args: 无。 Returns: 无。 Raises: 无。
        void Uncertain() noexcept { _prefix = 0; _uncertain = true; }
        // 仅跟踪精确前缀；不保存其他输入。Args: ch: 输入字符。 Returns: 无。 Raises: 无。
        void Character(wchar_t ch) noexcept
        {
            if (ch == 3 || ch == 21 || ch == L'\r' || ch == L'\n') { Reset(); return; }
            if (_uncertain) return;
            if (ch == 8 || ch == 127) { if (_prefix) --_prefix; return; }
            if (_prefix < Command.size() && ch == Command[_prefix]) ++_prefix;
            else Uncertain();
        }
        // 提交后开始新的空行，只有完整命令匹配。Args: 无。 Returns: 是否拦截。 Raises: 无。
        bool Submit() noexcept { const auto match = !_uncertain && _prefix == Command.size(); Reset(); return match; }
        // 只拦截末尾一个换行的精确命令，失败不修改状态。
        // Args: text: 将发送的文本。 Returns: 是否拦截。 Raises: 无。
        bool InterceptText(std::wstring_view text) noexcept
        {
            if (_uncertain || text.empty()) return false;
            if (text.ends_with(L"\r\n")) text.remove_suffix(2);
            else if (text.back() == L'\r' || text.back() == L'\n') text.remove_suffix(1);
            else return false;
            if (text != Command.substr(_prefix)) return false;
            Reset(); return true;
        }
        // 粘贴文本不包含换行时逐字跟踪；多行内容一律视为不确定。
        // Args: text: 输入文本。 Returns: 无。 Raises: 无。
        void Text(std::wstring_view text) noexcept
        {
            if (text.find_first_of(L"\r\n") != std::wstring_view::npos) { Uncertain(); return; }
            for (const auto ch : text) Character(ch);
        }
    };
}

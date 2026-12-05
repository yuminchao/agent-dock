#include "pch.h"
#include "../TerminalControl/DockResumeCommand.h"

namespace ControlUnitTests
{
    class DockResumeCommandTests
    {
        TEST_CLASS(DockResumeCommandTests);
        // 只匹配精确命令，支持已确认前缀内的退格，不保存其他输入。
        // Args: 无。 Returns: 断言结果。 Raises: 测试断言错误。
        TEST_METHOD(ExactCommandAndBackspace)
        {
            agent_dock::DockResumeCommand command;
            command.Text(L"/resume"); VERIFY_IS_TRUE(command.Submit()); VERIFY_IS_FALSE(command.Submit());
            command.Text(L"/resume arg"); VERIFY_IS_FALSE(command.Submit());
            command.Text(L"/resume"); command.Character(8); command.Character(L'e'); VERIFY_IS_TRUE(command.Submit());
            command.Text(L"/resumx"); command.Character(8); command.Character(L'e'); VERIFY_IS_FALSE(command.Submit());
        }
        // 历史、光标和多行粘贴均禁止推断；显式清空后恢复匹配。
        // Args: 无。 Returns: 断言结果。 Raises: 测试断言错误。
        TEST_METHOD(UncertainInputAndExplicitReset)
        {
            agent_dock::DockResumeCommand command;
            command.Text(L"/resume"); command.Uncertain(); VERIFY_IS_FALSE(command.Submit());
            command.Text(L"secret prompt"); command.Character(21); command.Text(L"/resume"); VERIFY_IS_TRUE(command.Submit());
            command.Text(L"/resume"); command.Character(3); VERIFY_IS_FALSE(command.Submit());
            command.Text(L"other\n/resume"); VERIFY_IS_FALSE(command.Submit());
        }
        // 精确粘贴在换行执行前拦截，带其他文本的粘贴必须原样传递。
        // Args: 无。 Returns: 断言结果。 Raises: 测试断言错误。
        TEST_METHOD(PasteRequiresOnlyExactCommand)
        {
            agent_dock::DockResumeCommand command;
            VERIFY_IS_TRUE(command.InterceptText(L"/resume\r\n"));
            VERIFY_IS_FALSE(command.InterceptText(L"/resume\nother"));
            command.Text(L"prefix"); VERIFY_IS_FALSE(command.InterceptText(L"/resume\n"));
            command.Reset(); command.Text(L"/res"); VERIFY_IS_TRUE(command.InterceptText(L"ume\n"));
            VERIFY_IS_FALSE(command.InterceptText(L"/resume"));
        }
    };
}

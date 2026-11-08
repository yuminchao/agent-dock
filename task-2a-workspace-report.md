# Task 2a：工作区内存登记报告

本轮仅实现 DockTypes 和 DockStore 的工作区内存登记；构造路径保留但不读写 JSON。客户端、会话及持久化不在此轮，Task 2 尚未完成。

## 实现

使用 CreateFileW 打开真实目录，通过 GetFileInformationByHandleEx(FileIdInfo) 的卷序列号及文件标识去重；使用 GetFinalPathNameByHandleW 获取规范路径，CoCreateGuid 生成工作区 ID。空名称或非目录明确失败。返回列表快照。

## 验证记录

环境：Import-Module ./tools/OpenConsole.psm1；Set-MsbuildDevEnvironment；PATH 加 C:\Program Files\dotnet；VCPKG_ROOT=C:\Users\NUC\.codex\deps\agent-dock-vcpkg；VCPKG_DISABLE_METRICS=1。

构建命令：msbuild src/cascadia/ut_app/TerminalApp.UnitTests.vcxproj /p:SolutionDir="$PWD\" /p:Configuration=Debug /p:Platform=x64 /v:minimal。

最初工程注册脚本错误地替换了 ProjectReference 内的 Project 闭合标签，引起 MSB3107。已从 HEAD 重建该工程文件并仅在根闭合前注册一次，XML 解析成功。该失败不算行为 RED。

真实 RED：stub 构建成功后执行 packages/Microsoft.Taef.10.100.251104001/build/Binaries/x64/te.exe bin/x64/Debug/UnitTests_TerminalApp/Terminal.App.Unit.Tests.dll /select:@Name='*DockStoreTests*'；捕获 std::exception: stub，Total=1 Passed=0 Failed=1。详见 task-2a-red-test.log。

GREEN：同一构建命令退出 0；focused 测试 Total=1 Passed=1 Failed=0；完整 ut_app Total=52 Passed=52 Failed=0。详见 task-2a-green.log、task-2a-green-test.log、task-2a-all-test.log。

最终 fixture 使用 GUID 随机临时目录及 scope_exit 清理，覆盖默认空、\. 别名、大小写别名、两个不同目录、空名称、缺失目录、未写状态文件。大小写测试在当前 Windows 默认不区分大小写的临时目录验证；生产代码不转换路径大小写。目录 junction 由实际文件身份自然去重，本轮未单独创建 junction 测试。

工程 XML 解析和 git diff --check 通过。仅本地提交，不 push；提交标识由交付消息记录。

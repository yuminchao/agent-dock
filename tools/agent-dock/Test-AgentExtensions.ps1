# 在独立目录编译并运行 Agent 扩展扫描测试。Args: 无。Returns: 测试结果。Raises: 编译或断言失败。
$ErrorActionPreference = 'Stop'
$repository = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
Import-Module (Join-Path $repository 'tools/OpenConsole.psm1') -Force
Set-MsbuildDevEnvironment
$testDirectory = Join-Path $repository ('obj/agent-extensions-tests/' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testDirectory | Out-Null
$dependencies = Join-Path $repository 'obj/x64/vcpkg/x64-windows-static'
$executable = Join-Path $testDirectory 'AgentExtensionsTests.exe'
& cl.exe /nologo /std:c++20 /EHsc /MT /utf-8 /W4 "/I$dependencies/include" (Join-Path $PSScriptRoot 'AgentExtensionsTests.cpp') "/Fe:$executable" "/Fo:$testDirectory/" /link "$dependencies/lib/jsoncpp.lib" RuntimeObject.lib
if ($LASTEXITCODE -ne 0) { throw '扫描测试编译失败' }
& $executable (Join-Path $testDirectory 'fixture')
if ($LASTEXITCODE -ne 0) { throw '扫描测试失败' }
Write-Output 'Agent 扩展扫描测试通过'

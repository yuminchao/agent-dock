#Requires -Version 7.4
<#
.SYNOPSIS
编译并运行真实 Win32 ConPTY runner 验证。
.DESCRIPTION
Args: RuntimeDirectory 为包含固定 Node、runner 与测试资源的完整布局。Returns: 编译或测试真实退出码。Raises: 缺少编译器或固定 Node 时失败。
#>
param([string]$RuntimeDirectory)
$ErrorActionPreference='Stop'
$repo=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if(!$RuntimeDirectory){$RuntimeDirectory=Join-Path $repo 'bin/x64/Debug/WindowsTerminal'};$RuntimeDirectory=[IO.Path]::GetFullPath($RuntimeDirectory)
Set-Location $repo
Import-Module ./tools/OpenConsole.psm1 -Force
Set-MsbuildDevEnvironment
& cl.exe /nologo /std:c++20 /EHsc /utf-8 (Join-Path $RuntimeDirectory 'cli-runtime/tests/fixtures/conpty-native.cpp') /Fo:obj/task8c3-conpty-native.obj /Fe:obj/task8c3-conpty-native.exe *> obj/task8c3-conpty-build.log
if($LASTEXITCODE){exit $LASTEXITCODE}
& (Join-Path $RuntimeDirectory 'runtime/node/node.exe') --test (Join-Path $RuntimeDirectory 'cli-runtime/tests/conpty-native.test.mjs') *> obj/task8c3-conpty-final.log
$code=$LASTEXITCODE
Set-Content obj/task8c3-conpty-final.exit $code
Get-Content obj/task8c3-conpty-final.log
exit $code

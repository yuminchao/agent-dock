#Requires -Version 7.4
<#
.SYNOPSIS
在独立桌面 XAML 宿主中验证侧栏树重建，使用真实 WinUI DLL。
.DESCRIPTION
Args:
    RuntimeDirectory: 已构建的完整原生运行目录。
    UnsafeOriginalOrder: 使用原始顺序验证访问冲突，不用于正常通过检查。
    LegacyContentPresenter: 使用旧内容模板验证混合节点刷新后的文字串位，预期非零退出。
Returns:
    测试通过时为零；编译、初始化、断言或访问冲突时非零。日志写入仓库 obj 子目录。
Raises:
    缺少运行文件、编译失败或测试超时。
#>
[CmdletBinding()]
param([string]$RuntimeDirectory, [switch]$UnsafeOriginalOrder, [switch]$LegacyContentPresenter)
$ErrorActionPreference = 'Stop'
$repository = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (!$RuntimeDirectory) { $RuntimeDirectory = Join-Path $repository 'bin/x64/Debug/WindowsTerminal' }
$runtime = [IO.Path]::GetFullPath($RuntimeDirectory)
if (!(Test-Path -LiteralPath (Join-Path $runtime 'WindowsTerminal.exe'))) { throw '需要已构建的完整原生运行目录' }
$testDirectory = Join-Path $repository ('obj/tree-selection-regression/' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testDirectory | Out-Null
Import-Module (Join-Path $repository 'tools/OpenConsole.psm1') -Force
Set-MsbuildDevEnvironment
$manifest = Join-Path $testDirectory 'test.manifest'
& mt.exe '-nologo' ('-inputresource:' + (Join-Path $runtime 'WindowsTerminal.exe') + ';#1') ('-out:' + $manifest)
if ($LASTEXITCODE -ne 0) { throw '提取运行时激活清单失败' }
Get-ChildItem -LiteralPath $runtime -File | Where-Object Extension -In '.dll', '.pri', '.xbf' |
    Copy-Item -Destination $testDirectory
$executable = Join-Path $testDirectory 'TreeSelectionRegression.exe'
$include = Join-Path $repository 'src/cascadia/TerminalApp/Generated Files'
& cl.exe /nologo /std:c++20 /EHsc /utf-8 /DDOCK_PRESENTER_STANDALONE /I $include (Join-Path $PSScriptRoot 'TreeSelectionRegression.cpp') (Join-Path $repository 'src/cascadia/TerminalApp/DockSidebarPresenter.cpp') (Join-Path $repository 'src/cascadia/TerminalApp/DockSessionState.cpp') `
    ('/Fe:' + $executable) ('/Fo:' + $testDirectory + '/') /link windowsapp.lib user32.lib `
    /manifest:embed ('/manifestinput:' + $manifest) > (Join-Path $testDirectory 'build.log') 2>&1
if ($LASTEXITCODE -ne 0) { Get-Content (Join-Path $testDirectory 'build.log') -Tail 12; throw '回归测试编译失败' }
$parameters = @{
    FilePath = $executable; PassThru = $true; WindowStyle = 'Hidden'
    RedirectStandardOutput = (Join-Path $testDirectory 'run.log')
    RedirectStandardError = (Join-Path $testDirectory 'error.log')
}
if ($UnsafeOriginalOrder) { $parameters.ArgumentList = '--unsafe' }
elseif ($LegacyContentPresenter) { $parameters.ArgumentList = '--legacy-presenter' }
$testProcess = Start-Process @parameters
if (!$testProcess.WaitForExit(60000))
{
    Stop-Process -Id $testProcess.Id
    throw "测试超时，日志：$testDirectory"
}
Get-Content (Join-Path $testDirectory 'run.log')
Get-Content (Join-Path $testDirectory 'error.log') -Tail 4
[pscustomobject]@{ExitCode=$testProcess.ExitCode;Logs=$testDirectory;Unsafe=[bool]$UnsafeOriginalOrder} | ConvertTo-Json
exit $testProcess.ExitCode

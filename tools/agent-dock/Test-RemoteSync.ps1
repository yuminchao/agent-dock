<#
.SYNOPSIS
在隔离目录编译并运行远程同步配置模型与 Windows 凭据管理单元测试。
.DESCRIPTION
Args: 无。
Returns: 原生测试退出码及隔离日志路径。
Raises: 缺少依赖目录、编译失败或测试断言失败。
#>
$ErrorActionPreference = 'Stop'
$repository = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$testDirectory = Join-Path $repository ('obj/remote-sync-tests/' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testDirectory | Out-Null

# 兼容 PowerShell 7+ 与 Windows PowerShell 5.1 初始化 MSVC x64 编译环境。
if ($PSVersionTable.PSVersion.Major -ge 7)
{
    Import-Module (Join-Path $repository 'tools/OpenConsole.psm1') -Force
    Set-MsbuildDevEnvironment
}
else
{
    $vswhereCandidates = @(
        (Join-Path $repository 'packages/vswhere/2.6.7/tools/vswhere.exe'),
        (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe')
    )
    $vswhere = $vswhereCandidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if (-not $vswhere) { throw '未找到 vswhere.exe，无法初始化 MSVC 编译环境' }
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vsPath) { throw '未找到已安装的 Visual Studio C++ 工具链' }
    $devShellModule = Join-Path $vsPath 'Common7/Tools/Microsoft.VisualStudio.DevShell.dll'
    Import-Module -Name $devShellModule -Force
    Enter-VsDevShell -VsInstallPath $vsPath -SkipAutomaticLocation -DevCmdArguments '-arch=x64' | Out-Null
}

$vcpkgInclude = Join-Path $repository 'obj/x64/vcpkg/x64-windows-static/include'
$vcpkgLib = Join-Path $repository 'obj/x64/vcpkg/x64-windows-static/lib/jsoncpp.lib'
$wilInclude = Get-ChildItem -Path (Join-Path $repository 'packages') -Directory -Filter 'Microsoft.Windows.ImplementationLibrary*' |
    ForEach-Object { Join-Path $_.FullName 'include' } |
    Where-Object { Test-Path -LiteralPath $_ } |
    Select-Object -First 1

if (-not (Test-Path -LiteralPath (Join-Path $vcpkgInclude 'json/json.h'))) { throw "缺少 jsoncpp 头文件：$vcpkgInclude" }
if (-not (Test-Path -LiteralPath $vcpkgLib)) { throw "缺少 jsoncpp 静态库：$vcpkgLib" }
if (-not $wilInclude) { throw '缺少 WIL 头文件目录' }

$remoteSyncCpp = Join-Path $repository 'src/cascadia/TerminalApp/DockRemoteSync.cpp'
$executable = Join-Path $testDirectory 'RemoteSyncTests.exe'
$buildLog = Join-Path $testDirectory 'build.log'
& cl.exe /nologo /std:c++20 /EHsc /MT /utf-8 /W4 `
    "/I$vcpkgInclude" `
    "/I$wilInclude" `
    (Join-Path $PSScriptRoot 'RemoteSyncTests.cpp') `
    $remoteSyncCpp `
    ('/Fe:' + $executable) `
    ('/Fo:' + $testDirectory + '/') `
    /link $vcpkgLib winhttp.lib Advapi32.lib Ole32.lib Shell32.lib RuntimeObject.lib *> $buildLog
if ($LASTEXITCODE -ne 0)
{
    Get-Content -LiteralPath $buildLog -Tail 20
    throw '远程同步单元测试编译失败'
}

$runLog = Join-Path $testDirectory 'run.log'
& $executable (Join-Path $testDirectory 'fixture') *> $runLog
$result = $LASTEXITCODE
Get-Content -LiteralPath $runLog
[pscustomobject]@{ ExitCode = $result; Logs = $testDirectory }
exit $result

#Requires -Version 7.4
<#
.SYNOPSIS
在专用 runtime 内运行无需安装的真实终端控件迁移测试。
.DESCRIPTION
Args: RuntimeDirectory 为专门复制的完整运行库，不可指向用户运行目录；Configuration 选择同配置测试 DLL；UseRuntimeComponents 保留该副本的包内组件。
Returns: 返回原生探针退出码，保存编译和运行日志。
Raises: 编译失败、缺少依赖或超过 60 秒（维护矩阵120秒）时失败。
#>
param([ValidateSet('Debug','Release')][string]$Configuration='Debug',[switch]$UseRuntimeComponents,[string]$RuntimeDirectory='obj/task8c3-ui-runtime',[switch]$Page,[switch]$Quick,[switch]$DuringConfirm,[switch]$CrossThread,[switch]$Bootstrap,[switch]$Views,[switch]$Chat)
$ErrorActionPreference='Stop'
$repo=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$runtime=[IO.Path]::GetFullPath((Join-Path $repo $RuntimeDirectory))
if(!$runtime.StartsWith((Join-Path $repo 'obj')+[IO.Path]::DirectorySeparatorChar)){throw '仅允许专用 obj 测试目录'}
Import-Module (Join-Path $repo 'tools/OpenConsole.psm1') -Force
Set-MsbuildDevEnvironment
$manifest=Join-Path $runtime 'probe.manifest'
& mt.exe -nologo ('-inputresource:'+(Join-Path $runtime 'WindowsTerminal.exe')+';#1') ('-out:'+$manifest)
if($LASTEXITCODE){throw '提取清单失败'}
Copy-Item (Join-Path $repo "bin/x64/$Configuration/UnitTests_TerminalApp/Terminal.App.Unit.Tests.dll"),(Join-Path $repo "bin/x64/$Configuration/UnitTests_TerminalApp/Terminal.App.Unit.Tests.pdb") $runtime -Force
# 激活清单会加载组件 DLL；同步本次产物，避免只刷新测试 DLL 后误测旧控件。
if(!$UseRuntimeComponents){foreach($component in @('Microsoft.Terminal.Control','TerminalConnection','TerminalApp')){
    $componentDirectory=Join-Path $repo "bin/x64/$Configuration/$component"
    Get-ChildItem $componentDirectory -File | Where-Object Extension -in @('.dll','.pdb') | Copy-Item -Destination $runtime -Force
}
}
Get-ChildItem (Join-Path $repo 'packages/Microsoft.Taef.10.100.251104001/build/Binaries/x64') -Filter '*.dll' | Copy-Item -Destination $runtime -Force
$exe=Join-Path $runtime 'NativeControlProbe.exe'
& cl.exe /nologo /EHsc /utf-8 (Join-Path $PSScriptRoot 'NativeControlProbe.cpp') ('/Fe:'+$exe) ('/Fo:'+(Join-Path $runtime 'probe.obj')) /link dbghelp.lib /manifest:embed ('/manifestinput:'+$manifest) *> (Join-Path $runtime 'build.log')
if($LASTEXITCODE){throw '探针编译失败'}
$prefix=if($Chat){'chat'}elseif($Views){'views'}elseif($Bootstrap){'bootstrap'}elseif($CrossThread){'threads'}elseif($DuringConfirm){'confirm'}elseif($Quick){'quick'}elseif($Page){'page'}else{'control'}
$parameters=@{FilePath=$exe;WorkingDirectory=$runtime;WindowStyle='Hidden';PassThru=$true;RedirectStandardOutput=(Join-Path $runtime ($prefix+'.log'));RedirectStandardError=(Join-Path $runtime ($prefix+'.error.log'))}
if($Chat){$parameters.ArgumentList='--chat'}elseif($Views){$parameters.ArgumentList='--views'}elseif($Bootstrap){$parameters.ArgumentList='--bootstrap'}elseif($CrossThread){$parameters.ArgumentList='--threads'}elseif($DuringConfirm){$parameters.ArgumentList='--confirm'}elseif($Quick){$parameters.ArgumentList='--quick'}elseif($Page){$parameters.ArgumentList='--page'}
$chatDriver=Join-Path $runtime 'cli-runtime/codex-chat-driver.mjs'
$originalChatDriver=if($Chat){[IO.File]::ReadAllBytes($chatDriver)}
try {
    if($Chat){Copy-Item -LiteralPath (Join-Path $repo 'src/agent-dock/cli-runtime/tests/fixtures/chat-page-driver.mjs') -Destination $chatDriver -Force}
    $process=Start-Process @parameters
    if(!$process.WaitForExit($(if($Bootstrap -or $Page){120000}else{60000}))){$process.Kill($true);throw '探针超时'}
} finally {
    if($Chat){[IO.File]::WriteAllBytes($chatDriver,[byte[]]$originalChatDriver)}
}
$code=$process.ExitCode
Set-Content (Join-Path $runtime ($prefix+'.exit')) $code
Get-Content (Join-Path $runtime ($prefix+'.log'))
exit $code

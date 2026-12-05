#Requires -Version 7.4
<#
.SYNOPSIS
准备完整组件测试依赖并运行已构建的 x64 TerminalApp 测试。
.DESCRIPTION
Args:
    Configuration: 与被测产物一致的 Debug 或 Release。
    Selection: TAEF 查询，默认运行整个 TerminalApp 测试程序集。
    LogDirectory: 新建或空的日志目录，默认位于本树 obj/agent-dock-test-runs。
    TimeoutSeconds: 单次测试进程总期限。
Returns:
    写入依赖哈希、输出和真实退出码；以测试退出码结束。
Raises:
    缺少构建产物、目录非空、依赖复制失败或超时时报错。超时仅终止本脚本创建的进程树。
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug','Release')][string]$Configuration='Debug',
    [string]$Selection="@Name='*'",
    [string]$LogDirectory,
    [ValidateRange(10,3600)][int]$TimeoutSeconds=600
)
$ErrorActionPreference='Stop'
$repository=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if(!$LogDirectory){$LogDirectory=Join-Path $repository ('obj/agent-dock-test-runs/'+[guid]::NewGuid().ToString('N'))}
$destination=[IO.Path]::GetFullPath($LogDirectory)
if(Test-Path -LiteralPath $destination){
    $item=Get-Item -LiteralPath $destination -Force
    if(!$item.PSIsContainer-or($item.Attributes-band[IO.FileAttributes]::ReparsePoint)-or@(Get-ChildItem -LiteralPath $destination -Force).Count){throw '日志目录必须是新目录或非链接空目录'}
}
$tool=Join-Path $repository 'packages/Microsoft.Taef.10.100.251104001/build/Binaries/x64'
$assembly=Join-Path $repository "bin/x64/$Configuration/UnitTests_TerminalApp/Terminal.App.Unit.Tests.dll"
$component=Join-Path $repository "bin/x64/$Configuration/TerminalConnection/TerminalConnection.dll"
$hostSource=Join-Path $repository "bin/x64/$Configuration/OpenConsole.exe"
$hostTarget=Join-Path (Split-Path $component -Parent) 'OpenConsole.exe'
$pri=Join-Path $repository "bin/x64/$Configuration/WindowsTerminal/resources.pri"
foreach($file in @((Join-Path $tool 'te.exe'),$assembly,$component,$hostSource,$pri)){
    if(!(Test-Path -LiteralPath $file -PathType Leaf)){throw "缺少 $file；先构建对应配置 portable 布局及 TerminalApp.UnitTests"}
}
if((Get-Item -LiteralPath (Split-Path $component -Parent)).Attributes-band[IO.FileAttributes]::ReparsePoint){throw '组件输出目录不能是链接'}
if((Test-Path -LiteralPath $hostTarget)-and((Get-Item -LiteralPath $hostTarget -Force).Attributes-band[IO.FileAttributes]::ReparsePoint)){throw '组件宿主文件不能是链接'}
$hostHash=(Get-FileHash -LiteralPath $hostSource -Algorithm SHA256).Hash
if(!(Test-Path -LiteralPath $hostTarget)-or(Get-FileHash -LiteralPath $hostTarget -Algorithm SHA256).Hash-ne$hostHash){
    Copy-Item -LiteralPath $hostSource -Destination $hostTarget -Force
}
if((Get-FileHash -LiteralPath $hostTarget -Algorithm SHA256).Hash-ne$hostHash){throw 'ConPTY 宿主副本哈希不一致'}
New-Item -ItemType Directory -Path $destination -Force|Out-Null
$runner=Join-Path $destination 'runner'
New-Item -ItemType Directory -Path $runner|Out-Null
Get-ChildItem -LiteralPath $tool -Force|Copy-Item -Destination $runner -Recurse
Copy-Item -LiteralPath $pri -Destination (Join-Path $runner 'resources.pri')
$te=Join-Path $runner 'te.exe'
if((Get-FileHash -LiteralPath $te).Hash-ne(Get-FileHash -LiteralPath (Join-Path $tool 'te.exe')).Hash){throw 'TAEF 副本哈希不一致'}
$identities=foreach($file in @($te,$assembly,$component,$hostTarget,(Join-Path $runner 'resources.pri'))){
    [ordered]@{path=$file;sha256=(Get-FileHash -LiteralPath $file).Hash;bytes=(Get-Item -LiteralPath $file).Length}
}
[ordered]@{selection=$Selection;files=@($identities);startedUtc=[DateTime]::UtcNow.ToString('o')}|ConvertTo-Json -Depth 5|Set-Content (Join-Path $destination 'inputs.json')
$start=[Diagnostics.ProcessStartInfo]::new()
$start.FileName=$te
$start.WorkingDirectory=$repository
$start.UseShellExecute=$false
$start.CreateNoWindow=$true
$start.RedirectStandardOutput=$true
$start.RedirectStandardError=$true
$start.ArgumentList.Add('/inproc')
$start.ArgumentList.Add($assembly)
$start.ArgumentList.Add('/select:'+$Selection)
$history=Join-Path $repository 'src/agent-dock/history-service/target/release/history-service.exe'
if(!$start.Environment.ContainsKey('AGENT_DOCK_HISTORY_CANCEL_TEST_EXE')-and(Test-Path -LiteralPath $history)){
    $start.Environment['AGENT_DOCK_HISTORY_CANCEL_TEST_EXE']=$history
}
$testProcess=[Diagnostics.Process]::new()
$testProcess.StartInfo=$start
if(!$testProcess.Start()){throw '无法启动 TAEF'}
$stdout=$testProcess.StandardOutput.ReadToEndAsync()
$stderr=$testProcess.StandardError.ReadToEndAsync()
$deadline=[DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
try{
    while(!$testProcess.WaitForExit(1000)){
        if([DateTime]::UtcNow-ge$deadline){$testProcess.Kill($true);$testProcess.WaitForExit();throw '测试进程超过指定总期限'}
    }
    $code=$testProcess.ExitCode
    [IO.File]::WriteAllText((Join-Path $destination 'tests.log'),$stdout.GetAwaiter().GetResult()+$stderr.GetAwaiter().GetResult())
    Set-Content (Join-Path $destination 'tests.exit') $code
    Write-Output "测试输出：$destination"
    Get-Content (Join-Path $destination 'tests.log') -Tail 8
}finally{$testProcess.Dispose()}
exit $code

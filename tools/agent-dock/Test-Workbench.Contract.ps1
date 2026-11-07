#Requires -Version 7.4
<#
.SYNOPSIS
在隔离进程中用受控依赖验证真实包装器的模块失败传播。
.DESCRIPTION
Args: 无。
Returns: 全部契约通过返回零。
Raises: 包装器误报成功、后续命令执行或错误原因不匹配时抛错。
#>
$ErrorActionPreference = 'Stop'
$fixture = Join-Path ([IO.Path]::GetTempPath()) ('workbench-contract-' + [guid]::NewGuid())
New-Item "$fixture/tools/agent-dock" -ItemType Directory -Force | Out-Null
Copy-Item "$PSScriptRoot/Test-Workbench.ps1" "$fixture/tools/agent-dock/"
@'
function Set-MsBuildDevEnvironment {}
function Invoke-OpenConsoleBuild {
    if ($env:WORKBENCH_CASE -eq 'build') { & $env:ComSpec /d /c 'exit 23' }
    Add-Content $env:WORKBENCH_TRACE 'build-later'
    & $env:ComSpec /d /c 'exit 0'
}
function Invoke-OpenConsoleTests {
    if ($env:WORKBENCH_CASE -eq 'test') { & $env:ComSpec /d /c 'exit 23' }
    if ($env:WORKBENCH_CASE -eq 'missing') { & 'workbench-command-that-does-not-exist.exe' }
    Add-Content $env:WORKBENCH_TRACE 'test-later'
    & $env:ComSpec /d /c 'exit 0'
}
Export-ModuleMember -Function *
'@ | Set-Content "$fixture/tools/OpenConsole.psm1"
@'
param($Wrapper)
$ErrorActionPreference = 'Stop'
function git { $global:LASTEXITCODE=0; 'fixture-sha' }
function Get-FakeVS { $global:LASTEXITCODE=0; '[{"installationVersion":"18.6.0"}]' }
function Join-Path { param($Path,$ChildPath) if($ChildPath -like '*vswhere.exe'){return 'Get-FakeVS'} Microsoft.PowerShell.Management\Join-Path $Path $ChildPath }
function Test-Path { param($Path) if($Path -eq 'Get-FakeVS'){return $true} Microsoft.PowerShell.Management\Test-Path $Path }
function Get-ItemProperty { param($Path,$ErrorAction) if($Path -like '*Installed Roots'){[pscustomobject]@{KitsRoot10='fixture-sdk'}} elseif($Path -like '*Uninstall*'){[pscustomobject]@{DisplayName='Windows Software Development Kit';DisplayVersion='10.1.26100.8249'}} else{[pscustomobject]@{AllowDevelopmentWithoutDevLicense=0}} }
function Get-ChildItem { param($Path,[switch]$Directory) [pscustomobject]@{Name='10.0.26100.0'} }
function Get-Command { param($Name,$ErrorAction) if($Name -ne 'msbuild.exe'){Microsoft.PowerShell.Core\Get-Command $Name} }
try { if ($env:WORKBENCH_CASE -eq 'preflight') { & $Wrapper -PreflightOnly } else { & $Wrapper } } catch { Write-Output $_.Exception.Message; exit 1 }
'@ | Set-Content "$fixture/runner.ps1"
try {
    foreach ($case in 'build','test','missing','success','preflight') {
        $env:WORKBENCH_CASE=$case
        $env:WORKBENCH_TRACE="$fixture/$case.trace"
        $output = & (Get-Process -Id $PID).Path -NoProfile -File "$fixture/runner.ps1" "$fixture/tools/agent-dock/Test-Workbench.ps1" 2>&1
        $code=$LASTEXITCODE
        $trace=if(Test-Path $env:WORKBENCH_TRACE){Get-Content $env:WORKBENCH_TRACE}else{@()}
        if ($case -eq 'preflight') {
            if ($code -ne 0 -or $trace -or ($output -join "`n") -notmatch '部署条件未满足') { throw "关闭开发模式的纯预检失败: $output" }
            Write-Host "PASS developer-mode-off preflight exit=$code trace=[$trace]"
            continue
        }
        if ($case -eq 'success') {
            if ($code -ne 0 -or $trace -notcontains 'build-later' -or $trace -notcontains 'test-later' -or ($output -join "`n") -notmatch '部署条件未满足') { throw "关闭开发模式时未进入构建/测试: $output" }
            Write-Host "PASS developer-mode-off success exit=$code trace=[$trace]"
            continue
        }
        if($code -eq 0 -or $trace -contains 'test-later' -or ($case -eq 'build' -and $trace -contains 'build-later')) { throw "FAIL $case exit=$code trace=$trace output=$output" }
        if($case -ne 'build' -and $trace -notcontains 'build-later'){throw "未到达测试阶段: $output"}
        if ($case -in 'build','test' -and ($output -join "`n") -notmatch '23') { throw "不是预期的原生23失败: $output" }
        if ($case -eq 'missing' -and ($output -join "`n") -notmatch 'workbench-command-that-does-not-exist') { throw "不是预期的命令缺失: $output" }
        Write-Host "PASS $case exit=$code trace=[$trace]"
    }
} finally {
    Remove-Item Env:WORKBENCH_CASE,Env:WORKBENCH_TRACE -ErrorAction SilentlyContinue
    # 路径由测试固定于临时目录，清理仅限本次夹具。
    Remove-Item -LiteralPath $fixture -Recurse -Force
}

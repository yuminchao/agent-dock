#Requires -Version 7.4
<#
.SYNOPSIS
按生产模块聚合解耦验证；关键项缺失、跳过或失败均返回非零。
.DESCRIPTION
Args: Configuration 为同配置测试程序集；Stage 为模块；RuntimeDirectory 为完整 CLI 布局；NativeRuntimeDirectory 为专用 obj 原生布局；LogDirectory 为新日志目录。
Returns: 各项真实计数、退出码及 results.json。All 包含全部阶段，不把桌面前提失败视为通过。
Raises: 文件缺失、零测试、资源不匹配或子进程失败。
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug','Release')][string]$Configuration='Debug',
    [ValidateSet('Contracts','Runtime','Host','Controller','Sidebar','Bootstrap','All')][string]$Stage='All',
    [string]$RuntimeDirectory,
    [string]$NativeRuntimeDirectory='obj/task8c3-ui-runtime',
    [string]$LogDirectory
)
$ErrorActionPreference='Stop'
$repository=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if(!$RuntimeDirectory){$RuntimeDirectory=Join-Path $repository "bin/x64/$Configuration/WindowsTerminal"}
$RuntimeDirectory=[IO.Path]::GetFullPath($RuntimeDirectory)
if(!$LogDirectory){$LogDirectory=Join-Path $repository ('obj/session-decoupling/'+[guid]::NewGuid().ToString('N'))}
if(Test-Path -LiteralPath $LogDirectory){throw '日志目录必须不存在'}
New-Item -ItemType Directory -Path $LogDirectory -Force|Out-Null
$results=[Collections.Generic.List[object]]::new()
# 每个检查独立保留失败，让 All 能显示完整矩阵而不吞掉前面的退出码。
function Invoke-Check([string]$Name,[scriptblock]$Action){
    try { & $Action; $results.Add([pscustomobject]@{name=$Name;ok=$true}) }
    catch { $results.Add([pscustomobject]@{name=$Name;ok=$false;error=$_.Exception.Message}); Write-Warning "$Name : $_" }
    $results|ConvertTo-Json -Depth 5|Set-Content (Join-Path $LogDirectory 'results.json')
}
function Invoke-NativeClass([string]$Name){
    Invoke-Check $Name {
        $destination=Join-Path $LogDirectory $Name
        & pwsh -NoProfile -File (Join-Path $PSScriptRoot 'Test-TerminalApp.ps1') -Configuration $Configuration -Selection "@Name='*$Name*'" -LogDirectory $destination
        $code=$LASTEXITCODE
        $output=Get-Content (Join-Path $destination 'tests.log') -Raw
        if($code -ne 0 -or $output -notmatch 'Summary: Total=([1-9][0-9]*), Passed=\1, Failed=0, Blocked=0, Not Run=0, Skipped=0' -or $output -match '(?im)\bSKIP:'){throw "$Name 失败、零项或跳过，exit=$code"}
    }
}
function Invoke-Probe([string]$Name,[string[]]$Options){
    Invoke-Check $Name {
        $output=& pwsh -NoProfile -File (Join-Path $PSScriptRoot 'Test-NativeControl.ps1') -Configuration $Configuration -UseRuntimeComponents -RuntimeDirectory $NativeRuntimeDirectory @Options 2>&1
        $code=$LASTEXITCODE
        $output|Set-Content (Join-Path $LogDirectory "$Name.log")
        Set-Content (Join-Path $LogDirectory "$Name.exit") $code
        if($code -ne 0 -or ($output -join "`n") -notmatch 'PASS'){throw "原生探针 $Name 未通过，exit=$code"}
    }
}
$previousRuntime=$env:AGENT_DOCK_CLI_TEST_RUNTIME
try {
    $env:AGENT_DOCK_CLI_TEST_RUNTIME=$RuntimeDirectory
    if($Stage -in @('Contracts','All')){
        foreach($name in @('DockSessionStateTests','DockSessionCatalogCacheTests','DockStoreTests')){Invoke-NativeClass $name}
    }
    if($Stage -in @('Runtime','All')){
        Invoke-Check 'NativeLayoutResources' {
            & (Join-Path $PSScriptRoot 'Test-NativeLayoutResources.ps1') -RuntimeDirectory $RuntimeDirectory -Configuration $Configuration -LogDirectory (Join-Path $LogDirectory 'NativeLayoutResources') | Out-Host
        }
        Invoke-Check 'RuntimeResources' {
            & (Join-Path $PSScriptRoot 'Prepare-CliRuntime.ps1') -OutputDirectory $RuntimeDirectory -VerifyOnly|Out-Host
            $hashes=foreach($sourceRoot in @('cli-runtime','adapters')){
                $source=Join-Path $repository "src/agent-dock/$sourceRoot"
                foreach($file in Get-ChildItem -LiteralPath $source -File -Recurse){
                    $relative=[IO.Path]::GetRelativePath($source,$file.FullName)
                    $target=Join-Path $RuntimeDirectory "$sourceRoot/$relative"
                    if(!(Test-Path -LiteralPath $target -PathType Leaf)){throw "缺少资源 $sourceRoot/$relative"}
                    $hash=(Get-FileHash -LiteralPath $file.FullName).Hash
                    if((Get-FileHash -LiteralPath $target).Hash -ne $hash){throw "资源不匹配 $sourceRoot/$relative"}
                    [pscustomobject]@{path="$sourceRoot/$relative";sha256=$hash}
                }
            }
            $hashes|ConvertTo-Json|Set-Content (Join-Path $LogDirectory 'runtime-hashes.json')
        }
        Invoke-Check 'OwnedRunnerConpty' {
            $output=& pwsh -NoProfile -File (Join-Path $PSScriptRoot 'Test-OwnedRunnerConpty.ps1') -RuntimeDirectory $RuntimeDirectory 2>&1
            $code=$LASTEXITCODE;$output|Set-Content (Join-Path $LogDirectory 'conpty.log')
            if($code -ne 0){throw "ConPTY runner 失败，exit=$code"}
        }
        Invoke-Check 'NodeAll' {
            $tests=@(Get-ChildItem (Join-Path $RuntimeDirectory 'cli-runtime/tests'),(Join-Path $RuntimeDirectory 'adapters') -Filter '*.test.mjs' -File -Recurse|Sort-Object FullName|ForEach-Object FullName)
            if(!$tests.Count){throw 'Node 测试发现为空'}
            $output=& (Join-Path $RuntimeDirectory 'runtime/node/node.exe') --test --test-concurrency=1 --test-reporter=tap @tests 2>&1
            $code=$LASTEXITCODE;$output|Set-Content (Join-Path $LogDirectory 'node.log');Set-Content (Join-Path $LogDirectory 'node.exit') $code
            $text=$output -join "`n"
            if($code -ne 0 -or $text -notmatch '(?m)^# tests [1-9][0-9]*\s*$' -or $text -notmatch '(?m)^# skipped 0\s*$' -or $text -notmatch '(?m)^# fail 0\s*$'){throw "Node 失败、零项或跳过，exit=$code"}
        }
        Invoke-NativeClass 'DockCliRuntimeTests'
        Invoke-NativeClass 'DockAdapterTests'
    }
    if($Stage -in @('Host','All')){
        foreach($name in @('DockTerminalHostTests','DockTerminalContextTests','DockLayoutRestoreTests')){Invoke-NativeClass $name}
        Invoke-Probe 'NativeControl' @()
        Invoke-Probe 'NativeQuick' @('-Quick')
        Invoke-Probe 'NativeConfirm' @('-DuringConfirm')
        Invoke-Probe 'NativeCrossThread' @('-CrossThread')
    }
    if($Stage -in @('Controller','All')){
        foreach($name in @('DockSessionControllerTests','DockWorkbenchServicesTests')){Invoke-NativeClass $name}
    }
    if($Stage -in @('Sidebar','All')){
        Invoke-NativeClass 'DockSidebarLayoutTests'
        Invoke-Check 'TreeSelection' {
            $output=& pwsh -NoProfile -File (Join-Path $PSScriptRoot 'Test-TreeSelection.ps1') -RuntimeDirectory $NativeRuntimeDirectory 2>&1
            $code=$LASTEXITCODE;$output|Set-Content (Join-Path $LogDirectory 'tree.log')
            if($code -ne 0 -or ($output -join "`n") -notmatch 'PASS Rebuilds=500'){throw "树控件失败或零测试，exit=$code"}
        }
        Invoke-Probe 'NativePage' @('-Page')
        Invoke-Probe 'NativeViews' @('-Views')
    }
    if($Stage -in @('Bootstrap','All')){
        Invoke-NativeClass 'NativeBootstrapTests'
        Invoke-Probe 'NativeBootstrap' @('-Bootstrap')
    }
} finally {$env:AGENT_DOCK_CLI_TEST_RUNTIME=$previousRuntime}
$failed=@($results|Where-Object {!$_.ok})
Write-Output "Stage=$Stage Checks=$($results.Count) Failed=$($failed.Count) Logs=$LogDirectory"
if(!$results.Count -or $failed.Count){exit 1}
exit 0


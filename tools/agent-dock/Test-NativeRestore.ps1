#Requires -Version 7.4
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Restore-NativeDependencies.ps1')
$repository = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$root = Join-Path ([IO.Path]::GetTempPath()) ('agent-dock-restore-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $root | Out-Null
function Assert($condition, $message) { if (!$condition) { throw $message } }
foreach ($failureAt in @(0,1,2)) {
    $calls = [Collections.Generic.List[object]]::new()
    $runner = {
        param($executable, $arguments)
        $calls.Add(@{executable=$executable;arguments=$arguments})
        if ($failureAt -eq $calls.Count) { return 17 }
        return 0
    }.GetNewClosure()
    $rejected = $false
    try { Restore-NativeDependencies -Repository $root -Runner $runner } catch { $rejected=$true }
    Assert ($rejected -eq ($failureAt -gt 0)) 'restore失败未传播或成功错误拒绝'
    Assert ($calls.Count -eq $(if ($failureAt -eq 1) {1} else {2})) '首步失败后仍执行后续restore'
    Assert ($calls[0].arguments[1] -eq (Join-Path $root 'OpenConsole.slnx')) '首步必须恢复solution'
    if ($calls.Count -eq 2) { Assert ($calls[1].arguments[1] -eq (Join-Path $root 'dep/nuget/packages.config')) '第二步必须恢复工具包' }
    foreach ($call in $calls) {
        Assert ($call.executable -eq (Join-Path $root 'dep/nuget/nuget.exe')) '错误NuGet来源'
        Assert ($call.arguments -contains (Join-Path $root 'packages')) '未隔离目标packages'
        Assert ($call.arguments -contains (Join-Path $root 'NuGet.config')) '未固定仓库配置'
    }
}
$ast = [Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot 'Build-Portable.ps1'),[ref]$null,[ref]$null)
$commands = @($ast.FindAll({param($node) $node -is [Management.Automation.Language.CommandAst]},$true))
$restore = @($commands | Where-Object { $_.GetCommandName() -eq 'Restore-NativeDependencies' })
$build = @($commands | Where-Object { $_.GetCommandName() -eq 'msbuild.exe' })
Assert ($restore.Count -eq 1 -and $restore[0].Extent.StartOffset -lt $build[0].Extent.StartOffset) '真实构建路径未先restore'
Write-Output 'PASS: 两阶段restore成功顺序、首/次步失败传播、仓库packages/config固定及生产接线'

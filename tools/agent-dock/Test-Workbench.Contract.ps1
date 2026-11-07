#Requires -Version 7.4
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$tokens = $null
$errors = $null
[System.Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot 'Test-Workbench.ps1'), [ref]$tokens, [ref]$errors) | Out-Null
if ($errors.Count) { throw "$errors" }
$reachedSuccess = $false
try {
    # 合成连续原生命令，首个失败不得被随后成功覆盖；无 VS 依赖。
    & $env:ComSpec /d /c 'exit 23'
    & $env:ComSpec /d /c 'exit 0'
    $reachedSuccess = $true
} catch [System.Management.Automation.NativeCommandExitException] {
    if ($_.Exception.ExitCode -ne 23) { throw }
}
if ($reachedSuccess) { throw '早期原生失败被覆盖' }
Write-Host 'PASS: 语法解析；早期非零 23 中止，后续成功未执行（2 项）'

#Requires -Version 7.4
<#
.SYNOPSIS
在隔离 PATH 环境下冒烟验证各 Agent 定制 bootstrap-*.bat 检测脚本。
#>
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'

$repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$scriptsDir = Join-Path $repo 'src/agent-dock/bootstrap-scripts'
$tempRoot = Join-Path ([IO.Path]::GetTempPath()) ('ad-bat-test-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tempRoot -Force | Out-Null

function Invoke-Bat {
    param(
        [string]$ScriptPath,
        [string]$ResultFile,
        [string]$TestPath,
        [string]$LocalAppDataDir,
        [string]$StdinText = ''
    )
    $psi = [Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = 'cmd.exe'
    $psi.Arguments = "/d /c `"`"$ScriptPath`" `"$ResultFile`"`""
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.Environment['PATH'] = $TestPath
    $psi.Environment['LOCALAPPDATA'] = $LocalAppDataDir
    $proc = [Diagnostics.Process]::Start($psi)
    if ($StdinText) {
        $proc.StandardInput.WriteLine($StdinText)
    }
    $proc.StandardInput.Close()
    $stdout = $proc.StandardOutput.ReadToEnd()
    $stderr = $proc.StandardError.ReadToEnd()
    if (-not $proc.WaitForExit(15000)) {
        $proc.Kill($true)
        throw "脚本超时: $ScriptPath"
    }
    return [pscustomobject]@{ ExitCode = $proc.ExitCode; Stdout = $stdout; Stderr = $stderr }
}

try {
    $sysDir = [Environment]::SystemDirectory
    $cases = @(
        @{ Script = 'bootstrap-codex.bat'; MockCmd = 'codex.cmd'; Version = '0.99.0' },
        @{ Script = 'bootstrap-dsh.bat'; MockCmd = 'dsh.cmd'; Version = '0.0.1' },
        @{ Script = 'bootstrap-antigravity.bat'; MockCmd = 'agy.cmd'; Version = '1.5.24' }
    )
    foreach ($case in $cases) {
        $scriptPath = Join-Path $scriptsDir $case.Script
        if (!(Test-Path -LiteralPath $scriptPath -PathType Leaf)) {
            throw "缺少脚本: $scriptPath"
        }

        # 场景 1：已安装 mock -> 返回 0 且写出有效 result.json
        $binDir = Join-Path $tempRoot ($case.Script + '-bin')
        $emptyLocal = Join-Path $tempRoot ($case.Script + '-local')
        New-Item -ItemType Directory -Path $binDir, $emptyLocal -Force | Out-Null
        $mockPath = Join-Path $binDir $case.MockCmd
        Set-Content -LiteralPath $mockPath -Value "@echo $($case.Version)" -Encoding ASCII
        $resultFile = Join-Path $tempRoot ($case.Script + '-ok.json')

        $okRun = Invoke-Bat -ScriptPath $scriptPath -ResultFile $resultFile -TestPath "$binDir;$sysDir" -LocalAppDataDir $emptyLocal
        if ($okRun.ExitCode -ne 0) {
            throw "$($case.Script) 已安装场景失败，退出码=$($okRun.ExitCode)`n$($okRun.Stdout)`n$($okRun.Stderr)"
        }
        if (!(Test-Path -LiteralPath $resultFile -PathType Leaf)) {
            throw "$($case.Script) 未写出结果文件 $resultFile"
        }
        $json = Get-Content -LiteralPath $resultFile -Raw -Encoding UTF8 | ConvertFrom-Json
        if (-not $json.ok -or ($json.executable.ToLowerInvariant() -ne $mockPath.ToLowerInvariant())) {
            throw "$($case.Script) 结果内容不匹配: $($json | ConvertTo-Json -Compress)"
        }

        # 场景 2：未安装并输入 N -> 返回非零且不写结果文件
        $cancelFile = Join-Path $tempRoot ($case.Script + '-cancel.json')
        $cancelRun = Invoke-Bat -ScriptPath $scriptPath -ResultFile $cancelFile -TestPath $sysDir -LocalAppDataDir $emptyLocal -StdinText 'N'
        if ($cancelRun.ExitCode -eq 0) {
            throw "$($case.Script) 取消场景应返回非零退出码"
        }
        if (Test-Path -LiteralPath $cancelFile) {
            throw "$($case.Script) 取消场景不应生成结果文件"
        }
        Write-Host "[PASS] $($case.Script) (installed=OK, cancel=OK)"
    }
    Write-Host "ALL 6 BOOTSTRAP SCRIPT TESTS PASSED"
}
finally {
    Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
}

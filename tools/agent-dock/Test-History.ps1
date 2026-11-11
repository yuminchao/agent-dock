#Requires -Version 7.4
<#
.SYNOPSIS
依次检查独立历史服务的格式、静态分析、测试与发布构建。
.DESCRIPTION
Args:
    CargoExecutable: 可选 Cargo 路径；未指定时从 PATH 或当前用户工具目录寻找。
Returns:
    四阶段全部成功才正常返回；不部署或启动服务。
Raises:
    Cargo 不可用或任何阶段失败时抛出异常并停止后续步骤。
#>
[CmdletBinding()]
param([string]$CargoExecutable)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$repository = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$manifest = Join-Path $repository 'src/agent-dock/history-service/Cargo.toml'
if (!$CargoExecutable) {
    $cargoCommand = Get-Command cargo.exe -ErrorAction SilentlyContinue
    if ($cargoCommand) {
        $CargoExecutable = $cargoCommand.Source
    } else {
        $CargoExecutable = Join-Path $env:USERPROFILE '.cargo/bin/cargo.exe'
    }
}
if (!(Test-Path -LiteralPath $CargoExecutable -PathType Leaf)) {
    throw '未找到 Cargo；请安装 Rust 工具链或指定 CargoExecutable'
}
$originalPath = $env:PATH
try {
    $env:PATH = (Split-Path $CargoExecutable -Parent) + [IO.Path]::PathSeparator + $env:PATH
    $stages = @(
        @{ Name = '格式'; Arguments = @('fmt', '--manifest-path', $manifest, '--', '--check') },
        @{ Name = '静态分析'; Arguments = @('clippy', '--locked', '--manifest-path', $manifest, '--all-targets', '--', '-D', 'warnings') },
        @{ Name = '测试'; Arguments = @('test', '--locked', '--manifest-path', $manifest) },
        @{ Name = '发布构建'; Arguments = @('build', '--locked', '--release', '--manifest-path', $manifest) }
    )
    foreach ($stage in $stages) {
        Write-Host "历史服务检查：$($stage.Name)"
        & $CargoExecutable @($stage.Arguments)
        if ($LASTEXITCODE -ne 0) {
            throw "历史服务$($stage.Name)失败，退出码 $LASTEXITCODE"
        }
    }
    Write-Host '历史服务四阶段检查通过；原生采集、界面和完整客户端验收另行执行。'
} finally {
    $env:PATH = $originalPath
}

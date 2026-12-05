#Requires -Version 7.4
<#
.SYNOPSIS
创建程序日志目录和缺省配置，不覆盖用户已有配置。
.DESCRIPTION
Args: Root 为原生运行或新分发根目录。
Returns: 无。
Raises: 配置或目录无法创建。
#>
param([Parameter(Mandatory)][string]$Root)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Path (Join-Path $Root 'logs') -Force | Out-Null
$configuration = Join-Path $Root 'config.ini'
if (!(Test-Path -LiteralPath $configuration)) {
    $stream = [IO.File]::Open($configuration, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read)
    try {
        $content = [IO.File]::ReadAllBytes((Join-Path $PSScriptRoot 'config.default.ini'))
        $stream.Write($content)
    } finally { $stream.Dispose() }
}

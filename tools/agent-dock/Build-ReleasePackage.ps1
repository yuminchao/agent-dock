#Requires -Version 7.4
<#
.SYNOPSIS
构建带递增发行版本的 Windows x64 便携包。
.DESCRIPTION
Args: OutputDirectory 是持续保存各版本的发行目录。VersionFloor 可指定外部已知版本下限，
    缺省时读取 GitHub 标签。VcpkgRoot 传给现有构建脚本。
Returns: 发行版本、ZIP 和 SHA-256 文件路径。
Raises: GitHub 查询、构建、校验或写入失败时抛错。
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [version]$VersionFloor,
    [string]$VcpkgRoot
)
$ErrorActionPreference = 'Stop'
$output = (New-Item -ItemType Directory -Path $OutputDirectory -Force).FullName
$lock = [IO.File]::Open((Join-Path $output '.release.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
$staging = Join-Path $output ('.pack-' + [guid]::NewGuid())
try {
    $versions = @([version]'0.1.0')
    if ($null -ne $VersionFloor) {
        if ($VersionFloor.Build -lt 0 -or $VersionFloor.Revision -ge 0) { throw '版本下限必须使用三段数字' }
        $versions += $VersionFloor
    } else {
        $tags = & git ls-remote --tags --refs https://github.com/yuminchao/agent-dock.git 'refs/tags/v*'
        if ($LASTEXITCODE -ne 0) { throw '无法读取 GitHub 发行标签' }
        foreach ($tag in $tags) {
            if ($tag -match 'refs/tags/v(\d+\.\d+\.\d+)$') { $versions += [version]$Matches[1] }
        }
    }
    foreach ($directory in Get-ChildItem -LiteralPath $output -Directory) {
        if ($directory.Name -match '^v(\d+\.\d+\.\d+)$') { $versions += [version]$Matches[1] }
    }
    $previous = $versions | Sort-Object -Descending | Select-Object -First 1
    $version = [version]::new($previous.Major, $previous.Minor, ($previous.Build + 1))
    New-Item -ItemType Directory -Path $staging | Out-Null
    $layout = Join-Path $staging 'layout'
    $artifacts = (New-Item -ItemType Directory -Path (Join-Path $staging 'artifacts')).FullName
    $buildArgs = @{ OutputDirectory = $layout; Configuration = 'Release'; RequireBuildEvidence = $true }
    if ($VcpkgRoot) { $buildArgs.VcpkgRoot = $VcpkgRoot }
    & (Join-Path $PSScriptRoot 'Build-Distribution.ps1') @buildArgs | Out-Host
    $manifestPath = Join-Path $layout 'build-manifest.json'
    $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json -AsHashtable
    $manifest.releaseVersion = $version.ToString()
    $updater = 'Get-ReleaseUpdate.ps1'
    $updaterPath = Join-Path $layout $updater
    Get-Content -LiteralPath (Join-Path $PSScriptRoot $updater) -Raw |
        Set-Content -LiteralPath $updaterPath -Encoding utf8BOM -NoNewline
    $manifest.files += [ordered]@{
        path = $updater
        bytes = (Get-Item -LiteralPath $updaterPath).Length
        sha256 = (Get-FileHash -LiteralPath $updaterPath).Hash
    }
    $manifest | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $manifestPath -Encoding utf8
    $name = "AgentDock-v$version-win-x64.zip"
    $zip = Join-Path $artifacts $name
    [IO.Compression.ZipFile]::CreateFromDirectory($layout, $zip)
    $hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
    Set-Content -LiteralPath "$zip.sha256" -Value "$hash  $name" -Encoding ascii
    Copy-Item -LiteralPath $manifestPath -Destination $artifacts
    $destination = Join-Path $output "v$version"
    [IO.Directory]::Move($artifacts, $destination)
    [pscustomobject]@{
        Version = $version.ToString()
        Zip = Join-Path $destination $name
        Checksum = Join-Path $destination "$name.sha256"
        Manifest = Join-Path $destination 'build-manifest.json'
    }
} finally {
    try {
        if ([IO.Directory]::Exists($staging)) { [IO.Directory]::Delete($staging, $true) }
    } finally { $lock.Dispose() }
}

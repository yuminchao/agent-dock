#Requires -Version 5.1
<#
.SYNOPSIS
从 GitHub 下载并校验 Agent Dock 最新稳定版。
.DESCRIPTION
Args: OutputDirectory 是解压目录的父目录。CurrentVersion 可显式指定当前版本。
    CheckOnly 只查询，Force 重新下载并解压，AsJson 输出供设置弹窗读取的 JSON。
    ProxyEndpoint 可指定 HTTP 代理（如 http://192.168.3.50:7890），system 使用默认网络配置。
    SaveProxy 将设置页提交的代理保存到当前用户配置。
Returns: 最新版本与已有或新解压的程序路径；当前版本已最新时返回版本状态。
Raises: 下载、校验或解压失败时抛错。
#>
[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'AgentDock/Updates'),
    [version]$CurrentVersion,
    [switch]$CheckOnly,
    [switch]$Force,
    [switch]$AsJson,
    [string]$ProxyEndpoint,
    [switch]$SaveProxy
)
$ErrorActionPreference = 'Stop'
if ($CheckOnly -and $Force) { throw '检测和强制更新须分别执行' }
if ($AsJson) { [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false) }
function Write-UpdateResult($Result) {
    # 返回对象或单行 JSON，供命令行和原生设置页读取。
    if ($AsJson) { $Result | ConvertTo-Json -Compress } else { [pscustomobject]$Result }
}
$network = @{ UseBasicParsing = $true }
if ($ProxyEndpoint -and $ProxyEndpoint -ne 'system') {
    $proxyUri = $null
    $proxyIp = $null
    if ($ProxyEndpoint -notmatch '^http://(?:[0-9.]+|\[[0-9a-fA-F:.]+\]):[0-9]{1,5}$' -or
        ![uri]::TryCreate($ProxyEndpoint, [UriKind]::Absolute, [ref]$proxyUri) -or
        $proxyUri.Port -lt 1 -or ![Net.IPAddress]::TryParse($proxyUri.DnsSafeHost, [ref]$proxyIp)) {
        if ($AsJson) { Write-UpdateResult @{ InvalidProxy = $true }; return }
        throw '请输入有效的代理 IP 和 1–65535 范围内的端口'
    }
    $network.Proxy = $proxyUri
}
if ($SaveProxy) {
    try {
        $preferences = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Software\AgentDock')
        try { $preferences.SetValue('UpdateProxy', [string]$ProxyEndpoint) } finally { $preferences.Dispose() }
    } catch {
        if ($AsJson) { Write-UpdateResult @{ ProxySaveFailed = $true }; return }
        throw
    }
}
if ($null -eq $CurrentVersion -and $CheckOnly) {
    $currentManifest = Join-Path $PSScriptRoot 'build-manifest.json'
    if (Test-Path -LiteralPath $currentManifest -PathType Leaf) {
        $currentPackage = Get-Content -LiteralPath $currentManifest -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($currentPackage.releaseVersion) { $CurrentVersion = [version]$currentPackage.releaseVersion }
    }
}
try {
    $release = Invoke-RestMethod 'https://api.github.com/repos/yuminchao/agent-dock/releases/latest' @network -TimeoutSec 30
} catch {
    if ($AsJson -and $_.Exception.Response -and [int]$_.Exception.Response.StatusCode -eq 404) {
        Write-UpdateResult @{ NoRelease = $true }
        return
    }
    throw
}
if ($release.tag_name -notmatch '^v(\d+\.\d+\.\d+)$') { throw 'GitHub 最新发行的标签格式不正确' }
$version = [version]$Matches[1]
if ($CheckOnly) {
    Write-UpdateResult @{ Version = $version.ToString(); CurrentVersion = [string]$CurrentVersion; UpdateAvailable = ($null -eq $CurrentVersion -or $CurrentVersion -lt $version); Updated = $false }
    return
}
if (!$Force -and $null -ne $CurrentVersion -and $CurrentVersion -ge $version) {
    Write-UpdateResult @{ Version = $CurrentVersion.ToString(); Updated = $false }
    return
}
$name = "AgentDock-v$version-win-x64.zip"
$base = "https://github.com/yuminchao/agent-dock/releases/download/v$version"
foreach ($asset in @($name, "$name.sha256")) {
    if ($asset -cnotin $release.assets.name) { throw "发行缺少附件 $asset" }
}
$output = (New-Item -ItemType Directory -Path $OutputDirectory -Force).FullName
$destination = Join-Path $output "v$version"
if ($Force -and (Test-Path -LiteralPath $destination)) {
    $destination = Join-Path $output ("v$version-" + [guid]::NewGuid().ToString('N'))
}
if (Test-Path -LiteralPath $destination) {
    $manifest = Get-Content -LiteralPath (Join-Path $destination 'build-manifest.json') -Raw | ConvertFrom-Json
    $executable = Join-Path $destination 'WindowsTerminal.exe'
    if ($manifest.releaseVersion -ne $version.ToString() -or !(Test-Path -LiteralPath $executable -PathType Leaf)) {
        throw "目标目录已存在且不是完整的 v$version"
    }
    Write-UpdateResult @{ Version = $version.ToString(); Updated = $false; Executable = $executable }
    return
}
$staging = (New-Item -ItemType Directory -Path (Join-Path $output ('.download-' + [guid]::NewGuid()))).FullName
try {
    $zip = Join-Path $staging $name
    $checksum = "$zip.sha256"
    Invoke-WebRequest "$base/$name.sha256" @network -OutFile $checksum -TimeoutSec 30
    $expected = (Get-Content -LiteralPath $checksum -Raw).Trim() -split '\s+', 2
    if ($expected.Count -ne 2 -or $expected[0] -notmatch '^[0-9a-fA-F]{64}$' -or $expected[1] -cne $name) {
        throw '发行校验文件格式不正确'
    }
    Invoke-WebRequest "$base/$name" @network -OutFile $zip -TimeoutSec 600
    if ((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ine $expected[0]) { throw 'ZIP 的 SHA-256 校验失败' }
    $layout = Join-Path $staging 'layout'
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($zip, $layout)
    $manifest = Get-Content -LiteralPath (Join-Path $layout 'build-manifest.json') -Raw | ConvertFrom-Json
    if ($manifest.releaseVersion -ne $version.ToString() -or
        !(Test-Path -LiteralPath (Join-Path $layout 'WindowsTerminal.exe') -PathType Leaf) -or
        !(Test-Path -LiteralPath (Join-Path $layout '.portable') -PathType Leaf)) { throw 'ZIP 缺少匹配版本的便携程序' }
    [IO.Directory]::Move($layout, $destination)
    Write-UpdateResult @{ Version = $version.ToString(); Updated = $true; Executable = Join-Path $destination 'WindowsTerminal.exe' }
} finally {
    [IO.Directory]::Delete($staging, $true)
}

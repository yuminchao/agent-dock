#Requires -Version 7.4
<#
.SYNOPSIS
把已验收的发行包上传到 GitHub，并在附件核验通过后公开。
.DESCRIPTION
Args: PackageDirectory 为 Build-ReleasePackage 生成的版本目录。GITLAB_TOKEN 提供 GitHub 凭据。
Returns: 发布版本和下载页。
Raises: 源码不可追溯、附件校验失败、版本倒退或 GitHub 请求失败时抛错。
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$PackageDirectory,
    [string]$ReleaseNotes
)
$ErrorActionPreference = 'Stop'
if (!$env:GITLAB_TOKEN) { throw '未设置 GitHub 发布凭据 GITLAB_TOKEN' }
$directory = (Resolve-Path -LiteralPath $PackageDirectory).Path
$manifestPath = Join-Path $directory 'build-manifest.json'
$manifestText = Get-Content -LiteralPath $manifestPath -Raw
$manifest = $manifestText | ConvertFrom-Json
if ($manifest.releaseVersion -notmatch '^\d+\.\d+\.\d+$' -or $manifest.source.sha -notmatch '^[0-9a-f]{40}$' -or
    $manifest.source.dirty -ne $false -or $manifest.configuration -ne 'Release' -or
    $manifest.provenance -ne 'verified-completed-build-output') {
    throw '发布包需要来自已提交源码的已核验 Release 构建'
}
$version = [version]$manifest.releaseVersion
$tag = "v$version"
$name = "AgentDock-$tag-win-x64.zip"
$zip = Join-Path $directory $name
$checksum = "$zip.sha256"
$zipHash = (Get-FileHash -LiteralPath $zip).Hash
if ((Get-Content -LiteralPath $checksum -Raw).Trim() -ine "$zipHash  $name") { throw '本地 ZIP 校验失败' }
$archive = [IO.Compression.ZipFile]::OpenRead($zip)
try {
    $entry = $archive.GetEntry('build-manifest.json')
    if (!$entry) { throw 'ZIP 缺少构建清单' }
    $reader = [IO.StreamReader]::new($entry.Open())
    try {
        if ($reader.ReadToEnd() -cne $manifestText) { throw 'ZIP 内外构建清单不一致' }
    } finally { $reader.Dispose() }
} finally { $archive.Dispose() }

$api = 'https://api.github.com/repos/yuminchao/agent-dock'
$headers = @{ Authorization = "Bearer $env:GITLAB_TOKEN"; Accept = 'application/vnd.github+json' }
$commit = Invoke-RestMethod "$api/commits/$($manifest.source.sha)" -Headers $headers -TimeoutSec 30
if ($commit.sha -ne $manifest.source.sha) { throw 'GitHub 上找不到发行包对应的源码提交' }
$existingTag = Invoke-RestMethod "$api/git/ref/tags/$tag" -Headers $headers -TimeoutSec 30 -SkipHttpErrorCheck -StatusCodeVariable tagStatus
if ($tagStatus -eq 200 -and $existingTag.object.sha -ne $commit.sha) { throw 'GitHub 上的同名标签已指向其他对象' }
if ($tagStatus -notin 200,404) { throw "读取发行标签失败 ($tagStatus)" }
$latest = Invoke-RestMethod "$api/releases/latest" -Headers $headers -TimeoutSec 30 -SkipHttpErrorCheck -StatusCodeVariable latestStatus
if ($latestStatus -notin 200,404) { throw "读取最新发行失败 ($latestStatus)" }
if ($latestStatus -eq 200 -and $latest.tag_name -match '^v(\d+\.\d+\.\d+)$' -and [version]$Matches[1] -gt $version) {
    throw 'GitHub 已有更高版本'
}

$defaultBody = 'Windows x64 便携版。解压完整 ZIP 后运行 WindowsTerminal.exe。本次打包和更新链路的实现使用了 AI 协助。'
$finalBody = if ([string]::IsNullOrWhiteSpace($ReleaseNotes)) { $defaultBody } else { "$($ReleaseNotes.Trim())`n`n---`n$defaultBody" }
$releases = Invoke-RestMethod "$api/releases?per_page=100" -Headers $headers -TimeoutSec 30
$release = $releases | Where-Object tag_name -CEQ $tag | Select-Object -First 1
if ($release -and ($release.target_commitish -ne $commit.sha -or !$release.draft)) { throw "发行 $tag 已存在" }
if (!$release) {
    $releaseBody = @{
        tag_name = $tag
        target_commitish = $commit.sha
        name = "Agent Dock $tag"
        body = $finalBody
        draft = $true
    }
    $release = Invoke-RestMethod "$api/releases" -Method Post -Headers $headers -ContentType 'application/json; charset=utf-8' -Body ($releaseBody | ConvertTo-Json) -TimeoutSec 30
}
$uploadUrl = $release.upload_url.Split('{')[0]
$updateScript = Join-Path $PSScriptRoot 'Get-ReleaseUpdate.ps1'
$remoteUpdate = Invoke-RestMethod "$api/contents/tools/agent-dock/Get-ReleaseUpdate.ps1?ref=$($commit.sha)" -Headers $headers -TimeoutSec 30
$localUpdateHash = & git hash-object -- $updateScript
if ($LASTEXITCODE -ne 0 -or $localUpdateHash -ne $remoteUpdate.sha) { throw '更新脚本与发行提交不一致' }
foreach ($path in @($zip, $checksum, $manifestPath, $updateScript)) {
    $assetName = Split-Path $path -Leaf
    $digest = 'sha256:' + (Get-FileHash -LiteralPath $path).Hash.ToLowerInvariant()
    $asset = $release.assets | Where-Object name -CEQ $assetName | Select-Object -First 1
    if ($asset -and $asset.state -eq 'starter') {
        Invoke-RestMethod "$api/releases/assets/$($asset.id)" -Method Delete -Headers $headers -TimeoutSec 30 | Out-Null
        $asset = $null
    }
    if (!$asset) {
        $asset = Invoke-RestMethod "${uploadUrl}?name=$([uri]::EscapeDataString($assetName))" -Method Post -Headers $headers -ContentType 'application/octet-stream' -InFile $path -TimeoutSec 900
    }
    if ($asset.state -ne 'uploaded' -or $asset.digest -cne $digest) { throw "GitHub 附件校验失败：$assetName" }
}
$patchBody = @{ draft = $false; make_latest = 'true'; body = $finalBody } | ConvertTo-Json
$published = Invoke-RestMethod "$api/releases/$($release.id)" -Method Patch -Headers $headers -ContentType 'application/json; charset=utf-8' -Body $patchBody -TimeoutSec 30
[pscustomobject]@{ Version = $version.ToString(); ReleaseUrl = $published.html_url }

#Requires -Version 7.4
$ErrorActionPreference = 'Stop'
$fixture = Join-Path ([IO.Path]::GetTempPath()) ('agent-dock-release-' + [guid]::NewGuid())
$scripts = New-Item -ItemType Directory -Path (Join-Path $fixture 'scripts') -Force
$output = Join-Path $fixture 'releases'
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Build-ReleasePackage.ps1') -Destination $scripts
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Get-ReleaseUpdate.ps1') -Destination $scripts
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Apply-ReleaseUpdate.ps1') -Destination $scripts
Set-Content -LiteralPath (Join-Path $scripts 'Build-Distribution.ps1') -Value @'
param($OutputDirectory, $Configuration, [switch]$RequireBuildEvidence, $VcpkgRoot)
if ($env:AGENT_DOCK_RELEASE_TEST_FAIL -eq '1') { throw 'test build failure' }
New-Item -ItemType Directory -Path $OutputDirectory | Out-Null
New-Item -ItemType File -Path (Join-Path $OutputDirectory 'WindowsTerminal.exe'), (Join-Path $OutputDirectory '.portable') | Out-Null
$updater = 'Apply-ReleaseUpdate.ps1'
$updaterPath = Join-Path $OutputDirectory $updater
Copy-Item -LiteralPath (Join-Path $PSScriptRoot $updater) -Destination $updaterPath
@{
    source = @{ sha = 'test'; dirty = $false }
    files = @(@{ path = $updater; bytes = (Get-Item -LiteralPath $updaterPath).Length; sha256 = (Get-FileHash -LiteralPath $updaterPath).Hash })
} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'build-manifest.json')
'@
$package = Join-Path $scripts 'Build-ReleasePackage.ps1'
$first = & $package -OutputDirectory $output -VersionFloor 0.1.4
if ($first.Version -ne '0.1.5') { throw '版本没有从已知版本递增' }
$env:AGENT_DOCK_RELEASE_TEST_FAIL = '1'
try {
    & $package -OutputDirectory $output -VersionFloor 0.1.4
    throw '测试构建应当失败'
} catch {
    if ($_.Exception.Message -ne 'test build failure') { throw }
} finally {
    Remove-Item Env:AGENT_DOCK_RELEASE_TEST_FAIL
}
$second = & $package -OutputDirectory $output -VersionFloor 0.1.4
if ($second.Version -ne '0.1.6') { throw '构建失败占用了版本号' }
$expanded = Join-Path $fixture 'expanded'
[IO.Compression.ZipFile]::ExtractToDirectory($second.Zip, $expanded)
$manifest = Get-Content -LiteralPath (Join-Path $expanded 'build-manifest.json') -Raw | ConvertFrom-Json
if ($manifest.releaseVersion -ne $second.Version -or !(Test-Path -LiteralPath (Join-Path $expanded '.portable'))) { throw 'ZIP 缺少版本清单或便携标记' }
foreach ($scriptName in 'Get-ReleaseUpdate.ps1', 'Apply-ReleaseUpdate.ps1') {
    $updater = Join-Path $expanded $scriptName
    $records = @($manifest.files | Where-Object path -eq $scriptName)
    if ($records.Count -ne 1 -or (Get-FileHash -LiteralPath $updater).Hash -ne $records[0].sha256) { throw "ZIP 缺少已登记的更新脚本 $scriptName" }
    $bytes = [IO.File]::ReadAllBytes($updater)
    if (($bytes[0..2] -join ',') -ne '239,187,191') { throw "$scriptName 缺少 UTF-8 BOM" }
}
$checksum = Get-Content -LiteralPath $second.Checksum -Raw
if (!$checksum.StartsWith((Get-FileHash -LiteralPath $second.Zip).Hash, [StringComparison]::OrdinalIgnoreCase)) { throw 'SHA-256 不匹配' }
'PASS: 版本递增、失败重试、ZIP 内容及 SHA-256'

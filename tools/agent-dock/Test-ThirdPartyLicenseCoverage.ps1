#Requires -Version 7.4
$ErrorActionPreference='Stop'
$fixture=Join-Path ([IO.Path]::GetTempPath()) ('dock-license-coverage-'+[guid]::NewGuid())
New-Item -ItemType Directory $fixture | Out-Null
$helper=Join-Path $PSScriptRoot 'Export-ThirdPartyNotices.ps1'
$cargo=Join-Path $env:USERPROFILE '.cargo/bin/cargo.exe'
$raw=& $cargo metadata --locked --offline --filter-platform x86_64-pc-windows-msvc --format-version 1 --manifest-path (Join-Path $PSScriptRoot '../../src/agent-dock/mcp-bridge/Cargo.toml')
if($LASTEXITCODE -ne 0){throw 'metadata failed'}
$metadata=$raw -join "`n" | ConvertFrom-Json
$p=$metadata.packages | Where-Object name -eq 'unicode-ident'
$source=Split-Path $p.manifest_path
Copy-Item (Join-Path $source 'LICENSE-MIT') $fixture
Copy-Item (Join-Path $source 'LICENSE-APACHE') $fixture
$p.manifest_path=Join-Path $fixture 'Cargo.toml'
$meta=@{packages=@($p);resolve=@{root=$p.id;nodes=@(@{id=$p.id;deps=@()})}}
$path=Join-Path $fixture 'metadata.json'
$meta | ConvertTo-Json -Depth 20 | Set-Content $path
$output=Join-Path $fixture 'out'
$rejected=$false
try { & $helper -OutputDirectory $output -MetadataPaths @($path) } catch { $rejected=$_.Exception.Message -match 'missing-license-text' }
if(!$rejected){throw 'AND Unicode missing must fail: old implementation incorrectly succeeded'}
Copy-Item (Join-Path $source 'LICENSE-UNICODE') $fixture
& $helper -OutputDirectory $output -MetadataPaths @($path)
$before=(Get-FileHash (Join-Path $output 'third-party/manifest.json')).Hash
Remove-Item (Join-Path $fixture 'LICENSE-UNICODE')
$rejected=$false
try { & $helper -OutputDirectory $output -MetadataPaths @($path) } catch { $rejected=$_.Exception.Message -match 'missing-license-text' }
if(!$rejected -or (Get-FileHash (Join-Path $output 'third-party/manifest.json')).Hash -ne $before){throw 'AND failure must preserve previous output'}
Set-Content (Join-Path $fixture 'LICENSE-UNICODE') 'MIT text cannot stand in for Unicode original'
$rejected=$false
try { & $helper -OutputDirectory $output -MetadataPaths @($path) } catch { $rejected=$_.Exception.Message -match 'license-text-hash-mismatch' }
if(!$rejected){throw 'wrong text under expected filename must fail'}
$p.license='MIT AND Unknown-License'
$meta | ConvertTo-Json -Depth 20 | Set-Content $path
$rejected=$false
try { & $helper -OutputDirectory $output -MetadataPaths @($path) } catch { $rejected=$_.Exception.Message -match 'unreviewed-license-rule' }
if(!$rejected){throw 'unknown combination must fail closed'}
'PASS Unicode AND missing/recovery/preserved output, substituted-text rejection and unknown expression fail-closed'

#Requires -Version 7.4
$ErrorActionPreference = 'Stop'
$fixture = Join-Path ([IO.Path]::GetTempPath()) ('dock-notices-test-' + [guid]::NewGuid())
New-Item -ItemType Directory $fixture | Out-Null
function Assert($condition, $message) { if (!$condition) { throw $message } }
$packages = @()
foreach ($spec in @(@('root','1',''),@('dual','1','MIT OR Apache-2.0'),@('dual','2','MIT'),@('ring','1','Apache-2.0 AND ISC'),@('optional','1','MIT'))) {
    $name,$version,$license=$spec
    $dir=Join-Path $fixture "$name-$version"
    New-Item -ItemType Directory $dir | Out-Null
    Set-Content (Join-Path $dir 'Cargo.toml') ''
    if ($name -ne 'root') { Set-Content (Join-Path $dir 'LICENSE-MIT') 'actual copyright fixture' }
    if ($name -eq 'dual' -and $version -eq '1') { Set-Content (Join-Path $dir 'LICENSE-APACHE') 'Apache fixture' }
    if ($name -eq 'ring') {
        Set-Content (Join-Path $dir 'LICENSE') 'references to component licenses'
        New-Item -ItemType Directory (Join-Path $dir 'src/polyfill/once_cell') -Force | Out-Null
        Set-Content (Join-Path $dir 'src/polyfill/once_cell/LICENSE-APACHE') 'nested Apache'
        Set-Content (Join-Path $dir 'src/polyfill/once_cell/LICENSE-MIT') 'nested MIT'
        New-Item -ItemType Directory (Join-Path $dir 'src/nested') -Force | Out-Null
        Set-Content (Join-Path $dir 'src/nested/NOTICE') 'nested original'
        Set-Content (Join-Path $dir 'LICENSE-BoringSSL') 'Apache fixture'
        Set-Content (Join-Path $dir 'LICENSE-other-bits') 'ISC fixture'
    }
    $packages+=@{id="$name@$version";name=$name;version=$version;license=$license;source=$(if($name -eq 'root'){$null}else{'registry+fixture'});manifest_path=(Join-Path $dir 'Cargo.toml');license_file=$null}
}
$metadata=@{packages=$packages;resolve=@{root='root@1';nodes=@(@{id='root@1';deps=@(@{pkg='dual@1';dep_kinds=@(@{kind=$null})},@{pkg='dual@2';dep_kinds=@(@{kind='build'})},@{pkg='ring@1';dep_kinds=@(@{kind=$null})})})}}
$metaPath=Join-Path $fixture 'metadata.json'
$metadata | ConvertTo-Json -Depth 20 | Set-Content $metaPath
$output=Join-Path $fixture 'out'
$helper=Join-Path $PSScriptRoot 'Export-ThirdPartyNotices.ps1'
$rulesPath=Join-Path $fixture 'rules.json'
$rules=foreach($p in $packages | Where-Object source) {
    $root=Split-Path $p.manifest_path
    [ordered]@{name=$p.name;version=$p.version;source=$p.source;expression=$p.license;policy='retain-all-publisher-originals';requiredTexts=@(Get-ChildItem $root -File -Recurse | Where-Object Name -match '^(LICENSE|NOTICE)' | ForEach-Object {[ordered]@{path=[IO.Path]::GetRelativePath($root,$_.FullName).Replace('\','/');sha256=(Get-FileHash $_.FullName).Hash}})}
}
@{packages=@($rules)} | ConvertTo-Json -Depth 15 | Set-Content $rulesPath
$PSDefaultParameterValues=@{'Export-ThirdPartyNotices.ps1:LicenseRulesPath'=$rulesPath}
& $helper -OutputDirectory $output -MetadataPaths @($metaPath)
$manifest=Get-Content (Join-Path $output 'third-party/manifest.json') -Raw | ConvertFrom-Json
Assert ($manifest.packages.Count -eq 3) 'closure must exclude optional and preserve versions'
Assert (@($manifest.packages | Where-Object {$_.name -eq 'dual' -and $_.version -eq '2' -and $_.scopes -contains 'build'}).Count -eq 1) 'build scope absent'
Assert (@($manifest.files | Where-Object path -like '*src/nested/NOTICE').Count -eq 1) 'nested notice absent'
Assert (@($manifest.files | Where-Object path -like '*dual-1-*/LICENSE-APACHE').Count -eq 1) 'dual license absent'
$raw=Get-Content (Join-Path $output 'third-party/manifest.json') -Raw
Assert (!$raw.Contains($fixture)) 'absolute cache path leaked'
foreach($f in $manifest.files) { Assert ((Get-FileHash (Join-Path $output "third-party/$($f.path)")).Hash -eq $f.sha256) 'hash mismatch' }
$before=(Get-FileHash (Join-Path $output 'third-party/manifest.json')).Hash
& $helper -OutputDirectory $output -MetadataPaths @($metaPath)
Assert ((Get-FileHash (Join-Path $output 'third-party/manifest.json')).Hash -eq $before) 'repeated output differs'
Remove-Item (Join-Path $fixture 'ring-1/LICENSE-other-bits')
$rejected=$false
try { & $helper -OutputDirectory $output -MetadataPaths @($metaPath) } catch { $rejected=$_.Exception.Message -match 'missing-license-text: ring/' }
Assert $rejected 'missing ring component must fail'
Set-Content (Join-Path $fixture 'ring-1/LICENSE-other-bits') 'ISC fixture'
Remove-Item (Join-Path $fixture 'dual-2/LICENSE-MIT')
$rejected=$false
try { & $helper -OutputDirectory $output -MetadataPaths @($metaPath) } catch { $rejected=$_.Exception.Message -match 'missing-license-text' }
Assert $rejected 'missing original text must fail'
Assert ((Get-FileHash (Join-Path $output 'third-party/manifest.json')).Hash -eq $before) 'failure destroyed valid output'
Set-Content (Join-Path $fixture 'dual-2/LICENSE-MIT') 'actual copyright fixture'
$packages[2].license_file='MISSING-TEXT'
$metadata | ConvertTo-Json -Depth 20 | Set-Content $metaPath
$rejected=$false
try { & $helper -OutputDirectory $output -MetadataPaths @($metaPath) } catch { $rejected=$_.Exception.Message -match 'missing-license-text' }
Assert $rejected 'explicit license_file missing must fail despite standard license'
$packages[2].license_file='../dual-1/LICENSE-MIT'
$metadata | ConvertTo-Json -Depth 20 | Set-Content $metaPath
$rejected=$false
try { & $helper -OutputDirectory $output -MetadataPaths @($metaPath) } catch { $rejected=$_.Exception.Message -match 'license-file-path-escape' }
Assert $rejected 'license_file escape must fail'
Assert ((Get-FileHash (Join-Path $output 'third-party/manifest.json')).Hash -eq $before) 'failed explicit license_file destroyed output'
'PASS notices closure, optional exclusion, build scope, versions, nested originals, hash and atomic failure'

#Requires -Version 7.4
<#
.SYNOPSIS
从锁定 Windows 依赖及原始法务文件生成独立声明目录。
.DESCRIPTION
Args:
    OutputDirectory: licenses 父目录；仅替换其 third-party 子目录。
    MetadataPaths: 测试注入的已筛选 metadata 文件；生产留空。
    CargoExecutable: Cargo 命令路径。
Returns:
    生成的 manifest 路径。原始文本按字节复制，不进行编码转换。
Raises:
    缺原文、重解析路径、Cargo 解析失败时抛错并保留旧目录。
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string[]]$MetadataPaths,
    [string]$LicenseRulesPath,
    [string]$CargoExecutable = 'cargo',
    [string]$Target = 'x86_64-pc-windows-msvc'
)
$ErrorActionPreference='Stop'
$repository=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if($LicenseRulesPath -and !$MetadataPaths) { throw 'Custom license rules are restricted to fixture metadata' }
if(!$LicenseRulesPath) { $LicenseRulesPath=Join-Path $PSScriptRoot 'ThirdPartyLicenseRules.json' }
$licenseRules=(Get-Content -LiteralPath $LicenseRulesPath -Raw | ConvertFrom-Json).packages
function Assert-SafePath([string]$Path) {
    <#
    拒绝路径及其现存祖先中的重解析点。
    Args:
        Path: 待读取或写入的完整路径。
    Raises:
        任一祖先为重解析点时抛错。
    #>
    $current=[IO.Path]::GetFullPath($Path)
    while($current) {
        if((Test-Path -LiteralPath $current) -and ((Get-Item -LiteralPath $current -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "reparse-path: $current" }
        $current=Split-Path $current -Parent
    }
}
function Get-LegalFiles([string]$Directory) {
    <#
    递归发现法务原文，同时拒绝任何链接目录或文件。
    Args:
        Directory: 已验证的源码根。
    Returns:
        匹配许可、通知及版权文件名的文件。
    Raises:
        遇到重解析点时抛错。
    #>
    foreach($entry in Get-ChildItem -LiteralPath $Directory -Force) {
        if($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "reparse-path: $($entry.FullName)" }
        if($entry.PSIsContainer) { Get-LegalFiles $entry.FullName }
        elseif($entry.Name -match '^(?i:LICENSE|LICENCE|COPYING|NOTICE|COPYRIGHT)(?:$|[._-]|S\.)') { $entry.FullName }
    }
}
$output=[IO.Path]::GetFullPath($OutputDirectory)
Assert-SafePath $output
New-Item -ItemType Directory -Path $output -Force | Out-Null
$owned=Join-Path $output 'third-party'
Assert-SafePath $owned
$staging=Join-Path $output ('.third-party-stage-'+[guid]::NewGuid())
$backup=Join-Path $output ('.third-party-backup-'+[guid]::NewGuid())
New-Item -ItemType Directory $staging | Out-Null
$files=[Collections.Generic.List[object]]::new()
function Copy-Original([string]$Source,[string]$Relative) {
    <#
    按原始字节保存已验证原文并记录内容哈希。
    Args:
        Source: 原文路径。
        Relative: staging 下的相对路径。
    Raises:
        文件缺失、空文件或路径越界时抛错。
    #>
    Assert-SafePath $Source
    if(!(Test-Path -LiteralPath $Source -PathType Leaf) -or (Get-Item -LiteralPath $Source).Length -eq 0) { throw "missing-license-text: $Source" }
    $destination=[IO.Path]::GetFullPath((Join-Path $staging $Relative))
    if(!$destination.StartsWith($staging+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) { throw 'legal-path-escape' }
    New-Item -ItemType Directory (Split-Path $destination) -Force | Out-Null
    [IO.File]::Copy($Source,$destination,$false)
    $files.Add([ordered]@{path=$Relative.Replace('\','/');sha256=(Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash;bytes=(Get-Item -LiteralPath $destination).Length})
}
try {
    $inputs=@()
    if($MetadataPaths) {
        foreach($path in $MetadataPaths) { $inputs+=@{name='fixture';metadata=(Get-Content -LiteralPath $path -Raw | ConvertFrom-Json);active=$null} }
    } else {
        foreach($service in 'history-service','memory-service','mcp-bridge') {
            $manifest=Join-Path $repository "src/agent-dock/$service/Cargo.toml"
            $raw=& $CargoExecutable metadata --locked --filter-platform $Target --offline --format-version 1 --manifest-path $manifest
            if($LASTEXITCODE -ne 0) { throw "Cargo metadata failed: $service" }
            $tree=& $CargoExecutable tree --locked --offline --target $Target --edges normal,build --prefix none --no-dedupe --format '{p}' --manifest-path $manifest
            if($LASTEXITCODE -ne 0) { throw "Cargo tree failed: $service" }
            $active=@($tree | ForEach-Object { if($_ -match '^(\S+) v(\S+)') { "$($Matches[1])@$($Matches[2])" } } | Sort-Object -Unique)
            $inputs+=@{name=$service;metadata=($raw -join "`n" | ConvertFrom-Json);active=$active}
        }
    }
    $selected=@{}
    foreach($inputItem in $inputs) {
        $m=$inputItem.metadata
        $queue=[Collections.Generic.Queue[object]]::new()
        $queue.Enqueue(@{id=$m.resolve.root;scope='normal'})
        $seen=[Collections.Generic.HashSet[string]]::new()
        while($queue.Count) {
            $visit=$queue.Dequeue()
            if(!$seen.Add("$($visit.id)|$($visit.scope)")) { continue }
            $p=$m.packages | Where-Object id -eq $visit.id | Select-Object -First 1
            if(!$p) { throw 'metadata missing package identity' }
            if($null -ne $inputItem.active -and "$($p.name)@$($p.version)" -notin $inputItem.active) { continue }
            if($p.source) {
                $key="$($p.name)|$($p.version)|$($p.source)"
                if(!$selected.ContainsKey($key)) { $selected[$key]=@{package=$p;services=[Collections.Generic.HashSet[string]]::new();scopes=[Collections.Generic.HashSet[string]]::new()} }
                [void]$selected[$key].services.Add($inputItem.name)
                [void]$selected[$key].scopes.Add($visit.scope)
            }
            $node=$m.resolve.nodes | Where-Object id -eq $visit.id | Select-Object -First 1
            foreach($dep in $node.deps) {
                foreach($kind in $dep.dep_kinds) {
                    if($kind.kind -eq 'dev') { continue }
                    $scope=if($visit.scope -eq 'build' -or $kind.kind -eq 'build') {'build'} else {'normal'}
                    $queue.Enqueue(@{id=$dep.pkg;scope=$scope})
                }
            }
        }
    }
    $records=@()
    foreach($key in $selected.Keys | Sort-Object) {
        $item=$selected[$key]; $p=$item.package
        if(!$p.license) { throw "missing-license-expression: $($p.name)" }
        $root=[IO.Path]::GetFullPath((Split-Path $p.manifest_path))
        Assert-SafePath $root
        $legal=@(Get-LegalFiles $root)
        if($p.license_file) {
            $explicit=[IO.Path]::GetFullPath((Join-Path $root $p.license_file))
            if(!$explicit.StartsWith($root+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) { throw 'license-file-path-escape' }
            if(!(Test-Path -LiteralPath $explicit -PathType Leaf)) { throw "missing-license-text: $($p.name) license_file" }
            $legal+= $explicit
        }
        if(!$p.license_file -and !@($legal | Where-Object {[IO.Path]::GetFileName($_) -match '^(?i:LICENSE|LICENCE|COPYING)'}).Count) { throw "missing-license-text: $($p.name)@$($p.version)" }
        # 按已审核的包身份、完整表达式和原文哈希检查全部必要分支，未知组合拒绝生成。
        $rule=@($licenseRules | Where-Object {$_.name -eq $p.name -and $_.version -eq $p.version -and $_.source -eq $p.source -and $_.expression -ceq $p.license})
        if($rule.Count -ne 1 -or !$rule[0].requiredTexts.Count) { throw "unreviewed-license-rule: $($p.name)@$($p.version) [$($p.license)]" }
        $requiredTexts=@()
        foreach($required in $rule[0].requiredTexts) {
            $original=[IO.Path]::GetFullPath((Join-Path $root $required.path))
            if(!$original.StartsWith($root+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) { throw 'license-rule-path-escape' }
            Assert-SafePath $original
            if(!(Test-Path -LiteralPath $original -PathType Leaf)) { throw "missing-license-text: $($p.name)/$($required.path)" }
            if((Get-FileHash -LiteralPath $original -Algorithm SHA256).Hash -cne $required.sha256) { throw "license-text-hash-mismatch: $($p.name)/$($required.path)" }
            $requiredTexts+= [ordered]@{path=$required.path;sha256=$required.sha256}
        }
        if($p.name -eq 'ring') {
            foreach($required in 'LICENSE','LICENSE-BoringSSL','LICENSE-other-bits','src/polyfill/once_cell/LICENSE-APACHE','src/polyfill/once_cell/LICENSE-MIT') {
                if(!(Test-Path -LiteralPath (Join-Path $root $required) -PathType Leaf)) { throw "missing-license-text: ring/$required" }
            }
        }
        $sourceHash=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($p.source))).Substring(0,12).ToLowerInvariant()
        $prefix="crates/$($p.name)-$($p.version)-$sourceHash"
        $paths=@()
        foreach($source in $legal | Sort-Object -Unique) {
            $relative=[IO.Path]::GetRelativePath($root,$source).Replace('\','/')
            $path="$prefix/$relative"
            Copy-Original $source $path
            $paths+=$path
        }
        $records+= [ordered]@{name=$p.name;version=$p.version;source=$p.source;basePath=$prefix;license=$p.license;licensePolicy=$rule[0].policy;requiredTexts=$requiredTexts;services=@($item.services | Sort-Object);scopes=@($item.scopes | Sort-Object);files=$paths}
    }
    foreach($mapping in @(@('LICENSE','upstream/Windows-Terminal-LICENSE'),@('NOTICE.md','upstream/Windows-Terminal-NOTICE.md'),@('third_party/codync-mem/LICENSE','upstream/codync-mem-LICENSE'),@('third_party/codync-mem/LOCAL-PATCHES.md','upstream/codync-mem-LOCAL-PATCHES.md'),@('third_party/codync-mem/upstream-lock.json','upstream/codync-mem-upstream-lock.json'))) { Copy-Original (Join-Path $repository $mapping[0]) $mapping[1] }
    [ordered]@{schemaVersion=1;target=$Target;scopeDescription='Enabled normal/build dependency closure; includes host macros and build tools, not a binary-link assertion';packages=$records;files=@($files | Sort-Object path)} | ConvertTo-Json -Depth 20 | Set-Content (Join-Path $staging 'manifest.json') -Encoding utf8
    if(Test-Path -LiteralPath $owned) {
        $previousManifest=Join-Path $owned 'manifest.json'
        Assert-SafePath $previousManifest
        if(!(Test-Path -LiteralPath $previousManifest -PathType Leaf) -or (Get-Content -LiteralPath $previousManifest -Raw | ConvertFrom-Json).schemaVersion -ne 1) { throw 'refuse-unowned-notices-directory' }
        # 删除旧目录前递归检查，拒绝其中的任何重解析点。
        $null=@(Get-LegalFiles $owned)
        Move-Item -LiteralPath $owned -Destination $backup
    }
    try { Move-Item -LiteralPath $staging -Destination $owned } catch { if(Test-Path -LiteralPath $backup) { Move-Item -LiteralPath $backup -Destination $owned }; throw }
    if(Test-Path -LiteralPath $backup) { Remove-Item -LiteralPath $backup -Recurse -Force }
    Join-Path $owned 'manifest.json'
} finally {
    if(Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force }
}

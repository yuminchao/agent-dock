#Requires -Version 7.4
<#
.SYNOPSIS
用真实已构建布局验证机器来源完整集策略，不伪造成功构建记录。
.DESCRIPTION
Args: RuntimeDirectory 必须已有Build-Portable生成的真实build-origin；Configuration选择来源配置。
Returns: 在独立obj副本完成缺失/新增产物拒绝及符号策略验证。
Raises: 缺少真实记录、负例未拒绝或副本清理越界。
#>
[CmdletBinding()]
param([Parameter(Mandatory)][string]$RuntimeDirectory,[ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
$repository=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. (Join-Path $PSScriptRoot 'Build-Evidence.ps1')
$runtime=(Resolve-Path -LiteralPath $RuntimeDirectory).Path
$origin=Join-Path $runtime 'build-origin.json'
if(!(Test-Path -LiteralPath $origin -PathType Leaf)){throw '必须使用真实已完成构建，不创建模拟成功来源'}
$fixture=[IO.Path]::GetFullPath((Join-Path $repository ('obj/build-evidence-tests/'+[guid]::NewGuid().ToString('N'))))
$boundary=[IO.Path]::GetFullPath((Join-Path $repository 'obj'))+[IO.Path]::DirectorySeparatorChar
New-Item -ItemType Directory -Path $fixture -Force|Out-Null
try {
    foreach($file in Get-NativeBuildPayloadFiles $runtime){$target=Join-Path $fixture ([IO.Path]::GetRelativePath($runtime,$file.FullName));New-Item -ItemType Directory -Path (Split-Path $target -Parent) -Force|Out-Null;[IO.File]::Copy($file.FullName,$target)}
    Copy-Item -LiteralPath $origin -Destination (Join-Path $fixture 'build-origin.json')
    $null=Get-VerifiedBuildEvidence $repository $fixture $Configuration @(Get-NativeBuildPayloadFiles $fixture) $true
    $tests=0
    foreach($relative in @('TerminalApp.pdb','WindowsTerminal.pdb','TerminalApp.pri','Microsoft.Terminal.Control.winmd')){
        $target=Join-Path $fixture $relative
        if(!(Test-Path -LiteralPath $target -PathType Leaf)){throw "真实布局缺少负例目标：$relative"}
        $bytes=[IO.File]::ReadAllBytes($target)
        try {
            Remove-Item -LiteralPath $target
            $rejected=$false
            try {$null=Get-VerifiedBuildEvidence $repository $fixture $Configuration @(Get-NativeBuildPayloadFiles $fixture) $true}catch{if($_.Exception.Message-notmatch '缺少已构建产物'){throw};$rejected=$true}
            if(!$rejected){throw "遗漏产物未被拒绝：$relative"};++$tests
            if($relative.EndsWith('.pdb')){$withoutSymbols=@(Get-NativeBuildPayloadFiles $fixture|Where-Object Extension -ne '.pdb');$null=Get-VerifiedBuildEvidence $repository $fixture $Configuration $withoutSymbols $false;++$tests}
        } finally {[IO.File]::WriteAllBytes($target,$bytes)}
    }
    $extra=Join-Path $fixture 'not-built.dll';[IO.File]::WriteAllText($extra,'negative fixture only')
    try {$rejected=$false;try{$null=Get-VerifiedBuildEvidence $repository $fixture $Configuration @(Get-NativeBuildPayloadFiles $fixture) $true}catch{if($_.Exception.Message-notmatch '产物不匹配'){throw};$rejected=$true};if(!$rejected){throw '新插入产物未被拒绝'};++$tests}finally{Remove-Item -LiteralPath $extra}
    $null=Get-VerifiedBuildEvidence $repository $fixture $Configuration @(Get-NativeBuildPayloadFiles $fixture) $true
    "PASS BuildEvidencePolicy=$tests CompleteSet=1 SymbolsPolicy=1"
} finally {
    if(!$fixture.StartsWith($boundary,[StringComparison]::OrdinalIgnoreCase)-or((Get-Item -LiteralPath $fixture).Attributes-band[IO.FileAttributes]::ReparsePoint)){throw '拒绝清理非自有测试副本'}
    Remove-Item -LiteralPath $fixture -Recurse -Force
}

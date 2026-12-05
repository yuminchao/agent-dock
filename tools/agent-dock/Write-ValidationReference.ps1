#Requires -Version 7.4
<#
.SYNOPSIS
为冻结包写机器身份与Trilium文档引用；不声明测试或验收通过。
.DESCRIPTION
Args: PackageDirectory 为完整包；两个 NoteId 必须由 Trilium MCP 创建后提供。
Returns: validation-reference.json，仅含当前构建身份与正式文档位置。
Raises: 包身份改变、构建来源不匹配或缺少 Trilium 引用。此工具不接受测试日志作为通过证明。
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$PackageDirectory,
    [Parameter(Mandatory)][ValidatePattern('^[A-Za-z0-9_-]{8,64}$')][string]$TestNoteId,
    [Parameter(Mandatory)][ValidatePattern('^[A-Za-z0-9_-]{8,64}$')][string]$AcceptanceNoteId
)
$ErrorActionPreference='Stop'
$package=(Resolve-Path -LiteralPath $PackageDirectory).Path
$manifestPath=Join-Path $package 'build-manifest.json'
$manifest=Get-Content -LiteralPath $manifestPath -Raw|ConvertFrom-Json
if($manifest.provenance-ne'verified-completed-build-output' -or !$manifest.buildEvidence){throw '分发包没有已核验构建来源'}
$originPath=Join-Path $package 'build-origin.json'
if((Get-FileHash -LiteralPath $originPath).Hash-ne$manifest.buildEvidence.sha256){throw '构建来源文件已改变'}
foreach($file in $manifest.files){
    if($file.path-match '(^/|\\|:|(^|/)\.\.(/|$))'){throw '无效清单路径'}
    $target=Join-Path $package $file.path
    if(!(Test-Path -LiteralPath $target -PathType Leaf)-or(Get-FileHash -LiteralPath $target).Hash-ne$file.sha256){throw "包文件缺失或已改变：$($file.path)"}
}
$reference=[ordered]@{
    schemaVersion=1;kind='trilium-document-reference';recordedUtc=[DateTime]::UtcNow.ToString('o');claimsAcceptance=$false
    formalRecords=@{system='Trilium';testNoteId=$TestNoteId;acceptanceNoteId=$AcceptanceNoteId}
    manifestSha256=(Get-FileHash -LiteralPath $manifestPath).Hash;buildOriginSha256=$manifest.buildEvidence.sha256
}
$reference|ConvertTo-Json -Depth 5|Set-Content -LiteralPath (Join-Path $package 'validation-reference.json') -Encoding utf8
[pscustomobject]@{Reference=(Join-Path $package 'validation-reference.json');FormalAcceptanceNoteId=$AcceptanceNoteId;ClaimsAcceptance=$false}
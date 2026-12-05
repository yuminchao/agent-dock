#Requires -Version 7.4
<#
.SYNOPSIS
核对完整布局 PRI 内的编译 XBF 与当前配置的本地编译输出。
.DESCRIPTION
Args: RuntimeDirectory 为已准备布局；Configuration 选择编译来源；LogDirectory 为新审计目录。
Returns: 非零且全部匹配的资源计数与逐项 SHA256。
Raises: PRI 导出失败、缺失资源、重复来源冲突、零资源或哈希不匹配。
#>
param(
    [Parameter(Mandatory)][string]$RuntimeDirectory,
    [ValidateSet('Debug','Release')][string]$Configuration='Release',
    [string]$LogDirectory
)
$ErrorActionPreference='Stop'
$repository=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if(!$LogDirectory){$LogDirectory=Join-Path $repository ('obj/native-layout-validation/'+[guid]::NewGuid().ToString('N'))}
if(Test-Path -LiteralPath $LogDirectory){throw '审计目录必须不存在'}
New-Item -ItemType Directory -Path $LogDirectory -Force|Out-Null
$dump=Join-Path $LogDirectory 'resources.xml'
$makepri=Get-Command makepri.exe -ErrorAction SilentlyContinue
$makepriPath=if($makepri){$makepri.Source}else{Join-Path (Get-ItemPropertyValue 'HKLM:\Software\Microsoft\Windows Kits\Installed Roots' -Name KitsRoot10) 'bin/10.0.26100.0/x64/makepri.exe'}
& $makepriPath dump /if (Join-Path $RuntimeDirectory 'resources.pri') /of $dump /dt detailed *> (Join-Path $LogDirectory 'makepri.log')
if($LASTEXITCODE){throw 'PRI 导出失败'}
[xml]$xml=Get-Content -LiteralPath $dump -Raw
$expected=@{}
Get-ChildItem (Join-Path $repository "obj/x64/$Configuration") -Filter '*.xbf' -File -Recurse|ForEach-Object {
    $normalized=$_.FullName.Replace('\','/');$index=$normalized.IndexOf('/embed/')
    if($index -ge 0){
        $relative=$normalized.Substring($index+7);$hash=(Get-FileHash -LiteralPath $_.FullName).Hash
        if($expected.ContainsKey($relative)-and $expected[$relative]-ne$hash){throw "重复编译来源冲突：$relative"}
        $expected[$relative]=$hash
    }
}
if(!$expected.Count){throw '本地编译 XBF 计数为零'}
$matched=@{}
$records=foreach($entry in $xml.SelectNodes("//NamedResource[contains(@name,'.xbf')]")){
    $relative=$entry.uri -replace '^ms-resource://Application/Files/',''
    if($expected.ContainsKey($relative)){
        foreach($candidate in $entry.SelectNodes('Candidate/Base64Value')){
            $hash=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Convert]::FromBase64String($candidate.InnerText)))
            if($hash-ne$expected[$relative]){throw "布局含过期编译资源：$relative"}
            $matched[$relative]=$true
            [pscustomobject]@{resource=$relative;sha256=$hash;sourceMatch=$true}
        }
    }
}
foreach($relative in $expected.Keys){if(!$matched.ContainsKey($relative)){throw "布局缺少编译资源：$relative"}}
$records|Sort-Object resource|ConvertTo-Json|Set-Content (Join-Path $LogDirectory 'xbf-hashes.json')
[pscustomobject]@{VerifiedXbf=$matched.Count;LogDirectory=$LogDirectory}

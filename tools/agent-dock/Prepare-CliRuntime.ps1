#Requires -Version 7.4
<#
.SYNOPSIS
核验并复制固定 Windows x64 Node 和完整许可，不执行全局安装。
.DESCRIPTION
Args:
    OutputDirectory: 运行布局根目录。
    NodeExecutable: 显式提供的 Node 24.10.0 文件，或环境变量 AGENT_DOCK_NODE_SOURCE。
    LicensePath: 官方完整许可的本地缓存路径。
    VerifyOnly: 仅验证已有运行布局。
Returns:
    成功时返回运行时路径。
Raises:
    文件缺失或哈希不符时失败，不运行未经验证的二进制。
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$NodeExecutable=$env:AGENT_DOCK_NODE_SOURCE,
    [string]$LicensePath,
    [switch]$VerifyOnly
)
$ErrorActionPreference='Stop'
$repository=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$lockPath=Join-Path $PSScriptRoot 'CliRuntime.lock.json'
$lock=Get-Content -LiteralPath $lockPath -Raw | ConvertFrom-Json
$target=Join-Path $OutputDirectory 'runtime/node'
if($VerifyOnly){
    $NodeExecutable=Join-Path $target 'node.exe'
    $LicensePath=Join-Path $target 'LICENSE'
}else{
    if(!$NodeExecutable){$NodeExecutable=Join-Path $repository 'obj/cli-runtime-cache/node.exe'}
    if(!$LicensePath){$LicensePath=Join-Path $repository 'obj/node-v24.10.0-LICENSE'}
}
foreach($item in @(@($NodeExecutable,$lock.sha256),@($LicensePath,$lock.licenseSha256))){
    if(!(Test-Path -LiteralPath $item[0] -PathType Leaf)){throw "RuntimeUnavailable: $($item[0])"}
    if((Get-FileHash -LiteralPath $item[0] -Algorithm SHA256).Hash -cne $item[1]){throw 'RuntimeHashMismatch'}
}
if(!$VerifyOnly){
    New-Item -ItemType Directory -Path $target -Force | Out-Null
    Copy-Item -LiteralPath $NodeExecutable -Destination (Join-Path $target 'node.exe') -Force
    Copy-Item -LiteralPath $LicensePath -Destination (Join-Path $target 'LICENSE') -Force
    Copy-Item -LiteralPath $lockPath -Destination (Join-Path $target 'manifest.json') -Force
    $scripts=Join-Path $OutputDirectory 'cli-runtime'
    New-Item -ItemType Directory -Path $scripts -Force | Out-Null
    Copy-Item -Path (Join-Path $repository 'src/agent-dock/cli-runtime/*') -Destination $scripts -Recurse -Force
}else{
    $actual=Get-Content -LiteralPath (Join-Path $target 'manifest.json') -Raw | ConvertFrom-Json
    foreach($field in 'version','platform','source','sha256','licenseSource','licenseSha256'){
        if($actual.$field -cne $lock.$field){throw 'RuntimeManifestMismatch'}
    }
    foreach($file in 'driver.mjs','protocol.mjs','protocol-v1.schema.json','common/process.mjs','common/strict-json.mjs',
        'codex-chat-driver.mjs','clients/codex-chat.mjs','clients/codex-app-server.mjs',
        'clients/antigravity.mjs','clients/antigravity-config.mjs','clients/antigravity-bridge.mjs'){
        $packaged=Join-Path $OutputDirectory "cli-runtime/$file"
        if(!(Test-Path -LiteralPath $packaged -PathType Leaf)){throw "RuntimeScriptMissing: $file"}
        $source=Join-Path $repository "src/agent-dock/cli-runtime/$file"
        if((Get-FileHash -LiteralPath $packaged -Algorithm SHA256).Hash -cne (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash){throw "RuntimeScriptHashMismatch: $file"}
    }
}
Write-Output $target

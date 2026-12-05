#Requires -Version 7.4
<#
.SYNOPSIS
构建包含完整 XAML 依赖和合并资源的原生 EXE 目录。
.DESCRIPTION
Args:
    Configuration: Debug 或 Release。
    VcpkgRoot: 可选 vcpkg 工具目录；未指定时沿用环境或上游默认规则。
    Portable: 在开发输出目录创建 .portable 标记，隔离原生终端配置。
    IncludeTests: 在同一构建图中生成匹配配置的原生测试程序集，随后才准备资源布局。
Returns:
    成功时返回输出目录及 EXE 路径；不自动启动程序或修改系统配置。
Raises:
    依赖缺失、构建失败或输出布局不完整时以非零结束。
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')][string]$Configuration = 'Debug',
    [string]$VcpkgRoot,
    [switch]$Portable,
    [switch]$IncludeTests
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$repository = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. (Join-Path $PSScriptRoot 'Build-Evidence.ps1')
$buildStartedUtc=[DateTime]::UtcNow.ToString('o')
$sourceBefore=Get-BuildSourceIdentity $repository
Push-Location $repository
try {
    $dotnetDirectory = Join-Path $env:ProgramFiles 'dotnet'
    if (Test-Path -LiteralPath (Join-Path $dotnetDirectory 'dotnet.exe')) {
        $env:PATH = $dotnetDirectory + [IO.Path]::PathSeparator + $env:PATH
    }
    if ($VcpkgRoot) {
        if (!(Test-Path -LiteralPath (Join-Path $VcpkgRoot 'vcpkg.exe'))) {
            throw '指定的 vcpkg 目录中不存在 vcpkg.exe'
        }
        $env:VCPKG_ROOT = (Resolve-Path -LiteralPath $VcpkgRoot).Path
    }
    # Rust 服务与原生宿主一起交付，分别持有数据库和设置。
    $cargoCommand = Get-Command cargo.exe -ErrorAction SilentlyContinue
    if ($cargoCommand) {
        $cargoExecutable = $cargoCommand.Source
    } else {
        $cargoExecutable = Join-Path $env:USERPROFILE '.cargo/bin/cargo.exe'
        if (!(Test-Path -LiteralPath $cargoExecutable -PathType Leaf)) {
            throw '未找到 Cargo，请安装 Rust 工具链或配置 PATH'
        }
        $env:PATH = (Split-Path $cargoExecutable -Parent) + [IO.Path]::PathSeparator + $env:PATH
    }
    $services = @(
        @{ Project = 'history-service'; Binary = 'history-service.exe' },
        @{ Project = 'memory-service'; Binary = 'memory-service.exe' },
        @{ Project = 'mcp-bridge'; Binary = 'agent-dock-mcp.exe' }
    )
    foreach ($service in $services) {
        & $cargoExecutable build --locked --release --manifest-path "src/agent-dock/$($service.Project)/Cargo.toml"
        if ($LASTEXITCODE -ne 0) { throw "$($service.Project) 构建失败，退出码 $LASTEXITCODE" }
    }
    Import-Module ./tools/OpenConsole.psm1 -Force
    Set-MsbuildDevEnvironment
    . (Join-Path $PSScriptRoot 'Restore-NativeDependencies.ps1')
    Restore-NativeDependencies -Repository $repository
    # 使用上游解决方案的项目目标，保留生成头文件等仅在解决方案中声明的依赖顺序。
    $nativeTargets=if($IncludeTests){'/t:Terminal\Window\WindowsTerminal;Terminal\Tests\TerminalApp_UnitTests'}else{'/t:Terminal\Window\WindowsTerminal'}
    & msbuild.exe ./OpenConsole.slnx $nativeTargets `
        "/p:Configuration=$Configuration" /p:Platform=x64 /m /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "原生 EXE 构建失败，退出码 $LASTEXITCODE" }
    # Build 不会在命令行自动生成可直接运行的 XAML 布局，必须显式执行上游准备目标。
    & msbuild.exe ./src/cascadia/WindowsTerminal/WindowsTerminal.vcxproj `
        "/p:SolutionDir=$repository\" "/p:Configuration=$Configuration" /p:Platform=x64 `
        /t:_WTPrepareUnpackagedLayoutForRun /m /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "原生 EXE 构建失败，退出码 $LASTEXITCODE" }
    $outputDirectory = Join-Path $repository "bin/x64/$Configuration/WindowsTerminal"
    $resourceAudit=& (Join-Path $PSScriptRoot 'Test-NativeLayoutResources.ps1') -RuntimeDirectory $outputDirectory -Configuration $Configuration
    $resourceAudit|Out-Host
    foreach ($requiredFile in @('WindowsTerminal.exe', 'TerminalApp.dll', 'Microsoft.UI.Xaml.dll', 'resources.pri', 'OpenConsole.exe')) {
        if (!(Test-Path -LiteralPath (Join-Path $outputDirectory $requiredFile) -PathType Leaf)) {
            throw "运行布局缺少 $requiredFile"
        }
    }
    foreach ($service in $services) {
        Copy-Item -LiteralPath (Join-Path $repository "src/agent-dock/$($service.Project)/target/release/$($service.Binary)") -Destination $outputDirectory
    }
    $adapterOutput = Join-Path $outputDirectory 'adapters'
    New-Item -ItemType Directory -Path $adapterOutput -Force | Out-Null
    foreach ($adapter in @('codex', 'claude-code', 'opencode', 'dsh', 'common')) {
        Copy-Item -LiteralPath (Join-Path $repository "src/agent-dock/adapters/$adapter") -Destination $adapterOutput -Recurse -Force
    }
    $bootstrapScriptsSource = Join-Path $repository 'src/agent-dock/bootstrap-scripts'
    if (Test-Path -LiteralPath $bootstrapScriptsSource -PathType Container) {
        $bootstrapScriptsOutput = Join-Path $outputDirectory 'bootstrap-scripts'
        New-Item -ItemType Directory -Path $bootstrapScriptsOutput -Force | Out-Null
        Copy-Item -Path (Join-Path $bootstrapScriptsSource '*.bat') -Destination $bootstrapScriptsOutput -Force
    }
    & (Join-Path $PSScriptRoot 'Prepare-CliRuntime.ps1') -OutputDirectory $outputDirectory | Out-Host
    $licenseOutput = Join-Path $outputDirectory 'licenses'
    New-Item -ItemType Directory -Path $licenseOutput -Force | Out-Null
    $fonts = Join-Path $repository 'res/fonts'
    foreach ($font in @('CascadiaCode.ttf','CascadiaCodeItalic.ttf','CascadiaMono.ttf','CascadiaMonoItalic.ttf','NotoSansSC.ttf')) {
        Copy-Item -LiteralPath (Join-Path $fonts $font) -Destination $outputDirectory
    }
    foreach ($license in @('Cascadia-OFL.txt','NotoSansSC-OFL.txt')) {
        Copy-Item -LiteralPath (Join-Path $fonts $license) -Destination $licenseOutput
    }
    Copy-Item -LiteralPath (Join-Path $repository 'LICENSE') -Destination (Join-Path $licenseOutput 'Windows-Terminal-LICENSE')
    Copy-Item -LiteralPath (Join-Path $repository 'third_party/codync-mem/LICENSE') -Destination (Join-Path $licenseOutput 'codync-mem-LICENSE')
    & (Join-Path $PSScriptRoot 'Export-ThirdPartyNotices.ps1') -OutputDirectory $licenseOutput -CargoExecutable $cargoExecutable | Out-Host
    if ($Portable) {
        $marker = Join-Path $outputDirectory '.portable'
        if (!(Test-Path -LiteralPath $marker)) { New-Item -ItemType File -Path $marker | Out-Null }
    }
    & (Join-Path $PSScriptRoot 'Initialize-LoggingLayout.ps1') -Root $outputDirectory
    # 仅在所有真实构建/布局/服务/资源检查成功后生成来源记录；不预填任何验收结论。
    $sourceAfter=Get-BuildSourceIdentity $repository
    if($sourceBefore.commit-ne$sourceAfter.commit -or $sourceBefore.fingerprint-ne$sourceAfter.fingerprint){throw '构建期间源码输入改变，不能生成一致来源证明'}
    $outputIdentity=@(Get-NativeBuildPayloadFiles $outputDirectory|ForEach-Object {[ordered]@{path=[IO.Path]::GetRelativePath($outputDirectory,$_.FullName).Replace('\','/');sha256=(Get-FileHash -LiteralPath $_.FullName).Hash;bytes=$_.Length}})
    $origin=[ordered]@{
        schemaVersion=1;kind='native-build-origin';succeeded=$true;configuration=$Configuration;platform='x64';includeTests=[bool]$IncludeTests
        startedUtc=$buildStartedUtc;completedUtc=[DateTime]::UtcNow.ToString('o');source=$sourceBefore;sourceUnchanged=$true
        sourceScope='repository-build-inputs';msbuildVersion=(Get-Item (Get-Command msbuild.exe).Source).VersionInfo.FileVersion
        targets=$nativeTargets;verifiedXbf=$resourceAudit.VerifiedXbf
        testsAssembly=$(if($IncludeTests){@{sha256=(Get-FileHash (Join-Path $repository "bin/x64/$Configuration/UnitTests_TerminalApp/Terminal.App.Unit.Tests.dll")).Hash;pdbSha256=(Get-FileHash (Join-Path $repository "bin/x64/$Configuration/UnitTests_TerminalApp/Terminal.App.Unit.Tests.pdb")).Hash}}else{$null})
        xbf=@(Get-Content (Join-Path $resourceAudit.LogDirectory 'xbf-hashes.json') -Raw|ConvertFrom-Json)
        outputs=$outputIdentity
    }
    $origin|ConvertTo-Json -Depth 8|Set-Content -LiteralPath (Join-Path $outputDirectory 'build-origin.json') -Encoding utf8
    [PSCustomObject]@{
        Directory = $outputDirectory
        Exe = Join-Path $outputDirectory 'WindowsTerminal.exe'
        Configuration = $Configuration
    }
} finally { Pop-Location }

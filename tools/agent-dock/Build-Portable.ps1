#Requires -Version 7.4
<#
.SYNOPSIS
构建包含完整 XAML 依赖和合并资源的原生 EXE 目录。
.DESCRIPTION
Args:
    Configuration: Debug 或 Release。
    VcpkgRoot: 可选 vcpkg 工具目录；未指定时沿用环境或上游默认规则。
    Portable: 在开发输出目录创建 .portable 标记，隔离原生终端配置。
Returns:
    成功时返回输出目录及 EXE 路径；不自动启动程序或修改系统配置。
Raises:
    依赖缺失、构建失败或输出布局不完整时以非零结束。
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')][string]$Configuration = 'Debug',
    [string]$VcpkgRoot,
    [switch]$Portable
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$repository = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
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
    & msbuild.exe ./OpenConsole.slnx '/t:Terminal\Window\WindowsTerminal' `
        "/p:Configuration=$Configuration" /p:Platform=x64 /m /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "原生 EXE 构建失败，退出码 $LASTEXITCODE" }
    # Build 不会在命令行自动生成可直接运行的 XAML 布局，必须显式执行上游准备目标。
    & msbuild.exe ./src/cascadia/WindowsTerminal/WindowsTerminal.vcxproj `
        "/p:SolutionDir=$repository\" "/p:Configuration=$Configuration" /p:Platform=x64 `
        /t:_WTPrepareUnpackagedLayoutForRun /m /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "原生 EXE 构建失败，退出码 $LASTEXITCODE" }
    $outputDirectory = Join-Path $repository "bin/x64/$Configuration/WindowsTerminal"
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
    foreach ($adapter in @('codex', 'claude-code', 'opencode', 'dsh')) {
        Copy-Item -LiteralPath (Join-Path $repository "src/agent-dock/adapters/$adapter") -Destination $adapterOutput -Recurse -Force
    }
    $licenseOutput = Join-Path $outputDirectory 'licenses'
    New-Item -ItemType Directory -Path $licenseOutput -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $repository 'LICENSE') -Destination (Join-Path $licenseOutput 'Windows-Terminal-LICENSE')
    Copy-Item -LiteralPath (Join-Path $repository 'third_party/codync-mem/LICENSE') -Destination (Join-Path $licenseOutput 'codync-mem-LICENSE')
    & (Join-Path $PSScriptRoot 'Export-ThirdPartyNotices.ps1') -OutputDirectory $licenseOutput -CargoExecutable $cargoExecutable | Out-Host
    if ($Portable) {
        $marker = Join-Path $outputDirectory '.portable'
        if (!(Test-Path -LiteralPath $marker)) { New-Item -ItemType File -Path $marker | Out-Null }
    }
    [PSCustomObject]@{
        Directory = $outputDirectory
        Exe = Join-Path $outputDirectory 'WindowsTerminal.exe'
        Configuration = $Configuration
    }
} finally { Pop-Location }

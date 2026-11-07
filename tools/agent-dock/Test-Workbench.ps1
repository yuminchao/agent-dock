#Requires -Version 7.4
<#
.SYNOPSIS
验证固定上游的开发环境，执行原生构建及默认单元测试。
.DESCRIPTION
Args:
    PreflightOnly: 仅检查依赖，不下载、构建或部署。
Returns:
    成功返回零；失败抛出异常，进程返回非零。
Raises:
    工具缺失、版本不足、环境初始化失败或任一原生命令失败。
#>
[CmdletBinding()]
param([switch]$PreflightOnly)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
Push-Location $root
try {
    Get-Command git -ErrorAction Stop | Out-Null
    $sha = git rev-parse HEAD
    if ($LASTEXITCODE -ne 0) { throw 'Git 检查失败' }
    Write-Host "当前提交: $sha"
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (!(Test-Path $vswhere)) { throw '缺少 Visual Studio Installer/vswhere；需要 VS 2026 18.6+、C++ 桌面与 WinUI 工作负载，详见 docs/development/windows-build.md' }
    $instances = & $vswhere -latest -products '*' -version '[18.6,)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json | ConvertFrom-Json
    if ($LASTEXITCODE -ne 0 -or !$instances) { throw '未找到 VS 18.6+ 和 x64/x86 MSVC 组件' }
    $sdkRoot = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots' -ErrorAction Stop).KitsRoot10
    $sdkVersions = @(Get-ChildItem (Join-Path $sdkRoot 'Include') -Directory | Where-Object { $_.Name -match '^10\.0\.26100\.\d+$' })
    if (!$sdkVersions) { throw '缺少 Windows SDK 26100 头文件目录' }
    $sdkPackages = @(Get-ItemProperty 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*', 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*' -ErrorAction SilentlyContinue | Where-Object { $_.DisplayName -like '*Windows Software Development Kit*' -and $_.DisplayVersion -match '^10\.[01]\.26100\.(\d+)$' -and [int]$Matches[1] -ge 8249 })
    if (!$sdkPackages) { throw '无法从安装记录确认 SDK 26100 补丁 >=8249；请核实 SDK 安装器版本，不能仅凭 Include/10.0.26100.0 判定通过' }
    $developerMode = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\AppModelUnlock' -ErrorAction SilentlyContinue
    if (!$developerMode -or $developerMode.AllowDevelopmentWithoutDevLicense -ne 1) { Write-Warning '部署条件未满足：未启用开发者模式；继续检查编译环境及运行构建/测试，本脚本不会修改系统设置。需要部署的测试若失败将正常报错。' }
    Write-Host "VS: $($instances.installationVersion); SDK: $($sdkVersions.Name -join ', ')"
    if ($PreflightOnly) { Write-Host '已检查的登记项通过；未验证 WinUI/.NET targeting pack、MSVC/SDK 实际工具完整性，未执行构建、测试或部署'; return }
    if (Test-Path .gitmodules) {
        git submodule update --init --recursive
        if ($LASTEXITCODE -ne 0) { throw '子模块恢复失败' }
    }
    $upstreamModule = Import-Module ./tools/OpenConsole.psm1 -Force -PassThru
    # 在原生命令实际所属模块设置偏好；脚本调用方的偏好不会可靠跨模块继承。
    $savedPreferences = & $upstreamModule {
        $saved = @($script:ErrorActionPreference, $script:PSNativeCommandUseErrorActionPreference)
        $script:ErrorActionPreference = 'Stop'
        $script:PSNativeCommandUseErrorActionPreference = $true
        return ,$saved
    }
    try {
    $global:LASTEXITCODE = 0
    Set-MsBuildDevEnvironment
    if ($LASTEXITCODE -ne 0) { throw '开发环境初始化失败' }
    Get-Command msbuild.exe -ErrorAction Stop | Out-Null
    $global:LASTEXITCODE = 0
    Invoke-OpenConsoleBuild /p:Configuration=Debug /p:Platform=x64
    if ($LASTEXITCODE -ne 0) { throw '构建失败' }
    # 原生错误偏好使模块内部每个 NuGet/MSBuild/TAEF 非零退出立即抛错，避免后续成功覆盖。
    $global:LASTEXITCODE = 0
    Invoke-OpenConsoleTests -Platform x64 -Configuration Debug
    if ($LASTEXITCODE -ne 0) { throw '单元测试失败' }
    Write-Host '原生构建及默认单元测试通过；部署、交互与兼容验收仍需单独执行'
    } finally {
        & $upstreamModule {
            param($Saved)
            $script:ErrorActionPreference = $Saved[0]
            $script:PSNativeCommandUseErrorActionPreference = $Saved[1]
        } $savedPreferences
    }
} finally { Pop-Location }

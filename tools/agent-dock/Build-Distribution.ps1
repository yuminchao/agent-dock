#Requires -Version 7.4
<#
.SYNOPSIS
从完整原生运行布局生成独立的分发目录及文件身份清单。
.DESCRIPTION
Args:
    OutputDirectory: 新目录或空目录，拒绝覆盖已有内容。
    Configuration: 原生构建配置。
    VcpkgRoot: 传给完整构建脚本的可选工具目录。
    SkipBuild: 只验证和打包已有布局，不证明源码与二进制一致。
    RuntimeDirectory: SkipBuild 时使用的布局路径。
    IncludeSymbols: 包含 PDB 调试符号。
Returns:
    分发目录和清单路径；不启动应用。
Raises:
    构建失败、缺少必要资源、目录链接或目标非空时抛出异常。
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidateSet('Debug','Release')][string]$Configuration = 'Debug',
    [string]$VcpkgRoot,
    [switch]$SkipBuild,
    [string]$RuntimeDirectory,
    [switch]$IncludeSymbols
)
$ErrorActionPreference = 'Stop'
$repository = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$destination = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $destination) {
    $target = Get-Item -LiteralPath $destination -Force
    if (!$target.PSIsContainer -or ($target.Attributes -band [IO.FileAttributes]::ReparsePoint) -or @(Get-ChildItem -LiteralPath $destination -Force).Count) { throw '目标必须是新目录或非链接空目录' }
}
if ($RuntimeDirectory -and !$SkipBuild) { throw 'RuntimeDirectory 仅允许与 SkipBuild 一起使用' }
$buildStarted = $null
$buildCompleted = $null
if (!$SkipBuild) {
    $buildStarted = [DateTime]::UtcNow.ToString('o')
    $buildArgs = @{Configuration=$Configuration}
    if ($VcpkgRoot) { $buildArgs.VcpkgRoot = $VcpkgRoot }
    & (Join-Path $PSScriptRoot 'Build-Portable.ps1') @buildArgs | Out-Host
    $buildCompleted = [DateTime]::UtcNow.ToString('o')
}
if (!$RuntimeDirectory) { $RuntimeDirectory = Join-Path $repository "bin/x64/$Configuration/WindowsTerminal" }
$runtime = (Resolve-Path -LiteralPath $RuntimeDirectory).Path
if ((Get-Item -LiteralPath $runtime).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw '运行布局根目录不能是链接' }
if ($destination.StartsWith($runtime.TrimEnd('\','/') + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or $destination -eq $runtime) { throw '目标不能位于运行布局内' }
$required = @('WindowsTerminal.exe','TerminalApp.dll','TerminalConnection.dll','TerminalThemeHelpers.dll','Microsoft.Terminal.Control.dll','Microsoft.Terminal.Settings.Model.dll','Microsoft.Terminal.Settings.Editor.dll','Microsoft.Terminal.UI.dll','Microsoft.Terminal.UI.Markdown.dll','Microsoft.UI.Xaml.dll','resources.pri','OpenConsole.exe','history-service.exe','memory-service.exe','agent-dock-mcp.exe')
$required += @('TerminalApp/App.xaml','TerminalApp/TerminalPage.xaml','TerminalApp/DockSidebar.xaml','Microsoft.Terminal.Control/TermControl.xaml','Microsoft.Terminal.Settings.Editor/Actions.xaml','Microsoft.Terminal.UI.Markdown/CodeBlock.xaml','_xaml/resources.pri','_xaml/Microsoft.UI.Xaml.dll','licenses/Windows-Terminal-LICENSE','licenses/codync-mem-LICENSE','adapters/opencode/vendor/jsonc-parser/LICENSE.md','adapters/opencode/vendor/jsonc-parser/lib/umd/main.js','adapters/codex/source.mjs','adapters/codex/hook-mcp.mjs','adapters/codex/opening-config.mjs','adapters/opencode/plugin.mjs','adapters/opencode/prepare-config.mjs','adapters/dsh/source-plugin.mjs','adapters/dsh/runtime-merge.mjs','adapters/codex/capabilities.json','adapters/claude-code/capabilities.json','adapters/opencode/capabilities.json','adapters/dsh/capabilities.json')
# 四种正式适配入口的本地运行依赖闭包（外部客户端自带模块除外）。
$required += @('adapters/claude-code/hooks/forward.cjs','adapters/claude-code/hooks/hooks.json','adapters/claude-code/.claude-plugin/plugin.json','adapters/codex/strict-json.mjs','adapters/codex/forward.mjs','adapters/opencode/capture-core.mjs','adapters/opencode/vendor/jsonc-parser/package.json','adapters/opencode/vendor/jsonc-parser/lib/umd/impl/parser.js','adapters/opencode/vendor/jsonc-parser/lib/umd/impl/format.js','adapters/opencode/vendor/jsonc-parser/lib/umd/impl/edit.js','adapters/opencode/vendor/jsonc-parser/lib/umd/impl/scanner.js','adapters/opencode/vendor/jsonc-parser/lib/umd/impl/string-intern.js')
$resourceDirectories = @('_xaml','TerminalApp','Microsoft.Terminal.Control','Microsoft.Terminal.Settings.Editor','Microsoft.Terminal.UI.Markdown','adapters','licenses')
foreach ($name in $required) { if (!(Test-Path -LiteralPath (Join-Path $runtime $name) -PathType Leaf)) { throw "布局缺少 $name" } }
foreach ($name in $resourceDirectories + @('adapters/codex','adapters/claude-code','adapters/opencode','adapters/dsh')) { if (!(Test-Path -LiteralPath (Join-Path $runtime $name) -PathType Container)) { throw "布局缺少 $name" } }
$excludedDirectories = @('settings','memory','history','chat','chats','cache','caches','.cache','.git')
# vendor 可以包含插件的运行依赖，不按扩展名裁剪资源目录。
function Get-DistributionFiles {
    <#
    遍历已知资源树，排除运行数据，拒绝目录链接越界。
    Args:
        Directory: 受信任构建布局中的资源目录。
    Returns:
        可物化复制的文件对象。
    Raises:
        遇到目录重解析点时抛出异常。
    #>
    param([IO.DirectoryInfo]$Directory)
    if ($Directory.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "拒绝目录重解析点: $($Directory.Name)" }
    foreach ($entry in Get-ChildItem -LiteralPath $Directory.FullName -Force) {
        if ($entry.PSIsContainer) {
            if ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "拒绝目录重解析点: $($entry.Name)" }
            if ($entry.Name -notin $excludedDirectories) { Get-DistributionFiles $entry }
        } elseif ($entry.Name -ne '.portable' -and $entry.Name -notmatch '(?i)\.(db|sqlite|sqlite3)(-wal|-shm)?$|\.(log|journal)$' -and ($IncludeSymbols -or $entry.Extension -ne '.pdb')) { $entry }
    }
}
$files = @(Get-ChildItem -LiteralPath $runtime -File -Force | Where-Object { $_.Extension -in @('.exe','.dll','.pri','.winmd','.xml') -or ($IncludeSymbols -and $_.Extension -eq '.pdb') })
foreach ($directory in $resourceDirectories) { $files += @(Get-DistributionFiles (Get-Item -LiteralPath (Join-Path $runtime $directory))) }
# 先验证整个树，再创建输出；文件复制失败时保留可检查的未完成目录。
New-Item -ItemType Directory -Path $destination -Force | Out-Null
$records = foreach ($file in $files) {
    $relative = [IO.Path]::GetRelativePath($runtime, $file.FullName)
    $output = Join-Path $destination $relative
    New-Item -ItemType Directory -Path (Split-Path $output) -Force | Out-Null
    $inputStream = [IO.File]::OpenRead($file.FullName)
    try {
        $outputStream = [IO.File]::Create($output)
        try { $inputStream.CopyTo($outputStream) } finally { $outputStream.Dispose() }
    } finally { $inputStream.Dispose() }
    $version = $null
    if ($file.Extension -in @('.exe','.dll')) {
        $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($output)
        $version = @{ fileVersion=$info.FileVersion; productVersion=$info.ProductVersion }
    }
    [ordered]@{path=$relative.Replace('\','/'); bytes=(Get-Item -LiteralPath $output).Length; sha256=(Get-FileHash -LiteralPath $output -Algorithm SHA256).Hash; version=$version; sourceLastWriteUtc=$file.LastWriteTimeUtc.ToString('o')}
}
[IO.File]::WriteAllText((Join-Path $destination '.portable'), '')
$records = @($records) + @([ordered]@{path='.portable';bytes=0;sha256=(Get-FileHash -LiteralPath (Join-Path $destination '.portable')).Hash;version=$null;sourceLastWriteUtc=$null})
$sourceSha = & git -C $repository rev-parse HEAD
if ($LASTEXITCODE -ne 0) { throw '无法核实源码提交身份' }
$sourceStatus = @(& git -C $repository status --porcelain --untracked-files=normal)
if ($LASTEXITCODE -ne 0) { throw '无法核实源码工作树状态' }
$manifest = [ordered]@{
    schemaVersion=1
    source=@{sha=$sourceSha;dirty=($sourceStatus.Count -gt 0)}
    configuration=$Configuration
    provenance=$(if ($SkipBuild) {'not-final-existing-layout-source-match-unproven'} else {'built-from-current-source-working-tree'})
    buildStartedUtc=$buildStarted
    buildCompletedUtc=$buildCompleted
    packagedUtc=[DateTime]::UtcNow.ToString('o')
    acceptance='未执行分发目录启动及完整功能验收'
    files=@($records | Sort-Object path)
}
$manifestPath = Join-Path $destination 'build-manifest.json'
$manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $manifestPath -Encoding utf8
[PSCustomObject]@{Directory=$destination;Manifest=$manifestPath;Provenance=$manifest.provenance}

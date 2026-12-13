#Requires -Version 7.4
<#
.SYNOPSIS
从完整原生运行布局生成独立的分发目录及文件身份清单。
.DESCRIPTION
Args:
    OutputDirectory: 新目录或空目录，拒绝覆盖已有内容。
    Configuration: 原生构建配置。
    VcpkgRoot: 传给完整构建脚本的可选工具目录。
    SkipBuild: 不重复执行构建；有可校验build-origin时沿用真实来源，否则明确标记未证明。
    IncludeTests: 执行构建时在同一构建图包含原生测试。
    RequireBuildEvidence: 缺少真实已完成构建证据时拒绝打包。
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
    [switch]$IncludeTests,
    [switch]$RequireBuildEvidence,
    [string]$RuntimeDirectory,
    [switch]$IncludeSymbols
)
$ErrorActionPreference = 'Stop'
$repository = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. (Join-Path $PSScriptRoot 'Build-Evidence.ps1')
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
    $buildArgs = @{Configuration=$Configuration;IncludeTests=[bool]$IncludeTests}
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
$resourceDirectories = @('_xaml','TerminalApp','Microsoft.Terminal.Control','Microsoft.Terminal.Settings.Editor','Microsoft.Terminal.UI.Markdown','adapters','bootstrap-scripts','licenses','runtime','cli-runtime')
$required += @('adapters/opencode/capture-transport.mjs','adapters/common/memory-context.cjs')
$required += @('licenses/third-party/manifest.json','licenses/third-party/upstream/Windows-Terminal-NOTICE.md')
$required += @('CascadiaCode.ttf','CascadiaCodeItalic.ttf','CascadiaMono.ttf','CascadiaMonoItalic.ttf','NotoSansSC.ttf','licenses/Cascadia-OFL.txt','licenses/NotoSansSC-OFL.txt')
foreach ($name in $required) { if (!(Test-Path -LiteralPath (Join-Path $runtime $name) -PathType Leaf)) { throw "布局缺少 $name" } }
foreach ($name in $resourceDirectories + @('adapters/codex','adapters/claude-code','adapters/opencode','adapters/dsh')) { if (!(Test-Path -LiteralPath (Join-Path $runtime $name) -PathType Container)) { throw "布局缺少 $name" } }
function Resolve-NoticePath([string]$Root,[string]$Relative) {
    <#
    验证规范包内路径并拒绝原文或目录重解析点。
    Args:
        Root: 声明根目录。
        Relative: 使用斜杠的规范相对路径。
    Returns:
        根内绝对路径。
    Raises:
        路径逸出、别名或重解析点时抛错。
    #>
    if(!$Relative -or $Relative -match '[\\:]|^/|/$|//' -or @($Relative.Split('/') | Where-Object {$_ -in @('.','..') -or $_.EndsWith(' ') -or $_.EndsWith('.')}).Count) { throw "invalid-notice-path: $Relative" }
    $full=[IO.Path]::GetFullPath((Join-Path $Root $Relative))
    if(!$full.StartsWith($Root+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) { throw 'notice-path-escape' }
    $current=$full
    while($current) {
        if((Test-Path -LiteralPath $current) -and ((Get-Item -LiteralPath $current -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'notice-reparse-path' }
        $current=Split-Path $current -Parent
    }
    return $full
}
function Test-Notices([string]$Root) {
    <#
    核实声明清单、原文身份以及每个包必要正文的精确映射。
    Args:
        Root: third-party 声明目录。
    Raises:
        版本、目标、哈希、重复记录、原文引用或必要映射无效时抛错。
    #>
    $notice=Get-Content -LiteralPath (Resolve-NoticePath $Root 'manifest.json') -Raw | ConvertFrom-Json
    if($notice.schemaVersion -ne 1 -or $notice.target -cne 'x86_64-pc-windows-msvc' -or !$notice.files.Count -or !$notice.packages.Count) { throw 'invalid-notice-schema-or-target' }
    # 使用仓库内独立审核的固定 Windows 默认依赖集合，而非输入清单自报完整性。
    $authority=Get-Content -LiteralPath (Join-Path $PSScriptRoot 'ThirdPartyLicenseRules.json') -Raw | ConvertFrom-Json
    if($authority.schemaVersion -ne 1 -or !$authority.packages.Count) { throw 'invalid-notice-authority' }
    $expectedPackages=@{}
    $expectedFiles=@{}
    foreach($rule in $authority.packages) {
        $key="$($rule.name)|$($rule.version)|$($rule.source)"
        if($expectedPackages.ContainsKey($key) -or !$rule.requiredTexts.Count) { throw 'invalid-notice-authority-package' }
        $expectedPackages[$key]=$rule
        $hash=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($rule.source))).Substring(0,12).ToLowerInvariant()
        $base="crates/$($rule.name)-$($rule.version)-$hash"
        foreach($text in $rule.requiredTexts) { $expectedFiles["$base/$($text.path)"]=$text.sha256 }
    }
    foreach($mapping in @(@('LICENSE','Windows-Terminal-LICENSE'),@('NOTICE.md','Windows-Terminal-NOTICE.md'),@('third_party/codync-mem/LICENSE','codync-mem-LICENSE'),@('third_party/codync-mem/LOCAL-PATCHES.md','codync-mem-LOCAL-PATCHES.md'),@('third_party/codync-mem/upstream-lock.json','codync-mem-upstream-lock.json'))) {
        $source=Resolve-NoticePath $repository $mapping[0]
        $expectedFiles["upstream/$($mapping[1])"]=(Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash
    }
    if($notice.packages.Count -ne $expectedPackages.Count -or $notice.files.Count -ne $expectedFiles.Count) { throw 'incomplete-notice-authority-coverage' }
    $index=@{}
    foreach($record in $notice.files) {
        $path=Resolve-NoticePath $Root $record.path
        if($index.ContainsKey($record.path)) { throw 'duplicate-notice-path' }
        if(!$expectedFiles.ContainsKey($record.path) -or $record.sha256 -ine $expectedFiles[$record.path]) { throw "notice-authority-original-mismatch: $($record.path)" }
        if(!(Test-Path -LiteralPath $path -PathType Leaf) -or $record.bytes -le 0 -or (Get-Item -LiteralPath $path).Length -ne $record.bytes -or $record.sha256 -notmatch '^[A-Fa-f0-9]{64}$' -or (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ine $record.sha256) { throw "invalid-notice-original: $($record.path)" }
        $index[$record.path]=$record
    }
    foreach($upstream in 'Windows-Terminal-LICENSE','Windows-Terminal-NOTICE.md','codync-mem-LICENSE','codync-mem-LOCAL-PATCHES.md','codync-mem-upstream-lock.json') {
        if(!$index.ContainsKey("upstream/$upstream")) { throw "missing-upstream-notice: $upstream" }
    }
    $identities=@{}
    foreach($package in $notice.packages) {
        if(!$package.name -or !$package.version -or !$package.source -or !$package.license -or !$package.files.Count -or !$package.requiredTexts.Count) { throw 'invalid-notice-package' }
        $identity="$($package.name)|$($package.version)|$($package.source)"
        if($identities.ContainsKey($identity)) { throw 'duplicate-notice-package' }
        if(!$expectedPackages.ContainsKey($identity)) { throw 'unreviewed-notice-package' }
        $trusted=$expectedPackages[$identity]
        if($package.license -cne $trusted.expression -or $package.licensePolicy -cne $trusted.policy -or $package.requiredTexts.Count -ne $trusted.requiredTexts.Count -or $package.files.Count -ne $trusted.requiredTexts.Count) { throw 'notice-authority-package-mismatch' }
        $trustedTexts=@{}
        foreach($text in $trusted.requiredTexts) { $trustedTexts[$text.path]=$text.sha256 }
        $identities[$identity]=$true
        $sourceHash=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($package.source))).Substring(0,12).ToLowerInvariant()
        $expectedBase="crates/$($package.name)-$($package.version)-$sourceHash"
        $null=Resolve-NoticePath $Root $expectedBase
        if($package.basePath -cne $expectedBase) { throw 'invalid-notice-package-base' }
        $packageFiles=@{}
        foreach($path in $package.files) {
            $null=Resolve-NoticePath $Root $path
            if(!$path.StartsWith($expectedBase+'/',[StringComparison]::Ordinal) -or !$index.ContainsKey($path) -or $packageFiles.ContainsKey($path)) { throw 'invalid-notice-package-reference' }
            $packageFiles[$path]=$true
        }
        $requiredPaths=@{}
        foreach($requiredText in $package.requiredTexts) {
            if(!$trustedTexts.ContainsKey($requiredText.path) -or $requiredText.sha256 -ine $trustedTexts[$requiredText.path]) { throw 'notice-authority-required-text-mismatch' }
            $null=Resolve-NoticePath (Join-Path $Root $expectedBase) $requiredText.path
            $exactPath="$expectedBase/$($requiredText.path)"
            if(!$packageFiles.ContainsKey($exactPath) -or $requiredPaths.ContainsKey($exactPath) -or $requiredText.sha256 -notmatch '^[A-Fa-f0-9]{64}$' -or $requiredText.sha256 -ine $index[$exactPath].sha256) { throw 'invalid-required-notice-text' }
            $requiredPaths[$exactPath]=$true
        }
        if($requiredPaths.Count -ne $packageFiles.Count) { throw 'incomplete-required-notice-mapping' }
    }
}
Test-Notices (Join-Path $runtime 'licenses/third-party')
& (Join-Path $PSScriptRoot 'Prepare-CliRuntime.ps1') -OutputDirectory $runtime -VerifyOnly | Out-Host
$excludedDirectories = @('settings','logs','memory','history','chat','chats','cache','caches','.cache','.git')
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
$files = @(Get-ChildItem -LiteralPath $runtime -File -Force | Where-Object { $_.Extension -in @('.exe','.dll','.pri','.winmd','.xml','.ttf') -or ($IncludeSymbols -and $_.Extension -eq '.pdb') })
foreach ($directory in $resourceDirectories) { $files += @(Get-DistributionFiles (Get-Item -LiteralPath (Join-Path $runtime $directory))) }
$buildEvidence=Get-VerifiedBuildEvidence $repository $runtime $Configuration $files ([bool]$IncludeSymbols)
if($RequireBuildEvidence -and !$buildEvidence){throw '需要真实已完成构建来源记录，不能从现有布局推断构建事实'}
if($buildEvidence){$buildStarted=$buildEvidence.startedUtc;$buildCompleted=$buildEvidence.completedUtc}
# 先验证整个树，再创建输出；文件复制失败时保留可检查的未完成目录。
New-Item -ItemType Directory -Path $destination -Force | Out-Null
if($buildEvidence){Copy-Item -LiteralPath (Join-Path $runtime 'build-origin.json') -Destination (Join-Path $destination 'build-origin.json')}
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
& (Join-Path $PSScriptRoot 'Initialize-LoggingLayout.ps1') -Root $destination
$defaultConfig = Join-Path $destination 'config.ini'
$records = @($records) + @([ordered]@{path='config.ini';bytes=(Get-Item -LiteralPath $defaultConfig).Length;sha256=(Get-FileHash -LiteralPath $defaultConfig).Hash;version=$null;sourceLastWriteUtc=$null})
$records = @($records) + @([ordered]@{path='.portable';bytes=0;sha256=(Get-FileHash -LiteralPath (Join-Path $destination '.portable')).Hash;version=$null;sourceLastWriteUtc=$null})
$applyUpdater = 'Apply-ReleaseUpdate.ps1'
$applyUpdaterPath = Join-Path $destination $applyUpdater
Get-Content -LiteralPath (Join-Path $PSScriptRoot $applyUpdater) -Raw -Encoding utf8 |
    Set-Content -LiteralPath $applyUpdaterPath -Encoding utf8BOM -NoNewline
$records += [ordered]@{
    path = $applyUpdater
    bytes = (Get-Item -LiteralPath $applyUpdaterPath).Length
    sha256 = (Get-FileHash -LiteralPath $applyUpdaterPath -Algorithm SHA256).Hash
}
$sourceSha = & git -C $repository rev-parse HEAD
if ($LASTEXITCODE -ne 0) { throw '无法核实源码提交身份' }
$sourceStatus = @(& git -C $repository status --porcelain --untracked-files=normal)
if ($LASTEXITCODE -ne 0) { throw '无法核实源码工作树状态' }
$manifest = [ordered]@{
    schemaVersion=1
    source=@{sha=$sourceSha;dirty=($sourceStatus.Count -gt 0)}
    configuration=$Configuration
    provenance=$(if($buildEvidence){'verified-completed-build-output'}elseif ($SkipBuild) {'not-final-existing-layout-source-match-unproven'} else {'built-from-current-source-working-tree'})
    buildStartedUtc=$buildStarted
    buildCompletedUtc=$buildCompleted
    packagedUtc=[DateTime]::UtcNow.ToString('o')
    acceptance='打包时尚未验收；正式验收文档由Trilium归档，后续机器引用见validation-reference.json（若已生成）'
    buildEvidence=$(if($buildEvidence){@{path='build-origin.json';sha256=(Get-FileHash -LiteralPath (Join-Path $destination 'build-origin.json')).Hash;includeTests=$buildEvidence.includeTests;verifiedXbf=$buildEvidence.verifiedXbf}}else{$null})
    files=@($records | Sort-Object path)
}
$manifestPath = Join-Path $destination 'build-manifest.json'
$manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $manifestPath -Encoding utf8
[PSCustomObject]@{Directory=$destination;Manifest=$manifestPath;Provenance=$manifest.provenance}

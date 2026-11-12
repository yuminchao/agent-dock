#Requires -Version 7.4
$ErrorActionPreference = 'Stop'
$script = Join-Path $PSScriptRoot 'Build-Distribution.ps1'
$fixture = Join-Path ([IO.Path]::GetTempPath()) ('agent-dock-pack-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $fixture | Out-Null
$runtime = New-Item -ItemType Directory -Path (Join-Path $fixture 'runtime')
$required = @('WindowsTerminal.exe','TerminalApp.dll','TerminalConnection.dll','TerminalThemeHelpers.dll','Microsoft.Terminal.Control.dll','Microsoft.Terminal.Settings.Model.dll','Microsoft.Terminal.Settings.Editor.dll','Microsoft.Terminal.UI.dll','Microsoft.Terminal.UI.Markdown.dll','Microsoft.UI.Xaml.dll','resources.pri','OpenConsole.exe','history-service.exe','memory-service.exe','agent-dock-mcp.exe')
foreach ($name in $required) { [IO.File]::WriteAllText((Join-Path $runtime $name), $name) }
foreach ($name in @('TerminalApp/App.xaml','TerminalApp/TerminalPage.xaml','TerminalApp/DockSidebar.xaml','Microsoft.Terminal.Control/TermControl.xaml','Microsoft.Terminal.Settings.Editor/Actions.xaml','Microsoft.Terminal.UI.Markdown/CodeBlock.xaml','_xaml/resources.pri','_xaml/Microsoft.UI.Xaml.dll','licenses/Windows-Terminal-LICENSE','licenses/codync-mem-LICENSE','_xaml/zh-CN/view.xbf','TerminalApp/zh-CN/view.xbf','Microsoft.Terminal.Control/view.xbf','Microsoft.Terminal.Settings.Editor/view.xbf','Microsoft.Terminal.UI.Markdown/view.xbf','licenses/LICENSE','settings/private.json')) {
    $path = Join-Path $runtime $name
    New-Item -ItemType Directory -Path (Split-Path $path) -Force | Out-Null
    [IO.File]::WriteAllText($path, 'fixture')
}
$repository = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$noticesRoot=Join-Path $runtime 'licenses/third-party'
$cargo=Get-Command cargo.exe -ErrorAction SilentlyContinue
$cargoPath=if($cargo){$cargo.Source}else{Join-Path $env:USERPROFILE '.cargo/bin/cargo.exe'}
& (Join-Path $PSScriptRoot 'Export-ThirdPartyNotices.ps1') -OutputDirectory (Join-Path $runtime 'licenses') -CargoExecutable $cargoPath | Out-Null
$noticeManifestPath=Join-Path $noticesRoot 'manifest.json'
$noticeManifest=Get-Content $noticeManifestPath -Raw | ConvertFrom-Json
$unicode=$noticeManifest.packages | Where-Object name -eq 'unicode-ident'
$crateBase=$unicode.basePath
Copy-Item -LiteralPath (Join-Path $repository 'src/agent-dock/adapters') -Destination $runtime -Recurse
foreach ($private in @('adapters/codex/history/private.db','adapters/codex/.git/config')) {
    $privatePath = Join-Path $runtime $private
    New-Item -ItemType Directory -Path (Split-Path $privatePath) -Force | Out-Null
    [IO.File]::WriteAllText($privatePath, 'private fixture')
}
function Assert($condition, $message) { if (!$condition) { throw $message } }
function Reject($arguments) {
    <#
    验证实际打包调用拒绝不完整或不安全的输入。
    Args:
        arguments: 打包脚本参数。
    Returns:
        无；仅接受脚本抛出异常。
    Raises:
        脚本意外成功时抛出断言异常。
    #>
    $rejected = $false
    try { & $script @arguments | Out-Null } catch { $rejected = $true }
    Assert $rejected '必须拒绝无效分发输入'
}
$out = Join-Path $fixture 'out'
$noticeOriginal=[IO.File]::ReadAllBytes($noticeManifestPath)
foreach($fault in 'synchronized-unicode-removal','removed-package','rewritten-upstream','rewritten-unicode','policy','expression','missing-text','tampered-text','missing-record','missing-required','escape','duplicate','wrong-scope','schema','target') {
    $broken=Get-Content $noticeManifestPath -Raw | ConvertFrom-Json
    $crateLicense=Join-Path $noticesRoot "$crateBase/LICENSE-UNICODE"
    $originalText=[IO.File]::ReadAllBytes($crateLicense)
    $upstreamPath=Join-Path $noticesRoot 'upstream/Windows-Terminal-NOTICE.md'
    $upstreamOriginal=[IO.File]::ReadAllBytes($upstreamPath)
    switch($fault) {
        'synchronized-unicode-removal' {
            $u=$broken.packages | Where-Object name -eq 'unicode-ident'
            $u.requiredTexts=@($u.requiredTexts | Where-Object path -ne 'LICENSE-UNICODE')
            $u.files=@($u.files | Where-Object {$_ -cne "$crateBase/LICENSE-UNICODE"})
            $broken.files=@($broken.files | Where-Object path -cne "$crateBase/LICENSE-UNICODE")
            Remove-Item $crateLicense
        }
        'removed-package' {
            $broken.packages=@($broken.packages | Where-Object name -ne 'unicode-ident')
            $broken.files=@($broken.files | Where-Object {-not $_.path.StartsWith($crateBase+'/')})
            Remove-Item $crateLicense
        }
        'rewritten-upstream' {
            [IO.File]::WriteAllText($upstreamPath,'self-consistent changed upstream notice')
            $record=$broken.files | Where-Object path -eq 'upstream/Windows-Terminal-NOTICE.md'
            $record.bytes=(Get-Item $upstreamPath).Length
            $record.sha256=(Get-FileHash $upstreamPath).Hash
        }
        'rewritten-unicode' {
            [IO.File]::WriteAllText($crateLicense,'self-consistent changed Unicode notice')
            $record=$broken.files | Where-Object path -eq "$crateBase/LICENSE-UNICODE"
            $record.bytes=(Get-Item $crateLicense).Length
            $record.sha256=(Get-FileHash $crateLicense).Hash
            $u=$broken.packages | Where-Object name -eq 'unicode-ident'
            ($u.requiredTexts | Where-Object path -eq 'LICENSE-UNICODE').sha256=$record.sha256
        }
        'policy' { $broken.packages[0].licensePolicy='unreviewed-policy' }
        'expression' { $broken.packages[0].license='MIT' }
        'missing-text' { Remove-Item $crateLicense }
        'tampered-text' { [IO.File]::WriteAllText($crateLicense,'tampered') }
        'missing-record' { $broken.files=@($broken.files | Where-Object path -notlike 'crates/*') }
        'missing-required' { $broken.packages[0].requiredTexts=@() }
        'escape' { $broken.files[0].path='../outside' }
        'duplicate' { $broken.files+=@($broken.files[0]) }
        'wrong-scope' { $broken.packages[0].requiredTexts[0].path='../../upstream/Windows-Terminal-LICENSE' }
        'schema' { $broken.schemaVersion=99 }
        'target' { $broken.target='aarch64-apple-darwin' }
    }
    $broken | ConvertTo-Json -Depth 20 | Set-Content $noticeManifestPath
    $badOutput=Join-Path $fixture ("invalid-notices-$fault")
    Reject @{SkipBuild=$true;RuntimeDirectory=$runtime;OutputDirectory=$badOutput}
    Assert (!(Test-Path $badOutput)) '声明验证必须在创建输出前失败'
    [IO.File]::WriteAllBytes($noticeManifestPath,$noticeOriginal)
    [IO.File]::WriteAllBytes($crateLicense,$originalText)
    [IO.File]::WriteAllBytes($upstreamPath,$upstreamOriginal)
}
& $script -SkipBuild -RuntimeDirectory $runtime -OutputDirectory $out | Out-Null
Assert ($noticeManifest.packages.Count -eq 127 -and $noticeManifest.files.Count -eq 225) '真实许可集合不是预期127包225原文'
Assert (!(Get-Content $noticeManifestPath -Raw).Contains($env:USERPROFILE)) '声明泄漏缓存绝对路径'
Assert (Test-Path (Join-Path $out 'adapters/opencode/vendor/jsonc-parser/lib/umd/impl/parser.js')) 'vendor资源丢失'
Assert (Test-Path (Join-Path $out '_xaml/zh-CN/view.xbf')) '语言资源丢失'
Assert (!(Test-Path (Join-Path $out 'settings'))) '泄漏settings'
Assert (!(Test-Path (Join-Path $out 'adapters/codex/history'))) '泄漏history'
Assert (!(Test-Path (Join-Path $out 'adapters/codex/.git'))) '泄漏git'
$manifest = Get-Content (Join-Path $out 'build-manifest.json') -Raw | ConvertFrom-Json
Assert ($manifest.provenance -eq 'not-final-existing-layout-source-match-unproven') '错误构建证明'
foreach ($file in $manifest.files) { Assert ((Get-FileHash (Join-Path $out $file.path)).Hash -eq $file.sha256) '摘要错误' }
Reject @{SkipBuild=$true;RuntimeDirectory=$runtime;OutputDirectory=$out}
Assert (Test-Path (Join-Path $out 'WindowsTerminal.exe')) '拒绝覆盖时破坏已有文件'
foreach ($markup in @('Microsoft.Terminal.Control/TermControl.xaml','Microsoft.Terminal.Settings.Editor/Actions.xaml','Microsoft.Terminal.UI.Markdown/CodeBlock.xaml')) {
    $markupPath = Join-Path $runtime $markup
    Remove-Item -LiteralPath $markupPath
    Reject @{SkipBuild=$true;RuntimeDirectory=$runtime;OutputDirectory=(Join-Path $fixture ('missing-markup-'+[guid]::NewGuid()))}
    [IO.File]::WriteAllText($markupPath, 'fixture')
}
# 对四种工具真实入口和本地依赖分别删除，确保拒绝而非静默产出坏包。
$dependencies = @('claude-code/hooks/forward.cjs','claude-code/hooks/hooks.json','claude-code/.claude-plugin/plugin.json','codex/strict-json.mjs','codex/forward.mjs','opencode/capture-core.mjs','opencode/capture-transport.mjs','opencode/vendor/jsonc-parser/lib/umd/impl/parser.js','opencode/vendor/jsonc-parser/lib/umd/impl/format.js','opencode/vendor/jsonc-parser/lib/umd/impl/edit.js','opencode/vendor/jsonc-parser/lib/umd/impl/scanner.js','opencode/vendor/jsonc-parser/lib/umd/impl/string-intern.js','dsh/runtime-merge.mjs')
foreach ($dependency in $dependencies) {
    $dependencyPath = Join-Path $runtime ('adapters/' + $dependency)
    $saved = [IO.File]::ReadAllBytes($dependencyPath)
    Remove-Item -LiteralPath $dependencyPath
    Reject @{SkipBuild=$true;RuntimeDirectory=$runtime;OutputDirectory=(Join-Path $fixture ('missing-adapter-' + [guid]::NewGuid()))}
    [IO.File]::WriteAllBytes($dependencyPath, $saved)
}
Remove-Item (Join-Path $runtime 'Microsoft.Terminal.Control.dll')
Reject @{SkipBuild=$true;RuntimeDirectory=$runtime;OutputDirectory=(Join-Path $fixture 'missing-indirect')}
[IO.File]::WriteAllText((Join-Path $runtime 'Microsoft.Terminal.Control.dll'), 'control')
Remove-Item (Join-Path $runtime 'resources.pri')
Reject @{SkipBuild=$true;RuntimeDirectory=$runtime;OutputDirectory=(Join-Path $fixture 'missing')}
[IO.File]::WriteAllText((Join-Path $runtime 'resources.pri'), 'pri')
# Windows 开发布局的 OpenConsole 为 HardLink；复制后修改原文件不能改变分发副本。
$hardSource = Join-Path $fixture 'hard-source.exe'
[IO.File]::WriteAllText($hardSource, 'hard linked console')
Remove-Item (Join-Path $runtime 'OpenConsole.exe')
New-Item -ItemType HardLink -Path (Join-Path $runtime 'OpenConsole.exe') -Target $hardSource | Out-Null
$hardOut = Join-Path $fixture 'hardlinks'
& $script -SkipBuild -RuntimeDirectory $runtime -OutputDirectory $hardOut | Out-Null
[IO.File]::WriteAllText($hardSource, 'changed source')
Assert ((Get-Content (Join-Path $hardOut 'OpenConsole.exe') -Raw) -eq 'hard linked console') '分发仍与源硬链接共享文件'
$external = Join-Path $fixture 'external.exe'
[IO.File]::WriteAllText($external, 'linked console')
Remove-Item (Join-Path $runtime 'OpenConsole.exe')
try { New-Item -ItemType SymbolicLink -Path (Join-Path $runtime 'OpenConsole.exe') -Target $external -ErrorAction Stop | Out-Null } catch { Write-Output 'SKIP: 当前权限不能创建文件符号链接'; [IO.File]::WriteAllText((Join-Path $runtime 'OpenConsole.exe'), 'fallback') }
$linkOut = Join-Path $fixture 'links'
& $script -SkipBuild -RuntimeDirectory $runtime -OutputDirectory $linkOut | Out-Null
Remove-Item $external
Assert ((Get-Content (Join-Path $linkOut 'OpenConsole.exe') -Raw) -in @('linked console','fallback')) '链接未物化'
Assert (!(Get-ChildItem $linkOut -Recurse -Force | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint })) '分发保留reparse依赖'
New-Item -ItemType Junction -Path (Join-Path $runtime 'adapters/codex/outside') -Target (Join-Path $fixture 'out') | Out-Null
Reject @{SkipBuild=$true;RuntimeDirectory=$runtime;OutputDirectory=(Join-Path $fixture 'junction')}
Write-Output "PASS: 分发契约全部通过；fixture=$fixture"

#Requires -Version 5.1
$ErrorActionPreference = 'Stop'
$fixture = Join-Path ([IO.Path]::GetTempPath()) ('agent-dock-update-' + [guid]::NewGuid().ToString('N'))
$output = Join-Path $fixture 'Updates'
$apply = Join-Path $PSScriptRoot 'Apply-ReleaseUpdate.ps1'
$download = Join-Path $PSScriptRoot 'Get-ReleaseUpdate.ps1'
$powershell = Join-Path ([Environment]::SystemDirectory) 'WindowsPowerShell\v1.0\powershell.exe'
$asset = 'AgentDock-v0.1.16-win-x64.zip'
$zip = Join-Path $fixture $asset

function New-TestLayout($Path, $Version) {
    # 创建独立便携目录并登记可执行文件的真实 SHA-256。
    # Args: Path 为便携目录。Version 为发行版本。
    [IO.Directory]::CreateDirectory($Path) | Out-Null
    Copy-Item -LiteralPath $testExecutable -Destination (Join-Path $Path 'WindowsTerminal.exe')
    Set-Content -LiteralPath (Join-Path $Path '.portable') -Value '' -NoNewline
    Set-Content -LiteralPath (Join-Path $Path 'TerminalApp.dll') -Value "dll-$Version"
    Set-Content -LiteralPath (Join-Path $Path 'config.ini') -Value "config-$Version"
    $exe = Join-Path $Path 'WindowsTerminal.exe'
    @{ releaseVersion = $Version; files = @(@{ path = 'WindowsTerminal.exe'; bytes = (Get-Item -LiteralPath $exe).Length; sha256 = (Get-FileHash -LiteralPath $exe).Hash }) } |
        ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $Path 'build-manifest.json') -Encoding UTF8
}

function Invoke-RestMethod($Uri, [switch]$UseBasicParsing, $TimeoutSec) {
    if ($Uri -ne 'https://api.github.com/repos/yuminchao/agent-dock/releases/latest') { throw "Unexpected release API: $Uri" }
    $releaseFilename = 'AgentDock-v0.1.16-win-x64.zip'
    [pscustomobject]@{
        tag_name = 'v0.1.16'
        assets = @([pscustomobject]@{ name = $releaseFilename }, [pscustomobject]@{ name = "$releaseFilename.sha256" })
    }
}

function Invoke-WebRequest($Uri, $OutFile, [switch]$UseBasicParsing, $TimeoutSec) {
    $releaseFilename = 'AgentDock-v0.1.16-win-x64.zip'
    if ($Uri -cnotin @("https://github.com/yuminchao/agent-dock/releases/download/v0.1.16/$releaseFilename",
                     "https://github.com/yuminchao/agent-dock/releases/download/v0.1.16/$releaseFilename.sha256")) { throw "Unexpected release asset: $Uri" }
    Copy-Item -LiteralPath (Join-Path $fixture ([IO.Path]::GetFileName($Uri))) -Destination $OutFile
}

function New-TestStage {
    # 用真实 ZIP 和校验文件执行下载脚本，返回暂存结果。
    # Returns: StageOnly 模式的结果对象。
    $result = & $download -OutputDirectory $output -CurrentVersion 0.1.15 -StageOnly -AsJson | ConvertFrom-Json
    if (!$result.Staged -or $result.Version -ne '0.1.16' -or $result.CurrentVersion -ne '0.1.15' -or
        $result.Updated -ne $false -or !(Test-Path -LiteralPath (Join-Path $result.StagingDirectory '.portable') -PathType Leaf)) {
        throw 'StageOnly did not return a verified layout and version.'
    }
    $result.StagingDirectory
}

function Invoke-TestApply($Target, $Stage, $WaitPid = 0, $ApplyScript = $apply) {
    # 运行独立 Windows PowerShell 更新器并读取退出码。
    # Args: Target、Stage 为临时布局，WaitPid 为测试宿主进程 ID，ApplyScript 为更新脚本。
    # Returns: 更新器退出码。
    $errorPath = Join-Path $fixture 'apply-error.txt'
    $arguments = "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$ApplyScript`" -TargetDirectory `"$Target`" -StagingDirectory `"$Stage`" -WaitPid $WaitPid -TargetVersion 0.1.16 -NonInteractive"
    (Start-Process -FilePath $powershell -ArgumentList $arguments -WindowStyle Hidden -RedirectStandardError $errorPath -Wait -PassThru).ExitCode
}

try {
    [IO.Directory]::CreateDirectory($fixture) | Out-Null
    $testExecutable = Join-Path $fixture 'TestTerminal.exe'
    Add-Type -OutputAssembly $testExecutable -OutputType WindowsApplication -TypeDefinition @'
using System;
using System.IO;
public static class TestTerminal {
    public static void Main(string[] args) {
        string root = AppDomain.CurrentDomain.BaseDirectory;
        if (args.Length != 0) {
            File.WriteAllText(Path.Combine(root, "host-running.txt"), "running");
            System.Threading.Thread.Sleep(2000);
            return;
        }
        File.WriteAllText(Path.Combine(root, "started.txt"), "started");
    }
}
'@
    $source = Join-Path $fixture 'source'
    New-TestLayout $source '0.1.16'
    [IO.Directory]::CreateDirectory((Join-Path $source 'settings')) | Out-Null
    Set-Content -LiteralPath (Join-Path $source 'settings/settings.json') -Value 'package-default'
    [IO.Directory]::CreateDirectory((Join-Path $source 'runtime/deep')) | Out-Null
    Set-Content -LiteralPath (Join-Path $source 'runtime/deep/new.txt') -Value 'new resource'
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory($source, $zip)
    Set-Content -LiteralPath "$zip.sha256" -Value "$((Get-FileHash -LiteralPath $zip).Hash)  $asset" -Encoding ascii
    $oldStage = [IO.Directory]::CreateDirectory((Join-Path $output '.stage-v0.1.15-0ef070d6dc2846668474693d1bae7da9'))
    $oldStage.LastWriteTimeUtc = [DateTime]::UtcNow.AddHours(-25)
    $freshStage = [IO.Directory]::CreateDirectory((Join-Path $output '.stage-v0.1.16-3ec54b5512b54137ab34f7a601168623'))
    $staged = New-TestStage
    if ((Test-Path -LiteralPath $oldStage.FullName) -or !(Test-Path -LiteralPath $freshStage.FullName) -or
        (Test-Path -LiteralPath (Join-Path $output 'v0.1.16'))) { throw 'StageOnly retention policy failed.' }

    $target = Join-Path $fixture 'portable install'
    New-TestLayout $target '0.1.15'
    $assets = @{
        'settings/settings.json' = '{ "theme": "dark" }'
        'data/history.json' = 'history'
        'logs/agent-dock.log' = '日志内容'
        'logs/archived/20261209.log' = 'archived log'
        'memory.sqlite-wal' = 'legacy memory sidecar'
        'config.ini' = 'proxy=system'
    }
    foreach ($item in $assets.GetEnumerator()) {
        $path = Join-Path $target $item.Key
        [IO.Directory]::CreateDirectory((Split-Path -Parent $path)) | Out-Null
        [IO.File]::WriteAllText($path, $item.Value)
    }
    $terminal = Start-Process -FilePath (Join-Path $target 'WindowsTerminal.exe') -ArgumentList 'hold' -PassThru
    $result = Invoke-TestApply $target $staged $terminal.Id
    if ($result -ne 0) { throw "Apply exited with ${result}: $(Get-Content -LiteralPath (Join-Path $fixture 'apply-error.txt') -Raw)" }
    $manifest = Get-Content -LiteralPath (Join-Path $target 'build-manifest.json') -Raw | ConvertFrom-Json
    if (!$terminal.HasExited -or (Test-Path -LiteralPath (Join-Path $target 'host-running.txt'))) { throw 'Apply did not wait for the old application.' }
    if ($manifest.releaseVersion -ne '0.1.16' -or (Get-Content -LiteralPath (Join-Path $target 'TerminalApp.dll')) -ne 'dll-0.1.16' -or
        (Get-Content -LiteralPath (Join-Path $target 'runtime/deep/new.txt')) -ne 'new resource') { throw 'New program files were not installed.' }
    foreach ($item in $assets.GetEnumerator()) {
        if ([IO.File]::ReadAllText((Join-Path $target $item.Key)) -cne $item.Value) { throw "User asset changed: $($item.Key)" }
    }
    if ((Test-Path -LiteralPath (Split-Path -Parent $staged)) -or
        (Get-ChildItem -LiteralPath $target, $fixture -Filter '.upgrade-backup-*' -Force)) { throw 'Apply left a staging or backup directory.' }
    $started = Join-Path $target 'started.txt'
    $deadline = [DateTime]::UtcNow.AddSeconds(5)
    while (!(Test-Path -LiteralPath $started) -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 100 }
    if (!(Test-Path -LiteralPath $started)) { throw 'The new executable did not start.' }

    $rollbackTarget = Join-Path $fixture 'rollback'
    New-TestLayout $rollbackTarget '0.1.15'
    $oldOnly = Join-Path $rollbackTarget 'aaa-old-only.txt'
    [IO.File]::WriteAllText($oldOnly, 'old-only')
    $staged = New-TestStage
    $locked = [IO.File]::Open((Join-Path $rollbackTarget 'TerminalApp.dll'), 'Open', 'ReadWrite', 'None')
    try {
        if ((Invoke-TestApply $rollbackTarget $staged) -eq 0) { throw 'An exclusively locked DLL must fail the update.' }
    } finally {
        $locked.Dispose()
    }
    $manifest = Get-Content -LiteralPath (Join-Path $rollbackTarget 'build-manifest.json') -Raw | ConvertFrom-Json
    $log = Get-Content -LiteralPath (Join-Path $rollbackTarget 'logs/updater.log') -Raw
    if ($manifest.releaseVersion -ne '0.1.15' -or [IO.File]::ReadAllText($oldOnly) -ne 'old-only' -or
        (Get-Content -LiteralPath (Join-Path $rollbackTarget 'TerminalApp.dll')) -ne 'dll-0.1.15' -or
        (Test-Path -LiteralPath (Join-Path $rollbackTarget 'started.txt')) -or $log -notmatch 'rollback-complete' -or
        (Get-ChildItem -LiteralPath $rollbackTarget, $fixture -Filter '.upgrade-backup-*' -Force)) {
        throw 'Rollback did not restore the old program.'
    }

    $legacy = & $download -OutputDirectory $output -CurrentVersion 0.1.15 -AsJson | ConvertFrom-Json
    $sameVersion = & $download -OutputDirectory $output -CurrentVersion 0.1.16 -Force -StageOnly -AsJson | ConvertFrom-Json
    if (!$legacy.Updated -or ![IO.File]::Exists($legacy.Executable) -or !$sameVersion.Staged) {
        throw 'Legacy installation or same-version forced staging failed.'
    }

    $junction = Join-Path $fixture 'target-alias'
    New-Item -Path $junction -ItemType Junction -Target $rollbackTarget | Out-Null
    $updaterRoot = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'AgentDock/Updater'
    $runDirectory = Join-Path $updaterRoot (Split-Path -Leaf (Split-Path -Parent $sameVersion.StagingDirectory))
    [IO.Directory]::CreateDirectory($runDirectory) | Out-Null
    $updaterCopy = Join-Path $runDirectory 'Apply-ReleaseUpdate.ps1'
    Copy-Item -LiteralPath $apply -Destination $updaterCopy
    try {
        if ((Invoke-TestApply $junction $sameVersion.StagingDirectory 0 $updaterCopy) -eq 0 -or
            !(Test-Path -LiteralPath $sameVersion.StagingDirectory -PathType Container) -or
            (Get-Content -LiteralPath (Join-Path $rollbackTarget 'TerminalApp.dll')) -ne 'dll-0.1.15') {
            throw 'Apply must reject a junction before changing the target or stage.'
        }
        if ([IO.Directory]::Exists($runDirectory) -or ![IO.File]::Exists($apply)) {
            throw 'Apply did not clean up its temporary script copy.'
        }
    } finally {
        [IO.Directory]::Delete($junction, $false)
        if ([IO.Directory]::Exists($runDirectory)) {
            [IO.File]::Delete($updaterCopy)
            [IO.Directory]::Delete($runDirectory, $false)
        }
    }

    [IO.File]::AppendAllText((Join-Path $source 'WindowsTerminal.exe'), 'corrupt')
    [IO.File]::Delete($zip)
    [IO.Compression.ZipFile]::CreateFromDirectory($source, $zip)
    Set-Content -LiteralPath "$zip.sha256" -Value "$((Get-FileHash -LiteralPath $zip).Hash)  $asset" -Encoding ascii
    $previousStages = @(Get-ChildItem -LiteralPath $output -Directory -Filter '.stage-*')
    $rejected = $false
    try { & $download -OutputDirectory $output -CurrentVersion 0.1.15 -StageOnly -AsJson | Out-Null }
    catch { $rejected = $true }
    if (!$rejected -or @(Get-ChildItem -LiteralPath $output -Directory -Filter '.stage-*').Count -ne $previousStages.Count) {
        throw 'StageOnly accepted an executable that did not match the release manifest.'
    }
    'PASS: staging, legacy CLI, host exit, user assets, restart, rollback, junction rejection, and updater cleanup'
} finally {
    $fixture = [IO.Path]::GetFullPath($fixture)
    $tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\') + '\'
    if ($fixture.StartsWith($tempRoot + 'agent-dock-update-', [StringComparison]::OrdinalIgnoreCase) -and [IO.Directory]::Exists($fixture)) {
        [IO.Directory]::Delete($fixture, $true)
    }
}

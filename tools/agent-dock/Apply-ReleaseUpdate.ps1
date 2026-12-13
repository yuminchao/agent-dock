#Requires -Version 5.1
<#
.SYNOPSIS
在独立进程中应用已校验的 Agent Dock 便携版更新。
.DESCRIPTION
Args: TargetDirectory 为当前便携目录，StagingDirectory 为下载脚本生成的 layout 目录。
    WaitPid 为须等待的宿主进程 ID，宿主已退出时可传 0。TargetVersion 为暂存发行版本。
    NonInteractive 禁用失败弹窗，保留日志与退出码。
Returns: 安装并启动新版时返回 0。
Raises: 校验、等待、安装或启动失败时记录原因并返回非零退出码。
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$TargetDirectory,
    [Parameter(Mandatory)][string]$StagingDirectory,
    [Parameter(Mandatory)][ValidateRange(0, [int]::MaxValue)][int]$WaitPid,
    [Parameter(Mandatory)][version]$TargetVersion,
    [switch]$NonInteractive
)
$ErrorActionPreference = 'Stop'
$logPath = $null
$pathComparison = [StringComparison]::OrdinalIgnoreCase
$reparsePoint = [IO.FileAttributes]::ReparsePoint
$stagePattern = '^\.stage-v' + [regex]::Escape($TargetVersion.ToString()) + '-[a-f0-9]{32}$'
$preservedDirectories = @('settings', 'logs', 'data', 'memory', 'history', 'chat', 'chats', 'cache', 'caches', '.cache')

function Resolve-UpdateDirectory([string]$Path) {
    # 规范化目录并检查路径上所有目录均为普通目录。
    # Args: Path 为已存在的绝对路径。Returns: 目录对象。Raises: 路径指向系统目录、卷根或重解析点。
    if ($Path -notmatch '^(?:[A-Za-z]:[\\/]|\\\\[^?.\\/][^\\/]*[\\/][^\\/]+[\\/])') {
        throw "更新目录必须是绝对路径：$Path"
    }
    $directory = Get-Item -LiteralPath ([IO.Path]::GetFullPath($Path)) -Force
    $windows = [Environment]::GetFolderPath('Windows').TrimEnd('\')
    if ($directory -isnot [IO.DirectoryInfo] -or !$directory.Parent -or
        $directory.FullName.Equals($windows, $pathComparison) -or
        $directory.FullName.StartsWith($windows + '\', $pathComparison)) {
        throw "更新目录不能是卷根或系统目录：$Path"
    }
    for ($parent = $directory; $null -ne $parent; $parent = $parent.Parent) {
        if ($parent.Attributes -band $reparsePoint) { throw "更新目录不能包含重解析点：$($parent.FullName)" }
    }
    $directory
}

function Get-FileSha256([string]$Path) {
    # 使用 .NET 原生 SHA256 计算文件摘要，避免受 PSModulePath 污染导致 Get-FileHash 不可用。
    # Args: Path 为目标文件路径。Returns: 大写十六进制 SHA-256 摘要。
    $sha = [Security.Cryptography.SHA256]::Create()
    $stream = [IO.File]::OpenRead($Path)
    try {
        ([BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-', '')
    } finally {
        $stream.Dispose()
        $sha.Dispose()
    }
}

function Assert-PortableLayout([string]$Directory, [version]$ExpectedVersion, [switch]$VerifyExecutable) {
    # 验证便携布局的标志文件，按需核对发行版本与主程序清单哈希。
    # Args: Directory 为便携目录，ExpectedVersion 为预期发行版本，VerifyExecutable 启用哈希校验。
    # Raises: 布局、发行版本或可执行文件校验失败。
    foreach ($name in @('build-manifest.json', 'WindowsTerminal.exe', '.portable')) {
        $item = Get-Item -LiteralPath (Join-Path $Directory $name) -Force
        if ($item -isnot [IO.FileInfo] -or ($item.Attributes -band $reparsePoint)) {
            throw "便携布局的 $name 不是普通文件：$Directory"
        }
    }
    $manifest = Get-Content -LiteralPath (Join-Path $Directory 'build-manifest.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($manifest.releaseVersion -notmatch '^\d+\.\d+\.\d+$' -or
        ($null -ne $ExpectedVersion -and $manifest.releaseVersion -ne $ExpectedVersion.ToString())) {
        throw "发行清单版本无效：$Directory"
    }
    if ($VerifyExecutable) {
        $record = @($manifest.files | Where-Object path -ieq 'WindowsTerminal.exe')
        $exe = Get-Item -LiteralPath (Join-Path $Directory 'WindowsTerminal.exe')
        if ($record.Count -ne 1 -or $record[0].bytes -ne $exe.Length -or
            $record[0].sha256 -ine (Get-FileSha256 $exe.FullName)) {
            throw "WindowsTerminal.exe 与发行清单不匹配：$Directory"
        }
    }
}

function Write-ApplyEvent([string]$Event, [string]$Message) {
    # 向当前便携目录追加一条结构化更新日志。
    # Args: Event 为阶段，Message 为可选详情。
    if ($logPath) {
        try {
            $line = @{ time = [DateTime]::UtcNow.ToString('o'); event = $Event; version = $TargetVersion.ToString(); message = $Message } |
                ConvertTo-Json -Compress
            [IO.File]::AppendAllText($logPath, $line + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))
        } catch {
            Write-Warning "更新日志写入失败：$_"
        }
    }
}

function Get-ProcessImagePath([Diagnostics.Process]$Process) {
    # Args: Process 为当前枚举的进程。Returns: 可执行路径，进程已退出或不可访问时为空。
    try { $Process.MainModule.FileName } catch { $null }
}

function Wait-PortableProcesses([string]$Directory, [int]$ProcessId) {
    # 等待宿主退出，随后仅清理此便携目录内的配套进程。
    # Args: Directory 为目标便携目录，ProcessId 为宿主进程 ID。
    # Raises: 宿主超时或仍存在其他运行的窗口。
    $exe = Join-Path $Directory 'WindowsTerminal.exe'
    $process = Get-Process -Id $ProcessId -ErrorAction SilentlyContinue
    if ($process -and (Get-ProcessImagePath $process) -ieq $exe -and !$process.WaitForExit(30000)) {
        throw "等待 Agent Dock 宿主进程 $ProcessId 退出超时。"
    }
    $terminal = @(Get-Process -Name 'WindowsTerminal' -ErrorAction SilentlyContinue |
        Where-Object { (Get-ProcessImagePath $_) -ieq $exe })
    if ($terminal.Count) { throw '此便携目录还有正在运行的 Agent Dock 窗口，请关闭后重试。' }

    $prefix = $Directory + '\'
    $serviceNames = 'history-service', 'memory-service', 'agent-dock-mcp', 'OpenConsole', 'node'
    $services = @(Get-Process -Name $serviceNames -ErrorAction SilentlyContinue | Where-Object {
        $image = Get-ProcessImagePath $_
        $image -and $image.StartsWith($prefix, $pathComparison) -and
            [IO.Path]::GetFileNameWithoutExtension($image) -in $serviceNames -and [IO.Path]::GetExtension($image) -ieq '.exe'
    })
    $deadline = [Diagnostics.Stopwatch]::StartNew()
    foreach ($service in $services) {
        if (!$service.WaitForExit([Math]::Max(0, 5000 - [int]$deadline.ElapsedMilliseconds))) {
            if (!$service.HasExited) {
                try { $service.Kill() } catch { if (!$service.HasExited) { throw } }
                if (!$service.WaitForExit(5000)) { throw "配套进程 $($service.Id) 未完成退出。" }
            }
        }
    }
}

function Assert-PlainStagedTree([IO.DirectoryInfo]$Directory) {
    # 不穿过重解析点，检查暂存布局的所有子项。
    # Args: Directory 为普通目录。Raises: 暂存布局存在重解析点。
    foreach ($entry in $Directory.EnumerateFileSystemInfos()) {
        if ($entry.Attributes -band $reparsePoint) { throw "暂存布局包含重解析点：$($entry.FullName)" }
        if ($entry -is [IO.DirectoryInfo]) { Assert-PlainStagedTree $entry }
    }
}

function Move-ProgramEntry([IO.FileSystemInfo]$Entry, [string]$Destination) {
    # 同盘移动程序项，暂时占用时退避重试。
    # Args: Entry 为待移动项，Destination 为完整目标路径。Raises: 无法移动。
    $delays = 100, 200, 400, 800, 1200
    for ($attempt = 0; ; $attempt++) {
        try {
            if ($Entry -is [IO.DirectoryInfo]) { [IO.Directory]::Move($Entry.FullName, $Destination) }
            else { [IO.File]::Move($Entry.FullName, $Destination) }
            return
        } catch {
            if ($attempt -ge $delays.Count) { throw }
            Start-Sleep -Milliseconds $delays[$attempt]
        }
    }
}

function Test-PreservedEntry([IO.FileSystemInfo]$Entry, [bool]$PreserveConfig) {
    # Args: Entry 为便携目录顶层条目，PreserveConfig 表示当前已有配置。Returns: 是否属于用户数据。
    $Entry.Name -in $preservedDirectories -or ($PreserveConfig -and $Entry.Name -ieq 'config.ini') -or
        ($Entry -is [IO.FileInfo] -and $Entry.Name -match '\.(?:db|sqlite|sqlite3)(?:-wal|-shm)?$|\.(?:log|journal)$')
}

function Remove-UpdateRunner([string]$ScriptPath) {
    # 清理当前升级专用的脚本副本和空目录。
    # Args: ScriptPath 为当前脚本绝对路径，仅接受与暂存 ID 对应的应用内更新副本。
    try {
        $layoutPath = [IO.Path]::GetFullPath($StagingDirectory).TrimEnd('\', '/')
        $stageName = [IO.Path]::GetFileName([IO.Path]::GetDirectoryName($layoutPath))
        if ([IO.Path]::GetFileName($layoutPath) -ine 'layout' -or $stageName -notmatch $stagePattern) { return }
        $updaterRoot = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'AgentDock\Updater'
        $runDirectory = Join-Path $updaterRoot $stageName
        $expectedScript = Join-Path $runDirectory 'Apply-ReleaseUpdate.ps1'
        if ($ScriptPath -ine $expectedScript) { return }
        $null = Resolve-UpdateDirectory $runDirectory
        $scriptFile = Get-Item -LiteralPath $expectedScript -Force
        if ($scriptFile -isnot [IO.FileInfo] -or ($scriptFile.Attributes -band $reparsePoint)) { return }
        [IO.File]::Delete($expectedScript)
        [IO.Directory]::Delete($runDirectory, $false)
    } catch {
        Write-ApplyEvent 'cleanup-failed' $_.Exception.Message
    }
}

$mutex = $null
$locked = $false
$failure = $null
$rollbackFailed = $false
$backup = $null
$oldEntries = [Collections.Generic.List[IO.FileSystemInfo]]::new()
$newEntries = [Collections.Generic.List[IO.FileSystemInfo]]::new()
try {
    $target = Resolve-UpdateDirectory $TargetDirectory
    $stage = Resolve-UpdateDirectory $StagingDirectory
    $targetPath = $target.FullName
    $stagePath = $stage.FullName
    if ($stage.Name -ne 'layout' -or $stage.Parent.Name -notmatch $stagePattern -or
        ($stage.Parent.FullName + '\').StartsWith($targetPath + '\', $pathComparison) -or
        ($targetPath + '\').StartsWith($stage.Parent.FullName + '\', $pathComparison)) {
        throw '暂存目录与目标发行版本不匹配，或与目标目录重叠。'
    }
    Assert-PortableLayout $targetPath
    $logs = Join-Path $targetPath 'logs'
    [IO.Directory]::CreateDirectory($logs) | Out-Null
    $log = Get-Item -LiteralPath $logs -Force
    if ($log.Attributes -band $reparsePoint) { throw '更新日志目录是重解析点。' }
    $candidateLog = Join-Path $logs 'updater.log'
    if ((Test-Path -LiteralPath $candidateLog) -and
        ((Get-Item -LiteralPath $candidateLog -Force).Attributes -band $reparsePoint)) { throw '更新日志文件是重解析点。' }
    $logPath = $candidateLog
    $sha = [Security.Cryptography.SHA256]::Create()
    try { $key = [Convert]::ToBase64String($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($targetPath.ToUpperInvariant()))) }
    finally { $sha.Dispose() }
    $mutex = [Threading.Mutex]::new($false, 'Global\AgentDockUpdate-' + $key.Replace('/', '_'))
    try { $locked = $mutex.WaitOne(0) }
    catch [Threading.AbandonedMutexException] { $locked = $true }
    if (!$locked) { throw '此便携目录已有更新程序在运行。' }
    if (Get-ChildItem -LiteralPath $targetPath -Filter '.upgrade-backup-*' -Force) {
        throw '检测到未清理的升级备份，请查看更新日志。'
    }
    Write-ApplyEvent 'apply-start' "wait_pid=$WaitPid"
    Assert-PlainStagedTree $stage
    Assert-PortableLayout $stagePath $TargetVersion -VerifyExecutable
    Wait-PortableProcesses $targetPath $WaitPid

    # 下载目录可以在另一卷。预先复制到目标卷，安装与回滚都使用同卷重命名。
    $backup = Join-Path $targetPath ('.upgrade-backup-' + [guid]::NewGuid().ToString('N'))
    $previous = [IO.Directory]::CreateDirectory((Join-Path $backup 'previous'))
    $incoming = [IO.Directory]::CreateDirectory((Join-Path $backup 'incoming'))
    $preserveConfig = Test-Path -LiteralPath (Join-Path $targetPath 'config.ini')
    foreach ($entry in $stage.EnumerateFileSystemInfos()) {
        if (!(Test-PreservedEntry $entry $preserveConfig)) {
            Copy-Item -LiteralPath $entry.FullName -Destination $incoming.FullName -Recurse -Force
        }
    }
    # 先移走旧主程序，最后放入新主程序，缩短用户在替换期间可以启动应用的窗口。
    foreach ($entry in ($target.EnumerateFileSystemInfos() | Sort-Object { $_.Name -ine 'WindowsTerminal.exe' }, Name)) {
        if ($entry.FullName -ine $backup -and !(Test-PreservedEntry $entry $preserveConfig)) {
            Move-ProgramEntry $entry (Join-Path $previous.FullName $entry.Name)
            $oldEntries.Add($entry)
        }
    }
    foreach ($entry in ($incoming.EnumerateFileSystemInfos() | Sort-Object { $_.Name -ieq 'WindowsTerminal.exe' })) {
        Move-ProgramEntry $entry (Join-Path $targetPath $entry.Name)
        $newEntries.Add($entry)
    }
    Assert-PortableLayout $targetPath $TargetVersion -VerifyExecutable
    Start-Process -FilePath (Join-Path $targetPath 'WindowsTerminal.exe') -WorkingDirectory $targetPath
} catch {
    $failure = $_.Exception.Message
    Write-ApplyEvent 'apply-failed' $failure
    if ($oldEntries.Count -or $newEntries.Count) {
        $newEntries.Reverse()
        $oldEntries.Reverse()
        foreach ($entry in $newEntries) {
            try { Move-ProgramEntry (Get-Item -LiteralPath (Join-Path $targetPath $entry.Name) -Force) $entry.FullName }
            catch { $rollbackFailed = $true; Write-ApplyEvent 'rollback-error' $_.Exception.Message }
        }
        foreach ($entry in $oldEntries) {
            try { Move-ProgramEntry (Get-Item -LiteralPath (Join-Path $previous.FullName $entry.Name) -Force) $entry.FullName }
            catch { $rollbackFailed = $true; Write-ApplyEvent 'rollback-error' $_.Exception.Message }
        }
        if ($rollbackFailed) { Write-ApplyEvent 'rollback-incomplete' $backup }
        else { Write-ApplyEvent 'rollback-complete' }
    }
} finally {
    if ($backup -and !$rollbackFailed -and [IO.Directory]::Exists($backup)) {
        try { [IO.Directory]::Delete($backup, $true) }
        catch { Write-ApplyEvent 'cleanup-failed' $_.Exception.Message }
    }
    if (!$failure) {
        try { [IO.Directory]::Delete($stage.Parent.FullName, $true) }
        catch { Write-ApplyEvent 'cleanup-failed' $_.Exception.Message }
        Write-ApplyEvent 'apply-complete'
    }
    if ($locked) { $mutex.ReleaseMutex() }
    if ($mutex) { $mutex.Dispose() }
    Remove-UpdateRunner $PSCommandPath
}
if ($failure) {
    if ($rollbackFailed) { $failure += "`n部分文件无法还原，旧程序备份位于 $backup。" }
    if ($logPath) { $failure += "`n更新日志：$logPath" }
    if (!$NonInteractive) {
        try {
            Add-Type -AssemblyName System.Windows.Forms
            [Windows.Forms.MessageBox]::Show($failure, 'Agent Dock 更新失败', 'OK', 'Error') | Out-Null
        } catch {}
    }
    [Console]::Error.WriteLine($failure)
    exit 1
}

param([string]$EndpointFile, [string]$OutputFile, [switch]$LaunchChild)
$ErrorActionPreference = 'Stop'
if ($LaunchChild) {
    & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $PSCommandPath -EndpointFile $EndpointFile -OutputFile $OutputFile
    Start-Sleep -Seconds 2
    exit
}
try {
    $until = [DateTime]::UtcNow.AddSeconds(15)
    while (!(Test-Path -LiteralPath $EndpointFile)) {
        if ([DateTime]::UtcNow -gt $until) { throw 'endpoint timeout' }
        Start-Sleep -Milliseconds 30
    }
    $name = [IO.File]::ReadAllText($EndpointFile).Trim().Substring(9)
    $pipe = [IO.Pipes.NamedPipeClientStream]::new('.', $name, [IO.Pipes.PipeDirection]::InOut, [IO.Pipes.PipeOptions]::Asynchronous)
    $pipe.Connect(5000)
    $utf8 = [Text.UTF8Encoding]::new($false)
    $writer = [IO.StreamWriter]::new($pipe, $utf8, 4096, $true)
    $writer.AutoFlush = $true
    $reader = [IO.StreamReader]::new($pipe, $utf8, $false, 4096, $true)
    $writer.WriteLine('{"id":1,"method":"memory","request":{"id":1,"method":"memory.list","params":{}}}')
    $pending = $reader.ReadLineAsync()
    if (!$pending.Wait(11000)) { throw 'read timeout' }
    if ([string]::IsNullOrEmpty($pending.Result)) { throw 'rejected' }
    [IO.File]::WriteAllText($OutputFile, $pending.Result, $utf8)
} catch {
    [IO.File]::WriteAllText($OutputFile, 'DENIED', [Text.UTF8Encoding]::new($false))
} finally {
    if ($pipe) { $pipe.Dispose() }
}

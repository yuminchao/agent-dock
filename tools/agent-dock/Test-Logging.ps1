#Requires -Version 7.4
<#
.SYNOPSIS
在隔离目录验证运行日志的配置过滤、并发完整性和文件故障处理。
.DESCRIPTION
Args: 无。
Returns: 原生测试退出码及隔离日志路径。
Raises: 编译失败或日志契约断言失败。
#>
$ErrorActionPreference = 'Stop'
$repository = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$testDirectory = Join-Path $repository ('obj/logging-regression/' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testDirectory | Out-Null
Import-Module (Join-Path $repository 'tools/OpenConsole.psm1') -Force
Set-MsbuildDevEnvironment
$executable = Join-Path $testDirectory 'LoggingRegression.exe'
& cl.exe /nologo /std:c++20 /EHsc /utf-8 (Join-Path $PSScriptRoot 'LoggingRegression.cpp') ('/Fe:' + $executable) ('/Fo:' + $testDirectory + '/') *> (Join-Path $testDirectory 'build.log')
if ($LASTEXITCODE) { Get-Content (Join-Path $testDirectory 'build.log') -Tail 8; throw '日志测试编译失败' }
& $executable (Join-Path $testDirectory 'fixture') *> (Join-Path $testDirectory 'run.log')
$result = $LASTEXITCODE
Get-Content (Join-Path $testDirectory 'run.log')
[pscustomobject]@{ExitCode=$result;Logs=$testDirectory}
exit $result

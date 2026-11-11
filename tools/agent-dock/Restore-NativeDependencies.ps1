#Requires -Version 7.4
function Restore-NativeDependencies {
    <#
    在指定源码树恢复原生工程与工具的 NuGet 依赖，任一步失败立即停止。
    Args:
        Repository: 独立源码树绝对路径；包固定写入其 packages 子目录。
        Runner: 可选执行器，接受可执行路径和参数数组并返回退出码，用于隔离契约验证。
    Returns:
        无；两个恢复步骤都成功才返回。
    Raises:
        NuGet 执行失败、返回非零或依赖路径不可用时抛出异常。
    #>
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$Repository,
        [scriptblock]$Runner = {
            param($Executable, $Arguments)
            & $Executable @Arguments | Out-Host
            return $LASTEXITCODE
        }
    )
    $root = [IO.Path]::GetFullPath($Repository)
    $nuget = Join-Path $root 'dep/nuget/nuget.exe'
    $config = Join-Path $root 'NuGet.config'
    $packages = Join-Path $root 'packages'
    foreach ($inputFile in @('OpenConsole.slnx','dep/nuget/packages.config')) {
        $arguments = @('restore',(Join-Path $root $inputFile),'-ConfigFile',$config,'-PackagesDirectory',$packages,'-NonInteractive')
        $exitCode = & $Runner $nuget $arguments
        if ($exitCode -ne 0) { throw "NuGet restore $inputFile 失败，退出码 $exitCode；若日志提示缺少 vcpkg.props，请用 Build-Portable 的 -VcpkgRoot 指定完整 vcpkg 工具目录，或准备上游 dep/vcpkg" }
    }
}

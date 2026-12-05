#Requires -Version 7.4
# 机器可读构建证据共用函数；不生成或替代项目交付文档。
function Get-BuildSourceIdentity([string]$Repository) {
    <#
    计算参与构建的工作树文件身份，不把源码正文或凭据写进证据。
    Args: Repository 为源码根。
    Returns: 提交、dirty标志、输入数量及路径/内容组合SHA256。
    Raises: Git失败或文件读取失败。
    #>
    $commit=& git -C $Repository rev-parse HEAD
    if($LASTEXITCODE){throw '无法读取构建源码提交'}
    $status=@(& git -C $Repository status --porcelain --untracked-files=normal)
    if($LASTEXITCODE){throw '无法读取构建工作树状态'}
    [string[]]$names=@(& git -C $Repository -c core.quotepath=false ls-files --cached --others --exclude-standard | Where-Object {$_ -match '^(src|tools|build|third_party|dep|res)/|^[^/]+\.(props|targets|sln|slnx|json|config|toml|lock|yml|yaml)$|^(LICENSE|NOTICE)$'})
    if($LASTEXITCODE){throw '无法枚举构建输入'}
    [Array]::Sort($names,[StringComparer]::Ordinal)
    $lines=[Text.StringBuilder]::new()
    foreach($name in $names){
        $path=Join-Path $Repository $name
        $identity=if(Test-Path -LiteralPath $path -PathType Leaf){(Get-FileHash -LiteralPath $path).Hash}elseif(Test-Path -LiteralPath $path -PathType Container){
            $submodule=& git -C $path rev-parse HEAD;if($LASTEXITCODE){throw "无法核验源码目录：$name"};$submodule
        }else{'deleted'}
        [void]$lines.Append($name).Append([char]0).Append($identity).Append("`n")
    }
    [pscustomobject]@{commit=$commit;dirty=$status.Count -gt 0;fileCount=$names.Count;fingerprint=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($lines.ToString())))}
}
function Get-NativeBuildPayloadFiles([string]$Root) {
    <#
    枚举原生分发所用产物和资源，排除用户运行数据并拒绝重解析。
    Args: Root 为完整布局。
    Returns: 文件对象，含符号但不含后续证据sidecar。
    Raises: 重解析目录；普通文件按实际内容核验并由分发器物化。
    #>
    $excluded=@('settings','logs','memory','history','chat','chats','cache','caches','.cache','.git')
    function Read-ResourceTree([IO.DirectoryInfo]$Directory) {
        if($Directory.Attributes-band[IO.FileAttributes]::ReparsePoint){throw '构建资源目录不能是重解析点'}
        foreach($entry in Get-ChildItem -LiteralPath $Directory.FullName -Force){
            if($entry.PSIsContainer){if($entry.Name-notin$excluded){Read-ResourceTree $entry}}
            elseif($entry.Name-ne'.portable'-and $entry.Name-notmatch '(?i)\.(db|sqlite|sqlite3)(-wal|-shm)?$|\.(log|journal)$'){$entry}
        }
    }
    Get-ChildItem -LiteralPath $Root -File -Force|Where-Object Extension -in '.exe','.dll','.pdb','.pri','.winmd','.xml','.ttf'
    foreach($name in @('_xaml','TerminalApp','Microsoft.Terminal.Control','Microsoft.Terminal.Settings.Editor','Microsoft.Terminal.UI.Markdown','adapters','bootstrap-scripts','licenses','runtime','cli-runtime')){Read-ResourceTree (Get-Item -LiteralPath (Join-Path $Root $name))}
}
function Get-VerifiedBuildEvidence([string]$Repository,[string]$Runtime,[string]$Configuration,[object[]]$Files,[bool]$IncludeSymbols=$true) {
    <#
    核验已完成构建的来源快照、时间和当前布局身份；缺证据不推导执行事实。
    Args: Repository/Runtime/Configuration 为来源；Files 为将分发的文件；IncludeSymbols 明确符号策略。
    Returns: 已核验记录或空。
    Raises: 证据、当前源码或产物不匹配。
    #>
    $path=Join-Path $Runtime 'build-origin.json'
    if(!(Test-Path -LiteralPath $path -PathType Leaf)){return $null}
    if((Get-Item -LiteralPath $path).Attributes-band[IO.FileAttributes]::ReparsePoint){throw '构建证据不能是重解析点'}
    $origin=Get-Content -LiteralPath $path -Raw|ConvertFrom-Json
    if(!$Files.Count){throw '没有待核验的构建产物'}
    if($origin.schemaVersion-ne 1 -or $origin.kind-ne'native-build-origin' -or !$origin.succeeded -or !$origin.sourceUnchanged -or $origin.configuration-ne$Configuration -or !$origin.startedUtc -or !$origin.completedUtc -or !$origin.outputs.Count){throw '构建证据不完整'}
    if([DateTimeOffset]::Parse($origin.completedUtc)-lt[DateTimeOffset]::Parse($origin.startedUtc)){throw '构建时间无效'}
    $current=Get-BuildSourceIdentity $Repository
    if($current.commit-ne$origin.source.commit -or $current.fingerprint-ne$origin.source.fingerprint){throw '源码在已记录构建后改变，必须重新构建'}
    $index=@{}
    foreach($file in $origin.outputs){if(!$IncludeSymbols -and $file.path-match '(?i)\.pdb$'){continue};if($index.ContainsKey($file.path)){throw '构建证据存在重复产物'};$index[$file.path]=$file.sha256}
    $actual=@{}
    foreach($file in $Files){$relative=[IO.Path]::GetRelativePath($Runtime,$file.FullName).Replace('\','/');if($actual.ContainsKey($relative)){throw '当前产物路径重复'};$actual[$relative]=$file}
    foreach($relative in $index.Keys){if(!$actual.ContainsKey($relative)-or !(Test-Path -LiteralPath $actual[$relative].FullName -PathType Leaf)){throw "当前布局缺少已构建产物：$relative"}}
    foreach($relative in $actual.Keys){if(!$index.ContainsKey($relative)-or(Get-FileHash -LiteralPath $actual[$relative].FullName).Hash-ne$index[$relative]){throw "产物不匹配已记录构建：$relative"}}
    return $origin
}

#Requires -Version 7.4
<#
.SYNOPSIS
    从统一的 16x16 仿 Codync 像素机器人蓝图生成 Agent Dock 的多尺寸 .ico 图标与 SVG 源文件。
.DESCRIPTION
    使用纯 .NET 二进制 PNG-in-ICO 编码（不依赖外部 ImageMagick/Inkscape），以最近邻放大导出
    16/24/32/48/64/128/256 多帧 .ico，同步覆盖 Release 与 Dev 构建路径及高对比度变体。
#>
param(
    [string]$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# 16x16 仿 Codync 像素机器人蓝图（浅银灰机身 + 深色面罩屏幕 + 亮青天线与双眸，深浅背景均有高辨识度）
$PixelGrid = @(
    '.......CC.......'
    '.......MM.......'
    '...OOOOOOOOOO...'
    '..OHHHHHHHHHHO..'
    '..OBSSSSSSSSBO..'
    '.MOBSWCSSWCSBOM.'
    '.MOBSCCSSCCSBOM.'
    '.MOBSSSSSSSSBOM.'
    '..OBSSSCCSSSBO..'
    '..OBBBBBBBBBBO..'
    '...OOOOOOOOOO...'
    '.....OMMMMO.....'
    '...OODDDDDDOO...'
    '..ODDDCCCCDDDO..'
    '..ODDDDDDDDDDO..'
    '...OOOOOOOOOO...'
)

if ($PixelGrid.Count -ne 16) { throw "PixelGrid must have 16 rows." }
foreach ($row in $PixelGrid) {
    if ($row.Length -ne 16) { throw "Each PixelGrid row must have 16 columns; got $($row.Length): $row" }
}

$Palettes = @{
    Standard = @{
        '.' = @(0, 0, 0, 0)
        'O' = @(30, 41, 59, 255)      # #1E293B 轮廓描边
        'B' = @(203, 213, 225, 255)   # #CBD5E1 机身主体
        'H' = @(241, 245, 249, 255)   # #F1F5F9 顶部高光
        'M' = @(100, 116, 139, 255)   # #64748B 天线杆/耳罩/颈部
        'S' = @(15, 23, 42, 255)      # #0F172A 面罩屏幕底色
        'C' = @(56, 189, 248, 255)    # #38BDF8 亮青色双眸/天线/核心条
        'W' = @(224, 242, 254, 255)   # #E0F2FE 眼睛高光点
        'D' = @(148, 163, 184, 255)   # #94A3B8 底座/身体
    }
    ContrastBlack = @{
        '.' = @(0, 0, 0, 0)
        'O' = @(255, 255, 255, 255)
        'B' = @(255, 255, 255, 255)
        'H' = @(255, 255, 255, 255)
        'M' = @(255, 255, 255, 255)
        'S' = @(0, 0, 0, 255)
        'C' = @(255, 255, 255, 255)
        'W' = @(255, 255, 255, 255)
        'D' = @(255, 255, 255, 255)
    }
    ContrastWhite = @{
        '.' = @(0, 0, 0, 0)
        'O' = @(0, 0, 0, 255)
        'B' = @(0, 0, 0, 255)
        'H' = @(0, 0, 0, 255)
        'M' = @(0, 0, 0, 255)
        'S' = @(255, 255, 255, 255)
        'C' = @(0, 0, 0, 255)
        'W' = @(0, 0, 0, 255)
        'D' = @(0, 0, 0, 255)
    }
}

# 构建 CRC32 查找表（用于纯 .NET PNG 编码）
$CrcTable = [uint32[]]::new(256)
for ($n = 0; $n -lt 256; $n++) {
    [uint32]$c = $n
    for ($k = 0; $k -lt 8; $k++) {
        if (($c -band 1u) -ne 0u) { $c = [uint32](0xEDB88320u -bxor ($c -shr 1)) }
        else { $c = $c -shr 1 }
    }
    $CrcTable[$n] = $c
}

function Get-Crc32([byte[]]$Bytes) {
    [uint32]$c = 0xFFFFFFFFu
    for ($i = 0; $i -lt $Bytes.Length; $i++) {
        $c = $CrcTable[($c -bxor $Bytes[$i]) -band 0xFFu] -bxor ($c -shr 8)
    }
    return [uint32]($c -bxor 0xFFFFFFFFu)
}

function Write-BigEndianUInt32([System.IO.Stream]$Stream, [uint32]$Value) {
    $b = [byte[]]@(
        [byte](($Value -shr 24) -band 0xFF),
        [byte](($Value -shr 16) -band 0xFF),
        [byte](($Value -shr 8) -band 0xFF),
        [byte]($Value -band 0xFF)
    )
    $Stream.Write($b, 0, 4)
}

function Write-PngChunk([System.IO.Stream]$Stream, [string]$Type, [byte[]]$Data) {
    $typeBytes = [System.Text.Encoding]::ASCII.GetBytes($Type)
    Write-BigEndianUInt32 $Stream ([uint32]$Data.Length)
    $Stream.Write($typeBytes, 0, 4)
    if ($Data.Length -gt 0) { $Stream.Write($Data, 0, $Data.Length) }
    $crcInput = [byte[]]::new(4 + $Data.Length)
    [Array]::Copy($typeBytes, 0, $crcInput, 0, 4)
    if ($Data.Length -gt 0) { [Array]::Copy($Data, 0, $crcInput, 4, $Data.Length) }
    Write-BigEndianUInt32 $Stream (Get-Crc32 $crcInput)
}

function New-PixelBotPngBytes([int]$Size, [hashtable]$Palette) {
    $raw = [byte[]]::new($Size * (1 + $Size * 4))
    $pos = 0
    for ($y = 0; $y -lt $Size; $y++) {
        $srcY = [int][Math]::Floor(($y * 16) / $Size)
        $rowStr = $PixelGrid[$srcY]
        $raw[$pos++] = 0 # Filter type None
        for ($x = 0; $x -lt $Size; $x++) {
            $srcX = [int][Math]::Floor(($x * 16) / $Size)
            $rgba = $Palette[[string]$rowStr[$srcX]]
            $raw[$pos++] = [byte]$rgba[0]
            $raw[$pos++] = [byte]$rgba[1]
            $raw[$pos++] = [byte]$rgba[2]
            $raw[$pos++] = [byte]$rgba[3]
        }
    }

    $zlibMs = [System.IO.MemoryStream]::new()
    try {
        $zlib = [System.IO.Compression.ZLibStream]::new($zlibMs, [System.IO.Compression.CompressionLevel]::Optimal, $true)
        try {
            $zlib.Write($raw, 0, $raw.Length)
        } finally {
            $zlib.Dispose()
        }
        $idatData = $zlibMs.ToArray()
    } finally {
        $zlibMs.Dispose()
    }

    $pngMs = [System.IO.MemoryStream]::new()
    try {
        $sig = [byte[]]@(137, 80, 78, 71, 13, 10, 26, 10)
        $pngMs.Write($sig, 0, $sig.Length)

        $ihdr = [System.IO.MemoryStream]::new()
        try {
            Write-BigEndianUInt32 $ihdr ([uint32]$Size)
            Write-BigEndianUInt32 $ihdr ([uint32]$Size)
            $ihdr.Write([byte[]]@(8, 6, 0, 0, 0), 0, 5) # 8-bit RGBA
            Write-PngChunk $pngMs 'IHDR' $ihdr.ToArray()
        } finally {
            $ihdr.Dispose()
        }

        Write-PngChunk $pngMs 'IDAT' $idatData
        Write-PngChunk $pngMs 'IEND' ([byte[]]@())
        return ,$pngMs.ToArray()
    } finally {
        $pngMs.Dispose()
    }
}

function Write-PixelBotIco([string]$OutputPath, [hashtable]$Palette) {
    $sizes = @(16, 24, 32, 48, 64, 128, 256)
    $frames = @(foreach ($s in $sizes) {
        [byte[]]$pngBytes = New-PixelBotPngBytes -Size $s -Palette $Palette
        [pscustomobject]@{
            Size  = $s
            Bytes = $pngBytes
        }
    })

    $dir = Split-Path -Parent $OutputPath
    if ($dir -and -not (Test-Path $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }

    $ms = [System.IO.MemoryStream]::new()
    $bw = [System.IO.BinaryWriter]::new($ms)
    try {
        # ICONDIR header
        $bw.Write([uint16]0)
        $bw.Write([uint16]1) # Icon
        $bw.Write([uint16]$frames.Count)

        [uint32]$offset = 6 + ($frames.Count * 16)
        foreach ($frame in $frames) {
            $dim = if ($frame.Size -ge 256) { [byte]0 } else { [byte]$frame.Size }
            $bw.Write($dim)
            $bw.Write($dim)
            $bw.Write([byte]0)
            $bw.Write([byte]0)
            $bw.Write([uint16]1)  # planes
            $bw.Write([uint16]32) # bpp
            $bw.Write([uint32]$frame.Bytes.Length)
            $bw.Write($offset)
            $offset += [uint32]$frame.Bytes.Length
        }
        foreach ($frame in $frames) {
            [byte[]]$payload = $frame.Bytes
            $bw.Write($payload)
        }
        $bw.Flush()
        [System.IO.File]::WriteAllBytes($OutputPath, $ms.ToArray())
    } finally {
        $bw.Dispose()
        $ms.Dispose()
    }
}

function Write-PixelBotSvg([string]$OutputPath, [hashtable]$Palette) {
    $sb = [System.Text.StringBuilder]::new()
    [void]$sb.AppendLine('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" shape-rendering="crispEdges">')
    for ($y = 0; $y -lt 16; $y++) {
        $row = $PixelGrid[$y]
        for ($x = 0; $x -lt 16; $x++) {
            $ch = [string]$row[$x]
            if ($ch -eq '.') { continue }
            $rgba = $Palette[$ch]
            $hex = '#{0:X2}{1:X2}{2:X2}' -f $rgba[0], $rgba[1], $rgba[2]
            [void]$sb.AppendLine("  <rect x=`"$x`" y=`"$y`" width=`"1`" height=`"1`" fill=`"$hex`"/>")
        }
    }
    [void]$sb.AppendLine('</svg>')
    [System.IO.File]::WriteAllText($OutputPath, $sb.ToString(), [System.Text.UTF8Encoding]::new($false))
}

$targets = @(
    @{ Path = Join-Path $RepoRoot 'res\terminal.ico'; Palette = $Palettes.Standard }
    @{ Path = Join-Path $RepoRoot 'res\terminal\images\terminal_contrast-black.ico'; Palette = $Palettes.ContrastBlack }
    @{ Path = Join-Path $RepoRoot 'res\terminal\images\terminal_contrast-white.ico'; Palette = $Palettes.ContrastWhite }
    @{ Path = Join-Path $RepoRoot 'res\terminal\images-Dev\terminal.ico'; Palette = $Palettes.Standard }
    @{ Path = Join-Path $RepoRoot 'res\terminal\images-Dev\terminal_contrast-black.ico'; Palette = $Palettes.ContrastBlack }
    @{ Path = Join-Path $RepoRoot 'res\terminal\images-Dev\terminal_contrast-white.ico'; Palette = $Palettes.ContrastWhite }
)

foreach ($t in $targets) {
    Write-PixelBotIco -OutputPath $t.Path -Palette $t.Palette
    Write-Host "Generated ICO: $($t.Path)"
}

$svgPath = Join-Path $RepoRoot 'res\terminal\AgentDockPixelBot.svg'
Write-PixelBotSvg -OutputPath $svgPath -Palette $Palettes.Standard
Write-Host "Generated SVG: $svgPath"

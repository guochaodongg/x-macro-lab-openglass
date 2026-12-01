<#
.SYNOPSIS
  Generates main/font_data.h, the bitmap fonts used by the ST7789 clock UI.

.DESCRIPTION
  Renders every needed glyph with GDI+ (Windows built-in fonts) and stores it as
  2 bits per pixel antialiased coverage (0 = background, 3 = full ink), row major.
  Glyphs are cropped to a common baseline and the resulting cell size is emitted
  as a macro, so the C side does not have to guess anything.

  Glyph sets:
    big   : 0123456789:            HH:MM:SS clock, 36 pt bold
    mid   : 0123456789.- C F %     temperature, 24 pt
    ascii : U+0020 .. U+007E       labels / timezone / status, 14 pt
    cjk   : weekday + weather      Chinese subset, 18 px heiti

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File tools\gen_font.ps1
  powershell -NoProfile -ExecutionPolicy Bypass -File tools\gen_font.ps1 -Preview
#>
[CmdletBinding()]
param(
    [string]$OutFile = "",
    [switch]$Preview
)

Add-Type -AssemblyName System.Drawing

if (-not $OutFile) {
    $scriptDir = $PSScriptRoot
    if (-not $scriptDir) { $scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Definition }
    if (-not $scriptDir) { $scriptDir = (Get-Location).Path }
    $OutFile = Join-Path $scriptDir "..\main\font_data.h"
}

$PAD = 18
$INK = 48          # luma threshold that counts as "has ink" for the crop box
$CANVAS_W = 100
$CANVAS_H = 110

$installed = @(New-Object System.Drawing.Text.InstalledFontCollection |
    ForEach-Object { $_.Families } |
    ForEach-Object { $_.Name })

function Resolve-Family {
    param([string[]]$Candidates)
    foreach ($name in $Candidates) {
        if ($installed -contains $name) { return $name }
    }
    Write-Warning ("none of {0} installed, falling back to {1}" -f ($Candidates -join ", "), $Candidates[-1])
    return $Candidates[-1]
}

<#
  Renders one glyph into a luminance map (0..255) and measures its ink box.
#>
function New-Rendered {
    param(
        [string]$Text,
        [string]$Family,
        [double]$SizePt,
        [bool]$Bold,
        [bool]$Antialias
    )

    $bmp = New-Object System.Drawing.Bitmap($CANVAS_W, $CANVAS_H, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $luma = New-Object 'byte[]' ($CANVAS_W * $CANVAS_H)
    $top = -1; $bottom = -1; $left = -1; $right = -1
    $advance = 0.0
    try {
        $g.Clear([System.Drawing.Color]::Black)
        $g.TextRenderingHint = if ($Antialias) {
            [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit
        } else {
            [System.Drawing.Text.TextRenderingHint]::SingleBitPerPixelGridFit
        }
        $style = if ($Bold) { [System.Drawing.FontStyle]::Bold } else { [System.Drawing.FontStyle]::Regular }
        $font = New-Object System.Drawing.Font($Family, [single]$SizePt, $style, [System.Drawing.GraphicsUnit]::Point)
        try {
            $fmt = [System.Drawing.StringFormat]::GenericTypographic
            $probe = New-Object System.Drawing.SizeF(1000, 1000)
            $advance = $g.MeasureString($Text, $font, $probe, $fmt).Width
            $g.DrawString($Text, $font, [System.Drawing.Brushes]::White, [single]$PAD, [single]$PAD, $fmt)
        } finally {
            $font.Dispose()
        }

        for ($y = 0; $y -lt $CANVAS_H; $y++) {
            for ($x = 0; $x -lt $CANVAS_W; $x++) {
                $c = $bmp.GetPixel($x, $y)
                $v = [int](0.3 * $c.R + 0.59 * $c.G + 0.11 * $c.B)
                if ($v -gt 255) { $v = 255 }
                $luma[$y * $CANVAS_W + $x] = [byte]$v
                if ($v -ge $INK) {
                    if ($top -lt 0 -or $y -lt $top) { $top = $y }
                    if ($y -gt $bottom) { $bottom = $y }
                    if ($left -lt 0 -or $x -lt $left) { $left = $x }
                    if ($x -gt $right) { $right = $x }
                }
            }
        }
    } finally {
        $g.Dispose()
        $bmp.Dispose()
    }

    return [pscustomobject]@{
        Luma    = $luma
        Top     = $top
        Bottom  = $bottom
        Left    = $left
        Right   = $right
        Advance = $advance
        Blank   = ($top -lt 0)
    }
}

function Show-Cell {
    param([byte[]]$CellBytes, [int]$CellW, [int]$Stride, [int]$CellH, [string]$Title)
    $marks = @(' ', '.', '+', '#')
    Write-Host "--- $Title ---"
    for ($y = 0; $y -lt $CellH; $y++) {
        $line = ""
        for ($x = 0; $x -lt $CellW; $x++) {
            $bit = $x * 2
            $level = ($CellBytes[$y * $Stride + ($bit -shr 3)] -shr (6 - ($bit -band 6))) -band 3
            $line += $marks[$level]
        }
        Write-Host $line
    }
}

# --------------------------------------------------------------- glyph lists
$midChars = "0123456789.-" + [char]0x00B0 + "C"

$cjkChars = @(
    [char]0x661F, [char]0x671F,                                                              # xing qi
    [char]0x4E00, [char]0x4E8C, [char]0x4E09, [char]0x56DB, [char]0x4E94, [char]0x516D, [char]0x65E5,  # day names
    [char]0x6674, [char]0x591A, [char]0x4E91, [char]0x9634, [char]0x96FE, [char]0x973E,      # qing duo yun yin wu mai/haze
    [char]0x6BDB, [char]0x96E8, [char]0x51BB, [char]0x5C0F, [char]0x4E2D, [char]0x5927,      # mao yu dong xiao zhong da
    [char]0x96EA, [char]0x9635, [char]0x5F3A, [char]0x96F7, [char]0x51B0, [char]0x96F9,      # xue zhen qiang lei bing bao
    [char]0x6C99, [char]0x5C18, [char]0x6D6E, [char]0x626C, [char]0x66B4, [char]0x7279,      # sha chen fu yang bao te
    [char]0x5939, [char]0x5230, [char]0x70DF                                                # jia dao yan
)

$asciiChars = -join (0x20..0x7E | ForEach-Object { [char]$_ })

$sets = @(
    [pscustomobject]@{ Name = 'big'; Family = (Resolve-Family @('Segoe UI', 'Arial')); Size = 36.0; Bold = $true; Antialias = $true; Gap = 1; Chars = "0123456789:" },
    [pscustomobject]@{ Name = 'mid'; Family = (Resolve-Family @('Segoe UI', 'Arial')); Size = 24.0; Bold = $false; Antialias = $true; Gap = 1; Chars = $midChars },
    [pscustomobject]@{ Name = 'ascii'; Family = (Resolve-Family @('Consolas', 'Courier New')); Size = 14.0; Bold = $false; Antialias = $false; Gap = 1; Chars = $asciiChars },
    [pscustomobject]@{ Name = 'cjk'; Family = (Resolve-Family @('SimHei', 'Microsoft YaHei', 'SimSun')); Size = 18.0; Bold = $false; Antialias = $true; Gap = 1; Chars = (-join $cjkChars) }
)

$built = @{}

foreach ($set in $sets) {
    $chars = $set.Chars.ToCharArray()
    $glyphs = New-Object System.Collections.Generic.List[object]
    foreach ($ch in $chars) {
        $glyphs.Add((New-Rendered -Text ([string]$ch) -Family $set.Family -SizePt $set.Size -Bold $set.Bold -Antialias $set.Antialias))
    }

    $inked = $glyphs | Where-Object { -not $_.Blank }
    if (-not $inked) { throw "font set $($set.Name) rendered no ink" }
    $minTop = ($inked | Measure-Object -Property Top -Minimum).Minimum
    $maxBottom = ($inked | Measure-Object -Property Bottom -Maximum).Maximum
    $maxAdvance = ($glyphs | Measure-Object -Property Advance -Maximum).Maximum
    $maxRight = ($inked | Measure-Object -Property Right -Maximum).Maximum

    # every set used here is fixed pitch, so one cell width fits all glyphs;
    # glyphs keep their natural pen position so digits stay optically centred.
    # The widest glyph ink wins over the nominal advance so nothing gets clipped.
    $inkWidth = $maxRight - $PAD + 1
    $cellW = [math]::Max([int][math]::Ceiling($maxAdvance), $inkWidth)
    $cellH = $maxBottom - $minTop + 1
    $stride = [int][math]::Ceiling($cellW * 2 / 8.0)
    if ($cellW -gt 31) { throw "font set $($set.Name) too wide: $cellW" }

    $cells = New-Object System.Collections.Generic.List[object]
    foreach ($glyph in $glyphs) {
        $cellBytes = New-Object 'byte[]' ($stride * $cellH)
        for ($y = 0; $y -lt $cellH; $y++) {
            $srcY = $y + $minTop
            for ($x = 0; $x -lt $cellW; $x++) {
                $v = $glyph.Luma[$srcY * $CANVAS_W + ($x + $PAD)]
                $level = [int][math]::Round($v / 85.0)
                if ($level -gt 3) { $level = 3 }
                if ($level -lt 0) { $level = 0 }
                if ($level -eq 0) { continue }
                $bit = $x * 2
                $index = $y * $stride + ($bit -shr 3)
                $shift = 6 - ($bit -band 6)
                $cellBytes[$index] = $cellBytes[$index] -bor [byte]($level -shl $shift)
            }
        }
        $cells.Add($cellBytes)
    }

    $built[$set.Name] = [pscustomobject]@{
        Chars  = $set.Chars
        Cells  = $cells
        W      = $cellW
        H      = $cellH
        Stride = $stride
        Adv    = $cellW + $set.Gap
        Family = $set.Family
    }

    Write-Host ("{0}: {1} glyphs, cell {2}x{3}, stride {4}, advance {5}, {6}" -f `
        $set.Name, $cells.Count, $cellW, $cellH, $stride, ($cellW + $set.Gap), $set.Family)
    if ($set.Name -eq 'cjk') {
        # print the real characters so a wrong codepoint is visible immediately
        Write-Host ("cjk chars: {0}" -f (-join $chars))
    }
    if ($Preview) {
        $i = 0
        foreach ($cell in $cells) {
            if ($i -lt 2) { Show-Cell -CellBytes $cell -CellW $cellW -Stride $stride -CellH $cellH -Title ("{0} '{1}'" -f $set.Name, $chars[$i]) }
            $i++
        }
    }
}

# --------------------------------------------------------------- emit header
$sb = New-Object System.Text.StringBuilder
function Add-Line { param([string]$Text = "") [void]$sb.AppendLine($Text) }

function Add-Bitmap {
    param([string]$Symbol, $Set)
    Add-Line ("static const uint8_t {0}[{1}][{2}] = {{" -f $Symbol, $Set.Cells.Count, ($Set.Stride * $Set.H))
    for ($i = 0; $i -lt $Set.Cells.Count; $i++) {
        Add-Line ("    {{ /* {0} */" -f $i)
        $cell = $Set.Cells[$i]
        for ($y = 0; $y -lt $Set.H; $y++) {
            $bytes = @()
            for ($j = 0; $j -lt $Set.Stride; $j++) {
                $bytes += ("0x{0:X2}" -f $cell[$y * $Set.Stride + $j])
            }
            Add-Line ("        " + ($bytes -join ", ") + ",")
        }
        Add-Line "    },"
    }
    Add-Line "};"
    Add-Line ""
}

Add-Line "/* Auto-generated by tools/gen_font.ps1 - do not edit by hand. */"
Add-Line "/* Glyph bitmaps are 2 bits per pixel, 4 levels of ink coverage, rows padded to bytes. */"
Add-Line "#ifndef FONT_DATA_H"
Add-Line "#define FONT_DATA_H"
Add-Line ""
Add-Line "#include <stdint.h>"
Add-Line ""

$upper = @{ big = 'BIG'; mid = 'MID'; ascii = 'ASCII'; cjk = 'CJK' }
foreach ($name in @('big', 'mid', 'ascii', 'cjk')) {
    $set = $built[$name]
    $tag = $upper[$name]
    Add-Line ("#define FONT_{0}_W {1}" -f $tag, $set.W)
    Add-Line ("#define FONT_{0}_H {1}" -f $tag, $set.H)
    Add-Line ("#define FONT_{0}_STRIDE {1}" -f $tag, $set.Stride)
    Add-Line ("#define FONT_{0}_ADV {1}" -f $tag, $set.Adv)
    Add-Line ("#define FONT_{0}_COUNT {1}" -f $tag, $set.Cells.Count)
    Add-Line ""
    Add-Bitmap -Symbol ("font_{0}_bitmap" -f $name) -Set $set
}

Add-Line ("#define FONT_BIG_CHARS ""{0}""" -f $built['big'].Chars)
Add-Line ("#define FONT_MID_CHARS ""{0}""" -f $built['mid'].Chars)
Add-Line "#define FONT_ASCII_FIRST 0x20"
Add-Line ""
Add-Line "typedef struct {"
Add-Line "    uint16_t codepoint;"
Add-Line "    const uint8_t *bitmap;"
Add-Line "} font_cjk_glyph_t;"
Add-Line ""
Add-Line "static const font_cjk_glyph_t font_cjk_table[FONT_CJK_COUNT] = {"
for ($i = 0; $i -lt $cjkChars.Count; $i++) {
    Add-Line ("    {{ 0x{0:X4}, font_cjk_bitmap[{1}] }}," -f ([int][char]$cjkChars[$i]), $i)
}
Add-Line "};"
Add-Line ""
Add-Line "#endif /* FONT_DATA_H */"

$dir = Split-Path -Parent $OutFile
if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Path $dir | Out-Null }
$full = Join-Path (Resolve-Path -LiteralPath $dir).Path (Split-Path -Leaf $OutFile)
$utf8 = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($full, $sb.ToString(), $utf8)
Write-Host ("written: {0}" -f $full)

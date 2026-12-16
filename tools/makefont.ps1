# makefont.ps1 - turns the fonts in assets/fonts into desktop/font_data.h: anti-aliased glyphs
# (coverage 0..255) at the sizes kittix uses. run it again only when a font or size changes:
#   powershell -ExecutionPolicy Bypass -File tools\makefont.ps1
# uses windows' own System.Drawing, so nothing needs installing.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Add-Type -AssemblyName System.Drawing
$sb = New-Object System.Text.StringBuilder
[void]$sb.Append("// made by tools/makefont.ps1 from assets/fonts (lato and cascadia mono: sil open font license).`n")
[void]$sb.Append("// per glyph: advance in 1/64 px, left bearing from the pen, width, offset into the pixels.`n#pragma once`n")

function Make($name, $file, $px, $cellH, $base, $chars, $bold = $false) {
    $pfc = New-Object System.Drawing.Text.PrivateFontCollection
    $pfc.AddFontFile((Join-Path $root "assets\fonts\$file"))
    $fam = $pfc.Families[0]
    $style = [System.Drawing.FontStyle]::Regular
    if ($bold) { $style = [System.Drawing.FontStyle]::Bold }
    $font = New-Object System.Drawing.Font($fam, [single]$px, $style, [System.Drawing.GraphicsUnit]::Pixel)
    $asc = $px * $fam.GetCellAscent($style) / $fam.GetEmHeight($style)
    $fmt = [System.Drawing.StringFormat]::GenericTypographic.Clone()
    $fmt.FormatFlags = $fmt.FormatFlags -bor [System.Drawing.StringFormatFlags]::MeasureTrailingSpaces
    $bw = [int]($px * 2 + 8)
    $bmp = New-Object System.Drawing.Bitmap $bw, $cellH
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAlias
    $px_ = New-Object System.Collections.Generic.List[string]
    $gl = New-Object System.Collections.Generic.List[string]
    $off = 0
    foreach ($ch in $chars.ToCharArray()) {
        $g.Clear([System.Drawing.Color]::Black)
        $g.DrawString([string]$ch, $font, [System.Drawing.Brushes]::White, [single]4, [single]($base - $asc), $fmt)
        $adv = $g.MeasureString([string]$ch, $font, (New-Object System.Drawing.PointF 0, 0), $fmt).Width
        $x0 = $bw; $x1 = -1
        $cov = New-Object 'int[]' ($cellH * $bw)
        for ($y = 0; $y -lt $cellH; $y++) { for ($x = 0; $x -lt $bw; $x++) {
            $v = $bmp.GetPixel($x, $y).G
            $cov[$y * $bw + $x] = $v
            if ($v -gt 8) { if ($x -lt $x0) { $x0 = $x }; if ($x -gt $x1) { $x1 = $x } }
        } }
        $w = 0
        if ($x1 -ge $x0) {
            $w = $x1 - $x0 + 1
            for ($y = 0; $y -lt $cellH; $y++) { for ($x = $x0; $x -le $x1; $x++) { $i = $y * $bw + $x; $px_.Add([string]$cov[$i]) } }
        } else { $x0 = 4 }
        $gl.Add("{" + [int]($adv * 64) + "," + ($x0 - 4) + "," + $w + "," + $off + "}")
        $off += $w * $cellH
    }
    $first = [int]$chars[0]
    [void]$sb.Append("static const unsigned char F_${name}_px[] = {" + ($px_ -join ",") + "};`n")
    [void]$sb.Append("static const struct gglyph F_${name}_g[] = {" + ($gl -join ",") + "};`n")
    [void]$sb.Append("static const struct gfont F_${name} = { $cellH, $base, $first, " + $chars.Length + ", F_${name}_g, F_${name}_px };`n")
    $g.Dispose(); $bmp.Dispose(); $font.Dispose()
}

$ascii = -join (32..126 | ForEach-Object { [char]$_ })
# 32..255 of windows-1252 (western accents, curly quotes, dashes, euro): what the browser's text uses
$west = [System.Text.Encoding]::GetEncoding(1252).GetString([byte[]](32..255))
$west = -join ($west.ToCharArray() | ForEach-Object { if (([int]$_ -ge 127 -and [int]$_ -le 160) -or [int]$_ -eq 173) { " " } else { $_ } })
Make "ui"   "Lato-Regular.ttf"  14 18 13 $west        # panels, menus, labels: 16 px lines like the old font
Make "bold" "Lato-Bold.ttf"     14 18 13 $west $true # window titles
Make "mono" "CascadiaMono.ttf"  13 16 12 $ascii       # terminals and other 8 px grids
Make "med"  "Lato-Regular.ttf"  22 28 21 $west        # the login screen, big text on web pages
Make "big"  "Lato-Regular.ttf"  96 112 92 "0123456789:"   # the login clock
Make "w13"  "Lato-Regular.ttf"  13 17 13 $west        # web pages: small, normal, bold, headings, code
Make "w16"  "Lato-Regular.ttf"  16 20 15 $west
Make "w16b" "Lato-Bold.ttf"     16 20 15 $west $true
Make "w19b" "Lato-Bold.ttf"     19 24 18 $west $true
Make "w24b" "Lato-Bold.ttf"     24 30 23 $west $true
Make "w30b" "Lato-Bold.ttf"     30 37 29 $west $true
Make "wmono" "CascadiaMono.ttf" 14 18 14 $west
[System.IO.File]::WriteAllText((Join-Path $root "desktop\font_data.h"), $sb.ToString())
"wrote desktop\font_data.h"

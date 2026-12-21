param([string]$dir, [string]$out)
Add-Type -AssemblyName System.Drawing
function L($n) { [System.Drawing.Image]::FromFile((Join-Path $dir "$n`_0.png")) }
$bmp = New-Object System.Drawing.Bitmap 256, 256
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.InterpolationMode = 'HighQualityBicubic'; $g.SmoothingMode = 'HighQuality'; $g.PixelOffsetMode = 'HighQuality'
$g.Clear([System.Drawing.Color]::Black)
# planet surface behind Samus's feet
$p = L 'meta_banner.bin_arc_timg_planet_surface4_smaller_cropped_jim'
$g.DrawImage($p, -52, 118, 360, 61)
# Samus
$s = L 'meta_icon.bin_arc_timg_twosamus_visor'
$sh = 172; $sw = [int](120 * $sh / 256)
$ia = New-Object System.Drawing.Imaging.ImageAttributes
$ia.SetColorKey([System.Drawing.Color]::FromArgb(0,0,0), [System.Drawing.Color]::FromArgb(10,10,10))
$g.DrawImage($s, (New-Object System.Drawing.Rectangle ([int]((256 - $sw) / 2)), 2, $sw, $sh), 0, 0, 120, 256, 'Pixel', $ia)
# METROID letters as one row
$letters = 'M','E','T','R','O','I','D' | ForEach-Object { L "meta_banner.bin_arc_timg_$($_)_jim2" }
$gap = -6; $tw = ($letters | Measure-Object -Property Width -Sum).Sum + $gap * 6
$rowW = 236; $k = $rowW / $tw; $x = (256 - $rowW) / 2; $y = 176
foreach ($l in $letters) { $g.DrawImage($l, [single]$x, [single]($y + (90 - $l.Height) * $k), [single]($l.Width * $k), [single]($l.Height * $k)); $x += ($l.Width + $gap) * $k }
$pr = L 'meta_banner.bin_arc_timg_logo_prime3_jimified'
$g.DrawImage($pr, 43, 211, 170, 18)
$c = L 'meta_banner.bin_arc_timg_corruption_jimified'
$g.DrawImage($c, 48, 233, 160, 19)
$g.Dispose()
$enc = [System.Drawing.Imaging.ImageCodecInfo]::GetImageEncoders() | Where-Object { $_.MimeType -eq 'image/jpeg' }
$ep = New-Object System.Drawing.Imaging.EncoderParameters 1
$ep.Param[0] = New-Object System.Drawing.Imaging.EncoderParameter ([System.Drawing.Imaging.Encoder]::Quality), 92L
$bmp.Save($out, $enc, $ep)
$bmp.Save([System.IO.Path]::ChangeExtension($out, '.png'), [System.Drawing.Imaging.ImageFormat]::Png)

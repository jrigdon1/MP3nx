# grid.ps1 out.png a.png b.png ...: puts pictures in two columns.
param([string]$o,[Parameter(ValueFromRemainingArguments)][string[]]$f)
Add-Type -A System.Drawing
$r=[math]::Ceiling($f.Count/2);$b=New-Object Drawing.Bitmap 1280,(360*$r);$g=[Drawing.Graphics]::FromImage($b);$i=0
foreach($p in $f){$m=[Drawing.Image]::FromFile($p);$g.DrawImage($m,($i%2)*640,[math]::Floor($i/2)*360,640,360);$m.Dispose();$i++}
$b.Save($o)

# grid4.ps1 out.png a.png ...: pictures in four columns, each with its file name.
param([string]$o,[Parameter(ValueFromRemainingArguments)][string[]]$f)
Add-Type -A System.Drawing
$r=[math]::Ceiling($f.Count/4);$b=New-Object Drawing.Bitmap 1600,(225*$r);$g=[Drawing.Graphics]::FromImage($b);$i=0;$t=New-Object Drawing.Font 'Arial',11
foreach($p in $f){$m=[Drawing.Image]::FromFile($p);$x=($i%4)*400;$y=[math]::Floor($i/4)*225;$g.DrawImage($m,$x,$y,400,225);$g.DrawString([IO.Path]::GetFileNameWithoutExtension($p),$t,[Drawing.Brushes]::Yellow,$x,$y);$m.Dispose();$i++}
$b.Save($o)

Add-Type -AssemblyName System.Drawing
$sz = 1024
$bmp = New-Object System.Drawing.Bitmap($sz,$sz)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
$rect = New-Object System.Drawing.Rectangle(0,0,$sz,$sz)
$c1 = [System.Drawing.Color]::FromArgb(59,130,246)
$c2 = [System.Drawing.Color]::FromArgb(99,102,241)
$lb = New-Object System.Drawing.Drawing2D.LinearGradientBrush($rect,$c1,$c2,38.0)
$g.FillRectangle($lb,$rect)
$white = [System.Drawing.Brushes]::White
function P([double]$x){ [int]($x * $sz / 512) }
# 云(三圆+底板)
$g.FillEllipse($white,(P 128),(P 80),(P 118),(P 118))
$g.FillEllipse($white,(P 176),(P 44),(P 132),(P 132))
$g.FillEllipse($white,(P 268),(P 88),(P 108),(P 108))
$g.FillRectangle($white,(P 140),(P 152),(P 216),(P 50))
# 下箭头(竖条+三角)
$g.FillRectangle($white,(P 238),(P 232),(P 36),(P 90))
$pts = @(
  (New-Object System.Drawing.Point((P 176),(P 310))),
  (New-Object System.Drawing.Point((P 336),(P 310))),
  (New-Object System.Drawing.Point((P 256),(P 388)))
)
$g.FillPolygon($white,$pts)
$g.Dispose()
$dir = "D:\QuarkLink\ios-app\icons"
New-Item -ItemType Directory -Force $dir | Out-Null
$bmp.Save("$dir\icon-master.png",[System.Drawing.Imaging.ImageFormat]::Png)
foreach($s in 20,29,40,58,60,76,80,87,120,152,167,180,1024){
  $nb = New-Object System.Drawing.Bitmap($s,$s)
  $ng = [System.Drawing.Graphics]::FromImage($nb)
  $ng.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
  $ng.DrawImage($bmp,0,0,$s,$s)
  $ng.Dispose()
  $nb.Save("$dir\AppIcon-$s.png",[System.Drawing.Imaging.ImageFormat]::Png)
  $nb.Dispose()
}
$bmp.Dispose()
Get-ChildItem "$dir\AppIcon-*.png" | Select-Object Name,Length

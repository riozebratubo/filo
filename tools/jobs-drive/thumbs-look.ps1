# Pictures of the Icons view of a folder of real pictures under two builds of
# Filo, compared dot for dot: for a change that must not show in the thumbnails.
# The pictures are drawn here (a wide PNG, a tall JPEG, a small GIF, a BMP),
# beside a text file and a folder. Each build is started as a portable copy with
# the Icons view as its default; no window is brought forward (drive.py; needs
# Pillow).
#
#   pwsh tools\jobs-drive\thumbs-look.ps1 -Before old\filo.exe -After new\filo.exe [-Root <scratch>]
#
# The status bar is left out. Thumbnails come in after the list: a picture taken
# before they all came differs (run it again).
param(
    [Parameter(Mandatory)][string]$Before,
    [Parameter(Mandatory)][string]$After,
    [string]$Root = (Join-Path $env:TEMP 'filo-thumbs-look')
)
$ErrorActionPreference = 'Stop'
$driver = Join-Path $PSScriptRoot 'drive.py'
if (Test-Path $Root) { Remove-Item -LiteralPath $Root -Recurse -Force }
$tree = Join-Path $Root 'tree'
New-Item -ItemType Directory -Force -Path $tree | Out-Null
$Root = (Resolve-Path $Root).Path; $tree = Join-Path $Root 'tree'

$draw = @'
import os, sys
from PIL import Image, ImageDraw
d = sys.argv[1]
def pic(name, size, colour, kind):
    im = Image.new("RGB", size, colour)
    g = ImageDraw.Draw(im)
    g.ellipse((size[0] // 4, size[1] // 4, 3 * size[0] // 4, 3 * size[1] // 4), fill=(250, 240, 80))
    g.line((0, 0, size[0], size[1]), fill=(20, 20, 20), width=6)
    im.save(os.path.join(d, name), kind)
pic("wide.png", (640, 200), (40, 90, 200), "PNG")
pic("tall.jpg", (200, 640), (200, 60, 40), "JPEG")
pic("small.gif", (48, 48), (30, 160, 90), "GIF")
pic("plain.bmp", (300, 300), (120, 40, 160), "BMP")
'@
$py = Join-Path $Root 'draw.py'
[IO.File]::WriteAllText($py, $draw)
& python $py $tree
if ($LASTEXITCODE) { throw 'the pictures could not be drawn' }
New-Item -ItemType Directory -Path (Join-Path $tree 'a folder') | Out-Null
[IO.File]::WriteAllText((Join-Path $tree 'a text.txt'), 'text')
$when = [datetime]'2020-03-04 05:06:07'
foreach ($i in Get-ChildItem -LiteralPath $tree -Force) {
    $i.CreationTime = $when; $i.LastWriteTime = $when; $i.LastAccessTime = $when
}

function Get-Shot([string]$exe, [string]$tag) {
    $app = Join-Path $Root 'app'
    if (Test-Path $app) { Remove-Item -LiteralPath $app -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $app | Out-Null
    Copy-Item -LiteralPath $exe -Destination (Join-Path $app 'filo.exe')
    [IO.File]::WriteAllText((Join-Path $app 'settings.json'), '{"view.mode":2}')
    $file = Join-Path $Root "$tag.png"
    $said = & python $driver "wait:4000;size:1100,700;wait:6000;shot:$file" (Join-Path $app 'filo.exe') '--instance=thumbslook' $tree 2>&1
    if ($LASTEXITCODE) { throw "the driver: $($said -join ' ')" }
    $file
}

# (A first look at new files is not the second: Windows keeps the thumbnails it
# made, and a small GIF comes out sharper the first time, in any build. One run
# goes first, its picture not compared.)
$null = Get-Shot $Before 'warm'
$b = Get-Shot $Before 'before'
$a = Get-Shot $After 'after'
$compare = @'
import sys
from PIL import Image, ImageChops
a, b = Image.open(sys.argv[1]).convert("RGB"), Image.open(sys.argv[2]).convert("RGB")
if a.size != b.size:
    print("sizes differ: %s, %s" % (a.size, b.size)); sys.exit(0)
box = (0, 0, a.size[0], a.size[1] - 40)
d = ImageChops.difference(a.crop(box), b.crop(box)).getbbox()
print("the pictures are the same" if d is None else "they differ in %s" % (d,))
'@
$cmp = Join-Path $Root 'compare.py'
[IO.File]::WriteAllText($cmp, $compare)
& python $cmp $b $a
"pictures in $Root"

# Pictures of the windows an action opens, under two builds of Filo, compared
# dot for dot: for a change to a tool window (the properties editor, batch
# rename...) that must not show. Each build is started as a portable copy on
# the same small tree, everything in it selected (F4), the action's key posted
# (F6), and every visible window pictured -- without a window being brought
# forward (drive.py; needs Pillow).
#
#   pwsh tools\jobs-drive\window-look.ps1 -Before old\filo.exe -After new\filo.exe
#       [-Action editProps] [-Then 'win:Filo settings;click:60,570;wait:1500'] [-Root <scratch>]
#
# -Then: more of drive.py's steps after the action, before the pictures (here:
# the settings window's Menus page, by a click posted to its name).
#
# The main window's picture is compared without its status bar (it says how
# long the folder took to read).
param(
    [Parameter(Mandatory)][string]$Before,
    [Parameter(Mandatory)][string]$After,
    [string]$Action = 'editProps',
    [string]$Then = '',
    [string]$Root = (Join-Path $env:TEMP 'filo-window-look')
)
$ErrorActionPreference = 'Stop'
$driver = Join-Path $PSScriptRoot 'drive.py'
if (Test-Path $Root) { Remove-Item -LiteralPath $Root -Recurse -Force }
$tree = Join-Path $Root 'tree'
New-Item -ItemType Directory -Force -Path $tree | Out-Null
$Root = (Resolve-Path $Root).Path; $tree = Join-Path $Root 'tree'

# The same items, with the same dates, for both builds.
$when = [datetime]'2020-03-04 05:06:07'
New-Item -ItemType Directory -Path (Join-Path $tree 'a folder') | Out-Null
[IO.File]::WriteAllText((Join-Path $tree 'a text.txt'), 'text')
[IO.File]::WriteAllText((Join-Path $tree 'read only.txt'), 'text')
(Get-Item (Join-Path $tree 'read only.txt')).IsReadOnly = $true
foreach ($i in Get-ChildItem -LiteralPath $tree -Force) {
    $i.CreationTime = $when; $i.LastWriteTime = $when; $i.LastAccessTime = $when
}

function Get-Shots([string]$exe, [string]$tag) {
    # (One folder for both: the settings window says where its settings are.)
    $app = Join-Path $Root 'app'
    if (Test-Path $app) { Remove-Item -LiteralPath $app -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $app | Out-Null
    Copy-Item -LiteralPath $exe -Destination (Join-Path $app 'filo.exe')
    [IO.File]::WriteAllText((Join-Path $app 'settings.json'), '{}')
    [IO.File]::WriteAllText((Join-Path $app 'keys.json'), "{ `"selectAll`": [`"F4`",`"`"], `"$Action`": [`"F6`",`"`"] }")
    $prefix = Join-Path $Root $tag
    $said = & python $driver "wait:4000;size:1100,700;wait:3000;key:0x73;wait:600;key:0x75;wait:3000;$(if ($Then) { "$Then;" })shots:$prefix" `
        (Join-Path $app 'filo.exe') '--instance=windowlook' $tree 2>&1
    if ($LASTEXITCODE) { throw "the driver: $($said -join ' ')" }
    $said | ForEach-Object { "   $tag  $_" } | Write-Host
    @(Get-ChildItem -LiteralPath $Root -Filter "$tag-*.png" | Sort-Object Name | ForEach-Object FullName)
}

$b = Get-Shots $Before 'before'
$a = Get-Shots $After 'after'
if ($b.Count -ne $a.Count) { "windows: $($b.Count) before, $($a.Count) after"; exit 1 }
$compare = @'
import sys
from PIL import Image, ImageChops
a, b = Image.open(sys.argv[1]).convert("RGB"), Image.open(sys.argv[2]).convert("RGB")
if a.size != b.size:
    print("sizes differ: %s, %s" % (a.size, b.size)); sys.exit(0)
cut = int(sys.argv[3])
if cut:
    box = (0, 0, a.size[0], a.size[1] - cut)
    a, b = a.crop(box), b.crop(box)
d = ImageChops.difference(a, b).getbbox()
print("same" if d is None else "differ in %s" % (d,))
'@
$py = Join-Path $Root 'compare.py'
[IO.File]::WriteAllText($py, $compare)
for ($i = 0; $i -lt $b.Count; $i++) {
    # (The last window is the main one, the opened ones coming before it: its
    # status bar, 34 dots at 100%, is left out.)
    $r = & python $py $b[$i] $a[$i] ($(if ($i -eq $b.Count - 1) { 40 } else { 0 }))
    '{0,-14} {1}' -f (Split-Path $b[$i] -Leaf), $r
}
"pictures in $Root"

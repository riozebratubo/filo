# Pictures of Filo's context menus under two builds, compared dot for dot: for a
# change to the menus' entries or their order that must not show. Each build is
# started as a portable copy on the same small tree; for each case some keys
# pick the items, the Menu key opens the menu, every visible window is
# pictured, and Escape closes it -- nothing in a menu is ever chosen. No window
# is brought forward (drive.py; needs Pillow).
#
#   pwsh tools\jobs-drive\menu-look.ps1 -Before old\filo.exe -After new\filo.exe
#       [-Settings '{"menu.items":"open,sep,delete"}'] [-SettingsAfter '...'] [-Only on-file,on-zip] [-Root <scratch>]
#
# -SettingsAfter: other settings for the second build (a key only it knows, which must not show).
#
# The cases (-Only names some): the folder's menu (a right click posted to the
# list's empty part), a folder, a file, a zip, and everything. A menu of a window that is not in front closes when anything else
# on the desktop is clicked: a case whose menu did not come says "no menu" (run
# it again). The main window's picture is compared without its status bar.
param(
    [Parameter(Mandatory)][string]$Before,
    [Parameter(Mandatory)][string]$After,
    [string]$Settings = '{}',
    [string]$SettingsAfter,
    [string[]]$Only,
    [string]$Root = (Join-Path $env:TEMP 'filo-menu-look')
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
Compress-Archive -LiteralPath (Join-Path $tree 'a text.txt') -DestinationPath (Join-Path $tree 'z archive.zip')
foreach ($i in Get-ChildItem -LiteralPath $tree -Force) {
    $i.CreationTime = $when; $i.LastWriteTime = $when; $i.LastAccessTime = $when
}

# (Home 0x24, Down 0x28, End 0x23; F4 is "select all" by the keys.json below.)
$cases = [ordered]@{
    'folder-menu' = 'rclick:700,450;wait:600;'
    'on-folder'   = 'key:0x24;wait:300;'
    'on-file'     = 'key:0x23;wait:500;key:0x26;wait:900;'
    'on-zip'      = 'key:0x23;wait:300;'
    'on-all'      = 'key:0x73;wait:300;'
}

function Get-Shots([string]$exe, [string]$tag, [string]$case, [string]$keys) {
    $prefix = Join-Path $Root "$tag-$case"
    # (A menu does not always come to a window that is not in front, in any build: tried up to five times.)
    $found = @()
    for ($try = 0; $try -lt 5 -and $found.Count -lt 2; $try++) {
        # (A new portable copy each time: a second start would find the first one's window state.)
        $app = Join-Path $Root 'app'
        if (Test-Path $app) { Remove-Item -LiteralPath $app -Recurse -Force }
        New-Item -ItemType Directory -Force -Path $app | Out-Null
        Copy-Item -LiteralPath $exe -Destination (Join-Path $app 'filo.exe')
        [IO.File]::WriteAllText((Join-Path $app 'settings.json'), $(if ($tag -eq 'after' -and $SettingsAfter) { $SettingsAfter } else { $Settings }))
        [IO.File]::WriteAllText((Join-Path $app 'keys.json'), '{ "selectAll": ["F4",""] }')
        Get-ChildItem -LiteralPath $Root -Filter "$tag-$case-*.png" | Remove-Item
        $said = & python $driver "wait:4000;size:1100,700;wait:2500;${keys}$(if ($keys -notmatch 'rclick') { 'key:0x5D;wait:600;' })shots:$prefix;key:0x1B;wait:300" `
            (Join-Path $app 'filo.exe') '--instance=menulook' $tree 2>&1
        if ($LASTEXITCODE) { throw "the driver: $($said -join ' ')" }
        $found = @(Get-ChildItem -LiteralPath $Root -Filter "$tag-$case-*.png" | Sort-Object Name | ForEach-Object FullName)
    }
    $found
}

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

foreach ($case in $cases.Keys) {
    if ($Only -and $case -notin $Only) { continue }
    $b = Get-Shots $Before 'before' $case $cases[$case]
    $a = Get-Shots $After 'after' $case $cases[$case]
    if ($b.Count -lt 2 -or $a.Count -lt 2) { '{0,-12} no menu (windows: {1} before, {2} after)' -f $case, $b.Count, $a.Count; continue }
    if ($b.Count -ne $a.Count) { '{0,-12} windows: {1} before, {2} after' -f $case, $b.Count, $a.Count; continue }
    for ($i = 0; $i -lt $b.Count; $i++) {
        # (The last window is the main one, the menu coming before it: its status bar is left out.)
        $r = & python $py $b[$i] $a[$i] ($(if ($i -eq $b.Count - 1) { 40 } else { 0 }))
        '{0,-12} {1,-8} {2}' -f $case, $(if ($i -eq $b.Count - 1) { 'window' } else { "menu $i" }), $r
    }
}
"pictures in $Root"

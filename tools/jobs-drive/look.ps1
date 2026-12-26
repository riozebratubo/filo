# Pictures of one folder's list under two builds of Filo, compared dot for dot:
# for a change that must not show (how a date, a size or a type's name is
# written; the columns; the icons). Each build is started as a portable copy on
# the same small tree, once for each set of settings named, without its window
# being brought forward (drive.py; needs Pillow for the pictures).
#
#   pwsh tools\jobs-drive\look.ps1 -Before old\filo.exe -After new\filo.exe
#       [-Settings '{}', '{"list.dateFormat":1}'] [-Root <scratch>]
#
# Says for each set whether the two pictures are the same, and where they are
# kept when they are not (with the box that differs). The status bar at the
# bottom is left out: it says how long the folder took to read. The icons come
# in after the list: a difference in their column alone is one that came late.
param(
    [Parameter(Mandatory)][string]$Before,
    [Parameter(Mandatory)][string]$After,
    [string[]]$Settings = @('{}', '{"list.dateFormat":1}'),
    [string]$Root = (Join-Path $env:TEMP 'filo-look')
)
$ErrorActionPreference = 'Stop'
$driver = Join-Path $PSScriptRoot 'drive.py'
if (Test-Path $Root) { Remove-Item -LiteralPath $Root -Recurse -Force }
$tree = Join-Path $Root 'tree'
New-Item -ItemType Directory -Force -Path $tree | Out-Null
$Root = (Resolve-Path $Root).Path; $tree = Join-Path $Root 'tree'

# Kinds, sizes and dates of several sorts (a summer and a winter date, an old one, a size of each unit).
$t0 = [datetime]::new(2020, 7, 4, 15, 6, 8, [DateTimeKind]::Utc)
$n = 0
foreach ($f in @(@('a text.txt', 0), @('a picture.JPG', 1), @('an archive.zip', 1023), @('a program.exe', 1024), @('a page.html', 1500000),
                 @('no extension', 5000000), @('a sheet.xlsx', 300), @('a movie.mp4', 20000000), @('unknown.qqq', 12))) {
    $p = Join-Path $tree $f[0]
    $s = [IO.File]::Create($p); $s.SetLength($f[1]); $s.Dispose()
    [IO.File]::SetLastWriteTimeUtc($p, $t0.AddDays(-47 * $n).AddMinutes(13 * $n)); [IO.File]::SetCreationTimeUtc($p, $t0.AddYears(-5))
    $n++
}
foreach ($d in 'a folder', 'another folder') {
    New-Item -ItemType Directory -Path (Join-Path $tree $d) | Out-Null
    [IO.Directory]::SetLastWriteTimeUtc((Join-Path $tree $d), $t0.AddYears(-20))
}

function Shot([string]$exe, [string]$name, [string]$settings) {
    $app = Join-Path $Root "app-$name"
    New-Item -ItemType Directory -Force -Path $app | Out-Null
    Copy-Item (Resolve-Path $exe).Path (Join-Path $app 'filo.exe') -Force
    [IO.File]::WriteAllText((Join-Path $app 'settings.json'), $settings)
    foreach ($f in 'session.json', 'sessions.json') { Remove-Item (Join-Path $app $f) -ErrorAction SilentlyContinue }
    $png = Join-Path $Root "$name.png"
    $said = & python $driver "wait:4000;size:1100,700;wait:4000;shot:$png" (Join-Path $app 'filo.exe') '--instance=look' $tree 2>&1
    if ($LASTEXITCODE) { throw "the driver: $($said -join ' ')" }
    return $png
}

$same = $true
for ($i = 0; $i -lt $Settings.Count; $i++) {
    $a = Shot $Before "before-$i" $Settings[$i]
    $b = Shot $After "after-$i" $Settings[$i]
    $r = & python -c "import sys; from PIL import Image, ImageChops; a = Image.open(sys.argv[1]).convert('RGB'); b = Image.open(sys.argv[2]).convert('RGB'); box = (0, 0, a.size[0], a.size[1] - 34); print('sizes differ' if a.size != b.size else (ImageChops.difference(a.crop(box), b.crop(box)).getbbox() or 'same'))" $a $b
    "{0,-40} {1}" -f $Settings[$i], $r
    if ("$r" -ne 'same') { $same = $false; "   $a`n   $b" }
}
if ($same) { 'the pictures are the same' }

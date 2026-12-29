# The Zoom setting ("ui.zoomStep": 50 % and every 5 % up, so 10 is 100 % and 16 is 130 %), tried on a
# portable copy of Filo without its window being brought forward (jobs-drive\drive.py; needs
# Pillow for the pictures):
#
#   pwsh tools\zoom-check\run.ps1 -Exe <filo.exe> [-Out <scratch folder>]
#
#   start   started at 100 % and at 130 %: the window's pixels (1.3 times as many at 130 %)
#   again   the 130 % one started again on what it kept: the same pixels as before
#   old     a settings.json of before the 5 % steps ("ui.zoom", every 10 % up: 8 is 130 %)
#   live    started at 100 %, the setting changed to 130 % while it runs (Filo reads its
#           settings.json again within two seconds): the window keeps its pixels, and the place
#           it keeps (session.json, in dp) is 1 / 1.3 of what it was
#   back    that one started again: the same pixels still
#
# Prints a line a case; the pictures stay in -Out to be looked at.
param(
    [Parameter(Mandatory)][string]$Exe,
    [string]$Out = (Join-Path $env:TEMP 'filo-zoom-check')
)
$ErrorActionPreference = 'Stop'
$driver = Join-Path $PSScriptRoot '..\jobs-drive\drive.py'
if (Test-Path $Out) { Remove-Item -LiteralPath $Out -Recurse -Force }
$tree = Join-Path $Out 'tree'
New-Item -ItemType Directory -Force -Path $tree | Out-Null
$Out = (Resolve-Path $Out).Path; $tree = Join-Path $Out 'tree'
foreach ($f in 'a text.txt', 'a picture.jpg', 'an archive.zip') { [IO.File]::WriteAllText((Join-Path $tree $f), 'x') }
New-Item -ItemType Directory -Path (Join-Path $tree 'a folder') | Out-Null

function App([string]$name, [string]$settings) {
    $app = Join-Path $Out "app-$name"
    New-Item -ItemType Directory -Force -Path $app | Out-Null
    Copy-Item (Resolve-Path $Exe).Path (Join-Path $app 'filo.exe') -Force
    [IO.File]::WriteAllText((Join-Path $app 'settings.json'), $settings)
    return $app
}
function Drive([string]$app, [string]$steps) {
    $said = & python $driver $steps (Join-Path $app 'filo.exe') '--instance=zoomcheck' $tree 2>&1
    if ($LASTEXITCODE) { throw "the driver: $($said -join ' ')" }
}
function Px([string]$png) {
    (& python -c "import sys; from PIL import Image; i = Image.open(sys.argv[1]); print('%dx%d' % i.size)" $png)
}
# The first numbered window's place as session.json keeps it, in dp.
function Kept([string]$app) {
    $file = Join-Path $app 'session.json'
    if (!(Test-Path $file)) { return 'no session.json' }
    $j = Get-Content $file -Raw | ConvertFrom-Json
    $first = @($j.places)[0]
    if (!$first) { return 'no place kept' }
    return "$($first.width)x$($first.height) dp at $($first.x),$($first.y)"
}

$a = App 'at100' '{"ui.zoomStep":10}'
Drive $a "wait:4000;shot:$Out\start-100.png;wait:1500"
"start  100 %   window $(Px "$Out\start-100.png") px   kept $(Kept $a)"

$b = App 'at130' '{"ui.zoomStep":16}'
Drive $b "wait:4000;shot:$Out\start-130.png;wait:1500"
"start  130 %   window $(Px "$Out\start-130.png") px   kept $(Kept $b)"
Drive $b "wait:4000;shot:$Out\again-130.png;wait:1500"
"again  130 %   window $(Px "$Out\again-130.png") px   kept $(Kept $b)"

$o = App 'old130' '{"ui.zoom":8}'
Drive $o "wait:4000;shot:$Out\old-130.png;wait:1500"
"old    130 %   window $(Px "$Out\old-130.png") px   kept $(Kept $o)"

$c = App 'live' '{"ui.zoomStep":10}'
$settings = Join-Path $c 'settings.json'
$job = Start-Job { param($file) Start-Sleep -Seconds 6; [IO.File]::WriteAllText($file, '{"ui.zoomStep":16}') } -ArgumentList $settings
Drive $c "wait:4000;shot:$Out\live-before.png;wait:8000;shot:$Out\live-after.png;wait:2500"
Wait-Job $job | Out-Null; Remove-Job $job
"live   100 %   window $(Px "$Out\live-before.png") px"
"live   130 %   window $(Px "$Out\live-after.png") px   kept $(Kept $c)"
Drive $c "wait:4000;shot:$Out\back-130.png;wait:1500"
"back   130 %   window $(Px "$Out\back-130.png") px   kept $(Kept $c)"
"pictures in $Out"

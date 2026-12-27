# The two checks of a pass by hand that need an administrator: a disk that
# comes while Filo runs and is ejected with a Filo window on it, and a server
# that has a share to list. Each under two builds, pictured (tools\jobs-drive\
# drive.py: nothing is brought forward).
#
# ONE UAC PROMPT is raised, for a helper that makes -- and at the end takes
# away again -- a virtual disk of 64 MB (a .vhd in the scratch folder, as
# letter -Letter) and a share "filotest" of a scratch folder, readable by the
# user alone. The helper ends by itself after 15 minutes whatever happens.
#
#   pwsh tools\jobs-drive\admin-pass.ps1 -Before old\filo.exe -After new\filo.exe [-Letter Y] [-Root <scratch>]
#
#   shares   \\localhost typed into the path box: "filotest" listed
#   disk     Filo on the drives' tiles: the disk attached (its tile comes), then,
#            with a second start on the disk itself, ejected: whether the eject
#            went through (a window that held the disk would stop it) and where
#            the window is after
param(
    [Parameter(Mandatory)][string]$Before,
    [Parameter(Mandatory)][string]$After,
    [string]$Letter = 'Y',
    [string]$Root = (Join-Path $env:TEMP 'filo-admin-pass')
)
$ErrorActionPreference = 'Stop'
$driver = Join-Path $PSScriptRoot 'drive.py'
if (Test-Path $Root) { Remove-Item -LiteralPath $Root -Recurse -Force }
$talk = Join-Path $Root 'talk'; $shared = Join-Path $Root 'shared'
New-Item -ItemType Directory -Force -Path $talk, $shared | Out-Null
$Root = (Resolve-Path $Root).Path; $talk = Join-Path $Root 'talk'; $shared = Join-Path $Root 'shared'
[IO.File]::WriteAllText((Join-Path $shared 'in the share.txt'), 'a file')
$vhd = Join-Path $Root 'filo-test.vhd'

# The helper: does what a numbered file in <talk> says, and answers in another.
$helper = Join-Path $Root 'helper.ps1'
[IO.File]::WriteAllText($helper, @"
`$ErrorActionPreference = 'Continue'
function Part([string[]]`$lines) { `$f = '$Root\dp.txt'; [IO.File]::WriteAllLines(`$f, `$lines); (diskpart /s `$f | Out-String) }
`$end = (Get-Date).AddMinutes(15); `$n = 1; `$attached = `$false; `$sharedNow = `$false
while ((Get-Date) -lt `$end) {
    `$c = '$talk\cmd-' + `$n + '.txt'
    if (-not (Test-Path `$c)) { Start-Sleep -Milliseconds 200; continue }
    Start-Sleep -Milliseconds 100
    `$what = [IO.File]::ReadAllText(`$c).Trim(); `$said = ''
    switch (`$what) {
        'share'   { `$said = (net share filotest="$shared" "/grant:$($env:USERDOMAIN)\$($env:USERNAME),READ" 2>&1 | Out-String); `$sharedNow = `$true }
        'unshare' { `$said = (net share filotest /delete /y 2>&1 | Out-String); `$sharedNow = `$false }
        'make'    { `$said = Part @('create vdisk file="$vhd" maximum=64 type=expandable', 'attach vdisk', 'create partition primary', 'format fs=ntfs quick label=FILOTEST', 'assign letter=$Letter'); `$attached = `$true
                    New-Item -ItemType Directory -Force '$($Letter):\a folder' | Out-Null; [IO.File]::WriteAllText('$($Letter):\a folder\a file.txt', 'on the disk') }
        'attach'  { `$said = Part @('select vdisk file="$vhd"', 'attach vdisk'); `$attached = `$true }
        'eject'   { `$said = Part @('select vdisk file="$vhd"', 'detach vdisk'); if (`$said -match 'successfully detached') { `$attached = `$false } }
        'quit'    { `$end = Get-Date }
    }
    [IO.File]::WriteAllText('$talk\res-' + `$n + '.txt', `$said)
    `$n++
}
if (`$attached) { Part @('select vdisk file="$vhd"', 'detach vdisk') | Out-Null }
if (`$sharedNow) { net share filotest /delete /y | Out-Null }
Remove-Item '$vhd' -Force -ErrorAction SilentlyContinue
"@)
Start-Process pwsh -Verb RunAs -WindowStyle Hidden -ArgumentList '-NoProfile', '-File', "`"$helper`""

$script:n = 0
function Tell([string]$what, [int]$wait = 90) {
    $script:n++
    [IO.File]::WriteAllText((Join-Path $talk "cmd-$($script:n).txt"), $what)
    $res = Join-Path $talk "res-$($script:n).txt"
    for ($i = 0; $i -lt $wait * 5 -and -not (Test-Path $res); $i++) { Start-Sleep -Milliseconds 200 }
    if (-not (Test-Path $res)) { throw "the helper did not answer '$what' (was the prompt refused?)" }
    Start-Sleep -Milliseconds 200
    return [IO.File]::ReadAllText($res)
}
# The same told `after` seconds from now, beside a Filo that is being driven; its number.
function Tell-Later([string]$what, [int]$after) {
    $script:n++
    $file = Join-Path $talk "cmd-$($script:n).txt"
    Start-Process pwsh -WindowStyle Hidden -ArgumentList '-NoProfile', '-Command', "Start-Sleep $after; [IO.File]::WriteAllText('$file', '$what')" | Out-Null
    return $script:n
}
function Answer([int]$number) {
    $res = Join-Path $talk "res-$number.txt"
    for ($i = 0; $i -lt 150 -and -not (Test-Path $res); $i++) { Start-Sleep -Milliseconds 200 }
    return $(if (Test-Path $res) { [IO.File]::ReadAllText($res) } else { '(no answer)' })
}

function Drive([string]$exe, [string]$name, [string]$start, [string]$steps) {
    $app = Join-Path $Root "app-$name"
    New-Item -ItemType Directory -Force -Path $app | Out-Null
    Copy-Item (Resolve-Path $exe).Path (Join-Path $app 'filo.exe') -Force
    [IO.File]::WriteAllText((Join-Path $app 'settings.json'), '{}')
    [IO.File]::WriteAllText((Join-Path $app 'keys.json'), '{ "editPath": ["F1",""] }')
    foreach ($f in 'session.json', 'sessions.json') { Remove-Item (Join-Path $app $f) -ErrorAction SilentlyContinue }
    $png = Join-Path $Root "$name.png"
    $said = & python $driver "wait:4000;size:1100,700;wait:1500;$steps;win:;shot:$png" (Join-Path $app 'filo.exe') '--instance=adminpass' $start 2>&1
    if ($LASTEXITCODE) { "   ! $name`: $($said -join ' ')" | Write-Host }
    return $png
}
function Same([string]$a, [string]$b) {
    return & python -c "import sys; from PIL import Image, ImageChops; a = Image.open(sys.argv[1]).convert('RGB'); b = Image.open(sys.argv[2]).convert('RGB'); box = (0, 0, a.size[0], a.size[1] - 34); print('sizes differ' if a.size != b.size else (ImageChops.difference(a.crop(box), b.crop(box)).getbbox() or 'same'))" $a $b
}

try {
    # ---- a server with a share to list
    $said = Tell 'share'
    "share made: $(($said -split "`n")[0].Trim())"
    $a = Drive $Before 'shares-before' $shared 'key:0x70;wait:400;text:\\localhost;key:0x0D;wait:5000'
    $b = Drive $After 'shares-after' $shared 'key:0x70;wait:400;text:\\localhost;key:0x0D;wait:5000'
    '{0,-22} {1}  {2}' -f 'shares', (Same $a $b), $b
    Tell 'unshare' | Out-Null

    # ---- a disk that comes, and is ejected with a window on it
    $said = Tell 'make' 120
    "disk made: $(if (Test-Path "$($Letter):\a folder") { "$($Letter): is there" } else { 'NOT THERE: ' + $said })"
    Tell 'eject' | Out-Null
    $pics = @{}
    foreach ($t in @(@($Before, 'before'), @($After, 'after'))) {
        # It comes 7 s into a Filo that shows the drives' tiles.
        Tell-Later 'attach' 7 | Out-Null
        $there = Join-Path $Root "disk-$($t[1])-came.png"
        Drive $t[0] "disk-$($t[1])-tiles" '::files:overview' "wait:9000;shot:$there" | Out-Null
        $pics["came-$($t[1])"] = $there
        Start-Sleep 2
        # A Filo on the disk's folder; 8 s in, the disk is ejected.
        $number = Tell-Later 'eject' 8
        $pics["gone-$($t[1])"] = Drive $t[0] "disk-$($t[1])-ejected" "$($Letter):\a folder" 'wait:12000'
        $ans = Answer $number
        $pics["eject-$($t[1])"] = if ($ans -match 'successfully detached') { 'the eject went through' } else { 'THE EJECT WAS REFUSED: ' + (($ans -split "`n" | Where-Object { $_ -match '\S' } | Select-Object -Last 2) -join ' ') }
        if ($ans -notmatch 'successfully detached') { Tell 'eject' | Out-Null }
        "{0,-22} {1}" -f "eject under $($t[1])", $pics["eject-$($t[1])"]
    }
    '{0,-22} {1}  {2}' -f 'disk came (tiles)', (Same $pics['came-before'] $pics['came-after']), $pics['came-after']
    '{0,-22} {1}  {2}' -f 'window after eject', (Same $pics['gone-before'] $pics['gone-after']), $pics['gone-after']
} finally {
    try { Tell 'quit' 20 | Out-Null } catch { 'the helper was not told to end: it ends by itself within 15 minutes' }
}
"pictures in $Root"

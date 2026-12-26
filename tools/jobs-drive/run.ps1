# Drives a Filo through real file jobs -- deletes, the Recycle Bin and back,
# zips, undo and redo; with -Menus extracts (over names that are taken, and
# one cut off by a kill); with -Clipboard copies and moves -- and writes down
# the trees they leave: a feature pass a script can repeat, for the parts of
# the app no command-line harness reaches (src/jobs.cpp and what it calls).
# Two builds that do the same work give the same report.
#
#   pwsh tools\jobs-drive\run.ps1 -Exe <filo.exe> -Report before.txt [-Menus] [-Clipboard]
#       [-Other <folder on another volume>] [-Only zip-own,recycle-undo-shell] [-Shots]
#   ... change the app, build it again ...
#   pwsh tools\jobs-drive\run.ps1 -Exe <filo.exe> -Report after.txt [...the same switches]
#   Compare-Object (Get-Content before.txt) (Get-Content after.txt)
#
# How: a portable copy of the exe (a settings.json beside it: nothing of the
# user's own Filo is read or written) under --instance=drive, with a keys.json
# that puts the actions on function keys; drive.py starts it without bringing
# its window forward and posts those keys to it. The mouse and the keyboard
# focus are not touched. Each scenario runs with Filo's own engine and with
# Windows' (the setting ops.engine).
#
# Without -Menus and -Clipboard it can run while the computer is in use. The
# two switches are for a desktop nobody is working at:
# - -Menus: the extracts are started from the context menu, which closes when
#   anything else on the desktop is clicked; the keys meant for it then go to
#   the list (an Enter there opens the selected item in whatever program has
#   it). A scenario whose menu did not come is tried again, and said.
# What it does touch:
# - The Recycle Bin gets the test files of the scenarios that recycle or undo;
#   those deleted from the scratch folders are taken out again at the end.
# - With -Clipboard only: the clipboard. A copy or cut puts the test files on
#   it, for as long as the run takes; its text is put back at the end, and
#   with anything but text on it the script stops before it starts. Not for a
#   computer someone is working at. -Other adds the moves to another volume.
# Every wait is a fixed time: on a slow or busy computer a scenario can be
# written down before its job ended (run it again with -Only).
param(
    [Parameter(Mandatory)][string]$Exe,
    [Parameter(Mandatory)][string]$Report,
    [string]$Root = (Join-Path $env:TEMP 'filo-drive'),
    [switch]$Menus,
    [switch]$Clipboard,
    [string]$Other,
    [string[]]$Only,
    [switch]$Shots
)
$ErrorActionPreference = 'Stop'
if ($Only) { $Only = $Only | ForEach-Object { $_ -split ',' } }
$Exe = (Resolve-Path $Exe).Path
$driver = Join-Path $PSScriptRoot 'drive.py'

$clipText = $null
if ($Clipboard) {
    Add-Type -AssemblyName System.Windows.Forms
    $data = [Windows.Forms.Clipboard]::GetDataObject()
    $formats = @(if ($data) { $data.GetFormats($false) })
    if (@($formats | Where-Object { $_ -notin 'UnicodeText', 'Text', 'OEMText', 'Locale', 'System.String' }).Count) {
        throw "The clipboard holds more than plain text ($($formats -join ', ')): it would be lost."
    }
    $clipText = [Windows.Forms.Clipboard]::GetText()
}

if (Test-Path $Root) { Remove-Item -LiteralPath "\\?\$Root" -Recurse -Force }
New-Item -ItemType Directory -Force -Path $Root | Out-Null
$Root = (Resolve-Path $Root).Path
$app = Join-Path $Root 'app'; $work = Join-Path $Root 'work'; $pics = Join-Path $Root 'shots'
New-Item -ItemType Directory -Force -Path $app, $pics | Out-Null
Copy-Item $Exe (Join-Path $app 'filo.exe')
if ($Other) {
    if (Test-Path $Other) { Remove-Item -LiteralPath $Other -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $Other | Out-Null
    $Other = (Resolve-Path $Other).Path
}
$out = [Collections.Generic.List[string]]::new()
$t0  = [datetime]::new(2020, 3, 4, 5, 6, 8, [DateTimeKind]::Utc)

# The actions on keys a posted key press can be (no Ctrl, Alt or Shift: those
# are read from the keyboard itself).
$vk = @{ all = '0x73'; copy = '0x75'; paste = '0x76'; cut = '0x77'; undo = '0x78'; redo = '0x7A'; zip = '0x7B'; path = '0x70';
         forever = '0x72'; del = '0x2E'; enter = '0x0D'; menu = '0x5D'; down = '0x28'; end = '0x23' }
[IO.File]::WriteAllText((Join-Path $app 'keys.json'), @'
{ "selectAll": ["F4",""], "copy": ["F6",""], "paste": ["F7",""], "cut": ["F8",""], "undo": ["F9",""], "redo": ["F11",""],
  "compress": ["F12",""], "editPath": ["F1",""], "deleteForever": ["F3",""], "find": ["Ctrl+F",""] }
'@)

function Set-FolderTimes([string]$at) {
    foreach ($d in @([IO.Directory]::EnumerateDirectories($at, '*', 'AllDirectories')) + $at) { [IO.Directory]::SetLastWriteTimeUtc($d, $t0.AddDays(1)) }
}

# The tree every scenario starts from: <work>\from (files of several sizes, a
# read-only and a hidden one, folders three deep, an empty one, a name with
# accents) and an empty <work>\to.
function New-Work {
    if (Test-Path $work) { Remove-Item -LiteralPath $work -Recurse -Force }
    $at = Join-Path $work 'from'
    New-Item -ItemType Directory -Force -Path $at, (Join-Path $work 'to') | Out-Null
    $rng = [Random]::new(77); $buf = [byte[]]::new(400000); $rng.NextBytes($buf)
    $n = 0
    foreach ($d in '', 'sub', 'sub\deeper\deepest', "a$([char]0xE7)$([char]0xE3)o", 'empty') {
        $dir = if ($d) { Join-Path $at $d } else { $at }
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        if ($d -eq 'empty') { continue }
        for ($f = 0; $f -lt 6; $f++) {
            $size = @(0, 1, 5000, 70000, 300000)[$rng.Next(0, 5)]
            $p = Join-Path $dir ("file $f.{0}" -f @('txt', 'bin', 'JPG')[$f % 3])
            $s = [IO.File]::Create($p); $s.Write($buf, $rng.Next(0, $buf.Length - $size), $size); $s.Dispose()
            [IO.File]::SetLastWriteTimeUtc($p, $t0.AddMinutes($n))
            if ($f -eq 3) { [IO.File]::SetAttributes($p, 'ReadOnly') }
            if ($f -eq 4 -and $d) { [IO.File]::SetAttributes($p, 'Hidden') }
            $n++
        }
    }
    Set-FolderTimes $at
}

# Every item under `at`: its path from there, size, attributes, time written and content.
function Get-Shape([string]$at) {
    if (-not (Test-Path -LiteralPath $at)) { return @('  (not there)') }
    $sha  = [Security.Cryptography.SHA256]::Create()
    $rows = foreach ($e in [IO.Directory]::EnumerateFileSystemEntries($at, '*', 'AllDirectories')) {
        # (A hidden folder an extract works in is named by the process and the job: the numbers are left out.)
        $rel = $e.Substring($at.Length + 1) -replace '\.filo-extract-\d+-', '.filo-extract-N-'
        $a   = [IO.File]::GetAttributes($e)
        if ($a -band [IO.FileAttributes]::Directory) { "  {0}\  [{1}]" -f $rel, ($a -band (-bnot [int][IO.FileAttributes]::NotContentIndexed)) }
        else {
            $s = [IO.File]::OpenRead($e); $h = [BitConverter]::ToString($sha.ComputeHash($s), 0, 6); $len = $s.Length; $s.Dispose()
            # (The archive this script makes for the extracts is not Filo's work, and not the same bytes each time.)
            if ((Split-Path $e -Leaf) -eq 'given.zip') { $h = '(given)'; $len = 0 }
            # (An archive made during the run is new each time: its date is left out.)
            $when = if ($e -like '*.zip') { '(now)' } else { '{0:yyyy-MM-dd HH:mm:ss}' -f [IO.File]::GetLastWriteTimeUtc($e) }
            "  {0}  {1}  [{2}]  {3}  {4}" -f $rel, $len, ($a -band (-bnot [int][IO.FileAttributes]::NotContentIndexed)), $when, $h
        }
    }
    if (-not $rows) { return @('  (empty)') }
    return @($rows | Sort-Object { $_ } -Culture ([cultureinfo]::InvariantCulture))
}

function Tidy([string]$l) { return $l.Replace($work, '<work>').Replace($(if ($Other) { $Other } else { '<<none>>' }), '<other>') }

function Drive([string]$name, [string]$steps, [string]$start) {
    foreach ($k in $vk.Keys) { $steps = $steps.Replace("{$k}", "key:$($vk[$k])") }
    $steps = 'wait:4000;size:1100,700;wait:500;' + $steps
    if ($Shots) { $steps += ";win:;shot:$(Join-Path $pics "$name.png")" }
    $said = & python $driver $steps (Join-Path $app 'filo.exe') '--instance=drive' $start 2>&1
    $script:driven = @($said | ForEach-Object { Tidy "  ! $_" })   # (nothing, when all went as told)
    return $LASTEXITCODE -eq 0
}

# One scenario: a fresh tree, the settings given, Filo started on `start` and
# the steps posted; then the trees named are written down. `steps` are
# drive.py's, with {name} for a key of $vk; `before` runs once the tree is
# made. `again`: steps for a second start of Filo on the same tree, the first
# one having been ended as it stood (the driver ends the Filo it started).
function Scenario([string]$name, [hashtable]$settings, [string]$start, [string]$steps, [string[]]$shapes, [scriptblock]$before = $null,
                  [string]$again = $null) {
    if ($Only -and $name -notin $Only) { return }
    $out.Add("==== $name")
    # A menu or a window that did not come (a menu of a window in the
    # background closes when anything else on the desktop is clicked): the
    # scenario from its start again, three times at most.
    for ($try = 1; $try -le 3; $try++) {
        New-Work
        if ($Other) { Get-ChildItem -LiteralPath $Other -Force | Remove-Item -Recurse -Force }
        if ($before) { & $before }
        # (openAskCount 1: an Enter that finds several items selected -- the archive it was meant for did not come -- asks, and opens nothing.)
        $all = @{ 'ops.confirmDelete' = $false; 'ops.confirmDeleteForever' = $false; 'ops.progressStays' = 0; 'ops.openAskCount' = 1 }
        foreach ($k in $settings.Keys) { $all[$k] = $settings[$k] }
        [IO.File]::WriteAllText((Join-Path $app 'settings.json'), ($all | ConvertTo-Json))
        foreach ($f in 'session.json', 'sessions.json', 'pending.json') { Remove-Item (Join-Path $app $f) -ErrorAction SilentlyContinue }
        Remove-Item (Join-Path $app 'jobs'), (Join-Path $app 'undo') -Recurse -Force -ErrorAction SilentlyContinue
        $began = [datetime]::UtcNow
        if (Drive $name $steps $start) { break }
        "{0,-32} try {1}: {2}" -f $name, $try, ($script:driven -join ' ') | Write-Host
    }
    foreach ($l in $script:driven) { $out.Add($l) }
    if ($again) {
        Drive "$name-again" $again $start | Out-Null
        foreach ($l in $script:driven) { $out.Add($l) }
        $out.Add("-- pending.json is there after the second start: $(Test-Path (Join-Path $app 'pending.json'))")
    }
    foreach ($s in $shapes) {
        $out.Add((Tidy "-- $s"))
        foreach ($l in (Get-Shape $s)) { $out.Add($l) }
    }
    # Whether the source folder itself was written to meanwhile (an item taken out of it and put back shows only here).
    $at = Join-Path $work 'from'
    if (Test-Path $at) { $out.Add("-- <work>\from changed during the run: $([IO.Directory]::GetLastWriteTimeUtc($at) -ge $began)") }
    "{0,-32} done" -f $name | Write-Host
}

$from = Join-Path $work 'from'; $to = Join-Path $work 'to'
$goto = "{path};wait:400;text:$to;{enter};wait:1200"

# <work>\to holding what <work>\from holds already, some of it different: a
# paste of the one into the other finds every name taken.
$fill = {
    Copy-Item -Path (Join-Path $from '*') -Destination $to -Recurse -Force
    [IO.File]::SetAttributes((Join-Path $to 'file 0.txt'), 'Normal')
    [IO.File]::WriteAllText((Join-Path $to 'file 0.txt'), 'what was there, older')
    [IO.File]::SetLastWriteTimeUtc((Join-Path $to 'file 0.txt'), $t0.AddDays(-1))
    [IO.File]::WriteAllText((Join-Path $to 'file 1.bin'), 'what was there, newer')
    [IO.File]::SetLastWriteTimeUtc((Join-Path $to 'file 1.bin'), $t0.AddDays(10))
    [IO.File]::WriteAllText((Join-Path $to 'sub\file 2.JPG'), 'what was there, in a folder')
    [IO.File]::SetLastWriteTimeUtc((Join-Path $to 'sub\file 2.JPG'), $t0.AddDays(-2))
    [IO.File]::WriteAllText((Join-Path $to 'only here.txt'), 'only in the folder pasted into')
    [IO.File]::SetLastWriteTimeUtc((Join-Path $to 'only here.txt'), $t0)
    Set-FolderTimes $to
}

# <work>\from with an archive of itself in it (given.zip, the last of its list),
# and then some of it changed: extracted "here", every name is taken, one by
# an older file, one by a newer, and one item is not there any more.
$zipped = {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $z = Join-Path $work 'given.zip'
    [IO.Compression.ZipFile]::CreateFromDirectory($from, $z)
    Move-Item $z (Join-Path $from 'given.zip')
    [IO.File]::SetLastWriteTimeUtc((Join-Path $from 'given.zip'), $t0.AddDays(2))
    [IO.File]::WriteAllText((Join-Path $from 'file 0.txt'), 'changed after the archive was made, and older')
    [IO.File]::SetLastWriteTimeUtc((Join-Path $from 'file 0.txt'), $t0.AddDays(-1))
    [IO.File]::WriteAllText((Join-Path $from 'file 1.bin'), 'changed after the archive was made, and newer')
    [IO.File]::SetLastWriteTimeUtc((Join-Path $from 'file 1.bin'), $t0.AddDays(10))
    [IO.File]::WriteAllText((Join-Path $from 'sub\file 2.JPG'), 'changed, in a folder')
    [IO.File]::SetLastWriteTimeUtc((Join-Path $from 'sub\file 2.JPG'), $t0.AddDays(-2))
    Remove-Item -LiteralPath (Join-Path $from 'file 2.JPG') -Force
    Remove-Item -LiteralPath (Join-Path $from 'sub\deeper') -Recurse -Force
    Set-FolderTimes $from
}

# The "Name already taken" window: its "do the same for the others" box, then
# one of its buttons. Places in its client area at 100% scale.
$answer = @{ replace = '59,455'; newer = '178,455'; both = '305,455'; skip = '392,455'; cancel = '466,455' }
function Ask([string]$what) { return "win:Name already taken;wait:500;click:38,232;wait:300;click:$($answer[$what]);wait:5000;win:" }
# The context menu of the selected item, and its n-th entry (the keys go to the main window).
# (need:2: the menu is a window of its own. Without it the Enter would open the selected item.)
function Menu([int]$n) { return '{menu};wait:1200;need:2;' + ('{down};' * $n) + 'need:2;{enter}' }
$extractHere = 12; $extractTo = 13
# An archive of the whole folder, made and left selected (its name is offered
# for a change as it appears: Enter takes it as it is).
$zip = '{all};wait:300;{zip};wait:4000;{enter};wait:600'

try {
    New-Work
    $out.Add('==== the tree'); foreach ($l in (Get-Shape $from)) { $out.Add($l) }

    # A folder typed into the path box (lower case, a ".." in it), then worked in: the bridge's own way there.
    $typed = (Join-Path $to '..\FROM').ToLower()
    Scenario 'typed-path-zip' @{} $to "{path};wait:400;text:$typed;{enter};wait:1500;$zip" @($from, $to)

    foreach ($e in @(@('own', @{ 'ops.engine' = 0 }), @('shell', @{ 'ops.engine' = 1 }))) {
        $n = $e[0]; $s = $e[1]
        Scenario "delete-for-good-$n" $s $from "{all};wait:300;{forever};wait:4000" @($from)
        Scenario "recycle-undo-$n" $s $from "{all};wait:300;{del};wait:4000;{undo};wait:5000" @($from)
        Scenario "recycle-undo-redo-$n" $s $from "{all};wait:300;{del};wait:4000;{undo};wait:5000;{redo};wait:4000" @($from)
        Scenario "zip-$n" $s $from $zip @($from)
        Scenario "zip-undo-$n" $s $from "$zip;{undo};wait:4000" @($from)
        Scenario "zip-undo-redo-$n" $s $from "$zip;{undo};wait:4000;{redo};wait:4000" @($from)
        if ($Menus) {
        Scenario "extract-to-$n" $s $from "$zip;$(Menu $extractTo);wait:5000" @($from)
        Scenario "extract-to-undo-$n" $s $from "$zip;$(Menu $extractTo);wait:5000;{undo};wait:4000" @($from)
        # "Extract here" comes through a hidden folder and a move out of it: every name is taken.
        foreach ($a in 'replace', 'newer', 'both', 'skip', 'cancel') {
            Scenario "extract-here-$a-$n" $s $from "{end};wait:300;$(Menu $extractHere);$(Ask $a)" @($from) $zipped
        }
        Scenario "extract-here-replace-undo-$n" $s $from "{end};wait:300;$(Menu $extractHere);$(Ask 'replace');{undo};wait:5000" @($from) $zipped
        # Ended while it asks, its hidden folder left behind: the next start takes it away.
        Scenario "extract-killed-$n" $s $from "{end};wait:300;$(Menu $extractHere);wait:3000" @($from) $zipped 'wait:4000'
        }

        if ($Clipboard) {
            Scenario "copy-$n" $s $from "{all};wait:300;{copy};wait:500;$goto;{paste};wait:4000" @($from, $to)
            Scenario "move-$n" $s $from "{all};wait:300;{cut};wait:500;$goto;{paste};wait:4000" @($from, $to)
            Scenario "copy-undo-$n" $s $from "{all};wait:300;{copy};wait:500;$goto;{paste};wait:4000;{undo};wait:4000" @($from, $to)
            Scenario "copy-undo-redo-$n" $s $from "{all};wait:300;{copy};wait:500;$goto;{paste};wait:4000;{undo};wait:4000;{redo};wait:4000" @($from, $to)
            Scenario "move-undo-$n" $s $from "{all};wait:300;{cut};wait:500;$goto;{paste};wait:4000;{undo};wait:4000" @($from, $to)
            foreach ($a in 'replace', 'newer', 'both', 'skip', 'cancel') {
                Scenario "copy-clash-$a-$n" $s $from "{all};wait:300;{copy};wait:500;$goto;{paste};$(Ask $a)" @($to) $fill
            }
            Scenario "move-clash-replace-$n" $s $from "{all};wait:300;{cut};wait:500;$goto;{paste};$(Ask 'replace')" @($from, $to) $fill
            Scenario "move-clash-skip-$n" $s $from "{all};wait:300;{cut};wait:500;$goto;{paste};$(Ask 'skip')" @($from, $to) $fill
            if ($Other) {
                $far = "{path};wait:400;text:$Other;{enter};wait:1200"
                Scenario "copy-far-$n" $s $from "{all};wait:300;{copy};wait:500;$far;{paste};wait:5000" @($from, $Other)
                Scenario "move-far-$n" $s $from "{all};wait:300;{cut};wait:500;$far;{paste};wait:6000" @($from, $Other)
                Scenario "move-far-undo-$n" $s $from "{all};wait:300;{cut};wait:500;$far;{paste};wait:6000;{undo};wait:6000" @($from, $Other)
            }
        }
    }
} finally {
    if ($Clipboard) { if ($clipText) { [Windows.Forms.Clipboard]::SetText($clipText) } else { [Windows.Forms.Clipboard]::Clear() } }
    if ($Other -and (Test-Path $Other)) { Remove-Item -LiteralPath $Other -Recurse -Force -ErrorAction SilentlyContinue }
    # Out of the Recycle Bin: what was deleted from the scratch folders, and nothing else.
    try {
        $bin = (New-Object -ComObject Shell.Application).NameSpace(10)
        $gone = 0
        foreach ($i in @($bin.Items())) {
            $was = [string]$i.ExtendedProperty('System.Recycle.DeletedFrom')
            if (-not $was) { continue }
            if (-not ($was.StartsWith($Root, 'OrdinalIgnoreCase') -or ($Other -and $was.StartsWith($Other, 'OrdinalIgnoreCase')))) { continue }
            $r = [string]$i.Path
            $leaf = Split-Path $r -Leaf
            if ($leaf -notmatch '^\$R') { continue }
            $info = Join-Path (Split-Path $r -Parent) ('$I' + $leaf.Substring(2))
            Remove-Item -LiteralPath $r -Recurse -Force -ErrorAction SilentlyContinue
            Remove-Item -LiteralPath $info -Force -ErrorAction SilentlyContinue
            $gone++
        }
        "taken out of the Recycle Bin again: $gone test items" | Write-Host
    } catch { "the Recycle Bin was not cleaned of the test items: $($_.Exception.Message)" | Write-Host }
}
[IO.File]::WriteAllLines($Report, $out)
"{0} lines -> {1}" -f $out.Count, $Report

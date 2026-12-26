# Runs Filo's copy engine (fastops_test.exe, built by build.ps1) over a tree of
# its own making and writes down what came of it: for every scenario what the
# engine answered and the tree it left (each item's size, attributes, time and
# content). Two runs of the same engine give the same report; a change to the
# engine that was meant to change nothing gives the same report too.
#
#   pwsh tools\fastops-test\run.ps1 -Report before.txt [-Exe <fastops_test.exe>] [-Root <scratch>] [-Other <folder on another volume>]
#   ... change the engine, build.ps1 again ...
#   pwsh tools\fastops-test\run.ps1 -Report after.txt
#   Compare-Object (Get-Content before.txt) (Get-Content after.txt)
#
# -Other: a folder on another volume, for the move that is a copy and a delete
# (left out without it).
param(
    [Parameter(Mandatory)][string]$Report,
    [string]$Exe = (Join-Path $env:TEMP 'filo-fastops-test\fastops_test.exe'),
    [string]$Root = (Join-Path $env:TEMP 'filo-fastops-run'),
    [string]$Other
)
$ErrorActionPreference = 'Stop'
if (Test-Path $Root) { Remove-Item -LiteralPath "\\?\$Root" -Recurse -Force }
New-Item -ItemType Directory -Force -Path $Root | Out-Null
$Root = (Resolve-Path $Root).Path
$jobs = Join-Path $Root 'jobs'
New-Item -ItemType Directory -Force -Path $jobs | Out-Null
if ($Other) {
    if (Test-Path $Other) { Remove-Item -LiteralPath $Other -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $Other | Out-Null
    $Other = (Resolve-Path $Other).Path
}
$out = [Collections.Generic.List[string]]::new()

# ---- the tree --------------------------------------------------------------------
function New-Tree([string]$at) {
    $rng = [Random]::new(4242)
    $buf = [byte[]]::new(1MB); $rng.NextBytes($buf)
    $t0  = [datetime]::new(2020, 3, 4, 5, 6, 7, [DateTimeKind]::Utc)
    $n = 0
    foreach ($d in 'a', 'a\b', 'a\b\c', 'd', 'd\e f', "d\$([char]0xE7)$([char]0xE3)o", 'empty', 'g\h\i\j') {
        $dir = Join-Path $at $d
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        if ($d -eq 'empty') { continue }
        for ($f = 0; $f -lt 30; $f++) {
            $size = @(0, 1, 100, 4096, 65536, 300000)[$rng.Next(0, 6)]
            $p = Join-Path $dir ("file $f.{0}" -f @('txt', 'bin', 'JPG')[$f % 3])
            $s = [IO.File]::Create($p); $s.Write($buf, $rng.Next(0, $buf.Length - $size), $size); $s.Dispose()
            [IO.File]::SetLastWriteTimeUtc($p, $t0.AddMinutes($n)); [IO.File]::SetCreationTimeUtc($p, $t0.AddDays(-1).AddMinutes($n))
            if ($f % 11 -eq 3) { [IO.File]::SetAttributes($p, 'ReadOnly') }
            if ($f % 13 -eq 5) { [IO.File]::SetAttributes($p, 'Hidden') }
            $n++
        }
    }
    # Large ones: the restartable copy starts at 2 GB, too much for a test; 24 MB goes through the same threads.
    foreach ($b in 0, 1) {
        $p = Join-Path $at "a\big $b.dat"
        $s = [IO.File]::Create($p); for ($k = 0; $k -lt 24; $k++) { $s.Write($buf, 0, $buf.Length) }; $s.Dispose()
        [IO.File]::SetLastWriteTimeUtc($p, $t0.AddHours(99 + $b))
    }
    # A path past MAX_PATH.
    $deep = "\\?\" + (Join-Path $at ('deep\' + (('x' * 60 + '\') * 5)))
    [IO.Directory]::CreateDirectory($deep) | Out-Null
    [IO.File]::WriteAllText($deep + 'far.txt', 'far away')
    [IO.File]::SetLastWriteTimeUtc($deep + 'far.txt', $t0)
}

# Every item under `at`: its path from there, size, attributes, time written and content.
function Get-Shape([string]$at) {
    if (-not (Test-Path -LiteralPath $at)) { return @('  (not there)') }
    $long = "\\?\$at"
    $sha  = [Security.Cryptography.SHA256]::Create()
    $rows = foreach ($e in [IO.Directory]::EnumerateFileSystemEntries($long, '*', 'AllDirectories')) {
        $rel = $e.Substring($long.Length + 1)
        $a   = [IO.File]::GetAttributes($e)
        if ($a -band [IO.FileAttributes]::Directory) { "  {0}\  [{1}]" -f $rel, ($a -band (-bnot [int][IO.FileAttributes]::NotContentIndexed)) }
        else {
            $s = [IO.File]::OpenRead($e); $h = [BitConverter]::ToString($sha.ComputeHash($s), 0, 6); $len = $s.Length; $s.Dispose()
            "  {0}  {1}  [{2}]  {3:yyyy-MM-dd HH:mm:ss}  {4}" -f $rel, $len, ($a -band (-bnot [int][IO.FileAttributes]::NotContentIndexed)),
                [IO.File]::GetLastWriteTimeUtc($e), $h
        }
    }
    if (-not $rows) { return @('  (empty)') }
    return @($rows | Sort-Object { $_ } -Culture ([cultureinfo]::InvariantCulture))
}

function Step([string]$title, [string[]]$arguments, [string[]]$shapes) {
    $out.Add("==== $title")
    $said = & $Exe $jobs @arguments 2>$null
    foreach ($l in $said) { $out.Add(('  > ' + $l).Replace($Root, '<root>').Replace($(if ($Other) { $Other } else { '<<none>>' }), '<other>')) }
    foreach ($s in $shapes) {
        $out.Add("-- " + $s.Replace($Root, '<root>').Replace($(if ($Other) { $Other } else { '<<none>>' }), '<other>'))
        foreach ($l in (Get-Shape $s)) { $out.Add($l) }
    }
    $left = @(Get-ChildItem $jobs -File -ErrorAction SilentlyContinue).Count
    $out.Add("-- journals left: $left")
}

$src = Join-Path $Root 'src'
New-Tree $src
$out.Add('==== the tree'); foreach ($l in (Get-Shape $src)) { $out.Add($l) }

Step 'copy, quick check'  @('copy', $src, (Join-Path $Root 'copy1'), 'verify', '1') @((Join-Path $Root 'copy1'))
Step 'copy, full check'   @('copy', $src, (Join-Path $Root 'copy2'), 'verify', '2') @((Join-Path $Root 'copy2'))
Step 'copy, no check'     @('copy', $src, (Join-Path $Root 'copy3'), 'verify', '0') @((Join-Path $Root 'copy3'))

# One file over another, replaced; and the same without leave to replace.
$one = Join-Path $Root 'one'; New-Item -ItemType Directory -Force -Path $one | Out-Null
[IO.File]::WriteAllText((Join-Path $one 'there.txt'), 'what was there')
Step 'a file replaced' @('copy', (Join-Path $src 'a\file 4.bin'), (Join-Path $one 'there.txt'), 'replace') @($one)
[IO.File]::WriteAllText((Join-Path $one 'kept.txt'), 'to be kept')
[IO.File]::SetLastWriteTimeUtc((Join-Path $one 'kept.txt'), [datetime]::new(2021, 1, 2, 3, 4, 5, [DateTimeKind]::Utc))   # (the same in every run)
Step 'a file in the way, not replaced' @('copy', (Join-Path $src 'a\file 4.bin'), (Join-Path $one 'kept.txt')) @($one)
Step 'a source that is not there' @('copy', (Join-Path $src 'nothing here'), (Join-Path $one 'x')) @($one)

# A move within the volume (a rename), and to another volume (a copy, then the originals deleted).
Step 'move, same volume' @('move', (Join-Path $Root 'copy1'), (Join-Path $Root 'moved1')) @((Join-Path $Root 'copy1'), (Join-Path $Root 'moved1'))
if ($Other) {
    Step 'move, another volume' @('move', (Join-Path $Root 'copy2'), (Join-Path $Other 'moved2'), 'verify', '2') `
        @((Join-Path $Root 'copy2'), (Join-Path $Other 'moved2'))
    Step 'copy back from the other volume' @('copy', (Join-Path $Other 'moved2'), (Join-Path $Root 'back2')) @((Join-Path $Root 'back2'))
}

# A copy cut off part way (as Filo ending), then carried on; and one cut off, then given up.
Step 'cut off after 30 MB' @('cut', $src, (Join-Path $Root 'cut1'), '30000000') @()
Step 'carried on' @('resume') @((Join-Path $Root 'cut1'))
Step 'cut off again' @('cut', $src, (Join-Path $Root 'cut2'), '30000000') @()
$out.Add('==== given up')
$said = & $Exe $jobs 'forget' 2>$null
foreach ($l in $said) { $out.Add('  > ' + $l) }
$parts = @(Get-ChildItem (Join-Path $Root 'cut2') -Recurse -Force -Filter '*.filopart' -ErrorAction SilentlyContinue).Count
$out.Add("-- part files left: $parts; journals left: $(@(Get-ChildItem $jobs -File).Count)")

# Links: a tree with a junction in it and a junction by itself are not this engine's to copy
# (left whole, for the shell's); deleting such a tree takes the junction, never what it names.
$lt = Join-Path $Root 'linktree'
New-Item -ItemType Directory -Force -Path (Join-Path $lt 'sub') | Out-Null
[IO.File]::WriteAllText((Join-Path $lt 'sub\plain.txt'), 'plain')
[IO.File]::SetLastWriteTimeUtc((Join-Path $lt 'sub\plain.txt'), [datetime]::new(2021, 1, 2, 3, 4, 5, [DateTimeKind]::Utc))
New-Item -ItemType Junction -Path (Join-Path $lt 'sub\j') -Target (Join-Path $src 'd') | Out-Null
function Count-Under([string]$at) { if (Test-Path -LiteralPath $at) { @([IO.Directory]::EnumerateFiles($at, '*', 'AllDirectories')).Count } else { -1 } }
Step 'copy a tree with a junction in it' @('copy', $lt, (Join-Path $Root 'linkcopy')) @()
$out.Add("-- the copy is there: $(Test-Path (Join-Path $Root 'linkcopy'))")
Step 'copy a junction itself' @('copy', (Join-Path $lt 'sub\j'), (Join-Path $Root 'jcopy')) @()
$out.Add("-- the copy is there: $(Test-Path (Join-Path $Root 'jcopy'))")
Step 'delete a tree with a junction in it' @('delete', $lt) @()
$out.Add("-- the tree is there: $(Test-Path $lt); files under what the junction named: $(Count-Under (Join-Path $src 'd'))")

# Deleting for good: a tree with read-only and hidden files in it, a single file, and what is not there.
Step 'delete a tree' @('delete', (Join-Path $Root 'copy3')) @((Join-Path $Root 'copy3'))
Step 'delete a file and a missing one' @('delete', (Join-Path $Root 'moved1\a\file 3.txt'), (Join-Path $Root 'moved1\no such')) `
    @((Join-Path $Root 'moved1\a'))

[IO.File]::WriteAllLines($Report, $out)
"{0} lines -> {1}" -f $out.Count, $Report

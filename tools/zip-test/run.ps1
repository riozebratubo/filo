# Runs Filo's zip engine (zip_test.exe, built by build.ps1) over a tree and a
# few archives of its own making and writes down what came of it: for every
# scenario what the engine answered, the archive it made (its bytes' hash and
# its entries) or the tree it extracted (each item's size, attributes, time and
# content). Two runs of the same engine give the same report; a change to the
# engine that was meant to change nothing gives the same report too.
#
#   pwsh tools\zip-test\run.ps1 -Report before.txt [-Exe <zip_test.exe>] [-Root <scratch>]
#   ... change the engine, build.ps1 again ...
#   pwsh tools\zip-test\run.ps1 -Report after.txt
#   Compare-Object (Get-Content before.txt) (Get-Content after.txt)
param(
    [Parameter(Mandatory)][string]$Report,
    [string]$Exe = (Join-Path $env:TEMP 'filo-zip-test\zip_test.exe'),
    [string]$Root = (Join-Path $env:TEMP 'filo-zip-run')
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
[Text.Encoding]::RegisterProvider([Text.CodePagesEncodingProvider]::Instance)
if (Test-Path $Root) { Remove-Item -LiteralPath "\\?\$Root" -Recurse -Force }
New-Item -ItemType Directory -Force -Path $Root | Out-Null
$Root = (Resolve-Path $Root).Path
$out = [Collections.Generic.List[string]]::new()
$t0  = [datetime]::new(2020, 3, 4, 5, 6, 8, [DateTimeKind]::Utc)   # (an even second: a zip keeps two-second steps)

# ---- the tree --------------------------------------------------------------------
function New-Tree([string]$at) {
    $rng = [Random]::new(4242)
    $buf = [byte[]]::new(1MB); $rng.NextBytes($buf)
    # Text that deflates, beside the noise that does not.
    $text = [Text.Encoding]::UTF8.GetBytes((1..40000 | ForEach-Object { "line $_ of a file that says much the same on every line" }) -join "`n")
    $n = 0
    foreach ($d in 'a', 'a\b', 'a\b\c', 'd', 'd\e f', "d\$([char]0xE7)$([char]0xE3)o", 'empty', 'g\h\i\j') {
        $dir = Join-Path $at $d
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        if ($d -eq 'empty') { continue }
        for ($f = 0; $f -lt 30; $f++) {
            $size = @(0, 1, 100, 4096, 65536, 300000)[$rng.Next(0, 6)]
            $p = Join-Path $dir ("file $f.{0}" -f @('txt', 'bin', 'JPG')[$f % 3])
            $from = if ($f % 3 -eq 0) { $text } else { $buf }
            $s = [IO.File]::Create($p); $s.Write($from, $rng.Next(0, $from.Length - $size), $size); $s.Dispose()
            [IO.File]::SetLastWriteTimeUtc($p, $t0.AddMinutes($n))
            if ($f % 11 -eq 3) { [IO.File]::SetAttributes($p, 'ReadOnly') }
            if ($f % 13 -eq 5) { [IO.File]::SetAttributes($p, 'Hidden') }
            $n++
        }
    }
    # Past what is deflated ahead (32 MB): streamed by the writer. One of text, one of noise.
    $p = Join-Path $at 'a\big text.log'
    $s = [IO.File]::Create($p); for ($k = 0; $k -lt 20; $k++) { $s.Write($text, 0, $text.Length) }; $s.Dispose()
    [IO.File]::SetLastWriteTimeUtc($p, $t0.AddHours(99))
    $p = Join-Path $at 'a\big noise.dat'
    $s = [IO.File]::Create($p); for ($k = 0; $k -lt 40; $k++) { $s.Write($buf, 0, $buf.Length) }; $s.Dispose()
    [IO.File]::SetLastWriteTimeUtc($p, $t0.AddHours(100))
    # A path past MAX_PATH.
    $deep = "\\?\" + (Join-Path $at ('deep\' + (('x' * 60 + '\') * 5)))
    [IO.Directory]::CreateDirectory($deep) | Out-Null
    [IO.File]::WriteAllText($deep + 'far.txt', 'far away')
    [IO.File]::SetLastWriteTimeUtc($deep + 'far.txt', $t0)
    Set-FolderTimes $at
}

# Every folder's date the same in every run (an archive keeps each folder's).
function Set-FolderTimes([string]$at) {
    $long = "\\?\$at"
    foreach ($d in @([IO.Directory]::EnumerateDirectories($long, '*', 'AllDirectories')) + $long) {
        [IO.Directory]::SetLastWriteTimeUtc($d, $t0.AddDays(1))
    }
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

# An archive as it is on the disk: its size and bytes, then its entries in their order.
function Get-Zip([string]$zip) {
    if (-not (Test-Path -LiteralPath $zip)) { return @('  (not there)') }
    $sha = [Security.Cryptography.SHA256]::Create()
    $s = [IO.File]::OpenRead($zip); $h = [BitConverter]::ToString($sha.ComputeHash($s), 0, 8); $len = $s.Length
    $rows = @("  {0} bytes  {1}" -f $len, $h)
    $s.Position = 0
    try {
        $z = [IO.Compression.ZipArchive]::new($s, 'Read')
        foreach ($e in $z.Entries) {
            $rows += "  {0}  {1} -> {2}  {3:yyyy-MM-dd HH:mm:ss}  crc {4:x8}" -f $e.FullName, $e.Length, $e.CompressedLength,
                $e.LastWriteTime.UtcDateTime, $e.Crc32
        }
        $z.Dispose()
    } catch { $rows += "  (not read: $($_.Exception.Message))" }
    $s.Dispose()
    return $rows
}

function Tidy([string]$l) { return $l.Replace($Root, '<root>') }

# One run of the engine: what it said, then the archives and trees named.
function Step([string]$title, [string[]]$arguments, [string[]]$zips = @(), [string[]]$shapes = @()) {
    $out.Add("==== $title")
    $said = & $Exe @arguments 2>$null
    foreach ($l in $said) { $out.Add((Tidy ('  > ' + $l))) }
    foreach ($z in $zips) { $out.Add((Tidy "-- archive $z")); foreach ($l in (Get-Zip $z)) { $out.Add($l) } }
    foreach ($s in $shapes) { $out.Add((Tidy "-- $s")); foreach ($l in (Get-Shape $s)) { $out.Add($l) } }
}

# An archive made here, entry by entry: names the engine would never write itself.
# Each entry: a name, and its text ($null: a folder's entry).
function New-Zip([string]$zip, [object[]]$entries, [Text.Encoding]$names = $null, [switch]$Stored) {
    $s = [IO.File]::Create($zip)
    $z = if ($names) { [IO.Compression.ZipArchive]::new($s, 'Create', $false, $names) } else { [IO.Compression.ZipArchive]::new($s, 'Create') }
    $k = 0
    foreach ($e in $entries) {
        $level = if ($Stored) { [IO.Compression.CompressionLevel]::NoCompression } else { [IO.Compression.CompressionLevel]::Optimal }
        $entry = $z.CreateEntry($e[0], $level)
        $entry.LastWriteTime = [DateTimeOffset]::new(2019, 5, 6, 7, 8, 10, [TimeSpan]::Zero).AddMinutes($k++)
        if ($null -ne $e[1]) { $w = $entry.Open(); $b = [Text.Encoding]::UTF8.GetBytes([string]$e[1]); $w.Write($b, 0, $b.Length); $w.Dispose() }
    }
    $z.Dispose(); $s.Dispose()
}

$src = Join-Path $Root 'src'
New-Tree $src
$out.Add('==== the tree'); foreach ($l in (Get-Shape $src)) { $out.Add($l) }

# ---- making archives ---------------------------------------------------------------
$z1 = Join-Path $Root 'normal.zip'
Step 'compress the tree, normal'            @('compress', $z1, $src) @($z1)
$z0 = Join-Path $Root 'fast.zip'
Step 'compress the tree, fast, one thread'  @('compress', $z0, $src, 'level', '0', 'threads', '1') @($z0)
$z2 = Join-Path $Root 'best.zip'
Step 'compress the tree, best'              @('compress', $z2, $src, 'level', '2') @($z2)
Step 'an archive of that name is there'     @('compress', $z1, (Join-Path $src 'd')) @($z1)

# Several sources: files and folders, two of one name, one that is not there.
$zs = Join-Path $Root 'several.zip'
Step 'several sources, two of one name, one missing' `
    @('compress', $zs, (Join-Path $src 'a\file 0.txt'), (Join-Path $src 'd\file 0.txt'), (Join-Path $src 'a\b\file 0.txt'),
      (Join-Path $src 'empty'), (Join-Path $src 'd\e f'), (Join-Path $src 'a\b\c'), (Join-Path $src 'no such thing'),
      (Join-Path $src 'a\file 2.JPG')) @($zs)
$zm = Join-Path $Root 'strict.zip'
Step 'a missing source, nowhere to list it' @('compress', $zm, (Join-Path $src 'a\file 0.txt'), (Join-Path $src 'no such thing'), 'strict') @($zm)
Step 'nothing to compress' @('compress', $zm, (Join-Path $src 'no such thing')) @($zm)

# A file another program holds: left out and listed, or the end of it.
$held = Join-Path $Root 'held'
New-Item -ItemType Directory -Force -Path $held | Out-Null
foreach ($n in 'one.txt', 'two.txt', 'three.txt') {
    [IO.File]::WriteAllText((Join-Path $held $n), "the text of $n " * 2000)
    [IO.File]::SetLastWriteTimeUtc((Join-Path $held $n), $t0)
}
# (Past 32 MB: the writer reads it itself, not a worker.)
$s = [IO.File]::Create((Join-Path $held 'zz big.bin')); $s.SetLength(33MB); $s.Dispose()
[IO.File]::SetLastWriteTimeUtc((Join-Path $held 'zz big.bin'), $t0)
Set-FolderTimes $held
$lock1 = [IO.File]::Open((Join-Path $held 'two.txt'), 'Open', 'ReadWrite', 'None')
$lock2 = [IO.File]::Open((Join-Path $held 'zz big.bin'), 'Open', 'ReadWrite', 'None')
$zh = Join-Path $Root 'held.zip'
Step 'two files held by another program' @('compress', $zh, $held) @($zh)
$zh2 = Join-Path $Root 'held-strict.zip'
Step 'the same, nowhere to list them' @('compress', $zh2, $held, 'strict') @($zh2)
$lock1.Dispose(); $lock2.Dispose()

# Links: a junction is kept as an empty folder, never gone into; a link to a file is read through.
$lt = Join-Path $Root 'linktree'
New-Item -ItemType Directory -Force -Path (Join-Path $lt 'sub') | Out-Null
[IO.File]::WriteAllText((Join-Path $lt 'sub\plain.txt'), 'plain')
[IO.File]::SetLastWriteTimeUtc((Join-Path $lt 'sub\plain.txt'), $t0)
New-Item -ItemType Junction -Path (Join-Path $lt 'sub\j') -Target (Join-Path $src 'd') | Out-Null
$linked = $true
try { New-Item -ItemType SymbolicLink -Path (Join-Path $lt 'to file.txt') -Target (Join-Path $src 'a\file 3.txt') -ErrorAction Stop | Out-Null }
catch { $linked = $false }
try { New-Item -ItemType SymbolicLink -Path (Join-Path $lt 'to nothing.txt') -Target (Join-Path $src 'not there.txt') -ErrorAction Stop | Out-Null }
catch { $linked = $false }
[IO.Directory]::SetLastWriteTimeUtc((Join-Path $lt 'sub\j'), $t0.AddDays(1))
Set-FolderTimes (Join-Path $lt 'sub'); [IO.Directory]::SetLastWriteTimeUtc($lt, $t0.AddDays(1))
$zl = Join-Path $Root 'links.zip'
Step "a tree with a junction and links to files in it (links made: $linked)" @('compress', $zl, $lt) @($zl)

Step 'cancelled from the start' @('compress', (Join-Path $Root 'cancel.zip'), $src, 'cancel', '0') @((Join-Path $Root 'cancel.zip'))
Step 'cancelled part way'       @('compress', (Join-Path $Root 'cancel.zip'), $src, 'cancel', '40') @((Join-Path $Root 'cancel.zip'))

# ---- opening them --------------------------------------------------------------------
Step 'extract the normal one'             @('extract', $z1, (Join-Path $Root 'x1')) @() @((Join-Path $Root 'x1'))
Step 'extract the fast one, one thread'   @('extract', $z0, (Join-Path $Root 'x0'), 'threads', '1') @() @((Join-Path $Root 'x0'))
Step 'extract the best one, top stripped' @('extract', $z2, (Join-Path $Root 'x2\new\folders'), 'strip') @() @((Join-Path $Root 'x2'))
Step 'extract over what is there'         @('extract', $z1, (Join-Path $Root 'x1')) @() @((Join-Path $Root 'x1\src\d'))
Step 'extract several'                    @('extract', $zs, (Join-Path $Root 'xs')) @() @((Join-Path $Root 'xs'))
Step 'extract what was made around held files' @('extract', $zh, (Join-Path $Root 'xh')) @() @((Join-Path $Root 'xh'))
Step 'extract the links' @('extract', $zl, (Join-Path $Root 'xl')) @() @((Join-Path $Root 'xl'))
foreach ($z in $z1, $zs, $zl) { Step "one top folder? $(Split-Path $z -Leaf)" @('top', $z) }
Step 'cancelled part way, one thread' @('extract', $z0, (Join-Path $Root 'xc'), 'threads', '1', 'cancel', '300') @() @((Join-Path $Root 'xc'))
Step 'cancelled from the start'       @('extract', $z0, (Join-Path $Root 'xc0'), 'cancel', '0') @() @((Join-Path $Root 'xc0'))

# Names that would leave the folder, that Windows refuses, or that are one name twice.
$zu = Join-Path $Root 'unsafe.zip'
New-Zip $zu @(
    @('../evil.txt', 'out one'), @('sub/../../evil2.txt', 'out two'), @(' .. /evil3.txt', 'out three'), @('C:/abs.txt', 'a drive'),
    @('/rooted.txt', 'rooted'), @('CON.txt', 'a device'), @('aux', 'another'), @('dir/NUL/in.txt', 'under one'),
    @('a:b.txt', 'colon'), @('a_b.txt', 'underline'), @('q?*<>|".txt', 'refused letters'), @('name. /inner.txt', 'dots and spaces'),
    @('trail.txt.', 'a dot at the end'), @('./dot/./x.txt', 'dots between'), @('docs', 'a file named docs'), @('Docs/x.txt', 'in Docs'),
    @('Docs/', $null), @('dup.txt', 'the first'), @('DUP.TXT', 'the second'), @('dup.TXT', 'the third'), @('back\slash.txt', 'backslash'),
    @("ctl$([char]1)x.txt", 'a control letter'), @('later/', $null), @('later', 'a file after its folder'), @('...', 'only dots'))
$xu = Join-Path $Root 'xu\inner'
Step 'names that are not safe' @('extract', $zu, $xu) @($zu) @((Join-Path $Root 'xu'))
Step 'one top folder? unsafe.zip' @('top', $zu)

# One folder at the top, spelled two ways; and extracted where a file has its name.
$zt = Join-Path $Root 'top.zip'
New-Zip $zt @(@('top/', $null), @('top/a.txt', 'a'), @('top/sub/b.txt', 'b'), @('TOP/c.txt', 'c'), @('top/sub/', $null))
Step 'one top folder? top.zip' @('top', $zt)
Step 'a top folder, kept'     @('extract', $zt, (Join-Path $Root 'xt1')) @() @((Join-Path $Root 'xt1'))
Step 'a top folder, stripped' @('extract', $zt, (Join-Path $Root 'xt2'), 'strip') @() @((Join-Path $Root 'xt2'))
New-Item -ItemType Directory -Force -Path (Join-Path $Root 'xt3') | Out-Null
[IO.File]::WriteAllText((Join-Path $Root 'xt3\top'), 'a file where the folder would go')
[IO.File]::SetLastWriteTimeUtc((Join-Path $Root 'xt3\top'), $t0)
New-Item -ItemType Directory -Force -Path (Join-Path $Root 'xt3\sub') | Out-Null
Step 'a file there has the folder''s name' @('extract', $zt, (Join-Path $Root 'xt3')) @() @((Join-Path $Root 'xt3'))
$ze = Join-Path $Root 'empty.zip'
New-Zip $ze @()
Step 'one top folder? empty.zip' @('top', $ze)
Step 'an archive with nothing in it' @('extract', $ze, (Join-Path $Root 'xe')) @() @((Join-Path $Root 'xe'))

# Names in an old code page, read by this computer's and by 437.
$zo = Join-Path $Root 'oem.zip'
$name = "a$([char]0xE7)$([char]0xE3)o $([char]0xE9)t$([char]0xE9).txt"
New-Zip $zo @(, @($name, 'old names')) ([Text.Encoding]::GetEncoding(850))
Step 'old names, this computer''s page' @('extract', $zo, (Join-Path $Root 'xo1')) @() @((Join-Path $Root 'xo1'))
Step 'old names, page 437'              @('extract', $zo, (Join-Path $Root 'xo2'), '437') @() @((Join-Path $Root 'xo2'))

# Damaged: one entry's bytes changed (its check fails), and an archive cut short.
$zd = Join-Path $Root 'damaged.zip'
New-Zip $zd @(@('good one.txt', 'all well here'), @('bad.txt', 'THESE BYTES WILL BE CHANGED'), @('good two.txt', 'and here')) -Stored
$bytes = [IO.File]::ReadAllBytes($zd)
$at = -1
$mark = [Text.Encoding]::ASCII.GetBytes('THESE BYTES')
for ($i = 0; $i -lt $bytes.Length - $mark.Length -and $at -lt 0; $i++) {
    $hit = $true
    for ($j = 0; $j -lt $mark.Length; $j++) { if ($bytes[$i + $j] -ne $mark[$j]) { $hit = $false; break } }
    if ($hit) { $at = $i }
}
$bytes[$at] = 0x58; [IO.File]::WriteAllBytes($zd, $bytes)
Step 'a damaged entry'                        @('extract', $zd, (Join-Path $Root 'xd1'), 'threads', '1') @() @((Join-Path $Root 'xd1'))
Step 'a damaged entry, nowhere to list it'    @('extract', $zd, (Join-Path $Root 'xd2'), 'threads', '1', 'strict') @() @((Join-Path $Root 'xd2'))
$zc = Join-Path $Root 'cut.zip'
$all = [IO.File]::ReadAllBytes($z0); [IO.File]::WriteAllBytes($zc, $all[0..([int]($all.Length / 2))])
Step 'an archive cut short'      @('extract', $zc, (Join-Path $Root 'xcut')) @() @((Join-Path $Root 'xcut'))
Step 'one top folder? cut.zip'   @('top', $zc)
Step 'an archive that is not there' @('extract', (Join-Path $Root 'none.zip'), (Join-Path $Root 'xnone')) @() @((Join-Path $Root 'xnone'))
[IO.File]::WriteAllText((Join-Path $Root 'text.zip'), 'this is not an archive at all, only some text of a fair length to read')
Step 'a file that is no archive' @('extract', (Join-Path $Root 'text.zip'), (Join-Path $Root 'xtext')) @() @((Join-Path $Root 'xtext'))

# A file in the way that cannot be written over (read-only), and a folder where a file goes.
$xr = Join-Path $Root 'xr'
New-Item -ItemType Directory -Force -Path (Join-Path $xr 'top\sub\b.txt') | Out-Null
[IO.File]::WriteAllText((Join-Path $xr 'top\a.txt'), 'read-only, in the way')
[IO.File]::SetLastWriteTimeUtc((Join-Path $xr 'top\a.txt'), $t0)
[IO.File]::SetAttributes((Join-Path $xr 'top\a.txt'), 'ReadOnly')
Step 'entries that cannot be written'                    @('extract', $zt, $xr, 'threads', '1') @() @($xr)
Step 'entries that cannot be written, nowhere to list'   @('extract', $zt, $xr, 'threads', '1', 'strict') @() @($xr)

[IO.File]::WriteAllLines($Report, $out)
"{0} lines -> {1}" -f $out.Count, $Report

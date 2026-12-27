# The parts of a pass "by hand" over Filo's features that a script can do after
# all: things neither run.ps1 (jobs) nor the look scripts (a window's picture)
# reach, each done under two builds and their pictures compared dot for dot.
#
#   shortcut   a shortcut to a folder, opened (Enter on it): the folder it leads to
#   shares     \\localhost typed into the path box: the computer's shares listed
#   bin        the Recycle Bin's window following a delete made by another
#              program while it is open (the shell's own delete, as Explorer's)
#   drive      a drive letter that comes and goes while Filo runs (subst): the drives' tiles
#   phone      -Phone "<name>": the phone or camera of that name, opened by a typed path
#   from-explorer   files copied as Explorer copies them (the clipboard), pasted in Filo
#   to-explorer     files copied and cut in Filo: what another program finds on the clipboard
#
# from-explorer and to-explorer TAKE THE CLIPBOARD; bin puts one test file into
# the Recycle Bin and takes it out again; drive uses the letter -Letter (Y) for
# a few seconds. (Not here: Windows' own context menu -- it only opens for a
# window that has the keyboard, which a script that posts keys never gives it.)
#
#   pwsh tools\jobs-drive\hand-pass.ps1 -Before old\filo.exe -After new\filo.exe [-Only shortcut,shares]
#       [-Phone "Pixel 8"] [-Letter Y] [-Root <scratch>]
#
# Says for each whether the two builds' pictures (or what was found) are the
# same. The pictures stay in <Root>: look at one of a pair too -- two builds
# can be wrong the same way.
param(
    [Parameter(Mandatory)][string]$Before,
    [Parameter(Mandatory)][string]$After,
    [string[]]$Only,
    [string]$Phone,
    [string]$Letter = 'Y',
    [string]$Root = (Join-Path $env:TEMP 'filo-hand-pass')
)
$ErrorActionPreference = 'Stop'
if ($Only) { $Only = $Only | ForEach-Object { $_ -split ',' } }
$driver = Join-Path $PSScriptRoot 'drive.py'
if (Test-Path $Root) { Remove-Item -LiteralPath $Root -Recurse -Force }
$tree = Join-Path $Root 'tree'
New-Item -ItemType Directory -Force -Path $tree | Out-Null
$Root = (Resolve-Path $Root).Path; $tree = Join-Path $Root 'tree'
$t0 = [datetime]::new(2020, 7, 4, 15, 6, 8, [DateTimeKind]::Utc)

function New-Tree {
    if (Test-Path $tree) { Remove-Item -LiteralPath $tree -Recurse -Force }
    New-Item -ItemType Directory -Force -Path (Join-Path $tree 'target'), (Join-Path $tree 'into') | Out-Null
    $n = 0
    foreach ($f in 'target\inside one.txt', 'target\inside two.bin', 'a file.txt', 'b file.bin') {
        $p = Join-Path $tree $f
        [IO.File]::WriteAllText($p, "content of $f")
        [IO.File]::SetLastWriteTimeUtc($p, $t0.AddDays($n++))
    }
    $sh = New-Object -ComObject WScript.Shell
    $l = $sh.CreateShortcut((Join-Path $tree 'zzz to the folder.lnk')); $l.TargetPath = (Join-Path $tree 'target'); $l.Save()
    [IO.File]::SetLastWriteTimeUtc((Join-Path $tree 'zzz to the folder.lnk'), $t0)
    foreach ($d in 'target', 'into', '.') { [IO.Directory]::SetLastWriteTimeUtc((Join-Path $tree $d), $t0.AddYears(-1)) }
}

# One build driven: a portable copy started on `start`, the steps posted, its
# window pictured at the end. `meanwhile`: a command run beside it (its own
# pwsh, single-threaded for the clipboard), started when Filo is.
function Drive([string]$exe, [string]$name, [string]$start, [string]$steps, [string]$meanwhile = $null, [string]$keys = $null) {
    $app = Join-Path $Root "app-$name"
    New-Item -ItemType Directory -Force -Path $app | Out-Null
    Copy-Item (Resolve-Path $exe).Path (Join-Path $app 'filo.exe') -Force
    [IO.File]::WriteAllText((Join-Path $app 'settings.json'), '{ "ops.confirmDelete": false }')
    [IO.File]::WriteAllText((Join-Path $app 'keys.json'),
                            $(if ($keys) { $keys } else { '{ "selectAll": ["F4",""], "copy": ["F6",""], "paste": ["F7",""], "cut": ["F8",""], "editPath": ["F1",""] }' }))
    foreach ($f in 'session.json', 'sessions.json') { Remove-Item (Join-Path $app $f) -ErrorAction SilentlyContinue }
    $side = $null
    if ($meanwhile) {
        $script = Join-Path $Root 'meanwhile.ps1'
        [IO.File]::WriteAllText($script, $meanwhile)
        $side = Start-Process pwsh -ArgumentList '-NoProfile', '-STA', '-File', "`"$script`"" -WindowStyle Hidden -PassThru
    }
    $png = Join-Path $Root "$name.png"
    $said = & python $driver "wait:4000;size:1100,700;wait:1500;$steps;win:;shot:$png" (Join-Path $app 'filo.exe') '--instance=handpass' $start 2>&1
    if ($side) { $side | Wait-Process -Timeout 30 -ErrorAction SilentlyContinue }
    if ($LASTEXITCODE) { "   ! $name`: $($said -join ' ')" | Write-Host }
    return $png
}

function Compare-Shots([string]$a, [string]$b) {
    return & python -c "import sys; from PIL import Image, ImageChops; a = Image.open(sys.argv[1]).convert('RGB'); b = Image.open(sys.argv[2]).convert('RGB'); box = (0, 0, a.size[0], a.size[1] - 34); print('sizes differ' if a.size != b.size else (ImageChops.difference(a.crop(box), b.crop(box)).getbbox() or 'same'))" $a $b
}

$bad = 0
function Say([string]$name, [string]$result, [string]$more = '') {
    if ($result -ne 'same') { $script:bad++ }
    '{0,-14} {1}  {2}' -f $name, $result, $more
}
function Both([string]$name, [string]$start, [string]$steps, [string]$meanwhile = $null, [string]$keys = $null) {
    $a = Drive $Before "$name-before" $start $steps $meanwhile $keys
    $b = Drive $After "$name-after" $start $steps $meanwhile $keys
    Say $name (Compare-Shots $a $b) $b
}
function Wanted([string]$name) { return -not $Only -or $name -in $Only }

$goto = 'key:0x70;wait:400'   # F1: the path box

if (Wanted 'shortcut') {
    New-Tree
    Both 'shortcut' $tree 'key:0x23;wait:400;key:0x0D;wait:2500'   # End: the last row, the shortcut; Enter
}
if (Wanted 'shares') {
    New-Tree
    Both 'shares' $tree "$goto;text:\\localhost;key:0x0D;wait:5000"
}
if (Wanted 'bin') {
    New-Tree
    # The shell's delete into the bin, 9 s after the start; the list then narrowed to that name.
    $file = Join-Path $tree 'zzfilohandpass.txt'
    $side = "Start-Sleep 9; Add-Type -AssemblyName Microsoft.VisualBasic; [Microsoft.VisualBasic.FileIO.FileSystem]::DeleteFile('$file', 'OnlyErrorDialogs', 'SendToRecycleBin')"
    $pngs = foreach ($t in @(@($Before, 'bin-before'), @($After, 'bin-after'))) {
        [IO.File]::WriteAllText($file, 'deleted by another program')
        # (Pictured as it stands by itself, "-asis", and then after F5, the refresh.)
        Drive $t[0] $t[1] '::{645FF040-5081-101B-9F08-00AA002F954E}' "wait:9000;text:zzfilohandpass;wait:2500;shot:$(Join-Path $Root "$($t[1])-asis.png");key:0x74;wait:2500" $side
        if (Test-Path $file) { "   ! bin: the file was not deleted by the other program" | Write-Host }
        # Out of the bin again: this file and nothing else.
        $bin = (New-Object -ComObject Shell.Application).NameSpace(10)
        foreach ($i in @($bin.Items())) {
            if ([string]$i.ExtendedProperty('System.Recycle.DeletedFrom') -ne $tree -or $i.Name -notlike 'zzfilohandpass*') { continue }
            $r = [string]$i.Path; $leaf = Split-Path $r -Leaf
            Remove-Item -LiteralPath $r -Force -ErrorAction SilentlyContinue
            Remove-Item -LiteralPath (Join-Path (Split-Path $r -Parent) ('$I' + $leaf.Substring(2))) -Force -ErrorAction SilentlyContinue
        }
    }
    # (The date deleted is the run's own: the two pictures are looked at, not compared.)
    $followed = foreach ($t in 'bin-before', 'bin-after') { (Compare-Shots (Join-Path $Root "$t-asis.png") (Join-Path $Root "$t.png")) -eq 'same' }
    Say 'bin' $(if ($followed[0] -eq $followed[1]) { 'same' } else { 'DIFFERENT' }) "the row was there $(if ($followed[1]) { 'by itself' } else { 'ONLY AFTER A REFRESH (F5)' }); look: $($pngs -join ', ')"
}
if (Wanted 'drive') {
    New-Tree
    $side = "Start-Sleep 7; subst $($Letter): '$tree'; Start-Sleep 7; subst $($Letter): /D"
    $pngs = foreach ($t in @(@($Before, 'drive-before'), @($After, 'drive-after'))) {
        $mid = Join-Path $Root "$($t[1])-there.png"
        Drive $t[0] $t[1] '::files:overview' "wait:5500;shot:$mid;wait:7000" $side   # (the drives' tiles)
        $mid
    }
    Say 'drive (there)' (Compare-Shots $pngs[1] $pngs[3]) $pngs[3]
    Say 'drive (gone)' (Compare-Shots $pngs[0] $pngs[2]) $pngs[2]
}
if ($Phone -and (Wanted 'phone')) {
    New-Tree
    Both 'phone' $tree "$goto;text:$Phone;key:0x0D;wait:7000"
}
if (Wanted 'from-explorer') {
    $found = foreach ($t in @(@($Before, 'from-explorer-before'), @($After, 'from-explorer-after'))) {
        New-Tree
        # (A file list, as Explorer's Ctrl+C puts one there.)
        Add-Type -AssemblyName System.Windows.Forms
        $list = [Collections.Specialized.StringCollection]::new()
        $list.AddRange([string[]]@((Join-Path $tree 'a file.txt'), (Join-Path $tree 'target')))
        [Windows.Forms.Clipboard]::SetFileDropList($list)
        Drive $t[0] $t[1] (Join-Path $tree 'into') 'key:0x76;wait:4000' | Out-Null
        (Get-ChildItem (Join-Path $tree 'into') -Recurse | ForEach-Object { $_.FullName.Substring($tree.Length) + ' ' + $(if ($_.PSIsContainer) { 'dir' } else { $_.Length }) } | Sort-Object) -join '; '
    }
    Say 'from-explorer' $(if ($found[0] -eq $found[1] -and $found[1] -match 'inside two') { 'same' } else { 'DIFFERENT or nothing pasted' }) $found[1]
}
if (Wanted 'to-explorer') {
    foreach ($cut in $false, $true) {
        $found = foreach ($t in @(@($Before, 'before'), @($After, 'after'))) {
            New-Tree
            $said = Join-Path $Root "clip-$($t[1]).txt"
            Remove-Item $said -ErrorAction SilentlyContinue
            # What another program finds there 9 s in: the files, and the effect wanted of a paste (1 copy, 2 move).
            $side = "Start-Sleep 9; Add-Type -AssemblyName System.Windows.Forms; `$d = [Windows.Forms.Clipboard]::GetDataObject(); " +
                    "`$files = @(`$d.GetFileDropList() | Sort-Object | ForEach-Object { `$_.Substring($($tree.Length)) }); " +
                    "`$e = `$d.GetData('Preferred DropEffect'); `$n = if (`$e) { `$e.ReadByte() } else { 'none' }; " +
                    "[IO.File]::WriteAllText('$said', (`$files -join '; ') + ' | effect ' + `$n)"
            Drive $t[0] "to-explorer-$($t[1])" $tree "key:0x73;wait:400;key:$(if ($cut) { '0x77' } else { '0x75' });wait:7000" $side | Out-Null
            if (Test-Path $said) { [IO.File]::ReadAllText($said) } else { '(nothing read)' }
        }
        $want = if ($cut) { 'effect 2' } else { 'effect [15]' }
        Say "to-explorer $(if ($cut) { 'cut' } else { 'copy' })" $(if ($found[0] -eq $found[1] -and $found[1] -match 'a file.txt' -and $found[1] -match $want) { 'same' } else { 'DIFFERENT or not as it should be' }) $found[1]
    }
    Add-Type -AssemblyName System.Windows.Forms
    [Windows.Forms.Clipboard]::Clear()
}
if ($bad) { "$bad not the same: the pictures are in $Root"; exit 1 }
"all the same (pictures in $Root)"

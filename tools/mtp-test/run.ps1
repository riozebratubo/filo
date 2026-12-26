# Runs mtp_test.exe (tools\mtp-test\build.ps1) against the phone or camera that
# is plugged in, and writes down what the engine answered: the same report from
# two builds of the engine says a change to it changed nothing the phone can
# show. The phone must be unlocked and set to File transfer.
#
# Without -Write nothing on the phone is changed: it is listed, walked, and one
# file is read. What is on it is the user's own, so the report holds counts and
# hashes of the listings, never a name. (A photo taken between two runs changes
# a hash: run both builds one after the other.)
#
# -Write also makes a folder "filo-mtp-test" in the phone's -In folder
# (Download), and makes, replaces, renames, copies, moves, reads back and
# deletes items inside it -- nothing outside it -- and removes it at the end.
#
#   pwsh tools\mtp-test\run.ps1 -Exe <mtp_test.exe> -Report <file> [-Write] [-In Download] [-Pictures DCIM\Camera]
param(
    [Parameter(Mandatory)][string]$Exe,
    [Parameter(Mandatory)][string]$Report,
    [switch]$Write,
    [string]$In = 'Download',
    [string]$Pictures = 'DCIM\Camera',
    [string]$Root = (Join-Path $env:TEMP 'filo-mtp-run')
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
if (Test-Path $Root) { Remove-Item -Recurse -Force $Root -Confirm:$false }
New-Item -ItemType Directory -Force $Root | Out-Null

# Files of the test's own: the same bytes at every run.
function New-TestFile([string]$name, [int]$size, [int]$seed) {
    $bytes = [byte[]]::new($size)
    $x = [uint32]$seed
    for ($i = 0; $i -lt $size; $i++) { $x = [uint32](($x * 1103515245L + 12345L) -band 0x7fffffffL); $bytes[$i] = [byte](($x -shr 16) -band 0xff) }
    $path = Join-Path $Root $name
    [IO.File]::WriteAllBytes($path, $bytes)
    [IO.File]::SetLastWriteTimeUtc($path, [datetime]::new(2020, 3, 4, 5, 6, 8, [DateTimeKind]::Utc))
    return $path
}

$steps = @(
    'devices', 'describe',
    'paths|@', 'list|@', 'cached|@', 'list|@|fresh',
    "paths|@\$In", "list|@\$In", "cached|@\$In", "stat|@\$In",
    'paths|@\no-such-folder-here\x', 'list|@\no-such-folder-here', 'stat|@\no-such-folder-here', 'cached|@\no-such-folder-here',
    'list|@\Android\data',
    "walk|@\$Pictures", "list|@\$Pictures",
    "thumb-first|@\$Pictures",
    "read-first|@\$In",
    "download-first|@\$In|$(Join-Path $Root 'first.bin')"
)
if ($Write) {
    $t    = "@\$In\filo-mtp-test"
    $zero = New-TestFile 'zero.bin' 0 1
    $small = New-TestFile 'small.txt' 5000 2
    $big  = New-TestFile 'big.bin' 3000000 3
    $other = New-TestFile 'other.bin' 70000 4
    $steps += @(
        "mkdir|@\$In|filo-mtp-test", "mkdir|@\$In|filo-mtp-test",
        "mkdir|$t|sub", "mkdir|$t|ação", "mkfile|$t|made.txt", "mkfile|$t|made.txt",
        "upload|$zero|$t|zero.bin", "upload|$small|$t|small.txt", "upload|$big|$t|big.bin",
        "upload|$other|$t\sub|deep.bin",
        "list|$t|fresh|names", "stat|$t\big.bin", "stat|$t\sub",
        # One of that name there: replaced (set aside until the new one is whole).
        "upload|$other|$t|small.txt", "list|$t|fresh|names",
        "rename|$t\small.txt|renamed.txt", "rename|$t\zero.bin|big.bin", "rename|$t\sub|folder",
        "list|$t|fresh|names",
        "same|$t\big.bin|$t\folder",
        "copy|$t\big.bin|$t\folder|copy of big.bin", "copy|$t\folder|$t\ação|folder copied",
        "move|$t\renamed.txt|$t\folder|moved.txt", "move|$t\folder\deep.bin|$t|deep here.bin",
        "walk|$t|names",
        "download|$t\folder\copy of big.bin|$(Join-Path $Root 'big back.bin')",
        "download|$t\folder\moved.txt|$(Join-Path $Root 'moved back.txt')",
        "download|$t\zero.bin|$(Join-Path $Root 'zero back.bin')",
        "download|$t\made.txt|$(Join-Path $Root 'made back.txt')",
        "download|$t\not there.bin|$(Join-Path $Root 'none.bin')",
        "remove|$t\big.bin", "remove|$t\big.bin", "remove|$t\ação",
        "list|$t|fresh|names",
        "remove|$t", "stat|$t", "list|@\$In|fresh"
    )
}
$out = & $Exe @steps 2>&1 | ForEach-Object { "$_".Replace($Root, '<root>') }
[IO.File]::WriteAllLines($Report, [string[]]$out)
"$($out.Count) lines -> $Report"

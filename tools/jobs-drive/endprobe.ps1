# How a build of Filo ends when it is ended from outside (endprobe.py): a
# portable copy on a small folder, once for each way, and what it left beside
# itself (its files, and whether session.json holds the window).
#
#   pwsh tools\jobs-drive\endprobe.ps1 -Exe <filo.exe> [-Ways host,taskkill,session,windows] [-Root <scratch>]
param(
    [Parameter(Mandatory)][string]$Exe,
    [string[]]$Ways = @('windows', 'host', 'taskkill', 'session'),
    [string]$Root = (Join-Path $env:TEMP 'filo-endprobe'),
    # A zip of 600 MB that cannot be packed is started (F4 all, F12 compress)
    # and is running when Filo is ended; what is in the folder after is listed.
    [switch]$Busy
)
$ErrorActionPreference = 'Stop'
$probe = Join-Path $PSScriptRoot 'endprobe.py'
foreach ($way in $Ways) {
    if (Test-Path $Root) { Remove-Item -LiteralPath $Root -Recurse -Force }
    $app = Join-Path $Root 'app'; $tree = Join-Path $Root 'tree'
    New-Item -ItemType Directory -Force -Path $app, $tree | Out-Null
    [IO.File]::WriteAllText((Join-Path $tree 'a file.txt'), 'text')
    Copy-Item -LiteralPath $Exe -Destination (Join-Path $app 'filo.exe')
    [IO.File]::WriteAllText((Join-Path $app 'settings.json'), '{}')
    $env:FILO_ENDPROBE_KEYS = ''
    if ($Busy) {
        [IO.File]::WriteAllText((Join-Path $app 'keys.json'), '{ "selectAll": ["F4",""], "compress": ["F12",""] }')
        $bytes = [byte[]]::new(100MB)
        foreach ($n in 1..6) {
            [Security.Cryptography.RandomNumberGenerator]::Fill($bytes)
            [IO.File]::WriteAllBytes((Join-Path $tree "big $n.bin"), $bytes)
        }
        $env:FILO_ENDPROBE_KEYS = '0x73,0x7B'
    }
    "==== $way$(if ($Busy) { ', a zip running' })"
    & python $probe $way (Join-Path $app 'filo.exe') '--instance=endprobe' $tree 2>&1 | ForEach-Object { "$_" }
    $left = Get-ChildItem -LiteralPath $app -Recurse -File | Where-Object Name -ne 'filo.exe' |
        ForEach-Object { '{0} ({1})' -f $_.FullName.Substring($app.Length + 1), $_.Length }
    "left: $($left -join ', ')"
    $session = Join-Path $app 'session.json'
    if (Test-Path $session) {
        $text = [IO.File]::ReadAllText($session)
        "session.json names the folder: $($text -match 'filo-endprobe')"
    }
    if ($Busy) {
        Start-Sleep -Seconds 3
        "in the folder: $((Get-ChildItem -LiteralPath $tree -Force | ForEach-Object { '{0} ({1})' -f $_.Name, $_.Length }) -join ', ')"
    }
    $env:FILO_ENDPROBE_KEYS = $null
}

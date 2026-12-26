# The numbers a restructure must not move: the exe's size, how long a big folder
# takes to open (the first time and again), and the memory Filo holds with it open.
# Run before and after a change and compare the lines.
#
#   pwsh tools\baseline.ps1 -Exe ..\dil\out\filo-win64\filo.exe [-Files 500000] [-Runs 5]
#                           [-Root <scratch folder>] [-Keep]
#
# What it does: makes <Root>\flat with -Files empty files (once: kept between runs
# with -Keep, and reused when it is already there with the right count), copies the
# exe into <Root>\app beside an empty settings.json (a portable Filo: its own
# settings, nothing of the user's read or written), then starts it -Runs times on
# the folder under --instance=baseline with --log and FILO_TRACE_TIMING=1, and reads
# the "timing:" lines it adds to %LOCALAPPDATA%\filo\logs\filo.log.
#
# The copy and deep-search times are taken by hand (tools\maketree.ps1 makes the
# tree for them): nothing in Filo starts those from the command line.
param(
    [Parameter(Mandatory)][string]$Exe,
    [int]$Files = 500000,
    [int]$Runs = 5,
    [string]$Root = (Join-Path $env:TEMP 'filo-baseline'),
    [switch]$Keep
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path

$flat = Join-Path $Root 'flat'
$app  = Join-Path $Root 'app'
New-Item -ItemType Directory -Force -Path $flat, $app | Out-Null

$have = [IO.Directory]::GetFiles($flat).Length
if ($have -ne $Files) {
    Write-Host "making $Files files in $flat (had $have) ..."
    if ($have) { Remove-Item $flat -Recurse -Force; New-Item -ItemType Directory -Force -Path $flat | Out-Null }
    # Names of several shapes and lengths, as a real folder has: sorting and the
    # name index are part of what is timed.
    $ext = '.txt', '.jpg', '.cpp', '.h', '.png', '.json', '.log', ''
    for ($i = 0; $i -lt $Files; $i++) {
        $name = 'item {0:x6} {1}{2}' -f (($i * 2654435761) % 16777216), ($i % 97), $ext[$i % $ext.Length]
        [IO.File]::Create((Join-Path $flat ("$i-$name"))).Dispose()
    }
}

Copy-Item $Exe (Join-Path $app 'filo.exe') -Force
$settings = Join-Path $app 'settings.json'
'{}' | Set-Content $settings -Encoding ascii
foreach ($f in 'session.json', 'sessions.json', 'pending.json') { Remove-Item (Join-Path $app $f) -ErrorAction SilentlyContinue }

"exe            {0:N0} bytes" -f (Get-Item $Exe).Length
"folder         {0:N0} files" -f $Files

# Where --log writes (DIL's Windows host): shared with any other Filo started
# with --log, so only what was added during a run is read.
$logFile = Join-Path $env:LOCALAPPDATA 'filo\logs\filo.log'
function New-Lines([long]$from) {
    if (-not (Test-Path $logFile)) { return @() }
    $s = [IO.FileStream]::new($logFile, 'Open', 'Read', 'ReadWrite')
    try {
        if ($s.Length -lt $from) { $from = 0 }   # (rolled past a megabyte meanwhile)
        $null = $s.Seek($from, 'Begin')
        return ([IO.StreamReader]::new($s)).ReadToEnd() -split "`r?`n"
    } finally { $s.Dispose() }
}

$rows = @()
for ($r = 1; $r -le $Runs; $r++) {
    Remove-Item (Join-Path $app 'session.json') -ErrorAction SilentlyContinue
    $from = if (Test-Path $logFile) { (Get-Item $logFile).Length } else { 0 }
    $psi = [Diagnostics.ProcessStartInfo]::new((Join-Path $app 'filo.exe'))
    foreach ($a in '--log', '--instance=baseline', $flat) { $psi.ArgumentList.Add($a) }
    $psi.UseShellExecute = $false
    $psi.Environment['FILO_TRACE_TIMING'] = '1'
    $p = [Diagnostics.Process]::Start($psi)
    # Until the folder is shown (the "shown" line), then a little longer for the
    # memory to settle.
    $shown = $null
    for ($w = 0; $w -lt 600 -and -not $shown; $w++) {
        Start-Sleep -Milliseconds 100
        $shown = New-Lines $from | Where-Object { $_ -match 'shown .*flat' } | Select-Object -First 1
    }
    Start-Sleep -Seconds 2
    $p.Refresh()
    $ws = $p.WorkingSet64; $priv = $p.PrivateMemorySize64
    # (This process only, by the object that started it: a Filo of the user's
    # may be running beside it.)
    $null = $p.CloseMainWindow()
    if (-not $p.WaitForExit(5000)) { $p.Kill() }
    $log  = New-Lines $from
    $read = $log | Where-Object { $_ -match 'read .*flat: (\d+) entries, enumerate ([\d.]+) ms, sort\+index ([\d.]+) ms' } | Select-Object -First 1
    $row = [ordered]@{ run = $r; entries = 0; enumerate = 0.0; sort = 0.0; apply = 0.0; total = 0.0; shownAt = 0.0; wsMB = 0.0; privMB = 0.0 }
    if ($read -match '(\d+) entries, enumerate ([\d.]+) ms, sort\+index ([\d.]+) ms') {
        $row.entries = [int]$Matches[1]; $row.enumerate = [double]$Matches[2]; $row.sort = [double]$Matches[3]
    }
    if ("$shown" -match 'timing:\s+([\d.]+)\s+shown .*apply on UI ([\d.]+) ms, since read asked ([\d.]+) ms') {
        $row.shownAt = [double]$Matches[1]; $row.apply = [double]$Matches[2]; $row.total = [double]$Matches[3]
    }
    $row.wsMB = [math]::Round($ws / 1MB, 1); $row.privMB = [math]::Round($priv / 1MB, 1)
    $rows += [pscustomobject]$row
}
$rows | Format-Table -AutoSize | Out-String -Width 200 | Write-Host
$warm = @($rows | Select-Object -Skip 1)
if ($warm.Count) {
    "first          enumerate {0:N1} ms, read-to-shown {1:N1} ms, shown {2:N0} ms after the process began" -f $rows[0].enumerate, $rows[0].total, $rows[0].shownAt
    "warm (median)  enumerate {0:N1} ms, sort+index {1:N1} ms, read-to-shown {2:N1} ms, shown at {3:N0} ms" -f `
        (($warm.enumerate | Sort-Object)[[int]($warm.Count / 2)]), (($warm.sort | Sort-Object)[[int]($warm.Count / 2)]),
        (($warm.total | Sort-Object)[[int]($warm.Count / 2)]), (($warm.shownAt | Sort-Object)[[int]($warm.Count / 2)])
    "memory         working set {0:N1} MB, private {1:N1} MB (median of the warm runs)" -f `
        (($warm.wsMB | Sort-Object)[[int]($warm.Count / 2)]), (($warm.privMB | Sort-Object)[[int]($warm.Count / 2)])
}
if (-not $Keep) { Remove-Item $Root -Recurse -Force }

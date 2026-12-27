# Runs mtp_usb_test.exe (tools\mtp-usb-test\build.ps1): the scenario of
# tools\mtp-test\run.ps1 -Write -- lists, walks, reads, uploads, renames,
# copies, moves, downloads, deletes -- against the phone made of code, once for
# every way that phone can be made to speak on the wire (packet sizes, a header
# in a packet of its own, no empty packet after a full one, "to the last
# packet" lengths, a session left open, small transfers), as an Android phone
# and as a camera. The wire is not in a report, so every report of one kind of
# device must be the same, to the byte; and no line may say "SIM VIOLATION"
# (the phone's word for something sent to it that a real one would choke on).
# Then three runs of their own: a device held by another program and let go, a
# full storage (the pipe halted in the middle of an upload), and an event.
#
#   pwsh tools\mtp-usb-test\run.ps1 [-Exe <mtp_usb_test.exe>] [-Out <folder for the reports>]
param(
    [string]$Exe = (Join-Path $env:TEMP 'filo-mtp-usb-test\mtp_usb_test.exe'),
    [string]$Out = (Join-Path $env:TEMP 'filo-mtp-usb-run')
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$scenario = Join-Path $PSScriptRoot '..\mtp-test\run.ps1'
$bad = 0

function Invoke-Kind([string]$kind, [string[]]$ways) {
    $first = $null
    foreach ($way in $ways) {
        $env:FILO_SIM = if ($way) { "$kind,$way" } else { $kind }
        $report = Join-Path $Out (($env:FILO_SIM -replace '[=,]', '-') + '.txt')
        & $scenario -Exe $Exe -Report $report -Write | Out-Null
        $text = [IO.File]::ReadAllText($report)
        $say = 'same'
        if ($text -match 'SIM VIOLATION') { $say = 'VIOLATION'; $script:bad++ }
        elseif ($null -eq $first) { $first = $text; $say = "$(([IO.File]::ReadAllLines($report)).Count) lines" }
        elseif ($text -ne $first) { $say = 'DIFFERENT'; $script:bad++ }
        '{0,-40} {1}' -f $env:FILO_SIM, $say
    }
}

Invoke-Kind 'android=1' @('', 'packet=64', 'packet=1024', 'split=1', 'nozlp=1', 'split=1,nozlp=1', 'most=4096',
                          'packet=1024,most=1024', 'open=1', 'packet=64,split=1,most=64')
Invoke-Kind 'android=0' @('', 'packet=64', 'packet=1024', 'split=1', 'nozlp=1', 'split=1,nozlp=1', 'biglen=1',
                          'biglen=1,split=1', 'most=4096', 'open=1')

function Invoke-Steps([string]$sim, [string]$name, [string[]]$steps) {
    $env:FILO_SIM = $sim
    $report = Join-Path $Out "$name.txt"
    $lines = & $Exe @steps 2>&1 | ForEach-Object { "$_" }
    [IO.File]::WriteAllLines($report, [string[]]$lines)
    if ($lines -match 'SIM VIOLATION') { $script:bad++ }
    return $lines
}

# Held by another program at the first two tries: it shows with why, then is taken.
$held = Invoke-Steps 'held=2' 'held' @('devices', 'list|@\Download')
$ok = ($held -match 'waiting: "Another program \(sim\)').Count -eq 1 -and ($held -match '0 folders, 3 files').Count -eq 1
'{0,-40} {1}' -f 'held=2', $(if ($ok) { 'said, then taken' } else { $bad++; 'WRONG' })

# Held by the desktop until asked: it says it can be asked for, and is taken once it is.
$ask = Invoke-Steps 'askable=1' 'askable' @('devices', 'list|@\Download')
$ok = ($ask -match 'waiting: it can be asked for').Count -eq 1 -and ($ask -match 'waiting: "Another program \(the desktop\)').Count -eq 1 -and
      ($ask -match '0 folders, 3 files').Count -eq 1
'{0,-40} {1}' -f 'askable=1', $(if ($ok) { 'said, asked for, taken' } else { $bad++; 'WRONG' })

# A full storage: the upload fails with the device's word, and the next operations are as ever.
$file = Join-Path $Out 'full.bin'
[IO.File]::WriteAllBytes($file, [byte[]]::new(300000))
foreach ($kind in 'android=0', 'android=0,packet=64', 'android=0,most=4096') {
    $full = Invoke-Steps "$kind,stall=1" 'full' @("upload|$file|@\Download|full.bin", 'list|@\Download|fresh|names', 'stat|@\Download\c long.bin')
    $ok = ($full -match "failed `"The device's storage is full`"").Count -eq 1 -and ($full -match '0 folders, 3 files').Count -eq 1 -and
          ($full -match 'ok, folder 0, size 1048593').Count -eq 1
    '{0,-40} {1}' -f "$kind,stall=1", $(if ($ok) { 'refused, then as ever' } else { $bad++; 'WRONG' })
}

# Uploads whose data fills its last packet (the empty packet after it is Filo's to send), read back.
$sizes = 500, 1012, 2036, 65524
foreach ($s in $sizes) {
    $b = [byte[]]::new($s); for ($i = 0; $i -lt $s; $i++) { $b[$i] = [byte](($i * 7 + $s) -band 0xff) }
    [IO.File]::WriteAllBytes((Join-Path $Out "edge$s.bin"), $b)
}
foreach ($kind in 'android=0', 'android=0,packet=64', 'android=0,packet=1024', 'android=1', 'android=1,packet=64', 'android=1,packet=1024,most=1024') {
    $steps = @()
    foreach ($s in $sizes) { $steps += "upload|$(Join-Path $Out "edge$s.bin")|@\Download|edge$s.bin"; $steps += "download|@\Download\edge$s.bin|$(Join-Path $Out "back$s.bin")" }
    $edge = Invoke-Steps $kind 'edge' $steps
    $ok = ($edge -match '^  ok "" -> ').Count -eq $sizes.Count -and -not ($edge -match 'SIM VIOLATION')
    foreach ($s in $sizes) { $ok = $ok -and ((Get-FileHash (Join-Path $Out "edge$s.bin")).Hash -eq (Get-FileHash (Join-Path $Out "back$s.bin")).Hash) }
    '{0,-40} {1}' -f "$kind (full last packets)", $(if ($ok) { 'sent and read back the same' } else { $bad++; 'WRONG' })
}

# An upload given up half-way: the device is told, and the next operations are as ever.
[IO.File]::WriteAllBytes((Join-Path $Out 'long.bin'), [byte[]]::new(9000000))
foreach ($kind in 'android=0', 'android=1') {
    $stop = Invoke-Steps $kind 'stopped' @("upload-stop|$(Join-Path $Out 'long.bin')|@\Download|long.bin|2000000", 'list|@\Download|fresh|names', 'stat|@\Download\c long.bin')
    $ok = ($stop -match '^  failed ').Count -eq 1 -and ($stop -match '0 folders, 3 files').Count -eq 1 -and ($stop -match 'ok, folder 0, size 1048593').Count -eq 1
    '{0,-40} {1}' -f "$kind (upload given up)", $(if ($ok) { 'stopped, then as ever' } else { $bad++; 'WRONG' })
}

# An event: a file the phone makes by itself shows in a listing that is not asked for again.
$ev = Invoke-Steps '' 'event' @('mkdir|@\Download|make-event', 'list|@\Download\make-event|fresh|names', 'wait|800', 'cached|@\Download\make-event|names')
$ok = ($ev -match '0 folders, 0 files').Count -eq 1 -and ($ev -match 'appeared.txt  file 5 ').Count -eq 1
'{0,-40} {1}' -f 'event', $(if ($ok) { 'heard' } else { $bad++; 'WRONG' })

$env:FILO_SIM = $null
if ($bad) { "$bad wrong: the reports are in $Out"; exit 1 }
"all as they should be (reports in $Out)"

# As go.ps1, with the steps in a file for bdrive.py (outside changes between
# steps, CPU and memory read).
#
#   pwsh tools\browse-check\bgo.ps1 -App <folder with filo.exe> -Start <folder> -StepsFile steps.txt
#        [-Keys '{...}'] [-Settings '{...}'] [-Keep] [-Log]
#
# In the steps file, $S is the folder the pictures go to (-Shots) and $T the
# tree's root (-Tree).
param(
    [Parameter(Mandatory)][string]$App,
    [Parameter(Mandatory)][string]$Start,
    [Parameter(Mandatory)][string]$StepsFile,
    [string]$Keys = '{}',
    [string]$Settings = '{}',
    [string]$Shots = '',
    [string]$Tree = '',
    [int]$W = 1100, [int]$H = 700,
    [switch]$Keep,
    [switch]$Log
)
$ErrorActionPreference = 'Stop'
$driver = Join-Path $PSScriptRoot 'bdrive.py'
[IO.File]::WriteAllText((Join-Path $App 'keys.json'), $Keys)
[IO.File]::WriteAllText((Join-Path $App 'settings.json'), $Settings)
if (-not $Keep) {
    foreach ($f in 'session.json', 'sessions.json', 'pending.json') { Remove-Item (Join-Path $App $f) -ErrorAction SilentlyContinue }
    Remove-Item (Join-Path $App 'jobs'), (Join-Path $App 'undo') -Recurse -Force -ErrorAction SilentlyContinue
}
$text = "wait:2500`nsize:$W,$H`nwait:500`n" + ([IO.File]::ReadAllText($StepsFile)).Replace('$S', $Shots).Replace('$T', $Tree)
$tmp = Join-Path $App 'steps.run.txt'
[IO.File]::WriteAllText($tmp, $text)
$logFile = Join-Path $env:LOCALAPPDATA 'filo\logs\filo.log'
$from = if ($Log -and (Test-Path $logFile)) { (Get-Item $logFile).Length } else { 0 }
$more = @('--instance=browsecheck')
if ($Log) { $more += '--log'; $env:FILO_TRACE_TIMING = '1' }
& python $driver $tmp (Join-Path $App 'filo.exe') @more $Start
if ($Log) {
    $env:FILO_TRACE_TIMING = $null
    if (Test-Path $logFile) {
        $s = [IO.FileStream]::new($logFile, 'Open', 'Read', 'ReadWrite')
        try {
            if ($s.Length -lt $from) { $from = 0 }
            $null = $s.Seek($from, 'Begin')
            $r = [IO.StreamReader]::new($s); $r.ReadToEnd()
        } finally { $s.Dispose() }
    }
}

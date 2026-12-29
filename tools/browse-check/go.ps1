# One driven start of a portable Filo (tools\jobs-drive\drive.py: posted input, no
# mouse, no focus taken), for looking at how it browses.
#
#   pwsh tools\browse-check\go.ps1 -App <folder with filo.exe> -Start <folder> -Steps '<drive.py steps>'
#        [-Keys '{ "sortSize": ["F6",""] }'] [-Settings '{ }'] [-Keep] [-Log]
#
# {name} in the steps is the key of that name below. The app folder gets a
# settings.json (so nothing of the user's own Filo is read or written) and a
# keys.json; session files are removed first unless -Keep. -Log: started with
# --log and FILO_TRACE_TIMING=1, and the lines added to the log are printed.
param(
    [Parameter(Mandatory)][string]$App,
    [Parameter(Mandatory)][string]$Start,
    [Parameter(Mandatory)][string]$Steps,
    [string]$Keys = '{}',
    [string]$Settings = '{}',
    [int]$W = 1100, [int]$H = 700,
    [switch]$Keep,
    [switch]$Log
)
$ErrorActionPreference = 'Stop'
$driver = Join-Path $PSScriptRoot '..\jobs-drive\drive.py'
$vk = @{ f1 = '0x70'; f2 = '0x71'; f3 = '0x72'; f4 = '0x73'; f5 = '0x74'; f6 = '0x75'; f7 = '0x76'; f8 = '0x77'; f9 = '0x78';
         f11 = '0x7A'; f12 = '0x7B'; del = '0x2E'; enter = '0x0D'; menu = '0x5D'; down = '0x28'; up = '0x26'; left = '0x25';
         right = '0x27'; end = '0x23'; home = '0x24'; esc = '0x1B'; back = '0x08'; tab = '0x09'; pgdn = '0x22'; pgup = '0x21';
         space = '0x20' }
foreach ($k in $vk.Keys) { $Steps = $Steps.Replace("{$k}", "key:$($vk[$k])") }
[IO.File]::WriteAllText((Join-Path $App 'keys.json'), $Keys)
[IO.File]::WriteAllText((Join-Path $App 'settings.json'), $Settings)
if (-not $Keep) {
    foreach ($f in 'session.json', 'sessions.json', 'pending.json') { Remove-Item (Join-Path $App $f) -ErrorAction SilentlyContinue }
    Remove-Item (Join-Path $App 'jobs'), (Join-Path $App 'undo') -Recurse -Force -ErrorAction SilentlyContinue
}
$Steps = "wait:2500;size:$W,$H;wait:500;" + $Steps
$logFile = Join-Path $env:LOCALAPPDATA 'filo\logs\filo.log'
$from = if ($Log -and (Test-Path $logFile)) { (Get-Item $logFile).Length } else { 0 }
$more = @('--instance=browsecheck')
if ($Log) { $more += '--log'; $env:FILO_TRACE_TIMING = '1' }
& python $driver $Steps (Join-Path $App 'filo.exe') @more $Start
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

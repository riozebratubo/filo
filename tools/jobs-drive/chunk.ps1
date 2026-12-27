# The whole driven pass (run.ps1 -Menus -Clipboard -Other) a part at a time:
# all of it is 17 minutes a build, and a part is under 6 -- short enough to
# be run and waited for one after the other. Five parts: the 13 scenarios that
# need neither switch, then the menus' and the clipboard's, each for Filo's own
# engine and for Windows'. The same part from two builds gives the same report.
#
# As run.ps1 with those switches: it takes the clipboard and opens menus in a
# window that is not in front -- for a desktop nobody is working at.
#
#   pwsh tools\jobs-drive\chunk.ps1 -Exe <filo.exe> -Out <folder> -Part plain|menus-own|clip-own|menus-shell|clip-shell
#       [-Other D:\filo-drive-other]
# The report is <Out>\<Part>.txt.
param(
    [Parameter(Mandatory)][string]$Exe,
    [Parameter(Mandatory)][string]$Out,
    [Parameter(Mandatory)][ValidateSet('plain', 'menus-own', 'clip-own', 'menus-shell', 'clip-shell')][string]$Part,
    [string]$Other = 'D:\filo-drive-other'
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force $Out | Out-Null
$report = Join-Path $Out "$Part.txt"
$run = Join-Path $PSScriptRoot 'run.ps1'
if ($Part -eq 'plain') { & $run -Exe $Exe -Report $report; return }
$n = $Part.Split('-')[1]
$only = if ($Part -like 'menus-*') {
    @("extract-to-$n", "extract-to-undo-$n") + @('replace', 'newer', 'both', 'skip', 'cancel' | ForEach-Object { "extract-here-$_-$n" }) +
    @("extract-here-replace-undo-$n", "extract-killed-$n")
} else {
    @("copy-$n", "move-$n", "copy-undo-$n", "copy-undo-redo-$n", "move-undo-$n") +
    @('replace', 'newer', 'both', 'skip', 'cancel' | ForEach-Object { "copy-clash-$_-$n" }) +
    @("move-clash-replace-$n", "move-clash-skip-$n", "copy-far-$n", "move-far-$n", "move-far-undo-$n")
}
& $run -Exe $Exe -Report $report -Menus -Clipboard -Other $Other -Only $only

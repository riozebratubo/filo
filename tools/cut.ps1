# Cuts a run of lines out of a source file and prints them (or saves them with
# -To): for moving code between files as it is, without retyping it. The run is
# from the first line matching -From (a regex) to the line before the first
# later line matching -Until (or the file's end); -Keep leaves the file as it is.
#
#   pwsh tools\cut.ps1 src\commands.cpp -From '^std::wstring lower_w' -Until '^// Runs picker' -To part.txt
param([Parameter(Mandatory)][string]$File, [Parameter(Mandatory)][string]$From, [string]$Until, [string]$To, [switch]$Keep,
      [string]$Put)
$ErrorActionPreference = 'Stop'
$path = (Resolve-Path $File).Path
$text = [IO.File]::ReadAllText($path)
$eol  = if ($text.Contains("`r`n")) { "`r`n" } else { "`n" }
$l    = $text -split "`r?`n"
$a = -1; $b = $l.Length
for ($i = 0; $i -lt $l.Length; $i++) { if ($l[$i] -cmatch $From) { $a = $i; break } }
if ($a -lt 0) { throw "-From matched nothing in $File" }
if ($Until) {
    $b = -1
    for ($i = $a + 1; $i -lt $l.Length; $i++) { if ($l[$i] -cmatch $Until) { $b = $i; break } }
    if ($b -lt 0) { throw "-Until matched nothing after line $($a + 1) in $File" }
}
$cut = $l[$a..($b - 1)]
if ($To) { [IO.File]::WriteAllText($To, ($cut -join $eol) + $eol) } else { $cut }
if (-not $Keep) {
    $rest = @()
    if ($a -gt 0) { $rest += $l[0..($a - 1)] }
    if ($Put) { $rest += ($Put -split "`r?`n") }
    if ($b -lt $l.Length) { $rest += $l[$b..($l.Length - 1)] }
    [IO.File]::WriteAllText($path, ($rest -join $eol))
}
"cut lines {0}..{1} ({2}) of {3}" -f ($a + 1), $b, $cut.Length, (Split-Path $path -Leaf) | Write-Host

# Lists the icon-font glyphs the .dil files use (private-use characters, written
# as themselves in the source): each code point, how often, and the first
# places it is used, with the character shown as U+XXXX so the line can be read.
# For mapping the bars' glyphs to another icon font.
#
#   pwsh tools\glyphs.ps1 [-Lines 2]
param([int]$Lines = 2)
$ui = Join-Path $PSScriptRoot '..\ui'
$found = @{}
foreach ($f in Get-ChildItem $ui -Filter *.dil) {
    $i = 0
    foreach ($line in [IO.File]::ReadAllLines($f.FullName)) {
        $i++
        foreach ($m in [regex]::Matches($line, '[\uE000-\uF8FF]')) {
            $k = '{0:X4}' -f [int][char]$m.Value
            if (-not $found[$k]) { $found[$k] = [pscustomobject]@{ Count = 0; At = [Collections.Generic.List[string]]::new() } }
            $found[$k].Count++
            if ($found[$k].At.Count -lt $Lines) {
                $shown = [regex]::Replace($line.Trim(), '[\uE000-\uF8FF]', { param($c) 'U+{0:X4}' -f [int][char]$c.Value })
                $found[$k].At.Add(('{0}:{1}: {2}' -f $f.Name, $i, $shown.Substring(0, [Math]::Min(140, $shown.Length))))
            }
        }
    }
}
foreach ($k in ($found.Keys | Sort-Object)) {
    'U+{0}  x{1}' -f $k, $found[$k].Count
    foreach ($a in $found[$k].At) { "    $a" }
}
"{0} glyphs" -f $found.Count

# Whether two builds of filo.exe are the same program: their sizes, how many
# bytes differ and where. A rebuild of unchanged sources differs only in the
# PE header's time stamp (and checksum); a restructure that moved code without
# changing it should differ no more than that.
#
#   pwsh tools\exediff.ps1 old.exe new.exe
param([Parameter(Mandatory)][string]$Old, [Parameter(Mandatory)][string]$New)
$a = [IO.File]::ReadAllBytes((Resolve-Path $Old).Path)
$b = [IO.File]::ReadAllBytes((Resolve-Path $New).Path)
"sizes          {0:N0} / {1:N0} ({2:+#;-#;0})" -f $a.Length, $b.Length, ($b.Length - $a.Length)
$pe = [BitConverter]::ToInt32($a, 0x3C)
$n = 0; $where = @()
$len = [Math]::Min($a.Length, $b.Length)
for ($i = 0; $i -lt $len; $i++) {
    if ($a[$i] -ne $b[$i]) { $n++; if ($where.Count -lt 12) { $where += $i } }
}
"differing      {0:N0} bytes" -f $n
foreach ($w in $where) {
    $what = if ($w -ge $pe + 8 -and $w -lt $pe + 12) { 'the PE time stamp' }
            elseif ($w -ge $pe + 88 -and $w -lt $pe + 92) { 'the PE checksum' }
            else { '' }
    "  at 0x{0:X}  {1}" -f $w, $what
}

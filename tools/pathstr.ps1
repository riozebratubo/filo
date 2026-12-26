# Moves source files from the Windows string types to Filo's native ones
# (src/os.h): std::wstring -> fx::PathStr, std::wstring_view -> fx::PathView,
# wchar_t -> fx::Char, and with -Literals L"..." / L'.' -> FX_T("...") / FX_T('.').
# On Windows the types are the same ones, so the build does not change.
# A column lined up after the type (two or more spaces, or one where the line
# above or below has its column at the same place) stays lined up.
#
#   pwsh tools\pathstr.ps1 src\bin.h src\watch.h          (names the files)
#   pwsh tools\pathstr.ps1 -Headers                        (every src\*.h but os.h)
#   pwsh tools\pathstr.ps1 -Literals src\keys.cpp
#
# A file that changes and does not include src/os.h (nor src/listing.h, which
# does) gets the include, before its first #include.
param([string[]]$Files, [switch]$Headers, [switch]$Literals)
$ErrorActionPreference = 'Stop'
$src = Join-Path $PSScriptRoot '..\src'
if ($Headers) { $Files = Get-ChildItem $src -Filter *.h | Where-Object Name -ne 'os.h' | ForEach-Object FullName }

$types = '(?<![\w:])(std::wstring_view|std::wstring|wchar_t)\b'
$to    = @{ 'std::wstring_view' = 'fx::PathView'; 'std::wstring' = 'fx::PathStr'; 'wchar_t' = 'fx::Char' }

# Where the first run of spaces after column `from` ends in `line`, and its length.
function Find-Run([string]$line, [int]$from) {
    $code = $line
    $c = $line.IndexOf('//'); if ($c -ge 0) { $code = $line.Substring(0, $c) }
    $m = [regex]::Match($code.Substring([Math]::Min($from, $code.Length)), ' +(?=\S)')
    if (-not $m.Success) { return $null }
    return @{ At = $from + $m.Index; Len = $m.Length; End = $from + $m.Index + $m.Length }
}
function Has-Column([string]$line, [int]$end) {
    if ($null -eq $line -or $line.Length -le $end -or $end -lt 3) { return $false }
    return $line[$end] -ne ' ' -and $line[$end - 1] -eq ' ' -and $line[$end - 2] -eq ' '
}

foreach ($f in $Files) {
    $path = (Resolve-Path $f).Path
    $text = [IO.File]::ReadAllText($path)
    $eol  = if ($text.Contains("`r`n")) { "`r`n" } else { "`n" }
    $old  = $text -split "`r?`n"
    $out  = [string[]]::new($old.Length)
    $changed = $false
    for ($i = 0; $i -lt $old.Length; $i++) {
        $line = $old[$i]
        $ms = [regex]::Matches($line, $types)
        $new = $line
        if ($ms.Count) {
            $delta = 0
            foreach ($m in $ms) { $delta += $to[$m.Value].Length - $m.Value.Length }
            $last = $ms[$ms.Count - 1]
            $run  = Find-Run $line ($last.Index + $last.Length)
            $new  = [regex]::Replace($line, $types, { param($m) $to[$m.Value] })
            if ($run -and $delta -ne 0) {
                $column = $run.Len -ge 2 -or
                          ($i -gt 0 -and (Has-Column $old[$i - 1] $run.End)) -or
                          ($i + 1 -lt $old.Length -and (Has-Column $old[$i + 1] $run.End))
                $len = $run.Len - $delta
                if ($column -and $len -ge 1) {
                    $at  = $run.At + $delta      # (the run moved by what was replaced before it)
                    $new = $new.Substring(0, $at) + (' ' * $len) + $new.Substring($at + $run.Len)
                }
            }
            # A comment at the line's end keeps its column too.
            $grew = $new.Length - $line.Length
            $cm   = [regex]::Match($new, '(?<=\S)( {2,})(?=//)')
            if ($grew -ne 0 -and $cm.Success -and $cm.Length - $grew -ge 1) {
                $new = $new.Substring(0, $cm.Index) + (' ' * ($cm.Length - $grew)) + $new.Substring($cm.Index + $cm.Length)
            }
        }
        if ($new -cne $line) { $changed = $true }
        $out[$i] = $new
    }
    $new = $out -join $eol
    if ($Literals) {
        # Read as the compiler reads it: comments and narrow literals are stepped
        # over whole ("Ctrl+L", "Alt+D" has no wide literal in it), a raw string
        # to its own end, and only a literal with L before it is wrapped.
        $sb = [Text.StringBuilder]::new($new.Length + 1024)
        $n  = $new.Length
        for ($k = 0; $k -lt $n;) {
            $c = $new[$k]
            if ($c -eq '/' -and $k + 1 -lt $n -and $new[$k + 1] -eq '/') {
                $e = $new.IndexOf("`n", $k); if ($e -lt 0) { $e = $n }
                [void]$sb.Append($new, $k, $e - $k); $k = $e; continue
            }
            if ($c -eq '/' -and $k + 1 -lt $n -and $new[$k + 1] -eq '*') {
                $e = $new.IndexOf('*/', $k + 2); $e = if ($e -lt 0) { $n } else { $e + 2 }
                [void]$sb.Append($new, $k, $e - $k); $k = $e; continue
            }
            $wide = $c -eq 'L' -and $k + 1 -lt $n -and ($new[$k + 1] -eq '"' -or $new[$k + 1] -eq "'") -and
                    ($k -eq 0 -or $new[$k - 1] -notmatch '[\w]')
            $at = if ($wide) { $k + 1 } else { $k }
            $q  = $new[$at]
            if ($q -eq '"' -and -not $wide -and $k -gt 0 -and $new[$k - 1] -eq 'R') {
                # R"delim( ... )delim"
                $open = $new.IndexOf('(', $k)
                $end  = ')' + $new.Substring($k + 1, $open - $k - 1) + '"'
                $e = $new.IndexOf($end, $open); $e = if ($e -lt 0) { $n } else { $e + $end.Length }
                [void]$sb.Append($new, $k, $e - $k); $k = $e; continue
            }
            if ($q -eq '"' -or $q -eq "'") {
                # (a digit separator -- 1'000 -- is not a character literal)
                if ($q -eq "'" -and -not $wide -and $k -gt 0 -and $new[$k - 1] -match '[0-9a-fA-F]') { [void]$sb.Append($c); $k++; continue }
                $e = $at + 1
                while ($e -lt $n -and $new[$e] -ne $q -and $new[$e] -ne "`n") { if ($new[$e] -eq '\') { $e++ }; $e++ }
                $e = [Math]::Min($e + 1, $n)
                if ($wide) { [void]$sb.Append('FX_T(').Append($new, $at, $e - $at).Append(')'); $changed = $true }
                else { [void]$sb.Append($new, $k, $e - $k) }
                $k = $e; continue
            }
            [void]$sb.Append($c); $k++
        }
        $new = $sb.ToString()
    }
    if (-not $changed) { continue }
    if ($new -notmatch '#include "src/os\.h"' -and
        ((Split-Path $path -Leaf) -eq 'listing.h' -or $new -notmatch '#include "src/listing\.h"')) {
        $new = ([regex]'(?m)^#include ').Replace($new, "#include `"src/os.h`"$eol$eol#include ", 1)
    }
    [IO.File]::WriteAllText($path, $new)
    "changed  $(Split-Path $path -Leaf)"
}

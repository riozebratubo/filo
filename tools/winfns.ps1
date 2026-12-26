# Lists, per source file, the top-level functions whose bodies use the Windows
# API directly, with the body's line count and the distinct API names found.
# A portability probe: what would sit behind a platform seam.
#
#   pwsh tools\winfns.ps1 [-Files jobs,bridge] [-All]
#   pwsh tools\winfns.ps1 -Files config -Lines        (the lines themselves)
#   pwsh tools\winfns.ps1 -Dir src\win                (another folder's files)
param([string[]]$Files, [switch]$All, [switch]$Lines, [string]$Dir)

# With -Lines: what else marks a line as Windows' (types and constants).
$more = '\b(DWORD|LARGE_INTEGER|ULARGE_INTEGER|WIN32_\w+|ERROR_[A-Z_]+|INVALID_[A-Z_]+|FILE_(ATTRIBUTE|SHARE|FLAG)_\w+|SYSTEMTIME|FILETIME|' +
        'MAX_PATH|S_OK|SUCCEEDED|FAILED|PWSTR|LPCWSTR|ULONGLONG|WCHAR|BOOL|TRUE|FALSE|CSTR_EQUAL|GENERIC_(READ|WRITE)|OPEN_EXISTING)\b'

$win = '\b(HANDLE|HWND|HRESULT|NTSTATUS|HKEY|HDROP|HGLOBAL|HICON|HBITMAP|HMENU|HMONITOR|' +
       'CreateFile\w*|CopyFile\w*|MoveFile\w*|DeleteFile\w*|RemoveDirectory\w*|CreateDirectory\w*|ReplaceFile\w*|' +
       'FindFirst\w+|FindNext\w+|GetFile\w+|SetFile\w+|GetVolume\w+|GetDrive\w+|GetDisk\w+|GetLogical\w+|' +
       'SH[A-Z]\w+|IL[A-Z]\w+|I[A-Z][a-z]\w+(?=\s*\*|>)|Co[A-Z]\w+|Ole\w+|' +
       'GetLastError|SetLastError|Nt[A-Z]\w+|Rtl[A-Z]\w+|DeviceIoControl|ReadDirectoryChangesW|' +
       'ReadFile|WriteFile|CloseHandle|FlushFileBuffers|WaitFor\w+|CreateEvent\w*|SetEvent|CreateThread|' +
       'CreateProcess\w*|OpenProcess|ShellExecute\w*|GetModuleFileName\w*|QueryFullProcessImageName\w*|' +
       'Reg[A-Z]\w+|WNet\w+|NetShare\w+|BCrypt\w+|' +
       'OpenClipboard|CloseClipboard|EmptyClipboard|SetClipboardData|GetClipboardData|RegisterClipboardFormat\w*|' +
       'IsClipboardFormatAvailable|GetClipboardSequenceNumber|DoDragDrop|RegisterDragDrop|RevokeDragDrop|DragQueryFile\w*|' +
       'SendMessage\w*|PostMessage\w*|PostThreadMessage\w*|GetKeyState|GetAsyncKeyState|TrackPopupMenu\w*|' +
       'SetWindow\w+|GetWindow\w+|FindWindow\w*|EnumWindows|SetForegroundWindow|IsWindow\w*|IsIconic|GetForegroundWindow|' +
       'MonitorFrom\w+|GetMonitorInfo\w*|CreateWindow\w*|RegisterClass\w*|DefWindowProc\w*|' +
       'FileTimeTo\w+|SystemTimeTo\w+|TzSpecific\w+|GetTimeZone\w+|GetDateFormat\w*|GetTimeFormat\w*|GetNumberFormat\w*|' +
       'GetLocaleInfo\w*|LCMapString\w*|CompareString\w*|CharUpper\w*|CharLower\w*|FoldString\w*|' +
       'MultiByteToWideChar|WideCharToMultiByte|GetTickCount\w*|QueryPerformance\w+|' +
       'GetEnvironmentVariable\w*|ExpandEnvironmentStrings\w*|GetTempPath\w*|GetCurrentProcessId|GetCurrentThreadId|' +
       'GetLongPathName\w*|GetShortPathName\w*|GetFullPathName\w*|GetFinalPathName\w*|' +
       'GlobalAlloc|GlobalLock|GlobalUnlock|GlobalFree|LocalFree|' +
       'CreateMutex\w*|CreateFileMapping\w*|MapViewOfFile\w*|CreateNamedPipe\w*|CreateIoCompletionPort|' +
       'GetQueuedCompletionStatus\w*|CancelIo\w*|GetOverlappedResult\w*|' +
       'GetSystemInfo|GlobalMemoryStatusEx|GetProcessMemoryInfo|SetThreadPriority|SetThreadExecutionState|' +
       'PropVariant\w+|InitPropVariant\w+|VariantClear|SysFreeString|SysAllocString)\b'

$src = if ($Dir) { $Dir } else { Join-Path $PSScriptRoot '..\src' }
$list = Get-ChildItem $src -Filter *.cpp
if ($Files) { $Files = $Files | ForEach-Object { $_ -split ',' } }
if ($Files) { $list = $list | Where-Object { $Files -contains $_.BaseName } }

foreach ($f in $list) {
    $l = Get-Content $f.FullName
    $fns = @()
    $in = $false; $start = 0; $name = ''
    for ($i = 0; $i -lt $l.Count; $i++) {
        $x = $l[$i]
        if (-not $in -and $x -match '^\{') {
            $in = $true; $start = $i
            # The signature: the nearest line above that is not blank or a comment.
            $j = $i - 1
            while ($j -gt 0 -and ($l[$j] -match '^\s*$' -or $l[$j] -match '^\s+')) { $j-- }
            $name = $l[$j].Trim()
            if ($name.Length -gt 110) { $name = $name.Substring(0, 110) }
        }
        elseif ($in -and $x -match '^\}') {
            $in = $false
            # (the code only: a comment may name what the code no longer calls)
            $body = ($l[($start + 1)..($i - 1)] | ForEach-Object { $_ -replace '(^|\s)//.*$', '' }) -join "`n"
            $apis = [regex]::Matches($body, $win) | ForEach-Object { $_.Value } | Sort-Object -Unique
            $fns += [pscustomobject]@{ Name = $name; Lines = $i - $start - 1; Apis = $apis; From = $j + 1; To = $i + 1 }
        }
    }
    $w = $fns | Where-Object { $_.Apis.Count -gt 0 }
    "=== {0}: {1} functions, {2} use the Windows API ({3} of {4} body lines)" -f $f.BaseName, $fns.Count, $w.Count,
        ($w | Measure-Object Lines -Sum).Sum, ($fns | Measure-Object Lines -Sum).Sum
    $show = if ($All) { $fns } else { $w }
    if ($Lines) {
        # Only the lines that use the API, each with its number, under its function.
        foreach ($fn in $w) {
            "  {0}  ({1}..{2})" -f $fn.Name, $fn.From, $fn.To
            for ($k = $fn.From; $k -lt $fn.To; $k++) {
                if ($l[$k - 1] -match $win -or $l[$k - 1] -match $more) { "    {0,5}: {1}" -f $k, $l[$k - 1].Trim() }
            }
        }
        continue
    }
    foreach ($fn in ($show | Sort-Object Lines -Descending)) {
        "  {0,5}  {1}" -f $fn.Lines, $fn.Name
        if ($fn.Apis.Count) { "         -> " + (($fn.Apis | Select-Object -First 14) -join ' ') }
    }
}

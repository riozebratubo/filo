# The split of src\bridge.cpp (M1d of the multiplatform plan), as it was done:
# the record of the edit, not a tool to run again. What Windows alone has --
# the one-instance mutex and the window a second Filo talks to, the device and
# volume notices (a drive asked to go), the bin's notices, the shares of a
# server, the shell's type names, a file opened by the shell, a shortcut's
# target, the folder picker, the windows' order -- goes to
# src\win\bridge_win.cpp, the long blocks as they were written; what the shared
# file asks is declared in src\bridge_os.h (written by hand, beside this).
#
#   pwsh tools\bridge-split.ps1        (from a tree where src\bridge.cpp is still whole)
$ErrorActionPreference = 'Stop'
$filo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$path = Join-Path $filo 'src\bridge.cpp'
$text = [IO.File]::ReadAllText($path)
if ($text -notmatch 'LRESULT CALLBACK ipc_proc') { throw 'src\bridge.cpp is split already' }
$eol  = if ($text.Contains("`r`n")) { "`r`n" } else { "`n" }
$l    = [Collections.Generic.List[string]]::new([string[]]($text -split "`r?`n"))

# The lines from the first matching `from` to the one before the next matching `until`, taken out.
function Cut([string]$from, [string]$until, [string[]]$put = @()) {
    $a = -1; $b = -1
    for ($i = 0; $i -lt $l.Count; $i++) { if ($l[$i] -cmatch $from) { $a = $i; break } }
    if ($a -lt 0) { throw "nothing matches $from" }
    for ($i = $a + 1; $i -lt $l.Count; $i++) { if ($l[$i] -cmatch $until) { $b = $i; break } }
    if ($b -lt 0) { throw "nothing matches $until after $from" }
    $cut = $l.GetRange($a, $b - $a).ToArray()
    $l.RemoveRange($a, $b - $a)
    if ($put.Count) { $l.InsertRange($a, [string[]]$put) }
    return ,$cut
}
# One line that is exactly `old` (its indent aside) becomes `new` lines.
function Line([string]$old, [string[]]$new) {
    $at = @(for ($i = 0; $i -lt $l.Count; $i++) { if ($l[$i].Trim() -ceq $old) { $i } })
    if ($at.Count -ne 1) { throw "$($at.Count) lines are: $old" }
    $indent = $l[$at[0]].Substring(0, $l[$at[0]].Length - $l[$at[0]].TrimStart().Length)
    $l.RemoveAt($at[0])
    $l.InsertRange($at[0], [string[]]@($new | ForEach-Object { if ($_) { $indent + $_ } else { $_ } }))
}
# Part of a cut: from the first line matching `from` to the one before the next matching `until`.
function Part([string[]]$of, [string]$from, [string]$until) {
    $a = -1; $b = -1
    for ($i = 0; $i -lt $of.Count; $i++) { if ($of[$i] -cmatch $from) { $a = $i; break } }
    if ($a -lt 0) { throw "part: nothing matches $from" }
    for ($i = $a + 1; $i -lt $of.Count; $i++) { if ($of[$i] -cmatch $until) { $b = $i; break } }
    if ($b -lt 0) { throw "part: nothing matches $until after $from" }
    return ,[string[]]$of[$a..($b - 1)]
}
# Lines with `n` spaces less in front.
function Dedent([string[]]$of, [int]$n) {
    return ,[string[]]@($of | ForEach-Object { if ($_.Length -ge $n -and $_.Substring(0, $n).Trim() -eq '') { $_.Substring($n) } else { $_ } })
}
# In a cut: the one line that is exactly `old` becomes `new` (same indent).
function Swap([string[]]$of, [string]$old, [string[]]$new) {
    $out = [Collections.Generic.List[string]]::new(); $n = 0
    foreach ($x in $of) {
        if ($x.Trim() -ceq $old) {
            $n++
            $indent = $x.Substring(0, $x.Length - $x.TrimStart().Length)
            foreach ($y in $new) { $out.Add($(if ($y) { $indent + $y } else { $y })) }
        } else { $out.Add($x) }
    }
    if ($n -ne 1) { throw "swap: $n lines are: $old" }
    return ,[string[]]$out.ToArray()
}
function Trimmed([string[]]$of) {   # without the blank lines at its end
    $n = $of.Count
    while ($n -gt 0 -and $of[$n - 1] -eq '') { $n-- }
    return ,[string[]]$of[0..($n - 1)]
}

# ---- out of the shared file ---------------------------------------------------------

# The includes: Windows' own go, the seam's header comes.
[void](Cut '^#ifndef NOMINMAX$' '^#include <algorithm>$')
Line '#include "src/bridge.h"' @('#include "src/bridge.h"', '#include "src/bridge_os.h"')

$since = Cut '^double since_process_ms\(\)$' '^void tmark\(const char\* what\)$' @('using sys::since_process_ms;', '')

# The windows and handles the system's notices come through.
Line 'HWND                                           g_ipc = nullptr;' @()
Line 'HANDLE                                         g_one = nullptr;   // the mutex that says a Filo is running' @()
Line 'HANDLE                                         g_device_notify = nullptr;   // drives coming and going (ipc_proc)' @()
Line 'HANDLE                                         g_wpd_notify    = nullptr;   // phones and cameras coming and going' @()
$media = Cut '^// A hidden top-level window for what the system only broadcasts' '^dil::TimerHandle\s+g_drives_soon;$'
Line 'const UINT                                     kBinChanged = WM_APP + 0x31;' @()
Line 'ULONG                                          g_bin_notify = 0;' @()
Line '// The Recycle Bin changed (the shell says so, SHChangeNotifyRegister): the' @('// The Recycle Bin changed (the system says so, bin_changed()): the')
$ipcnames = Cut '^std::wstring\s+g_ipc_class = ' '^// The list shows what a walk of the subfolders found'

$shares = Cut '^// A server.s shares as a listing of folders' '^// Whether new items can be made in `path`' @('using sys::enumerate_shares;', '')

# The shell's name for a kind of file: the cache stays, the asking goes.
$typeask = Cut '^    // The shell wants an apartment on the asking thread' '^    if \(name\.empty\(\)\)$' @('    std::wstring name = sys::type_name(key, dir);')

$open = Cut '^// The shell may take its time \(a slow handler' '^// ---- drives ---' @('using sys::shell_open;', '')

# The drives' list: which there are, and what each says of itself.
$roots = Cut '^        std::vector<std::wstring> roots;$' '^        auto kind_name = ' @('        const std::vector<std::wstring> roots = sys::roots();')
Line 'auto kind_name = [](UINT type) {' @('auto kind_name = [](uint32_t type) {')
Line 'return type == DRIVE_REMOVABLE ? L"Removable Disk"' @('return type == os::kDriveRemovable ? L"Removable Disk"')
Line ': type == DRIVE_REMOTE    ? L"Network Drive"' @(': type == os::kDriveRemote    ? L"Network Drive"')
Line ': type == DRIVE_CDROM     ? L"CD Drive"' @(': type == os::kDriveDisc      ? L"CD Drive"')
Line ': L"Local Disk";' @('    : L"Local Disk";')
Line 'std::vector<UINT> types;' @('std::vector<uint32_t> types;')
Line 'const UINT type = ::GetDriveTypeW(d.c_str());' @('const uint32_t type = os::drive_type(d);')
Line 'if (type == DRIVE_NO_ROOT_DIR)' @('if (type == os::kDriveNone)')
Line 'const UINT         type = types[i];' @('const uint32_t     type = types[i];')
$facts = Cut '^                wchar_t        label\[MAX_PATH \+ 1\] = L"";$' '^                const std::wstring name = has && label\[0\]' @(
    '                std::wstring   label;',
    '                bool           sized = false;',
    '                uint64_t       avail = 0, total = 0;',
    '                const bool     has   = sys::drive_facts(d, label, sized, avail, total);')
Line 'const std::wstring name = has && label[0] ? std::wstring(label) : std::wstring(kind_name(type));' @(
    'const std::wstring name = has && !label.empty() ? label : std::wstring(kind_name(type));')
Line 'if (sized && total.QuadPart > 0) {' @('if (sized && total > 0) {')
Line 'r.free = format_size_as((int64_t)avail.QuadPart, format) + " free of " +' @('r.free = format_size_as((int64_t)avail, format) + " free of " +')
Line 'format_size_as((int64_t)total.QuadPart, format);' @('format_size_as((int64_t)total, format);')
Line 'r.used = 1.0 - (double)avail.QuadPart / (double)total.QuadPart;' @('r.used = 1.0 - (double)avail / (double)total;')

Line 'std::wstring home_path();' @('using sys::home_path;')

# A drive asked to go: all of it but the windows watched again, which stays
# and is told through the events.
$vol1 = Cut '^// ---- a drive asked to go ---' '^// The windows on drive `d` whose watch ended'
$vol2 = Cut '^void volume_wait_arm\(wchar_t d\);$' '^// The folder Filo was started in \(leave_start_folder'
$proc = Part $vol2 '^// ---- one Filo for every window ---' '^\}$'
$vol2 = [string[]]$vol2[0..($vol2.Count - $proc.Count - 3)]   # (the procedure, its closing brace and the blank after it)
$clip = Dedent (Part $proc '^        ui::Fx::set_canPaste\(ops::clip_has_files\(\)\);$' '^        return 0;$') 4
$devs = Dedent (Part $proc '^        // A phone or camera \(GUID_DEVINTERFACE_WPD\) too' '^        return TRUE;$') 4
$devs = Swap $devs 'watch_volumes();   // a drive that came is registered for its "asked to go" notices' @(
    'sys::watch_volumes();   // a drive that came is registered for its "asked to go" notices')
$bin  = Dedent (Part $proc '^        // A delete of many items says so for each' '^        return 0;$') 4
$at = $l.IndexOf('// The folder Filo was started in (leave_start_folder()): what a relative path')
if ($at -lt 0) { throw 'the start folder''s comment' }
$l.InsertRange($at, [string[]](@(
    '// ---- what the system says (src/bridge_os.h''s Events) -------------------------------',
    '',
    '// Something was put on the clipboard.',
    'void clipboard_changed()',
    '{') + $clip + @(
    '}',
    '',
    '// A volume came or went (a USB stick, a card, a disk image): the trees''',
    '// drives and the Storage section follow -- once, a moment later, since a',
    '// device says so several times over.',
    'void volumes_changed()',
    '{') + $devs + @(
    '}',
    '',
    '// What the Recycle Bin holds changed.',
    'void bin_changed()',
    '{') + $bin + @(
    '}',
    '',
    '// Another Filo was started: this one opens its window.',
    'void open_asked(const std::string& path)',
    '{',
    '    dil::post([path] { request_window(path); });',
    '}',
    '')))

$leave = Cut '^// Filo.s current folder is the system.s from here on' '^// The folder named on the command line'

# Filo ends: what start() asked of the system is let go of.
$stop = Cut '^    if \(g_device_notify\)$' '^    dil::app_window::quit\(\);$' @('    sys::stop_listening();')

$homefn = Cut '^// The user.s own folder, as the system knows it' '^\} // namespace$'

# start(): being the instance, and listening.
Line 'leave_start_folder();   // (before argument_path(), which reads what it kept)' @(
    'g_start_dir = sys::leave_start_folder();   // (before argument_path(), which reads what it kept)')
[void](Cut '^        if \(a\.compare\(0, 11, "--instance="\) == 0 && a\.size\(\) > 11\) \{$' '^    // The Filo that is the instance owns the mutex' @(
    '        if (a.compare(0, 11, "--instance=") == 0 && a.size() > 11)',
    '            sys::name_instance(widen(a.substr(11)));'))
$inst = Cut '^    // The Filo that is the instance owns the mutex' '^    WNDCLASSW wc\{\};$' @(
    '    // Another Filo is up (or coming up): it opens the window, and this one ends.',
    '    if (!sys::be_the_instance([] { return narrow(argument_path()); }))',
    '        return false;')
$listen = Cut '^    WNDCLASSW wc\{\};$' '^    // A device.s item set aside by a copy over it that broke off' @(
    '    // What the system says from here on: a second Filo''s path, the clipboard,',
    '    // volumes and devices coming and going, the bin, a drive asked to go.',
    '    {',
    '        sys::Events e;',
    '        e.open      = &open_asked;',
    '        e.clipboard = &clipboard_changed;',
    '        e.devices   = &volumes_changed;',
    '        e.bin       = &bin_changed;',
    '        e.rewatch   = &rewatch_windows;',
    '        sys::listen(e);',
    '    }')
$broad = Cut '^    // \.\.\.and media in a reader that stays: broadcast' '^    // No job running any more: the drives are as full' @(
    '    // ...and media in a reader that stays, and the Recycle Bin''s changes.',
    '    sys::listen_broadcasts();')
Line '::AddClipboardFormatListener(g_ipc);' @('sys::listen_clipboard();')

# Which window was used last.
$front = Cut '^    // Each window.s HWND, then the desktop.s windows from the top down' '^// The windows a saved session asked for' @(
    '    // Each window''s own, then which of them the desktop has on top: the',
    '    // one used last (activating a window puts it on top).',
    '    std::vector<void*>       mine;',
    '    std::vector<const Pane*> whose;',
    '    for (const auto& it : g_panes)',
    '        if (closing || !it.second->closed)',
    '            if (void* const h = pane_hwnd(it.first)) {',
    '                mine.push_back(h);',
    '                whose.push_back(it.second.get());',
    '            }',
    '    const int at = sys::last_used(mine);',
    '    return at >= 0 ? whose[(size_t)at]->slot : -1;',
    '}',
    '')

$link = Cut '^// What a shortcut points to \(""' '^// Where a device.s files are copied to be opened' @('using sys::link_target;', '')
[void](Cut '^        const HRESULT      co     = ::CoInitializeEx' '^        const DWORD attrs  = target\.empty\(\)' @(
    '        const std::wstring target = link_target(file);'))

$native = Cut '^    for \(const dil::desktop::win32::NativeWin\* nw : ' '^\}$' @('    return sys::native_window(p->window);')
Line '// The pane''s own window (an HWND), null when it has none (any more).' @(
    '// The pane''s own window (the system''s), null when it has none (any more).')

[void](Cut '^    POINT at\{ \(LONG\)x, \(LONG\)y \};$' '^        shell_menu\(pane, rows\);$' @(
    '    int         sx = 0, sy = 0;',
    '    void* const w  = pane_hwnd(pane);',
    '    if (!w || !sys::to_screen(w, x, y, sx, sy)) {'))
Line 'shell::context_menu_at(paths_of(*p, rows), p->path, shift_down(), at.x, at.y, [] { reread_unwatched(); },' @(
    'shell::context_menu_at(paths_of(*p, rows), p->path, shift_down(), sx, sy, [] { reread_unwatched(); },')
Line 'bool shift_down() { return (::GetKeyState(VK_SHIFT) & 0x8000) != 0; }' @('bool shift_down() { return sys::shift_down(); }')
Line 'bool ctrl_down() { return (::GetKeyState(VK_CONTROL) & 0x8000) != 0; }' @('bool ctrl_down() { return sys::ctrl_down(); }')

$pick = Cut '^        const HWND owner = \(HWND\)pane_hwnd\(pane\);$' '^            if \(!picked\.empty\(\)\)$' @(
    '        void* const owner = pane_hwnd(pane);',
    '        std::thread([pane, zip_path, dir, owner] {',
    '            const std::wstring picked = sys::pick_folder(owner, L"Extract to", dir);')

# What is left names Windows' numbers by src/os.h's words (the code, not the comments).
$words = [ordered]@{
    'INVALID_FILE_ATTRIBUTES' = 'os::kAttrNone';         'FILE_ATTRIBUTE_DIRECTORY' = 'os::kAttrDir'
    'FILE_ATTRIBUTE_REPARSE_POINT' = 'os::kAttrLink';    'FILE_ATTRIBUTE_HIDDEN' = 'os::kAttrHidden'
    'FILE_ATTRIBUTE_SYSTEM' = 'os::kAttrSystem';         'FILE_ATTRIBUTE_READONLY' = 'os::kAttrReadOnly'
    'FILE_ATTRIBUTE_ARCHIVE' = 'os::kAttrArchive';       'FILE_ATTRIBUTE_COMPRESSED' = 'os::kAttrCompressed'
    'FILE_ATTRIBUTE_ENCRYPTED' = 'os::kAttrEncrypted'
    'ERROR_FILE_NOT_FOUND' = 'os::err::not_found';       'ERROR_PATH_NOT_FOUND' = 'os::err::path_not_found'
    'ERROR_NOT_READY' = 'os::err::not_ready';            'ERROR_DEVICE_NOT_CONNECTED' = 'os::err::unplugged'
    'ERROR_GEN_FAILURE' = 'os::err::failure';            'ERROR_INVALID_NAME' = 'os::err::bad_name'
    'ERROR_BAD_NETPATH' = 'os::err::bad_net_path';       'ERROR_BAD_NET_NAME' = 'os::err::bad_net_name'
    'ERROR_INVALID_DRIVE' = 'os::err::bad_drive';        'ERROR_BAD_PATHNAME' = 'os::err::bad_path'
    'ERROR_ALREADY_EXISTS' = 'os::err::exists';          'ULONGLONG' = 'uint64_t'
    'DWORD' = 'uint32_t'
}
for ($i = 0; $i -lt $l.Count; $i++) {
    $x = $l[$i]
    $c = $x.IndexOf('//')
    $code = if ($c -ge 0) { $x.Substring(0, $c) } else { $x }
    $rest = if ($c -ge 0) { $x.Substring($c) } else { '' }
    $new  = $code
    foreach ($k in $words.Keys) { $new = [regex]::Replace($new, "\b$k\b", $words[$k]) }
    if ($new -cne $code) { $l[$i] = $new + $rest }
}

[IO.File]::WriteAllText($path, ($l -join $eol))

# ---- the Windows file ------------------------------------------------------------------

# The procedure the notices come to: what the bridge does about each is the events'.
$notice = Part $proc '^    // A registered volume asked to go, staying or gone' '^    if \(msg == WM_CLIPBOARDUPDATE\) \{$'
$stop  = Swap $stop 'for (auto& w : g_volume_waits)' @('for (auto& w : g_volume_waits)')   # (as it was: checked to be there)
$vol1  = Swap $vol1 'void rewatch_windows(wchar_t d);' @()
$watchall = Part $vol1 '^// Every local drive there is now registered' '^// Its watches go back'
$wa = [Array]::IndexOf($vol1, $watchall[0])
if ($wa -lt 0) { throw 'watch_volumes() in the cut' }
$vol1  = [string[]]($vol1[0..($wa - 1)] + $vol1[($wa + $watchall.Count)..($vol1.Count - 1)])
$vol1  = Swap $vol1 'rewatch_windows(d);' @('if (g_events.rewatch)', '    g_events.rewatch(d);')
$inst  = Swap $inst 'const std::string path = narrow(argument_path());' @('const std::string path = ask_path();')
$listen = Trimmed $listen
$broad = Swap (Trimmed $broad) 'mc.hInstance     = wc.hInstance;' @('mc.hInstance     = ::GetModuleHandleW(nullptr);')
$pickbody = Dedent (Part $pick '^            const HRESULT co = ::CoInitializeEx' '^            if \(SUCCEEDED\(co\)\)$') 8
$pickbody = Swap $pickbody 'd->SetTitle(L"Extract to");' @('d->SetTitle(title);')
$pickbody = Swap $pickbody 'if (SUCCEEDED(d->Show(owner))) {' @('if (SUCCEEDED(d->Show((HWND)owner))) {')
$linkfn = Swap (Trimmed $link) 'std::wstring link_target(const std::wstring& file)' @('std::wstring shortcut_target(const std::wstring& file)')
$typebody = Swap (Trimmed $typeask) 'std::wstring       name;' @('std::wstring       name;')
$rootsbody = Dedent (Part $roots '^            wchar_t     all\[512\];$' '^        \}$') 8
$factsbody = Dedent $facts 12

$w = @(
    '// The system''s half of the bridge on Windows -- see src/bridge_os.h: the one',
    '// Filo and the window a second one talks to, the notices of drives, devices,',
    '// the clipboard and the bin, a drive asked to go, a server''s shares, the',
    '// shell''s names and its opening of a file, the windows'' order. Each is the',
    '// code src/bridge.cpp had, moved.',
    '',
    '#include "src/bridge_os.h"',
    '',
    '#include "src/listing.h"',
    '#include "src/ops.h"',
    '#include "src/tree.h"',
    '#include "src/watch.h"',
    '',
    '#include "dil/runtime/dil.h"',
    '#include "dil/runtime/dil_after.h"',
    '',
    '#ifndef NOMINMAX',
    '#define NOMINMAX',
    '#endif',
    '#include <windows.h>',
    '#include <dbt.h>',
    '#include <lm.h>   // NetShareEnum: a server''s shares (\\server)',
    '#include <objbase.h>',
    '#include <shellapi.h>',
    '#include <shlobj.h>',
    '#include <shobjidl.h>',
    '',
    '#include "dil/support/dil_desktop_win32.h"',
    '',
    '#include <cwchar>',
    '#include <string>',
    '#include <thread>',
    '#include <unordered_map>',
    '#include <vector>',
    '',
    'namespace fx {',
    'namespace bridge {',
    'namespace sys {',
    '',
    'namespace {',
    '',
    'Events                                         g_events;',
    'HWND                                           g_ipc = nullptr;',
    'HANDLE                                         g_one = nullptr;   // the mutex that says a Filo is running',
    'HANDLE                                         g_device_notify = nullptr;   // drives coming and going (ipc_proc)',
    'HANDLE                                         g_wpd_notify    = nullptr;   // phones and cameras coming and going'
) + $media + @(
    '// The Recycle Bin changed (the shell says so, SHChangeNotifyRegister): said',
    '// to the bridge, whose windows showing it read it again.',
    'const UINT                                     kBinChanged = WM_APP + 0x31;',
    'ULONG                                          g_bin_notify = 0;',
    ''
) + (Trimmed $ipcnames) + @(
    '',
    ''
) + (Trimmed $vol1) + @('') + (Trimmed $vol2) + @(
    '',
    '// ---- one Filo for every window ------------------------------------------------',
    '',
    'LRESULT CALLBACK ipc_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)',
    '{'
) + $notice + @(
    '    if (msg == WM_CLIPBOARDUPDATE) {',
    '        if (g_events.clipboard)',
    '            g_events.clipboard();',
    '        return 0;',
    '    }',
    '    // A volume came or went (a USB stick, a card, a disk image), a phone or',
    '    // a camera (GUID_DEVINTERFACE_WPD) too.',
    '    if (msg == WM_DEVICECHANGE && (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE)) {',
    '        if (g_events.devices)',
    '            g_events.devices();',
    '        return TRUE;',
    '    }',
    '    if (msg == kBinChanged) {',
    '        LONG             event = 0;',
    '        PIDLIST_ABSOLUTE* ids  = nullptr;',
    '        if (HANDLE lock = ::SHChangeNotification_Lock((HANDLE)wp, (DWORD)lp, &ids, &event))',
    '            ::SHChangeNotification_Unlock(lock);',
    '        if (g_events.bin)',
    '            g_events.bin();',
    '        return 0;',
    '    }',
    '    if (msg == WM_COPYDATA) {',
    '        const COPYDATASTRUCT* cds = (const COPYDATASTRUCT*)lp;',
    '        if (cds && cds->dwData == kIpcOpen) {',
    '            const std::string path = cds->cbData > 1 && cds->lpData',
    '                                         ? std::string((const char*)cds->lpData, (size_t)cds->cbData - 1)',
    '                                         : std::string();',
    '            if (g_events.open)',
    '                g_events.open(path);',
    '            return TRUE;',
    '        }',
    '    }',
    '    return ::DefWindowProcW(w, msg, wp, lp);',
    '}',
    ''
) + (Trimmed $linkfn) + @(
    '',
    '} // namespace',
    ''
) + (Trimmed $watchall) + @(
    '',
    'void name_instance(const PathStr& name)',
    '{',
    '    g_ipc_class += L"-" + name;',
    '    kIpcClass = g_ipc_class.c_str();',
    '}',
    '',
    'bool be_the_instance(const std::function<std::string()>& ask_path)',
    '{'
) + (Trimmed $inst) + @(
    '    return true;',
    '}',
    '',
    'void listen(const Events& e)',
    '{',
    '    g_events = e;'
) + $listen + @(
    '}',
    '',
    'void listen_broadcasts()',
    '{'
) + $broad + @(
    '}',
    '',
    'void listen_clipboard()',
    '{',
    '    // Whether there are files to paste, kept up to date by the system.',
    '    ::AddClipboardFormatListener(g_ipc);',
    '}',
    '',
    'void stop_listening()',
    '{'
) + $stop + @(
    '}',
    ''
) + (Trimmed $since) + @(
    ''
) + (Trimmed $leave)[0..4] + @(
    'PathStr leave_start_folder()',
    '{',
    '    std::wstring         start;',
    '    std::vector<wchar_t> buf(32768, L''\0'');',
    '    const DWORD          n = ::GetCurrentDirectoryW((DWORD)buf.size(), buf.data());',
    '    if (n > 0 && n < buf.size())',
    '        start.assign(buf.data(), n);',
    '    wchar_t     sys[MAX_PATH];',
    '    const UINT  k = ::GetSystemDirectoryW(sys, MAX_PATH);',
    '    if (k > 0 && k < MAX_PATH)',
    '        ::SetCurrentDirectoryW(sys);',
    '    return start;',
    '}',
    ''
) + (Trimmed $homefn) + @(
    ''
) + (Trimmed $shares) + @(
    '',
    'std::vector<PathStr> roots()',
    '{',
    '    std::vector<std::wstring> roots;'
) + $rootsbody + @(
    '    return roots;',
    '}',
    '',
    'bool drive_facts(const PathStr& d, PathStr& name, bool& sized_out, uint64_t& avail_out, uint64_t& total_out)',
    '{'
) + $factsbody + @(
    '    name      = label;',
    '    sized_out = sized != FALSE;',
    '    avail_out = avail.QuadPart;',
    '    total_out = total.QuadPart;',
    '    return has != FALSE;',
    '}',
    '',
    '// USEFILEATTRIBUTES: the file itself is never touched.',
    'PathStr type_name(const PathStr& key, bool dir)',
    '{'
) + $typebody + @(
    '    return name;',
    '}',
    ''
) + (Trimmed $open) + @(
    '',
    'PathStr link_target(const PathStr& file)',
    '{',
    '    const HRESULT      co     = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);',
    '    const std::wstring target = shortcut_target(file);',
    '    if (SUCCEEDED(co))',
    '        ::CoUninitialize();',
    '    return target;',
    '}',
    '',
    'PathStr pick_folder(void* owner, const Char* title, const PathStr& dir)',
    '{'
) + $pickbody + @(
    '    if (SUCCEEDED(co))',
    '        ::CoUninitialize();',
    '    return picked;',
    '}',
    '',
    'void* native_window(const void* window)',
    '{'
) + (Swap $native 'if (nw && !nw->dead && nw->hwnd && nw->w && (const void*)nw->w == p->window)' @(
        'if (nw && !nw->dead && nw->hwnd && nw->w && (const void*)nw->w == window)')) + @(
    '}',
    '',
    '// The desktop''s windows from the top down: the first of `windows` is the one',
    '// used last (activating a window puts it on top).',
    'int last_used(const std::vector<void*>& windows)',
    '{',
    '    int iconic = -1;',
    '    for (HWND h = ::GetTopWindow(nullptr); h; h = ::GetWindow(h, GW_HWNDNEXT))',
    '        for (size_t i = 0; i < windows.size(); ++i)',
    '            if ((HWND)windows[i] == h) {',
    '                if (!::IsIconic(h))',
    '                    return (int)i;',
    '                if (iconic < 0)',
    '                    iconic = (int)i;',
    '            }',
    '    return iconic;',
    '}',
    '',
    'bool to_screen(void* window, double x, double y, int& sx, int& sy)',
    '{',
    '    POINT at{ (LONG)x, (LONG)y };',
    '    if (!::ClientToScreen((HWND)window, &at))',
    '        return false;',
    '    sx = at.x;',
    '    sy = at.y;',
    '    return true;',
    '}',
    '',
    'bool shift_down() { return (::GetKeyState(VK_SHIFT) & 0x8000) != 0; }',
    'bool ctrl_down() { return (::GetKeyState(VK_CONTROL) & 0x8000) != 0; }',
    '',
    '} // namespace sys',
    '} // namespace bridge',
    '} // namespace fx',
    '')
[IO.File]::WriteAllText((Join-Path $filo 'src\win\bridge_win.cpp'), ($w -join $eol))
"src\bridge.cpp: $($l.Count) lines; src\win\bridge_win.cpp: $($w.Count) lines"

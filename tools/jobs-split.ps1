# The split of src\jobs.cpp (M1d of the multiplatform plan), as it was done: the
# record of the edit, not a tool to run again. What Windows alone has -- its
# file engine (IFileOperation) and the sink it reports to, the properties
# written through handles (compression, encryption, the cloud pin), the look
# at another process, the window in front -- goes to src\win\jobs_shell.cpp as
# it was written; the job's records and the few functions both halves use are
# declared in src\jobs_impl.h; the shared file names the engine's flags and
# errors by that header's words.
#
#   pwsh tools\jobs-split.ps1        (from a tree where src\jobs.cpp is still whole)
$ErrorActionPreference = 'Stop'
$filo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$path = Join-Path $filo 'src\jobs.cpp'
$text = [IO.File]::ReadAllText($path)
if ($text -notmatch 'class Sink final') { throw 'src\jobs.cpp is split already' }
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
    return $cut
}
# One line that is exactly `old` (its indent aside) becomes `new` lines.
function Line([string]$old, [string[]]$new) {
    $at = @(for ($i = 0; $i -lt $l.Count; $i++) { if ($l[$i].Trim() -ceq $old) { $i } })
    if ($at.Count -ne 1) { throw "$($at.Count) lines are: $old" }
    $indent = $l[$at[0]].Substring(0, $l[$at[0]].Length - $l[$at[0]].TrimStart().Length)
    $l.RemoveAt($at[0])
    $l.InsertRange($at[0], [string[]]@($new | ForEach-Object { if ($_) { $indent + $_ } else { $_ } }))
}

# ---- out of the shared file ---------------------------------------------------------
$types   = Cut '^using Clock = ' '^std::vector<std::shared_ptr<Job>> g_jobs;'
$errtext = Cut '^std::wstring error_text\(HRESULT hr\)' '^std::string count_text'
$items   = Cut '^std::wstring path_of\(IShellItem' '^// ---- on the job.s thread'
$cancel  = Cut '^const HRESULT kCancel = ' '^// Filo is ending \(shutdown'
$engine  = Cut '^// What the engine says as it works' '^// A copy or move by Filo.s own engine \(src/fastops.h\), its clashes settled'
$consts  = Cut '^// What SetFileAttributesW takes; the rest' '^FILETIME ft\(uint64_t v\)'
$ft      = Cut '^FILETIME ft\(uint64_t v\)' '^journal::Meta read_meta'
$meta    = Cut '^// CfSetPinState \(cldapi.dll' '^// The items, and with .deep. everything inside'
$alive   = Cut '^bool filo_alive\(unsigned long pid\)' '^// The copies and moves of Filo.s own engine cut off'

# The functions both halves call leave the file's unnamed namespace for the
# header's: each as it is, between a close and an open.
function Share([string]$from, [string]$until) {
    $a = -1; $b = -1
    for ($i = 0; $i -lt $l.Count; $i++) { if ($l[$i] -cmatch $from) { $a = $i; break } }
    if ($a -lt 0) { throw "nothing matches $from" }
    for ($i = $a + 1; $i -lt $l.Count; $i++) { if ($l[$i] -cmatch $until) { $b = $i; break } }
    if ($b -lt 0) { throw "nothing matches $until after $from" }
    while ($l[$b - 1] -eq '') { $b-- }
    $l.InsertRange($b, [string[]]@('', '} // namespace impl', 'namespace {'))
    $l.InsertRange($a, [string[]]@('} // namespace', 'namespace impl {', ''))
}
Share '^std::wstring upper\(std::wstring s\)$' '^bool same\('
Share '^std::wstring join\(const std::wstring& dir, const std::wstring& name\)$' '^std::string time_text'
Share '^// "1 item was no longer there"' '^// "1 folder could not be read"'
Share '^// Where a paused job waits' '^// Filo is ending \(shutdown'
Share '^// A folder of the job.s is about to be renamed or removed' '^// How Filo.s own engine \(src/fastops.h\) steers'
Line 'std::wstring upper(std::wstring s);' @()
Line 'std::wstring join(const std::wstring& dir, const std::wstring& name);' @()

# The window in front, and the engine's thread.
$at = $l.IndexOf('    const HWND fg = ::GetForegroundWindow();')
if ($at -lt 0 -or $l[$at + 4].Trim() -cne 'j->owner = pid == os::pid() ? fg : nullptr;') { throw 'submit(): the owner window' }
$l.RemoveRange($at, 5); $l.Insert($at, '    j->owner = sys::front_window();')
Line 'const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);' @('const bool    co = sys::thread_begin();')
$at = $l.IndexOf('    if (SUCCEEDED(co))')
if ($at -lt 0 -or $l[$at + 1].Trim() -cne '::CoUninitialize();') { throw 'run(): the thread''s end' }
$l.RemoveRange($at, 2); $l.Insert($at, '    sys::thread_end(co);')

# The includes.
$at = $l.IndexOf('#ifndef NOMINMAX')
if ($at -lt 0 -or $l[$at + 8] -cne '#include <winioctl.h>') { throw 'the Windows includes' }
$l.RemoveRange($at, 10)
$at = $l.IndexOf('#include "src/jobs.h"'); $l.InsertRange($at + 1, [string[]]@('', '#include "src/jobs_impl.h"'))
$at = $l.IndexOf('namespace jobs {'); $l.InsertRange($at + 1, [string[]]@('', 'using namespace impl;'))

# The engine's flags and errors by the header's names (code only: comments stay as written).
$flag = [ordered]@{ 'FOFX_ADDUNDORECORD' = 'sys::kOpUndoRecord'; 'FOFX_RECYCLEONDELETE' = 'sys::kOpRecycle'; 'FOFX_PRESERVEFILEEXTENSIONS' = 'sys::kOpKeepExtensions'
                    'FOF_NOCONFIRMATION' = 'sys::kOpNoConfirm'; 'FOF_NOCONFIRMMKDIR' = 'sys::kOpMakeFolders'; 'FOF_RENAMEONCOLLISION' = 'sys::kOpKeepBoth'
                    'FOF_ALLOWUNDO' = 'sys::kOpAllowUndo'; 'FOF_WANTNUKEWARNING' = 'sys::kOpWarnForGood'; 'FOF_SILENT' = 'sys::kOpSilent'
                    'HRESULT_FROM_WIN32' = 'sys::hr_of'; '(HRESULT)o.fatal' = '(long)o.fatal' }
for ($i = 0; $i -lt $l.Count; $i++) {
    $c = $l[$i].IndexOf('//'); $code = if ($c -ge 0) { $l[$i].Substring(0, $c) } else { $l[$i] }; $rest = if ($c -ge 0) { $l[$i].Substring($c) } else { '' }
    foreach ($k in $flag.Keys) { $code = $code.Replace($k, $flag[$k]) }
    $l[$i] = $code + $rest
}
[IO.File]::WriteAllText($path, ($l -join $eol))

# ---- the header ----------------------------------------------------------------------
$owner = @($types | Where-Object { $_.Trim() -ceq 'HWND        owner = nullptr;' }).Count
if ($owner -ne 1) { throw 'Job::owner' }
$types = $types | ForEach-Object { if ($_.Trim() -ceq 'HWND        owner = nullptr;') { '    void*       owner = nullptr;   // the window the system''s own dialogs belong to (sys::front_window())' } else { $_ } }
$consts = $consts | ForEach-Object { $_.Replace('FILE_ATTRIBUTE_READONLY', 'os::kAttrReadOnly').Replace('FILE_ATTRIBUTE_HIDDEN', 'os::kAttrHidden').Replace('FILE_ATTRIBUTE_SYSTEM', 'os::kAttrSystem').Replace('FILE_ATTRIBUTE_ARCHIVE', 'os::kAttrArchive').Replace('FILE_ATTRIBUTE_NOT_CONTENT_INDEXED', 'os::kAttrNotIndexed').Replace('FILE_ATTRIBUTE_OFFLINE', 'os::kAttrOffline').Replace('FILE_ATTRIBUTE_TEMPORARY', 'os::kAttrTemporary') }
$head = @'
// What src/jobs.cpp and the system's half of it (src/win/jobs_shell.cpp, ...)
// share: a job's records, the few functions both call, and what the shared
// half asks of the system -- its own file engine, the properties only it has,
// a look at another process. Included by those two files only.
#pragma once

#include "src/jobs.h"

#include "src/journal.h"
#include "src/os.h"
#include "src/watch.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace fx {
namespace jobs {
namespace impl {

'@ -split "`r?`n"
$tail = @'

// ---- in src/jobs.cpp -----------------------------------------------------------------

// Where a paused job waits; false once it is cancelled.
bool gate(Job& j);
// The item the job is at, for its row.
void set_item(Job& j, const std::wstring& item);
// Filo's own watches under what the job moves or deletes let go, to its end.
void hold_folders(Job& j);
std::wstring upper(std::wstring s);
std::wstring join(const std::wstring& dir, const std::wstring& name);
// "1 item was no longer there", "3 items were no longer there".
std::wstring gone_text(size_t n);

// ---- dates and attributes (Props) -----------------------------------------------------

'@ -split "`r?`n"
$sys = @'

// ---- the system's half ----------------------------------------------------------------

// What the system says of an error (an HRESULT's number); "Error 0x..." when it has no words.
std::wstring error_text(long hr);

// The leaves through the system's own engine (os::caps().shellEngine), `flags`
// of sys::kOp*. False when it failed or was cancelled; `pairs` gets what it
// made where, for the journal.
bool perform(Job& j, Kind kind, const std::vector<Leaf>& leaves, uint32_t flags, std::vector<journal::Pair>& pairs);

// One item to `want`: the dates given, the basic attributes, compression,
// encryption and the cloud pin. `set_*` say which dates. False with `why` on a failure.
bool apply_meta(const std::wstring& path, const journal::Meta& want, bool set_c, bool set_m, bool set_a,
                uint32_t on, uint32_t off, int compress, int encrypt, int pin, std::wstring& why);

namespace sys {

// How the system's engine is to work (FOF_* / FOFX_*: the numbers are Windows').
const uint32_t kOpSilent         = 0x0004;       // FOF_SILENT: no progress window of its own
const uint32_t kOpKeepBoth       = 0x0008;       // FOF_RENAMEONCOLLISION: a name that is taken gets a new one
const uint32_t kOpNoConfirm      = 0x0010;       // FOF_NOCONFIRMATION: what is in the way is replaced, unasked
const uint32_t kOpAllowUndo      = 0x0040;       // FOF_ALLOWUNDO
const uint32_t kOpMakeFolders    = 0x0200;       // FOF_NOCONFIRMMKDIR: a folder that is missing is made, unasked
const uint32_t kOpWarnForGood    = 0x4000;       // FOF_WANTNUKEWARNING: says so when a delete cannot go to the bin
const uint32_t kOpRecycle        = 0x00080000;   // FOFX_RECYCLEONDELETE
const uint32_t kOpKeepExtensions = 0x00200000;   // FOFX_PRESERVEFILEEXTENSIONS
const uint32_t kOpUndoRecord     = 0x20000000;   // FOFX_ADDUNDORECORD

// A system error (os::err, os::last_error()) as the number error_text() takes.
long hr_of(uint32_t error);

// This program's window in front, to own the system's dialogs (null: none of its own is).
void* front_window();

// A job's thread readied for the system's engine, and let go at its end.
bool thread_begin();
void thread_end(bool begun);

} // namespace sys

} // namespace impl
} // namespace jobs
} // namespace fx
'@ -split "`r?`n"
[IO.File]::WriteAllText((Join-Path $filo 'src\jobs_impl.h'), (($head + $types + $tail + $consts + $sys) -join $eol))

# ---- the Windows half ----------------------------------------------------------------
$engine = $engine | ForEach-Object {
    $_.Replace('bool perform(Job& j, Kind kind, const std::vector<Leaf>& leaves, DWORD flags, std::vector<journal::Pair>& pairs)',
               'bool perform(Job& j, Kind kind, const std::vector<Leaf>& leaves, uint32_t flags, std::vector<journal::Pair>& pairs)').Replace(
               'op->SetOwnerWindow(j.owner);', 'op->SetOwnerWindow((HWND)j.owner);')
}
# (perform() and what is before it are cut in two: the sink and item_of() are the file's own, perform() the header's.)
$cutAt = [Array]::IndexOf($engine, '// The leaves through the engine. False when it failed or was cancelled.')
if ($cutAt -lt 0) { throw 'perform()' }
$sink = $engine[0..($cutAt - 1)]; $perform = $engine[$cutAt..($engine.Length - 1)]
$metaAt = [Array]::IndexOf($meta, '// One item to `want`: the dates given, the basic attributes, compression,')
if ($metaAt -lt 0) { throw 'apply_meta()' }
$pin = $meta[0..($metaAt - 1)]; $apply = $meta[$metaAt..($meta.Length - 1)]
$top = @'
// The system's half of the jobs on Windows -- see src/jobs_impl.h: the shell's
// file engine (IFileOperation) and the sink it reports to, the properties
// written through handles, the look at another process. Each is the code
// src/jobs.cpp had, moved.

#include "src/jobs_impl.h"

#include "src/bin.h"
#include "src/fastops.h"
#include "src/listing.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <winioctl.h>

#include <cwchar>
#include <unordered_map>

namespace fx {
namespace jobs {
namespace impl {

static_assert(sys::kOpSilent == FOF_SILENT && sys::kOpKeepBoth == FOF_RENAMEONCOLLISION && sys::kOpNoConfirm == FOF_NOCONFIRMATION &&
              sys::kOpAllowUndo == FOF_ALLOWUNDO && sys::kOpMakeFolders == FOF_NOCONFIRMMKDIR &&
              sys::kOpWarnForGood == FOF_WANTNUKEWARNING && sys::kOpRecycle == FOFX_RECYCLEONDELETE &&
              sys::kOpUndoRecord == FOFX_ADDUNDORECORD && sys::kOpKeepExtensions == FOFX_PRESERVEFILEEXTENSIONS,
              "jobs_impl.h: the engine's flags");

'@ -split "`r?`n"
$mid1 = @('', 'namespace {', '')
$mid2 = @('} // namespace', '')
$sysdefs = @'
namespace sys {

long hr_of(uint32_t error) { return HRESULT_FROM_WIN32(error); }

// The Filo window in front owns the shell's dialogs.
void* front_window()
{
    const HWND fg = ::GetForegroundWindow();
    DWORD      pid = 0;
    if (fg)
        ::GetWindowThreadProcessId(fg, &pid);
    return pid == ::GetCurrentProcessId() ? fg : nullptr;
}

bool thread_begin() { return SUCCEEDED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)); }

void thread_end(bool begun)
{
    if (begun)
        ::CoUninitialize();
}

} // namespace sys

} // namespace impl

'@ -split "`r?`n"
$end = @('', '} // namespace jobs', '} // namespace fx', '')
# (The moved code's own calls of the helper stay as they were written before the helper: the system's.)
$win = $top + $errtext + $mid1 + $items + $cancel + $sink + $mid2 + $perform + $mid1 + $ft + $pin + $mid2 + $apply + $sysdefs + $alive + $end
[IO.File]::WriteAllText((Join-Path $filo 'src\win\jobs_shell.cpp'), ($win -join $eol))

$cm = Join-Path $filo 'CMakeLists.txt'
$c = [IO.File]::ReadAllText($cm)
if ($c -notmatch 'src/win/jobs_shell.cpp') {
    $c = $c -replace '(\r?\n)(\s*)src/win/sizes_win\.cpp', '$1$2src/win/sizes_win.cpp$1$2src/win/jobs_shell.cpp'
    [IO.File]::WriteAllText($cm, $c)
}
'split: src\jobs.cpp, src\jobs_impl.h, src\win\jobs_shell.cpp'

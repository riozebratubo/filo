# The one-time edit that took src\fastops.cpp off <windows.h> (the plan's M1d):
# the primitives it had are in src\win\fastops_win.cpp, and what is left calls
# them through src\fastops_os.h and the OS helper. Kept as the record of what
# was changed by rule; it only applies to the file as it was before the split.
#
#   pwsh tools\fastops-test\split-engine.ps1
$ErrorActionPreference = 'Stop'
$path = (Resolve-Path (Join-Path $PSScriptRoot '..\..\src\fastops.cpp')).Path
$script:t = [IO.File]::ReadAllText($path) -replace "`r`n", "`n"

function Swap-Text([string]$old, [string]$new) {
    $o = $old -replace "`r`n", "`n"; $n = $new -replace "`r`n", "`n"
    $i = $script:t.IndexOf($o)
    if ($i -lt 0) { throw "not found: $($o.Substring(0, [Math]::Min(90, $o.Length)))" }
    if ($script:t.IndexOf($o, $i + 1) -ge 0) { throw "found twice: $($o.Substring(0, [Math]::Min(90, $o.Length)))" }
    $script:t = $script:t.Substring(0, $i) + $n + $script:t.Substring($i + $o.Length)
}
# From the line that starts with `from` up to (not with) the line that starts with `until`; `put` in its place.
function Cut-Block([string]$from, [string]$until, [string]$put = '') {
    $a = $script:t.IndexOf("`n" + $from); if ($a -lt 0) { throw "no block: $from" }
    if ($script:t.IndexOf("`n" + $from, $a + 1) -ge 0) { throw "block twice: $from" }
    $b = $script:t.IndexOf("`n" + $until, $a + 1); if ($b -lt 0) { throw "no end: $until" }
    $script:t = $script:t.Substring(0, $a + 1) + ($put -replace "`r`n", "`n") + $script:t.Substring($b + 1)
}
function Swap-All([string]$old, [string]$new) {
    if ($script:t.IndexOf($old) -lt 0) { throw "none of: $old" }
    $script:t = $script:t.Replace($old, $new)
}

# ---- the includes
Swap-Text @'
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <shlobj.h>

'@ ''
Swap-Text "#include `"src/disks.h`"`n" "#include `"src/disks.h`"`n#include `"src/fastops_os.h`"`n"

# ---- the small things: what the system's half has now
Swap-Text @'
    if (!s.empty())
        ::CharUpperBuffW(&s[0], (DWORD)s.size());
    return s;
'@ @'
    os::upper(s);
    return s;
'@
Cut-Block 'DWORD attrs_of(const std::wstring& p)' 'uint64_t ticks(const FILETIME& f)' @'
// The system's half (src/fastops_os.h), under the names the engine had for them.
using sys::attrs_of;
using sys::delete_item;
using sys::inside_by_id;
using sys::is_link;
using sys::job_wide;
using sys::kSettable;
using sys::move_into_place;
using sys::notify_dirs;
using sys::removable;
using sys::same_file;
using sys::Seen;
using sys::set_own_attrs;
using sys::stat;

bool exists(const std::wstring& p) { return attrs_of(p) != INVALID_FILE_ATTRIBUTES; }

'@
Cut-Block 'uint64_t ticks(const FILETIME& f)' '// Same size and modification time (CopyFile2 keeps it'
Swap-All 'const uint64_t s = ticks(x.time), t = ticks(y.time);' 'const uint64_t s = x.time, t = y.time;'
Swap-All 'ticks(dst_seen.made)' 'dst_seen.made'
Cut-Block '// What an item is on its volume: the volume and the whole file id --' '// `inner` is `outer` or inside it, letters'' case aside.'
Cut-Block '// The same, by the folders themselves (volume serial and file index): a' '// A file deleted, read-only or not (a link to one: the link).'
Cut-Block '// A link or junction (a name surrogate: what it names is elsewhere), from a' '// While the items are listed before the work: a pause holds it, and the job'
Cut-Block '// Explorer windows told a folder changed (Filo''s own watch sees it anyway).' 'int cores()'
Cut-Block 'bool removable(const std::wstring& p)' '// ---- the speed limit: one bucket for every copy'
Swap-Text @'
        ::Sleep((DWORD)std::max<int64_t>(
'@ @'
        os::sleep_ms((unsigned)std::max<int64_t>(
'@
Swap-All '::Sleep(100);' 'os::sleep_ms(100);'

# ---- the journal: over os::File
Swap-Text @'
    const HANDLE h = ::CreateFileW(long_path(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size{};
    std::string   text;
    bool          ok = ::GetFileSizeEx(h, &size) && size.QuadPart < (1ll << 31);
    if (ok) {
        text.resize((size_t)size.QuadPart);
        DWORD got = 0;
        ok = text.empty() || (::ReadFile(h, &text[0], (DWORD)text.size(), &got, nullptr) && got == text.size());
    }
    ::CloseHandle(h);
'@ @'
    os::File h;
    if (!h.open_read(long_path(path), os::kReadSequential))
        return false;
    int64_t     size = 0;
    std::string text;
    bool        ok = h.size(size) && size < (1ll << 31);
    if (ok) {
        text.resize((size_t)size);
        uint32_t got = 0;
        ok = text.empty() || (h.read(&text[0], (uint32_t)text.size(), got) && got == text.size());
    }
    h.close();
'@
Swap-Text @'
        const HANDLE h = ::CreateFileW(long_path(path).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                       fresh ? CREATE_NEW : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return nullptr;
        std::unique_ptr<Journal> j(new Journal());
        j->h_      = h;
'@ @'
        os::File h;
        if (!h.open_append(long_path(path), fresh))
            return nullptr;
        std::unique_ptr<Journal> j(new Journal());
        j->h_      = std::move(h);
'@
Swap-Text @'
        if (h_ != INVALID_HANDLE_VALUE) {
            write_out(false);
            ::CloseHandle(h_);
        }
'@ @'
        if (h_.ok()) {
            write_out(false);
            h_.close();
        }
'@
Swap-Text @'
            ::CloseHandle(h_);
            h_ = INVALID_HANDLE_VALUE;
        }
        if (!keep)
            ::DeleteFileW(long_path(path_).c_str());
'@ @'
            h_.close();
        }
        if (!keep)
            os::remove_file(long_path(path_));
'@
Swap-Text @'
        if (h_ == INVALID_HANDLE_VALUE)
            return false;
        bool ok = true;
        if (!out.empty()) {
            DWORD put = 0;
            ok        = ::WriteFile(h_, out.data(), (DWORD)out.size(), &put, nullptr) && put == out.size();
        }
        if (sync)
            ok = ::FlushFileBuffers(h_) && ok;
        return ok;
'@ @'
        if (!h_.ok())
            return false;
        bool ok = true;
        if (!out.empty())
            ok = h_.write(out.data(), (uint32_t)out.size());
        if (sync)
            ok = h_.flush() && ok;
        return ok;
'@
Swap-Text '    HANDLE            h_ = INVALID_HANDLE_VALUE;' '    os::File          h_;'
Swap-Text @'
    return n == 0 || ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, n, nullptr, 0, nullptr, nullptr) > 0;
'@ @'
    return sys::journal_safe(s, n);
'@

# ---- the plan's walk: over os::list_dir
Swap-Text @'
        WIN32_FIND_DATAW fd{};
        const HANDLE h = ::FindFirstFileExW(long_path(join(at.first, L"*")).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
                                            nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) {
            if (::GetLastError() == ERROR_FILE_NOT_FOUND)
                continue;
            return false;
        }
        bool ok = true;
        do {
            const wchar_t* n = fd.cFileName;
            if (n[0] == L'.' && (n[1] == 0 || (n[1] == L'.' && n[2] == 0)))
                continue;
            if (surrogate(fd.dwFileAttributes, fd.dwReserved0) || !journal_safe(n)) {
                ok = false;
                break;
            }
            const std::wstring a = join(at.first, n), b = join(at.second, n);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                p.dirs.push_back(b);
                p.dir_units.push_back(unit);
                p.new_dirs.push_back({ a, b });
                p.new_dir_attrs.push_back(fd.dwFileAttributes);
                stack.push_back({ a, b });
            } else {
                Task t;
                t.src  = a;
                t.dst  = b;
                t.size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                t.unit = unit;
                p.tasks.push_back(std::move(t));
            }
        } while (::FindNextFileW(h, &fd));
        if (ok && ::GetLastError() != ERROR_NO_MORE_FILES)
            ok = false;
        ::FindClose(h);
        if (!ok)
            return false;
'@ @'
        bool           ok     = true;
        bool           opened = false;
        const uint32_t e      = os::list_dir(long_path(join(at.first, L"*")), 0, [&](const os::DirItem& fd) {
            const wchar_t* n = fd.name;
            if (n[0] == L'.' && (n[1] == 0 || (n[1] == L'.' && n[2] == 0)))
                return true;
            if (fd.link || !journal_safe(n)) {
                ok = false;
                return false;
            }
            const std::wstring a = join(at.first, n), b = join(at.second, n);
            if (fd.attrs & FILE_ATTRIBUTE_DIRECTORY) {
                p.dirs.push_back(b);
                p.dir_units.push_back(unit);
                p.new_dirs.push_back({ a, b });
                p.new_dir_attrs.push_back(fd.attrs);
                stack.push_back({ a, b });
            } else {
                Task t;
                t.src  = a;
                t.dst  = b;
                t.size = (uint64_t)fd.size;
                t.unit = unit;
                p.tasks.push_back(std::move(t));
            }
            return true;
        }, &opened);
        if (!opened) {
            if (e == ERROR_FILE_NOT_FOUND)
                continue;
            return false;
        }
        // (Stopped before its end: not all of it is known.)
        if (ok && e != 0)
            ok = false;
        if (!ok)
            return false;
'@

# ---- running it
Swap-Text '    volatile LONG  stop = 0;' '    volatile long  stop = 0;'
Swap-Text '            ::InterlockedExchange(&stop, 1);' '            sys::raise(stop);'
Cut-Block 'struct FileCtx' '// A copy into `to`; a resumed one carries on, and starts over if Windows cannot.' @'
// `restart`: carry on a restartable copy into the partial `dst` there.
HRESULT copy_file(const std::wstring& src, const std::wstring& dst, uint64_t size, Run& run, bool restart)
{
    uint64_t      sent  = 0;
    bool          first = restart;   // carried on: its first chunk's count holds what was done before the cut
    const HRESULT hr    = sys::copy_file(src, dst, !restart, run.restartable && size >= kRestartable, &run.stop,
                                         [&](bool chunk, uint64_t t) {
                                             if (chunk) {
                                                 const uint64_t delta = t > sent ? t - sent : 0;
                                                 sent                 = t;
                                                 run.add(delta, &src, !first);
                                                 first = false;
                                             }
                                             run.wait_if_paused();
                                             if (run.user_cancel())
                                                 return sys::Next::Cancel;
                                             // Filo is ending: stopped, not cancelled -- a restartable copy keeps what
                                             // it has for the next start.
                                             if (run.cut())
                                                 return sys::Next::Stop;
                                             return sys::Next::Go;
                                         });
    const uint64_t weight = std::max<uint64_t>(size, 1);   // (an empty file reports no chunk)
    if (sent < weight)
        run.add(weight - sent, nullptr, false);   // (an empty file, or the rest of one that failed)
    return hr;
}

'@
Cut-Block '// Same bytes; the copy read past the cache (what the disk holds).' '// Originals whose copy does not match.'
Swap-Text 'same_bytes(p.first, p.second, run));' 'sys::same_bytes(p.first, p.second, [&run] { return run.cancelled(); }));'
Swap-Text 'std::wstring pid_text() { return std::to_wstring(::GetCurrentProcessId()); }' 'std::wstring pid_text() { return std::to_wstring(os::pid()); }'
Swap-Text @'
    FILETIME f{};
    ::GetSystemTimeAsFileTime(&f);
    return ticks(f);
'@ @'
    return (uint64_t)os::now_ticks();
'@
Swap-Text @'
    WIN32_FILE_ATTRIBUTE_DATA a{};
    return ::GetFileAttributesExW(long_path(p).c_str(), GetFileExInfoStandard, &a) ? ticks(a.ftCreationTime) : 0;
'@ @'
    os::Info a;
    return os::stat(long_path(p), a) ? (uint64_t)a.ctime : 0;
'@
Swap-Text @'
    WIN32_FILE_ATTRIBUTE_DATA a{};
    return ::GetFileAttributesExW(long_path(p).c_str(), GetFileExInfoStandard, &a) ? ticks(a.ftLastWriteTime) : 0;
'@ @'
    os::Info a;
    return os::stat(long_path(p), a) ? (uint64_t)a.mtime : 0;
'@
Cut-Block '// An error that is the whole job''s, not one file''s: every file after it would fail the same way.' '} // namespace'

# ---- carrying on: the clean journal
Swap-Text @'
    const HANDLE       h   = ::CreateFileW(long_path(tmp).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool               ok  = h != INVALID_HANDLE_VALUE;
    if (ok) {
        DWORD put = 0;
        ok = ::WriteFile(h, text.data(), (DWORD)text.size(), &put, nullptr) && put == text.size() && ::FlushFileBuffers(h);
        ::CloseHandle(h);
    }
    if (ok)
        ok = ::MoveFileExW(long_path(tmp).c_str(), long_path(journal).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
'@ @'
    os::File           h;
    bool               ok  = h.open_write(long_path(tmp));
    if (ok) {
        ok = h.write(text.data(), (uint32_t)text.size()) && h.flush();
        h.close();
    }
    if (ok)
        ok = os::replace_file(long_path(tmp), long_path(journal), true);
'@

# ---- the run
Swap-Text '        if (::CreateDirectoryW(long_path(p.dirs[i]).c_str(), nullptr)) {' '        if (os::make_dir(long_path(p.dirs[i]))) {'
Swap-Text '        dil::log_info("filo", "fastops: folder %s not made (%lu)", narrow(p.dirs[i]).c_str(), e);' `
          '        dil::log_info("filo", "fastops: folder %s not made (%lu)", narrow(p.dirs[i]).c_str(), (unsigned long)e);'
Swap-Text '                ::RemoveDirectoryW(long_path(d.plan.dirs[i]).c_str());' '                os::remove_dir(long_path(d.plan.dirs[i]));'
Swap-Text '    ::CreateDirectoryW(long_path(dir).c_str(), nullptr);' '    os::make_dir(long_path(dir));'

# ---- the cut-off jobs' listing
Swap-Text @'
    WIN32_FIND_DATAW fd{};
    const HANDLE     h = ::FindFirstFileExW(long_path(join(dir, L"*.jrn")).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE)
        return out;
    std::vector<std::wstring> names;
    do
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            names.push_back(fd.cFileName);
    while (::FindNextFileW(h, &fd));
    ::FindClose(h);
'@ @'
    // The journals: the files named "*.jrn" there (whatever the letters' case).
    std::vector<std::wstring> names;
    bool                      opened = false;
    os::list_dir(long_path(join(dir, L"*")), 0, [&](const os::DirItem& fd) {
        const std::wstring name = fd.name;
        if (!(fd.attrs & FILE_ATTRIBUTE_DIRECTORY) && name.size() >= 4 && upper(name.substr(name.size() - 4)) == L".JRN")
            names.push_back(name);
        return true;
    }, &opened);
    if (!opened)
        return out;
'@
Swap-Text '        if (claimed != path && !::MoveFileW(long_path(path).c_str(), long_path(claimed).c_str()))' `
          '        if (claimed != path && !os::rename(long_path(path), long_path(claimed)))'

# ---- the delete's walk
Swap-Text @'
        WIN32_FIND_DATAW fd{};
        const HANDLE h = ::FindFirstFileExW(long_path(join(d, L"*")).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                            FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) {
            if (::GetLastError() != ERROR_FILE_NOT_FOUND)
                return false;
        } else {
            do {
                const wchar_t* n = fd.cFileName;
                if (n[0] == L'.' && (n[1] == 0 || (n[1] == L'.' && n[2] == 0)))
                    continue;
                const std::wstring p = join(d, n);
                // A link or junction to a folder: the link only. Other reparse
                // points (OneDrive's and other cloud placeholders) are the
                // folders themselves, walked: taken for links, they were never
                // emptied, and the whole item went to Windows' engine.
                const bool dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                if (dir && surrogate(fd.dwFileAttributes, fd.dwReserved0))
                    links.push_back(p);
                else if (dir)
                    stack.push_back(p);
                else
                    files.push_back(p);
            } while (::FindNextFileW(h, &fd));
            const DWORD e = ::GetLastError();
            ::FindClose(h);
            if (e != ERROR_NO_MORE_FILES)
                return false;
        }
'@ @'
        bool           opened = false;
        const uint32_t e      = os::list_dir(long_path(join(d, L"*")), 0, [&](const os::DirItem& fd) {
            const wchar_t* n = fd.name;
            if (n[0] == L'.' && (n[1] == 0 || (n[1] == L'.' && n[2] == 0)))
                return true;
            const std::wstring p = join(d, n);
            // A link or junction to a folder: the link only. Other reparse
            // points (OneDrive's and other cloud placeholders) are the
            // folders themselves, walked: taken for links, they were never
            // emptied, and the whole item went to Windows' engine.
            const bool dir = (fd.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (dir && fd.link)
                links.push_back(p);
            else if (dir)
                stack.push_back(p);
            else
                files.push_back(p);
            return true;
        }, &opened);
        // (Nothing in it at all is an empty folder; anything else that stopped
        // the listing, at its start or part way, is a folder not known whole.)
        if (opened ? e != 0 : e != ERROR_FILE_NOT_FOUND)
            return false;
'@
Swap-Text 'return set_own_attrs(path, (DWORD)attrs); }' 'return set_own_attrs(path, (uint32_t)attrs); }'

# ---- by rule
$script:t = [regex]::Replace($script:t, '::DeleteFileW\(long_path\(([^;]+?)\)\.c_str\(\)\);', 'os::remove_file(long_path($1));')
Swap-All ', ::GetLastError());' ', (unsigned long)os::last_error());'
if ($script:t.Contains('::GetLastError()')) { $script:t = $script:t.Replace('::GetLastError()', 'os::last_error()') }
Swap-All 'HRESULT_FROM_WIN32(' 'sys::hr_of('
$script:t = [regex]::Replace($script:t, '\bSUCCEEDED\(', 'sys::ok(')
$script:t = [regex]::Replace($script:t, '\bFAILED\(', '!sys::ok(')
$script:t = [regex]::Replace($script:t, '\bS_OK\b', 'sys::kOk')
$script:t = [regex]::Replace($script:t, '\bHRESULT\b(?!_)', 'sys::Hr')

[IO.File]::WriteAllText($path, ($script:t -replace "`n", "`r`n"))
"split: $path"

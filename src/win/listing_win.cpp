// Reading a folder on Windows -- see src/listing.h: the NT directory read, and
// the paths, files, local time and temporary files as Windows has them. Moved
// here from src/listing.cpp as it was.

#include "src/listing.h"
#include "src/listing_os.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cwchar>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fx {

std::wstring widen(const std::string& s)
{
    if (s.empty())
        return std::wstring();
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

std::string narrow(const wchar_t* s, int n)
{
    if (n <= 0)
        return std::string();
    const int m = ::WideCharToMultiByte(CP_UTF8, 0, s, n, nullptr, 0, nullptr, nullptr);
    std::string out((size_t)m, '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, s, n, &out[0], m, nullptr, nullptr);
    return out;
}

namespace {
// The files whose last save could not be renamed over (an editor holds them):
// their next save tries the rename once, without waiting, then writes in
// place. The settings, keys and commands are saved on the frame thread, and
// the five 30 ms waits stalled the window at every save while the file was
// open in Zed. Session saves come from a worker: locked.
std::mutex                       g_held_lock;
std::unordered_set<std::wstring> g_held;
} // namespace

bool save_file(const std::wstring& path, const std::string& text, unsigned long* error, bool flush)
{
    DWORD              err = 0;
    // (Through the long form: a portable Filo's settings beside an exe past
    // MAX_PATH were never written.)
    const std::wstring tmp  = long_path(path + L".tmp");
    const std::wstring dest = long_path(path);
    HANDLE h = ::CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error)
            *error = ::GetLastError();
        return false;
    }
    // On the disk before it takes the old one's place: a power cut between the
    // two left the new name on an empty file. A short write (a full disk)
    // leaves the old file as it was.
    DWORD put = 0;
    bool  ok  = ::WriteFile(h, text.data(), (DWORD)text.size(), &put, nullptr) && put == text.size() &&
              (!flush || ::FlushFileBuffers(h));
    if (!ok)
        err = ::GetLastError();
    ::CloseHandle(h);
    if (!ok) {
        ::DeleteFileW(tmp.c_str());
        if (error)
            *error = err;
        return false;
    }
    // A reader holding the old file for a moment (a scanner, a backup) is
    // waited out -- not again for a file held at its last save.
    bool held = false;
    {
        std::lock_guard<std::mutex> lock(g_held_lock);
        held = g_held.count(path) != 0;
    }
    const int tries = held ? 1 : 5;
    for (int t = 0; t < tries; ++t) {
        if (::MoveFileExW(tmp.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING | (flush ? MOVEFILE_WRITE_THROUGH : 0))) {
            if (held) {
                std::lock_guard<std::mutex> lock(g_held_lock);
                g_held.erase(path);
            }
            return true;
        }
        err = ::GetLastError();
        if (t + 1 < tries)
            ::Sleep(30);
    }
    {
        std::lock_guard<std::mutex> lock(g_held_lock);
        g_held.insert(path);
    }
    // Held for longer (open in an editor): written over in place, sharing all.
    // The new text is whole in path.tmp until this is done.
    h = ::CreateFileW(dest.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                      OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        put = 0;
        ok  = ::WriteFile(h, text.data(), (DWORD)text.size(), &put, nullptr) && put == text.size() &&
             ::SetEndOfFile(h) && (!flush || ::FlushFileBuffers(h));
        if (!ok)
            err = ::GetLastError();
        ::CloseHandle(h);
        if (ok) {
            ::DeleteFileW(tmp.c_str());
            return true;
        }
    } else
        err = ::GetLastError();
    ::DeleteFileW(tmp.c_str());
    if (error)
        *error = err;
    return false;
}

// ---- local time ------------------------------------------------------------------

namespace {

// The zone's rules, a year at a time, as GetTimeZoneInformationForYear gives
// them; let go when the zone changes (looked at every few seconds, not at
// every date: the list turns one a row).
std::mutex                                     g_tz_m;
std::unordered_map<int, TIME_ZONE_INFORMATION> g_tz_years;
std::wstring                                   g_tz_key;
LONG                                           g_tz_bias    = 0;
bool                                           g_tz_dynamic = true;
ULONGLONG                                      g_tz_looked  = 0;

// The rules for `year`. False: the zone's current rules are to be used (the
// user switched automatic summer time off, or the year cannot be asked).
bool zone_of_year(int year, TIME_ZONE_INFORMATION& out)
{
    if (year < 1601 || year > 30827)
        return false;
    std::lock_guard<std::mutex> lock(g_tz_m);
    const ULONGLONG now = ::GetTickCount64();
    if (g_tz_looked == 0 || now - g_tz_looked > 5000) {
        g_tz_looked = now;
        DYNAMIC_TIME_ZONE_INFORMATION d{};
        if (::GetDynamicTimeZoneInformation(&d) == TIME_ZONE_ID_INVALID)
            return false;
        const bool dynamic = !d.DynamicDaylightTimeDisabled;
        if (g_tz_key != d.TimeZoneKeyName || g_tz_bias != d.Bias || g_tz_dynamic != dynamic) {
            g_tz_years.clear();
            g_tz_key     = d.TimeZoneKeyName;
            g_tz_bias    = d.Bias;
            g_tz_dynamic = dynamic;
        }
    }
    if (!g_tz_dynamic)
        return false;
    auto it = g_tz_years.find(year);
    if (it == g_tz_years.end()) {
        TIME_ZONE_INFORMATION t{};
        if (!::GetTimeZoneInformationForYear((USHORT)year, nullptr, &t))
            return false;
        it = g_tz_years.emplace(year, t).first;
    }
    out = it->second;
    return true;
}

} // namespace

bool utc_to_local(const FILETIME& utc, SYSTEMTIME& local)
{
    SYSTEMTIME sys{};
    if (!::FileTimeToSystemTime(&utc, &sys))
        return false;
    TIME_ZONE_INFORMATION tz{};
    if (zone_of_year(sys.wYear, tz) && ::SystemTimeToTzSpecificLocalTime(&tz, &sys, &local))
        return true;
    return ::SystemTimeToTzSpecificLocalTime(nullptr, &sys, &local) != FALSE;
}

bool local_to_utc(const SYSTEMTIME& local, FILETIME& utc)
{
    SYSTEMTIME            sys{};
    TIME_ZONE_INFORMATION tz{};
    const bool ok = zone_of_year(local.wYear, tz) ? ::TzSpecificLocalTimeToSystemTime(&tz, &local, &sys) != FALSE
                                                  : ::TzSpecificLocalTimeToSystemTime(nullptr, &local, &sys) != FALSE;
    return ok && ::SystemTimeToFileTime(&sys, &utc) != FALSE;
}

std::wstring temp_folder()
{
    // GetTempPath2W where the system has it (Windows 11, and 10 since its
    // 2022 updates): what Microsoft asks programs to use now (a SYSTEM
    // process gets a folder of its own; for anyone else the same answer).
    // (Its answer can be MAX_PATH + 1 long, the '\' at its end counted.)
    using TempPath2 = DWORD(WINAPI*)(DWORD, LPWSTR);
    static const TempPath2 path2 = [] {
        const HMODULE k = ::GetModuleHandleW(L"kernel32.dll");
        return k ? reinterpret_cast<TempPath2>(reinterpret_cast<void*>(::GetProcAddress(k, "GetTempPath2W"))) : nullptr;
    }();
    wchar_t     buf[MAX_PATH + 2] = {};
    const DWORD n = path2 ? path2(MAX_PATH + 2, buf) : ::GetTempPathW(MAX_PATH + 2, buf);
    if (n > 0 && n < MAX_PATH + 2)
        return std::wstring(buf, n);
    // A TMP or TEMP longer than that (GetTempPath answers none past MAX_PATH):
    // the variable itself, of any length, as GetTempPath would take it -- the
    // Windows folder's Temp, next, is every user's and service's, not the
    // folder the user set.
    for (const wchar_t* var : { L"TMP", L"TEMP", L"USERPROFILE" }) {
        const DWORD need = ::GetEnvironmentVariableW(var, nullptr, 0);
        if (need <= 1)
            continue;
        std::wstring v(need, L'\0');
        const DWORD  got = ::GetEnvironmentVariableW(var, &v[0], need);
        if (got == 0 || got >= need)
            continue;
        v.resize(got);
        if (v.back() != L'\\')
            v += L'\\';
        const DWORD a = ::GetFileAttributesW(long_path(v).c_str());
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
            return v;
    }
    wchar_t     win[MAX_PATH] = {};
    const UINT  k = ::GetWindowsDirectoryW(win, MAX_PATH);
    return k > 0 && k < MAX_PATH ? std::wstring(win, k) + L"\\Temp\\" : std::wstring(L"C:\\Windows\\Temp\\");
}

void* open_temp_file(const wchar_t* prefix, unsigned long* error)
{
    // A name of its own (the process, a count, the time), made and opened in
    // one step with delete-on-close: GetTempFileNameW made the file, closed it,
    // and it was opened again -- killed in between, a 0-byte file stayed in
    // %TEMP% for good -- and it failed for a temp folder past MAX_PATH - 14.
    static std::atomic<unsigned> count{ 0 };
    const std::wstring           dir = temp_folder();
    DWORD                        err = 0;
    for (int tries = 0; tries < 16; ++tries) {
        wchar_t name[96];
        swprintf(name, 96, L"%ls%lx-%x-%llx.tmp", prefix, ::GetCurrentProcessId(), ++count,
                 (unsigned long long)::GetTickCount64());
        const HANDLE h = ::CreateFileW(long_path(dir + name).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                       FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (h != INVALID_HANDLE_VALUE)
            return h;
        err = ::GetLastError();
        if (err != ERROR_FILE_EXISTS && err != ERROR_ALREADY_EXISTS)
            break;   // (only a name taken is worth another try)
    }
    if (error)
        *error = err;
    return INVALID_HANDLE_VALUE;
}

std::wstring long_path(const std::wstring& path)
{
    if (path.compare(0, 4, L"\\\\?\\") == 0)
        return path;
    if (path.compare(0, 2, L"\\\\") == 0)
        return L"\\\\?\\UNC\\" + path.substr(2);
    return L"\\\\?\\" + path;
}

std::wstring startable_dir(const std::wstring& dir)
{
    const size_t kMost = MAX_PATH - 3;   // (with its last '\' and the '\0', under MAX_PATH)
    if (dir.size() <= kMost)
        return dir;
    const std::wstring lp   = long_path(dir);
    const DWORD        need = ::GetShortPathNameW(lp.c_str(), nullptr, 0);
    if (need == 0)
        return std::wstring();
    std::wstring shrt(need, L'\0');
    const DWORD  got = ::GetShortPathNameW(lp.c_str(), &shrt[0], need);
    if (got == 0 || got >= need)
        return std::wstring();
    shrt.resize(got);
    if (shrt.compare(0, 8, L"\\\\?\\UNC\\") == 0)
        shrt = L"\\\\" + shrt.substr(8);
    else if (shrt.compare(0, 4, L"\\\\?\\") == 0)
        shrt.erase(0, 4);
    return shrt.size() <= kMost ? shrt : std::wstring();
}

bool make_folders(const std::wstring& dir)
{
    std::wstring d = dir;
    while (d.size() > 3 && d.back() == L'\\')
        d.pop_back();
    // Past the longest path Windows takes, nothing can be made.
    if (d.empty() || d.size() > 32767)
        return false;
    // One path in the long form, each folder of it asked by cutting it short
    // for the call (a '\0' put in, and taken out again): each folder's path
    // was a string of its own, kept until the end -- a path thousands of
    // folders deep (an archive's entry) held hundreds of megabytes of them.
    std::wstring full = long_path(d);
    const size_t pre  = full.size() - d.size();
    auto at_len = [&](size_t len, auto&& call) {
        const wchar_t keep = full[pre + len];   // (full[size()] is its '\0': read and put back as is)
        full[pre + len]    = L'\0';
        const auto out     = call(full.c_str());
        full[pre + len]    = keep;
        return out;
    };
    auto is_dir = [&](size_t len) {
        return at_len(len, [](const wchar_t* p) {
            const DWORD a = ::GetFileAttributesW(p);
            return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
        });
    };
    // Up to the first folder that is there, then down again making each.
    std::vector<size_t> todo;   // the lengths of `d` still to make, the deepest first
    for (size_t len = d.size(); !is_dir(len);) {
        todo.push_back(len);
        const size_t cut = d.find_last_of(L'\\', len - 1);
        if (cut == std::wstring::npos || cut < 2)
            break;
        len = cut == 2 && d[1] == L':' ? 3 : cut;   // ("C:\x" -> "C:\")
        if (len <= 3 && !is_dir(len))
            break;   // no such drive (or a share's server alone)
    }
    for (size_t i = todo.size(); i-- > 0;) {
        const bool made = at_len(todo[i], [](const wchar_t* p) {
            return ::CreateDirectoryW(p, nullptr) != FALSE || ::GetLastError() == ERROR_ALREADY_EXISTS;
        });
        if (!made)
            return false;
    }
    return is_dir(d.size());
}

// ---- reading -------------------------------------------------------------------

bool enumerate(const std::wstring& dir, Listing& out, const std::atomic<bool>& cancel,
               const std::function<void(const Listing&, size_t from)>& progress, int progress_ms)
{
    out.dir = dir;
    out.entries.clear();
    out.names.clear();
    out.dirs = out.files = 0;
    out.bytes = 0;
    out.error = 0;

    // "C:" alone is the drive's current folder: its root is meant.
    std::wstring open = dir;
    if (open.size() == 2 && open[1] == L':')
        open += L'\\';
    HANDLE h = ::CreateFileW(long_path(open).c_str(), FILE_LIST_DIRECTORY,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        out.error = ::GetLastError();
        return false;
    }

    // One call fills the whole buffer: a few thousand entries a trip to the kernel.
    // Some file servers (SMB1, a few NAS boxes) refuse a buffer over 64 KB
    // with "the parameter is incorrect": the read starts again at 64 KB.
    DWORD kBuffer = 256 * 1024;
    std::vector<uint8_t> buffer(kBuffer);
    using clock = std::chrono::steady_clock;
    auto   told_at = clock::now();
    size_t told    = 0;
    bool   first   = true;
    bool   ok      = true;

    for (;;) {
        if (cancel.load(std::memory_order_relaxed)) {
            ok = false;
            break;
        }
        if (!::GetFileInformationByHandleEx(h, first ? FileFullDirectoryRestartInfo : FileFullDirectoryInfo,
                                            buffer.data(), kBuffer)) {
            const DWORD e = ::GetLastError();
            if (first && e == ERROR_INVALID_PARAMETER && kBuffer > 64 * 1024) {
                kBuffer = 64 * 1024;
                continue;
            }
            // A folder with nothing at all in it -- a drive's empty root, which
            // has not even "." and ".." -- answers the first call with "file
            // not found": that is an empty folder, not an error.
            if (e != ERROR_NO_MORE_FILES && !(first && e == ERROR_FILE_NOT_FOUND)) {
                out.error = e;
                ok        = out.entries.size() > 0;   // what was read is still shown
            }
            break;
        }
        first = false;
        const FILE_FULL_DIR_INFO* info = (const FILE_FULL_DIR_INFO*)buffer.data();
        for (;;) {
            const wchar_t* name = info->FileName;
            const int      len  = (int)(info->FileNameLength / sizeof(wchar_t));
            const bool     dots = name[0] == L'.' && (len == 1 || (len == 2 && name[1] == L'.'));
            if (!dots && len > 0 && len < 0xFFFF) {
                Entry e;
                e.name  = (uint32_t)out.names.size();
                e.len   = (uint16_t)len;
                e.attrs = info->FileAttributes;
                e.mtime = info->LastWriteTime.QuadPart;
                e.ctime = info->CreationTime.QuadPart;
                const bool is_dir = (e.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
                e.size            = is_dir ? 0 : info->EndOfFile.QuadPart;
                e.ext             = (uint16_t)len;
                if (!is_dir)
                    for (int i = len - 1; i > 0; --i)   // a leading dot is a name, not an extension
                        if (name[i] == L'.') {
                            e.ext = (uint16_t)i;
                            break;
                        }
                out.names.insert(out.names.end(), name, name + len);
                out.entries.push_back(e);
                if (is_dir)
                    ++out.dirs;
                else {
                    ++out.files;
                    out.bytes += e.size;
                }
            }
            if (info->NextEntryOffset == 0)
                break;
            info = (const FILE_FULL_DIR_INFO*)((const uint8_t*)info + info->NextEntryOffset);
        }
        if (progress) {
            const auto now = clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - told_at).count() >= progress_ms) {
                progress(out, told);
                told    = out.entries.size();
                told_at = now;
            }
        }
    }
    ::CloseHandle(h);
    return ok;
}

uint32_t visit_dir(const std::wstring& dir, const std::atomic<bool>& cancel, const std::function<void(const DirEntry&)>& each)
{
    std::wstring open = dir;
    if (open.size() == 2 && open[1] == L':')
        open += L'\\';
    const HANDLE h = ::CreateFileW(long_path(open).c_str(), FILE_LIST_DIRECTORY,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return ::GetLastError();
    // (As enumerate(): a buffer a trip, 64 KB where a server refuses more.)
    DWORD                size = 256 * 1024;
    std::vector<uint8_t> buffer(size);
    bool                 first = true;
    uint32_t             error = 0;
    while (!cancel.load(std::memory_order_relaxed)) {
        if (!::GetFileInformationByHandleEx(h, first ? FileFullDirectoryRestartInfo : FileFullDirectoryInfo, buffer.data(),
                                            size)) {
            const DWORD e = ::GetLastError();
            if (first && e == ERROR_INVALID_PARAMETER && size > 64 * 1024) {
                size = 64 * 1024;
                continue;
            }
            if (e != ERROR_NO_MORE_FILES && !(first && e == ERROR_FILE_NOT_FOUND))
                error = e;
            break;
        }
        first = false;
        const FILE_FULL_DIR_INFO* info = (const FILE_FULL_DIR_INFO*)buffer.data();
        for (;;) {
            const wchar_t* name = info->FileName;
            const int      len  = (int)(info->FileNameLength / sizeof(wchar_t));
            const bool     dots = name[0] == L'.' && (len == 1 || (len == 2 && name[1] == L'.'));
            if (!dots && len > 0 && len < 0xFFFF) {
                DirEntry d;
                d.name            = name;
                d.len             = len;
                d.attrs           = info->FileAttributes;
                const bool is_dir = (d.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
                d.size            = is_dir ? 0 : info->EndOfFile.QuadPart;
                d.mtime           = info->LastWriteTime.QuadPart;
                d.ctime           = info->CreationTime.QuadPart;
                d.ext             = len;
                if (!is_dir)
                    for (int i = len - 1; i > 0; --i)
                        if (name[i] == L'.') {
                            d.ext = i;
                            break;
                        }
                each(d);
            }
            if (info->NextEntryOffset == 0)
                break;
            info = (const FILE_FULL_DIR_INFO*)((const uint8_t*)info + info->NextEntryOffset);
        }
    }
    ::CloseHandle(h);
    return error;
}

// ---- the tables names are compared by ---------------------------------------------

void listing_tables(wchar_t* g_upper, wchar_t* g_order)
{
    for (int i = 0; i < 65536; ++i)
        g_upper[i] = (wchar_t)i;
    ::CharUpperBuffW(g_upper + 1, 65535);
    // The letter under an accent: what Windows takes a composed letter apart
    // into, when that is one letter followed only by combining marks. Latin,
    // Greek and Cyrillic and their additions; everything else orders as itself.
    for (int i = 0; i < 65536; ++i)
        g_order[i] = g_upper[i];
    for (int i = 0x00C0; i < 0x2000; ++i) {
        const wchar_t in = (wchar_t)i;
        wchar_t       out[8];
        const int     n = ::FoldStringW(MAP_COMPOSITE, &in, 1, out, 8);
        if (n < 2 || out[0] == in)
            continue;
        bool marks = true;
        for (int k = 1; k < n && marks; ++k)
            marks = out[k] >= 0x0300 && out[k] <= 0x036F;
        if (marks)
            g_order[i] = g_upper[(uint16_t)out[0]];
    }
}

} // namespace fx

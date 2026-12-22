// Reading a folder -- see listing.h.

#include "src/listing.h"

#include "src/marks.h"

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

// ---- ordering ------------------------------------------------------------------

namespace {

// Upper case for every UTF-16 unit: what the system's own case-insensitive
// names use, at a table lookup a character. Filled by listing_init(), before
// any worker runs -- not a function's static, whose first use would be two
// workers at once.
wchar_t g_upper[65536];

// What names are ordered by (and only ordered: two names are the same name by
// g_upper alone): upper case, and a letter with an accent as the letter under
// it, so a-cedilla-a-tilde-o stands beside "acao" rather than after "zebra". Punctuation
// and symbols keep their code order. Filled with g_upper.
wchar_t g_order[65536];

inline const wchar_t* upper_table() { return g_upper; }

inline bool digit(wchar_t c) { return c >= L'0' && c <= L'9'; }

} // namespace

void listing_init()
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

void fold(std::wstring& s)
{
    for (wchar_t& c : s)
        c = g_upper[(uint16_t)c];
}

bool device_name(const std::wstring& name)
{
    std::wstring base = name.substr(0, name.find(L'.'));
    while (!base.empty() && base.back() == L' ')
        base.pop_back();
    for (wchar_t& ch : base)
        if (ch >= L'a' && ch <= L'z')
            ch = (wchar_t)(ch - L'a' + L'A');
    if (base == L"CON" || base == L"PRN" || base == L"AUX" || base == L"NUL" || base == L"CONIN$" || base == L"CONOUT$")
        return true;
    if (base.size() == 4 && (base.compare(0, 3, L"COM") == 0 || base.compare(0, 3, L"LPT") == 0)) {
        const wchar_t d = base[3];
        return (d >= L'1' && d <= L'9') || d == 0x00B9 || d == 0x00B2 || d == 0x00B3;
    }
    return false;
}

std::string bad_name_why(const std::wstring& name, bool disk)
{
    for (const wchar_t c : name)
        if (c < 32 || wcschr(L"\\/:*?\"<>|", c))
            return "a name cannot have any of  \\ / : * ? \" < > |  nor a control character";
    if (name.size() > 255)
        return "a name can have 255 characters at most";
    if (disk && device_name(name))
        return "\"" + narrow(name) + "\" is a name Windows keeps for a device";
    return std::string();
}

// Searching goes by g_order, not g_upper: without case and without accents,
// so "acao" finds "Ação" (and "ação" finds "Acao") -- the way names are sorted.
void fold_search(std::wstring& s)
{
    for (wchar_t& c : s)
        c = g_order[(uint16_t)c];
}

bool is_pattern(const wchar_t* needle, int n)
{
    for (int k = 0; k < n; ++k)
        if (needle[k] == L'*' || needle[k] == L'?')
            return true;
    return false;
}

// A pattern with * (any run of letters, none too) or ? (one letter), over the
// whole name, as Windows' own "*.mp3": the letters written are the hits.
// Classic one-star backtracking: on a miss after a star, the star takes one
// more letter and the hits from there are dropped.
bool glob(const wchar_t* name, int len, const wchar_t* needle, int n, std::vector<int>* hits)
{
    int    i = 0, j = 0, star = -1, mark = 0;
    size_t hmark = 0;
    while (i < len) {
        if (j < n && needle[j] != L'*' && (needle[j] == L'?' || g_order[(uint16_t)name[i]] == needle[j])) {
            if (hits && needle[j] != L'?')
                hits->push_back(i);
            ++i;
            ++j;
        } else if (j < n && needle[j] == L'*') {
            star  = j++;
            mark  = i;
            hmark = hits ? hits->size() : 0;
        } else if (star >= 0) {
            j = star + 1;
            i = ++mark;
            if (hits)
                hits->resize(hmark);
        } else {
            return false;
        }
    }
    while (j < n && needle[j] == L'*')
        ++j;
    return j == n;
}

int match(const wchar_t* name, int len, const wchar_t* needle, int n, bool partial, int* at, std::vector<int>* hits)
{
    if (n <= 0)
        return 2;
    for (int k = 0; k < n; ++k) {
        if (needle[k] != L'*' && needle[k] != L'?')
            continue;
        // Wildcards: the whole name against the pattern, full match or none.
        if (glob(name, len, needle, n, hits)) {
            if (at)
                *at = hits && !hits->empty() ? (*hits)[0] : 0;
            return 2;
        }
        if (hits)
            hits->clear();
        return 0;
    }
    const wchar_t first = needle[0];
    for (int s = 0; s + n <= len; ++s) {
        if (g_order[(uint16_t)name[s]] != first)
            continue;
        int k = 1;
        while (k < n && g_order[(uint16_t)name[s + k]] == needle[k])
            ++k;
        if (k == n) {
            if (at)
                *at = s;
            if (hits)
                for (int i = 0; i < n; ++i)
                    hits->push_back(s + i);
            return 2;
        }
    }
    if (!partial)
        return 0;
    int k = 0;
    for (int i = 0; i < len && k < n; ++i)
        if (g_order[(uint16_t)name[i]] == needle[k]) {
            if (hits)
                hits->push_back(i);
            ++k;
        }
    if (k == n)
        return 1;
    if (hits)
        hits->clear();
    return 0;
}

namespace {

inline bool alnum(wchar_t c)
{
    // Letters and digits of any script: what is not punctuation, a space or a symbol.
    if (c >= L'0' && c <= L'9')
        return true;
    // (0x2000-0x2FFF: general punctuation, arrows, symbols, boxes.)
    return g_upper[(uint16_t)c] != c || (c >= L'A' && c <= L'Z') ||
           (c >= 0x00C0 && c != 0x00D7 && c != 0x00F7 && !(c >= 0x2000 && c < 0x3000));
}

inline bool lower(wchar_t c) { return g_upper[(uint16_t)c] != c; }

// Where a word starts: the name's start, after a space or punctuation
// ("my_report", "a-b", "x.y", "(1)"), a capital after a small letter
// ("myReport"), digits after letters and letters after digits ("img2024").
bool word_start(const wchar_t* name, int i)
{
    if (i == 0)
        return true;
    const wchar_t a = name[i - 1], b = name[i];
    if (!alnum(a))
        return alnum(b);
    if (lower(a) && alnum(b) && !digit(b) && !lower(b))
        return true;
    return digit(a) != digit(b);
}

// The stem's length: up to the last dot (a leading dot is part of the name).
int stem_len(const wchar_t* name, int len)
{
    for (int i = len - 1; i > 0; --i)
        if (name[i] == L'.')
            return i;
    return len;
}

} // namespace

int match_score(const wchar_t* name, int len, const wchar_t* needle, int n, bool partial, std::vector<int>* hits)
{
    if (hits)
        hits->clear();
    if (n <= 0)
        return 0;
    if (is_pattern(needle, n)) {
        if (!glob(name, len, needle, n, hits))
            return 0;
        return 1000 - std::min(len, 500);   // the shorter name first
    }
    // Held as written: the best of every place it is held at.
    int best = -1, best_at = -1;
    const int stem = stem_len(name, len);
    for (int s = 0; s + n <= len; ++s) {
        int k = 0;
        while (k < n && g_order[(uint16_t)name[s + k]] == needle[k])
            ++k;
        if (k < n)
            continue;
        int sc = 10000;
        if (s == 0 && (n == len || n == stem))
            sc += 3000;   // the whole name, or the whole name but its extension
        if (s == 0)
            sc += 1500;
        else if (word_start(name, s))
            sc += 900;
        if (s + n == len || s + n == stem || (s + n < len && word_start(name, s + n)))
            sc += 200;   // ends where a word does
        sc -= std::min(s, 200) * 3;
        sc -= std::min(len - n, 300);
        if (sc > best) {
            best    = sc;
            best_at = s;
        }
    }
    if (best >= 0) {
        if (hits)
            for (int i = 0; i < n; ++i)
                hits->push_back(best_at + i);
        return best;
    }
    if (!partial)
        return 0;
    // Its letters in order: the best way to pick them, letters side by side
    // and at word starts counting most, each letter skipped a little against.
    // score[k][i]: needle[0..k] taken, needle[k] at name[i]. Over a long
    // name, the first way found (greedy) is enough.
    const int kMostDp = 512;
    if (len > kMostDp) {
        std::vector<int> greedy;
        if (match(name, len, needle, n, true, nullptr, &greedy) != 1)
            return 0;
        int sc = 0;
        for (size_t q = 0; q < greedy.size(); ++q)
            sc += 10 + (word_start(name, greedy[q]) ? 15 : 0) + (q > 0 && greedy[q] == greedy[q - 1] + 1 ? 20 : 0);
        if (hits)
            *hits = greedy;
        return sc;
    }
    const int kNo = -1000000000;
    // One buffer for each thread, kept between names (a sort of 100,000 partial
    // matches allocated two tables a name); the way back (`from`) only when the
    // letters are wanted -- a ranking needs the score alone.
    static thread_local std::vector<int> score_buf, from_buf;
    const size_t cells = (size_t)n * (size_t)len;
    score_buf.assign(cells, kNo);
    if (hits)
        from_buf.assign(cells, -1);
    std::vector<int>& score = score_buf;
    int* const        from  = hits ? from_buf.data() : nullptr;
    for (int k = 0; k < n; ++k) {
        // The best of score[k-1][j] + j for j < i - 1: a gap of i - j - 1 letters
        // costs one point a letter.
        int run = kNo, run_at = -1;
        for (int i = 0; i < len; ++i) {
            if (k > 0 && i >= 2) {
                const int j = i - 2;
                const int v = score[(size_t)(k - 1) * len + j];
                if (v > kNo && v + j > run) {
                    run    = v + j;
                    run_at = j;
                }
            }
            if (g_order[(uint16_t)name[i]] != needle[k])
                continue;
            const int bonus = 10 + (word_start(name, i) ? 15 : 0) + (i == 0 ? 10 : 0);
            int       v = kNo, at = -1;
            if (k == 0) {
                v = bonus - std::min(i, 30);
            } else {
                if (i >= 1) {
                    const int adj = score[(size_t)(k - 1) * len + (i - 1)];
                    if (adj > kNo) {
                        v  = adj + bonus + 20;
                        at = i - 1;
                    }
                }
                if (run > kNo && run - i + 1 + bonus > v) {
                    v  = run - i + 1 + bonus;
                    at = run_at;
                }
            }
            score[(size_t)k * len + i] = v;
            if (from)
                from[(size_t)k * len + i] = at;
        }
    }
    int end = -1, top = kNo;
    for (int i = 0; i < len; ++i)
        if (score[(size_t)(n - 1) * len + i] > top) {
            top = score[(size_t)(n - 1) * len + i];
            end = i;
        }
    if (end < 0 || top <= kNo)
        return 0;
    if (hits && from) {
        hits->assign((size_t)n, 0);
        int i = end;
        for (int k = n - 1; k >= 0 && i >= 0; --k) {
            (*hits)[(size_t)k] = i;
            i                  = from[(size_t)k * len + i];
        }
    }
    return top - std::min(len - n, 100) / 4;
}

int compare_natural(const wchar_t* a, int na, const wchar_t* b, int nb)
{
    const wchar_t* up  = g_order;
    int            tie = 0;   // the first place they differ only by an accent: what decides when nothing else does
    int i = 0, j = 0;
    while (i < na && j < nb) {
        const wchar_t ca = a[i], cb = b[j];
        if (digit(ca) && digit(cb)) {
            // Two runs of digits: the longer number (leading zeros aside) is the larger.
            int si = i, sj = j;
            while (si < na && a[si] == L'0') ++si;
            while (sj < nb && b[sj] == L'0') ++sj;
            int ei = si, ej = sj;
            while (ei < na && digit(a[ei])) ++ei;
            while (ej < nb && digit(b[ej])) ++ej;
            if (ei - si != ej - sj)
                return (ei - si) < (ej - sj) ? -1 : 1;
            for (int k = 0; k < ei - si; ++k)
                if (a[si + k] != b[sj + k])
                    return a[si + k] < b[sj + k] ? -1 : 1;
            // The same value: fewer leading zeros first, decided at the end.
            i = ei;
            j = ej;
            continue;
        }
        const wchar_t ua = up[(uint16_t)ca], ub = up[(uint16_t)cb];
        if (ua != ub)
            return ua < ub ? -1 : 1;
        if (tie == 0) {
            const wchar_t xa = g_upper[(uint16_t)ca], xb = g_upper[(uint16_t)cb];
            if (xa != xb)
                tie = xa < xb ? -1 : 1;
        }
        ++i;
        ++j;
    }
    if (i < na) return 1;
    if (j < nb) return -1;
    if (tie != 0)
        return tie;
    return na < nb ? -1 : na > nb ? 1 : 0;
}

uint64_t name_hash(const wchar_t* name, int len)
{
    uint64_t h = 1469598103934665603ull;   // FNV-1a over the upper-cased units
    for (int i = 0; i < len; ++i) {
        h ^= (uint64_t)g_upper[(uint16_t)name[i]];
        h *= 1099511628211ull;
    }
    return h;
}

bool same_name(const wchar_t* a, int na, const wchar_t* b, int nb)
{
    if (na != nb)
        return false;
    for (int i = 0; i < na; ++i)
        if (g_upper[(uint16_t)a[i]] != g_upper[(uint16_t)b[i]])
            return false;
    return true;
}

namespace {

std::atomic<TypeNameFn> g_type_names{ nullptr };

// Entries ia and ib in `spec`'s order. `tx`, `ty`: their type names, for a
// sort by Type (null: by extension). `marked`: for a sort by Mark, each
// entry's mark looked up once (null: asked of marks::has at each compare).
bool entry_less(const Listing& l, const SortSpec& spec, uint32_t ia, uint32_t ib, const std::wstring* tx,
                const std::wstring* ty, const uint8_t* marked = nullptr)
{
    const Entry*   es    = l.entries.data();
    const wchar_t* names = l.names.data();
    const Entry&   x     = es[ia];
    const Entry&   y     = es[ib];
    if (spec.folders_first) {
        const bool dx = Listing::is_dir(x), dy = Listing::is_dir(y);
        if (dx != dy)
            return dx;   // folders stay on top either way round
    }
    int c = 0;
    switch (spec.key) {
    case SortKey::Modified:
        c = x.mtime < y.mtime ? -1 : x.mtime > y.mtime ? 1 : 0;
        break;
    case SortKey::Size:
        c = x.size < y.size ? -1 : x.size > y.size ? 1 : 0;
        break;
    case SortKey::Created:
        c = x.ctime < y.ctime ? -1 : x.ctime > y.ctime ? 1 : 0;
        break;
    case SortKey::Attributes:
        c = x.attrs < y.attrs ? -1 : x.attrs > y.attrs ? 1 : 0;
        break;
    case SortKey::Mark: {
        // Marked first (ascending); ties by name, as every field's.
        const bool mx = marked ? marked[ia] != 0 : marks::has(l, ia);
        const bool my = marked ? marked[ib] != 0 : marks::has(l, ib);
        c             = mx == my ? 0 : mx ? -1 : 1;
        break;
    }
    case SortKey::Crc32:
    case SortKey::Md5:
    case SortKey::Sha1:
    case SortKey::Sha256: {
        // Those with a hash first, whichever way round (the rest are still
        // being worked out, or have none); equal ones side by side.
        static const std::string none;
        const std::string& hx = ia < l.hashes.size() ? l.hashes[ia] : none;
        const std::string& hy = ib < l.hashes.size() ? l.hashes[ib] : none;
        const bool         kx = hx.size() > 1, ky = hy.size() > 1;
        if (kx != ky)
            return kx;
        if (kx)
            c = hx.compare(hy);
        break;
    }
    case SortKey::Type:
        // By the name the Type column shows ("JPEG image" for .jpg and .jpeg alike).
        if (tx && ty) {
            if (tx != ty)
                c = compare_natural(tx->data(), (int)tx->size(), ty->data(), (int)ty->size());
            break;
        }
        [[fallthrough]];   // no names known: by extension
    case SortKey::Extension:
        c = compare_natural(names + x.name + x.ext, x.len - x.ext, names + y.name + y.ext, y.len - y.ext);
        break;
    default:
        break;
    }
    if (c == 0) {
        c = compare_natural(names + x.name, x.len, names + y.name, y.len);
        if (spec.key != SortKey::Name)
            return c != 0 ? c < 0 : ia < ib;   // ties by name, always ascending
    }
    if (c == 0)
        return ia < ib;
    return spec.descending ? c > 0 : c < 0;
}

} // namespace

void set_type_names(TypeNameFn fn) { g_type_names.store(fn); }

const std::wstring* type_of(const Listing& l, uint32_t index)
{
    if (index < l.kinds.size() && !l.kinds[index].empty())
        return &l.kinds[index];
    const TypeNameFn fn = g_type_names.load();
    if (!fn)
        return nullptr;
    const Entry& e = l.entries[index];
    return &fn(l.name(e) + e.ext, e.len - e.ext, Listing::is_dir(e));
}

bool sort_less(const Listing& l, const SortSpec& spec, uint32_t ia, uint32_t ib)
{
    if (spec.key == SortKey::Type)
        return entry_less(l, spec, ia, ib, type_of(l, ia), type_of(l, ib));
    return entry_less(l, spec, ia, ib, nullptr, nullptr);
}

namespace {

// `v` sorted by `less` (which never calls two entries equal: ties go by
// index, so the result is the one std::sort gives). A big one on several
// threads: each sorts a slice, then the slices are merged pairwise, the pairs
// of a round side by side. A folder of a million entries was one thread's
// sort with a natural compare at every step (and every header click there).
template <class Less>
void sort_parallel(std::vector<uint32_t>& v, const Less& less)
{
    const size_t   n  = v.size();
    const unsigned hw = std::thread::hardware_concurrency();
    const size_t   parts = std::min<size_t>(hw ? hw : 1, 8);
    if (n < 50000 || parts < 2) {
        std::sort(v.begin(), v.end(), less);
        return;
    }
    std::vector<size_t> at(parts + 1);
    for (size_t i = 0; i <= parts; ++i)
        at[i] = n * i / parts;
    {
        std::vector<std::thread> ts;
        for (size_t i = 1; i < parts; ++i)
            ts.emplace_back([&, i] { std::sort(v.begin() + (ptrdiff_t)at[i], v.begin() + (ptrdiff_t)at[i + 1], less); });
        std::sort(v.begin(), v.begin() + (ptrdiff_t)at[1], less);
        for (std::thread& t : ts)
            t.join();
    }
    std::vector<uint32_t> tmp(n);
    while (at.size() > 2) {
        std::vector<size_t>      next;
        std::vector<std::thread> ts;
        for (size_t i = 0; i + 1 < at.size(); i += 2) {
            next.push_back(at[i]);
            if (i + 2 < at.size()) {
                const size_t a = at[i], b = at[i + 1], e = at[i + 2];
                ts.emplace_back([&, a, b, e] {
                    std::merge(v.begin() + (ptrdiff_t)a, v.begin() + (ptrdiff_t)b, v.begin() + (ptrdiff_t)b,
                               v.begin() + (ptrdiff_t)e, tmp.begin() + (ptrdiff_t)a, less);
                });
            } else
                std::copy(v.begin() + (ptrdiff_t)at[i], v.begin() + (ptrdiff_t)at[i + 1], tmp.begin() + (ptrdiff_t)at[i]);
        }
        next.push_back(n);
        for (std::thread& t : ts)
            t.join();
        v.swap(tmp);
        at.swap(next);
    }
}

} // namespace

void sort_order(const Listing& l, const SortSpec& spec, std::vector<uint32_t>& order)
{
    const size_t n = l.entries.size();
    order.clear();
    order.reserve(n);
    for (size_t i = 0; i < n; ++i)
        if (!(l.entries[i].flags & kGone))
            order.push_back((uint32_t)i);
    if (spec.key == SortKey::Mark) {
        // Each entry's mark looked up once, here (a hash look-up a compare
        // was ~40 of them an entry); the comparisons then only read bytes.
        std::vector<uint8_t> marked;
        marks::fill(l, marked);
        sort_parallel(order, [&](uint32_t ia, uint32_t ib) {
            return entry_less(l, spec, ia, ib, nullptr, nullptr, marked.data());
        });
        return;
    }
    if (spec.key != SortKey::Type) {
        sort_parallel(order, [&](uint32_t ia, uint32_t ib) { return entry_less(l, spec, ia, ib, nullptr, nullptr); });
        return;
    }
    // By Type: each entry's type name looked up once (one per extension is
    // asked of the shell; the rest come from its cache), not at every comparison.
    // (Looked up here, on this thread: the comparisons then only read them.)
    std::vector<const std::wstring*> types(n, nullptr);
    for (uint32_t i : order)
        types[i] = type_of(l, i);
    sort_parallel(order, [&](uint32_t ia, uint32_t ib) { return entry_less(l, spec, ia, ib, types[ia], types[ib]); });
}

size_t sort_place(const Listing& l, const SortSpec& spec, const std::vector<uint32_t>& order, uint32_t index)
{
    return (size_t)(std::upper_bound(order.begin(), order.end(), index,
                                     [&](uint32_t a, uint32_t b) { return sort_less(l, spec, a, b); }) -
                    order.begin());
}

} // namespace fx

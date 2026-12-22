// Filo's own copy / move engine and parallel delete -- see fastops.h.
//
// Ported to C++ from rustyfiles (crates/rf-win/src/fastcopy.rs, fastdelete.rs),
// MIT License, Copyright (c) 2026 Özer Güzel (gelenmedya); the full notice is in
// fastops.h and on Filo's About page (src/about.cpp).

#include "src/fastops.h"

#include "src/disks.h"
#include "src/listing.h"
#include "src/sizes.h"

#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <deque>
#include <iterator>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace fastops {

namespace {

using Clock = std::chrono::steady_clock;

// Files of this size or more start first (they set the pace; small ones fill the gaps).
const uint64_t kBig = 8ull << 20;
// In a journaled job, files of this size or more are copied restartably
// (Windows keeps the progress in the target), so one cut off by a crash goes
// on mid-file. The bookkeeping costs about 30 % (rustyfiles measured 1 GB: 364
// against 285 ms), and a smaller file copies again in about a second.
const uint64_t kRestartable = 2ull << 30;
// A rename counts as this many bytes of progress.
const uint64_t kRenameWeight = 64ull << 10;
// Finished files' records are put on the disk at most this often (a lost one
// only means that file is looked at again on resume).
const auto kJournalSync = std::chrono::milliseconds(250);
// The attributes a copied folder is given from its original, once its contents are in.
const DWORD kDirAttrs = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE |
                        FILE_ATTRIBUTE_NOT_CONTENT_INDEXED;

// ---- small things ------------------------------------------------------------------

std::wstring upper(std::wstring s)
{
    if (!s.empty())
        ::CharUpperBuffW(&s[0], (DWORD)s.size());
    return s;
}

std::wstring leaf_of(const std::wstring& p)
{
    const size_t cut = p.find_last_of(L'\\');
    return cut == std::wstring::npos ? p : p.substr(cut + 1);
}

// "C:\a\b" -> "C:\a", "C:\a" -> "C:\", "\\srv\share\a" -> "\\srv\share".
std::wstring parent_of(const std::wstring& p)
{
    const size_t cut = p.find_last_of(L'\\');
    if (cut == std::wstring::npos)
        return std::wstring();
    if (cut == 2 && p.size() > 3 && p[1] == L':')
        return p.substr(0, 3);
    return p.substr(0, cut);
}

std::wstring join(const std::wstring& dir, const std::wstring& name)
{
    if (!dir.empty() && dir.back() == L'\\')
        return dir + name;
    return dir + L'\\' + name;
}

size_t depth_of(const std::wstring& p) { return (size_t)std::count(p.begin(), p.end(), L'\\'); }

DWORD attrs_of(const std::wstring& p) { return ::GetFileAttributesW(long_path(p).c_str()); }
bool  exists(const std::wstring& p) { return attrs_of(p) != INVALID_FILE_ATTRIBUTES; }

struct Seen
{
    DWORD    attrs = 0;
    uint64_t size  = 0;
    FILETIME time{};
    FILETIME made{};   // created
};

bool stat(const std::wstring& p, Seen& s)
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!::GetFileAttributesExW(long_path(p).c_str(), GetFileExInfoStandard, &a))
        return false;
    s.attrs = a.dwFileAttributes;
    s.size  = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    s.time  = a.ftLastWriteTime;
    s.made  = a.ftCreationTime;
    return true;
}

uint64_t ticks(const FILETIME& f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; }

// Same size and modification time (CopyFile2 keeps it; 2 s of slack for FAT and exFAT sticks).
bool same_meta(const std::wstring& a, const std::wstring& b)
{
    Seen x, y;
    if (!stat(a, x) || !stat(b, y) || x.size != y.size)
        return false;
    const uint64_t s = ticks(x.time), t = ticks(y.time);
    return (s > t ? s - t : t - s) <= 20000000ull;
}

// What an item is on its volume: the volume and the whole file id --
// FILE_ID_INFO's 128 bits. ReFS (a Dev Drive) ids do not fit in
// BY_HANDLE_FILE_INFORMATION's 64: cut to them, two files could seem one, and
// a Replace was taken for a file onto itself (nothing copied, said done). A
// volume that does not answer FileIdInfo is asked for the 64-bit one (as
// ops.cpp same_item()).
struct FileId
{
    bool                       ok    = false;
    bool                       whole = false;
    FILE_ID_INFO               info{};
    BY_HANDLE_FILE_INFORMATION old{};
};

FileId id_of(const std::wstring& p)
{
    FileId       out;
    const HANDLE h = ::CreateFileW(long_path(p).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return out;
    out.whole = ::GetFileInformationByHandleEx(h, FileIdInfo, &out.info, sizeof out.info) != 0;
    out.ok    = out.whole || ::GetFileInformationByHandle(h, &out.old) != 0;
    ::CloseHandle(h);
    return out;
}

bool same_id(const FileId& x, const FileId& y)
{
    if (!x.ok || !y.ok || x.whole != y.whole)
        return false;   // (one volume answers FileIdInfo and the other does not: not one volume)
    if (x.whole)
        return x.info.VolumeSerialNumber == y.info.VolumeSerialNumber &&
               memcmp(&x.info.FileId, &y.info.FileId, sizeof x.info.FileId) == 0;
    return x.old.dwVolumeSerialNumber == y.old.dwVolumeSerialNumber && x.old.nFileIndexHigh == y.old.nFileIndexHigh &&
           x.old.nFileIndexLow == y.old.nFileIndexLow;
}

// Two paths are one file or folder (volume and file id): Z: and
// \\nas\share, a junction, subst. "Replace" wrote the file over itself, and a
// move then deleted the "original", the only copy.
bool same_file(const std::wstring& a, const std::wstring& b)
{
    const FileId x = id_of(a);
    return x.ok && same_id(x, id_of(b));
}

// The settable attributes (what FileBasicInfo takes).
const DWORD kSettable = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE |
                        FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED |
                        0x00080000 /* PINNED */ | 0x00100000 /* UNPINNED */;

// An item's own attributes, through a handle opened on the item itself: a
// link is the link. (By path, SetFileAttributesW went to a link's target: a
// read-only link in a Replace's way had its TARGET's flag taken off for good.)
bool set_own_attrs(const std::wstring& p, DWORD attrs)
{
    const HANDLE h = ::CreateFileW(long_path(p).c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    FILE_BASIC_INFO b{};   // (zero times: left as they are)
    b.FileAttributes = (attrs & kSettable) ? (attrs & kSettable) : FILE_ATTRIBUTE_NORMAL;
    const bool ok    = ::SetFileInformationByHandle(h, FileBasicInfo, &b, sizeof b) != 0;
    ::CloseHandle(h);
    return ok;
}

// `inner` is `outer` or inside it, letters' case aside.
bool inside(const std::wstring& inner, const std::wstring& outer)
{
    std::wstring i = upper(inner), o = upper(outer);
    while (!i.empty() && i.back() == L'\\')
        i.pop_back();
    while (!o.empty() && o.back() == L'\\')
        o.pop_back();
    return i == o || (i.size() > o.size() && i.compare(0, o.size(), o) == 0 && i[o.size()] == L'\\');
}

// The same, by the folders themselves (volume serial and file index): a
// mapped drive, a subst drive or a junction spells one folder two ways, and
// "\\nas\share\a" into "Z:\a\sub" was not seen as a folder into itself.
// `inner` and each folder holding it, up to its root, against `outer`.
bool inside_by_id(const std::wstring& inner, const std::wstring& outer)
{
    // (`outer` asked once, not again at every level up.)
    const FileId out = id_of(outer);
    if (!out.ok)
        return false;
    std::wstring at = inner;
    while (!at.empty()) {
        // ("C:" alone is the drive's current folder: its root is meant.)
        // A share's root ("\\server\share") ends it too: above it is no folder.
        const bool drive = (at.size() == 2 || at.size() == 3) && at[1] == L':';
        const bool share = at.size() > 2 && at[0] == L'\\' && at[1] == L'\\' && std::count(at.begin() + 2, at.end(), L'\\') <= 1;
        const bool root  = drive || share;
        if (drive)
            at = at.substr(0, 2) + L"\\";
        if (same_id(id_of(at), out))
            return true;
        if (root)
            break;
        const std::wstring up = parent_of(at);
        if (up.size() >= at.size())
            break;
        at = up;
    }
    return false;
}

// FileDispositionInfoEx (Windows 10 1809+), spelled out: older SDK headers
// leave it out.
const FILE_INFO_BY_HANDLE_CLASS kDispositionEx = (FILE_INFO_BY_HANDLE_CLASS)21;
const ULONG kDispDelete = 0x1, kDispPosix = 0x2, kDispIgnoreReadOnly = 0x10;
struct DispositionEx
{
    ULONG Flags;
};

// A file or an empty folder deleted through a handle of its own, opened on the
// item itself: a link is the link. (By path, clearing a read-only link's flag
// with SetFileAttributesW went to its target: the target was given the link's
// attributes.) Read-only is ignored (1809+), or else taken off the item's own
// handle and put back when it stays. POSIX semantics: the name is gone at
// once even while a scanner or the indexer still holds the file, so its
// folder can go right after.
bool delete_item(const std::wstring& p)
{
    const std::wstring lp    = long_path(p);
    const DWORD        share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const DWORD        flags = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS;
    bool               attrs = true;
    HANDLE h = ::CreateFileW(lp.c_str(), DELETE | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, share, nullptr, OPEN_EXISTING, flags, nullptr);
    if (h == INVALID_HANDLE_VALUE && ::GetLastError() == ERROR_ACCESS_DENIED) {
        attrs = false;   // (allowed to delete it, not to change it)
        h     = ::CreateFileW(lp.c_str(), DELETE, share, nullptr, OPEN_EXISTING, flags, nullptr);
    }
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DispositionEx ex{ kDispDelete | kDispPosix | kDispIgnoreReadOnly };
    if (::SetFileInformationByHandle(h, kDispositionEx, &ex, sizeof ex)) {
        ::CloseHandle(h);
        return true;
    }
    DWORD e = ::GetLastError();
    // Not there (before 1809) or not on this file system (FAT, exFAT, some
    // shares): the plain disposition, a read-only flag taken off first.
    if (e == ERROR_INVALID_PARAMETER || e == ERROR_NOT_SUPPORTED || e == ERROR_INVALID_FUNCTION) {
        FILE_BASIC_INFO b{};
        const bool      ro = attrs && ::GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b) &&
                        (b.FileAttributes & FILE_ATTRIBUTE_READONLY);
        const DWORD     was = b.FileAttributes;
        if (ro) {
            FILE_BASIC_INFO off{};   // (zero times: left as they are)
            off.FileAttributes = (was & ~FILE_ATTRIBUTE_READONLY) ? (was & ~FILE_ATTRIBUTE_READONLY) : FILE_ATTRIBUTE_NORMAL;
            ::SetFileInformationByHandle(h, FileBasicInfo, &off, sizeof off);
        }
        FILE_DISPOSITION_INFO d{ TRUE };
        if (::SetFileInformationByHandle(h, FileDispositionInfo, &d, sizeof d)) {
            ::CloseHandle(h);
            return true;
        }
        e = ::GetLastError();
        if (ro) {
            FILE_BASIC_INFO back{};
            back.FileAttributes = was;
            ::SetFileInformationByHandle(h, FileBasicInfo, &back, sizeof back);
        }
    }
    ::CloseHandle(h);
    ::SetLastError(e);
    return false;
}

// A file deleted, read-only or not (a link to one: the link).
bool remove_file(const std::wstring& p) { return delete_item(p); }

// A folder (only when empty) or a link to one (the link only), the same way.
bool remove_dir(const std::wstring& p) { return delete_item(p); }

// A drive's root ("D:\") or a share's ("\\server\share"): never deleted here
// (Windows' engine refuses it with its own words).
bool is_root(const std::wstring& path)
{
    std::wstring p = path;
    while (p.size() > 1 && p.back() == L'\\')
        p.pop_back();
    if (p.size() == 2 && p[1] == L':')
        return true;
    if (p.size() > 2 && p[0] == L'\\' && p[1] == L'\\') {
        const size_t a = p.find(L'\\', 2);
        return a == std::wstring::npos || p.find(L'\\', a + 1) == std::wstring::npos;
    }
    return false;
}

// A link or junction (a name surrogate: what it names is elsewhere), from a
// listing's reparse tag. Other reparse points -- OneDrive's and other cloud
// placeholders, deduplicated files -- are the files themselves: copied as
// files, not handed to Windows' engine whole.
bool surrogate(DWORD attrs, DWORD tag)
{
    return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(tag);
}

// The same of one path (its own entry listed for its tag). Not told: a link.
bool is_link(const std::wstring& p, DWORD attrs)
{
    if (!(attrs & FILE_ATTRIBUTE_REPARSE_POINT))
        return false;
    WIN32_FIND_DATAW fd{};
    const HANDLE     h = ::FindFirstFileExW(long_path(p).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE)
        return true;
    ::FindClose(h);
    return surrogate(fd.dwFileAttributes, fd.dwReserved0);
}

// While the items are listed before the work: a pause holds it, and the job
// is told how many it found (every 500).
void looking(const Control& c, size_t& seen, size_t more)
{
    while (c.paused && c.paused->load() && !(c.cancel && c.cancel->load()))
        ::Sleep(100);
    const size_t before = seen;
    seen += more;
    if (c.looking && (before == 0 || before / 500 != seen / 500))
        c.looking(seen);
}

// Explorer windows told a folder changed (Filo's own watch sees it anyway).
void notify_dirs(const std::vector<std::wstring>& dirs)
{
    std::unordered_set<std::wstring> told;
    for (const std::wstring& d : dirs)
        if (!d.empty() && told.insert(upper(d)).second)
            ::SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, d.c_str(), nullptr);
}

int cores()
{
    const unsigned n = std::thread::hardware_concurrency();
    return n ? (int)n : 4;
}

// The drive ("C:") or share ("\\server\share") a path is on, to ask about each once.
std::wstring volume_key(const std::wstring& p)
{
    std::wstring s = p;
    if (s.compare(0, 8, L"\\\\?\\UNC\\") == 0)
        s = L"\\\\" + s.substr(8);
    else if (s.compare(0, 4, L"\\\\?\\") == 0)
        s = s.substr(4);
    if (s.size() >= 2 && s[1] == L':')
        return upper(s.substr(0, 2));
    if (s.compare(0, 2, L"\\\\") == 0) {
        const size_t a = s.find(L'\\', 2);
        const size_t b = a == std::wstring::npos ? a : s.find(L'\\', a + 1);
        return upper(s.substr(0, b));
    }
    return upper(s);
}

bool removable(const std::wstring& p)
{
    if (p.size() < 2 || p[1] != L':')
        return false;
    wchar_t root[] = L"X:\\";
    root[0]        = p[0];
    return ::GetDriveTypeW(root) == DRIVE_REMOVABLE;
}

// ---- the speed limit: one bucket for every copy ------------------------------------

std::atomic<uint64_t> g_limit{ 0 };
std::mutex            g_bucket_m;
double                g_tokens = 0;
Clock::time_point     g_bucket_at{};

// `bytes` went: waits as long as the limit asks (in slices, so a cancel or a
// pause is not held up by it).
void throttle(uint64_t bytes, const std::function<bool()>& stop)
{
    const uint64_t limit = g_limit.load();
    if (!limit)
        return;
    double wait = 0;
    {
        std::lock_guard<std::mutex> g(g_bucket_m);
        const auto now = Clock::now();
        if (g_bucket_at == Clock::time_point{}) {
            g_bucket_at = now;
            g_tokens    = (double)limit * 0.25;
        }
        g_tokens += std::chrono::duration<double>(now - g_bucket_at).count() * (double)limit;
        g_tokens    = std::min(g_tokens, (double)limit * 0.5);   // at most half a second of burst
        g_bucket_at = now;
        g_tokens -= (double)bytes;
        if (g_tokens < 0)
            wait = -g_tokens / (double)limit;
    }
    const auto until = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(wait));
    while (Clock::now() < until && !stop())
        ::Sleep((DWORD)std::max<int64_t>(
            1, std::min<int64_t>(100, std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count())));
}

// ---- the journal -------------------------------------------------------------------
//
// One file per running plan in the journals' folder, a record a line, fields
// split by tabs (no path holds one):
//   B m|c verify tag title           the job (tag: in its part files' names)
//   U replace src dst                each unit, in order
//   D dir                            a folder to make
//   N src dst                        a copied folder and its original
//   W unit                           a unit for Windows' engine
//   T r|c replace size unit src dst  one per task, in run order
//   P                                the plan is complete (synced)
//   F index                          task `index` finished (batched)
// A journal without P never copied anything. Ending a job removes it, so what
// is left in the folder is exactly the jobs that were cut off.

std::mutex   g_dir_m;
std::wstring g_dir;

std::wstring journal_dir()
{
    std::lock_guard<std::mutex> g(g_dir_m);
    return g_dir;
}

std::string field(const std::wstring& s)
{
    std::string out = narrow(s);
    for (char& ch : out)
        if (ch == '\t' || ch == '\n' || ch == '\r')
            ch = ' ';
    return out;
}

using Records = std::vector<std::vector<std::wstring>>;

std::string line_of(const std::vector<std::wstring>& r)
{
    std::string out;
    for (size_t i = 0; i < r.size(); ++i) {
        if (i)
            out += '\t';
        out += field(r[i]);
    }
    out += '\n';
    return out;
}

// Its whole records (a line cut by a crash is left out).
bool read_records(const std::wstring& path, Records& out)
{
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
    if (!ok)
        return false;
    size_t at = 0;
    while (at < text.size()) {
        const size_t end = text.find('\n', at);
        if (end == std::string::npos)
            break;   // torn tail
        std::vector<std::wstring> r;
        size_t                    f = at;
        while (true) {
            const size_t tab = text.find('\t', f);
            const size_t stop = tab == std::string::npos || tab > end ? end : tab;
            r.push_back(widen(text.substr(f, stop - f)));
            if (stop == end)
                break;
            f = stop + 1;
        }
        out.push_back(std::move(r));
        at = end + 1;
    }
    return true;
}

class Journal
{
public:
    // Made new (`fresh`) or opened to add to.
    static std::unique_ptr<Journal> open(const std::wstring& path, bool fresh)
    {
        const HANDLE h = ::CreateFileW(long_path(path).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                       fresh ? CREATE_NEW : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return nullptr;
        std::unique_ptr<Journal> j(new Journal());
        j->h_      = h;
        j->path_   = path;
        j->synced_ = Clock::now();
        return j;
    }
    ~Journal()
    {
        if (h_ != INVALID_HANDLE_VALUE) {
            write_out(false);
            ::CloseHandle(h_);
        }
    }

    const std::wstring& path() const { return path_; }

    void record(const std::vector<std::wstring>& r)
    {
        bool big;
        {
            std::lock_guard<std::mutex> g(m_);
            buf_ += line_of(r);
            big = buf_.size() >= (256u << 10);
        }
        if (big)
            write_out(false);
    }
    // Task `index` finished: on the disk within kJournalSync. Only the thread
    // whose turn it is writes and syncs, outside the buffer's lock: the other
    // copy threads go on adding to the buffer meanwhile (they all waited on
    // each sync).
    void done(size_t index)
    {
        bool due = false;
        {
            std::lock_guard<std::mutex> g(m_);
            buf_ += "F\t" + std::to_string(index) + "\n";
            const auto now = Clock::now();
            if (!flushing_ && now - synced_ >= kJournalSync) {
                flushing_ = true;
                synced_   = now;
                due       = true;
            }
        }
        if (due) {
            write_out(true);
            std::lock_guard<std::mutex> g(m_);
            flushing_ = false;
        }
    }
    bool sync()
    {
        {
            std::lock_guard<std::mutex> g(m_);
            synced_ = Clock::now();
        }
        return write_out(true);
    }
    // Ended: removed, or (`keep`) left for the next start.
    void close(bool keep)
    {
        write_out(keep);
        {
            std::lock_guard<std::mutex> w(w_);
            ::CloseHandle(h_);
            h_ = INVALID_HANDLE_VALUE;
        }
        if (!keep)
            ::DeleteFileW(long_path(path_).c_str());
    }

private:
    Journal() = default;
    // What is buffered onto the file (and the disk, `sync`): the buffer taken
    // under its lock, written under the file's (in order: one writer at a time).
    bool write_out(bool sync)
    {
        std::lock_guard<std::mutex> w(w_);
        std::string                 out;
        {
            std::lock_guard<std::mutex> g(m_);
            out.swap(buf_);
        }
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
    }

    HANDLE            h_ = INVALID_HANDLE_VALUE;
    std::wstring      path_;
    std::string       buf_;        // under m_
    std::mutex        m_;          // the buffer
    std::mutex        w_;          // the file (taken before m_, never inside it)
    Clock::time_point synced_;     // under m_
    bool              flushing_ = false;
};

// The process number a journal's name starts with ("1234-...jrn").
unsigned long pid_of(const std::wstring& name) { return std::wcstoul(name.c_str(), nullptr, 10); }

// A temporary name beside `dst` for a copy that replaces it.
std::wstring part_name(const std::wstring& dst, const std::wstring& tag)
{
    const std::wstring name = leaf_of(dst);
    std::wstring       p    = L"." + name + L"." + tag + L".filopart";
    if (p.size() > 255) {
        wchar_t h[20];
        swprintf(h, 20, L"%016llx", (unsigned long long)std::hash<std::wstring>()(upper(name)));
        p = L".~" + tag + L"-" + h + L".filopart";
    }
    return join(parent_of(dst), p);
}

// ---- the plan ----------------------------------------------------------------------

struct Task
{
    std::wstring src, dst;
    uint64_t     size    = 0;
    bool         rename  = false;
    bool         replace = false;
    bool         resume  = false;   // a restartable copy cut off: carried on where it stopped
    uint32_t     unit    = 0;
};

struct Plan
{
    std::vector<std::wstring>                              dirs;        // to make, parents first
    std::vector<uint32_t>                                  dir_units;   // ...and the unit each is of
    std::vector<std::pair<std::wstring, std::wstring>>     new_dirs;    // (original, copy): attributes after; a move's originals
    // ...and each original's attributes as the plan's listing gave them
    // (INVALID_FILE_ATTRIBUTES: not known -- a resumed plan's -- asked then).
    std::vector<DWORD>                                     new_dir_attrs;
    std::vector<Task>                                      tasks;
    std::vector<uint32_t>                                  whole;       // units for Windows' engine
    std::vector<size_t>                                    gone;
    std::vector<size_t>                                    same;        // units that are their own destination: nothing to do
};

// A name the journal can write and read back (UTF-8): not one with half a
// surrogate pair, which NTFS allows and UTF-8 cannot carry.
bool journal_safe(const wchar_t* s, int n = -1)
{
    return n == 0 || ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, n, nullptr, 0, nullptr, nullptr) > 0;
}
bool journal_safe(const std::wstring& s) { return journal_safe(s.data(), (int)s.size()); }

// A whole new folder: its folders and files. False: a link inside, a folder
// that could not be listed, or a name the journal cannot carry -- Windows'
// engine takes the unit whole.
// `attrs`: the folder's own, as already asked.
bool walk_new(const std::wstring& src, const std::wstring& dst, DWORD attrs, uint32_t unit, Plan& p, const Control& c, size_t& seen)
{
    p.dirs.push_back(dst);
    p.dir_units.push_back(unit);
    p.new_dirs.push_back({ src, dst });
    p.new_dir_attrs.push_back(attrs);
    std::vector<std::pair<std::wstring, std::wstring>> stack{ { src, dst } };
    size_t before = p.tasks.size() + p.dirs.size();
    while (!stack.empty()) {
        const size_t now = p.tasks.size() + p.dirs.size();
        looking(c, seen, now - before);
        before = now;
        if (c.cancel && c.cancel->load())
            return true;   // (the run stops before anything is written)
        const auto at = stack.back();
        stack.pop_back();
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
    }
    return true;
}

// Big files first, biggest first; then the rest taken from each destination folder in turn.
std::vector<Task> order(std::vector<Task> tasks)
{
    std::vector<Task> big, out;
    std::vector<std::deque<Task>>           folders;
    std::unordered_map<std::wstring, size_t> at;
    for (Task& t : tasks) {
        if (!t.rename && t.size >= kBig) {
            big.push_back(std::move(t));
            continue;
        }
        const std::wstring k  = upper(parent_of(t.dst));
        const auto         it = at.find(k);
        size_t             ix;
        if (it == at.end()) {
            ix = folders.size();
            at.emplace(k, ix);
            folders.emplace_back();
        } else
            ix = it->second;
        folders[ix].push_back(std::move(t));
    }
    std::stable_sort(big.begin(), big.end(), [](const Task& a, const Task& b) { return a.size > b.size; });
    out = std::move(big);
    out.reserve(tasks.size());
    for (bool any = true; any;) {
        any = false;
        for (auto& q : folders)
            if (!q.empty()) {
                out.push_back(std::move(q.front()));
                q.pop_front();
                any = true;
            }
    }
    return out;
}

// Parallel copies pay off on SSDs; a hard disk on either side only seeks more
// with many at once; shares and USB drives like a moderate number.
int threads_for(const Plan& p, const std::vector<Unit>& units)
{
    bool copies = false;
    for (const Task& t : p.tasks)
        copies = copies || !t.rename;
    if (!copies)
        return 4;
    std::unordered_set<std::wstring> seen;
    bool                             slow = false;
    auto hdd = [&](const std::wstring& path) {
        if (!seen.insert(volume_key(path)).second)
            return false;
        const int k = sizes::drive_kind(path);
        if (k == 2)
            return true;
        if (k != 1 || removable(path))
            slow = true;
        return false;
    };
    for (const Unit& u : units)
        if (hdd(u.src) || hdd(parent_of(u.dst)))
            return 2;
    return slow ? 4 : std::max(4, std::min(16, cores()));
}

// ---- running it ----------------------------------------------------------------------

struct Run
{
    explicit Run(const Control& c) : c(c) {}

    const Control& c;
    std::wstring   tag;
    bool           restartable = false;
    uint64_t       total       = 1;
    std::atomic<uint64_t> done{ 0 };
    // CopyFile2's cancel flag (it removes the partial file). Written with
    // InterlockedExchange, read by every copy thread and by CopyFile2 itself.
    volatile LONG  stop = 0;
    std::mutex        report_m;
    Clock::time_point last_report{};

    // (Filo ending cancels its jobs too: that is a cut-off, not the user's cancel.)
    bool cut() const { return c.cut_off && c.cut_off->load(); }
    bool user_cancel() const { return c.cancel && c.cancel->load() && !cut(); }
    bool cancelled()
    {
        if (user_cancel())
            ::InterlockedExchange(&stop, 1);
        return stop != 0 || cut();
    }
    void wait_if_paused()
    {
        while (c.paused && c.paused->load() && !cancelled())
            ::Sleep(100);
    }
    // `moved`: bytes CopyFile2 really copied, which the speed limit counts.
    // Not: a rename's weight, what is left of a file that failed (a 40 GB file
    // refused at once held every copy for its size at the limit), or what a
    // carried-on copy had done before the cut -- progress only.
    void add(uint64_t bytes, const std::wstring* name, bool moved)
    {
        done += bytes;
        if (moved)
            throttle(bytes, [this] { return cancelled() || (c.paused && c.paused->load()); });
        {
            std::lock_guard<std::mutex> g(report_m);
            const auto now = Clock::now();
            if (now - last_report < std::chrono::milliseconds(50))
                return;
            last_report = now;
        }
        report(name);
    }
    void report(const std::wstring* name)
    {
        if (c.bytes)
            c.bytes(std::min<uint64_t>(done.load(), total), total, name ? leaf_of(*name) : std::wstring());
    }
};

struct FileCtx
{
    Run*                run;
    const std::wstring* name;
    uint64_t            sent;
    bool                restart;   // carried on: its first chunk's count holds what was done before the cut
};

COPYFILE2_MESSAGE_ACTION CALLBACK on_chunk(const COPYFILE2_MESSAGE* m, PVOID p)
{
    FileCtx& f = *static_cast<FileCtx*>(p);
    if (m->Type == COPYFILE2_CALLBACK_CHUNK_FINISHED) {
        const uint64_t t     = m->Info.ChunkFinished.uliTotalBytesTransferred.QuadPart;
        const uint64_t delta = t > f.sent ? t - f.sent : 0;
        f.sent               = t;
        f.run->add(delta, f.name, !f.restart);
        f.restart = false;
    }
    f.run->wait_if_paused();
    if (f.run->user_cancel())
        return COPYFILE2_PROGRESS_CANCEL;
    // Filo is ending: stopped, not cancelled -- a restartable copy keeps what
    // it has for the next start.
    if (f.run->cut())
        return COPYFILE2_PROGRESS_STOP;
    return COPYFILE2_PROGRESS_CONTINUE;
}

// `restart`: carry on a restartable copy into the partial `dst` there.
// Buffered, as Explorer: rustyfiles measured unbuffered writes of big files
// twice as slow (1 GB: 755 ms against Windows' 348; buffered 285 against 265).
HRESULT copy_file(const std::wstring& src, const std::wstring& dst, uint64_t size, Run& run, bool restart)
{
    FileCtx                        ctx{ &run, &src, 0, restart };
    COPYFILE2_EXTENDED_PARAMETERS p{};
    p.dwSize      = sizeof p;
    p.dwCopyFlags = restart ? 0 : COPY_FILE_FAIL_IF_EXISTS;
    if (run.restartable && size >= kRestartable)
        p.dwCopyFlags |= COPY_FILE_RESTARTABLE;
    p.pfCancel           = (BOOL*)(LONG*)&run.stop;   // (BOOL and LONG: one 32-bit int)
    p.pProgressRoutine   = on_chunk;
    p.pvCallbackContext  = &ctx;
    const HRESULT hr     = ::CopyFile2(long_path(src).c_str(), long_path(dst).c_str(), &p);
    const uint64_t weight = std::max<uint64_t>(size, 1);   // (an empty file reports no chunk)
    if (ctx.sent < weight)
        run.add(weight - ctx.sent, nullptr, false);   // (an empty file, or the rest of one that failed)
    return hr;
}

// `from` over `to` (replacing it when asked), a read-only flag in the way
// cleared for it (and put back when it stays).
HRESULT move_into_place(const std::wstring& from, const std::wstring& to, bool replace)
{
    const std::wstring f = long_path(from), t = long_path(to);
    const DWORD        flags = replace ? MOVEFILE_REPLACE_EXISTING : 0;
    if (::MoveFileExW(f.c_str(), t.c_str(), flags))
        return S_OK;
    DWORD e = ::GetLastError();
    // (GetFileAttributesW does not follow a link: these are the item's own.
    // Set through the item's own handle too -- by path a link's target's.)
    const DWORD a = replace && e == ERROR_ACCESS_DENIED ? ::GetFileAttributesW(t.c_str()) : INVALID_FILE_ATTRIBUTES;
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY) && set_own_attrs(to, a & ~FILE_ATTRIBUTE_READONLY)) {
        if (::MoveFileExW(f.c_str(), t.c_str(), flags))
            return S_OK;
        e = ::GetLastError();
        set_own_attrs(to, a);
    }
    return HRESULT_FROM_WIN32(e);
}

// A copy into `to`; a resumed one carries on, and starts over if Windows cannot.
HRESULT copy_or_resume(const Task& t, const std::wstring& to, Run& run)
{
    if (t.resume && exists(to)) {
        const HRESULT hr = copy_file(t.src, to, t.size, run, true);
        if (SUCCEEDED(hr) || run.cancelled())
            return hr;
        dil::log_info("filo", "fastops: carrying on %s failed (0x%08lx), copying it again", narrow(t.dst).c_str(), (unsigned long)hr);
        ::DeleteFileW(long_path(to).c_str());
    }
    return copy_file(t.src, to, t.size, run, false);
}

HRESULT run_task(const Task& t, Run& run)
{
    if (t.rename) {
        const HRESULT hr = move_into_place(t.src, t.dst, t.replace);
        run.add(t.size, &t.src, false);   // (no bytes went: not held to the speed limit)
        return hr;
    }
    if (!t.replace)
        return copy_or_resume(t, t.dst, run);
    const std::wstring tmp = part_name(t.dst, run.tag);
    if (!t.resume)
        ::DeleteFileW(long_path(tmp).c_str());
    const HRESULT hr = copy_or_resume(t, tmp, run);
    if (FAILED(hr))
        return hr;
    const HRESULT put = move_into_place(tmp, t.dst, true);
    if (FAILED(put))
        ::DeleteFileW(long_path(tmp).c_str());
    return put;
}

// Same bytes; the copy read past the cache (what the disk holds).
bool same_bytes(const std::wstring& a, const std::wstring& b, Run& run)
{
    const size_t kChunk = 1u << 20;
    const HANDLE fa     = ::CreateFileW(long_path(a).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (fa == INVALID_HANDLE_VALUE)
        return false;
    const HANDLE fb = ::CreateFileW(long_path(b).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (fb == INVALID_HANDLE_VALUE) {
        ::CloseHandle(fa);
        return false;
    }
    // (Unbuffered reads need a sector-aligned buffer: VirtualAlloc's pages are.)
    uint8_t* bb = (uint8_t*)::VirtualAlloc(nullptr, kChunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    std::vector<uint8_t> ba(kChunk);
    bool same = bb != nullptr;
    while (same && !run.cancelled()) {
        DWORD n = 0;
        if (!::ReadFile(fb, bb, (DWORD)kChunk, &n, nullptr)) {
            same = false;
            break;
        }
        DWORD m = 0;
        while (m < n) {
            DWORD k = 0;
            if (!::ReadFile(fa, ba.data() + m, n - m, &k, nullptr) || k == 0)
                break;
            m += k;
        }
        if (m != n || memcmp(ba.data(), bb, n) != 0) {
            same = false;
            break;
        }
        if (n < kChunk) {
            DWORD k = 0;   // the copy ended: the original must too
            same = ::ReadFile(fa, ba.data(), 1, &k, nullptr) && k == 0;
            break;
        }
    }
    if (bb)
        ::VirtualFree(bb, 0, MEM_RELEASE);
    ::CloseHandle(fa);
    ::CloseHandle(fb);
    return same;
}

// Originals whose copy does not match.
// `threads`: as many as the copy used (threads_for): a full check reads both
// files of each pair, and 8 at once on a hard disk only sought back and forth.
std::vector<std::wstring> check(const std::vector<std::pair<std::wstring, std::wstring>>& pairs, Verify mode, Run& run, int threads)
{
    std::vector<std::wstring> bad;
    if (mode == Verify::Off || pairs.empty())
        return bad;
    const std::wstring what = L"Checking the copies";
    if (mode == Verify::Full && run.c.count)
        run.c.count(0, pairs.size(), what);
    std::atomic<size_t> next{ 0 }, seen{ 0 };
    std::mutex          m;
    const int           n = std::max(1, std::min<int>(std::min(8, threads), (int)pairs.size()));
    std::vector<std::thread> pool;
    for (int i = 0; i < n; ++i)
        pool.emplace_back([&] {
            while (!run.cancelled()) {
                const size_t k = next++;
                if (k >= pairs.size())
                    return;
                const auto& p   = pairs[k];
                const bool same = same_meta(p.first, p.second) && (mode == Verify::Quick || same_bytes(p.first, p.second, run));
                if (!same && !run.cancelled()) {
                    dil::log_info("filo", "fastops: %s does not match %s", narrow(p.second).c_str(), narrow(p.first).c_str());
                    std::lock_guard<std::mutex> g(m);
                    bad.push_back(p.first);
                }
                const size_t s = ++seen;
                if (mode == Verify::Full && run.c.count && (s % 16 == 0 || s == pairs.size()))
                    run.c.count(s, pairs.size(), what);
            }
        });
    for (auto& t : pool)
        t.join();
    return bad;
}

// A copy made, and the unit it is of.
struct Copied
{
    std::wstring src, dst;
    uint32_t     unit = 0;
};

// Folders deepest first, each once (one path twice was side by side only
// when sorted by depth and path). Each folder's depth counted once: it was
// counted again in every comparison -- 100,000 folders' paths read through
// some 3.4 million times.
std::vector<std::wstring> deepest_first(std::vector<std::wstring> dirs)
{
    std::vector<std::pair<size_t, size_t>> by;   // (depth, index)
    by.reserve(dirs.size());
    for (size_t i = 0; i < dirs.size(); ++i)
        by.push_back({ depth_of(dirs[i]), i });
    std::sort(by.begin(), by.end(), [&](const std::pair<size_t, size_t>& a, const std::pair<size_t, size_t>& b) {
        return a.first != b.first ? a.first > b.first : dirs[a.second] < dirs[b.second];
    });
    std::vector<std::wstring> out;
    out.reserve(by.size());
    for (const auto& x : by)
        if (out.empty() || out.back() != dirs[x.second])
            out.push_back(std::move(dirs[x.second]));
    return out;
}

// A move's originals: exactly the files whose copies checked out, then the
// folders deepest first, and only when empty -- something added meanwhile is
// never touched, and its folder stays. `removed[unit]` is set for each unit an
// original of went; what could not be deleted (in use, no access) is in `kept`.
void remove_verified(const std::vector<const Copied*>& files, std::vector<std::wstring> dirs, int threads, std::vector<bool>& removed,
                     std::vector<std::wstring>& kept)
{
    std::atomic<size_t> next{ 0 };
    std::mutex          m;
    std::vector<char>   gone(files.size(), 0);
    std::vector<std::thread> pool;
    for (int i = 0; i < std::max(1, std::min<int>(threads, (int)files.size())); ++i)
        pool.emplace_back([&] {
            for (size_t k; (k = next++) < files.size();) {
                if (remove_file(files[k]->src) || !exists(files[k]->src)) {
                    gone[k] = 1;
                    continue;
                }
                dil::log_info("filo", "fastops: original kept: %s (%lu)", narrow(files[k]->src).c_str(), ::GetLastError());
                std::lock_guard<std::mutex> g(m);
                kept.push_back(files[k]->src);
            }
        });
    for (auto& t : pool)
        t.join();
    for (size_t k = 0; k < files.size(); ++k)
        if (gone[k] && files[k]->unit < removed.size())
            removed[files[k]->unit] = true;
    for (const std::wstring& d : deepest_first(std::move(dirs)))
        remove_dir(d);
}

std::wstring pid_text() { return std::to_wstring(::GetCurrentProcessId()); }

uint64_t now_ticks()
{
    FILETIME f{};
    ::GetSystemTimeAsFileTime(&f);
    return ticks(f);
}

// When `p` was created (FILETIME ticks); 0 when it cannot be told.
uint64_t created_ticks(const std::wstring& p)
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    return ::GetFileAttributesExW(long_path(p).c_str(), GetFileExInfoStandard, &a) ? ticks(a.ftCreationTime) : 0;
}

// The time a journal was last written: when its job was cut off.
uint64_t written_ticks(const std::wstring& p)
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    return ::GetFileAttributesExW(long_path(p).c_str(), GetFileExInfoStandard, &a) ? ticks(a.ftLastWriteTime) : 0;
}

// Slack around the plan's start and the cut: a file is created up to a sync
// interval after the journal's last write (2 s, as FAT's times are).
const uint64_t kSlack = 20000000ull;

// Made by the job: created between its plan's start and its cut. (CopyFile2
// gives a copy a creation time of its own, the time it was made.)
// Not known (no start recorded): taken as the job's.
// `created`: its creation time, already asked (0: not known).
bool made_at_job(uint64_t created, uint64_t started, uint64_t cut)
{
    if (!started || !cut)
        return true;
    return created && created + kSlack >= started && created <= cut + kSlack;
}

bool made_by_job(const std::wstring& p, uint64_t started, uint64_t cut)
{
    return !started || !cut || made_at_job(created_ticks(p), started, cut);
}

// An error that is the whole job's, not one file's: every file after it would fail the same way.
bool job_wide(HRESULT hr)
{
    switch (HRESULT_CODE(hr)) {
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
    case ERROR_NETNAME_DELETED:
    case ERROR_BAD_NETPATH:
    case ERROR_NETWORK_UNREACHABLE:
    case ERROR_UNEXP_NET_ERR:
    case ERROR_DEV_NOT_EXIST:
    case ERROR_WRITE_PROTECT:
    case ERROR_DISK_QUOTA_EXCEEDED:
    case ERROR_NOT_READY: return HRESULT_FACILITY(hr) == FACILITY_WIN32;
    default: return false;
    }
}

} // namespace

// ---- the transfer ----------------------------------------------------------------------

struct Transfer::Impl
{
    explicit Impl(Control c) : c(std::move(c)) {}

    std::vector<Unit> units;
    bool              move = false;
    Verify            verify = Verify::Off;
    std::wstring      title;
    Control           c;

    Plan                plan;
    bool                planned = false;
    std::vector<size_t> index;          // each plan task's number in the journal
    std::vector<bool>   dir_unit;       // a unit copied as a new folder
    std::vector<bool>   rename_unit;    // a unit renamed into place
    std::vector<bool>   top_ok;         // a unit's own task (a file, a rename) went, now or before a cut
    std::vector<bool>   removed;        // a move's unit: an original of it was deleted
    std::vector<bool>   unit_failed;    // a folder of the unit could not be made: Windows' engine's whole
    std::vector<bool>   made;           // each plan.dirs folder: made by this run
    std::vector<Copied> already;        // copies a resumed job found done
    std::vector<Copied> copied;
    std::unique_ptr<Journal> jr;
    std::wstring             tag;
    uint64_t                 started = 0;   // the plan's start (FILETIME ticks)
    uint64_t                 cut     = 0;   // resumed: when it was cut off
    size_t                   theirs  = 0;
    bool                     user_cancelled = false;

    void make_plan();
    void start_journal();
    void sized()
    {
        dir_unit.resize(units.size(), false);
        rename_unit.resize(units.size(), false);
        top_ok.resize(units.size(), false);
        removed.resize(units.size(), false);
        unit_failed.resize(units.size(), false);
    }
};

void Transfer::Impl::make_plan()
{
    sized();
    started = now_ticks();
    std::unordered_map<std::wstring, bool> one_volume;   // upper(from|to) -> a rename
    size_t                                 seen = 0;     // items listed so far (said to the job)
    for (uint32_t u = 0; u < (uint32_t)units.size(); ++u) {
        if (c.cancel && c.cancel->load())
            return;
        const Unit& unit = units[u];
        Seen        s;
        if (!stat(unit.src, s)) {
            plan.gone.push_back(u);
            continue;
        }
        looking(c, seen, 1);
        // A link or junction itself (Windows' engine knows what to make of
        // it), or a name the journal cannot carry.
        if (is_link(unit.src, s.attrs) || !journal_safe(unit.src) || !journal_safe(unit.dst)) {
            plan.whole.push_back(u);
            continue;
        }
        const bool         dir   = (s.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const std::wstring from  = parent_of(unit.src), to = parent_of(unit.dst);
        bool               rename = false;
        if (move) {
            const std::wstring k  = upper(from) + L'|' + upper(to);
            const auto         it = one_volume.find(k);
            rename = it != one_volume.end() ? it->second : (one_volume[k] = disks::same_volume(from, to));
        }
        if (unit.replace && same_file(unit.src, unit.dst)) {
            plan.same.push_back(u);
            continue;
        }
        Task t;
        t.src     = unit.src;
        t.dst     = unit.dst;
        t.replace = unit.replace;
        t.unit    = u;
        if (rename) {
            t.rename       = true;
            t.size         = kRenameWeight;
            rename_unit[u] = true;
            plan.tasks.push_back(std::move(t));
        } else if (dir) {
            // A folder into itself or below itself: Windows' engine refuses it with its own words.
            if (inside(unit.dst, unit.src) || inside_by_id(unit.dst, unit.src)) {
                plan.whole.push_back(u);
                continue;
            }
            Plan sub;
            if (walk_new(unit.src, unit.dst, s.attrs, u, sub, c, seen)) {
                dir_unit[u] = true;
                plan.dirs.insert(plan.dirs.end(), std::make_move_iterator(sub.dirs.begin()), std::make_move_iterator(sub.dirs.end()));
                plan.dir_units.insert(plan.dir_units.end(), sub.dir_units.begin(), sub.dir_units.end());
                plan.new_dirs.insert(plan.new_dirs.end(), std::make_move_iterator(sub.new_dirs.begin()),
                                     std::make_move_iterator(sub.new_dirs.end()));
                plan.new_dir_attrs.insert(plan.new_dir_attrs.end(), sub.new_dir_attrs.begin(), sub.new_dir_attrs.end());
                for (Task& x : sub.tasks)
                    plan.tasks.push_back(std::move(x));
            } else
                plan.whole.push_back(u);
        } else {
            t.size = s.size;
            plan.tasks.push_back(std::move(t));
        }
    }
    plan.tasks = order(std::move(plan.tasks));
    index.resize(plan.tasks.size());
    for (size_t i = 0; i < index.size(); ++i)
        index[i] = i;
}

void Transfer::Impl::start_journal()
{
    tag = pid_text();
    bool copies = false;
    for (const Task& t : plan.tasks)
        copies = copies || !t.rename;
    const std::wstring dir = journal_dir();
    if (!copies || dir.empty())
        return;   // (renames are done at once: nothing worth carrying on)
    static std::atomic<unsigned> n{ 0 };
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const std::wstring stem = pid_text() + L"-" + std::to_wstring(ms) + L"-" + std::to_wstring(n++);
    const std::wstring path = join(dir, stem + L".jrn");
    jr = Journal::open(path, true);
    if (!jr) {
        dil::log_info("filo", "fastops: no journal at %s (%lu)", narrow(path).c_str(), ::GetLastError());
        return;
    }
    tag = stem;
    jr->record({ L"B", move ? L"m" : L"c", std::to_wstring((int)verify), tag, title, std::to_wstring(started) });
    for (const Unit& u : units)
        jr->record({ L"U", u.replace ? L"1" : L"0", u.src, u.dst });
    for (size_t i = 0; i < plan.dirs.size(); ++i)
        jr->record({ L"D", std::to_wstring(i < plan.dir_units.size() ? plan.dir_units[i] : 0), plan.dirs[i] });
    for (const auto& d : plan.new_dirs)
        jr->record({ L"N", d.first, d.second });
    for (uint32_t w : plan.whole)
        jr->record({ L"W", std::to_wstring(w) });
    for (const Task& t : plan.tasks)
        jr->record({ L"T", t.rename ? L"r" : L"c", t.replace ? L"1" : L"0", std::to_wstring(t.size), std::to_wstring(t.unit), t.src, t.dst });
    jr->record({ L"P" });
    if (!jr->sync()) {
        dil::log_info("filo", "fastops: the journal %s could not be written", narrow(path).c_str());
        jr->close(false);
        jr.reset();
        tag = pid_text();
    }
}

Transfer::Transfer(std::vector<Unit> units, bool move, Verify verify, const std::wstring& title, Control c) : d_(new Impl(std::move(c)))
{
    d_->units  = std::move(units);
    d_->move   = move;
    d_->verify = verify;
    d_->title  = title;
}

Transfer::~Transfer()
{
    if (d_ && d_->jr)
        d_->jr->close(true);   // (finish() not reached: kept, as a cut-off)
}

const std::vector<Unit>& Transfer::units() const { return d_->units; }
bool                     Transfer::is_move() const { return d_->move; }

std::unique_ptr<Transfer> Transfer::resume(const std::wstring& journal, Control c)
{
    Records records;
    if (!read_records(journal, records) || records.empty() || records[0].size() < 5 || records[0][0] != L"B" ||
        std::none_of(records.begin(), records.end(), [](const std::vector<std::wstring>& r) { return r[0] == L"P"; })) {
        ::DeleteFileW(long_path(journal).c_str());
        return nullptr;
    }
    std::unique_ptr<Transfer> t(new Transfer({}, false, Verify::Off, std::wstring(), std::move(c)));
    Impl& d   = *t->d_;
    d.move    = records[0][1] == L"m";
    d.verify  = (Verify)std::max(0, std::min(2, _wtoi(records[0][2].c_str())));
    d.tag     = records[0][3];
    d.title   = records[0][4];
    d.started = records[0].size() >= 6 ? _wcstoui64(records[0][5].c_str(), nullptr, 10) : 0;
    d.cut     = written_ticks(journal);   // (before it is written again below)
    d.planned = true;
    std::vector<Task>          tasks;
    std::unordered_set<size_t> finished;
    for (const auto& r : records) {
        const std::wstring& k = r[0];
        if (k == L"U" && r.size() == 4)
            d.units.push_back({ r[2], r[3], r[1] == L"1" });
        else if (k == L"D" && r.size() == 3) {
            d.plan.dir_units.push_back((uint32_t)_wtoi(r[1].c_str()));
            d.plan.dirs.push_back(r[2]);
        } else if (k == L"N" && r.size() == 3) {
            d.plan.new_dirs.push_back({ r[1], r[2] });
            d.plan.new_dir_attrs.push_back(INVALID_FILE_ATTRIBUTES);   // (not in the journal: asked at the end)
        }
        else if (k == L"W" && r.size() == 2)
            d.plan.whole.push_back((uint32_t)_wtoi(r[1].c_str()));
        else if (k == L"T" && r.size() == 7) {
            Task x;
            x.rename  = r[1] == L"r";
            x.replace = r[2] == L"1";
            x.size    = _wcstoui64(r[3].c_str(), nullptr, 10);
            x.unit    = (uint32_t)_wtoi(r[4].c_str());
            x.src     = r[5];
            x.dst     = r[6];
            tasks.push_back(std::move(x));
        } else if (k == L"F" && r.size() == 2)
            finished.insert((size_t)_wtoi(r[1].c_str()));
    }
    d.sized();
    // A unit copied as a new folder: its destination is one of the copied
    // folders. (Each folder was compared with every unit: 100,000 folders and
    // 1,000 units were 10^8 compares.)
    {
        std::unordered_map<std::wstring, std::vector<size_t>> unit_of;   // a unit's destination -> its units
        for (size_t u = 0; u < d.units.size(); ++u)
            unit_of[d.units[u].dst].push_back(u);
        for (const auto& nd : d.plan.new_dirs) {
            const auto it = unit_of.find(nd.second);
            if (it != unit_of.end())
                for (size_t u : it->second)
                    d.dir_unit[u] = true;
        }
    }
    std::unordered_set<size_t> gone;
    auto top = [&](const Task& x) { return x.unit < d.units.size() && x.dst == d.units[x.unit].dst; };
    // Same size and time, from what was asked once each (same_meta()'s test).
    auto same_seen = [](const Seen& x, const Seen& y) {
        const uint64_t s = ticks(x.time), t = ticks(y.time);
        return x.size == y.size && (s > t ? s - t : t - s) <= 20000000ull;
    };
    for (size_t i = 0; i < tasks.size(); ++i) {
        Task& x = tasks[i];
        if (x.unit >= d.units.size())
            continue;
        // (Each asked once: they were asked again for same_meta() below.)
        Seen       src_seen, dst_seen;
        const bool src_there = stat(x.src, src_seen);
        const bool dst_there = stat(x.dst, dst_seen);
        if (x.rename) {
            d.rename_unit[x.unit] = true;
            if (!src_there) {   // renamed before the cut
                if (dst_there && top(x))
                    d.top_ok[x.unit] = true;
                continue;
            }
        } else {
            const std::wstring tmp = part_name(x.dst, d.tag);
            if (!src_there) {
                ::DeleteFileW(long_path(tmp).c_str());
                if (d.move || (finished.count(i) && dst_there)) {
                    // A move that deleted it (its copy checked out then), or a
                    // copy that finished before its original went.
                    if (dst_there && top(x))
                        d.top_ok[x.unit] = true;
                    if (d.move && dst_there)
                        d.removed[x.unit] = true;
                    continue;
                }
                // A copy whose original went since: nothing to copy from. Its
                // half-written copy goes, if it is the job's own.
                if (dst_there && made_at_job(ticks(dst_seen.made), d.started, d.cut))
                    remove_file(x.dst);
                if (gone.insert(x.unit).second)
                    d.plan.gone.push_back(x.unit);
                continue;
            }
            if (dst_there && (finished.count(i) || same_seen(src_seen, dst_seen))) {
                ::DeleteFileW(long_path(tmp).c_str());
                d.already.push_back({ x.src, x.dst, x.unit });
                if (top(x))
                    d.top_ok[x.unit] = true;
                continue;
            }
            // A file put there after the cut (or, where nothing was to be
            // replaced, not made by the job at all) is the user's: kept, and
            // this copy is not made.
            const uint64_t dst_made = ticks(dst_seen.made);
            const bool     theirs   = dst_there && (x.replace ? d.cut && dst_made > d.cut + kSlack
                                                              : !made_at_job(dst_made, d.started, d.cut));
            if (theirs) {
                ::DeleteFileW(long_path(tmp).c_str());
                ++d.theirs;
                dil::log_info("filo", "fastops: resume: %s was put there after the cut: kept", narrow(x.dst).c_str());
                continue;
            }
            if (x.size >= kRestartable && (x.replace ? exists(tmp) : dst_there))
                x.resume = true;   // a big copy cut off mid-way: carried on where it stopped
            else {
                ::DeleteFileW(long_path(tmp).c_str());
                x.replace = x.replace || dst_there;   // a small partial copy from the cut: again
            }
        }
        d.index.push_back(i);
        d.plan.tasks.push_back(std::move(x));
    }
    // A clean journal (no torn tail) to go on recording into.
    std::string text;
    for (const auto& r : records)
        text += line_of(r);
    const std::wstring tmp = journal + L".tmp";
    const HANDLE       h   = ::CreateFileW(long_path(tmp).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool               ok  = h != INVALID_HANDLE_VALUE;
    if (ok) {
        DWORD put = 0;
        ok = ::WriteFile(h, text.data(), (DWORD)text.size(), &put, nullptr) && put == text.size() && ::FlushFileBuffers(h);
        ::CloseHandle(h);
    }
    if (ok)
        ok = ::MoveFileExW(long_path(tmp).c_str(), long_path(journal).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (ok)
        d.jr = Journal::open(journal, false);
    if (!d.jr)
        ::DeleteFileW(long_path(tmp).c_str());   // (carried on unjournaled: a second cut starts it over)
    return t;
}

Outcome Transfer::run()
{
    Impl&   d = *d_;
    Outcome out;
    if (!d.planned) {
        d.make_plan();
        d.planned = true;
        if (d.c.cancel && d.c.cancel->load()) {
            d.user_cancelled = out.cancelled = true;
            return out;
        }
        d.start_journal();
    }
    Plan& p = d.plan;
    // The folders, parents first. One that cannot be made: its unit goes to
    // Windows' engine whole (its files would each fail into a folder not there).
    d.made.assign(p.dirs.size(), false);
    for (size_t i = 0; i < p.dirs.size(); ++i) {
        const uint32_t u = i < p.dir_units.size() ? p.dir_units[i] : 0;
        if (u < d.unit_failed.size() && d.unit_failed[u])
            continue;
        if (::CreateDirectoryW(long_path(p.dirs[i]).c_str(), nullptr)) {
            d.made[i] = true;
            continue;
        }
        DWORD e = ::GetLastError();
        // There already: a folder (a resumed job's, one merged) -- or a FILE
        // of that name, which CreateDirectoryW says the same of: each of the
        // unit's files then failed by itself into it, one by one.
        if (e == ERROR_ALREADY_EXISTS) {
            const DWORD a = attrs_of(p.dirs[i]);
            if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
                continue;
            e = ERROR_FILE_EXISTS;
        }
        dil::log_info("filo", "fastops: folder %s not made (%lu)", narrow(p.dirs[i]).c_str(), e);
        if (u < d.unit_failed.size())
            d.unit_failed[u] = true;
    }

    Run run(d.c);
    run.tag         = d.tag;
    run.restartable = d.jr != nullptr;
    uint64_t total  = 0;
    for (const Task& t : p.tasks)
        if (!d.unit_failed[t.unit])
            total += std::max<uint64_t>(t.size, 1);
    run.total = std::max<uint64_t>(total, 1);
    run.report(nullptr);   // (the job's row: running, with its bytes)

    const std::vector<Task>& tasks = p.tasks;
    std::vector<char>        ok(tasks.size(), 0);
    std::vector<HRESULT>     err(tasks.size(), S_OK);
    std::atomic<size_t>      next{ 0 };
    std::atomic<long>        fatal{ S_OK };
    const int                n = std::max(1, std::min<int>(threads_for(p, d.units), (int)tasks.size()));
    // Renames among them (a move within a volume): a folder may be one.
    if (d.c.folders && std::any_of(tasks.begin(), tasks.end(), [](const Task& t) { return t.rename; }))
        d.c.folders();
    std::vector<std::thread> pool;
    for (int i = 0; i < n && !tasks.empty(); ++i)
        pool.emplace_back([&] {
            while (true) {
                run.wait_if_paused();
                if (run.cancelled() || fatal.load() != S_OK)
                    return;
                const size_t k = next++;
                if (k >= tasks.size())
                    return;
                if (d.unit_failed[tasks[k].unit])
                    continue;
                const HRESULT hr = run_task(tasks[k], run);
                if (SUCCEEDED(hr)) {
                    ok[k] = 1;
                    if (d.jr)
                        d.jr->done(d.index[k]);
                } else {
                    err[k] = hr;
                    long none = S_OK;
                    if (job_wide(hr) && fatal.compare_exchange_strong(none, hr))
                        dil::log_info("filo", "fastops: stopped at %s (0x%08lx)", narrow(tasks[k].src).c_str(), (unsigned long)hr);
                }
            }
        });
    for (auto& t : pool)
        t.join();
    run.report(nullptr);
    if (d.jr)
        d.jr->sync();
    const bool cancelled = run.cancelled();
    d.user_cancelled     = run.user_cancel();
    out.fatal            = fatal.load();
    out.theirs           = d.theirs;

    // Folders' attributes (hidden, read-only...) once their contents are in --
    // as the plan's listing gave them (each original was asked again: a trip a
    // folder, 100,000 of them on a share); a resumed plan's are asked.
    // Only those bits change: what else the copy has is kept -- written as
    // `a & kDirAttrs` alone, a copy made in a OneDrive folder kept on this
    // device lost the pin it was given there, as the properties editor once
    // did (r78). (Through the copy's own handle: one more stat a folder, and
    // only for those with an attribute to carry.)
    for (size_t i = 0; i < p.new_dirs.size(); ++i) {
        const auto& nd    = p.new_dirs[i];
        const DWORD known = i < p.new_dir_attrs.size() ? p.new_dir_attrs[i] : INVALID_FILE_ATTRIBUTES;
        const DWORD a     = known != INVALID_FILE_ATTRIBUTES ? known : attrs_of(nd.first);
        if (a == INVALID_FILE_ATTRIBUTES || !(a & kDirAttrs))
            continue;
        const DWORD cur = attrs_of(nd.second);
        if (cur == INVALID_FILE_ATTRIBUTES)
            continue;
        const DWORD want = (cur & kSettable & ~kDirAttrs) | (a & kDirAttrs);
        if (want != (cur & kSettable))
            set_own_attrs(nd.second, want);
    }

    out.cancelled = cancelled;
    out.gone      = p.gone;
    d.copied      = d.already;
    // (After a job-wide error nothing is handed on: it would fail again, item by item.)
    const bool hand_on = !cancelled && out.fatal == S_OK;
    for (size_t k = 0; k < tasks.size(); ++k) {
        const Task& t   = tasks[k];
        const bool  top = t.dst == d.units[t.unit].dst;
        if (ok[k]) {
            if (top)
                d.top_ok[t.unit] = true;
            if (!t.rename)
                d.copied.push_back({ t.src, t.dst, t.unit });
        } else if (err[k] != S_OK && hand_on && !d.unit_failed[t.unit]) {
            dil::log_info("filo", "fastops: %s -> Windows' engine (0x%08lx)", narrow(t.src).c_str(), (unsigned long)err[k]);
            Left l;
            l.unit   = t.unit;
            l.src    = t.src;
            l.dst    = t.dst;
            l.whole  = top;
            l.exists = !t.replace && (err[k] == HRESULT_FROM_WIN32(ERROR_FILE_EXISTS) || err[k] == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS));
            out.to_shell.push_back(std::move(l));
        }
    }
    if (hand_on) {
        std::vector<bool> handed(d.units.size(), false);
        auto whole = [&](uint32_t w) {
            if (w >= d.units.size() || handed[w])
                return;
            handed[w] = true;
            Left l;
            l.unit  = w;
            l.src   = d.units[w].src;
            l.dst   = d.units[w].dst;
            l.whole = true;
            out.to_shell.push_back(std::move(l));
        };
        for (uint32_t w : p.whole)
            whole(w);
        for (uint32_t u = 0; u < (uint32_t)d.units.size(); ++u)
            if (d.unit_failed[u])
                whole(u);
    }
    return out;
}

void Transfer::finish(std::vector<std::wstring>& bad, std::vector<std::wstring>& kept)
{
    Impl& d = *d_;
    Run   run(d.c);
    std::vector<std::wstring> touched;
    for (const Unit& u : d.units) {
        touched.push_back(parent_of(u.dst));
        if (d.move)
            touched.push_back(parent_of(u.src));
    }
    if (run.cut()) {
        if (d.jr)
            d.jr->close(true);
        d.jr.reset();
        return;
    }
    if (!run.user_cancel()) {
        // Checks: asked for, or a move about to delete its originals.
        const Verify mode = d.move && d.verify == Verify::Off ? Verify::Quick : d.verify;
        std::vector<std::pair<std::wstring, std::wstring>> pairs;
        pairs.reserve(d.copied.size());
        for (const Copied& c : d.copied)
            pairs.push_back({ c.src, c.dst });
        const int threads = threads_for(d.plan, d.units);
        bad               = check(pairs, mode, run, threads);
        if (d.move && !run.cancelled()) {
            std::unordered_set<std::wstring> off;
            for (const std::wstring& b : bad)
                off.insert(b);
            std::vector<const Copied*> files;
            for (const Copied& c : d.copied)
                if (!off.count(c.src))
                    files.push_back(&c);
            std::vector<std::wstring> dirs;
            for (const auto& nd : d.plan.new_dirs)
                dirs.push_back(nd.first);
            if (d.c.folders && !dirs.empty())
                d.c.folders();
            remove_verified(files, dirs, threads, d.removed, kept);
        }
        if (run.cut()) {
            if (d.jr)
                d.jr->close(true);
            d.jr.reset();
            return;
        }
    } else
        // Cancelled by the user: the folders it made that are still empty go
        // (deepest first: made parents first), as the shell's engine leaves
        // only what it reached.
        for (size_t i = d.made.size(); i-- > 0;)
            if (d.made[i])
                ::RemoveDirectoryW(long_path(d.plan.dirs[i]).c_str());
    if (d.jr)
        d.jr->close(false);   // done, failed or cancelled by the user: nothing to carry on
    d.jr.reset();
    notify_dirs(touched);
}

void Transfer::sweep_originals()
{
    std::vector<std::wstring> dirs;
    for (const auto& nd : d_->plan.new_dirs)
        dirs.push_back(nd.first);
    dirs = deepest_first(std::move(dirs));
    if (d_->c.folders && !dirs.empty())
        d_->c.folders();
    for (const std::wstring& dir : dirs)
        remove_dir(dir);
}

std::vector<bool> Transfer::done() const
{
    const Impl&       d = *d_;
    std::vector<bool> out(d.units.size(), false);
    for (size_t u = 0; u < d.units.size(); ++u) {
        const Unit& unit = d.units[u];
        if (d.unit_failed[u])
            continue;   // (handed to Windows' engine whole: its pair is the engine's)
        if (d.dir_unit[u]) {
            out[u] = exists(unit.dst) && (!d.move || d.removed[u] || !exists(unit.src));
        } else {
            out[u] = d.top_ok[u] && (!d.move || d.rename_unit[u] || !exists(unit.src));
        }
    }
    return out;
}

// ---- cut-off jobs ------------------------------------------------------------------------

void set_journal_dir(const std::wstring& dir)
{
    ::CreateDirectoryW(long_path(dir).c_str(), nullptr);
    std::lock_guard<std::mutex> g(g_dir_m);
    g_dir = dir;
}

std::vector<Interrupted> interrupted(const std::function<bool(unsigned long)>& alive)
{
    std::vector<Interrupted> out;
    const std::wstring       dir = journal_dir();
    if (dir.empty())
        return out;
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
    std::sort(names.begin(), names.end());
    for (const std::wstring& name : names) {
        const unsigned long pid = pid_of(name);
        if (alive(pid))
            continue;   // a Filo still running: its own
        const std::wstring path = join(dir, name);
        Records            records;
        if (!read_records(path, records))
            continue;
        const bool planned = !records.empty() && records[0].size() >= 5 && records[0][0] == L"B" &&
                             std::any_of(records.begin(), records.end(), [](const std::vector<std::wstring>& r) { return r[0] == L"P"; });
        if (!planned) {
            ::DeleteFileW(long_path(path).c_str());   // never got past planning: nothing was copied
            continue;
        }
        // Claimed: renamed to this process's number (another Filo starting now
        // finds it alive, or finds it gone).
        const size_t       dash    = name.find(L'-');
        const std::wstring claimed = join(dir, pid_text() + (dash == std::wstring::npos ? L"-" + name : name.substr(dash)));
        if (claimed != path && !::MoveFileW(long_path(path).c_str(), long_path(claimed).c_str()))
            continue;
        Interrupted i;
        i.journal = claimed;
        i.move    = records[0][1] == L"m";
        i.title   = records[0][4];
        std::unordered_set<std::wstring> finished;
        for (const auto& r : records)
            if (r[0] == L"U" && r.size() == 4)
                i.units.push_back({ r[2], r[3], r[1] == L"1" });
            else if (r[0] == L"T")
                ++i.files;
            else if (r[0] == L"F" && r.size() == 2)
                finished.insert(r[1]);
        i.done = finished.size();
        out.push_back(std::move(i));
    }
    return out;
}

void forget(const std::wstring& journal)
{
    Records records;
    if (read_records(journal, records) && !records.empty() && records[0].size() >= 5 && records[0][0] == L"B") {
        const std::wstring               tag     = records[0][3];
        const uint64_t                   started = records[0].size() >= 6 ? _wcstoui64(records[0][5].c_str(), nullptr, 10) : 0;
        const uint64_t                   cut     = written_ticks(journal);
        std::unordered_set<std::wstring> finished;
        for (const auto& r : records)
            if (r[0] == L"F" && r.size() == 2)
                finished.insert(r[1]);
        size_t i = 0;
        for (const auto& r : records) {
            if (r[0] != L"T" || r.size() != 7)
                continue;
            const size_t k = i++;
            if (r[1] == L"r" || finished.count(std::to_wstring(k)))
                continue;
            const std::wstring &src = r[5], &dst = r[6];
            if (r[2] == L"1")
                ::DeleteFileW(long_path(part_name(dst, tag)).c_str());
            // The half-written copy of a file it was at (an original still
            // there whose copy does not match: what the job made, not
            // finished). A file created there after the cut is the user's: kept.
            else if (exists(dst) && exists(src) && !same_meta(src, dst) && made_by_job(dst, started, cut))
                remove_file(dst);
        }
    }
    ::DeleteFileW(long_path(journal).c_str());
}

void set_speed_limit(uint64_t bytes_per_second)
{
    if (g_limit.exchange(bytes_per_second) == bytes_per_second)
        return;
    // A new limit starts afresh: the debt run up under the old one (a lower
    // limit, or one switched off and on) is not paid at the new rate.
    std::lock_guard<std::mutex> g(g_bucket_m);
    g_bucket_at = Clock::time_point{};
}

// ---- the delete for good -------------------------------------------------------------------

namespace {

// Walks `root` without following links: files (links to files too), links to
// folders, and real folders in walk order (parents before children).
bool walk_all(const std::wstring& root, std::vector<std::wstring>& files, std::vector<std::wstring>& links,
              std::vector<std::wstring>& dirs, const Control& c, size_t& seen)
{
    std::vector<std::wstring> stack{ root };
    size_t                    before = 0;
    while (!stack.empty()) {
        const size_t now = files.size() + links.size() + dirs.size();
        looking(c, seen, now - before);
        before = now;
        if (c.cancel && c.cancel->load())
            return true;
        const std::wstring d = stack.back();
        stack.pop_back();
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
        dirs.push_back(d);
    }
    return true;
}

} // namespace

void delete_permanent(const std::vector<std::wstring>& paths, const Control& c, std::vector<std::wstring>& left)
{
    std::vector<std::wstring>        files, links, dirs;
    std::unordered_set<std::wstring> handed;   // upper: already in `left`
    auto give = [&](const std::wstring& p) {
        if (handed.insert(upper(p)).second)
            left.push_back(p);
    };
    size_t seen = 0;   // items listed so far (said to the job)
    for (const std::wstring& p : paths) {
        if (c.cancel && c.cancel->load())
            return;
        looking(c, seen, 1);
        // (A drive's or a share's root is never emptied here: Windows' engine
        // refuses it. Nothing sends one; this is the last place to stop it.)
        const DWORD a = plain_path(p) && !is_root(p) ? attrs_of(p) : INVALID_FILE_ATTRIBUTES;
        if (a == INVALID_FILE_ATTRIBUTES)
            give(p);   // not for this engine, or no longer there: Windows' engine says so
        else if ((a & FILE_ATTRIBUTE_DIRECTORY) && is_link(p, a))
            links.push_back(p);   // (a cloud placeholder folder is walked, as in walk_all)
        else if (a & FILE_ATTRIBUTE_DIRECTORY) {
            std::vector<std::wstring> f, l, d;
            if (!walk_all(p, f, l, d, c, seen)) {
                give(p);   // not all of it could be listed (no access somewhere): Windows' engine takes it whole
                continue;
            }
            files.insert(files.end(), std::make_move_iterator(f.begin()), std::make_move_iterator(f.end()));
            links.insert(links.end(), std::make_move_iterator(l.begin()), std::make_move_iterator(l.end()));
            dirs.insert(dirs.end(), std::make_move_iterator(d.begin()), std::make_move_iterator(d.end()));
        } else
            files.push_back(p);
    }
    const size_t        total = std::max<size_t>(1, files.size() + links.size() + dirs.size());
    std::atomic<size_t> done{ 0 };
    std::mutex          report_m;
    Clock::time_point   last_report{};
    // `path`: the item just done, its name said (made only for a report that
    // is said: it was made for every file, and most reports are dropped).
    auto report = [&](const std::wstring* path, bool always) {
        {
            std::lock_guard<std::mutex> g(report_m);
            const auto now = Clock::now();
            if (!always && now - last_report < std::chrono::milliseconds(50))
                return;
            last_report = now;
        }
        if (c.count)
            c.count(std::min(done.load(), total), total, path ? leaf_of(*path) : std::wstring());
    };
    report(nullptr, true);
    // Threads: SSDs like many at once, hard disks do not. Every drive the
    // items are on is asked (once each): the slowest decides -- it was the
    // first item's alone, and one on an SSD gave a hard disk 16 at once.
    int threads = std::max(2, std::min(8, cores()));
    {
        std::unordered_set<std::wstring> asked;
        bool                             any = false, hdd = false, all_ssd = true;
        for (const std::wstring& p : paths) {
            if (!plain_path(p) || !asked.insert(volume_key(p)).second)
                continue;
            any         = true;
            const int k = sizes::drive_kind(p);
            hdd         = hdd || k == 2;
            all_ssd     = all_ssd && k == 1;
        }
        if (hdd)
            threads = 2;
        else if (any && all_ssd)
            threads = std::max(2, std::min(16, cores()));
    }
    // `items` removed by `remove` on the threads (pause and cancel heeded
    // between two); `what` names them in the log, `named`: each said by name.
    // False: cancelled.
    auto on_threads = [&](const std::vector<std::wstring>& items, bool (*remove)(const std::wstring&), const char* what,
                          bool named) {
        std::atomic<size_t>      at{ 0 };
        const int                n = std::max(1, std::min<int>(threads, (int)items.size()));
        std::vector<std::thread> pool;
        for (int i = 0; i < n && !items.empty(); ++i)
            pool.emplace_back([&] {
                while (!(c.cancel && c.cancel->load())) {
                    while (c.paused && c.paused->load() && !(c.cancel && c.cancel->load()))
                        ::Sleep(100);
                    const size_t k = at++;
                    if (k >= items.size())
                        return;
                    if (!remove(items[k]))
                        dil::log_info("filo", "fastops: delete: %s%s (%lu)", what, narrow(items[k]).c_str(), ::GetLastError());
                    ++done;
                    report(named ? &items[k] : nullptr, false);
                }
            });
        for (auto& t : pool)
            t.join();
        return !(c.cancel && c.cancel->load());
    };
    if (!on_threads(files, &remove_file, "", true))
        return;
    if (c.folders && (!links.empty() || !dirs.empty()))
        c.folders();
    if (!on_threads(links, &remove_dir, "link ", true))
        return;
    // The folders deepest level first, each level on the threads (one at a
    // time on one thread, 100,000 empty folders after their files were as
    // many round trips in a row). Every folder of a level is in no other of
    // it: they go side by side, and each is empty once the level below went.
    {
        std::vector<std::pair<size_t, size_t>> by_depth;   // (depth, index in dirs)
        by_depth.reserve(dirs.size());
        for (size_t i = 0; i < dirs.size(); ++i)
            by_depth.push_back({ depth_of(dirs[i]), i });
        std::stable_sort(by_depth.begin(), by_depth.end(),
                         [](const std::pair<size_t, size_t>& a, const std::pair<size_t, size_t>& b) { return a.first > b.first; });
        std::vector<std::wstring> level;
        for (size_t i = 0; i < by_depth.size();) {
            level.clear();
            const size_t depth = by_depth[i].first;
            for (; i < by_depth.size() && by_depth[i].first == depth; ++i)
                level.push_back(std::move(dirs[by_depth[i].second]));
            if (!on_threads(level, &remove_dir, "folder ", false))
                return;
        }
    }
    report(nullptr, true);
    // Whatever is still there goes to Windows' engine (it says what is wrong, offers elevation).
    std::vector<std::wstring> touched;
    for (const std::wstring& p : paths) {
        touched.push_back(parent_of(p));
        if (plain_path(p) && exists(p))
            give(p);
    }
    notify_dirs(touched);
}

bool remove_item(const std::wstring& path) { return delete_item(path); }

bool set_item_attrs(const std::wstring& path, unsigned long attrs) { return set_own_attrs(path, (DWORD)attrs); }

bool plain_path(const std::wstring& p)
{
    const bool drive = p.size() >= 3 && p[1] == L':' && p[2] == L'\\' &&
                       ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z'));
    const bool unc = p.size() > 2 && p[0] == L'\\' && p[1] == L'\\' && p[2] != L'?' && p[2] != L'.';
    if (!drive && !unc)
        return false;
    // The Recycle Bin's own folder: its items go with their records, the shell's way.
    return upper(p).find(L"\\$RECYCLE.BIN") == std::wstring::npos;
}

} // namespace fastops
} // namespace fx

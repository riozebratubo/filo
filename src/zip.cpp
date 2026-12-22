// Zip archives -- see zip.h.

#include "src/zip.h"

#include "src/listing.h"

#include "third_party/miniz/miniz.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <ctime>
#include <mutex>
#include <thread>
#include <cwchar>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace zip {

namespace {

const uint64_t kCancelled = ~0ull;

// The settings (configure()).
std::atomic<int>  g_level{ 1 };
std::atomic<bool> g_oem_names{ true };

std::string utf8(const std::wstring& s)
{
    if (s.empty())
        return std::string();
    const int    n = ::WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string  out((size_t)n, '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

std::wstring from(const char* s, UINT codepage)
{
    const int n = ::MultiByteToWideChar(codepage, 0, s, -1, nullptr, 0);
    if (n <= 1)
        return std::wstring();
    std::wstring out((size_t)n - 1, L'\0');
    ::MultiByteToWideChar(codepage, 0, s, -1, &out[0], n);
    return out;
}

std::wstring leaf(const std::wstring& p)
{
    std::wstring s = p;
    while (s.size() > 3 && s.back() == L'\\')
        s.pop_back();
    const size_t cut = s.find_last_of(L'\\');
    return cut == std::wstring::npos ? s : s.substr(cut + 1);
}

std::wstring join(const std::wstring& dir, const std::wstring& name)
{
    if (dir.empty() || dir.back() == L'\\')
        return dir + name;
    return dir + L'\\' + name;
}

time_t to_time(const FILETIME& ft)
{
    ULARGE_INTEGER u;
    u.LowPart  = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return (time_t)(u.QuadPart / 10000000ull) - (time_t)11644473600ll;
}

FILETIME to_filetime(time_t t)
{
    ULARGE_INTEGER u;
    u.QuadPart = ((uint64_t)t + 11644473600ull) * 10000000ull;
    FILETIME ft;
    ft.dwLowDateTime  = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    return ft;
}

// ---- making one ----------------------------------------------------------------

// A file whose kind is compressed already (pictures, sound, video, archives,
// Office's and other zipped documents): stored as it is. Deflated, it took
// the CPU of the whole job and came out the same size, or a little bigger.
bool compressed_kind(const std::wstring& path)
{
    static const wchar_t* const kinds[] = {
        L"jpg", L"jpeg", L"jfif", L"png", L"gif", L"webp", L"avif", L"heic", L"heif", L"jxl",
        L"mp4", L"m4v", L"mkv", L"mov", L"avi", L"webm", L"wmv", L"flv", L"3gp",   // (not "ts": TypeScript as often as video)
        L"mp3", L"m4a", L"aac", L"ogg", L"oga", L"opus", L"flac", L"wma",
        L"zip", L"7z", L"rar", L"gz", L"tgz", L"bz2", L"xz", L"zst", L"lz4", L"lzma", L"cab", L"zipx",
        L"docx", L"xlsx", L"pptx", L"odt", L"ods", L"odp", L"epub", L"jar", L"apk", L"aab", L"msix", L"appx", L"nupkg",
    };
    const size_t slash = path.find_last_of(L'\\');
    const size_t dot   = path.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash) || dot + 1 >= path.size())
        return false;
    const wchar_t* ext = path.c_str() + dot + 1;
    const int      len = (int)(path.size() - dot - 1);
    for (const wchar_t* k : kinds)
        if ((int)wcslen(k) == len && ::CompareStringOrdinal(ext, len, k, len, TRUE) == CSTR_EQUAL)
            return true;
    return false;
}

// One source of the archive: where it is, and the name it has at the archive's top.
struct Root
{
    std::wstring src;   // on disk
    std::wstring top;   // its name in the archive ("a (2).txt" for a second "a.txt")
};

// An item to go in. Its path and its name in the archive are made from its
// root and `rel` when they are wanted: each item kept both whole -- a wide
// path and a UTF-8 name -- and a folder of a million files held several
// hundred megabytes of them before the first byte was written.
struct Item
{
    uint32_t     root = 0;
    std::wstring rel;     // under the root: "" for the root itself, else "\sub\file"
    uint64_t     size = 0;
    FILETIME     time{};
    bool         dir = false;
};

std::wstring item_path(const std::vector<Root>& roots, const Item& it)
{
    const std::wstring& src = roots[it.root].src;
    return it.rel.empty() ? src : join(src, it.rel.substr(1));
}

// In the archive: '/' between its parts; a folder's ends with '/'.
std::string item_name(const std::vector<Root>& roots, const Item& it)
{
    std::wstring n = roots[it.root].top + it.rel;
    for (wchar_t& ch : n)
        if (ch == L'\\')
            ch = L'/';
    std::string s = utf8(n);
    if (it.dir)
        s += '/';
    return s;
}

std::wstring win_error(DWORD code);

// Root `ri` and everything under it, each folder before what is in it. Links
// to folders are kept as empty folders, never followed. What cannot be looked
// at or listed (no access, gone meanwhile) goes into `unread`, with why: it
// was left out without a word, and the job said all was well.
// The items under the root are taken as their folder's listing gives them
// (attributes, size, date): each was asked of the disk again by itself (a
// round trip a file on a share). One walk with its own stack of open
// folders: it was a recursion a folder deep, a WIN32_FIND_DATAW on the
// stack at each level.
void gather(const std::vector<Root>& roots, uint32_t ri, std::vector<Item>& out, uint64_t& total, Control& c,
            std::vector<std::wstring>& unread)
{
    const std::wstring& src = roots[ri].src;
    auto path_of = [&](const std::wstring& rel) { return rel.empty() ? src : join(src, rel.substr(1)); };
    // One item in, as known; true for a folder to go into.
    auto put = [&](const std::wstring& rel, DWORD attrs, uint64_t size, const FILETIME& time) {
        Item it;
        it.root = ri;
        it.rel  = rel;
        it.time = time;
        it.dir  = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!it.dir) {
            it.size = size;
            // A link to a file: the size above is the link's own (0), but the
            // archive reads through it -- the file it points to, so its size and
            // date (it went in empty, or was given up as "changed while read").
            // A link that leads nowhere keeps 0: its read fails and is said.
            if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
                const HANDLE h = ::CreateFileW(long_path(path_of(rel)).c_str(), FILE_READ_ATTRIBUTES,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                               0, nullptr);
                if (h != INVALID_HANDLE_VALUE) {
                    BY_HANDLE_FILE_INFORMATION bi{};
                    if (::GetFileInformationByHandle(h, &bi)) {
                        it.size = ((uint64_t)bi.nFileSizeHigh << 32) | bi.nFileSizeLow;
                        it.time = bi.ftLastWriteTime;
                    }
                    ::CloseHandle(h);
                }
            }
            total += it.size;
            out.push_back(std::move(it));
            return false;
        }
        out.push_back(std::move(it));
        return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
    };

    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!::GetFileAttributesExW(long_path(src).c_str(), GetFileExInfoStandard, &a)) {
        unread.push_back(src + L" (" + win_error(::GetLastError()) + L")");
        return;
    }
    if (!put(std::wstring(), a.dwFileAttributes, ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow, a.ftLastWriteTime))
        return;

    // The folders being listed, the deepest last; `f` the entry in hand
    // (`fresh`: the one FindFirstFileExW gave, not yet taken).
    struct Open
    {
        HANDLE           h = INVALID_HANDLE_VALUE;
        std::wstring     rel;
        WIN32_FIND_DATAW f{};
        bool             fresh = true;
    };
    std::vector<Open> open;
    auto start = [&](const std::wstring& rel) {
        Open o;
        o.rel = rel;
        o.h   = ::FindFirstFileExW(long_path(join(path_of(rel), L"*")).c_str(), FindExInfoBasic, &o.f, FindExSearchNameMatch,
                                   nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (o.h == INVALID_HANDLE_VALUE) {
            // (Even an empty folder lists "." and "..": nothing at all is an error.)
            const DWORD why = ::GetLastError();
            if (why != ERROR_FILE_NOT_FOUND && why != ERROR_NO_MORE_FILES)
                unread.push_back(path_of(rel) + L" (" + win_error(why) + L")");
            return;
        }
        open.push_back(std::move(o));
    };
    start(std::wstring());
    while (!open.empty()) {
        Open& top = open.back();
        if (top.fresh)
            top.fresh = false;
        else if (!::FindNextFileW(top.h, &top.f)) {
            // A listing that stopped before its end (a share gone for a
            // moment, a disk error) is said: what it did not give was left
            // out of the archive without a word, and the job said Done.
            const DWORD why = ::GetLastError();
            if (why != ERROR_NO_MORE_FILES)
                unread.push_back(path_of(top.rel) + L" (" + win_error(why) + L")");
            ::FindClose(top.h);
            open.pop_back();
            continue;
        }
        const WIN32_FIND_DATAW& f = top.f;
        if (f.cFileName[0] == L'.' && (f.cFileName[1] == 0 || (f.cFileName[1] == L'.' && f.cFileName[2] == 0)))
            continue;
        if (!c.keep_going())
            break;
        const std::wstring rel = top.rel + L"\\" + f.cFileName;
        // (`top` is not used past here: start() may move the stack.)
        if (put(rel, f.dwFileAttributes, ((uint64_t)f.nFileSizeHigh << 32) | f.nFileSizeLow, f.ftLastWriteTime))
            start(rel);
    }
    for (Open& o : open)
        ::FindClose(o.h);
}

struct Writer
{
    HANDLE file = INVALID_HANDLE_VALUE;
};

size_t write_at(void* opaque, mz_uint64 at, const void* buf, size_t n)
{
    Writer*    w = (Writer*)opaque;
    OVERLAPPED o{};
    o.Offset     = (DWORD)at;
    o.OffsetHigh = (DWORD)(at >> 32);
    size_t done  = 0;
    while (done < n) {
        const DWORD chunk = (DWORD)std::min<size_t>(n - done, 1u << 30);
        DWORD       wrote = 0;
        const uint64_t pos = at + done;
        o.Offset     = (DWORD)pos;
        o.OffsetHigh = (DWORD)(pos >> 32);
        if (!::WriteFile(w->file, (const char*)buf + done, chunk, &wrote, &o) || wrote == 0)
            break;
        done += wrote;
    }
    return done;
}

struct Reader
{
    HANDLE       file = INVALID_HANDLE_VALUE;
    Control*     c    = nullptr;
    uint64_t*    done = nullptr;
    uint64_t     total = 0;
    std::wstring item;
    bool         cancelled = false;
    DWORD        error     = 0;
    bool         failed    = false;   // the file could not be read to its end (locked, shorter than it was)
};

size_t read_at(void* opaque, mz_uint64 at, void* buf, size_t n)
{
    Reader* r = (Reader*)opaque;
    if (!r->c->keep_going()) {
        r->cancelled = true;
        return (size_t)kCancelled;   // more than asked for: miniz fails the entry
    }
    OVERLAPPED o{};
    o.Offset     = (DWORD)at;
    o.OffsetHigh = (DWORD)(at >> 32);
    DWORD got    = 0;
    if (!::ReadFile(r->file, buf, (DWORD)n, &got, &o)) {
        r->error = ::GetLastError();
        if (r->error != ERROR_HANDLE_EOF) {
            r->failed = true;
            return (size_t)kCancelled;
        }
        got = 0;
    }
    if (got != n)
        r->failed = true;   // miniz fails the entry: the file is left out, the archive goes on
    *r->done += got;
    if (r->c->progress)
        r->c->progress(r->item, *r->done, r->total);
    return got;
}

std::wstring zip_error(mz_zip_archive& z)
{
    const char* e = mz_zip_get_error_string(mz_zip_get_last_error(&z));
    return from(e ? e : "unknown error", CP_ACP);
}

std::wstring win_error(DWORD code)
{
    wchar_t* text = nullptr;
    ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                     code, 0, (LPWSTR)&text, 0, nullptr);
    std::wstring out = text ? text : L"error " + std::to_wstring(code);
    if (text)
        ::LocalFree(text);
    while (!out.empty() && (out.back() == L'\n' || out.back() == L'\r' || out.back() == L' '))
        out.pop_back();
    return out;
}

// ---- opening one -----------------------------------------------------------------

size_t read_archive(void* opaque, mz_uint64 at, void* buf, size_t n)
{
    OVERLAPPED o{};
    o.Offset     = (DWORD)at;
    o.OffsetHigh = (DWORD)(at >> 32);
    DWORD got    = 0;
    if (!::ReadFile(*(HANDLE*)opaque, buf, (DWORD)n, &got, &o))
        return 0;
    return got;
}

struct Archive
{
    HANDLE         file = INVALID_HANDLE_VALUE;
    mz_zip_archive z{};
    bool           open = false;

    bool start(const std::wstring& path, std::wstring& error)
    {
        file = ::CreateFileW(long_path(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            error = win_error(::GetLastError());
            return false;
        }
        LARGE_INTEGER size{};
        ::GetFileSizeEx(file, &size);
        z.m_pRead      = &read_archive;
        z.m_pIO_opaque = &file;
        if (!mz_zip_reader_init(&z, (mz_uint64)size.QuadPart, 0)) {
            error = zip_error(z);
            return false;
        }
        open = true;
        return true;
    }
    ~Archive()
    {
        if (open)
            mz_zip_reader_end(&z);
        if (file != INVALID_HANDLE_VALUE)
            ::CloseHandle(file);
    }
};

// An entry's name, made safe to write under a folder: its parts, none of them
// "..", a drive or a character Windows refuses; a device's name gets a "_" in
// front ("_CON.txt"). Empty when nothing is left.
std::vector<std::wstring> parts_of(const mz_zip_archive_file_stat& st)
{
    // Bit 11: UTF-8; otherwise an old DOS code page -- this computer's, or 437 (the setting).
    std::wstring name = from(st.m_filename, (st.m_bit_flag & (1u << 11)) ? CP_UTF8 : g_oem_names.load() ? CP_OEMCP : 437);
    std::vector<std::wstring> out;
    std::wstring              part;
    auto flush = [&] {
        // ".." before the trailing dots go: trimmed first, it came out empty
        // and was passed over -- "../../x" was extracted as "x" at the top,
        // not refused. (Spaces round it are what Windows drops too.)
        {
            size_t a = 0, b = part.size();
            while (a < b && part[a] == L' ')
                ++a;
            while (b > a && part[b - 1] == L' ')
                --b;
            if (part.compare(a, b - a, L"..") == 0) {
                out.push_back(L"..");   // marks the entry as unsafe
                part.clear();
                return;
            }
        }
        while (!part.empty() && (part.back() == L' ' || part.back() == L'.'))
            part.pop_back();
        if (part.empty()) {
            // "." or only dots: nothing to make
        } else
            out.push_back(device_name(part) ? L"_" + part : part);
        part.clear();
    };
    for (size_t i = 0; i < name.size(); ++i) {
        wchar_t ch = name[i];
        if (ch == L'/' || ch == L'\\') {
            flush();
            continue;
        }
        if (ch == L':' && i == 1 && out.empty()) {   // "C:" at the start
            part.clear();
            continue;
        }
        if (ch < 32 || wcschr(L"<>:\"|?*", ch))
            ch = L'_';
        part += ch;
    }
    flush();
    for (const std::wstring& p : out)
        if (p == L"..")
            return {};
    return out;
}

// The top folder every entry is under, or "" when there is not one.
std::wstring common_top(mz_zip_archive& z)
{
    std::wstring top;
    const mz_uint n = mz_zip_reader_get_num_files(&z);
    for (mz_uint i = 0; i < n; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&z, i, &st))
            return std::wstring();
        const std::vector<std::wstring> parts = parts_of(st);
        if (parts.empty())
            continue;
        if (parts.size() == 1 && !st.m_is_directory)
            return std::wstring();   // a file at the top
        if (top.empty())
            top = parts[0];
        else if (::CompareStringOrdinal(top.c_str(), -1, parts[0].c_str(), -1, TRUE) != CSTR_EQUAL)
            return std::wstring();
    }
    return top;   // (a top folder alone, with nothing in it, is one too)
}

struct Sink
{
    HANDLE                 file = INVALID_HANDLE_VALUE;
    Control*               c    = nullptr;
    std::atomic<uint64_t>* done = nullptr;   // shared by every worker of the extract
    uint64_t               total = 0;
    uint64_t               wrote = 0;        // this entry's own bytes so far
    std::wstring           item;
    DWORD                  error = 0;   // why a write failed (a full disk ends the extract)
};

size_t write_out(void* opaque, mz_uint64 at, const void* buf, size_t n)
{
    Sink* s = (Sink*)opaque;
    if (!s->c->keep_going())
        return 0;
    OVERLAPPED o{};
    o.Offset     = (DWORD)at;
    o.OffsetHigh = (DWORD)(at >> 32);
    DWORD wrote  = 0;
    if (!::WriteFile(s->file, buf, (DWORD)n, &wrote, &o)) {
        s->error = ::GetLastError();
        return 0;
    }
    s->wrote += wrote;
    const uint64_t now = (*s->done += wrote);
    if (s->c->progress)
        s->c->progress(s->item, now, s->total);
    return wrote;
}

bool full_disk(DWORD e) { return e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL; }

// ---- deflating ahead, on several threads -------------------------------------------
//
// miniz deflates one file at a time on the thread that writes the archive: a
// zip of many text files used one core. Files up to kAheadMost are read and
// deflated whole by a few workers, in the archive's order, while the writer
// adds those that are done (MZ_ZIP_FLAG_COMPRESSED_DATA: miniz writes them as
// they are). Larger ones, and kinds that are compressed already, are streamed
// by the writer as before. What the workers hold is kept under kAheadBudget.

const uint64_t kAheadMost   = 32ull << 20;
const uint64_t kAheadBudget = 256ull << 20;

// A file the workers made ready.
struct Packed
{
    int                  state = 0;     // 0 not yet, 1 ready, 2 could not be read (`why`)
    void*                data  = nullptr;   // deflated (mz_free); null: `raw` is stored as it is
    size_t               comp  = 0;
    std::vector<uint8_t> raw;
    mz_uint32            crc   = 0;
    std::wstring         why;
    bool                 grew  = false;   // longer than listed: its first `size` bytes are in it (said, as streamed)
};

void free_packed(Packed& p)
{
    if (p.data)
        mz_free(p.data);
    p.data = nullptr;
    p.raw.clear();
    p.raw.shrink_to_fit();
}

// The whole file read and deflated (raw deflate, as a zip holds it).
void pack(const std::wstring& path, uint64_t size, mz_uint level, Packed& p)
{
    const HANDLE f = ::CreateFileW(long_path(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        p.why   = win_error(::GetLastError());
        p.state = 2;
        return;
    }
    p.raw.resize((size_t)size);
    size_t at = 0;
    DWORD  err = 0;
    while (at < p.raw.size()) {
        DWORD got = 0;
        if (!::ReadFile(f, p.raw.data() + at, (DWORD)std::min<size_t>(p.raw.size() - at, 1u << 24), &got, nullptr)) {
            err = ::GetLastError();
            break;
        }
        if (got == 0)
            break;
        at += got;
    }
    // Grown since it was listed (a log being written): one byte past the
    // listed size is there. It goes in cut at that size, and is said so --
    // as a streamed (bigger) one is. (It was left out of the archive.)
    if (at == p.raw.size() && !err) {
        uint8_t more = 0;
        DWORD   got  = 0;
        if (::ReadFile(f, &more, 1, &got, nullptr) && got > 0)
            p.grew = true;
    }
    ::CloseHandle(f);
    if (at != p.raw.size()) {
        // (As the streamed path says it: the file was shorter than listed, or could not be read to its end.)
        p.why   = err && err != ERROR_HANDLE_EOF ? win_error(err) : std::wstring(L"it changed while it was read");
        p.state = 2;
        p.raw.clear();
        return;
    }
    p.crc = (mz_uint32)mz_crc32(MZ_CRC32_INIT, p.raw.data(), p.raw.size());
    const int flags = (int)tdefl_create_comp_flags_from_zip_params((int)level, -MZ_DEFAULT_WINDOW_BITS, MZ_DEFAULT_STRATEGY);
    size_t     comp  = 0;
    void*      data  = tdefl_compress_mem_to_heap(p.raw.data(), p.raw.size(), &comp, flags);
    if (data && comp < p.raw.size()) {
        p.data = data;
        p.comp = comp;
        p.raw.clear();
        p.raw.shrink_to_fit();
    } else if (data)
        mz_free(data);   // no smaller: stored as it is
    p.state = 1;
}

// (Something of that name there already: left as it is. A file of the name a
// folder wants is seen to before, extract()'s folder_for.)
// Through make_folders(), a loop up and down the path: this was a recursion a
// folder deep, and an entry's name of 64 KB ("a/a/a/...", 30,000 folders)
// ran the job thread out of stack before the first CreateDirectory failed.
void make_dirs(const std::wstring& dir)
{
    if (dir.empty() || ::GetFileAttributesW(long_path(dir).c_str()) != INVALID_FILE_ATTRIBUTES)
        return;
    make_folders(dir);
}

} // namespace

void configure(int level, bool oem_names)
{
    g_level     = level < 0 ? 0 : level > 2 ? 2 : level;
    g_oem_names = oem_names;
}

bool is_zip(const std::wstring& path)
{
    return path.size() > 4 && ::CompareStringOrdinal(path.c_str() + path.size() - 4, 4, L".zip", 4, TRUE) == CSTR_EQUAL;
}

bool compress(const std::vector<std::wstring>& sources, const std::wstring& zip_path, Control& c, std::wstring& error,
              std::vector<std::wstring>* skipped)
{
    std::vector<Item>         items;
    std::vector<Root>         roots;
    std::vector<std::wstring> unread;
    uint64_t                  total = 0;
    roots.reserve(sources.size());
    // Each top item under a name of its own: two of one name (a subfolder
    // search's "a.txt" from two folders) were two entries of the same name,
    // which readers take as one replacing the other. The second is "a (2).txt".
    std::unordered_set<std::wstring> tops;
    for (const std::wstring& s : sources) {
        const std::wstring name = leaf(s);
        std::wstring       top  = name;
        std::wstring       key  = top;
        fold(key);
        if (!tops.insert(key).second) {
            const DWORD        a    = ::GetFileAttributesW(long_path(s).c_str());
            const bool         dir  = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
            const size_t       dot  = dir ? std::wstring::npos : name.find_last_of(L'.');
            const bool         ext  = dot != std::wstring::npos && dot > 0;
            const std::wstring stem = ext ? name.substr(0, dot) : name;
            const std::wstring tail = ext ? name.substr(dot) : std::wstring();
            for (int n = 2;; ++n) {
                top = stem + L" (" + std::to_wstring(n) + L")" + tail;
                key = top;
                fold(key);
                if (tops.insert(key).second)
                    break;
            }
        }
        roots.push_back({ s, top });
        gather(roots, (uint32_t)(roots.size() - 1), items, total, c, unread);
    }
    if (!c.keep_going()) {
        error = L"Cancelled";
        return false;
    }
    // What could not be read is left out and said at the end, as an
    // unreadable file is; with nowhere to say it, it is the error.
    if (!unread.empty()) {
        if (!skipped) {
            error = unread[0];
            return false;
        }
        skipped->insert(skipped->end(), unread.begin(), unread.end());
    }
    if (items.empty()) {
        error = L"Nothing to compress";
        return false;
    }

    Writer w;
    w.file = ::CreateFileW(long_path(zip_path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (w.file == INVALID_HANDLE_VALUE) {
        error = win_error(::GetLastError());
        return false;
    }
    mz_zip_archive z{};
    z.m_pWrite     = &write_at;
    z.m_pIO_opaque = &w;
    bool ok        = mz_zip_writer_init_v2(&z, 0, 0) != 0;
    if (!ok)
        error = zip_error(z);

    static const mz_uint kLevels[3] = { MZ_BEST_SPEED, MZ_DEFAULT_LEVEL, MZ_BEST_COMPRESSION };
    const mz_uint        level      = kLevels[g_level.load()];

    // The files deflated ahead by the workers (see kAheadMost): their items,
    // in order, and for each item its place among them (-1: streamed here).
    std::vector<size_t> ahead;
    std::vector<int>    slot_of(items.size(), -1);
    for (size_t i = 0; i < items.size(); ++i) {
        const Item& it = items[i];
        if (it.dir || it.size == 0 || it.size > kAheadMost)
            continue;
        const std::wstring& last = it.rel.empty() ? roots[it.root].src : it.rel;   // (its name decides its kind)
        if (compressed_kind(last))
            continue;
        slot_of[i] = (int)ahead.size();
        ahead.push_back(i);
    }
    // Only those made and not yet written have a slot (a slot each for a million
    // small files was tens of megabytes held for nothing). Under pool.m.
    std::unordered_map<size_t, Packed> packed;
    struct Pool
    {
        std::mutex              m;
        std::condition_variable cv;
        size_t                  next = 0;      // the next of `ahead` to take
        uint64_t                held = 0;      // bytes the workers' files hold
        bool                    stop = false;  // cancelled, failed, or done: the workers end
    } pool;
    auto cost_of = [&](size_t k) { return items[ahead[k]].size * 2; };   // the bytes read, and at most as many deflated
    std::vector<std::thread> workers;
    {
        // At most c.threads (1 on a hard disk: several readers only seek
        // against each other and the writer's streamed reads; one still
        // deflates beside the writer).
        const unsigned hw   = std::thread::hardware_concurrency();
        const size_t   most = c.threads > 0 ? (size_t)c.threads : 8;
        const size_t   n    = ahead.size() < 2 ? 0 : std::min<size_t>({ ahead.size(), most, 8, hw > 1 ? hw - 1 : 1 });
        for (size_t w2 = 0; w2 < n; ++w2)
            workers.emplace_back([&] {
                for (;;) {
                    size_t k;
                    {
                        std::unique_lock<std::mutex> lock(pool.m);
                        // In order; past the budget only when nothing else is held (so the
                        // writer's next one is never kept waiting by it).
                        pool.cv.wait(lock, [&] {
                            return pool.stop || pool.next >= ahead.size() || pool.held == 0 ||
                                   pool.held + cost_of(pool.next) <= kAheadBudget;
                        });
                        if (pool.stop || pool.next >= ahead.size())
                            return;
                        k = pool.next++;
                        pool.held += cost_of(k);
                    }
                    // (keep_going waits while the job is paused; false: cancelled.)
                    if (!c.keep_going()) {
                        std::lock_guard<std::mutex> g(pool.m);
                        pool.stop = true;
                        pool.cv.notify_all();
                        return;
                    }
                    Packed p;
                    pack(item_path(roots, items[ahead[k]]), items[ahead[k]].size, level, p);
                    std::lock_guard<std::mutex> g(pool.m);
                    packed.emplace(k, std::move(p));
                    pool.cv.notify_all();
                }
            });
    }
    // However this ends: the workers stopped and joined, what they made freed.
    struct EndPool
    {
        Pool&                               pool;
        std::vector<std::thread>&           workers;
        std::unordered_map<size_t, Packed>& packed;
        ~EndPool()
        {
            {
                std::lock_guard<std::mutex> g(pool.m);
                pool.stop = true;
            }
            pool.cv.notify_all();
            for (std::thread& t : workers)
                t.join();
            for (auto& p : packed)
                free_packed(p.second);
        }
    } end_pool{ pool, workers, packed };

    uint64_t done = 0;
    for (size_t i = 0; ok && i < items.size(); ++i) {
        const Item&        it   = items[i];
        time_t             t    = to_time(it.time);
        const std::string  name = item_name(roots, it);
        if (it.dir) {
            ok = mz_zip_writer_add_mem_ex_v2(&z, name.c_str(), nullptr, 0, nullptr, 0, 0, 0, 0, &t, nullptr, 0, nullptr, 0) != 0;
            if (!ok)
                error = zip_error(z);
            continue;
        }
        const std::wstring path = item_path(roots, it);
        if (slot_of[i] >= 0) {
            // Deflated ahead: waited for, then written as it is.
            const size_t k = (size_t)slot_of[i];
            if (c.progress)
                c.progress(leaf(path), done, total);
            // Asked here too: only the workers asked, before each file they
            // took -- a pause let the writer go on writing all they had made
            // (up to kAheadBudget of it) under "Paused", and a cancel came
            // only after all of it was written.
            if (!c.keep_going()) {
                error = L"Cancelled";
                ok    = false;
                break;
            }
            Packed p;
            if (workers.empty()) {
                pack(path, it.size, level, p);
            } else {
                std::unique_lock<std::mutex> lock(pool.m);
                pool.cv.wait(lock, [&] { return packed.count(k) != 0 || pool.stop; });
                const auto got = packed.find(k);
                if (got != packed.end()) {
                    p = std::move(got->second);
                    packed.erase(got);
                }
            }
            if (p.state == 0) {
                error = L"Cancelled";
                ok    = false;
                break;
            }
            if (p.state == 2) {
                if (!skipped) {
                    error = path + L": " + p.why;
                    ok    = false;
                    break;
                }
                skipped->push_back(path + L" (" + p.why + L")");
            } else if (p.data)
                ok = mz_zip_writer_add_mem_ex_v2(&z, name.c_str(), p.data, p.comp, nullptr, 0, level | MZ_ZIP_FLAG_COMPRESSED_DATA,
                                                 it.size, p.crc, &t, nullptr, 0, nullptr, 0) != 0;
            else
                ok = mz_zip_writer_add_mem_ex_v2(&z, name.c_str(), p.raw.data(), p.raw.size(), nullptr, 0, MZ_NO_COMPRESSION, 0,
                                                 0, &t, nullptr, 0, nullptr, 0) != 0;
            const bool grew = ok && p.state == 1 && p.grew;
            free_packed(p);
            if (grew) {
                const std::wstring why = L"it grew while it was read: only its first " + std::to_wstring(it.size) +
                                         L" bytes are in the archive";
                if (!skipped) {
                    error = path + L": " + why;
                    ok    = false;
                } else
                    skipped->push_back(path + L" (" + why + L")");
            }
            {
                std::lock_guard<std::mutex> g(pool.m);
                pool.held -= std::min(pool.held, cost_of(k));
            }
            pool.cv.notify_all();
            done += it.size;
            if (c.progress)
                c.progress(leaf(path), done, total);
            if (!ok && error.empty())   // (one that grew, with nowhere to say it, said why already)
                error = path + L": " + zip_error(z);
            continue;
        }
        Reader r;
        r.file = ::CreateFileW(long_path(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (r.file == INVALID_HANDLE_VALUE) {
            const DWORD why = ::GetLastError();
            // One file that cannot be read (in use, no access) is left out and
            // said at the end: the rest still make their archive.
            if (skipped) {
                skipped->push_back(path + L" (" + win_error(why) + L")");
                done += it.size;
                continue;
            }
            error = path + L": " + win_error(why);
            ok    = false;
            break;
        }
        const uint64_t before = done;
        r.c     = &c;
        r.done  = &done;
        r.total = total;
        r.item  = leaf(path);
        if (c.progress)
            c.progress(r.item, done, total);
        ok = mz_zip_writer_add_read_buf_callback(&z, name.c_str(), &read_at, &r, it.size, &t, nullptr, 0,
                                                 compressed_kind(path) ? (mz_uint)MZ_NO_COMPRESSION : level, nullptr,
                                                 0, nullptr, 0) != 0;
        // Grown since it was listed: what is in the archive is its first
        // it.size bytes only (miniz reads the size it is given). Said, as a
        // file that shrank is -- it went by as "Done".
        bool grew = false;
        if (ok) {
            LARGE_INTEGER now{};
            grew = ::GetFileSizeEx(r.file, &now) && (uint64_t)now.QuadPart > it.size;
        }
        ::CloseHandle(r.file);
        if (grew) {
            const std::wstring why = L"it grew while it was read: only its first " + std::to_wstring(it.size) +
                                     L" bytes are in the archive";
            if (!skipped) {
                error = path + L": " + why;
                ok    = false;
                break;
            }
            skipped->push_back(path + L" (" + why + L")");
        }
        if (!ok && !r.cancelled && r.failed && skipped) {
            // Read part of the way: miniz gave the entry up without moving the
            // archive on (its size is only set once an entry is whole), so the
            // next one is written over what there was of this one.
            skipped->push_back(path + L" (" +
                               (r.error && r.error != ERROR_HANDLE_EOF ? win_error(r.error)
                                                                       : std::wstring(L"it changed while it was read")) +
                               L")");
            done = before + it.size;
            ok   = true;
            continue;
        }
        if (!ok)
            error = r.cancelled ? std::wstring(L"Cancelled") : path + L": " + zip_error(z);
    }
    if (ok && !mz_zip_writer_finalize_archive(&z)) {
        ok    = false;
        error = zip_error(z);
    }
    // The file cut where the archive ends: an entry given up part of the way
    // (above) was written over by the next ones, but what there was of it past
    // the last of them stayed after the end record -- more than 64 KB of it,
    // and no reader found the archive's end any more.
    if (ok) {
        LARGE_INTEGER end;
        end.QuadPart = (LONGLONG)z.m_archive_size;
        if (!::SetFilePointerEx(w.file, end, nullptr, FILE_BEGIN) || !::SetEndOfFile(w.file)) {
            ok    = false;
            error = win_error(::GetLastError());
        }
    }
    mz_zip_writer_end(&z);
    ::CloseHandle(w.file);
    if (!ok)
        ::DeleteFileW(long_path(zip_path).c_str());
    return ok;
}

bool single_top_folder(const std::wstring& zip_path)
{
    Archive      a;
    std::wstring error;
    return a.start(zip_path, error) && !common_top(a.z).empty();
}

bool extract(const std::wstring& zip_path, const std::wstring& dest, bool strip_top, Control& c,
             std::vector<std::wstring>& made, std::wstring& error, std::vector<std::wstring>* skipped)
{
    Archive a;
    if (!a.start(zip_path, error))
        return false;
    const std::wstring top = strip_top ? common_top(a.z) : std::wstring();
    const mz_uint      n   = mz_zip_reader_get_num_files(&a.z);
    uint64_t           total = 0;
    for (mz_uint i = 0; i < n; ++i) {
        mz_zip_archive_file_stat st;
        if (mz_zip_reader_file_stat(&a.z, i, &st) && !st.m_is_directory)
            total += st.m_uncomp_size;
    }
    make_dirs(dest);

    // What is made at the top, once each: looked up in a set (it was a pass
    // over every top item for each entry -- a billion compares for a flat
    // archive of 50,000 files).
    std::unordered_set<std::wstring> made_keys;
    for (const std::wstring& m : made) {
        std::wstring k = m;
        fold(k);
        made_keys.insert(std::move(k));
    }
    auto note_made = [&](const std::wstring& first) {
        const std::wstring p = join(dest, first);
        std::wstring       k = p;
        fold(k);
        if (made_keys.insert(std::move(k)).second)
            made.push_back(p);
    };
    // Every file written by this extract (folded): a second entry of the same
    // name -- the case apart, or made the same by the safe-name rules ("a:b",
    // "a_b") -- is kept beside it as "name (2)", not written over it.
    std::unordered_set<std::wstring> written;
    auto free_path = [&](const std::wstring& path) {
        std::wstring k = path;
        fold(k);
        if (written.insert(k).second)
            return path;
        const size_t slash = path.find_last_of(L'\\');
        const size_t dot   = path.find_last_of(L'.');
        const bool   ext   = dot != std::wstring::npos && dot > slash + 1;
        const std::wstring stem = ext ? path.substr(0, dot) : path;
        const std::wstring tail = ext ? path.substr(dot) : std::wstring();
        for (int n = 2;; ++n) {
            std::wstring p = stem + L" (" + std::to_wstring(n) + L")" + tail;
            k              = p;
            fold(k);
            if (written.insert(k).second)
                return p;
        }
    };
    // Where each folder of the archive is made, by its path as the archive
    // names it (folded): beside a file of its name (a case apart -- "docs"
    // and "Docs/" from another system), it is "Docs (2)". It was taken for
    // made already, the file under it could not be written, and the whole
    // extract failed (an extract to a new folder took everything away again).
    // Each folder made is in `written` too: a file of its name after it is "name (2)".
    std::unordered_map<std::wstring, std::wstring> dir_as;
    auto folder_for = [&](const std::vector<std::wstring>& parts, size_t count) {
        std::wstring named = dest, real = dest;
        for (size_t i = 0; i < count; ++i) {
            named          = join(named, parts[i]);
            std::wstring k = named;
            fold(k);
            const auto it = dir_as.find(k);
            if (it != dir_as.end()) {
                real = it->second;
                continue;
            }
            auto taken = [&](const std::wstring& p) {
                std::wstring pk = p;
                fold(pk);
                if (written.count(pk))
                    return true;   // a file this extract wrote
                const DWORD at = ::GetFileAttributesW(long_path(p).c_str());
                return at != INVALID_FILE_ATTRIBUTES && !(at & FILE_ATTRIBUTE_DIRECTORY);   // a file there before
            };
            std::wstring want = join(real, parts[i]);
            for (int m = 2; taken(want) && m < 10000; ++m)
                want = join(real, parts[i] + L" (" + std::to_wstring(m) + L")");
            std::wstring wk = want;
            fold(wk);
            written.insert(std::move(wk));
            dir_as.emplace(std::move(k), want);
            real = want;
        }
        return real;
    };
    auto leaf_of = [](const std::wstring& p) { return p.substr(p.find_last_of(L'\\') + 1); };
    // One entry that could not be written: left out and said (a full disk
    // ends it all: every entry after it would fail the same way).
    auto give_up = [&](const std::wstring& path, const std::wstring& why, DWORD code) {
        if (!skipped || full_disk(code)) {
            error = path + L": " + why;
            return false;
        }
        skipped->push_back(path + L" (" + why + L")");
        return true;
    };
    std::wstring last_dir;   // the folder the last file went into: made already

    // Where every file goes is worked out first, in the archive's order and on
    // this thread (the free names, "x (2)", come out as they always did); the
    // folders are made then too. The files are then written by a few workers
    // at once, each with the archive opened for itself -- one thread inflated
    // and wrote everything, and an archive of many small files used one core
    // and waited on every file's open and close in turn.
    struct Task
    {
        mz_uint      index = 0;
        std::wstring path;
        uint64_t     size = 0;
        time_t       time = 0;
        bool         top  = false;   // a file at the top: in `made` once it is written
    };
    std::vector<Task> tasks;
    for (mz_uint i = 0; i < n; ++i) {
        if (!c.keep_going()) {
            error = L"Cancelled";
            return false;
        }
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&a.z, i, &st))
            continue;
        std::vector<std::wstring> parts = parts_of(st);
        if (!top.empty() && !parts.empty())
            parts.erase(parts.begin());
        if (parts.empty())
            continue;   // the top folder itself, or a name that would leave `dest`
        if (st.m_is_directory) {
            const std::wstring path = folder_for(parts, parts.size());
            note_made(leaf_of(folder_for(parts, 1)));
            make_dirs(path);
            continue;
        }
        const std::wstring dir  = folder_for(parts, parts.size() - 1);
        const std::wstring path = free_path(join(dir, parts.back()));
        // (The top item as it is named now: a file at the top may be "x (2)", a folder "x (2)" too.)
        // A file at the top is made only once it is written: one skipped was
        // in `made`, and a staged extract then moved a file that was not there
        // ("1 item was no longer there"), hiding the list of what was skipped.
        if (parts.size() > 1)
            note_made(leaf_of(folder_for(parts, 1)));
        // Its folder made once, not asked of the disk again for each file in it.
        if (dir != last_dir) {
            make_dirs(dir);
            last_dir = dir;
        }
        Task t;
        t.index = i;
        t.path  = path;
        t.size  = st.m_uncomp_size;
        t.time  = st.m_time;
        t.top   = parts.size() == 1;
        tasks.push_back(std::move(t));
    }

    std::atomic<uint64_t> done{ 0 };
    std::atomic<size_t>   next{ 0 };
    std::atomic<bool>     stop{ false };       // cancelled, or an error that ends it all
    bool                  cancelled = false;   // under `m`
    std::mutex            m;                   // `error`, `skipped`, `cancelled`
    std::vector<uint8_t>  whole(tasks.size(), 0);   // each task's file written to its end

    // One worker: entries in turn, from the shared counter, out of `z`.
    auto work = [&](mz_zip_archive& z) {
        for (;;) {
            if (stop.load())
                return;
            const size_t k = next++;
            if (k >= tasks.size())
                return;
            if (!c.keep_going()) {
                std::lock_guard<std::mutex> g(m);
                cancelled = true;
                stop      = true;
                return;
            }
            const Task& t = tasks[k];
            Sink        s;
            s.file = ::CreateFileW(long_path(t.path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                   nullptr);
            if (s.file == INVALID_HANDLE_VALUE) {
                const DWORD why = ::GetLastError();
                {
                    std::lock_guard<std::mutex> g(m);
                    if (!give_up(t.path, win_error(why), why))
                        stop = true;
                }
                done += t.size;
                continue;
            }
            s.c     = &c;
            s.done  = &done;
            s.total = total;
            s.item  = leaf_of(t.path);
            if (c.progress)
                c.progress(s.item, done.load(), total);
            const bool ok = mz_zip_reader_extract_to_callback(&z, t.index, &write_out, &s, 0) != 0;
            if (ok && t.time) {
                const FILETIME ft = to_filetime(t.time);
                ::SetFileTime(s.file, nullptr, nullptr, &ft);
            }
            ::CloseHandle(s.file);
            if (ok) {
                whole[k] = 1;
                continue;
            }
            ::DeleteFileW(long_path(t.path).c_str());
            if (!c.keep_going()) {
                std::lock_guard<std::mutex> g(m);
                cancelled = true;
                stop      = true;
                return;
            }
            // Damaged, encrypted, a method miniz does not know, or the disk refused it.
            const std::wstring why = s.error ? win_error(s.error) : zip_error(z);
            {
                std::lock_guard<std::mutex> g(m);
                if (!give_up(t.path, why, s.error))
                    stop = true;
            }
            if (t.size > s.wrote)
                done += t.size - s.wrote;   // (counted as done, as a skipped file is)
        }
    };

    int threads = c.threads > 0 ? c.threads : (int)std::min(4u, std::max(1u, std::thread::hardware_concurrency()));
    threads     = (int)std::min<size_t>((size_t)std::max(1, threads), std::max<size_t>(1, tasks.size()));
    std::vector<std::thread> helpers;
    for (int h = 1; h < threads; ++h)
        helpers.emplace_back([&] {
            Archive      own;
            std::wstring why;
            if (!own.start(zip_path, why)) {
                // (This one cannot read it: the others still can.)
                return;
            }
            work(own.z);
        });
    work(a.z);   // this thread is one of the workers, with the archive already open
    for (std::thread& t : helpers)
        t.join();

    if (cancelled) {
        error = L"Cancelled";
        return false;
    }
    if (stop)
        return false;   // `error` says why (give_up)
    for (size_t k = 0; k < tasks.size(); ++k)
        if (tasks[k].top && whole[k])
            note_made(leaf_of(tasks[k].path));
    return true;
}

} // namespace zip
} // namespace fx

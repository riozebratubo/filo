// Zip archives -- see zip.h.

#include "src/zip.h"

#include "src/listing.h"

#include "third_party/miniz/miniz.h"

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

fx::PathStr leaf(const fx::PathStr& p)
{
    fx::PathStr s = p;
    while (s.size() > fx::kRootLen && s.back() == fx::kSep)
        s.pop_back();
    const size_t cut = s.find_last_of(fx::kSep);
    return cut == fx::PathStr::npos ? s : s.substr(cut + 1);
}

fx::PathStr join(const fx::PathStr& dir, const fx::PathStr& name)
{
    if (dir.empty() || dir.back() == fx::kSep)
        return dir + name;
    return dir + fx::kSep + name;
}

// A date as the records hold it (FILETIME ticks) and as miniz takes it.
time_t to_time(int64_t ticks) { return (time_t)((uint64_t)ticks / 10000000ull) - (time_t)11644473600ll; }

int64_t to_ticks(time_t t) { return (int64_t)(((uint64_t)t + 11644473600ull) * 10000000ull); }

// ---- making one ----------------------------------------------------------------

// A file whose kind is compressed already (pictures, sound, video, archives,
// Office's and other zipped documents): stored as it is. Deflated, it took
// the CPU of the whole job and came out the same size, or a little bigger.
bool compressed_kind(const fx::PathStr& path)
{
    static const fx::Char* const kinds[] = {
        FX_T("jpg"), FX_T("jpeg"), FX_T("jfif"), FX_T("png"), FX_T("gif"), FX_T("webp"), FX_T("avif"), FX_T("heic"), FX_T("heif"), FX_T("jxl"),
        FX_T("mp4"), FX_T("m4v"), FX_T("mkv"), FX_T("mov"), FX_T("avi"), FX_T("webm"), FX_T("wmv"), FX_T("flv"), FX_T("3gp"),   // (not "ts": TypeScript as often as video)
        FX_T("mp3"), FX_T("m4a"), FX_T("aac"), FX_T("ogg"), FX_T("oga"), FX_T("opus"), FX_T("flac"), FX_T("wma"),
        FX_T("zip"), FX_T("7z"), FX_T("rar"), FX_T("gz"), FX_T("tgz"), FX_T("bz2"), FX_T("xz"), FX_T("zst"), FX_T("lz4"), FX_T("lzma"), FX_T("cab"), FX_T("zipx"),
        FX_T("docx"), FX_T("xlsx"), FX_T("pptx"), FX_T("odt"), FX_T("ods"), FX_T("odp"), FX_T("epub"), FX_T("jar"), FX_T("apk"), FX_T("aab"), FX_T("msix"), FX_T("appx"), FX_T("nupkg"),
    };
    const size_t slash = path.find_last_of(fx::kSep);
    const size_t dot   = path.find_last_of(FX_T('.'));
    if (dot == fx::PathStr::npos || (slash != fx::PathStr::npos && dot < slash) || dot + 1 >= path.size())
        return false;
    const fx::Char* ext = path.c_str() + dot + 1;
    const int      len = (int)(path.size() - dot - 1);
    for (const fx::Char* k : kinds)
        if ((int)fx::tlen(k) == len && os::same_ext(ext, len, k, len))
            return true;
    return false;
}

// One source of the archive: where it is, and the name it has at the archive's top.
struct Root
{
    fx::PathStr src;    // on disk
    fx::PathStr top;    // its name in the archive ("a (2).txt" for a second "a.txt")
};

// An item to go in. Its path and its name in the archive are made from its
// root and `rel` when they are wanted: each item kept both whole -- a wide
// path and a UTF-8 name -- and a folder of a million files held several
// hundred megabytes of them before the first byte was written.
struct Item
{
    uint32_t     root = 0;
    fx::PathStr  rel;     // under the root: "" for the root itself, else "\sub\file"
    uint64_t     size = 0;
    int64_t      time = 0;   // written (FILETIME ticks)
    bool         dir = false;
};

fx::PathStr item_path(const std::vector<Root>& roots, const Item& it)
{
    const fx::PathStr& src = roots[it.root].src;
    return it.rel.empty() ? src : join(src, it.rel.substr(1));
}

// In the archive: '/' between its parts; a folder's ends with '/'.
std::string item_name(const std::vector<Root>& roots, const Item& it)
{
    fx::PathStr n = roots[it.root].top + it.rel;
    for (fx::Char& ch : n)
        if (ch == fx::kSep)
            ch = FX_T('/');
    std::string s = narrow(n);
    if (it.dir)
        s += '/';
    return s;
}

// Root `ri` and everything under it, each folder before what is in it. Links
// to folders are kept as empty folders, never followed. What cannot be looked
// at or listed (no access, gone meanwhile) goes into `unread`, with why: it
// was left out without a word, and the job said all was well.
// The items under the root are taken as their folder's listing gives them
// (attributes, size, date): each was asked of the disk again by itself (a
// round trip a file on a share). One walk with its own stack of open
// folders (os::Dir): it was a recursion a folder deep, the listing's record
// on the stack at each level.
void gather(const std::vector<Root>& roots, uint32_t ri, std::vector<Item>& out, uint64_t& total, Control& c,
            std::vector<fx::PathStr>& unread)
{
    const fx::PathStr& src = roots[ri].src;
    auto path_of = [&](const fx::PathStr& rel) { return rel.empty() ? src : join(src, rel.substr(1)); };
    // One item in, as known; true for a folder to go into.
    auto put = [&](const fx::PathStr& rel, uint32_t attrs, uint64_t size, int64_t time) {
        Item it;
        it.root = ri;
        it.rel  = rel;
        it.time = time;
        it.dir  = (attrs & os::kAttrDir) != 0;
        if (!it.dir) {
            it.size = size;
            // A link to a file: the size above is the link's own (0), but the
            // archive reads through it -- the file it points to, so its size and
            // date (it went in empty, or was given up as "changed while read").
            // A link that leads nowhere keeps 0: its read fails and is said.
            if (attrs & os::kAttrLink) {
                os::Info target;
                if (os::stat_target(long_path(path_of(rel)), target)) {
                    it.size = (uint64_t)target.size;
                    it.time = target.mtime;
                }
            }
            total += it.size;
            out.push_back(std::move(it));
            return false;
        }
        out.push_back(std::move(it));
        return (attrs & os::kAttrLink) == 0;
    };

    os::Info a;
    if (!os::stat(long_path(src), a)) {
        unread.push_back(src + FX_T(" (") + os::error_text(os::last_error()) + FX_T(")"));
        return;
    }
    if (!put(fx::PathStr(), a.attrs, (uint64_t)a.size, a.mtime))
        return;

    // The folders being listed, the deepest last.
    struct Open
    {
        os::Dir      dir;
        fx::PathStr  rel;
    };
    std::vector<Open> open;
    auto start = [&](const fx::PathStr& rel) {
        Open o;
        o.rel = rel;
        if (!o.dir.open(long_path(join(path_of(rel), FX_T("*"))))) {
            // (Even an empty folder lists "." and "..": nothing at all is an error.)
            const uint32_t why = o.dir.error();
            if (why != os::err::not_found && why != os::err::no_more)
                unread.push_back(path_of(rel) + FX_T(" (") + os::error_text(why) + FX_T(")"));
            return;
        }
        open.push_back(std::move(o));
    };
    start(fx::PathStr());
    while (!open.empty()) {
        Open&       top = open.back();
        os::DirItem f;
        if (!top.dir.next(f)) {
            // A listing that stopped before its end (a share gone for a
            // moment, a disk error) is said: what it did not give was left
            // out of the archive without a word, and the job said Done.
            if (const uint32_t why = top.dir.error())
                unread.push_back(path_of(top.rel) + FX_T(" (") + os::error_text(why) + FX_T(")"));
            open.pop_back();
            continue;
        }
        if (f.name[0] == FX_T('.') && (f.name[1] == 0 || (f.name[1] == FX_T('.') && f.name[2] == 0)))
            continue;
        if (!c.keep_going())
            break;
        const fx::PathStr rel = top.rel + FX_SEP + f.name;
        // (`top` is not used past here: start() may move the stack.)
        if (put(rel, f.attrs, (uint64_t)f.size, f.mtime))
            start(rel);
    }
}

struct Writer
{
    os::File file;
};

size_t write_at(void* opaque, mz_uint64 at, const void* buf, size_t n)
{
    Writer* w    = (Writer*)opaque;
    size_t  done = 0;
    while (done < n) {
        const uint32_t chunk = (uint32_t)std::min<size_t>(n - done, 1u << 30);
        uint32_t       wrote = 0;
        if (!w->file.write_at(at + done, (const char*)buf + done, chunk, wrote) || wrote == 0)
            break;
        done += wrote;
    }
    return done;
}

struct Reader
{
    os::File     file;
    Control*     c    = nullptr;
    uint64_t*    done = nullptr;
    uint64_t     total = 0;
    fx::PathStr  item;
    bool         cancelled = false;
    uint32_t     error     = 0;
    bool         failed    = false;   // the file could not be read to its end (locked, shorter than it was)
};

size_t read_at(void* opaque, mz_uint64 at, void* buf, size_t n)
{
    Reader* r = (Reader*)opaque;
    if (!r->c->keep_going()) {
        r->cancelled = true;
        return (size_t)kCancelled;   // more than asked for: miniz fails the entry
    }
    uint32_t got = 0;
    if (!r->file.read_at(at, buf, (uint32_t)n, got)) {
        r->error = os::last_error();
        if (r->error != os::err::end_of_file) {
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

fx::PathStr zip_error(mz_zip_archive& z)
{
    const char* e = mz_zip_get_error_string(mz_zip_get_last_error(&z));
    return widen(e ? e : "unknown error");   // (miniz's own words: plain letters)
}

// ---- opening one -----------------------------------------------------------------

size_t read_archive(void* opaque, mz_uint64 at, void* buf, size_t n)
{
    uint32_t got = 0;
    if (!((os::File*)opaque)->read_at(at, buf, (uint32_t)n, got))
        return 0;
    return got;
}

// (Read alone: no other program may write, delete or rename it meanwhile.)
struct Archive
{
    os::File       file;
    mz_zip_archive z{};
    bool           open = false;

    bool start(const fx::PathStr& path, fx::PathStr& error)
    {
        if (!file.open_read(long_path(path), os::kReadSequential | os::kReadNoShareWrite | os::kReadNoShareDelete)) {
            error = os::error_text(os::last_error());
            return false;
        }
        int64_t size = 0;
        file.size(size);
        z.m_pRead      = &read_archive;
        z.m_pIO_opaque = &file;
        if (!mz_zip_reader_init(&z, (mz_uint64)size, 0)) {
            error = zip_error(z);
            return false;
        }
        open = true;
        return true;
    }
    // (The reader ended before its file is closed.)
    ~Archive()
    {
        if (open)
            mz_zip_reader_end(&z);
    }
};

// An entry's name, made safe to write under a folder: its parts, none of them
// "..", a drive or a character Windows refuses; a device's name gets a "_" in
// front ("_CON.txt"). Empty when nothing is left.
std::vector<fx::PathStr> parts_of(const mz_zip_archive_file_stat& st)
{
    // Bit 11: UTF-8; otherwise an old DOS code page -- this computer's, or 437 (the setting).
    fx::PathStr name = (st.m_bit_flag & (1u << 11)) ? widen(st.m_filename) : os::dos_text(st.m_filename, g_oem_names.load());
    std::vector<fx::PathStr>  out;
    fx::PathStr               part;
    auto flush = [&] {
        // ".." before the trailing dots go: trimmed first, it came out empty
        // and was passed over -- "../../x" was extracted as "x" at the top,
        // not refused. (Spaces round it are what Windows drops too.)
        {
            size_t a = 0, b = part.size();
            while (a < b && part[a] == FX_T(' '))
                ++a;
            while (b > a && part[b - 1] == FX_T(' '))
                --b;
            if (part.compare(a, b - a, FX_T("..")) == 0) {
                out.push_back(FX_T(".."));   // marks the entry as unsafe
                part.clear();
                return;
            }
        }
        // (What Windows cannot keep in a name -- a dot or a space at its end,
        // a device's name -- is changed only there: on one tree "a." and
        // "con" are names like any other, and only "." is nothing to make.)
        if (!fx::kDrivePaths) {
            if (part != FX_T(".") && !part.empty())
                out.push_back(part);
            part.clear();
            return;
        }
        while (!part.empty() && (part.back() == FX_T(' ') || part.back() == FX_T('.')))
            part.pop_back();
        if (part.empty()) {
            // "." or only dots: nothing to make
        } else
            out.push_back(device_name(part) ? FX_T("_") + part : part);
        part.clear();
    };
    // An archive not made on a system where "\" is a letter of a name (Unix,
    // 3; macOS, 19) and written with it between the folders, as some Windows
    // programs do against the format's word: its parts all the same. Taken as
    // a letter where "\" is one, "dir\a.txt" came out one file of that name.
    const mz_uint made_on = st.m_version_made_by >> 8;
    const bool    back    = !fx::kDrivePaths && made_on != 3 && made_on != 19;
    for (size_t i = 0; i < name.size(); ++i) {
        fx::Char ch = name[i];
        if (ch == FX_T('/') || ch == fx::kSep || (back && ch == FX_T('\\'))) {
            flush();
            continue;
        }
        if (fx::kDrivePaths && ch == FX_T(':') && i == 1 && out.empty()) {   // "C:" at the start
            part.clear();
            continue;
        }
        // (The rest only where a name cannot have them: "a:b" is a name on one tree.)
        if ((unsigned)ch < 32 || (fx::kDrivePaths && fx::tchr(FX_T("<>:\"|?*"), ch)))
            ch = FX_T('_');
        part += ch;
    }
    flush();
    for (const fx::PathStr& p : out)
        if (p == FX_T(".."))
            return {};
    return out;
}

// The top folder every entry is under, or "" when there is not one.
fx::PathStr common_top(mz_zip_archive& z)
{
    fx::PathStr top;
    const mz_uint n = mz_zip_reader_get_num_files(&z);
    for (mz_uint i = 0; i < n; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&z, i, &st))
            return fx::PathStr();
        const std::vector<fx::PathStr> parts = parts_of(st);
        if (parts.empty())
            continue;
        if (parts.size() == 1 && !st.m_is_directory)
            return fx::PathStr();    // a file at the top
        if (top.empty())
            top = parts[0];
        else if (!os::same_text(top, parts[0]))
            return fx::PathStr();
    }
    return top;   // (a top folder alone, with nothing in it, is one too)
}

struct Sink
{
    os::File               file;
    Control*               c    = nullptr;
    std::atomic<uint64_t>* done = nullptr;   // shared by every worker of the extract
    uint64_t               total = 0;
    uint64_t               wrote = 0;        // this entry's own bytes so far
    fx::PathStr            item;
    uint32_t               error = 0;   // why a write failed (a full disk ends the extract)
};

size_t write_out(void* opaque, mz_uint64 at, const void* buf, size_t n)
{
    Sink* s = (Sink*)opaque;
    if (!s->c->keep_going())
        return 0;
    uint32_t wrote = 0;
    if (!s->file.write_at(at, buf, (uint32_t)n, wrote)) {
        s->error = os::last_error();
        return 0;
    }
    s->wrote += wrote;
    const uint64_t now = (*s->done += wrote);
    if (s->c->progress)
        s->c->progress(s->item, now, s->total);
    return wrote;
}

bool full_disk(uint32_t e) { return e == os::err::disk_full || e == os::err::handle_full; }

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
    fx::PathStr          why;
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
void pack(const fx::PathStr& path, uint64_t size, mz_uint level, Packed& p)
{
    os::File f;
    if (!f.open_read(long_path(path), os::kReadSequential)) {
        p.why   = os::error_text(os::last_error());
        p.state = 2;
        return;
    }
    p.raw.resize((size_t)size);
    size_t   at  = 0;
    uint32_t err = 0;
    while (at < p.raw.size()) {
        uint32_t got = 0;
        if (!f.read(p.raw.data() + at, (uint32_t)std::min<size_t>(p.raw.size() - at, 1u << 24), got)) {
            err = os::last_error();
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
        uint8_t  more = 0;
        uint32_t got  = 0;
        if (f.read(&more, 1, got) && got > 0)
            p.grew = true;
    }
    f.close();
    if (at != p.raw.size()) {
        // (As the streamed path says it: the file was shorter than listed, or could not be read to its end.)
        p.why   = err && err != os::err::end_of_file ? os::error_text(err) : fx::PathStr(FX_T("it changed while it was read"));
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
void make_dirs(const fx::PathStr& dir)
{
    if (dir.empty() || os::attrs(long_path(dir)) != os::kAttrNone)
        return;
    make_folders(dir);
}

} // namespace

void configure(int level, bool oem_names)
{
    g_level     = level < 0 ? 0 : level > 2 ? 2 : level;
    g_oem_names = oem_names;
}

bool is_zip(const fx::PathStr& path)
{
    return path.size() > 4 && os::same_ext(path.c_str() + path.size() - 4, 4, FX_T(".zip"), 4);
}

bool compress(const std::vector<fx::PathStr>& sources, const fx::PathStr& zip_path, Control& c, fx::PathStr& error,
              std::vector<fx::PathStr>* skipped)
{
    std::vector<Item>         items;
    std::vector<Root>         roots;
    std::vector<fx::PathStr>  unread;
    uint64_t                  total = 0;
    roots.reserve(sources.size());
    // Each top item under a name of its own: two of one name (a subfolder
    // search's "a.txt" from two folders) were two entries of the same name,
    // which readers take as one replacing the other. The second is "a (2).txt".
    std::unordered_set<fx::PathStr> tops;
    for (const fx::PathStr& s : sources) {
        const fx::PathStr  name = leaf(s);
        fx::PathStr        top  = name;
        fx::PathStr        key  = top;
        fold(key);
        if (!tops.insert(key).second) {
            const uint32_t     a    = os::attrs(long_path(s));
            const bool         dir  = a != os::kAttrNone && (a & os::kAttrDir);
            const size_t       dot  = dir ? fx::PathStr::npos : name.find_last_of(FX_T('.'));
            const bool         ext  = dot != fx::PathStr::npos && dot > 0;
            const fx::PathStr  stem = ext ? name.substr(0, dot) : name;
            const fx::PathStr tail = ext ? name.substr(dot) : fx::PathStr();
            for (int n = 2;; ++n) {
                top = stem + FX_T(" (") + fx::to_text(n) + FX_T(")") + tail;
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
        error = FX_T("Cancelled");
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
        error = FX_T("Nothing to compress");
        return false;
    }

    Writer w;
    if (!w.file.open_write(long_path(zip_path), true)) {
        error = os::error_text(os::last_error());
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
        const fx::PathStr& last = it.rel.empty() ? roots[it.root].src : it.rel;    // (its name decides its kind)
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

    // Where items have a mode (os::caps().permissions): each one's, by its
    // name in the archive, written into the archive's list at the end.
    const bool                                perms = os::caps().permissions;
    std::unordered_map<std::string, uint32_t> modes;
    uint64_t done = 0;
    for (size_t i = 0; ok && i < items.size(); ++i) {
        const Item&        it   = items[i];
        time_t             t    = to_time(it.time);
        const std::string  name = item_name(roots, it);
        if (perms) {
            os::Info inf;   // (through a link: what the archive holds is what it names)
            if (os::stat_target(long_path(item_path(roots, it)), inf))
                modes[name] = (inf.mode & 07777) | (it.dir ? 0040000u : 0100000u);
        }
        if (it.dir) {
            ok = mz_zip_writer_add_mem_ex_v2(&z, name.c_str(), nullptr, 0, nullptr, 0, 0, 0, 0, &t, nullptr, 0, nullptr, 0) != 0;
            if (!ok)
                error = zip_error(z);
            continue;
        }
        const fx::PathStr path = item_path(roots, it);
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
                error = FX_T("Cancelled");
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
                error = FX_T("Cancelled");
                ok    = false;
                break;
            }
            if (p.state == 2) {
                if (!skipped) {
                    error = path + FX_T(": ") + p.why;
                    ok    = false;
                    break;
                }
                skipped->push_back(path + FX_T(" (") + p.why + FX_T(")"));
            } else if (p.data)
                ok = mz_zip_writer_add_mem_ex_v2(&z, name.c_str(), p.data, p.comp, nullptr, 0, level | MZ_ZIP_FLAG_COMPRESSED_DATA,
                                                 it.size, p.crc, &t, nullptr, 0, nullptr, 0) != 0;
            else
                ok = mz_zip_writer_add_mem_ex_v2(&z, name.c_str(), p.raw.data(), p.raw.size(), nullptr, 0, MZ_NO_COMPRESSION, 0,
                                                 0, &t, nullptr, 0, nullptr, 0) != 0;
            const bool grew = ok && p.state == 1 && p.grew;
            free_packed(p);
            if (grew) {
                const fx::PathStr why = FX_T("it grew while it was read: only its first ") + fx::to_text(it.size) +
                                         FX_T(" bytes are in the archive");
                if (!skipped) {
                    error = path + FX_T(": ") + why;
                    ok    = false;
                } else
                    skipped->push_back(path + FX_T(" (") + why + FX_T(")"));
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
                error = path + FX_T(": ") + zip_error(z);
            continue;
        }
        Reader r;
        if (!r.file.open_read(long_path(path), os::kReadSequential)) {
            const uint32_t why = os::last_error();
            // One file that cannot be read (in use, no access) is left out and
            // said at the end: the rest still make their archive.
            if (skipped) {
                skipped->push_back(path + FX_T(" (") + os::error_text(why) + FX_T(")"));
                done += it.size;
                continue;
            }
            error = path + FX_T(": ") + os::error_text(why);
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
            int64_t now = 0;
            grew = r.file.size(now) && (uint64_t)now > it.size;
        }
        r.file.close();
        if (grew) {
            const fx::PathStr why = FX_T("it grew while it was read: only its first ") + fx::to_text(it.size) +
                                     FX_T(" bytes are in the archive");
            if (!skipped) {
                error = path + FX_T(": ") + why;
                ok    = false;
                break;
            }
            skipped->push_back(path + FX_T(" (") + why + FX_T(")"));
        }
        if (!ok && !r.cancelled && r.failed && skipped) {
            // Read part of the way: miniz gave the entry up without moving the
            // archive on (its size is only set once an entry is whole), so the
            // next one is written over what there was of this one.
            skipped->push_back(path + FX_T(" (") +
                               (r.error && r.error != os::err::end_of_file ? os::error_text(r.error)
                                                                           : fx::PathStr(FX_T("it changed while it was read"))) +
                               FX_T(")"));
            done = before + it.size;
            ok   = true;
            continue;
        }
        if (!ok)
            error = r.cancelled ? fx::PathStr(FX_T("Cancelled")) : path + FX_T(": ") + zip_error(z);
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
        if (!w.file.truncate(z.m_archive_size)) {
            ok    = false;
            error = os::error_text(os::last_error());
        }
    }
    // The modes, into the archive's list of what it holds (its central
    // directory, which miniz writes as a DOS program would): each entry said
    // to be made on Unix (3, the high byte of "version made by"), its mode in
    // the high half of its external attributes -- where unzip and every
    // archiver on Linux and macOS look for it. One that cannot be written
    // leaves an archive that is whole, without them.
    if (ok && !modes.empty()) {
        uint64_t at = z.m_central_directory_file_ofs;
        for (mz_uint i = 0; i < z.m_total_files; ++i) {
            uint8_t  head[46];
            uint32_t got = 0, put = 0;
            if (!w.file.read_at(at, head, sizeof head, got) || got != sizeof head || head[0] != 0x50 || head[1] != 0x4b ||
                head[2] != 0x01 || head[3] != 0x02)
                break;
            const uint32_t name_len = head[28] | (head[29] << 8), extra_len = head[30] | (head[31] << 8),
                           note_len = head[32] | (head[33] << 8);
            std::string name(name_len, 0);
            if (name_len && (!w.file.read_at(at + sizeof head, &name[0], name_len, got) || got != name_len))
                break;
            const auto it = modes.find(name);
            if (it != modes.end()) {
                const uint8_t  by = 3;
                const uint32_t ext = (it->second << 16) | (head[38] | (head[39] << 8));
                const uint8_t  e[4] = { (uint8_t)ext, (uint8_t)(ext >> 8), (uint8_t)(ext >> 16), (uint8_t)(ext >> 24) };
                if (!w.file.write_at(at + 5, &by, 1, put) || !w.file.write_at(at + 38, e, 4, put))
                    break;
            }
            at += sizeof head + name_len + extra_len + note_len;
        }
    }
    mz_zip_writer_end(&z);
    w.file.close();
    if (!ok)
        os::remove_file(long_path(zip_path));
    return ok;
}

bool single_top_folder(const fx::PathStr& zip_path)
{
    Archive      a;
    fx::PathStr  error;
    return a.start(zip_path, error) && !common_top(a.z).empty();
}

bool extract(const fx::PathStr& zip_path, const fx::PathStr& dest, bool strip_top, Control& c,
             std::vector<fx::PathStr>& made, fx::PathStr& error, std::vector<fx::PathStr>* skipped)
{
    Archive a;
    if (!a.start(zip_path, error))
        return false;
    const fx::PathStr top = strip_top ? common_top(a.z) : fx::PathStr();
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
    std::unordered_set<fx::PathStr> made_keys;
    for (const fx::PathStr& m : made) {
        fx::PathStr k = m;
        fold(k);
        made_keys.insert(std::move(k));
    }
    auto note_made = [&](const fx::PathStr& first) {
        const fx::PathStr  p = join(dest, first);
        fx::PathStr        k = p;
        fold(k);
        if (made_keys.insert(std::move(k)).second)
            made.push_back(p);
    };
    // Every file written by this extract (folded): a second entry of the same
    // name -- the case apart, or made the same by the safe-name rules ("a:b",
    // "a_b") -- is kept beside it as "name (2)", not written over it.
    std::unordered_set<fx::PathStr> written;
    auto free_path = [&](const fx::PathStr& path) {
        fx::PathStr k = path;
        fold(k);
        if (written.insert(k).second)
            return path;
        const size_t slash = path.find_last_of(fx::kSep);
        const size_t dot   = path.find_last_of(FX_T('.'));
        const bool   ext   = dot != fx::PathStr::npos && dot > slash + 1;
        const fx::PathStr  stem = ext ? path.substr(0, dot) : path;
        const fx::PathStr tail = ext ? path.substr(dot) : fx::PathStr();
        for (int n = 2;; ++n) {
            fx::PathStr p = stem + FX_T(" (") + fx::to_text(n) + FX_T(")") + tail;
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
    std::unordered_map<fx::PathStr, fx::PathStr> dir_as;
    auto folder_for = [&](const std::vector<fx::PathStr>& parts, size_t count) {
        fx::PathStr named = dest, real = dest;
        for (size_t i = 0; i < count; ++i) {
            named          = join(named, parts[i]);
            fx::PathStr k = named;
            fold(k);
            const auto it = dir_as.find(k);
            if (it != dir_as.end()) {
                real = it->second;
                continue;
            }
            auto taken = [&](const fx::PathStr& p) {
                fx::PathStr pk = p;
                fold(pk);
                if (written.count(pk))
                    return true;   // a file this extract wrote
                const uint32_t at = os::attrs(long_path(p));
                return at != os::kAttrNone && !(at & os::kAttrDir);   // a file there before
            };
            fx::PathStr want = join(real, parts[i]);
            for (int m = 2; taken(want) && m < 10000; ++m)
                want = join(real, parts[i] + FX_T(" (") + fx::to_text(m) + FX_T(")"));
            fx::PathStr wk = want;
            fold(wk);
            written.insert(std::move(wk));
            dir_as.emplace(std::move(k), want);
            real = want;
        }
        return real;
    };
    auto leaf_of = [](const fx::PathStr& p) { return p.substr(p.find_last_of(fx::kSep) + 1); };
    // One entry that could not be written: left out and said (a full disk
    // ends it all: every entry after it would fail the same way).
    auto give_up = [&](const fx::PathStr& path, const fx::PathStr& why, uint32_t code) {
        if (!skipped || full_disk(code)) {
            error = path + FX_T(": ") + why;
            return false;
        }
        skipped->push_back(path + FX_T(" (") + why + FX_T(")"));
        return true;
    };
    fx::PathStr last_dir;    // the folder the last file went into: made already

    // Where every file goes is worked out first, in the archive's order and on
    // this thread (the free names, "x (2)", come out as they always did); the
    // folders are made then too. The files are then written by a few workers
    // at once, each with the archive opened for itself -- one thread inflated
    // and wrote everything, and an archive of many small files used one core
    // and waited on every file's open and close in turn.
    struct Task
    {
        mz_uint      index = 0;
        fx::PathStr  path;
        uint64_t     size = 0;
        time_t       time = 0;
        uint32_t     mode = 0;       // its mode, from an archive made where files have one (0: none said)
        bool         top  = false;   // a file at the top: in `made` once it is written
        bool         link = false;   // a link: what the entry holds is the path it names
    };
    std::vector<Task> tasks;
    for (mz_uint i = 0; i < n; ++i) {
        if (!c.keep_going()) {
            error = FX_T("Cancelled");
            return false;
        }
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&a.z, i, &st))
            continue;
        std::vector<fx::PathStr> parts = parts_of(st);
        if (!top.empty() && !parts.empty())
            parts.erase(parts.begin());
        if (parts.empty())
            continue;   // the top folder itself, or a name that would leave `dest`
        if (st.m_is_directory) {
            const fx::PathStr path = folder_for(parts, parts.size());
            note_made(leaf_of(folder_for(parts, 1)));
            make_dirs(path);
            continue;
        }
        const fx::PathStr dir  = folder_for(parts, parts.size() - 1);
        const fx::PathStr path = free_path(join(dir, parts.back()));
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
        if ((st.m_version_made_by >> 8) == 3) {   // made on Unix: the mode is in the high half
            t.mode = (st.m_external_attr >> 16) & 07777;
            // A link (the kind of item is in the bits above the mode): made as
            // one where the system has them. It came out as a small text file
            // holding the path it names.
            t.link = os::caps().permissions && ((st.m_external_attr >> 16) & 0170000) == 0120000 && st.m_uncomp_size > 0 &&
                     st.m_uncomp_size <= 4096;
        }
        t.top   = parts.size() == 1;
        tasks.push_back(std::move(t));
    }

    std::atomic<uint64_t> done{ 0 };
    std::atomic<size_t>   next{ 0 };
    std::atomic<bool>     stop{ false };       // cancelled, or an error that ends it all
    bool                  cancelled = false;   // under `m`
    std::mutex            m;                   // `error`, `skipped`, `cancelled`
    std::vector<uint8_t>  whole(tasks.size(), 0);   // each task's file written to its end
    std::vector<std::string> links(tasks.size());   // each link's target, read by a worker: made at the end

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
            if (t.link) {
                // Only read here: the links are made once every file is
                // written (below), so nothing of this archive is written
                // through one of its own links to somewhere outside the folder.
                std::string to((size_t)t.size, '\0');
                const bool  got = mz_zip_reader_extract_to_mem(&z, t.index, &to[0], to.size(), 0) != 0;
                if (got && to.find('\0') == std::string::npos)
                    links[k] = std::move(to);
                else {
                    std::lock_guard<std::mutex> g(m);
                    if (!give_up(t.path, got ? fx::PathStr(FX_T("a link that names nothing")) : zip_error(z), 0))
                        stop = true;
                }
                done += t.size;
                continue;
            }
            Sink        s;
            if (!s.file.open_write(long_path(t.path))) {
                const uint32_t why = os::last_error();
                {
                    std::lock_guard<std::mutex> g(m);
                    if (!give_up(t.path, os::error_text(why), why))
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
            if (ok && t.time)
                s.file.set_mtime(to_ticks(t.time));
            s.file.close();
            // (Who may read, write and run it: never the bits above those.)
            if (ok && t.mode && os::caps().permissions)
                os::set_mode(long_path(t.path), t.mode & 0777);
            if (ok) {
                whole[k] = 1;
                continue;
            }
            os::remove_file(long_path(t.path));
            if (!c.keep_going()) {
                std::lock_guard<std::mutex> g(m);
                cancelled = true;
                stop      = true;
                return;
            }
            // Damaged, encrypted, a method miniz does not know, or the disk refused it.
            const fx::PathStr why = s.error ? os::error_text(s.error) : zip_error(z);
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
            fx::PathStr  why;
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
        error = FX_T("Cancelled");
        return false;
    }
    if (stop)
        return false;   // `error` says why (give_up)
    // The links, now that the files are all there (a name a folder or a file
    // of the archive has taken meanwhile is refused, and said).
    for (size_t k = 0; k < tasks.size(); ++k) {
        if (links[k].empty())
            continue;
        if (os::make_link(widen(links[k]), long_path(tasks[k].path)))
            whole[k] = 1;
        else {
            const uint32_t why = os::last_error();
            if (!give_up(tasks[k].path, os::error_text(why), why))
                return false;
        }
    }
    for (size_t k = 0; k < tasks.size(); ++k)
        if (tasks[k].top && whole[k])
            note_made(leaf_of(tasks[k].path));
    return true;
}

} // namespace zip
} // namespace fx

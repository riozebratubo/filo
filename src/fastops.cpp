// Filo's own copy / move engine and parallel delete -- see fastops.h.
//
// Ported to C++ from rustyfiles (crates/rf-win/src/fastcopy.rs, fastdelete.rs),
// MIT License, Copyright (c) 2026 Özer Güzel (gelenmedya); the full notice is in
// fastops.h and on Filo's About page (src/about.cpp).

#include "src/fastops.h"

#include "src/disks.h"
#include "src/fastops_os.h"
#include "src/listing.h"
#include "src/sizes.h"

#include "dil/runtime/dil_log.h"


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
const uint32_t kDirAttrs = os::kAttrReadOnly | os::kAttrHidden | os::kAttrSystem | os::kAttrArchive |
                        os::kAttrNotIndexed;

// ---- small things ------------------------------------------------------------------

fx::PathStr upper(fx::PathStr s)
{
    os::name_key(s);
    return s;
}

fx::PathStr leaf_of(const fx::PathStr& p)
{
    const size_t cut = p.find_last_of(fx::kSep);
    return cut == fx::PathStr::npos ? p : p.substr(cut + 1);
}

// "C:\a\b" -> "C:\a", "C:\a" -> "C:\", "\\srv\share\a" -> "\\srv\share".
fx::PathStr parent_of(const fx::PathStr& p)
{
    const size_t cut = p.find_last_of(fx::kSep);
    if (cut == fx::PathStr::npos)
        return fx::PathStr();
    if (cut == 2 && p.size() > 3 && (fx::kDrivePaths && p[1] == FX_T(':')))
        return p.substr(0, 3);
    if (cut == 0 && !fx::kDrivePaths)
        return p.substr(0, 1);   // "/a" -> "/"
    return p.substr(0, cut);
}

fx::PathStr join(const fx::PathStr& dir, const fx::PathStr& name)
{
    if (!dir.empty() && dir.back() == fx::kSep)
        return dir + name;
    return dir + fx::kSep + name;
}

size_t depth_of(const fx::PathStr& p) { return (size_t)std::count(p.begin(), p.end(), fx::kSep); }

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

bool exists(const fx::PathStr& p) { return attrs_of(p) != os::kAttrNone; }
// Same size and modification time (CopyFile2 keeps it; 2 s of slack for FAT and exFAT sticks).
bool same_meta(const fx::PathStr& a, const fx::PathStr& b)
{
    Seen x, y;
    if (!stat(a, x) || !stat(b, y) || x.size != y.size)
        return false;
    const uint64_t s = x.time, t = y.time;
    return (s > t ? s - t : t - s) <= 20000000ull;
}

// `inner` is `outer` or inside it, letters' case aside.
bool inside(const fx::PathStr& inner, const fx::PathStr& outer)
{
    fx::PathStr i = upper(inner), o = upper(outer);
    while (!i.empty() && i.back() == fx::kSep)
        i.pop_back();
    while (!o.empty() && o.back() == fx::kSep)
        o.pop_back();
    return i == o || (i.size() > o.size() && i.compare(0, o.size(), o) == 0 && i[o.size()] == fx::kSep);
}

// A file deleted, read-only or not (a link to one: the link).
bool remove_file(const fx::PathStr& p) { return delete_item(p); }

// A folder (only when empty) or a link to one (the link only), the same way.
bool remove_dir(const fx::PathStr& p) { return delete_item(p); }

// A drive's root ("D:\") or a share's ("\\server\share"): never deleted here
// (Windows' engine refuses it with its own words).
bool is_root(const fx::PathStr& path)
{
    fx::PathStr p = path;
    while (p.size() > 1 && p.back() == fx::kSep)
        p.pop_back();
    // One tree: its root, and where another volume is put into it (its own
    // folder is on one volume, the folder it is in on another).
    if (!fx::kDrivePaths)
        return p.size() <= 1 || !disks::same_volume(p, parent_of(p));
    if (p.size() == 2 && (fx::kDrivePaths && p[1] == FX_T(':')))
        return true;
    if (p.size() > 2 && p[0] == fx::kSep && p[1] == fx::kSep) {
        const size_t a = p.find(fx::kSep, 2);
        return a == fx::PathStr::npos || p.find(fx::kSep, a + 1) == fx::PathStr::npos;
    }
    return false;
}

// While the items are listed before the work: a pause holds it, and the job
// is told how many it found (every 500).
void looking(const Control& c, size_t& seen, size_t more)
{
    while (c.paused && c.paused->load() && !(c.cancel && c.cancel->load()))
        os::sleep_ms(100);
    const size_t before = seen;
    seen += more;
    if (c.looking && (before == 0 || before / 500 != seen / 500))
        c.looking(seen);
}

int cores()
{
    const unsigned n = std::thread::hardware_concurrency();
    return n ? (int)n : 4;
}

// The drive ("C:") or share ("\\server\share") a path is on, to ask about each once.
fx::PathStr volume_key(const fx::PathStr& p)
{
    fx::PathStr s = p;
    if (s.compare(0, 8, FX_T("\\\\?\\UNC\\")) == 0)
        s = FX_T("\\\\") + s.substr(8);
    else if (s.compare(0, 4, FX_T("\\\\?\\")) == 0)
        s = s.substr(4);
    if (s.size() >= 2 && (fx::kDrivePaths && s[1] == FX_T(':')))
        return upper(s.substr(0, 2));
    if (s.compare(0, 2, FX_T("\\\\")) == 0) {
        const size_t a = s.find(fx::kSep, 2);
        const size_t b = a == fx::PathStr::npos ? a : s.find(fx::kSep, a + 1);
        return upper(s.substr(0, b));
    }
    return upper(s);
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
        os::sleep_ms((unsigned)std::max<int64_t>(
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
fx::PathStr  g_dir;

fx::PathStr journal_dir()
{
    std::lock_guard<std::mutex> g(g_dir_m);
    return g_dir;
}

std::string field(const fx::PathStr& s)
{
    std::string out = narrow(s);
    for (char& ch : out)
        if (ch == '\t' || ch == '\n' || ch == '\r')
            ch = ' ';
    return out;
}

using Records = std::vector<std::vector<fx::PathStr>>;

std::string line_of(const std::vector<fx::PathStr>& r)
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
bool read_records(const fx::PathStr& path, Records& out)
{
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
    if (!ok)
        return false;
    size_t at = 0;
    while (at < text.size()) {
        const size_t end = text.find('\n', at);
        if (end == std::string::npos)
            break;   // torn tail
        std::vector<fx::PathStr>  r;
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
    static std::unique_ptr<Journal> open(const fx::PathStr& path, bool fresh)
    {
        os::File h;
        if (!h.open_append(long_path(path), fresh))
            return nullptr;
        std::unique_ptr<Journal> j(new Journal());
        j->h_      = std::move(h);
        j->path_   = path;
        j->synced_ = Clock::now();
        return j;
    }
    ~Journal()
    {
        if (h_.ok()) {
            write_out(false);
            h_.close();
        }
    }

    const fx::PathStr& path() const { return path_; }

    void record(const std::vector<fx::PathStr>& r)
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
            h_.close();
        }
        if (!keep)
            os::remove_file(long_path(path_));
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
        if (!h_.ok())
            return false;
        bool ok = true;
        if (!out.empty())
            ok = h_.write(out.data(), (uint32_t)out.size());
        if (sync)
            ok = h_.flush() && ok;
        return ok;
    }

    os::File          h_;
    fx::PathStr       path_;
    std::string       buf_;        // under m_
    std::mutex        m_;          // the buffer
    std::mutex        w_;          // the file (taken before m_, never inside it)
    Clock::time_point synced_;     // under m_
    bool              flushing_ = false;
};

// The process number a journal's name starts with ("1234-...jrn").
unsigned long pid_of(const fx::PathStr& name) { return fx::ttoul(name.c_str(), nullptr, 10); }

// A temporary name beside `dst` for a copy that replaces it.
fx::PathStr part_name(const fx::PathStr& dst, const fx::PathStr& tag)
{
    const fx::PathStr  name = leaf_of(dst);
    fx::PathStr        p    = FX_T(".") + name + FX_T(".") + tag + FX_T(".filopart");
    if (p.size() > 255) {
        fx::Char h[20];
        FX_SPRINTF(h, 20, FX_T("%016llx"), (unsigned long long)std::hash<fx::PathStr>()(upper(name)));
        p = FX_T(".~") + tag + FX_T("-") + h + FX_T(".filopart");
    }
    return join(parent_of(dst), p);
}

// ---- the plan ----------------------------------------------------------------------

struct Task
{
    fx::PathStr  src, dst;
    uint64_t     size    = 0;
    bool         rename  = false;
    bool         replace = false;
    bool         resume  = false;   // a restartable copy cut off: carried on where it stopped
    uint32_t     unit    = 0;
};

struct Plan
{
    std::vector<fx::PathStr>                               dirs;        // to make, parents first
    std::vector<uint32_t>                                  dir_units;   // ...and the unit each is of
    std::vector<std::pair<fx::PathStr, fx::PathStr>>       new_dirs;    // (original, copy): attributes after; a move's originals
    // ...and each original's attributes as the plan's listing gave them
    // (INVALID_FILE_ATTRIBUTES: not known -- a resumed plan's -- asked then).
    std::vector<uint32_t>                                     new_dir_attrs;
    std::vector<Task>                                      tasks;
    std::vector<uint32_t>                                  whole;       // units for Windows' engine
    std::vector<size_t>                                    gone;
    std::vector<size_t>                                    same;        // units that are their own destination: nothing to do
};

// A name the journal can write and read back (UTF-8): not one with half a
// surrogate pair, which NTFS allows and UTF-8 cannot carry.
bool journal_safe(const fx::Char* s, int n = -1)
{
    return sys::journal_safe(s, n);
}
bool journal_safe(const fx::PathStr& s) { return journal_safe(s.data(), (int)s.size()); }

// A whole new folder: its folders and files. False: a link inside, a folder
// that could not be listed, or a name the journal cannot carry -- Windows'
// engine takes the unit whole.
// `attrs`: the folder's own, as already asked.
bool walk_new(const fx::PathStr& src, const fx::PathStr& dst, uint32_t attrs, uint32_t unit, Plan& p, const Control& c, size_t& seen)
{
    p.dirs.push_back(dst);
    p.dir_units.push_back(unit);
    p.new_dirs.push_back({ src, dst });
    p.new_dir_attrs.push_back(attrs);
    std::vector<std::pair<fx::PathStr, fx::PathStr>> stack{ { src, dst } };
    size_t before = p.tasks.size() + p.dirs.size();
    while (!stack.empty()) {
        const size_t now = p.tasks.size() + p.dirs.size();
        looking(c, seen, now - before);
        before = now;
        if (c.cancel && c.cancel->load())
            return true;   // (the run stops before anything is written)
        const auto at = stack.back();
        stack.pop_back();
        bool           ok     = true;
        bool           opened = false;
        const uint32_t e      = os::list_dir(long_path(join(at.first, FX_T("*"))), 0, [&](const os::DirItem& fd) {
            const fx::Char* n = fd.name;
            if (n[0] == FX_T('.') && (n[1] == 0 || (n[1] == FX_T('.') && n[2] == 0)))
                return true;
            if ((fd.link && !sys::copies_links()) || !journal_safe(n)) {
                ok = false;
                return false;
            }
            if (sys::sidecar(at.first, n))
                return true;   // (the item beside it carries what this holds)
            const fx::PathStr a = join(at.first, n), b = join(at.second, n);
            if ((fd.attrs & os::kAttrDir) && !fd.link) {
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
            if (e == os::err::not_found)
                continue;
            return false;
        }
        // (Stopped before its end: not all of it is known.)
        if (ok && e != 0)
            ok = false;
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
    std::unordered_map<fx::PathStr, size_t> at;
    for (Task& t : tasks) {
        if (!t.rename && t.size >= kBig) {
            big.push_back(std::move(t));
            continue;
        }
        const fx::PathStr  k  = upper(parent_of(t.dst));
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
    std::unordered_set<fx::PathStr>  seen;
    bool                             slow = false;
    auto hdd = [&](const fx::PathStr& path) {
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
    fx::PathStr    tag;
    bool           restartable = false;
    uint64_t       total       = 1;
    std::atomic<uint64_t> done{ 0 };
    // CopyFile2's cancel flag (it removes the partial file). Written with
    // InterlockedExchange, read by every copy thread and by CopyFile2 itself.
    volatile long  stop = 0;
    std::mutex        report_m;
    Clock::time_point last_report{};

    // (Filo ending cancels its jobs too: that is a cut-off, not the user's cancel.)
    bool cut() const { return c.cut_off && c.cut_off->load(); }
    bool user_cancel() const { return c.cancel && c.cancel->load() && !cut(); }
    bool cancelled()
    {
        if (user_cancel())
            sys::raise(stop);
        return stop != 0 || cut();
    }
    void wait_if_paused()
    {
        while (c.paused && c.paused->load() && !cancelled())
            os::sleep_ms(100);
    }
    // `moved`: bytes CopyFile2 really copied, which the speed limit counts.
    // Not: a rename's weight, what is left of a file that failed (a 40 GB file
    // refused at once held every copy for its size at the limit), or what a
    // carried-on copy had done before the cut -- progress only.
    void add(uint64_t bytes, const fx::PathStr* name, bool moved)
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
    void report(const fx::PathStr* name)
    {
        if (c.bytes)
            c.bytes(std::min<uint64_t>(done.load(), total), total, name ? leaf_of(*name) : fx::PathStr());
    }
};

// `restart`: carry on a restartable copy into the partial `dst` there.
sys::Hr copy_file(const fx::PathStr& src, const fx::PathStr& dst, uint64_t size, Run& run, bool restart)
{
    uint64_t      sent  = 0;
    bool          first = restart;   // carried on: its first chunk's count holds what was done before the cut
    const sys::Hr hr    = sys::copy_file(src, dst, !restart, run.restartable && size >= kRestartable, &run.stop,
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
// A copy into `to`; a resumed one carries on, and starts over if Windows cannot.
sys::Hr copy_or_resume(const Task& t, const fx::PathStr& to, Run& run)
{
    if (t.resume && exists(to)) {
        const sys::Hr hr = copy_file(t.src, to, t.size, run, true);
        if (sys::ok(hr) || run.cancelled())
            return hr;
        dil::log_info("filo", "fastops: carrying on %s failed (0x%08lx), copying it again", narrow(t.dst).c_str(), (unsigned long)hr);
        os::remove_file(long_path(to));
    }
    return copy_file(t.src, to, t.size, run, false);
}

sys::Hr run_task(const Task& t, Run& run)
{
    if (t.rename) {
        const sys::Hr hr = move_into_place(t.src, t.dst, t.replace);
        run.add(t.size, &t.src, false);   // (no bytes went: not held to the speed limit)
        return hr;
    }
    if (!t.replace)
        return copy_or_resume(t, t.dst, run);
    const fx::PathStr tmp = part_name(t.dst, run.tag);
    if (!t.resume)
        os::remove_file(long_path(tmp));
    const sys::Hr hr = copy_or_resume(t, tmp, run);
    if (!sys::ok(hr))
        return hr;
    const sys::Hr put = move_into_place(tmp, t.dst, true);
    if (!sys::ok(put))
        os::remove_file(long_path(tmp));
    return put;
}

// Originals whose copy does not match.
// `threads`: as many as the copy used (threads_for): a full check reads both
// files of each pair, and 8 at once on a hard disk only sought back and forth.
std::vector<fx::PathStr> check(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& pairs, Verify mode, Run& run, int threads)
{
    std::vector<fx::PathStr> bad;
    if (mode == Verify::Off || pairs.empty())
        return bad;
    const fx::PathStr what = FX_T("Checking the copies");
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
                const bool same = same_meta(p.first, p.second) && (mode == Verify::Quick || sys::same_bytes(p.first, p.second, [&run] { return run.cancelled(); }));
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
    fx::PathStr  src, dst;
    uint32_t     unit = 0;
};

// Folders deepest first, each once (one path twice was side by side only
// when sorted by depth and path). Each folder's depth counted once: it was
// counted again in every comparison -- 100,000 folders' paths read through
// some 3.4 million times.
std::vector<fx::PathStr> deepest_first(std::vector<fx::PathStr> dirs)
{
    std::vector<std::pair<size_t, size_t>> by;   // (depth, index)
    by.reserve(dirs.size());
    for (size_t i = 0; i < dirs.size(); ++i)
        by.push_back({ depth_of(dirs[i]), i });
    std::sort(by.begin(), by.end(), [&](const std::pair<size_t, size_t>& a, const std::pair<size_t, size_t>& b) {
        return a.first != b.first ? a.first > b.first : dirs[a.second] < dirs[b.second];
    });
    std::vector<fx::PathStr> out;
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
void remove_verified(const std::vector<const Copied*>& files, std::vector<fx::PathStr> dirs, int threads, std::vector<bool>& removed,
                     std::vector<fx::PathStr>& kept)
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
                dil::log_info("filo", "fastops: original kept: %s (%lu)", narrow(files[k]->src).c_str(), (unsigned long)os::last_error());
                std::lock_guard<std::mutex> g(m);
                kept.push_back(files[k]->src);
            }
        });
    for (auto& t : pool)
        t.join();
    for (size_t k = 0; k < files.size(); ++k)
        if (gone[k] && files[k]->unit < removed.size())
            removed[files[k]->unit] = true;
    for (const fx::PathStr& d : deepest_first(std::move(dirs)))
        remove_dir(d);
}

fx::PathStr pid_text() { return fx::to_text(os::pid()); }

uint64_t now_ticks()
{
    return (uint64_t)os::now_ticks();
}

// When `p` was created (FILETIME ticks); 0 when it cannot be told.
uint64_t created_ticks(const fx::PathStr& p)
{
    os::Info a;
    return os::stat(long_path(p), a) ? (uint64_t)a.ctime : 0;
}

// The time a journal was last written: when its job was cut off.
uint64_t written_ticks(const fx::PathStr& p)
{
    os::Info a;
    return os::stat(long_path(p), a) ? (uint64_t)a.mtime : 0;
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

bool made_by_job(const fx::PathStr& p, uint64_t started, uint64_t cut)
{
    return !started || !cut || made_at_job(created_ticks(p), started, cut);
}

} // namespace

// ---- the transfer ----------------------------------------------------------------------

struct Transfer::Impl
{
    explicit Impl(Control c) : c(std::move(c)) {}

    std::vector<Unit> units;
    bool              move = false;
    Verify            verify = Verify::Off;
    fx::PathStr       title;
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
    fx::PathStr              tag;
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
    std::unordered_map<fx::PathStr, bool> one_volume;    // upper(from|to) -> a rename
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
        const bool         dir   = (s.attrs & os::kAttrDir) != 0;
        const fx::PathStr  from  = parent_of(unit.src), to = parent_of(unit.dst);
        bool               rename = false;
        if (move) {
            const fx::PathStr  k  = upper(from) + FX_T('|') + upper(to);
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
    const fx::PathStr dir = journal_dir();
    if (!copies || dir.empty())
        return;   // (renames are done at once: nothing worth carrying on)
    static std::atomic<unsigned> n{ 0 };
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const fx::PathStr stem = pid_text() + FX_T("-") + fx::to_text(ms) + FX_T("-") + fx::to_text(n++);
    const fx::PathStr path = join(dir, stem + FX_T(".jrn"));
    jr = Journal::open(path, true);
    if (!jr) {
        dil::log_info("filo", "fastops: no journal at %s (%lu)", narrow(path).c_str(), (unsigned long)os::last_error());
        return;
    }
    tag = stem;
    jr->record({ FX_T("B"), move ? FX_T("m") : FX_T("c"), fx::to_text((int)verify), tag, title, fx::to_text(started) });
    for (const Unit& u : units)
        jr->record({ FX_T("U"), u.replace ? FX_T("1") : FX_T("0"), u.src, u.dst });
    for (size_t i = 0; i < plan.dirs.size(); ++i)
        jr->record({ FX_T("D"), fx::to_text(i < plan.dir_units.size() ? plan.dir_units[i] : 0), plan.dirs[i] });
    for (const auto& d : plan.new_dirs)
        jr->record({ FX_T("N"), d.first, d.second });
    for (uint32_t w : plan.whole)
        jr->record({ FX_T("W"), fx::to_text(w) });
    for (const Task& t : plan.tasks)
        jr->record({ FX_T("T"), t.rename ? FX_T("r") : FX_T("c"), t.replace ? FX_T("1") : FX_T("0"), fx::to_text(t.size), fx::to_text(t.unit), t.src, t.dst });
    jr->record({ FX_T("P") });
    if (!jr->sync()) {
        dil::log_info("filo", "fastops: the journal %s could not be written", narrow(path).c_str());
        jr->close(false);
        jr.reset();
        tag = pid_text();
    }
}

Transfer::Transfer(std::vector<Unit> units, bool move, Verify verify, const fx::PathStr& title, Control c) : d_(new Impl(std::move(c)))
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

std::unique_ptr<Transfer> Transfer::resume(const fx::PathStr& journal, Control c)
{
    Records records;
    if (!read_records(journal, records) || records.empty() || records[0].size() < 5 || records[0][0] != FX_T("B") ||
        std::none_of(records.begin(), records.end(), [](const std::vector<fx::PathStr>& r) { return r[0] == FX_T("P"); })) {
        os::remove_file(long_path(journal));
        return nullptr;
    }
    std::unique_ptr<Transfer> t(new Transfer({}, false, Verify::Off, fx::PathStr(), std::move(c)));
    Impl& d   = *t->d_;
    d.move    = records[0][1] == FX_T("m");
    d.verify  = (Verify)std::max(0, std::min(2, fx::ttoi(records[0][2].c_str())));
    d.tag     = records[0][3];
    d.title   = records[0][4];
    d.started = records[0].size() >= 6 ? fx::ttou64(records[0][5].c_str(), nullptr, 10) : 0;
    d.cut     = written_ticks(journal);   // (before it is written again below)
    d.planned = true;
    std::vector<Task>          tasks;
    std::unordered_set<size_t> finished;
    for (const auto& r : records) {
        const fx::PathStr& k = r[0];
        if (k == FX_T("U") && r.size() == 4)
            d.units.push_back({ r[2], r[3], r[1] == FX_T("1") });
        else if (k == FX_T("D") && r.size() == 3) {
            d.plan.dir_units.push_back((uint32_t)fx::ttoi(r[1].c_str()));
            d.plan.dirs.push_back(r[2]);
        } else if (k == FX_T("N") && r.size() == 3) {
            d.plan.new_dirs.push_back({ r[1], r[2] });
            d.plan.new_dir_attrs.push_back(os::kAttrNone);   // (not in the journal: asked at the end)
        }
        else if (k == FX_T("W") && r.size() == 2)
            d.plan.whole.push_back((uint32_t)fx::ttoi(r[1].c_str()));
        else if (k == FX_T("T") && r.size() == 7) {
            Task x;
            x.rename  = r[1] == FX_T("r");
            x.replace = r[2] == FX_T("1");
            x.size    = fx::ttou64(r[3].c_str(), nullptr, 10);
            x.unit    = (uint32_t)fx::ttoi(r[4].c_str());
            x.src     = r[5];
            x.dst     = r[6];
            tasks.push_back(std::move(x));
        } else if (k == FX_T("F") && r.size() == 2)
            finished.insert((size_t)fx::ttoi(r[1].c_str()));
    }
    d.sized();
    // A unit copied as a new folder: its destination is one of the copied
    // folders. (Each folder was compared with every unit: 100,000 folders and
    // 1,000 units were 10^8 compares.)
    {
        std::unordered_map<fx::PathStr, std::vector<size_t>> unit_of;    // a unit's destination -> its units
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
        const uint64_t s = x.time, t = y.time;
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
            const fx::PathStr tmp = part_name(x.dst, d.tag);
            if (!src_there) {
                os::remove_file(long_path(tmp));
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
                if (dst_there && made_at_job(dst_seen.made, d.started, d.cut))
                    remove_file(x.dst);
                if (gone.insert(x.unit).second)
                    d.plan.gone.push_back(x.unit);
                continue;
            }
            if (dst_there && (finished.count(i) || same_seen(src_seen, dst_seen))) {
                os::remove_file(long_path(tmp));
                d.already.push_back({ x.src, x.dst, x.unit });
                if (top(x))
                    d.top_ok[x.unit] = true;
                continue;
            }
            // A file put there after the cut (or, where nothing was to be
            // replaced, not made by the job at all) is the user's: kept, and
            // this copy is not made.
            const uint64_t dst_made = dst_seen.made;
            const bool     theirs   = dst_there && (x.replace ? d.cut && dst_made > d.cut + kSlack
                                                              : !made_at_job(dst_made, d.started, d.cut));
            if (theirs) {
                os::remove_file(long_path(tmp));
                ++d.theirs;
                dil::log_info("filo", "fastops: resume: %s was put there after the cut: kept", narrow(x.dst).c_str());
                continue;
            }
            if (x.size >= kRestartable && (x.replace ? exists(tmp) : dst_there))
                x.resume = true;   // a big copy cut off mid-way: carried on where it stopped
            else {
                os::remove_file(long_path(tmp));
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
    const fx::PathStr  tmp = journal + FX_T(".tmp");
    os::File           h;
    bool               ok  = h.open_write(long_path(tmp));
    if (ok) {
        ok = h.write(text.data(), (uint32_t)text.size()) && h.flush();
        h.close();
    }
    if (ok)
        ok = os::replace_file(long_path(tmp), long_path(journal), true);
    if (ok)
        d.jr = Journal::open(journal, false);
    if (!d.jr)
        os::remove_file(long_path(tmp));   // (carried on unjournaled: a second cut starts it over)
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
        if (os::make_dir(long_path(p.dirs[i]))) {
            d.made[i] = true;
            continue;
        }
        uint32_t e = os::last_error();
        // There already: a folder (a resumed job's, one merged) -- or a FILE
        // of that name, which CreateDirectoryW says the same of: each of the
        // unit's files then failed by itself into it, one by one.
        if (e == os::err::exists) {
            const uint32_t a = attrs_of(p.dirs[i]);
            if (a != os::kAttrNone && (a & os::kAttrDir))
                continue;
            e = os::err::file_exists;
        }
        dil::log_info("filo", "fastops: folder %s not made (%lu)", narrow(p.dirs[i]).c_str(), (unsigned long)e);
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
    std::vector<sys::Hr>     err(tasks.size(), sys::kOk);
    std::atomic<size_t>      next{ 0 };
    std::atomic<long>        fatal{ sys::kOk };
    const int                n = std::max(1, std::min<int>(threads_for(p, d.units), (int)tasks.size()));
    // Renames among them (a move within a volume): a folder may be one.
    if (d.c.folders && std::any_of(tasks.begin(), tasks.end(), [](const Task& t) { return t.rename; }))
        d.c.folders();
    std::vector<std::thread> pool;
    for (int i = 0; i < n && !tasks.empty(); ++i)
        pool.emplace_back([&] {
            while (true) {
                run.wait_if_paused();
                if (run.cancelled() || fatal.load() != sys::kOk)
                    return;
                const size_t k = next++;
                if (k >= tasks.size())
                    return;
                if (d.unit_failed[tasks[k].unit])
                    continue;
                const sys::Hr hr = run_task(tasks[k], run);
                if (sys::ok(hr)) {
                    ok[k] = 1;
                    if (d.jr)
                        d.jr->done(d.index[k]);
                } else {
                    err[k] = hr;
                    long none = sys::kOk;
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
        sys::carry_folder(nd.first, nd.second);   // (each is a folder the job made: one merged into is no unit of this list)
        const uint32_t known = i < p.new_dir_attrs.size() ? p.new_dir_attrs[i] : os::kAttrNone;
        const uint32_t a     = known != os::kAttrNone ? known : attrs_of(nd.first);
        if (a == os::kAttrNone || !(a & kDirAttrs))
            continue;
        const uint32_t cur = attrs_of(nd.second);
        if (cur == os::kAttrNone)
            continue;
        const uint32_t want = (cur & kSettable & ~kDirAttrs) | (a & kDirAttrs);
        if (want != (cur & kSettable))
            set_own_attrs(nd.second, want);
    }

    out.cancelled = cancelled;
    out.gone      = p.gone;
    d.copied      = d.already;
    // (After a job-wide error nothing is handed on: it would fail again, item by item.)
    const bool hand_on = !cancelled && out.fatal == sys::kOk;
    for (size_t k = 0; k < tasks.size(); ++k) {
        const Task& t   = tasks[k];
        const bool  top = t.dst == d.units[t.unit].dst;
        if (ok[k]) {
            if (top)
                d.top_ok[t.unit] = true;
            if (!t.rename)
                d.copied.push_back({ t.src, t.dst, t.unit });
        } else if (err[k] != sys::kOk && hand_on && !d.unit_failed[t.unit]) {
            dil::log_info("filo", "fastops: %s -> Windows' engine (0x%08lx)", narrow(t.src).c_str(), (unsigned long)err[k]);
            Left l;
            l.unit   = t.unit;
            l.src    = t.src;
            l.dst    = t.dst;
            l.whole  = top;
            l.exists = !t.replace && (err[k] == sys::hr_of(os::err::file_exists) || err[k] == sys::hr_of(os::err::exists));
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

void Transfer::finish(std::vector<fx::PathStr>& bad, std::vector<fx::PathStr>& kept)
{
    Impl& d = *d_;
    Run   run(d.c);
    std::vector<fx::PathStr> touched;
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
        std::vector<std::pair<fx::PathStr, fx::PathStr>> pairs;
        pairs.reserve(d.copied.size());
        for (const Copied& c : d.copied)
            pairs.push_back({ c.src, c.dst });
        const int threads = threads_for(d.plan, d.units);
        bad               = check(pairs, mode, run, threads);
        if (d.move && !run.cancelled()) {
            std::unordered_set<fx::PathStr> off;
            for (const fx::PathStr& b : bad)
                off.insert(b);
            std::vector<const Copied*> files;
            for (const Copied& c : d.copied)
                if (!off.count(c.src))
                    files.push_back(&c);
            std::vector<fx::PathStr> dirs;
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
                os::remove_dir(long_path(d.plan.dirs[i]));
    if (d.jr)
        d.jr->close(false);   // done, failed or cancelled by the user: nothing to carry on
    d.jr.reset();
    notify_dirs(touched);
}

void Transfer::sweep_originals()
{
    std::vector<fx::PathStr> dirs;
    for (const auto& nd : d_->plan.new_dirs)
        dirs.push_back(nd.first);
    dirs = deepest_first(std::move(dirs));
    if (d_->c.folders && !dirs.empty())
        d_->c.folders();
    for (const fx::PathStr& dir : dirs)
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

void set_journal_dir(const fx::PathStr& dir)
{
    os::make_dir(long_path(dir));
    std::lock_guard<std::mutex> g(g_dir_m);
    g_dir = dir;
}

std::vector<Interrupted> interrupted(const std::function<bool(unsigned long)>& alive)
{
    std::vector<Interrupted> out;
    const fx::PathStr        dir = journal_dir();
    if (dir.empty())
        return out;
    // The journals: the files named "*.jrn" there (whatever the letters' case).
    std::vector<fx::PathStr>  names;
    bool                      opened = false;
    os::list_dir(long_path(join(dir, FX_T("*"))), 0, [&](const os::DirItem& fd) {
        const fx::PathStr name = fd.name;
        // (As written, or in the case a system that folds names gave it: where
        // names are not folded, upper() leaves ".jrn" as it is.)
        const fx::PathStr ext = name.size() >= 4 ? name.substr(name.size() - 4) : fx::PathStr();
        if (!(fd.attrs & os::kAttrDir) && (ext == FX_T(".jrn") || upper(ext) == FX_T(".JRN")))
            names.push_back(name);
        return true;
    }, &opened);
    if (!opened)
        return out;
    std::sort(names.begin(), names.end());
    for (const fx::PathStr& name : names) {
        const unsigned long pid = pid_of(name);
        if (alive(pid))
            continue;   // a Filo still running: its own
        const fx::PathStr  path = join(dir, name);
        Records            records;
        if (!read_records(path, records))
            continue;
        const bool planned = !records.empty() && records[0].size() >= 5 && records[0][0] == FX_T("B") &&
                             std::any_of(records.begin(), records.end(), [](const std::vector<fx::PathStr>& r) { return r[0] == FX_T("P"); });
        if (!planned) {
            os::remove_file(long_path(path));   // never got past planning: nothing was copied
            continue;
        }
        // Claimed: renamed to this process's number (another Filo starting now
        // finds it alive, or finds it gone).
        const size_t       dash    = name.find(FX_T('-'));
        const fx::PathStr claimed = join(dir, pid_text() + (dash == fx::PathStr::npos ? FX_T("-") + name : name.substr(dash)));
        if (claimed != path && !os::rename(long_path(path), long_path(claimed)))
            continue;
        Interrupted i;
        i.journal = claimed;
        i.move    = records[0][1] == FX_T("m");
        i.title   = records[0][4];
        std::unordered_set<fx::PathStr> finished;
        for (const auto& r : records)
            if (r[0] == FX_T("U") && r.size() == 4)
                i.units.push_back({ r[2], r[3], r[1] == FX_T("1") });
            else if (r[0] == FX_T("T"))
                ++i.files;
            else if (r[0] == FX_T("F") && r.size() == 2)
                finished.insert(r[1]);
        i.done = finished.size();
        out.push_back(std::move(i));
    }
    return out;
}

void forget(const fx::PathStr& journal)
{
    Records records;
    if (read_records(journal, records) && !records.empty() && records[0].size() >= 5 && records[0][0] == FX_T("B")) {
        const fx::PathStr                tag     = records[0][3];
        const uint64_t                   started = records[0].size() >= 6 ? fx::ttou64(records[0][5].c_str(), nullptr, 10) : 0;
        const uint64_t                   cut     = written_ticks(journal);
        std::unordered_set<fx::PathStr>  finished;
        for (const auto& r : records)
            if (r[0] == FX_T("F") && r.size() == 2)
                finished.insert(r[1]);
        size_t i = 0;
        for (const auto& r : records) {
            if (r[0] != FX_T("T") || r.size() != 7)
                continue;
            const size_t k = i++;
            if (r[1] == FX_T("r") || finished.count(fx::to_text(k)))
                continue;
            const fx::PathStr &src = r[5], &dst = r[6];
            if (r[2] == FX_T("1"))
                os::remove_file(long_path(part_name(dst, tag)));
            // The half-written copy of a file it was at (an original still
            // there whose copy does not match: what the job made, not
            // finished). A file created there after the cut is the user's: kept.
            else if (exists(dst) && exists(src) && !same_meta(src, dst) && made_by_job(dst, started, cut))
                remove_file(dst);
        }
    }
    os::remove_file(long_path(journal));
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
bool walk_all(const fx::PathStr& root, std::vector<fx::PathStr>& files, std::vector<fx::PathStr>& links,
              std::vector<fx::PathStr>& dirs, const Control& c, size_t& seen)
{
    std::vector<fx::PathStr>  stack{ root };
    size_t                    before = 0;
    while (!stack.empty()) {
        const size_t now = files.size() + links.size() + dirs.size();
        looking(c, seen, now - before);
        before = now;
        if (c.cancel && c.cancel->load())
            return true;
        const fx::PathStr d = stack.back();
        stack.pop_back();
        bool           opened = false;
        const uint32_t e      = os::list_dir(long_path(join(d, FX_T("*"))), 0, [&](const os::DirItem& fd) {
            const fx::Char* n = fd.name;
            if (n[0] == FX_T('.') && (n[1] == 0 || (n[1] == FX_T('.') && n[2] == 0)))
                return true;
            const fx::PathStr p = join(d, n);
            // A link or junction to a folder: the link only. Other reparse
            // points (OneDrive's and other cloud placeholders) are the
            // folders themselves, walked: taken for links, they were never
            // emptied, and the whole item went to Windows' engine.
            const bool dir = (fd.attrs & os::kAttrDir) != 0;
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
        if (opened ? e != 0 : e != os::err::not_found)
            return false;
        dirs.push_back(d);
    }
    return true;
}

} // namespace

void delete_permanent(const std::vector<fx::PathStr>& paths, const Control& c, std::vector<fx::PathStr>& left)
{
    std::vector<fx::PathStr>         files, links, dirs;
    std::unordered_set<fx::PathStr>  handed;   // upper: already in `left`
    auto give = [&](const fx::PathStr& p) {
        if (handed.insert(upper(p)).second)
            left.push_back(p);
    };
    size_t seen = 0;   // items listed so far (said to the job)
    for (const fx::PathStr& p : paths) {
        if (c.cancel && c.cancel->load())
            return;
        looking(c, seen, 1);
        // (A drive's or a share's root is never emptied here: Windows' engine
        // refuses it. Nothing sends one; this is the last place to stop it.)
        const uint32_t a = plain_path(p) && !is_root(p) ? attrs_of(p) : os::kAttrNone;
        if (a == os::kAttrNone)
            give(p);   // not for this engine, or no longer there: Windows' engine says so
        else if ((a & os::kAttrDir) && is_link(p, a))
            links.push_back(p);   // (a cloud placeholder folder is walked, as in walk_all)
        else if (a & os::kAttrDir) {
            std::vector<fx::PathStr> f, l, d;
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
    auto report = [&](const fx::PathStr* path, bool always) {
        {
            std::lock_guard<std::mutex> g(report_m);
            const auto now = Clock::now();
            if (!always && now - last_report < std::chrono::milliseconds(50))
                return;
            last_report = now;
        }
        if (c.count)
            c.count(std::min(done.load(), total), total, path ? leaf_of(*path) : fx::PathStr());
    };
    report(nullptr, true);
    // Threads: SSDs like many at once, hard disks do not. Every drive the
    // items are on is asked (once each): the slowest decides -- it was the
    // first item's alone, and one on an SSD gave a hard disk 16 at once.
    int threads = std::max(2, std::min(8, cores()));
    {
        std::unordered_set<fx::PathStr>  asked;
        bool                             any = false, hdd = false, all_ssd = true;
        for (const fx::PathStr& p : paths) {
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
    auto on_threads = [&](const std::vector<fx::PathStr>& items, bool (*remove)(const fx::PathStr&), const char* what,
                          bool named) {
        std::atomic<size_t>      at{ 0 };
        const int                n = std::max(1, std::min<int>(threads, (int)items.size()));
        std::vector<std::thread> pool;
        for (int i = 0; i < n && !items.empty(); ++i)
            pool.emplace_back([&] {
                while (!(c.cancel && c.cancel->load())) {
                    while (c.paused && c.paused->load() && !(c.cancel && c.cancel->load()))
                        os::sleep_ms(100);
                    const size_t k = at++;
                    if (k >= items.size())
                        return;
                    if (!remove(items[k]))
                        dil::log_info("filo", "fastops: delete: %s%s (%lu)", what, narrow(items[k]).c_str(), (unsigned long)os::last_error());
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
        std::vector<fx::PathStr> level;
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
    std::vector<fx::PathStr> touched;
    for (const fx::PathStr& p : paths) {
        touched.push_back(parent_of(p));
        if (plain_path(p) && exists(p))
            give(p);
    }
    notify_dirs(touched);
}

bool remove_item(const fx::PathStr& path) { return delete_item(path); }

bool set_item_attrs(const fx::PathStr& path, unsigned long attrs) { return set_own_attrs(path, (uint32_t)attrs); }

bool plain_path(const fx::PathStr& p)
{
    if (!fx::kDrivePaths)
        return !p.empty() && p[0] == fx::kSep;   // (the bin's own folders: with the stage that brings the bin)
    const bool drive = p.size() >= 3 && (fx::kDrivePaths && p[1] == FX_T(':')) && p[2] == fx::kSep &&
                       ((p[0] >= FX_T('A') && p[0] <= FX_T('Z')) || (p[0] >= FX_T('a') && p[0] <= FX_T('z')));
    const bool unc = p.size() > 2 && p[0] == fx::kSep && p[1] == fx::kSep && p[2] != FX_T('?') && p[2] != FX_T('.');
    if (!drive && !unc)
        return false;
    // The Recycle Bin's own folder: its items go with their records, the shell's way.
    return upper(p).find(FX_T("\\$RECYCLE.BIN")) == fx::PathStr::npos;
}

} // namespace fastops
} // namespace fx

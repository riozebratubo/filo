// Folder sizes -- see sizes.h.

#include "src/sizes.h"

#include "src/config.h"
#include "src/listing.h"
#include "src/watch.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

namespace fx {
namespace sizes {

namespace {

// Folders this many levels under a root walked (the root is 0) are kept.
const int kKeepDepth = 2;
// Kept sizes beyond this many: the oldest quarter is let go (drop_oldest).
const size_t kKeepMost = 300000;

using clock = std::chrono::steady_clock;

struct Kept
{
    int64_t           bytes;
    clock::time_point when;
    bool              partial;   // a folder under it could not be read: at least this much
};

std::mutex                               g_keep_m;
// Folded path -> size. Ordered: what is under a folder is one range of it
// (forget_tree()).
std::map<std::wstring, Kept>             g_keep;

std::wstring key_of(const std::wstring& path)
{
    std::wstring k = path;
    fold(k);
    while (k.size() > 3 && k.back() == L'\\')
        k.pop_back();
    return k;
}

// What was let go (forget(), forget_tree()), and when, as a count of such
// events (g_epoch): a walk that started before a folder was let go may have
// read it as it was, and its size is not kept then -- it was kept, with the
// time it ended, and taken for fresh (a stale size shown, and reused by the
// next walks, for a folder changed while it was being added up). Under g_keep_m.
uint64_t                                      g_epoch = 1;
uint64_t                                      g_floor = 0;   // walks begun before this keep nothing (the records were cleared)
std::unordered_map<std::wstring, uint64_t>    g_forgot;       // folded path -> when
std::vector<std::pair<std::wstring, uint64_t>> g_forgot_under; // folded path + '\' -> when (forget_tree)
// The `began` of each walk running. A record of what was let go matters only
// to a walk that began before it; those older than every walk running are
// dropped (prune_forgot). They were kept until 4,096 piled up, every kept
// folder of every walk scanned them all under this lock, and the clear at
// 4,096 also threw away everything the walks running had added up.
std::multiset<uint64_t>                        g_walks;

// Under the lock. What no walk running can need any more goes.
void prune_forgot()
{
    const uint64_t oldest = g_walks.empty() ? UINT64_MAX : *g_walks.begin();
    if (oldest == UINT64_MAX) {
        g_forgot.clear();
        g_forgot_under.clear();
        return;
    }
    for (auto it = g_forgot.begin(); it != g_forgot.end();)
        it = it->second <= oldest ? g_forgot.erase(it) : std::next(it);
    g_forgot_under.erase(std::remove_if(g_forgot_under.begin(), g_forgot_under.end(),
                                        [oldest](const std::pair<std::wstring, uint64_t>& u) { return u.second <= oldest; }),
                         g_forgot_under.end());
}

// Under the lock: a walk began or ended.
void walk_began(uint64_t began) { g_walks.insert(began); }
void walk_ended(uint64_t began)
{
    const auto it = g_walks.find(began);
    if (it != g_walks.end())
        g_walks.erase(it);
    prune_forgot();
}

// Under the lock.
void note_forgot(const std::wstring& key, bool tree)
{
    // Pruned as they pile up, the next prune when twice what is left after
    // this one (so a prune that frees little is not done again at every
    // record): only past the cap -- a walk running all along, the folders
    // changing under it -- is everything let go.
    static size_t prune_at = 4096, prune_under_at = 64;
    if (g_forgot.size() >= prune_at || g_forgot_under.size() >= prune_under_at) {
        prune_forgot();
        prune_at       = std::max<size_t>(4096, g_forgot.size() * 2);
        prune_under_at = std::max<size_t>(64, g_forgot_under.size() * 2);
    }
    if (g_forgot.size() >= 200000 || g_forgot_under.size() >= 4096) {
        g_forgot.clear();
        g_forgot_under.clear();
        g_floor = g_epoch + 1;   // every walk running now: nothing it adds up is kept
    }
    const uint64_t now = ++g_epoch;
    if (tree)
        g_forgot_under.push_back({ key + L"\\", now });
    else
        g_forgot[key] = now;
}

// Under the lock: the quarter of the kept sizes added up longest ago goes. (At
// the cap all of them went: every head start lost at once, the folders on
// screen too, and walked again whole.) Once per 75,000 sizes kept past the cap.
void drop_oldest()
{
    std::vector<std::pair<clock::time_point, std::map<std::wstring, Kept>::iterator>> by_age;
    by_age.reserve(g_keep.size());
    for (auto it = g_keep.begin(); it != g_keep.end(); ++it)
        by_age.push_back({ it->second.when, it });
    const size_t drop = by_age.size() / 4;
    std::nth_element(by_age.begin(), by_age.begin() + (ptrdiff_t)drop, by_age.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t k = 0; k < drop; ++k)
        g_keep.erase(by_age[k].second);
}

void keep(const std::wstring& path, int64_t bytes, bool partial, uint64_t began)
{
    const std::wstring          key = key_of(path);
    std::lock_guard<std::mutex> lock(g_keep_m);
    if (began < g_floor)
        return;
    const auto f = g_forgot.find(key);
    if (f != g_forgot.end() && f->second > began)
        return;
    for (const auto& u : g_forgot_under)
        if (u.second > began && key.compare(0, u.first.size(), u.first) == 0)
            return;
    if (g_keep.size() >= kKeepMost && g_keep.find(key) == g_keep.end())
        drop_oldest();
    g_keep[key] = Kept{ bytes, clock::now(), partial };
}

// A size kept for `path` since `since` or later (folded already).
bool kept_since(const std::wstring& key, clock::time_point since, int64_t& bytes, bool& partial)
{
    std::lock_guard<std::mutex> lock(g_keep_m);
    const auto it = g_keep.find(key);
    if (it == g_keep.end() || it->second.when < since)
        return false;
    bytes   = it->second.bytes;
    partial = it->second.partial;
    return true;
}

// ---- the kind of drive -------------------------------------------------------------

enum Kind { Unknown = 0, Ssd, Hdd, Network };

// Each letter's kind once known. Read and written from the frame thread and
// from job threads (an extract asks threads_for() on its own): atomic.
std::atomic<int> g_kinds[26] = {};

Kind seek_kind(wchar_t letter)
{
    wchar_t device[] = L"\\\\.\\X:";
    device[4]        = letter;
    const HANDLE h   = ::CreateFileW(device, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return Hdd;
    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId = StorageDeviceSeekPenaltyProperty;
    q.QueryType  = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR d{};
    DWORD                          got = 0;
    const BOOL ok = ::DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &d, sizeof d, &got, nullptr);
    ::CloseHandle(h);
    // Not known (a volume over several disks, an odd driver): taken as a hard disk.
    return ok && got >= sizeof d && !d.IncursSeekPenalty ? Ssd : Hdd;
}

Kind kind_of(const std::wstring& dir)
{
    if (dir.compare(0, 2, L"\\\\") == 0)
        return Network;
    if (dir.size() < 2 || dir[1] != L':')
        return Unknown;
    wchar_t letter = dir[0];
    if (letter >= L'a' && letter <= L'z')
        letter = (wchar_t)(letter - L'a' + L'A');
    if (letter < L'A' || letter > L'Z')
        return Unknown;
    std::atomic<int>& slot = g_kinds[letter - L'A'];
    const Kind        was  = (Kind)slot.load();
    if (was != Unknown)
        return was;
    wchar_t root[] = L"X:\\";
    root[0]        = letter;
    Kind k;
    switch (::GetDriveTypeW(root)) {
    case DRIVE_REMOTE: k = Network; break;
    case DRIVE_RAMDISK: k = Ssd; break;
    case DRIVE_FIXED:
    case DRIVE_REMOVABLE: k = seek_kind(letter); break;
    case DRIVE_CDROM: k = Hdd; break;
    default: return Unknown;   // not there (yet): asked again next time
    }
    slot.store((int)k);
    return k;
}

// ---- the walk ----------------------------------------------------------------------

struct Node
{
    int32_t  parent;    // -1 for a root
    uint32_t root;      // which root it is under
    int32_t  pending;   // its own read, then each of its folders, until all are done
    int32_t  depth;
    int64_t  bytes;
    bool     partial;   // it, or a folder under it, could not be read
    std::wstring path;  // kept only to depth kKeepDepth
};

struct Job
{
    int32_t      node;
    std::wstring path;
};

struct Shared
{
    std::shared_ptr<std::atomic<bool>>          cancel;
    std::function<void(size_t, int64_t, bool)>  done;
    std::function<void()>                       all_done;
    // A folder's size kept since `since` stands for its walk (walk()'s reuse_since).
    bool                                        reuse = false;
    clock::time_point                           since;
    uint64_t                                    began = 0;   // g_epoch when the walk started (keep())

    std::mutex              m;
    std::condition_variable more;
    // The folders still to read, a stack for each root (deepest first, so a
    // root is done with as few folders waiting as can be); `ready` the roots
    // that have any, as (rank, root), so the best-ranked is the first.
    std::vector<std::vector<Job>>           todo;
    std::vector<uint32_t>                   rank_of;
    std::set<std::pair<uint32_t, uint32_t>> ready;
    size_t                                  queued = 0;
    std::vector<Node>       nodes;
    // Records of folders done with (they and all under them added up): taken
    // again for new ones, so a walk of a whole drive holds about as many as
    // are being read at once, not one for every folder it ever passed.
    std::vector<int32_t>    free_nodes;
    int                     busy    = 0;
    int                     alive   = 0;
    int                     threads = 1;

    // Under the lock.
    void push(uint32_t root, Job job)
    {
        std::vector<Job>& stack = todo[root];
        if (stack.empty())
            ready.insert({ rank_of[root], root });
        stack.push_back(std::move(job));
        ++queued;
    }
    Job pop()
    {
        const uint32_t    root  = ready.begin()->second;
        std::vector<Job>& stack = todo[root];
        Job               job   = std::move(stack.back());
        stack.pop_back();
        if (stack.empty())
            ready.erase(ready.begin());
        --queued;
        return job;
    }
};

class Steer : public Walk
{
public:
    explicit Steer(const std::shared_ptr<Shared>& s) : s_(s) {}
    void rank(const std::vector<uint32_t>& rank) override
    {
        const std::shared_ptr<Shared> s = s_.lock();
        if (!s)
            return;   // over
        std::lock_guard<std::mutex> lock(s->m);
        if (rank.size() != s->rank_of.size())
            return;
        s->rank_of = rank;
        s->ready.clear();
        for (uint32_t r = 0; r < (uint32_t)s->todo.size(); ++r)
            if (!s->todo[r].empty())
                s->ready.insert({ s->rank_of[r], r });
    }

private:
    std::weak_ptr<Shared> s_;
};

// One more part of `n` done: when it was the last, the node is complete and
// its size goes to its parent. Under the lock; finished roots go to `out`.
struct Done1
{
    size_t  root;
    int64_t bytes;
    bool    partial;
};
struct Keep1
{
    std::wstring path;
    int64_t      bytes;
    bool         partial;
};

void finish_one(Shared& s, int32_t n, std::vector<Done1>& out, std::vector<Keep1>& kept)
{
    while (n >= 0) {
        Node& node = s.nodes[(size_t)n];
        if (--node.pending > 0)
            return;
        if (node.depth <= kKeepDepth)
            kept.push_back({ std::move(node.path), node.bytes, node.partial });
        node.path.clear();
        node.path.shrink_to_fit();
        s.free_nodes.push_back(n);   // nothing names it any more: its folders are all done
        if (node.parent < 0) {
            out.push_back({ node.root, node.bytes, node.partial });
            return;
        }
        const int64_t b       = node.bytes;
        const bool    partial = node.partial;
        n                     = node.parent;
        s.nodes[(size_t)n].bytes += b;
        s.nodes[(size_t)n].partial = s.nodes[(size_t)n].partial || partial;
    }
}

void worker(std::shared_ptr<Shared> sp)
{
    Shared&                                       s = *sp;
    std::vector<Done1> out;
    std::vector<Keep1> kept;
    std::vector<Job>   subs;

    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(s.m);
            s.more.wait(lock, [&] { return s.queued > 0 || s.busy == 0 || s.cancel->load(); });
            if (s.cancel->load() || s.queued == 0)
                break;
            job = s.pop();
            ++s.busy;
        }

        bool    unread = false;
        int64_t bytes  = 0;
        subs.clear();
        // Folders kept this deep can stand in for their walk (s.reuse).
        bool reuse_here = false;
        if (s.reuse) {
            std::lock_guard<std::mutex> lock(s.m);
            reuse_here = s.nodes[(size_t)job.node].depth + 1 <= kKeepDepth;
        }
        // The files' sizes added up, the folders' names kept: nothing else of
        // the folder is copied (it was a whole Listing for every folder of the drive).
        // Not under a folder Filo is renaming, moving or deleting right now
        // (watch::hold_off): its handle there failed the rename ("open in
        // another program"). Such a folder is left out, its sum said as
        // partial: once renamed or moved it is added up again where it went.
        const watch::Reading reading(job.path);
        const uint32_t err = !reading.ok() ? (uint32_t)ERROR_SHARING_VIOLATION : visit_dir(job.path, *s.cancel, [&](const DirEntry& e) {
            if (!(e.attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                bytes += e.size;
                return;
            }
            if (e.attrs & FILE_ATTRIBUTE_REPARSE_POINT)
                return;
            std::wstring sub = job.path;
            if (sub.back() != L'\\')
                sub += L'\\';
            sub.append(e.name, (size_t)e.len);
            int64_t kept_bytes = 0;
            bool    kept_short = false;
            if (reuse_here && kept_since(key_of(sub), s.since, kept_bytes, kept_short)) {
                bytes += kept_bytes;
                unread = unread || kept_short;
                return;
            }
            subs.push_back(Job{ -1, std::move(sub) });
        });
        // Not read (no access, gone meanwhile): what is under it is not in
        // the sum, and the sum says so (it was a smaller size, said as exact).
        unread = unread || (err != 0 && !s.cancel->load());

        out.clear();
        kept.clear();
        const size_t added = subs.size();
        bool         over  = false;
        {
            std::lock_guard<std::mutex> lock(s.m);
            Node& node = s.nodes[(size_t)job.node];
            node.bytes += bytes;
            node.partial = node.partial || unread;
            node.pending += (int32_t)subs.size();
            const int32_t depth = node.depth;
            const uint32_t root = node.root;
            for (Job& sub : subs) {
                Node child{};
                child.parent  = job.node;
                child.root    = root;
                child.pending = 1;
                child.depth   = depth + 1;
                child.bytes   = 0;
                child.partial = false;
                if (child.depth <= kKeepDepth)
                    child.path = sub.path;
                if (!s.free_nodes.empty()) {
                    sub.node = s.free_nodes.back();
                    s.free_nodes.pop_back();
                    s.nodes[(size_t)sub.node] = std::move(child);
                } else {
                    sub.node = (int32_t)s.nodes.size();
                    s.nodes.push_back(std::move(child));
                }
                s.push(root, std::move(sub));
            }
            finish_one(s, job.node, out, kept);
            --s.busy;
            over = s.busy == 0 && s.queued == 0;
        }
        // Woken for the folders there are to read, one each (as walk.cpp's
        // search): every thread woke after every folder, mostly to find nothing
        // -- most of a drive's folders have no folder in them. All of them only
        // when the walk may be over (nothing left, nobody reading) or as many
        // came as there are threads.
        if (over || added >= (size_t)s.threads)
            s.more.notify_all();
        else
            for (size_t k = 0; k < added; ++k)
                s.more.notify_one();
        if (s.cancel->load())
            continue;
        for (auto& k : kept)
            keep(k.path, k.bytes, k.partial, s.began);
        for (auto& r : out)
            s.done(r.root, r.bytes, r.partial);
    }

    bool last = false;
    {
        std::lock_guard<std::mutex> lock(s.m);
        last = --s.alive == 0;
    }
    if (last) {
        // (After its last keep(): what was let go before it began matters no longer.)
        std::lock_guard<std::mutex> lock(g_keep_m);
        walk_ended(s.began);
    }
    s.more.notify_all();
    if (last && !s.cancel->load() && s.all_done)
        s.all_done();
}

} // namespace

bool wanted(const std::wstring& dir)
{
    if (!cfg::b("sizes.calculate"))
        return false;
    switch (kind_of(dir)) {
    case Ssd: return cfg::b("sizes.ssd");
    case Hdd: return cfg::b("sizes.hdd");
    case Network: return cfg::b("sizes.network");
    default: return false;
    }
}

int drive_kind(const std::wstring& dir) { return (int)kind_of(dir); }

int threads_for(const std::wstring& dir, int asked)
{
    if (asked < 1)
        asked = 1;
    // (A CD or DVD is taken as a hard disk too: it seeks even more.)
    return kind_of(dir) == Hdd ? 1 : asked;
}

bool cached(const std::wstring& path, int64_t& bytes, int64_t& age_ms, bool* partial)
{
    std::lock_guard<std::mutex> lock(g_keep_m);
    const auto it = g_keep.find(key_of(path));
    if (it == g_keep.end())
        return false;
    bytes  = it->second.bytes;
    if (partial)
        *partial = it->second.partial;
    age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - it->second.when).count();
    return true;
}

void forget_tree(const std::wstring& path)
{
    {
        const std::wstring          key   = key_of(path);
        const std::wstring          below = key + L"\\";
        std::lock_guard<std::mutex> lock(g_keep_m);
        for (auto it = g_keep.lower_bound(below); it != g_keep.end() && it->first.compare(0, below.size(), below) == 0;)
            it = g_keep.erase(it);
        note_forgot(key, true);
    }
    forget(path);
}

void drives_changed()
{
    // Asked again when next wanted: a stick in the letter another had.
    for (std::atomic<int>& k : g_kinds)
        k.store((int)Unknown);
}

void forget(const std::wstring& path)
{
    // The folder, and every folder holding it: their sizes held its old one.
    std::wstring                k = key_of(path);
    std::lock_guard<std::mutex> lock(g_keep_m);
    for (;;) {
        g_keep.erase(k);
        note_forgot(k, false);
        const size_t cut = k.find_last_of(L'\\');
        if (cut == std::wstring::npos || cut < 2)
            break;
        k.erase(cut > 2 ? cut : 3);
        if (k.size() <= 3) {
            g_keep.erase(k);
            note_forgot(k, false);
            break;
        }
    }
}

std::shared_ptr<Walk> walk(std::vector<std::wstring> roots, std::vector<uint32_t> rank,
                           std::shared_ptr<std::atomic<bool>> cancel, int threads,
                           std::function<void(size_t, int64_t, bool)> done, std::function<void()> all_done,
                           std::chrono::steady_clock::time_point reuse_since)
{
    auto s      = std::make_shared<Shared>();
    s->reuse    = reuse_since != std::chrono::steady_clock::time_point::max();
    s->since    = reuse_since;
    {
        std::lock_guard<std::mutex> lock(g_keep_m);
        s->began = g_epoch;
        walk_began(s->began);
    }
    s->cancel   = std::move(cancel);
    s->done     = std::move(done);
    s->all_done = std::move(all_done);
    s->todo.resize(roots.size());
    if (rank.size() == roots.size()) {
        s->rank_of = std::move(rank);
    } else {
        s->rank_of.resize(roots.size());
        for (size_t i = 0; i < roots.size(); ++i)
            s->rank_of[i] = (uint32_t)i;
    }
    auto steer = std::make_shared<Steer>(s);
    for (size_t i = 0; i < roots.size(); ++i) {
        Node n{};
        n.parent  = -1;
        n.root    = (uint32_t)i;
        n.pending = 1;
        n.depth   = 0;
        n.bytes   = 0;
        n.partial = false;
        n.path    = roots[i];
        s->nodes.push_back(std::move(n));
        s->push((uint32_t)i, Job{ (int32_t)i, roots[i] });
    }
    if (roots.empty()) {
        {
            std::lock_guard<std::mutex> lock(g_keep_m);
            walk_ended(s->began);
        }
        if (s->all_done)
            s->all_done();
        return steer;
    }
    const int n = threads < 1 ? 1 : threads;
    s->alive    = n;
    s->threads  = n;
    for (int i = 0; i < n; ++i)
        std::thread(worker, s).detach();
    return steer;
}

} // namespace sizes
} // namespace fx

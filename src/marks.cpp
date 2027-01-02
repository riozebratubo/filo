// Marks kept by path -- see marks.h.

#include "src/os.h"
#include "src/work.h"

#include "src/marks.h"

#include "src/config.h"
#include "src/ownfile.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace fx {
namespace marks {

namespace {

// One folder's marked names. Never changed once made: an edit makes another.
struct Set
{
    fx::PathStr                                 dir;    // as it was given (saved so)
    std::vector<fx::PathStr>                    list;   // the names, as marked
    std::unordered_multimap<uint64_t, uint32_t> index;  // name_hash -> its place in `list`

    bool has(const fx::Char* name, int len) const
    {
        const auto range = index.equal_range(name_hash(name, len));
        for (auto it = range.first; it != range.second; ++it) {
            const fx::PathStr& n = list[it->second];
            if (same_name(n.data(), (int)n.size(), name, len))
                return true;
        }
        return false;
    }
};
using SetPtr = std::shared_ptr<const Set>;

SetPtr make(const fx::PathStr& dir, std::vector<fx::PathStr> list)
{
    auto s  = std::make_shared<Set>();
    s->dir  = dir;
    s->list = std::move(list);
    s->index.reserve(s->list.size());
    for (size_t i = 0; i < s->list.size(); ++i)
        s->index.emplace(name_hash(s->list[i].data(), (int)s->list[i].size()), (uint32_t)i);
    return s;
}

// A folder's path as a key: without its last '\' (a drive's root keeps it), folded.
fx::PathStr trimmed(fx::PathStr dir)
{
    while (dir.size() > fx::kRootLen && dir.back() == fx::kSep)
        dir.pop_back();
    return dir;
}
fx::PathStr key_of(const fx::PathStr& dir)
{
    fx::PathStr k = trimmed(dir);
    fold(k);
    return k;
}

fx::PathStr join_dir(const fx::PathStr& dir, const fx::PathStr& rest)
{
    if (rest.empty())
        return dir;
    return dir.empty() || dir.back() == fx::kSep ? dir + rest : dir + FX_SEP + rest;
}

// "C:\a\b.txt" -> "C:\a" and "b.txt"; a drive's root -> "C:\".
bool split_path(const fx::PathStr& given, fx::PathStr& parent, fx::PathStr& leaf)
{
    const fx::PathStr  path = trimmed(given);
    const size_t       cut  = path.find_last_of(fx::kSep);
    if (cut == fx::PathStr::npos || cut + 1 >= path.size())
        return false;
    parent = path.substr(0, cut);
    if (parent.size() == 2 && (fx::kDrivePaths && parent[1] == FX_T(':')))
        parent += fx::kSep;
    leaf = path.substr(cut + 1);
    return !parent.empty();
}

std::mutex                              g_lock;   // over g_sets
std::unordered_map<fx::PathStr, SetPtr> g_sets;   // folded folder -> its marks
std::atomic<size_t>                     g_folders{ 0 };   // g_sets.size(), read without the lock
std::atomic<uint64_t>                   g_gen{ 1 };

std::mutex              g_ready_lock;
std::condition_variable g_ready_cv;
std::atomic<bool>       g_ready{ false };

SetPtr find_locked(const fx::PathStr& key)
{
    const auto it = g_sets.find(key);
    return it == g_sets.end() ? nullptr : it->second;
}

// `s` (null or empty: none) is now folder `key`'s marks. Under the lock.
void put_locked(const fx::PathStr& key, SetPtr s)
{
    if (!s || s->list.empty())
        g_sets.erase(key);
    else
        g_sets[key] = std::move(s);
    g_folders.store(g_sets.size(), std::memory_order_relaxed);
}

void changed() { g_gen.fetch_add(1, std::memory_order_acq_rel); }

fx::PathStr file() { return cfg::folder() + FX_SEP FX_T("marks.txt"); }
own::File   g_file;   // (what of it was read: src/ownfile.h)

// ---- saving ----------------------------------------------------------------------

dil::TimerHandle g_save;
bool             g_dirty = false;    // a save is waiting on g_save
std::mutex       g_write_lock;       // one write at a time; each writes what there is then

void write_now()
{
    // Never before the file was read: what is in memory is not all there is yet.
    wait_ready(10000);
    std::lock_guard<std::mutex> wl(g_write_lock);
    std::vector<SetPtr>         all;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        all.reserve(g_sets.size());
        for (const auto& it : g_sets)
            all.push_back(it.second);
    }
    fx::PathStr text = FX_T("filo-marks 1\n");
    for (const SetPtr& s : all) {
        text += FX_T('>');
        text += s->dir;
        text += FX_T('\n');
        for (const fx::PathStr& n : s->list) {
            text += n;
            text += FX_T('\n');
        }
    }
    make_folders(cfg::folder());
    if (!g_file.may_write(file()))
        return;   // (said in the log; the next save asks again)
    unsigned long err = 0;
    // (Not forced to the disk: a kill loses nothing, a power cut the last moment's marks.)
    if (!save_file(file(), narrow(text), &err, false))
        dil::log_warning("filo", "marks.txt not written: error %lu", err);
}

void save_soon()
{
    g_dirty = true;
    g_save.cancel();
    g_save = dil::after(400, [] {
        g_dirty = false;
        work::run("marks: save_soon", [] { write_now(); }, work::Kept);
    });
}

// ---- reading ---------------------------------------------------------------------

void read_file(std::vector<std::pair<fx::PathStr, std::vector<fx::PathStr>>>& out)
{
    // (One there that could not be read, or is not a marks file, is put aside
    // before the first save writes over it: src/ownfile.h.)
    std::string bytes;
    if (!g_file.read(file(), bytes, 256ll << 20, os::kReadSequential))
        return;
    const fx::PathStr  text = widen(bytes);
    size_t             at   = 0;
    bool               first = true;
    while (at < text.size()) {
        size_t end = text.find(FX_T('\n'), at);
        if (end == fx::PathStr::npos)
            end = text.size();
        size_t stop = end;
        if (stop > at && text[stop - 1] == FX_T('\r'))
            --stop;
        const fx::Char* line = text.data() + at;
        const size_t   len  = stop - at;
        at                  = end + 1;
        if (first) {
            first = false;
            if (len < 10 || fx::PathStr(line, 10) != FX_T("filo-marks")) {
                g_file.not_ours();
                return;
            }
            continue;
        }
        if (len == 0)
            continue;
        if (line[0] == FX_T('>'))
            out.push_back({ fx::PathStr(line + 1, len - 1), {} });
        else if (!out.empty())
            out.back().second.emplace_back(line, len);
    }
}

// ---- the cache of each thread ------------------------------------------------------

// The marks of one listing, looked up once: its folder's, and (what a walk
// found) each folder under it. Made again when the marks or the listing change.
struct Cache
{
    uint64_t            gen = 0;
    const Listing*      l   = nullptr;
    uint64_t            serial = 0;      // l's own: another listing at the same address is another
    fx::PathStr         dir;
    size_t              unders = 0;      // how many of l.under were looked up
    bool                below  = false;  // some folder at or under `dir` has marks
    fx::PathStr         prefix;          // key_of(dir) with a '\' after it
    SetPtr              own;
    std::vector<SetPtr> under;
    bool                any = false;
};
thread_local Cache t_cache;

const Cache& cache_for(const Listing& l)
{
    Cache&         c = t_cache;
    const uint64_t g = g_gen.load(std::memory_order_acquire);
    // (Fewer folders under it than were looked up: not the list that was.)
    const bool     same = c.gen == g && c.l == &l && c.serial == l.serial && c.dir == l.dir && c.unders <= l.under.size();
    if (same && c.unders == l.under.size())
        return c;
    std::lock_guard<std::mutex> lock(g_lock);
    if (!same) {
        c.gen    = g;
        c.l      = &l;
        c.serial = l.serial;
        c.dir    = l.dir;
        c.unders = 0;
        c.under.clear();
        c.own    = find_locked(key_of(l.dir));
        c.any    = c.own != nullptr;
        c.prefix = key_of(l.dir);
        if (c.prefix.empty() || c.prefix.back() != fx::kSep)
            c.prefix += fx::kSep;
        c.below = c.any;
        if (!c.below)
            for (const auto& it : g_sets)
                if (it.first.compare(0, c.prefix.size(), c.prefix) == 0) {
                    c.below = true;
                    break;
                }
    }
    // What a walk found: the folders it reached since, looked up (none when
    // nothing under this folder has marks).
    c.under.resize(l.under.size());
    if (c.below)
        for (size_t k = c.unders; k < l.under.size(); ++k) {
            c.under[k] = l.under[k].empty() ? c.own : find_locked(key_of(join_dir(l.dir, l.under[k])));
            c.any      = c.any || c.under[k] != nullptr;
        }
    c.unders = l.under.size();
    return c;
}

} // namespace

void load_async(void (*loaded)())
{
    work::run("marks: load_async", [loaded] {
        std::vector<std::pair<fx::PathStr, std::vector<fx::PathStr>>> read;
        read_file(read);
        std::vector<std::pair<fx::PathStr, SetPtr>> made;
        made.reserve(read.size());
        for (auto& r : read)
            if (!r.second.empty() && !r.first.empty())
                made.push_back({ key_of(r.first), make(trimmed(r.first), std::move(r.second)) });
        {
            std::lock_guard<std::mutex> lock(g_lock);
            for (auto& m : made) {
                SetPtr have = find_locked(m.first);
                if (!have) {
                    g_sets[m.first] = std::move(m.second);
                    continue;
                }
                // Marked before the file was in (a key in the first moment): both.
                std::vector<fx::PathStr> list = have->list;
                for (const fx::PathStr& n : m.second->list)
                    if (!have->has(n.data(), (int)n.size()))
                        list.push_back(n);
                g_sets[m.first] = make(have->dir, std::move(list));
            }
            g_folders.store(g_sets.size(), std::memory_order_relaxed);
        }
        changed();
        {
            std::lock_guard<std::mutex> rl(g_ready_lock);
            g_ready.store(true);
        }
        g_ready_cv.notify_all();
        if (loaded && !made.empty())
            dil::post([loaded] { loaded(); });
    });
}

bool wait_ready(int ms)
{
    if (g_ready.load())
        return true;
    std::unique_lock<std::mutex> rl(g_ready_lock);
    return g_ready_cv.wait_for(rl, std::chrono::milliseconds(ms), [] { return g_ready.load(); });
}

bool has(const Listing& l, uint32_t index)
{
    if (g_folders.load(std::memory_order_relaxed) == 0 || index >= l.entries.size())
        return false;
    const Cache& c = cache_for(l);
    if (!c.any)
        return false;
    const Set* s = nullptr;
    if (l.in.empty())
        s = c.own.get();
    else if (index < l.in.size() && l.in[index] < c.under.size())
        s = c.under[l.in[index]].get();
    const Entry& e = l.entries[index];
    return s && s->has(l.name(e), e.len);
}

void fill(const Listing& l, std::vector<uint8_t>& out)
{
    out.assign(l.entries.size(), 0);
    if (g_folders.load(std::memory_order_relaxed) == 0)
        return;
    const Cache& c = cache_for(l);
    if (!c.any)
        return;
    // The sets looked up once (has() checks its cache at each call).
    for (size_t i = 0; i < l.entries.size(); ++i) {
        const Set* s = nullptr;
        if (l.in.empty())
            s = c.own.get();
        else if (i < l.in.size() && l.in[i] < c.under.size())
            s = c.under[l.in[i]].get();
        const Entry& e = l.entries[i];
        out[i]         = s && s->has(l.name(e), e.len) ? 1 : 0;
    }
}

size_t count(const fx::PathStr& dir)
{
    if (g_folders.load(std::memory_order_relaxed) == 0)
        return 0;
    std::lock_guard<std::mutex> lock(g_lock);
    const SetPtr                s = find_locked(key_of(dir));
    return s ? s->list.size() : 0;
}

std::vector<fx::PathStr> names(const fx::PathStr& dir)
{
    std::lock_guard<std::mutex> lock(g_lock);
    const SetPtr                s = find_locked(key_of(dir));
    return s ? s->list : std::vector<fx::PathStr>();
}

std::vector<fx::PathStr> set(const fx::PathStr& dir, const std::vector<fx::PathStr>& names, bool on)
{
    std::vector<fx::PathStr> did;
    if (dir.empty() || names.empty())
        return did;
    const fx::PathStr key = key_of(dir);
    {
        std::lock_guard<std::mutex> lock(g_lock);
        const SetPtr old = find_locked(key);
        if (on) {
            std::vector<fx::PathStr> list = old ? old->list : std::vector<fx::PathStr>();
            // Those not marked yet, each once (a name given twice: by a hash
            // of the ones taken, not each against each -- Mark on 100,000).
            std::vector<fx::PathStr>                    added;
            std::unordered_multimap<uint64_t, uint32_t> taken;
            for (const fx::PathStr& n : names) {
                if (n.empty() || (old && old->has(n.data(), (int)n.size())))
                    continue;
                const uint64_t h   = name_hash(n.data(), (int)n.size());
                bool           dup = false;
                const auto     r   = taken.equal_range(h);
                for (auto it = r.first; it != r.second && !dup; ++it)
                    dup = same_name(added[it->second].data(), (int)added[it->second].size(), n.data(), (int)n.size());
                if (dup)
                    continue;
                taken.emplace(h, (uint32_t)added.size());
                added.push_back(n);
            }
            if (added.empty())
                return did;
            list.insert(list.end(), added.begin(), added.end());
            did = std::move(added);
            put_locked(key, make(old ? old->dir : trimmed(dir), std::move(list)));
        } else {
            if (!old)
                return did;
            SetPtr gone;
            {
                std::vector<fx::PathStr> drop;
                for (const fx::PathStr& n : names)
                    if (old->has(n.data(), (int)n.size()))
                        drop.push_back(n);
                if (drop.empty())
                    return did;
                gone = make(dir, std::move(drop));
            }
            std::vector<fx::PathStr> list;
            list.reserve(old->list.size());
            for (const fx::PathStr& n : old->list) {
                if (gone->has(n.data(), (int)n.size()))
                    did.push_back(n);
                else
                    list.push_back(n);
            }
            put_locked(key, make(old->dir, std::move(list)));
        }
    }
    changed();
    save_soon();
    return did;
}

std::vector<fx::PathStr> clear(const fx::PathStr& dir)
{
    std::vector<fx::PathStr> did;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        const fx::PathStr           key = key_of(dir);
        const SetPtr                old = find_locked(key);
        if (!old)
            return did;
        did = old->list;
        put_locked(key, nullptr);
    }
    changed();
    save_soon();
    return did;
}

bool prune(const fx::PathStr& dir, const std::function<bool(const fx::Char*, int)>& present)
{
    if (g_folders.load(std::memory_order_relaxed) == 0)
        return false;
    const fx::PathStr  key = key_of(dir);
    SetPtr             old;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        old = find_locked(key);
    }
    if (!old)
        return false;
    std::vector<fx::PathStr> keep;
    keep.reserve(old->list.size());
    for (const fx::PathStr& n : old->list)
        if (present(n.data(), (int)n.size()))
            keep.push_back(n);
    if (keep.size() == old->list.size())
        return false;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        if (find_locked(key) != old)
            return false;   // (changed meanwhile: left for the next read)
        put_locked(key, make(old->dir, std::move(keep)));
    }
    changed();
    save_soon();
    return true;
}

bool moved(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& pairs, std::vector<fx::PathStr>* touched)
{
    if (g_folders.load(std::memory_order_relaxed) == 0)
        return false;
    bool any = false;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        for (const auto& pr : pairs) {
            fx::PathStr from_dir, from_leaf, to_dir, to_leaf;
            if (!split_path(pr.first, from_dir, from_leaf) || !split_path(pr.second, to_dir, to_leaf))
                continue;
            // The item itself: its mark goes with it.
            const fx::PathStr  fk  = key_of(from_dir);
            const SetPtr       src = find_locked(fk);
            if (src && src->has(from_leaf.data(), (int)from_leaf.size())) {
                std::vector<fx::PathStr> left;
                for (const fx::PathStr& n : src->list)
                    if (!same_name(n.data(), (int)n.size(), from_leaf.data(), (int)from_leaf.size()))
                        left.push_back(n);
                put_locked(fk, make(src->dir, std::move(left)));
                const fx::PathStr         tk  = key_of(to_dir);
                const SetPtr              dst = find_locked(tk);
                std::vector<fx::PathStr> list = dst ? dst->list : std::vector<fx::PathStr>();
                if (!dst || !dst->has(to_leaf.data(), (int)to_leaf.size()))
                    list.push_back(to_leaf);
                put_locked(tk, make(dst ? dst->dir : trimmed(to_dir), std::move(list)));
                any = true;
                if (touched) {
                    touched->push_back(from_dir);
                    touched->push_back(to_dir);
                }
            }
            // A folder: the marks in it and under it, to where it went.
            const fx::PathStr old_key = key_of(pr.first);
            const fx::PathStr old_pre = old_key + FX_SEP;
            const fx::PathStr to_path = trimmed(pr.second);
            std::vector<fx::PathStr> keys;
            for (const auto& it : g_sets)
                if (it.first == old_key || it.first.compare(0, old_pre.size(), old_pre) == 0)
                    keys.push_back(it.first);
            for (const fx::PathStr& k : keys) {
                const SetPtr s = find_locked(k);
                if (!s)
                    continue;   // (merged into another already)
                const fx::PathStr now   = to_path + s->dir.substr(std::min(s->dir.size(), trimmed(pr.first).size()));
                const fx::PathStr  nk    = key_of(now);
                const SetPtr       there = find_locked(nk);
                std::vector<fx::PathStr> list = s->list;
                if (there)
                    for (const fx::PathStr& n : there->list)
                        if (!s->has(n.data(), (int)n.size()))
                            list.push_back(n);
                put_locked(k, nullptr);
                put_locked(nk, make(now, std::move(list)));
                any = true;
                if (touched) {
                    touched->push_back(s->dir);
                    touched->push_back(now);
                }
            }
        }
    }
    if (any) {
        changed();
        save_soon();
    }
    return any;
}

uint64_t generation() { return g_gen.load(std::memory_order_acquire); }

void flush()
{
    if (!g_dirty)
        return;
    g_dirty = false;
    g_save.cancel();
    write_now();
}

} // namespace marks
} // namespace fx

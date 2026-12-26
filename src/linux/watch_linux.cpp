// Watching a folder for changes on Linux (src/watch.h), by inotify: one
// descriptor and one thread for every watch, the changes gathered for a moment
// and handed over as one batch, each name looked up before it goes -- what
// src/win/watch.cpp does, with the kernel's own means.
//
// What is different here, and why:
//
//  - inotify hears one folder, not what is under it. A watch of everything
//    under a folder (`subtree`: folder sizes, a search of the subfolders) is a
//    watch on each folder there, set by a walk on a thread of its own and kept
//    up as folders come and go. Up to kMostFolders of them a watch (and half
//    of what the system allows this user in all); past that the folders
//    nearest the top are followed and the rest are not (F5 reads again).
//    fanotify hears a whole volume, but only for root.
//
//  - A watch keeps nothing above its folder from being renamed, moved or
//    removed, and no volume from being let go: the holds (hold_off,
//    hold_drive) and Reading have nothing to do. Hold::moved() still says
//    where Filo's own move took a folder.
//
//  - A folder renamed by its own name is told (IN_MOVE_SELF); one whose
//    folder above was renamed is not, so a window's watch also listens for
//    that on each folder above its own. Where the folder went is read from a
//    handle kept on it -- kept only on the volumes that never go away (the
//    one "/" is on, and the user's own), since even such a handle keeps a
//    stick from being let go. Elsewhere the watch ends without saying where.
//
//  - How a folder is followed (`mode`) is Windows' choice: not asked here.
#include "src/watch.h"

#include "src/posix/os_posix.h"

#include "dil/runtime/dil_log.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace watch {

namespace {

// Changes are handed over once none came for this long...
const int kQuietMs = 150;
// ...or this long after the first one waiting, whichever is sooner.
const int kMostMs = 600;

// Past this many paths under the subfolders in one batch, they are not each
// looked up: the batch says deep_overflow (the search is run again).
const size_t kMostPaths = 4000;

// Past this many of the folder's own names in one batch, they are not each
// looked up either: the batch says relist, and the folder is read once.
const size_t kMostNames = 2000;

// The folders one watch of everything under a folder follows, at most.
const size_t kMostFolders = 16384;

// What is heard of a folder: names coming and going, files written or their
// attributes changed, and the folder itself renamed or removed. (Not what
// happens to a file already unlinked that a program still has open.)
const uint32_t kNames = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO;
const uint32_t kSelf  = IN_MOVE_SELF | IN_DELETE_SELF;
const uint32_t kFull  = kNames | kSelf | IN_MODIFY | IN_ATTRIB | IN_CLOSE_WRITE | IN_EXCL_UNLINK | IN_ONLYDIR;
// ...of one whose files do not matter (the tree's opened folders).
const uint32_t kFolders = kNames | kSelf | IN_EXCL_UNLINK | IN_ONLYDIR;
// ...of a folder above a window's own.
const uint32_t kAbove = kSelf | IN_ONLYDIR;

using clock = std::chrono::steady_clock;

// "/a/b/" -> "/a/b" ("/" stays).
PathStr trimmed(const PathStr& p)
{
    PathStr out = p;
    while (out.size() > 1 && out.back() == '/')
        out.pop_back();
    return out;
}

// `dir` is `path` or under it. Both trimmed.
bool at_or_under(const PathStr& dir, const PathStr& path)
{
    if (path == "/")
        return true;
    return dir.compare(0, path.size(), path) == 0 && (dir.size() == path.size() || dir[path.size()] == '/');
}

// The volumes that stay for as long as Filo runs.
bool stays(dev_t dev)
{
    static const dev_t root = [] {
        struct stat st;
        return ::stat("/", &st) == 0 ? st.st_dev : (dev_t)0;
    }();
    static const dev_t home = [] {
        struct stat st;
        const PathStr h = os::known_folder(os::Folder::Home);
        return !h.empty() && ::stat(h.c_str(), &st) == 0 ? st.st_dev : (dev_t)0;
    }();
    return dev == root || dev == home;
}

PathStr path_of_fd(int fd)
{
    char buf[4096];
    char link[64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    const ssize_t n = ::readlink(link, buf, sizeof buf - 1);
    return n > 0 ? PathStr(buf, (size_t)n) : PathStr();
}

} // namespace

class Watch
{
public:
    PathStr dir;                    // trimmed
    bool    subtree      = false;
    bool    paths        = false;
    bool    folders_only = false;
    Sink    sink;
    std::mutex        m;            // held while the sink runs, and by stop()
    bool              stopped = false;   // under m
    std::atomic<bool> gone{ false };     // stopped or ended: nothing more is gathered or handed over

    // The folder itself: what it was when the watch began, and (on a volume
    // that stays) a handle to ask where it is by.
    dev_t   dev = 0;
    ino_t   ino = 0;
    int     fd  = -1;

    // Under the Pool's lock: the inotify watches it has a part in -- the
    // folders it follows, by their path under its own ("" itself), and the
    // folders above it.
    std::unordered_map<PathStr, int> wds;
    std::vector<int>                 above;
    bool                             full = false;   // no more folders are followed (kMostFolders, or the system's limit)

    // The Pool thread's: what changed since the last batch.
    std::unordered_set<PathStr>           names;
    std::unordered_set<PathStr>           deep;
    std::unordered_map<PathStr, bool>     closeby;      // cut to three folders -> came, went or renamed
    std::unordered_set<PathStr>           deep_paths;
    std::unordered_set<PathStr>           came;
    bool              deep_over = false;
    bool              overflow  = false;
    bool              relist    = false;
    bool              ask_where = false;   // its folder, or one above it, was renamed or removed
    bool              waiting   = false;
    clock::time_point first_at, last_at;

    ~Watch()
    {
        if (fd >= 0)
            ::close(fd);
    }

    void touch()
    {
        const auto now = clock::now();
        if (!waiting)
            first_at = now;
        last_at = now;
        waiting = true;
    }

    clock::time_point due() const
    {
        const auto due1 = last_at + std::chrono::milliseconds(kQuietMs);
        const auto due2 = first_at + std::chrono::milliseconds(kMostMs);
        return due1 < due2 ? due1 : due2;
    }

    // One change: `path` (under the watched folder: "a.txt", "sub/a.txt")
    // came (`came`), went or was renamed (`moved`, with came), or changed.
    void take_one(bool came_now, bool moved, const PathStr& path)
    {
        const size_t cut = path.find('/');
        if (cut == 0)
            return;
        if (cut != PathStr::npos) {   // under one of the folder's folders
            deep.insert(path.substr(0, cut));
            // The path, three folders deep at most.
            size_t end = 0;
            for (int parts = 0; end < path.size() && parts < 3; ++parts) {
                const size_t next = path.find('/', end + 1);
                end               = next == PathStr::npos ? path.size() : next;
            }
            // A change in the third folder's own entries is that folder's own (not moved).
            const bool deeper = end < path.size();
            bool&      slot   = closeby[path.substr(0, end)];
            slot              = slot || (moved && !deeper);
            if (paths) {
                if (deep_paths.size() < kMostPaths)
                    deep_paths.insert(path);
                else
                    deep_over = true;
            }
        } else if (!relist) {
            names.insert(path);
            // (Not under a subfolder search: what it found follows each name.)
            if (!paths && names.size() > kMostNames) {
                relist = true;   // the folder is read instead
                names.clear();
            }
        }
        const bool read = cut != PathStr::npos ? paths && !deep_over : !relist;
        if (read && came_now)
            came.insert(path);
    }

    void deliver(const std::shared_ptr<Batch>& b)
    {
        std::lock_guard<std::mutex> lock(m);
        if (!stopped)
            sink(b);
    }

    // The watch ended. Any thread; once.
    void fail(uint32_t error, const PathStr& moved_to = PathStr())
    {
        if (gone.exchange(true))
            return;
        auto b      = std::make_shared<Batch>();
        b->failed   = true;
        b->error    = error;
        b->moved_to = moved_to;
        deliver(b);
    }

    // Its folder is where it was. False: it is not, and the watch ended
    // saying so (Batch.failed; moved_to where that can be told).
    bool still_here()
    {
        struct stat st;
        const bool  same = ::stat(dir.c_str(), &st) == 0 && st.st_dev == dev && st.st_ino == ino;
        if (same)
            return true;   // (by the name it was given, whatever was renamed on the way to it)
        PathStr to;
        if (fd >= 0) {
            to = path_of_fd(fd);
            // (A folder removed while it is open: its old path and " (deleted)".)
            if (to.empty() || to[0] != '/' || ::stat(to.c_str(), &st) != 0 || st.st_dev != dev || st.st_ino != ino)
                to.clear();
        }
        dil::log_info("filo", "watch: %s is %s now", dir.c_str(), to.empty() ? "gone" : to.c_str());
        fail(os::err::not_found, to);
        return false;
    }

    // What is waiting, looked up and handed over. The Pool's thread.
    void flush()
    {
        waiting = false;
        if (gone)
            return;
        if (ask_where) {
            ask_where = false;
            if (!still_here())
                return;
        }
        if (names.empty() && deep.empty() && closeby.empty() && deep_paths.empty() && !overflow && !relist && !deep_over)
            return;
        auto b      = std::make_shared<Batch>();
        b->overflow = overflow;
        b->relist   = relist && !overflow;
        const PathStr base = dir == "/" ? dir : dir + "/";
        if (!overflow) {
            for (const PathStr& name : names) {
                if (listing_append(b->present, base + name)) {
                    if (came.count(name))
                        b->added.push_back(name);
                } else
                    b->gone.push_back(name);
            }
        }
        for (const PathStr& name : deep)
            b->deep.push_back(name);
        for (const auto& it : closeby) {
            b->close.push_back(it.first);
            b->close_moved.push_back(it.second ? 1 : 0);
        }
        b->deep_overflow = deep_over;
        if (!overflow && !deep_over) {
            // The folders above a path that are hidden: by their names' dots.
            auto under = [](const PathStr& folder) -> uint32_t {
                for (size_t at = 0; at < folder.size();) {
                    if (folder[at] == '.')
                        return os::kAttrHidden;
                    const size_t cut = folder.find('/', at);
                    if (cut == PathStr::npos)
                        break;
                    at = cut + 1;
                }
                return 0;
            };
            for (const PathStr& rel : deep_paths) {
                const size_t before = b->deep_present.entries.size();
                if (!listing_append(b->deep_present, base + rel)) {
                    b->deep_gone.push_back(rel);
                    continue;
                }
                const size_t   cut    = rel.find_last_of('/');
                const PathStr  folder = cut == PathStr::npos ? PathStr() : rel.substr(0, cut);
                const uint32_t up     = under(folder);
                const Entry&   e      = b->deep_present.entries[before];
                b->deep_dirs.push_back(folder);
                b->deep_under.push_back(up);
                if ((e.attrs & os::kAttrDir) && came.count(rel)) {
                    b->deep_added.push_back(rel);
                    b->deep_added_under.push_back(up | (e.attrs & os::kAttrHidden));
                }
            }
        }
        names.clear();
        deep.clear();
        closeby.clear();
        deep_paths.clear();
        came.clear();
        deep_over = false;
        overflow  = false;
        relist    = false;
        deliver(b);
    }
};

namespace {

class Pool
{
public:
    // A watch has a part in an inotify watch: a folder it follows (`rel`, its
    // path under the watch's own, "" itself), or (`above`) one above its own.
    struct Sub
    {
        std::shared_ptr<Watch> w;
        PathStr                rel;
        bool                   above = false;
    };
    // A folder to be followed and read for the folders in it (the walk).
    struct Job
    {
        std::shared_ptr<Watch> w;
        PathStr                abs, rel;
        bool                   self = false;   // the folder itself is still to be followed
    };

    std::mutex                                 m;   // everything below, and each Watch's wds / above
    int                                        ino = -1;
    std::unordered_map<int, std::vector<Sub>>  subs;
    std::vector<std::shared_ptr<Watch>>        all;
    std::deque<Job>                            jobs;
    std::condition_variable                    jobs_cv;
    size_t                                     followed = 0;   // the folders under watches' own, all told
    size_t                                     limit    = 4096;
    bool                                       started  = false;

    // Under m.
    bool begin()
    {
        if (started)
            return ino >= 0;
        started = true;
        ino     = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (ino < 0) {
            dil::log_info("filo", "watch: no inotify (%d): folders are not followed", errno);
            return false;
        }
        std::string text;
        if (os::read_file("/proc/sys/fs/inotify/max_user_watches", text, 64))
            limit = std::max<size_t>(1024, (size_t)strtoull(text.c_str(), nullptr, 10) / 2);
        std::thread([this] { run(); }).detach();
        std::thread([this] { walk(); }).detach();
        return true;
    }

    // Under m. `w` gets its part in the watch on `path`; -1 when there is none to have.
    int subscribe(const std::shared_ptr<Watch>& w, const PathStr& path, const PathStr& rel, bool above, uint32_t mask)
    {
        const bool counted = !above && !rel.empty();
        if (counted && (w->wds.size() >= kMostFolders || followed >= limit)) {
            if (!w->full)
                dil::log_info("filo", "watch: %s: %zu folders followed, the rest are not", w->dir.c_str(), w->wds.size());
            w->full = true;
            return -1;
        }
        const int wd = ::inotify_add_watch(ino, path.c_str(), mask | IN_MASK_ADD);
        if (wd < 0) {
            if (errno == ENOSPC && !w->full) {
                w->full = true;
                dil::log_info("filo", "watch: %s: the system allows no more folders to be followed", w->dir.c_str());
            }
            return -1;
        }
        auto& list = subs[wd];
        for (const Sub& s : list)
            if (s.w == w && s.above == above)
                return wd;   // (it has it already: the walk and a change both found the folder)
        list.push_back({ w, rel, above });
        if (above)
            w->above.push_back(wd);
        else {
            w->wds[rel] = wd;
            if (counted)
                ++followed;
        }
        return wd;
    }

    // Under m. `w` has no part in `wd` any more (as a folder followed, or one above).
    void leave(const std::shared_ptr<Watch>& w, int wd, bool above)
    {
        const auto it = subs.find(wd);
        if (it == subs.end())
            return;
        auto& list = it->second;
        for (size_t i = 0; i < list.size(); ++i)
            if (list[i].w == w && list[i].above == above) {
                if (!above && !list[i].rel.empty())
                    --followed;
                list.erase(list.begin() + (ptrdiff_t)i);
                break;
            }
        if (list.empty()) {
            subs.erase(it);
            ::inotify_rm_watch(ino, wd);
        }
    }

    // Under m. The folder `rel` under `w`'s own went (removed, renamed, moved
    // away): it and the folders under it are followed no longer. (One renamed
    // comes again by its new name, and is walked as a new folder.)
    void drop_under(const std::shared_ptr<Watch>& w, const PathStr& rel)
    {
        std::vector<std::pair<PathStr, int>> out;
        for (const auto& it : w->wds)
            if (it.first.size() >= rel.size() && it.first.compare(0, rel.size(), rel) == 0 &&
                (it.first.size() == rel.size() || it.first[rel.size()] == '/'))
                out.push_back(it);
        for (const auto& it : out) {
            w->wds.erase(it.first);
            leave(w, it.second, false);
        }
    }

    void remove(const std::shared_ptr<Watch>& w)
    {
        std::lock_guard<std::mutex> lock(m);
        for (const auto& it : w->wds)
            leave(w, it.second, false);
        w->wds.clear();
        for (const int wd : w->above)
            leave(w, wd, true);
        w->above.clear();
        for (size_t i = 0; i < all.size(); ++i)
            if (all[i] == w) {
                all.erase(all.begin() + (ptrdiff_t)i);
                break;
            }
    }

    // The walk: the folders under a watch's own, each followed and then read
    // for the folders in it -- followed first, so one made in it meanwhile is
    // heard. Nearest the top first. A link to a folder is not gone into.
    void walk()
    {
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(m);
                jobs_cv.wait(lock, [this] { return !jobs.empty(); });
                job = std::move(jobs.front());
                jobs.pop_front();
                if (job.w->gone || job.w->full)
                    continue;
                if (job.self && subscribe(job.w, job.abs, job.rel, false, kFull) < 0)
                    continue;
            }
            DIR* d = ::opendir(job.abs.c_str());
            if (!d)
                continue;
            std::vector<PathStr> found;
            while (const dirent* e = ::readdir(d)) {
                const char* n = e->d_name;
                if (n[0] == '.' && (!n[1] || (n[1] == '.' && !n[2])))
                    continue;
                bool is_dir = e->d_type == DT_DIR;
                if (e->d_type == DT_UNKNOWN) {
                    struct stat st;
                    is_dir = ::fstatat(dirfd(d), n, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode);
                }
                if (is_dir)
                    found.push_back(n);
            }
            ::closedir(d);
            if (found.empty() || job.w->gone)
                continue;
            std::lock_guard<std::mutex> lock(m);
            const PathStr               base = job.abs == "/" ? job.abs : job.abs + "/";
            for (const PathStr& n : found)
                jobs.push_back({ job.w, base + n, job.rel.empty() ? n : job.rel + "/" + n, true });
        }
    }

    // Under m.
    void queue_walk(const std::shared_ptr<Watch>& w, const PathStr& rel, bool self)
    {
        const PathStr base = w->dir == "/" ? w->dir : w->dir + "/";
        jobs.push_back({ w, rel.empty() ? w->dir : base + rel, rel, self });
        jobs_cv.notify_one();
    }

    // What the kernel says, each change to the watches it is for; and what
    // has waited long enough handed over.
    void run()
    {
        std::vector<char> buffer(64 * 1024);
        for (;;) {
            // Until the next batch is due.
            int wait = -1;
            {
                std::lock_guard<std::mutex> lock(m);
                const auto                  now = clock::now();
                for (const auto& w : all)
                    if (w->waiting) {
                        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(w->due() - now).count();
                        const int  ms   = left < 0 ? 0 : (int)left + 1;
                        if (wait < 0 || ms < wait)
                            wait = ms;
                    }
            }
            pollfd pfd = { ino, POLLIN, 0 };
            ::poll(&pfd, 1, wait);
            std::vector<std::shared_ptr<Watch>> ended;   // their folders went: said outside the lock
            if (pfd.revents & POLLIN) {
                const ssize_t got = ::read(ino, buffer.data(), buffer.size());
                if (got > 0) {
                    std::lock_guard<std::mutex> lock(m);
                    for (ssize_t at = 0; at + (ssize_t)sizeof(inotify_event) <= got;) {
                        const inotify_event* ev = (const inotify_event*)(buffer.data() + at);
                        at += (ssize_t)sizeof(inotify_event) + ev->len;
                        take(*ev, ended);
                    }
                }
            }
            for (const auto& w : ended)
                w->fail(os::err::not_found);
            // What is due.
            std::vector<std::shared_ptr<Watch>> due;
            {
                std::lock_guard<std::mutex> lock(m);
                const auto                  now = clock::now();
                for (const auto& w : all)
                    if (w->waiting && w->due() <= now)
                        due.push_back(w);
            }
            for (const auto& w : due)
                w->flush();
        }
    }

    // Under m. One event.
    void take(const inotify_event& ev, std::vector<std::shared_ptr<Watch>>& ended)
    {
        if (ev.mask & IN_Q_OVERFLOW) {
            // Changes were lost: every folder is read again, and the folders
            // under a watch walked again (one that came unheard is followed).
            for (const auto& w : all) {
                if (w->gone)
                    continue;
                w->overflow = true;
                w->touch();
                if (w->subtree)
                    queue_walk(w, PathStr(), false);
            }
            return;
        }
        const auto it = subs.find(ev.wd);
        if (it == subs.end())
            return;
        if (ev.mask & IN_IGNORED) {
            // The kernel's watch is no more (its folder removed, its volume let go).
            std::vector<Sub> list;
            list.swap(it->second);
            subs.erase(it);
            for (const Sub& s : list) {
                if (s.above) {
                    for (size_t i = 0; i < s.w->above.size(); ++i)
                        if (s.w->above[i] == ev.wd) {
                            s.w->above.erase(s.w->above.begin() + (ptrdiff_t)i);
                            break;
                        }
                    continue;
                }
                s.w->wds.erase(s.rel);
                if (s.rel.empty())
                    ended.push_back(s.w);
                else
                    --followed;
            }
            return;
        }
        const bool    is_dir = (ev.mask & IN_ISDIR) != 0;
        const PathStr leaf   = ev.len ? PathStr(ev.name) : PathStr();
        // (drop_under() and subscribe() change the list: a copy is gone through.)
        const std::vector<Sub> list = it->second;
        for (const Sub& s : list) {
            Watch& w = *s.w;
            if (w.gone)
                continue;
            if (ev.mask & (IN_MOVE_SELF | IN_DELETE_SELF | IN_UNMOUNT)) {
                // Its own folder or one above it: where it is now is asked
                // when it hands over. (One under it: told by the folder it is in.)
                if (s.above || s.rel.empty()) {
                    w.ask_where = true;
                    w.touch();
                }
                continue;
            }
            if (s.above || leaf.empty())
                continue;
            const bool came = (ev.mask & (IN_CREATE | IN_MOVED_TO)) != 0;
            const bool went = (ev.mask & (IN_DELETE | IN_MOVED_FROM)) != 0;
            if (w.folders_only && !came && !went)
                continue;
            const PathStr path = s.rel.empty() ? leaf : s.rel + "/" + leaf;
            w.take_one(came, came || went, path);
            w.touch();
            if (w.subtree && is_dir) {
                if (went)
                    drop_under(s.w, path);
                else if (came)
                    queue_walk(s.w, path, true);
            }
        }
    }
};

Pool& pool()
{
    static Pool* const p = new Pool;
    return *p;
}

} // namespace

Handle start(const PathStr& dir_in, bool subtree, Sink sink, bool paths, bool folders_only, int)
{
    const PathStr dir = trimmed(dir_in);
    if (dir.empty() || dir[0] != '/')
        return nullptr;
    struct stat st;
    if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
        return nullptr;
    auto w          = std::make_shared<Watch>();
    w->dir          = dir;
    w->subtree      = subtree;
    w->paths        = paths;
    w->folders_only = folders_only;
    w->sink         = std::move(sink);
    w->dev          = st.st_dev;
    w->ino          = st.st_ino;
    // A window's folder: where it goes when it is renamed (the tree hears
    // that from the folder it is in).
    if (!folders_only && stays(st.st_dev))
        w->fd = ::open(dir.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC);
    Pool&                       p = pool();
    std::lock_guard<std::mutex> lock(p.m);
    if (!p.begin())
        return nullptr;
    if (p.subscribe(w, dir, PathStr(), false, folders_only ? kFolders : kFull) < 0)
        return nullptr;
    if (!folders_only)
        for (size_t cut = dir.find_last_of('/'); cut != PathStr::npos && cut > 0; cut = dir.find_last_of('/', cut - 1))
            p.subscribe(w, dir.substr(0, cut), PathStr(), true, kAbove);
    p.all.push_back(w);
    if (subtree)
        p.queue_walk(w, PathStr(), false);
    return w;
}

void stop(Handle& h)
{
    if (!h)
        return;
    {
        std::lock_guard<std::mutex> lock(h->m);
        h->stopped = true;
        h->gone    = true;
    }
    pool().remove(h);
    h.reset();
}

// ---- holds ---------------------------------------------------------------------------
// Nothing is let go of (see above): a hold only carries where a folder went.

struct HoldState
{
};

Hold hold_off(const std::vector<PathStr>&)
{
    Hold h;
    h.s_ = std::make_shared<HoldState>();
    return h;
}

Hold hold_drive(Char) { return Hold(); }

void Hold::moved(const PathStr& from_in, const PathStr& to_in)
{
    if (!s_)
        return;
    const PathStr from = trimmed(from_in), to = trimmed(to_in);
    std::vector<std::shared_ptr<Watch>> under;
    {
        Pool&                       p = pool();
        std::lock_guard<std::mutex> lock(p.m);
        for (const auto& w : p.all)
            if (!w->gone && !w->folders_only && from != "/" && at_or_under(w->dir, from))
                under.push_back(w);
    }
    for (const auto& w : under)
        w->fail(os::err::not_found, to + w->dir.substr(from.size()));
}

void Hold::release() { s_.reset(); }

// (A folder open for reading keeps nothing above it from being renamed here.)
Reading::Reading(const PathStr& dir) : dir_(dir), ok_(true) {}
Reading::~Reading() = default;

} // namespace watch
} // namespace fx

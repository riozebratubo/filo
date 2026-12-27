# The edit that gave src/linux/watch_linux.cpp its fallback for the folders
# inotify has no room for (they are looked at every few seconds instead).
# Kept as the edit's record; it was run once, from the repository's top.
import io

P = 'src/linux/watch_linux.cpp'
s = io.open(P, encoding='utf-8', newline='').read()
assert '\r\n' in s


def rep(a, b, count=1):
    global s
    a = a.replace('\n', '\r\n')
    b = b.replace('\n', '\r\n')
    assert s.count(a) == count, (s.count(a), a[:70])
    s = s.replace(a, b)


# ---- the header's words
rep('''//    up as folders come and go. Up to kMostFolders of them a watch (and half
//    of what the system allows this user in all); past that the folders
//    nearest the top are followed and the rest are not (F5 reads again).
//    fanotify hears a whole volume, but only for root.
''', '''//    up as folders come and go. Up to kMostFolders of them a watch (and half
//    of what the system allows this user in all); past that the folders
//    nearest the top are followed by the kernel and the rest are looked at
//    instead (Pool::sweep()): each one's own date, every few seconds. A
//    folder's date moves when a name in it comes, goes or is renamed, so that
//    much is heard late but heard -- told as "something changed in this
//    folder" (its sizes are added up again, a search of the subfolders is run
//    again), not name by name. What is NOT heard there: a file written in
//    place (its folder's date stays), until something else changes beside it
//    or F5. fanotify hears a whole volume, but only for root.
''')

rep('''#include <sys/inotify.h>
''', '''#include <sys/eventfd.h>
#include <sys/inotify.h>
''')
rep('''#include <atomic>
''', '''#include <algorithm>
#include <atomic>
''')

rep('''// The folders one watch of everything under a folder follows, at most.
const size_t kMostFolders = 16384;
''', '''// The folders one watch of everything under a folder follows, at most.
const size_t kMostFolders = 16384;

// ...and the folders past those it looks at instead (their dates), at most:
// beyond it the rest is not followed at all (a line in the log).
const size_t kMostPolled = 262144;

// The folders looked at are gone through again this long after the last time
// at the soonest, and at the latest; between the two, twenty times what the
// last time took (a twentieth of one processor at most).
const int kSweepLeastMs = 5000;
const int kSweepMostMs  = 60000;
''')

# ---- the Watch: what it looks at, and a change found there
rep('''    bool                             full = false;   // no more folders are followed (kMostFolders, or the system's limit)
''', '''    bool                             full = false;   // no more folders are followed (kMostFolders, or the system's limit)

    // The folders looked at instead (see the top), by their path under the
    // watch's own, each with its date as last seen. Under pm: the walk puts
    // them in, the sweep reads and keeps them.
    struct Stamp
    {
        int64_t sec = 0, nsec = 0;
        bool    operator!=(const Stamp& o) const { return sec != o.sec || nsec != o.nsec; }
    };
    std::mutex                         pm;
    std::unordered_map<PathStr, Stamp> polled;
    bool                               blind = false;   // under pm: past kMostPolled, said once
''')

rep('''    void deliver(const std::shared_ptr<Batch>& b)
''', '''    // Something came, went or was renamed in the folder `rel` (one looked
    // at, not listened to: which name is not known). Its sizes, and those of
    // the folders above it, are no longer right; a search has to be run again.
    void take_looked(const PathStr& rel)
    {
        const size_t cut = rel.find('/');
        deep.insert(cut == PathStr::npos ? rel : rel.substr(0, cut));
        size_t end = 0;
        for (int parts = 0; end < rel.size() && parts < 3; ++parts) {
            const size_t next = rel.find('/', end + 1);
            end               = next == PathStr::npos ? rel.size() : next;
        }
        closeby[rel.substr(0, end)] = true;   // (what is kept under it is not right either)
        if (paths)
            deep_over = true;
    }

    void deliver(const std::shared_ptr<Batch>& b)
''')

# ---- the Pool
rep('''        PathStr                abs, rel;
        bool                   self = false;   // the folder itself is still to be followed
    };
''', '''        PathStr                abs, rel;
        bool                   self = false;   // the folder itself is still to be followed
        bool                   look = false;   // ...by looking at it (there is no room to listen)
    };
    // A folder looked at whose date moved: for the run() thread to take.
    struct Looked
    {
        std::shared_ptr<Watch> w;
        PathStr                rel;
    };
''')

rep('''    size_t                                     limit    = 4096;
    bool                                       started  = false;
''', '''    size_t                                     limit    = 4096;
    bool                                       started  = false;
    int                                        wake     = -1;      // an eventfd: run() has `looked` to take
    std::vector<Looked>                        looked;
    bool                                       sweeping = false;   // the sweep's thread runs
''')

rep('''        std::thread([this] { run(); }).detach();
        std::thread([this] { walk(); }).detach();
''', '''        wake = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        std::thread([this] { run(); }).detach();
        std::thread([this] { walk(); }).detach();
''')

# the walk: a folder there is no room to listen to is looked at
rep('''                job = std::move(jobs.front());
                jobs.pop_front();
                if (job.w->gone || job.w->full)
                    continue;
                if (job.self && subscribe(job.w, job.abs, job.rel, false, kFull) < 0)
                    continue;
            }
            DIR* d = ::opendir(job.abs.c_str());
            if (!d)
                continue;
''', '''                job = std::move(jobs.front());
                jobs.pop_front();
                if (job.w->gone)
                    continue;
                // No room to listen (any more): this folder, and with it all
                // under it, is looked at. (One that could not be followed
                // for another reason is not there, or not the user's to read:
                // looking finds that out too.)
                if (job.w->full) {
                    // (One listened to already is only gone into: a walk begun again after changes were lost.)
                    job.look = !(job.self && job.w->wds.count(job.rel));
                    if (!job.look)
                        job.self = false;
                } else if (job.self && subscribe(job.w, job.abs, job.rel, false, kFull) < 0) {
                    if (!job.w->full)
                        continue;
                    job.look = true;
                }
                if (job.look && wake >= 0 && !sweeping) {
                    sweeping = true;
                    std::thread([this] { sweep(); }).detach();
                }
            }
            if (job.look && job.self && !job.rel.empty()) {
                // Its date first, then its names: one made between the two moves the date again.
                struct stat st;
                if (::lstat(job.abs.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
                    continue;
                std::lock_guard<std::mutex> lock(job.w->pm);
                if (!job.w->polled.count(job.rel) && job.w->polled.size() >= kMostPolled) {
                    if (!job.w->blind)
                        dil::log_info("filo", "watch: %s: %zu folders looked at beside those followed; the rest are not",
                                      job.w->dir.c_str(), job.w->polled.size());
                    job.w->blind = true;
                    continue;
                }
                job.w->polled[job.rel] = { (int64_t)st.st_mtim.tv_sec, (int64_t)st.st_mtim.tv_nsec };
            }
            DIR* d = ::opendir(job.abs.c_str());
            if (!d)
                continue;
''')

rep('''            std::lock_guard<std::mutex> lock(m);
            const PathStr               base = job.abs == "/" ? job.abs : job.abs + "/";
            for (const PathStr& n : found)
                jobs.push_back({ job.w, base + n, job.rel.empty() ? n : job.rel + "/" + n, true });
        }
    }
''', '''            // (A folder looked at and read again because its date moved: the
            // folders in it that are known already are not gone into again.)
            if (job.look) {
                std::lock_guard<std::mutex> lock(job.w->pm);
                size_t                      kept = 0;
                for (PathStr& n : found)
                    if (!job.w->polled.count(job.rel.empty() ? n : job.rel + "/" + n))
                        found[kept++] = std::move(n);
                found.resize(kept);
            }
            std::lock_guard<std::mutex> lock(m);
            const PathStr               base = job.abs == "/" ? job.abs : job.abs + "/";
            for (const PathStr& n : found)
                jobs.push_back({ job.w, base + n, job.rel.empty() ? n : job.rel + "/" + n, true, job.look });
        }
    }

    // The folders looked at, gone through: each one's date against the one
    // last seen. One whose date moved is told to its watch (through run(),
    // whose thread the gathering is) and read again for folders that came;
    // one that is no longer there is let go of (the folder it was in says so
    // by its own date, or was listened to).
    void sweep()
    {
        int wait = kSweepLeastMs;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(wait));
            std::vector<std::shared_ptr<Watch>> watches;
            {
                std::lock_guard<std::mutex> lock(m);
                for (const auto& w : all)
                    if (w->subtree && !w->gone)
                        watches.push_back(w);
            }
            const auto t0 = clock::now();
            for (const auto& w : watches) {
                std::vector<std::pair<PathStr, Watch::Stamp>> items;
                {
                    std::lock_guard<std::mutex> lock(w->pm);
                    items.assign(w->polled.begin(), w->polled.end());
                }
                if (items.empty())
                    continue;
                const PathStr base = w->dir == "/" ? w->dir : w->dir + "/";
                std::vector<std::pair<PathStr, Watch::Stamp>> moved;
                std::vector<PathStr>                          lost;
                for (const auto& it : items) {
                    if (w->gone)
                        break;
                    struct stat st;
                    if (::lstat((base + it.first).c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                        lost.push_back(it.first);
                        continue;
                    }
                    const Watch::Stamp now = { (int64_t)st.st_mtim.tv_sec, (int64_t)st.st_mtim.tv_nsec };
                    if (now != it.second)
                        moved.push_back({ it.first, now });
                }
                if (w->gone || (moved.empty() && lost.empty()))
                    continue;
                {
                    std::lock_guard<std::mutex> lock(w->pm);
                    for (const PathStr& rel : lost)
                        w->polled.erase(rel);
                    for (const auto& it : moved)
                        w->polled[it.first] = it.second;
                }
                if (moved.empty())
                    continue;
                {
                    std::lock_guard<std::mutex> lock(m);
                    for (const auto& it : moved) {
                        looked.push_back({ w, it.first });
                        jobs.push_back({ w, base + it.first, it.first, false, true });
                    }
                    jobs_cv.notify_one();
                }
                const uint64_t one = 1;
                (void)!::write(wake, &one, sizeof one);
            }
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - t0).count();
            wait            = (int)std::min<long long>(kSweepMostMs, std::max<long long>(kSweepLeastMs, (long long)took * 20));
        }
    }
''')

# run(): the eventfd beside inotify's descriptor
rep('''            pollfd pfd = { ino, POLLIN, 0 };
            ::poll(&pfd, 1, wait);
            std::vector<std::shared_ptr<Watch>> ended;   // their folders went: said outside the lock
            if (pfd.revents & POLLIN) {
''', '''            pollfd pfds[2] = { { ino, POLLIN, 0 }, { wake, POLLIN, 0 } };
            ::poll(pfds, wake >= 0 ? 2 : 1, wait);
            const pollfd& pfd = pfds[0];
            if (pfds[1].revents & POLLIN) {
                // What the sweep found: gathered as a change heard is.
                uint64_t n = 0;
                (void)!::read(wake, &n, sizeof n);
                std::lock_guard<std::mutex> lock(m);
                for (const Looked& l : looked)
                    if (!l.w->gone) {
                        l.w->take_looked(l.rel);
                        l.w->touch();
                    }
                looked.clear();
            }
            std::vector<std::shared_ptr<Watch>> ended;   // their folders went: said outside the lock
            if (pfd.revents & POLLIN) {
''')

io.open(P, 'w', encoding='utf-8', newline='').write(s)
print('ok')

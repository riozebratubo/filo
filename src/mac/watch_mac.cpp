// Watching a folder for changes on macOS (src/watch.h), by FSEvents with
// file-level events: a stream for each watch, all on one queue, the changes
// gathered for a moment and handed over as one batch, each name looked up
// before it goes -- what src/win/watch.cpp and src/linux/watch_linux.cpp do,
// with this system's own means.
//
// What is different here, and why:
//
//  - A stream hears everything under its folder, however deep, in one: a
//    watch of everything under a folder (`subtree`: folder sizes, a search of
//    the subfolders) needs no walk and has no limit of folders. A watch of
//    the folder alone hears the same and passes over what is deeper.
//
//  - What the system says of a path is every kind of change it has seen there
//    lately, in one: whether a name is there now is asked when the batch is
//    put together, as on the other systems, and is what the batch says.
//
//  - A watch keeps nothing above its folder from being renamed, moved or
//    removed, and no volume from being let go: the holds (hold_off,
//    hold_drive) and Reading have nothing to do. Hold::moved() still says
//    where Filo's own move took a folder.
//
//  - A folder renamed or moved -- its own name or one above it -- is told by
//    the stream ("the root changed"); where it went is read from a handle kept
//    on it, of a kind that keeps no volume from being let go.
//
//  - How a folder is followed (`mode`) is Windows' choice: not asked here.
//
// (The gathering and the batch are src/linux/watch_linux.cpp's, written again:
// to be one file for both once both are built side by side.)
#include "src/watch.h"
#include "src/work.h"

#include "src/posix/os_posix.h"

#include "dil/runtime/dil_log.h"

#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>

#include <fcntl.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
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

// The streams this process keeps at once, at most (the system serves a
// program a few hundred): a watch past that is not started.
const size_t kMostStreams = 384;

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

// Every watch's stream is served, and every batch put together, on this one
// queue: a watch's own state needs no lock.
dispatch_queue_t queue()
{
    static const dispatch_queue_t q = dispatch_queue_create("filo.watch", DISPATCH_QUEUE_SERIAL);
    return q;
}

} // namespace

class Watch
{
public:
    PathStr dir;                    // trimmed, as it was given
    PathStr real;                   // ...and as the system spells it (links above it followed): how changes are named
    bool    subtree      = false;
    bool    paths        = false;
    bool    folders_only = false;
    Sink    sink;
    std::mutex        m;            // held while the sink runs, and by stop()
    bool              stopped = false;   // under m
    std::atomic<bool> gone{ false };     // stopped or ended: nothing more is gathered or handed over

    // The folder itself: what it was when the watch began, and a handle to
    // ask where it is by.
    dev_t dev = 0;
    ino_t ino = 0;
    int   fd  = -1;

    FSEventStreamRef stream = nullptr;   // the queue's, and stop()'s through it

    // The queue's: what changed since the last batch.
    std::unordered_set<PathStr>       names;
    std::unordered_set<PathStr>       deep;
    std::unordered_map<PathStr, bool> closeby;      // cut to three folders -> came, went or renamed
    std::unordered_set<PathStr>       deep_paths;
    std::unordered_set<PathStr>       came;
    bool              deep_over = false;
    bool              overflow  = false;
    bool              relist    = false;
    bool              ask_where = false;   // its folder, or one above it, was renamed or removed
    bool              waiting   = false;
    bool              timed     = false;   // a look at what is due is on its way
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

    // Whether the item found at `path` has its name spelled another way on
    // the disk. The usual volume here finds a name whatever its case, and the
    // system says both names of a rename: "a.txt" renamed "A.txt" was found
    // under both, and the old row stayed beside the new one. (What
    // src/linux/watch_linux.cpp's spelled_so() is for, asked of the item itself.)
    static bool respelled(const PathStr& path)
    {
        PathStr said;
        if (!os::spelled_name(path, said))
            return false;   // (not there: the look that follows says so)
        const size_t cut = path.find_last_of('/');
        return path.compare(cut == PathStr::npos ? 0 : cut + 1, PathStr::npos, said) != 0;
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
            char now[MAXPATHLEN];
            if (::fcntl(fd, F_GETPATH, now) == 0)
                to = now;
            if (to.empty() || to[0] != '/' || ::stat(to.c_str(), &st) != 0 || st.st_dev != dev || st.st_ino != ino)
                to.clear();
            // (One put in a trash is gone, to the window that showed it.)
            if (to.find("/.Trash/") != PathStr::npos || to.find("/.Trashes/") != PathStr::npos)
                to.clear();
        }
        dil::log_info("filo", "watch: %s is %s now", dir.c_str(), to.empty() ? "gone" : to.c_str());
        fail(os::err::not_found, to);
        return false;
    }

    // What is waiting, looked up and handed over. The queue's.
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
                if (respelled(base + name))
                    b->gone.push_back(name);
                else if (listing_append(b->present, base + name)) {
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
                if (respelled(base + rel) || !listing_append(b->deep_present, base + rel)) {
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

std::mutex                          g_all_m;
std::vector<std::shared_ptr<Watch>> g_all;

// A watch kept alive for something handed to the queue.
struct Ref
{
    std::shared_ptr<Watch> w;
};

// On the queue: what has waited long enough is handed over; what has not is
// looked at again when it has.
void look(void* ctx)
{
    Ref* const ref = static_cast<Ref*>(ctx);
    Watch&     w   = *ref->w;
    w.timed        = false;
    if (w.gone || !w.waiting) {
        delete ref;
        return;
    }
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(w.due() - clock::now()).count();
    if (left <= 0) {
        w.flush();
        delete ref;
        return;
    }
    w.timed = true;
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(left + 1) * (int64_t)NSEC_PER_MSEC), queue(), ref, &look);
}

// On the queue. Something is waiting: looked at when it is due.
void time(const std::shared_ptr<Watch>& w)
{
    if (w->timed || !w->waiting)
        return;
    w->timed = true;
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(kQuietMs + 1) * (int64_t)NSEC_PER_MSEC), queue(), new Ref{ w },
                     &look);
}

// `path` as the system named it, under the watch's folder: "" for the folder
// itself, false for one that is not in it.
bool under(const Watch& w, const char* path, PathStr& rel)
{
    for (const PathStr* base : { &w.real, &w.dir }) {
        const size_t n = base->size();
        if (strncmp(path, base->c_str(), n) != 0)
            continue;
        if (*base == "/") {
            rel = path + 1;
            return true;
        }
        if (path[n] == 0) {
            rel.clear();
            return true;
        }
        if (path[n] == '/') {
            rel = path + n + 1;
            return true;
        }
    }
    return false;
}

// What the system says changed. The queue's.
void said(ConstFSEventStreamRef, void* info, size_t count, void* event_paths, const FSEventStreamEventFlags flags[],
          const FSEventStreamEventId[])
{
    const std::shared_ptr<Watch>& wp = static_cast<Ref*>(info)->w;
    Watch&                        w  = *wp;
    if (w.gone)
        return;
    const char* const* const paths = static_cast<const char* const*>(event_paths);
    PathStr                  rel;
    for (size_t i = 0; i < count; ++i) {
        const FSEventStreamEventFlags f = flags[i];
        if (f & kFSEventStreamEventFlagRootChanged) {
            // The folder itself or one above it: where it is now is asked when it hands over.
            w.ask_where = true;
            w.touch();
            continue;
        }
        if (f & (kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagUserDropped | kFSEventStreamEventFlagKernelDropped)) {
            // Changes were lost: the folder is read again.
            w.overflow = true;
            w.touch();
            continue;
        }
        if (f & (kFSEventStreamEventFlagHistoryDone | kFSEventStreamEventFlagEventIdsWrapped))
            continue;
        if (!under(w, paths[i], rel))
            continue;
        while (!rel.empty() && rel.back() == '/')
            rel.pop_back();
        if (rel.empty()) {
            // The folder itself: gone or renamed is asked about; anything else is its own business.
            if (f & (kFSEventStreamEventFlagItemRemoved | kFSEventStreamEventFlagItemRenamed | kFSEventStreamEventFlagUnmount)) {
                w.ask_where = true;
                w.touch();
            }
            continue;
        }
        if (!w.subtree && rel.find('/') != PathStr::npos)
            continue;   // deeper than this watch looks
        const bool came = (f & (kFSEventStreamEventFlagItemCreated | kFSEventStreamEventFlagItemRenamed)) != 0;
        const bool went = (f & (kFSEventStreamEventFlagItemRemoved | kFSEventStreamEventFlagItemRenamed)) != 0;
        if (w.folders_only && (!(f & kFSEventStreamEventFlagItemIsDir) || (!came && !went)))
            continue;
        w.take_one(came, came || went, rel);
        w.touch();
    }
    time(wp);
}

// On the queue: the stream ended and let go of.
void end_stream(void* ctx)
{
    Ref* const ref = static_cast<Ref*>(ctx);
    Watch&     w   = *ref->w;
    if (w.stream) {
        FSEventStreamStop(w.stream);
        FSEventStreamInvalidate(w.stream);
        FSEventStreamRelease(w.stream);   // (lets go of the stream's own Ref: release_ref)
        w.stream = nullptr;
    }
}

const void* retain_ref(const void* info) { return info; }
void        release_ref(const void* info) { delete static_cast<const Ref*>(info); }

} // namespace

Handle start(const PathStr& dir_in, bool subtree, Sink sink, bool paths, bool folders_only, int)
{
    const PathStr dir = trimmed(dir_in);
    if (dir.empty() || dir[0] != '/')
        return nullptr;
    struct stat st;
    if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
        return nullptr;
    {
        std::lock_guard<std::mutex> lock(g_all_m);
        if (g_all.size() >= kMostStreams) {
            dil::log_info("filo", "watch: %s: %zu folders followed, this one is not", dir.c_str(), g_all.size());
            return nullptr;
        }
    }
    auto w          = std::make_shared<Watch>();
    w->dir          = dir;
    w->subtree      = subtree;
    w->paths        = paths;
    w->folders_only = folders_only;
    w->sink         = std::move(sink);
    w->dev          = st.st_dev;
    w->ino          = st.st_ino;
    char whole[PATH_MAX];
    w->real = ::realpath(dir.c_str(), whole) ? PathStr(whole) : dir;
    // A window's folder: where it goes when it is renamed (the tree hears
    // that from the folder it is in).
    // Opened off this thread, and off the queue: for one of the user's own
    // folders (Documents, Desktop...) the system may ask first, and the open
    // waits for the answer -- a window would not come until then.
    if (!folders_only)
        work::run("watch_mac: start", [weak = std::weak_ptr<Watch>(w), dir] {
            struct Opened
            {
                std::weak_ptr<Watch> w;
                int                  fd;
            };
            dispatch_async_f(queue(), new Opened{ weak, ::open(dir.c_str(), O_EVTONLY | O_CLOEXEC) }, [](void* ctx) {
                Opened* const o    = static_cast<Opened*>(ctx);
                const auto    w    = o->w.lock();
                bool          took = false;
                if (w && o->fd >= 0) {
                    std::lock_guard<std::mutex> lock(w->m);
                    if (!w->stopped && w->fd < 0) {
                        w->fd = o->fd;
                        took  = true;
                    }
                }
                if (!took && o->fd >= 0)
                    ::close(o->fd);
                delete o;
            });
        });

    CFStringRef path = CFStringCreateWithFileSystemRepresentation(kCFAllocatorDefault, dir.c_str());
    if (!path)
        return nullptr;
    CFArrayRef           list = CFArrayCreate(kCFAllocatorDefault, (const void**)&path, 1, &kCFTypeArrayCallBacks);
    FSEventStreamContext ctx  = { 0, new Ref{ w }, &retain_ref, &release_ref, nullptr };
    w->stream                 = FSEventStreamCreate(kCFAllocatorDefault, &said, &ctx, list, kFSEventStreamEventIdSinceNow, 0.1,
                                                    kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagNoDefer |
                                                        kFSEventStreamCreateFlagWatchRoot);
    CFRelease(list);
    CFRelease(path);
    if (!w->stream) {
        delete static_cast<Ref*>(ctx.info);
        return nullptr;
    }
    FSEventStreamSetDispatchQueue(w->stream, queue());
    if (!FSEventStreamStart(w->stream)) {
        dil::log_info("filo", "watch: %s could not be followed", dir.c_str());
        FSEventStreamInvalidate(w->stream);
        FSEventStreamRelease(w->stream);
        w->stream = nullptr;
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(g_all_m);
    g_all.push_back(w);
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
    {
        std::lock_guard<std::mutex> lock(g_all_m);
        for (size_t i = 0; i < g_all.size(); ++i)
            if (g_all[i] == h) {
                g_all.erase(g_all.begin() + (ptrdiff_t)i);
                break;
            }
    }
    // Its stream ended on the queue, behind whatever the queue is at: nothing
    // of this watch runs once this returns.
    Ref ref{ h };
    dispatch_sync_f(queue(), &ref, &end_stream);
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
        std::lock_guard<std::mutex> lock(g_all_m);
        for (const auto& w : g_all)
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

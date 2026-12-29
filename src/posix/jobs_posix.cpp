// The system's half of the jobs (src/jobs_impl.h) on Linux and macOS. There
// is no engine of the system's to hand anything to: what Filo's own fast
// engine (src/fastops.cpp) leaves -- an item it could not read or write, a
// folder it could not make, an original it could not take away -- is done
// here, one item at a time, and what fails is asked about (src/posix/
// ask_posix.h): again, as the administrator, without it, or not at all.
// Dates, mode, owner and group are changed here too (the properties editor).
#include "src/jobs.h"
#include "src/jobs_impl.h"

#include "src/posix/ask_posix.h"
#include "src/posix/bin_posix.h"
#include "src/posix/fileops_posix.h"
#include "src/posix/os_posix.h"

#include <cerrno>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include <dirent.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <libproc.h>
#endif

namespace fx {
namespace jobs {

// Whether process `pid` is a Filo (one whose files are not to be cleared away).
// By the program's own name, as on Windows: any process at all that had the
// number counted -- the numbers are given out again -- and a Filo that had
// ended long ago kept its files for as long as some other program ran.
bool filo_alive(unsigned long pid)
{
    if (pid == 0 || pid == os::pid())
        return false;   // this process just started: an entry of its own number is an old one
    if (::kill((pid_t)pid, 0) != 0)
        return false;   // none, or another user's (never this user's Filo)
    auto leaf = [](PathStr p) {
        // (A program replaced while it runs -- an update -- is its old path and " (deleted)".)
        const char   gone[] = " (deleted)";
        const size_t n      = sizeof gone - 1;
        if (p.size() > n && p.compare(p.size() - n, n, gone) == 0)
            p.erase(p.size() - n);
        return p.substr(p.find_last_of('/') + 1);
    };
    PathStr its;
#ifdef __linux__
    char          buf[4096];
    const ssize_t n = ::readlink(("/proc/" + std::to_string(pid) + "/exe").c_str(), buf, sizeof buf);
    if (n > 0 && n < (ssize_t)sizeof buf)
        its.assign(buf, (size_t)n);
#elif defined(__APPLE__)
    char      buf[PROC_PIDPATHINFO_MAXSIZE];
    const int n = ::proc_pidpath((int)pid, buf, sizeof buf);
    if (n > 0)
        its.assign(buf, (size_t)n);
#endif
    const PathStr own = os::exe_path();
    // (Not to be told: taken for one, as before -- its files are kept.)
    return its.empty() || own.empty() || leaf(its) == leaf(own);
}

namespace impl {

namespace {

// The job this thread runs, and who asks about its failures: one for the
// whole job, so the helper that runs as root is asked for once, and "skip all
// that fail" holds to the job's end.
thread_local Job*                        t_job = nullptr;
thread_local std::unique_ptr<pask::Doer> t_doer;

pask::Doer& doer_of(Job& j)
{
    if (!t_doer || t_job != &j) {
        t_job = &j;
        t_doer.reset(new pask::Doer(j.title, true, &j.cancel));
    }
    return *t_doer;
}

PathStr leaf_of(const PathStr& p)
{
    size_t end = p.size();
    while (end > 1 && p[end - 1] == '/')
        --end;
    const size_t cut = p.find_last_of('/', end ? end - 1 : 0);
    return cut == PathStr::npos || end <= 1 ? p.substr(0, end) : p.substr(cut + 1, end - cut - 1);
}

PathStr parent_of(const PathStr& p)
{
    const size_t cut = p.find_last_of('/');
    return cut == PathStr::npos ? PathStr() : cut == 0 ? PathStr("/") : p.substr(0, cut);
}

bool lstat_of(const PathStr& p, struct stat& st) { return ::lstat(p.c_str(), &st) == 0; }

// One run of perform().
struct Run
{
    Job&        j;
    Kind        kind;
    uint32_t    flags;
    pask::Doer& doer;
    bool        stop = false;   // cancelled: nothing more is begun
    size_t      failed = 0;     // items passed over

    using R = pask::Doer::Result;

    bool took(R r)
    {
        if (r == pask::Doer::Cancelled) {
            stop     = true;
            j.cancel = true;
        } else if (r == pask::Doer::Skipped)
            ++failed;
        return r == pask::Doer::Ok;
    }

    bool go()
    {
        if (!stop && !gate(j))
            stop = true;
        return !stop;
    }

    // A folder's names. False when it could not be listed (asked about).
    bool names_of(const PathStr& dir, std::vector<PathStr>& out)
    {
        // (A folder closed to the user is listed by the helper, once they
        // have let it start: asked "as the administrator", it was started and
        // then answered the same refusal, since it listed nothing.)
        const R r = doer.run("Could not read the folder " + dir,
                             [&] {
                                 out.clear();
                                 DIR* d = ::opendir(dir.c_str());
                                 if (!d)
                                     return errno;
                                 errno = 0;
                                 while (const dirent* e = ::readdir(d)) {
                                     const char* n = e->d_name;
                                     if (n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0)))
                                         continue;
                                     out.emplace_back(n);
                                 }
                                 const int err = errno;
                                 ::closedir(d);
                                 return err;
                             },
                             [&](pfile::Elevated& root) { return root.list_dir(dir, out); });
        return took(r);
    }

    // What `path` is (`st`: its mode alone, where the helper had to say it:
    // an item in a folder the user may not look into). False: not known.
    bool what_is(const PathStr& path, struct stat& st, const std::string& text)
    {
        return took(doer.run(text, [&] { return lstat_of(path, st) ? 0 : errno; },
                             [&](pfile::Elevated& root) {
                                 uint32_t  mode = 0;
                                 const int e    = root.stat_item(path, mode);
                                 if (e == 0) {
                                     const struct stat none{};
                                     st         = none;
                                     st.st_mode = (mode_t)mode;
                                 }
                                 return e;
                             }));
    }

    bool remove_one(const PathStr& path)
    {
        return took(doer.run("Could not delete " + path, [&] { return pfile::remove_item(path); },
                             [&](pfile::Elevated& r) { return r.remove_item(path); }));
    }

    // An item and all that is in it, taken away. False when any of it stays.
    bool remove_tree(const PathStr& path)
    {
        if (!go())
            return false;
        struct stat st;
        if (!lstat_of(path, st)) {
            if (errno == ENOENT)
                return true;
            if (!what_is(path, st, "Could not delete " + path))
                return false;
        }
        bool all = true;
        if (S_ISDIR(st.st_mode)) {
            std::vector<PathStr> names;
            if (!names_of(path, names))
                return false;
            for (const PathStr& n : names) {
                all = remove_tree(path + "/" + n) && all;
                if (stop)
                    return false;
            }
        } else
            set_item(j, leaf_of(path));
        return all && remove_one(path);
    }

    // `src` to `dst`, with all that is in it. `top`: the leaf itself (what
    // is in its way is the leaf's question). False when any of it did not go.
    bool carry(const PathStr& src, PathStr& dst, bool top)
    {
        if (!go())
            return false;
        struct stat st;
        if (!lstat_of(src, st)) {
            if (top && errno == ENOENT) {
                j.gone.push_back(src);
                return false;
            }
            if (!what_is(src, st, "Could not read " + src))
                return false;
        }
        const bool  move = kind == Kind::Move;
        struct stat there;
        bool        taken = lstat_of(dst, there);
        // A name taken since the question was settled: kept beside it.
        if (top && taken && (flags & sys::kOpKeepBoth)) {
            const PathStr dir  = parent_of(dst);
            const PathStr name = leaf_of(dst);
            const size_t  dot  = S_ISDIR(st.st_mode) ? PathStr::npos : name.find_last_of('.');
            const PathStr stem = dot == PathStr::npos || dot == 0 ? name : name.substr(0, dot);
            const PathStr ext  = dot == PathStr::npos || dot == 0 ? PathStr() : name.substr(dot);
            for (int n = 2; n < 10000 && taken; ++n) {
                dst   = (dir == "/" ? dir : dir + "/") + stem + " (" + std::to_string(n) + ")" + ext;
                taken = lstat_of(dst, there);
            }
        }
        const bool into = taken && S_ISDIR(there.st_mode) && S_ISDIR(st.st_mode);   // a folder into the folder of its name
        // A move on one volume is a rename, whatever is in it.
        if (move && !into) {
            int       e = 0;
            const R   r = doer.run("Could not move " + src + " to " + parent_of(dst),
                                   [&] { return e = pfile::rename_item(src, dst, true), e == EXDEV ? 0 : e; },
                                   [&](pfile::Elevated& root) { return e = root.rename_item(src, dst, true), e == EXDEV ? 0 : e; });
            if (e != EXDEV)
                return took(r);
        }
        if (!S_ISDIR(st.st_mode)) {
            set_item(j, leaf_of(src));
            const unsigned f    = move ? pfile::kKeepOwner : 0u;
            const uint64_t base = j.done_bytes.load();
            auto step = [&](uint64_t at) {
                j.done_bytes = base + at;
                return gate(j) ? pfile::Next::Go : pfile::Next::Cancel;
            };
            if (!took(doer.run("Could not copy " + src + " to " + parent_of(dst),
                               [&] { return pfile::copy_item(src, dst, f, step); },
                               [&](pfile::Elevated& root) { return root.copy_item(src, dst, f, step); })))
                return false;
            return !move || remove_one(src);
        }
        bool made = false;
        if (!into) {
            if (!took(doer.run("Could not make the folder " + dst, [&] { return pfile::make_dir(dst); },
                               [&](pfile::Elevated& root) { return root.make_dir(dst); })))
                return false;
            made = true;
        }
        std::vector<PathStr> names;
        if (!names_of(src, names))
            return false;
        bool all = true;
        for (const PathStr& n : names) {
            PathStr to = dst + "/" + n;
            all        = carry(src + "/" + n, to, false) && all;
            if (stop)
                return false;
        }
        // What the folder itself has, once it is filled (its date written
        // would be now; a mode that lets nobody write could not be filled).
        // (No question for this: the folder is there, and filled.)
        if (made)
            (void)pfile::carry_meta(src, dst, move);
        return all && (!move || remove_one(src));
    }
};

} // namespace

PathStr error_text(long hr)
{
    // (sys::hr_of() below: a system error is carried as itself.)
    const PathStr words = os::error_words((uint32_t)hr & 0xFFFFu);
    if (!words.empty())
        return words;
    char buf[32];
    snprintf(buf, sizeof buf, "Error 0x%08lX", (unsigned long)hr & 0xFFFFFFFFul);
    return buf;
}

bool perform(Job& j, Kind kind, const std::vector<Leaf>& leaves, uint32_t flags, std::vector<journal::Pair>& pairs)
{
    if (kind != Kind::Recycle && kind != Kind::Restore && kind != Kind::Copy && kind != Kind::Move && kind != Kind::Delete) {
        j.error = "This cannot be done on this system";
        return false;
    }
    hold_folders(j);
    pask::Doer&  doer    = doer_of(j);
    const size_t skipped = doer.skipped();
    // (Out of the trash is a move: on its own volume a rename.)
    Run          run{ j, kind == Kind::Restore ? Kind::Move : kind, flags, doer };
    size_t       todo = 0, done = 0, missing = 0;
    bool         no_trash = false;
    for (const Leaf& l : leaves)
        todo += l.skip ? 0 : 1;
    j.work_total = todo;
    j.work_done  = 0;
    for (const Leaf& l : leaves) {
        if (l.skip)
            continue;
        if (!run.go())
            break;
        struct stat st;
        // A restore's item is where the trash keeps it (the journal's `pidl`:
        // here the entry's path); it goes back to dest_dir / name.
        const PathStr src = kind == Kind::Restore ? PathStr(l.pidl.begin(), l.pidl.end()) : l.src;
        if (!lstat_of(src, st) && errno == ENOENT) {
            ++missing;   // gone since it was selected, cut or copied: said at the end
            j.gone.push_back(kind == Kind::Restore ? join(l.dest_dir, l.name) : l.src);
            j.work_done = ++done;
            continue;
        }
        set_item(j, kind == Kind::Restore ? l.name : leaf_of(l.src));
        if (kind == Kind::Recycle) {
            // Into its volume's trash: a rename there (by the helper where the
            // folder it is in is not the user's to change). A volume with none says so.
            // (Tried once before anything is asked, so the question can say
            // what is wrong where the words for the error would not.)
            PathStr     entry;
            int         why   = bin::put(l.src, entry);
            bool        first = true;
            const auto  r     = doer.run("Could not move " + l.src + " to the trash" +
                                             (why == ENOTSUP ? ": its volume has none, and none could be made there" : ""),
                                         [&] {
                                             if (!first)
                                                 why = bin::put(l.src, entry);
                                             first = false;
                                             return why;
                                         },
                                        [&](pfile::Elevated& root) {
                                            return why = bin::put(l.src, entry, [&](const PathStr& a, const PathStr& b) {
                                                return root.rename_item(a, b, false);
                                            });
                                        });
            if (run.took(r)) {
                journal::Pair p;
                p.from = l.src;
                p.pidl.assign(entry.begin(), entry.end());   // where it is in the trash
                pairs.push_back(std::move(p));
            } else if (why == ENOTSUP)
                no_trash = true;
        } else if (kind == Kind::Delete) {
            if (run.remove_tree(l.src))
                j.undid.push_back(l.src);   // (for good: an undo's own delete is undone all the same)
        } else {
            // The folder it goes into, made when it is missing (an undo's goes back into one).
            struct stat dir;
            if (!lstat_of(l.dest_dir, dir)) {
                std::vector<PathStr> up;
                for (PathStr at = l.dest_dir; at.size() > 1 && !lstat_of(at, dir); at = parent_of(at))
                    up.push_back(at);
                bool ok = true;
                for (size_t i = up.size(); ok && i-- > 0;)
                    ok = run.took(doer.run("Could not make the folder " + up[i], [&] { return pfile::make_dir(up[i]); },
                                           [&](pfile::Elevated& root) { return root.make_dir(up[i]); }));
                if (!ok) {
                    j.work_done = ++done;
                    continue;
                }
            }
            PathStr dst = join(l.dest_dir, l.name.empty() ? leaf_of(src) : l.name);
            // Back from the trash only where its name is free (nothing is
            // put over what is there now, nor into a folder of its name).
            struct stat there;
            if (kind == Kind::Restore &&
                !run.took(doer.run("Could not put " + dst + " back: something has that name now",
                                   [&] { return lstat_of(dst, there) ? EEXIST : 0; },
                                   [&](pfile::Elevated&) { return EEXIST; }))) {
                j.work_done = ++done;
                continue;
            }
            if (run.carry(src, dst, true)) {
                journal::Pair p;
                p.from = src;
                p.to   = dst;
                pairs.push_back(std::move(p));
                if (kind == Kind::Restore)
                    bin::forget(src);   // its record in the trash
            }
        }
        j.work_done = ++done;
    }
    const size_t passed = doer.skipped() - skipped;
    if (j.cancel || run.stop) {
        j.cancelled = true;
        return false;
    }
    if (passed == 0 && run.failed == 0 && missing == 0)
        return true;
    // The rest was done, and the job says what was not.
    PathStr said = missing > 0 ? gone_text(missing) : PathStr();
    if (passed > 0 || run.failed > 0) {
        const size_t n = passed > 0 ? passed : run.failed;
        said += (said.empty() ? "" : "; ") +
                (n == 1 ? std::string("1 item was passed over") : std::to_string(n) + " items were passed over") +
                (doer.first_error() ? " (" + pask::words(doer.first_error()) + ")" : std::string());
    }
    j.error = said + (todo > 1 ? "; the rest was done" : "");
    if (no_trash)
        j.error += " -- a volume without a trash: Shift+Delete deletes there for good";
    return false;
}

// Dates (the one made cannot be set here), read-only as the write bits, and
// the mode, owner and group as `want` has them.
bool apply_meta(const PathStr& path, const journal::Meta& want, bool, bool set_m, bool set_a, uint32_t on, uint32_t off, int,
                int, int, PathStr& why)
{
    struct stat st;
    if (::lstat(path.c_str(), &st) != 0) {
        why = pask::words(errno);
        return false;
    }
    pfile::Meta m;
    mode_t      mode = (mode_t)(want.mode & 07777);
    // Read-only, where a window still says it: nobody may write, or the owner may again.
    if (on & os::kAttrReadOnly)
        mode &= ~(mode_t)0222;
    else if ((off & os::kAttrReadOnly) && !(mode & 0222) && want.mode == (uint32_t)(st.st_mode & 07777))
        mode |= 0200;
    if (mode != (st.st_mode & 07777) && !S_ISLNK(st.st_mode)) {
        m.set_mode = true;
        m.mode     = mode;
    }
    if (want.uid != (uint32_t)st.st_uid) {
        m.set_uid = true;
        m.uid     = (uid_t)want.uid;
    }
    if (want.gid != (uint32_t)st.st_gid) {
        m.set_gid = true;
        m.gid     = (gid_t)want.gid;
    }
    if (set_m) {
        m.set_mtime = true;
        m.mtime     = (int64_t)want.modified;
    }
    if (set_a) {
        m.set_atime = true;
        m.atime     = (int64_t)want.accessed;
    }
    if (!m.set_mode && !m.set_uid && !m.set_gid && !m.set_mtime && !m.set_atime)
        return true;
    std::unique_ptr<pask::Doer> own;
    pask::Doer*                 doer = t_doer.get();
    if (!doer) {
        own.reset(new pask::Doer("Properties", true, nullptr));
        doer = own.get();
    }
    const auto r = doer->run("Could not change the properties of " + path, [&] { return pfile::set_meta(path, m); },
                             [&](pfile::Elevated& root) { return root.set_meta(path, m); });
    if (r == pask::Doer::Ok)
        return true;
    if (r == pask::Doer::Cancelled && t_job)
        t_job->cancel = true;
    why = r == pask::Doer::Cancelled ? std::string("cancelled") : pask::words(doer->first_error());
    return false;
}

namespace sys {

// A system error as an HRESULT carries one (0x8007xxxx), as Windows writes it.
long  hr_of(uint32_t error) { return error == 0 ? 0 : (long)(int32_t)(0x80070000u | (error & 0xFFFFu)); }
void* front_window() { return nullptr; }

// (The trash here has no limit of its own to an item's size.)
uint64_t bin_room(const fx::PathStr&) { return UINT64_MAX; }
bool  thread_begin() { return true; }

void thread_job(Job& j) { doer_of(j); }

// (The helper that runs as root, if the job started one, ends with it.)
void thread_end(bool)
{
    t_doer.reset();
    t_job = nullptr;
}

} // namespace sys
} // namespace impl
} // namespace jobs
} // namespace fx

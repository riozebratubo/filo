// The trash on Linux -- see src/bin.h and src/posix/bin_posix.h. The place
// itself is named as Windows' is (shellfolder::kRecycleBin): one list of what
// every volume's trash holds.
#include "src/bin.h"
#include "src/work.h"
#include "src/posix/bin_posix.h"

#include "src/shellfolder.h"

#include "src/posix/fileops_posix.h"
#include "src/posix/os_posix.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_log.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fx {
namespace bin {

namespace {

PathStr uid_text() { return std::to_string((unsigned long)::getuid()); }

PathStr parent_of(const PathStr& p)
{
    const size_t cut = p.find_last_of('/');
    return cut == PathStr::npos ? PathStr() : cut == 0 ? PathStr("/") : p.substr(0, cut);
}

PathStr leaf_of(const PathStr& p) { return p.substr(p.find_last_of('/') + 1); }

PathStr join(const PathStr& dir, const PathStr& name) { return dir == "/" ? dir + name : dir + "/" + name; }

// The home volume's: "$XDG_DATA_HOME/Trash" ("~/.local/share/Trash").
const PathStr& home_trash()
{
    static const PathStr dir = [] {
        const char* data = ::getenv("XDG_DATA_HOME");
        if (data && data[0] == '/')
            return PathStr(data) + "/Trash";
        return os::known_folder(os::Folder::Home) + "/.local/share/Trash";
    }();
    return dir;
}

bool make_dirs(const PathStr& dir, mode_t mode)
{
    struct stat st;
    if (::stat(dir.c_str(), &st) == 0)
        return S_ISDIR(st.st_mode);
    const PathStr up = parent_of(dir);
    if (up.empty() || up == dir || !make_dirs(up, 0755))
        return false;
    return ::mkdir(dir.c_str(), mode) == 0 || errno == EEXIST;
}

// A trash folder with its two folders in it, made where missing.
bool ready(const PathStr& trash)
{
    return make_dirs(trash, 0700) && make_dirs(trash + "/files", 0700) && make_dirs(trash + "/info", 0700);
}

// Where "/files" ends in a path inside a trash's "files" folder (or that
// folder itself); 0 for a path that is in none. By the names alone -- this is
// asked on the frame thread, of every folder shown: the home trash, or a
// ".Trash-<uid>" / ".Trash/<uid>" anywhere (the specification has them at a
// volume's top only; one deeper down would be a copy of a volume, and is
// taken for a trash too).
size_t files_end(const PathStr& path)
{
    auto ends_at = [&](size_t at) {   // "/files" at `at`, a whole name
        return path.compare(at, 6, "/files") == 0 && (path.size() == at + 6 || path[at + 6] == '/') ? at + 6 : (size_t)0;
    };
    const PathStr& home = home_trash();
    if (path.size() > home.size() && path.compare(0, home.size(), home) == 0)
        if (const size_t end = ends_at(home.size()))
            return end;
    static const PathStr own = "/.Trash-" + uid_text(), shared = "/.Trash/" + uid_text();
    for (const PathStr* name : { &own, &shared })
        for (size_t at = path.find(*name); at != PathStr::npos; at = path.find(*name, at + 1))
            if (path.size() > at + name->size())
                if (const size_t end = ends_at(at + name->size()))
                    return end;
    return 0;
}

// The volume's top a trash folder belongs to ("" for the home trash, whose
// records hold whole paths).
PathStr top_of(const PathStr& trash)
{
    if (trash == home_trash())
        return PathStr();
    const PathStr up = parent_of(trash);
    return leaf_of(up) == ".Trash" ? parent_of(up) : up;
}

std::string encoded(const PathStr& path)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string       out;
    for (unsigned char c : path) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
            c == '~' || c == '/')
            out += (char)c;
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

PathStr decoded(const std::string& text)
{
    auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    PathStr out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && digit(text[i + 1]) >= 0 && digit(text[i + 2]) >= 0) {
            out += (char)(digit(text[i + 1]) * 16 + digit(text[i + 2]));
            i += 2;
        } else
            out += text[i];
    }
    return out;
}

// A small file's text, read to its end (a /proc file says its size is 0, so
// not by its size). Empty when it cannot be opened.
std::string text_of(const PathStr& path)
{
    std::string text;
    const int   fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return text;
    char buf[16384];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0 || text.size() > (16u << 20))
            break;
        text.append(buf, (size_t)n);
    }
    ::close(fd);
    return text;
}

// `text`'s lines, one after another: fn(line) -- false ends it.
template <class F>
void each_line(const std::string& text, F&& fn)
{
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        if (!fn(text.substr(at, end - at)))
            return;
        at = end + 1;
    }
}

PathStr info_of(const PathStr& entry) { return parent_of(parent_of(entry)) + "/info/" + leaf_of(entry) + ".trashinfo"; }

// Where the entry with record `info` in `trash` was: "" when it does not say.
PathStr original_in(const PathStr& trash, const PathStr& info)
{
    PathStr out;
    each_line(text_of(info), [&](std::string line) {
        if (line.compare(0, 5, "Path=") != 0)
            return true;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        const PathStr path = decoded(line.substr(5));
        if (!path.empty() && path[0] == '/')
            out = path;
        else if (!path.empty()) {
            const PathStr top = top_of(trash);
            if (!top.empty())
                out = join(top, path);
        }
        return false;
    });
    return out;
}

// The trash for what is in folder `dir`: the home's when that is its volume,
// else its own volume's, made if need be. `top`: that volume's top ("" for
// the home's). 0 or an errno.
//
// `make` false: only asked whether there is one or one could be made (before
// a delete is confirmed) -- nothing is made on the volume for the asking.
bool is_mount_top(const PathStr& top);

int trash_for(const PathStr& dir_in, PathStr& trash, PathStr& top, bool make = true)
{
    // By where the folder really is. One reached through a link onto another
    // volume ("~/Data" for "/mnt/disk/stuff") was walked up by its text to the
    // link, and its trash made inside "stuff": not the volume's top, so no
    // list of the trash ever showed what went there.
    PathStr dir = dir_in;
    {
        char whole[PATH_MAX];
        if (::realpath(dir_in.c_str(), whole))
            dir = whole;
    }
    struct stat at, home;
    if (::stat(dir.c_str(), &at) != 0)
        return errno;
    if (ready(home_trash()) && ::stat(home_trash().c_str(), &home) == 0 && home.st_dev == at.st_dev) {
        trash = home_trash();
        top.clear();
        return 0;
    }
    // The volume's top: the last folder upwards still on it.
    top = dir;
    for (;;) {
        const PathStr up = parent_of(top);
        struct stat   st;
        if (up.empty() || up == top || ::stat(up.c_str(), &st) != 0 || st.st_dev != at.st_dev)
            break;
        top = up;
    }
    // A top that is no mounted volume's (a Btrfs subvolume inside another: its
    // own device number, no mount): a trash there would be listed by nobody.
    // It has none.
    if (!is_mount_top(top))
        return ENOTSUP;
    // An administrator's ".Trash" (a folder, not a link, sticky), a folder of the user's own in it...
    const PathStr shared = join(top, ".Trash");
    struct stat   st;
    if (::lstat(shared.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & S_ISVTX)) {
        trash = shared + "/" + uid_text();
        struct stat own;
        if (make ? ready(trash) : (::stat(trash.c_str(), &own) == 0 ? S_ISDIR(own.st_mode) : ::access(shared.c_str(), W_OK | X_OK) == 0))
            return 0;
    }
    // ...else the user's own at the top.
    trash = join(top, ".Trash-" + uid_text());
    if (::lstat(trash.c_str(), &st) == 0) {
        if (!S_ISDIR(st.st_mode) || st.st_uid != ::getuid())
            return ENOTSUP;
        return !make || ready(trash) ? 0 : ENOTSUP;
    }
    return (make ? ready(trash) : ::access(top.c_str(), W_OK | X_OK) == 0) ? 0 : ENOTSUP;
}

// The top of every mounted volume that could keep a trash (each once).
std::vector<PathStr> mount_tops()
{
    std::vector<PathStr> out;
    static const char* const kNot[] = { "proc", "sysfs", "devtmpfs", "devpts", "cgroup", "cgroup2", "securityfs", "pstore",
                                        "bpf", "debugfs", "tracefs", "configfs", "fusectl", "mqueue", "hugetlbfs", "autofs",
                                        "binfmt_misc", "efivarfs", "squashfs", "nsfs", "rpc_pipefs", "fuse.portal",
                                        "fuse.gvfsd-fuse", "fuse.snapfuse", "selinuxfs" };
    each_line(text_of("/proc/self/mountinfo"), [&](const std::string& line) {
        std::vector<std::string> f;
        for (size_t i = 0; i < line.size();) {
            while (i < line.size() && (line[i] == ' ' || line[i] == '\t'))
                ++i;
            size_t e = i;
            while (e < line.size() && line[e] != ' ' && line[e] != '\t')
                ++e;
            if (e > i)
                f.push_back(line.substr(i, e - i));
            i = e;
        }
        size_t dash = 6;
        while (dash < f.size() && f[dash] != "-")
            ++dash;
        if (f.size() < 7 || dash + 1 >= f.size())
            return true;
        bool skip = false;
        for (const char* t : kNot)
            skip = skip || f[dash + 1] == t;
        if (skip)
            return true;
        // (A space in a mount's path is written "\040".)
        PathStr at;
        for (size_t i = 0; i < f[4].size(); ++i) {
            if (f[4][i] == '\\' && i + 3 < f[4].size() && isdigit((unsigned char)f[4][i + 1])) {
                at += (char)strtol(f[4].substr(i + 1, 3).c_str(), nullptr, 8);
                i += 3;
            } else
                at += f[4][i];
        }
        bool had = at.empty();
        for (const PathStr& o : out)
            had = had || o == at;
        if (!had)
            out.push_back(at);
        return true;
    });
    return out;
}

// (For trash_for(): the list read again when three seconds have passed. With
// no list to read, any top will do.)
bool is_mount_top(const PathStr& top)
{
    static std::mutex           m;
    static std::vector<PathStr> tops;
    static uint64_t             read_at = 0;
    static bool                 read    = false;
    std::lock_guard<std::mutex> g(m);
    const uint64_t              now = os::ticks_ms();
    if (!read || now - read_at > 3000) {
        tops    = mount_tops();
        read    = true;
        read_at = now;
    }
    if (tops.empty())
        return true;
    for (const PathStr& t : tops)
        if (t == top)
            return true;
    return false;
}

// Every trash folder there is now: the home's, and each mounted volume's.
std::vector<PathStr> all_trashes()
{
    std::vector<PathStr> out;
    struct stat          st;
    if (::stat((home_trash() + "/info").c_str(), &st) == 0)
        out.push_back(home_trash());
    for (const PathStr& at : mount_tops())
        for (const PathStr& t : { join(at, ".Trash/" + uid_text()), join(at, ".Trash-" + uid_text()) }) {
            bool had = t == home_trash();
            for (const PathStr& o : out)
                had = had || o == t;
            if (!had && ::lstat((t + "/info").c_str(), &st) == 0 && S_ISDIR(st.st_mode))
                out.push_back(t);
        }
    return out;
}

// An item and all in it, gone. False when any of it stays.
bool remove_tree(const PathStr& path)
{
    struct stat st;
    if (::lstat(path.c_str(), &st) != 0)
        return errno == ENOENT;
    if (!S_ISDIR(st.st_mode))
        return ::unlink(path.c_str()) == 0;
    // (A folder deleted with a mode that lets nobody in: the user's own is opened.)
    if ((st.st_mode & 0700) != 0700 && st.st_uid == ::getuid())
        (void)::chmod(path.c_str(), (st.st_mode & 07777) | 0700);
    bool all = true;
    if (DIR* d = ::opendir(path.c_str())) {
        std::vector<PathStr> names;
        while (const dirent* e = ::readdir(d)) {
            const char* n = e->d_name;
            if (!(n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0))))
                names.emplace_back(n);
        }
        ::closedir(d);
        for (const PathStr& n : names)
            all = remove_tree(path + "/" + n) && all;
    } else
        all = false;
    return all && ::rmdir(path.c_str()) == 0;
}

// `src` to `dst` (free), as a rename; copied and taken away where that is
// another volume. 0 or an errno.
int copy_tree(const PathStr& src, const PathStr& dst)
{
    struct stat st;
    if (::lstat(src.c_str(), &st) != 0)
        return errno;
    if (!S_ISDIR(st.st_mode))
        return pfile::copy_item(src, dst, pfile::kFresh | pfile::kKeepOwner, [](uint64_t) { return pfile::Next::Go; });
    if (const int e = pfile::make_dir(dst))
        return e;
    DIR* d = ::opendir(src.c_str());
    if (!d)
        return errno;
    std::vector<PathStr> names;
    while (const dirent* e = ::readdir(d)) {
        const char* n = e->d_name;
        if (!(n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0))))
            names.emplace_back(n);
    }
    ::closedir(d);
    for (const PathStr& n : names)
        if (const int e = copy_tree(src + "/" + n, dst + "/" + n))
            return e;
    (void)pfile::carry_meta(src, dst, true);
    return 0;
}

int move_tree(const PathStr& src, const PathStr& dst)
{
    int e = pfile::rename_item(src, dst, false);
    if (e != EXDEV)
        return e;
    e = copy_tree(src, dst);
    if (e) {
        remove_tree(dst);   // (what was copied of it: the original is whole)
        return e;
    }
    return remove_tree(src) ? 0 : EIO;
}

// "name (2).ext" beside what has `path`'s name: the first that is free.
PathStr free_beside(const PathStr& path, bool dir)
{
    struct stat st;
    if (::lstat(path.c_str(), &st) != 0)
        return path;
    const PathStr up   = parent_of(path), name = leaf_of(path);
    const size_t  dot  = dir ? PathStr::npos : name.find_last_of('.');
    const PathStr stem = dot == PathStr::npos || dot == 0 ? name : name.substr(0, dot);
    const PathStr ext  = dot == PathStr::npos || dot == 0 ? PathStr() : name.substr(dot);
    for (int n = 2; n < 100000; ++n) {
        const PathStr to = join(up, stem + " (" + std::to_string(n) + ")" + ext);
        if (::lstat(to.c_str(), &st) != 0)
            return to;
    }
    return PathStr();
}

std::mutex            g_changed_m;
std::function<void()> g_changed;

void say_changed()
{
    std::function<void()> f;
    {
        std::lock_guard<std::mutex> g(g_changed_m);
        f = g_changed;
    }
    if (f)
        f();
}

// Every trash followed, the home's and each volume's, on a thread of its own:
// the records of each (its "info" folder) are listened to, and a change there
// by any program is said (say_changed()). A volume that has no trash yet is
// listened to where one would be made -- the folder that is there nearest to
// it: the trash's own without its "info", an administrator's ".Trash" without
// the user's folder, else the volume's top -- and volumes coming and going
// are heard from the kernel's list of mounts. Whenever one of those says so,
// what is listened to is worked out again. (Listening keeps no volume from
// being let go.)
void follow_trashes()
{
    (void)ready(home_trash());
    const int fd = ::inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (fd < 0)
        return;
    const int mounts = ::open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
    // Each watch: true the records of a trash, false a place one may come to.
    std::unordered_map<int, bool> wds;
    std::vector<PathStr>          trashes;   // the ones whose records are followed, as last worked out
    const PathStr                 uid = uid_text(), own = ".Trash-" + uid;
    const uint32_t                kNames = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO;
    const uint32_t                kSelf  = IN_DELETE_SELF | IN_MOVE_SELF;

    // True when the trashes there are differ from the last time.
    auto sync = [&]() -> bool {
        for (const auto& it : wds)
            ::inotify_rm_watch(fd, it.first);
        wds.clear();
        std::vector<PathStr> now;
        auto                 is_dir = [](const PathStr& p) {
            struct stat st;
            return ::lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
        };
        // `trash` (under `top`, "" for the home's, which has no top to wait at).
        auto follow = [&](const PathStr& trash, const PathStr& top) {
            const PathStr info = trash + "/info";
            if (is_dir(info)) {
                const int wd = ::inotify_add_watch(fd, info.c_str(), kNames | kSelf | IN_ONLYDIR);
                if (wd >= 0) {
                    wds[wd] = true;
                    now.push_back(trash);
                    return;
                }
            }
            const PathStr up = parent_of(trash);
            const PathStr at = is_dir(trash) ? trash : !top.empty() && up != top && is_dir(up) ? up : top;
            if (at.empty())
                return;
            const int wd = ::inotify_add_watch(fd, at.c_str(), IN_CREATE | IN_MOVED_TO | kSelf | IN_ONLYDIR);
            if (wd >= 0 && !wds.count(wd))
                wds[wd] = false;
        };
        follow(home_trash(), PathStr());
        for (const PathStr& top : mount_tops())
            for (const PathStr& t : { join(top, ".Trash/" + uid), join(top, own) })
                if (t != home_trash())
                    follow(t, top);
        const bool differs = now != trashes;
        trashes.swap(now);
        return differs;
    };
    sync();

    std::vector<char> buf(16 * 1024);
    for (;;) {
        pollfd fds[2] = { { fd, POLLIN, 0 }, { mounts, POLLPRI | POLLERR, 0 } };
        const int ready_n = ::poll(fds, mounts >= 0 ? 2 : 1, -1);
        if (ready_n < 0 && errno != EINTR)
            break;
        if (ready_n <= 0)
            continue;
        bool changed = false, again = (fds[1].revents & (POLLPRI | POLLERR)) != 0;
        if (again) {
            // (Read to its end, so the next change of the mounts is told.)
            char skip[4096];
            ::lseek(mounts, 0, SEEK_SET);
            while (::read(mounts, skip, sizeof skip) > 0) {
            }
        }
        if (fds[0].revents & POLLIN) {
            const ssize_t got = ::read(fd, buf.data(), buf.size());
            for (ssize_t at = 0; got > 0 && at + (ssize_t)sizeof(inotify_event) <= got;) {
                const inotify_event* ev = (const inotify_event*)(buf.data() + at);
                at += (ssize_t)sizeof(inotify_event) + ev->len;
                if (ev->mask & IN_Q_OVERFLOW) {
                    changed = again = true;
                    continue;
                }
                const auto it = wds.find(ev->wd);
                if (it == wds.end())
                    continue;   // (of a watch taken away by sync())
                if (ev->mask & (kSelf | IN_IGNORED | IN_UNMOUNT)) {
                    again = true;   // the folder itself went
                    changed = changed || it->second;
                } else if (it->second)
                    changed = true;
                else if (ev->len) {
                    // A place a trash may come to: only its own names matter (a volume's top hears every name made there).
                    const PathStr name = ev->name;
                    again = again || name == own || name == ".Trash" || name == uid || name == "info";
                }
            }
        }
        if (again) {
            // (A moment: a trash being made has its "info" next; a volume being mounted is there then.)
            ::usleep(300 * 1000);
            changed = sync() || changed;
        }
        if (changed)
            say_changed();
    }
    ::close(fd);
    if (mounts >= 0)
        ::close(mounts);
}

// `work` on a thread of its own; `done(ok)` back on the frame thread.
void off_thread(std::function<bool()> work, std::function<void(bool)> done)
{
    work::run("bin_linux: off_thread", [work = std::move(work), done = std::move(done)] {
        const bool ok = work();
        say_changed();
        dil::post([done, ok] {
            if (done)
                done(ok);
        });
    });
}

} // namespace

// ---- src/posix/bin_posix.h ------------------------------------------------------------

bool none_for(const PathStr& dir)
{
    PathStr trash, top;
    return !dir.empty() && dir[0] == '/' && trash_for(dir, trash, top, false) == ENOTSUP;
}

int put(const PathStr& path, PathStr& entry, const std::function<int(const PathStr&, const PathStr&)>& mover)
{
    PathStr clean = path;
    while (clean.size() > 1 && clean.back() == '/')
        clean.pop_back();
    if (files_end(clean))
        return EINVAL;   // (in a trash already: deleted from there, never put there again)
    // The item by where its folder really is (trash_for() goes by that, and
    // the record's path is counted from the volume's top it finds).
    {
        const PathStr up = parent_of(clean);
        char          whole[PATH_MAX];
        if (!up.empty() && ::realpath(up.c_str(), whole))
            clean = join(whole, leaf_of(clean));
        if (files_end(clean))
            return EINVAL;
    }
    PathStr trash, top;
    if (const int e = trash_for(parent_of(clean), trash, top))
        return e;
    // Into `trash` (`top`: its volume's top, "" for the home's). 0 or an errno.
    const auto into = [&](const PathStr& trash, const PathStr& top) -> int {
    // What its record says of where it was: whole for the home's trash, from the volume's top for a volume's.
    PathStr was = clean;
    if (!top.empty())
        was = top == "/" ? clean.substr(1) : clean.substr(top.size() + 1);
    char      when[32];
    time_t    now = ::time(nullptr);
    struct tm tm;
    ::localtime_r(&now, &tm);
    ::strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S", &tm);
    const std::string text = "[Trash Info]\nPath=" + encoded(was) + "\nDeletionDate=" + when + "\n";
    // The record first: making it is what takes the name, among all that put things here.
    // (Kept under a name its record's can be made from: ".trashinfo" and a
    // number after it must still be a name the volume takes, 255 bytes. A
    // longer one is cut, at a whole letter; the record says what it was.)
    PathStr      name  = leaf_of(clean);
    const size_t kMost = 255 - 10 - 7;
    if (name.size() > kMost) {
        size_t cut = kMost;
        while (cut > 1 && ((unsigned char)name[cut] & 0xC0) == 0x80)
            --cut;
        name.resize(cut);
    }
    for (int n = 1; n < 100000; ++n) {
        const PathStr as   = n == 1 ? name : name + "." + std::to_string(n);
        const PathStr info = trash + "/info/" + as + ".trashinfo";
        const int     fd   = ::open(info.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0) {
            if (errno == EEXIST)
                continue;
            return errno == ENAMETOOLONG ? ENAMETOOLONG : errno;
        }
        const bool wrote = os::write_all(fd, text.data(), text.size());
        const int  werr  = errno;
        ::close(fd);
        if (!wrote) {
            ::unlink(info.c_str());
            return werr ? werr : EIO;
        }
        const PathStr to = trash + "/files/" + as;
        const int     e  = mover ? mover(clean, to) : pfile::rename_item(clean, to, false);
        if (e == 0) {
            entry = to;
            say_changed();
            return 0;
        }
        ::unlink(info.c_str());
        if (e != EEXIST)   // (an item with no record has the name: the next one)
            return e;
    }
    return EEXIST;
    };
    int e = into(trash, top);
    // The home's trash, by the volume's number -- and the kernel refuses the
    // rename all the same: the item is on another mount of that volume (a
    // folder bound in elsewhere, the volume mounted a second time), and a
    // rename never crosses from one mount to another. It was said to have no
    // trash, and offered a delete for good. Its own mount's top can keep one,
    // as any volume's: tried there.
    if (e == EXDEV && top.empty()) {
        PathStr at;
        for (const PathStr& t : mount_tops())
            if (t.size() >= at.size() && clean.compare(0, t.size(), t) == 0 && (t == "/" || clean.size() == t.size() || clean[t.size()] == '/'))
                at = t;
        const PathStr own = at.empty() ? PathStr() : join(at, ".Trash-" + uid_text());
        struct stat   st;
        if (!own.empty() && own != home_trash() &&
            (::lstat(own.c_str(), &st) != 0 || (S_ISDIR(st.st_mode) && st.st_uid == ::getuid())) && ready(own))
            e = into(own, at);
    }
    return e == EXDEV ? ENOTSUP : e;
}

void forget(const PathStr& entry)
{
    if (files_end(entry) && ::unlink(info_of(entry).c_str()) == 0)
        say_changed();
}

bool list(Listing& out, const std::atomic<bool>& cancel)
{
    for (const PathStr& trash : all_trashes()) {
        DIR* d = ::opendir((trash + "/info").c_str());
        if (!d)
            continue;
        while (const dirent* e = ::readdir(d)) {
            if (cancel.load(std::memory_order_relaxed))
                break;
            const PathStr file = e->d_name;
            const size_t  n    = file.size();
            if (n <= 10 || file.compare(n - 10, 10, ".trashinfo") != 0)
                continue;
            const PathStr entry = trash + "/files/" + file.substr(0, n - 10);
            const PathStr was   = original_in(trash, trash + "/info/" + file);
            const size_t  at    = out.entries.size();
            if (!listing_append(out, entry))
                continue;   // (a record whose item is gone)
            // By the name it had, not the one the trash keeps it under.
            Entry&        rec  = out.entries[at];
            const PathStr name = was.empty() ? leaf_of(entry) : leaf_of(was);
            if (!name.empty() && name.size() < 0xFFFF) {
                out.names.resize(rec.name);
                out.names.insert(out.names.end(), name.begin(), name.end());
                rec.len = (uint16_t)name.size();
                rec.ext = rec.len;
                if (!Listing::is_dir(rec))
                    for (int i = (int)name.size() - 1; i > 0; --i)
                        if (name[(size_t)i] == '.') {
                            rec.ext = (uint16_t)i;
                            break;
                        }
                rec.attrs &= ~os::kAttrHidden;
                if (name[0] == '.')
                    rec.attrs = (rec.attrs & ~os::kAttrNormal) | os::kAttrHidden;
                else if (rec.attrs == 0)
                    rec.attrs = os::kAttrNormal;
            }
            out.paths.resize(at);
            out.kinds.resize(at);
            out.origins.resize(at);
            out.paths.push_back(entry);
            out.kinds.push_back(PathStr());
            out.origins.push_back(was.empty() ? PathStr() : parent_of(was));
        }
        ::closedir(d);
    }
    return !cancel.load(std::memory_order_relaxed);
}

void on_changed(std::function<void()> changed)
{
    {
        std::lock_guard<std::mutex> g(g_changed_m);
        g_changed = std::move(changed);
    }
    // What another program does to a trash (the desktop's files program, a
    // "gio trash"): its records come and go.
    static std::atomic<bool> begun{ false };
    if (begun.exchange(true))
        return;
    work::run("bin_linux: on_changed", [] { follow_trashes(); });
}

// ---- src/bin.h --------------------------------------------------------------------------

bool is_top(const PathStr& path) { return path == shellfolder::kRecycleBin; }
bool in_bin(const PathStr& path) { return is_top(path) || files_end(path) != 0; }

PathStr entry_of(const PathStr& path)
{
    const size_t root = files_end(path);
    if (!root || path.size() <= root + 1)
        return PathStr();
    const size_t end = path.find('/', root + 1);
    if (end == PathStr::npos || end + 1 >= path.size())
        return PathStr();   // the entry itself
    return path.substr(0, end);
}

PathStr original_of(const PathStr& entry)
{
    const size_t root = files_end(entry);
    if (!root || entry.size() <= root + 1 || entry.find('/', root + 1) != PathStr::npos)
        return PathStr();
    return original_in(entry.substr(0, root - 6), info_of(entry));
}

// Each back where it was, the folders on the way made. Where its name is
// taken now it goes beside that, as "name (2)" -- nothing here asks.
void restore(const std::vector<PathStr>& entries, std::function<void(bool)> done, const PathStr&)
{
    off_thread([entries] {
        bool all = true;
        for (const PathStr& entry : entries) {
            struct stat st;
            if (::lstat(entry.c_str(), &st) != 0)
                continue;   // not in the trash any more
            const PathStr was = original_of(entry);
            if (was.empty() || !make_dirs(parent_of(was), 0755)) {
                all = false;
                continue;
            }
            const PathStr to = free_beside(was, S_ISDIR(st.st_mode));
            if (to.empty() || move_tree(entry, to) != 0) {
                all = false;
                continue;
            }
            ::unlink(info_of(entry).c_str());
        }
        return all;
    }, std::move(done));
}

void purge(const std::vector<PathStr>& entries, std::function<void(bool)> done)
{
    off_thread([entries] {
        bool all = true;
        for (const PathStr& entry : entries) {
            const size_t root = files_end(entry);
            if (!root || entry.size() <= root + 1)
                continue;   // (never a trash's own folder)
            if (remove_tree(entry))
                ::unlink(info_of(entry).c_str());
            else
                all = false;
        }
        return all;
    }, std::move(done));
}

void empty(std::function<void(bool)> done)
{
    off_thread([] {
        bool all = true;
        for (const PathStr& trash : all_trashes())
            for (const char* part : { "/files", "/info" }) {
                DIR* d = ::opendir((trash + part).c_str());
                if (!d)
                    continue;
                std::vector<PathStr> names;
                while (const dirent* e = ::readdir(d)) {
                    const char* n = e->d_name;
                    if (!(n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0))))
                        names.emplace_back(n);
                }
                ::closedir(d);
                for (const PathStr& n : names)
                    all = remove_tree(trash + part + "/" + n) && all;
            }
        return all;
    }, std::move(done));
}

void drop_orphans(const std::vector<PathStr>& entries)
{
    bool any = false;
    for (const PathStr& entry : entries) {
        struct stat st;
        const size_t root = files_end(entry);
        if (root && entry.size() > root + 1 && entry.find('/', root + 1) == PathStr::npos && ::lstat(entry.c_str(), &st) != 0 &&
            errno == ENOENT)
            any = ::unlink(info_of(entry).c_str()) == 0 || any;
    }
    if (any)
        say_changed();
}

} // namespace bin
} // namespace fx

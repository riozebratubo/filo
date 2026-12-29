// The Trash on macOS -- see src/bin.h and src/posix/bin_posix.h. The place
// itself is named as Windows' is (shellfolder::kRecycleBin): one list of what
// every volume's trash holds.
//
// The system's own: "~/.Trash" for the volume the user's folder is on, and
// "<volume>/.Trashes/<uid>" on any other. An item goes there by the system's
// own call (NSFileManager's trashItemAtURL), which picks the folder and a
// free name. Two things are different from the other systems:
//
//  - The system keeps no record a program may read of where an item was (the
//    Finder's "Put Back" is in a file of its own in each trash folder). Filo
//    keeps its own, "trash.txt" in its settings folder: where each item it
//    put there is now, and where it was. What the Finder put there has none:
//    it is listed where Filo can see it, by the name it has, and is put back
//    by the Finder.
//
//  - A trash folder's own list is closed to a program the user has not given
//    "Full Disk Access" (System Settings > Privacy & Security); an item in it
//    is not -- one known by its path is read, moved out and removed as any
//    other. So without that leave the Trash here is what Filo put there, and
//    with it everything.
#include "src/bin.h"
#include "src/work.h"
#include "src/posix/bin_posix.h"

#include "src/config.h"
#include "src/shellfolder.h"

#include "src/posix/fileops_posix.h"
#include "src/posix/os_posix.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_log.h"

#import <Foundation/Foundation.h>

#include <dirent.h>
#include <fcntl.h>
#include <sys/event.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>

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

// The home volume's: "~/.Trash".
const PathStr& home_trash()
{
    static const PathStr dir = os::known_folder(os::Folder::Home) + "/.Trash";
    return dir;
}

// Where a trash folder's own path ends in `path` (the folder itself, or
// anything in it); 0 for a path that is in none. By the names alone -- this
// is asked on the frame thread, of every folder shown: the home trash, or a
// ".Trashes/<uid>" anywhere (the system has them at a volume's top only; one
// deeper down would be a copy of a volume, and is taken for a trash too).
size_t trash_end(const PathStr& path)
{
    auto whole = [&](size_t end) { return path.size() == end || path[end] == '/' ? end : (size_t)0; };
    const PathStr& home = home_trash();
    if (path.size() >= home.size() && path.compare(0, home.size(), home) == 0)
        if (const size_t end = whole(home.size()))
            return end;
    static const PathStr own = "/.Trashes/" + uid_text();
    for (size_t at = path.find(own); at != PathStr::npos; at = path.find(own, at + 1))
        if (const size_t end = whole(at + own.size()))
            return end;
    return 0;
}

// `path` is an item right in a trash folder (an entry), not the folder, not deeper.
bool is_entry(const PathStr& path)
{
    const size_t root = trash_end(path);
    return root && path.size() > root + 1 && path.find('/', root + 1) == PathStr::npos;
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

// ---- Filo's own record: where each item it put in a trash was ---------------------
//
// A line an item: where it is now, a tab, where it was. (A tab, a line's end
// and a backslash in a name are written "\t", "\n" and "\\".)

// What an entry was when its line was written, to tell it from another item
// that has its place later: the Finder empties a trash and puts a file of the
// same name there, and the old line named that file's "where it was" -- it was
// shown as deleted from a folder it never was in, and put back there. Its
// number on the volume and when it was made: the item is the same while either
// still holds (a stick's numbers are made anew each time it is plugged in, and
// its times move with the clock's zone). All 0: a line of before this, taken
// as it is.
struct Rec
{
    PathStr  was;
    uint64_t ino = 0;
    int64_t  made_s = 0, made_ns = 0;
};

std::mutex                       g_ledger_m;
std::unordered_map<PathStr, Rec> g_ledger;   // entry -> where it was
bool                             g_ledger_read = false;

// Whether the item at `entry` now (as `st` says) is the one `r` was written of.
bool same_item(const Rec& r, const struct stat& st)
{
    if (!r.ino && !r.made_s && !r.made_ns)
        return true;
    return (r.ino && r.ino == (uint64_t)st.st_ino) ||
           ((r.made_s || r.made_ns) && r.made_s == (int64_t)st.st_birthtimespec.tv_sec &&
            r.made_ns == (int64_t)st.st_birthtimespec.tv_nsec);
}

std::string line_of(const std::string& entry, const Rec& r);

PathStr ledger_file() { return cfg::folder() + "/trash.txt"; }

std::string escaped(const PathStr& s)
{
    std::string out;
    for (const char c : s) {
        if (c == '\\')
            out += "\\\\";
        else if (c == '\t')
            out += "\\t";
        else if (c == '\n')
            out += "\\n";
        else
            out += c;
    }
    return out;
}

PathStr unescaped(const std::string& s)
{
    PathStr out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char n = s[++i];
            out += n == 't' ? '\t' : n == 'n' ? '\n' : n;
        } else
            out += s[i];
    }
    return out;
}

void ledger_save();

// Under the lock.
void ledger_load()
{
    if (g_ledger_read)
        return;
    g_ledger_read = true;
    std::string text;
    os::read_file(ledger_file(), text, 64 << 20);
    // Read in order: a later line of an entry counts, and one with nothing
    // after its tab takes the entry out (see ledger_add()).
    bool taken_out = false;
    for (size_t at = 0; at < text.size();) {
        const size_t      end  = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, end - at);
        at                     = end + 1;
        const size_t tab = line.find('\t');
        if (tab == std::string::npos || tab == 0)
            continue;
        // (Where it was, then -- after a second tab -- what it was: "ino:seconds:nanoseconds".)
        const size_t tab2 = line.find('\t', tab + 1);
        Rec          r;
        r.was = unescaped(line.substr(tab + 1, tab2 == std::string::npos ? tab2 : tab2 - tab - 1));
        if (tab2 != std::string::npos) {
            char* end = nullptr;
            r.ino     = strtoull(line.c_str() + tab2 + 1, &end, 10);
            if (end && *end == ':')
                r.made_s = strtoll(end + 1, &end, 10);
            if (end && *end == ':')
                r.made_ns = strtoll(end + 1, &end, 10);
        }
        if (r.was.empty()) {
            g_ledger.erase(unescaped(line.substr(0, tab)));
            taken_out = true;
        } else
            g_ledger[unescaped(line.substr(0, tab))] = std::move(r);
    }
    // (Written out whole once, so the lines that take out do not pile up.)
    if (taken_out)
        ledger_save();
}

// Under the lock.
void ledger_save()
{
    std::string text;
    for (const auto& it : g_ledger)
        text += line_of(it.first, it.second);
    make_folders(cfg::folder());
    if (!save_file(ledger_file(), text, nullptr, false))
        dil::log_info("filo", "trash: the record of what was put there could not be written");
}

// Under the lock. One line added at the file's end: an entry and where it was,
// or (`was` empty) an entry taken out. The whole record was written again for
// every item -- ten thousand items put in the trash wrote it ten thousand
// times, each longer than the last.
std::string line_of(const std::string& entry, const Rec& r)
{
    std::string line = escaped(entry) + "\t" + escaped(r.was);
    if (r.ino || r.made_s || r.made_ns)
        line += "\t" + std::to_string(r.ino) + ":" + std::to_string(r.made_s) + ":" + std::to_string(r.made_ns);
    return line + "\n";
}

void ledger_add(const PathStr& entry, const Rec& r)
{
    make_folders(cfg::folder());
    if (!os::append_file(ledger_file(), line_of(entry, r)))
        dil::log_info("filo", "trash: the record of what was put there could not be written");
}

void ledger_put(const PathStr& entry, const PathStr& was)
{
    Rec r;
    r.was = was;
    struct stat st;
    if (::lstat(entry.c_str(), &st) == 0) {
        r.ino     = (uint64_t)st.st_ino;
        r.made_s  = (int64_t)st.st_birthtimespec.tv_sec;
        r.made_ns = (int64_t)st.st_birthtimespec.tv_nsec;
    }
    std::lock_guard<std::mutex> g(g_ledger_m);
    ledger_load();
    g_ledger[entry] = r;
    ledger_add(entry, r);
}

bool ledger_drop(const PathStr& entry)
{
    std::lock_guard<std::mutex> g(g_ledger_m);
    ledger_load();
    if (g_ledger.erase(entry) == 0)
        return false;
    ledger_add(entry, Rec());
    return true;
}

PathStr ledger_was(const PathStr& entry)
{
    std::lock_guard<std::mutex> g(g_ledger_m);
    ledger_load();
    const auto it = g_ledger.find(entry);
    if (it == g_ledger.end())
        return PathStr();
    // (Another item has the entry's place now: the line was not written of it.)
    struct stat st;
    if (::lstat(entry.c_str(), &st) == 0 && !same_item(it->second, st)) {
        g_ledger.erase(it);
        ledger_add(entry, Rec());
        return PathStr();
    }
    return it->second.was;
}

// What the record holds, the items no longer there taken out of it (emptied
// by the Finder, put back by it, or their volume gone for good... one whose
// volume is only away now stays: its folder cannot be asked).
std::vector<std::pair<PathStr, PathStr>> ledger_all()
{
    std::lock_guard<std::mutex> g(g_ledger_m);
    ledger_load();
    std::vector<std::pair<PathStr, PathStr>> out;
    std::vector<PathStr>                     gone;
    for (const auto& it : g_ledger) {
        struct stat st;
        if (::lstat(it.first.c_str(), &st) == 0) {
            if (same_item(it.second, st))
                out.push_back({ it.first, it.second.was });
            else
                gone.push_back(it.first);   // another item's place now: listed as one with no record
        } else if (errno == ENOENT && ::lstat(parent_of(parent_of(it.first)).c_str(), &st) == 0)
            gone.push_back(it.first);
    }
    if (!gone.empty()) {
        for (const PathStr& e : gone)
            g_ledger.erase(e);
        ledger_save();
    }
    return out;
}

// ---- the trash folders ---------------------------------------------------------------

// Every trash folder there may be now: the home's, and each mounted volume's.
std::vector<PathStr> all_trashes()
{
    std::vector<PathStr> out{ home_trash() };
    int                  n = ::getfsstat(nullptr, 0, MNT_NOWAIT);
    if (n <= 0)
        return out;
    std::vector<struct statfs> all((size_t)n + 8);
    n = ::getfsstat(all.data(), (int)(all.size() * sizeof(struct statfs)), MNT_NOWAIT);
    for (int i = 0; i < n; ++i) {
        const struct statfs& fs = all[(size_t)i];
        if ((fs.f_flags & MNT_DONTBROWSE) || !strcmp(fs.f_mntonname, "/") || !strcmp(fs.f_fstypename, "devfs") ||
            !strcmp(fs.f_fstypename, "autofs"))
            continue;
        const PathStr t = join(fs.f_mntonname, ".Trashes/" + uid_text());
        struct stat   st;
        if (::lstat(t.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
            out.push_back(t);
    }
    return out;
}

// The trash folder for what is in folder `dir`, made if need be: 0 or an
// errno (ENOTSUP: its volume has none, and none could be made there).
// `make` false: only asked whether there is one or one could be made (before
// a delete is confirmed) -- nothing is made on the volume for the asking.
int trash_for(const PathStr& dir, PathStr& trash, bool make = true)
{
    struct stat   at, home;
    struct statfs fs;
    if (::stat(dir.c_str(), &at) != 0 || ::statfs(dir.c_str(), &fs) != 0)
        return errno;
    if (::stat(os::known_folder(os::Folder::Home).c_str(), &home) == 0 && home.st_dev == at.st_dev) {
        trash = home_trash();
        return make_dirs(trash, 0700) ? 0 : ENOTSUP;
    }
    if (!(fs.f_flags & MNT_LOCAL) || (fs.f_flags & MNT_RDONLY))
        return ENOTSUP;
    // (".Trashes" is the volume's: anyone may make a folder of their own in
    // it, nobody may list it.)
    const PathStr shared = join(fs.f_mntonname, ".Trashes");
    struct stat   st;
    if (::lstat(shared.c_str(), &st) != 0) {
        if (!make)
            return ::access(fs.f_mntonname, W_OK | X_OK) == 0 ? 0 : ENOTSUP;
        if (::mkdir(shared.c_str(), 01333) != 0 || ::chmod(shared.c_str(), 01333) != 0)
            return ENOTSUP;
    }
    trash = shared + "/" + uid_text();
    if (::lstat(trash.c_str(), &st) == 0)
        return S_ISDIR(st.st_mode) && st.st_uid == ::getuid() ? 0 : ENOTSUP;
    if (!make)
        return ::access(shared.c_str(), W_OK | X_OK) == 0 ? 0 : ENOTSUP;
    return ::mkdir(trash.c_str(), 0700) == 0 || errno == EEXIST ? 0 : ENOTSUP;
}

// A name in `trash` nothing has: the item's own, else with a number before
// its extension.
PathStr free_in(const PathStr& trash, const PathStr& name, bool dir)
{
    struct stat   st;
    const size_t  dot  = dir ? PathStr::npos : name.find_last_of('.');
    const PathStr stem = dot == PathStr::npos || dot == 0 ? name : name.substr(0, dot);
    const PathStr ext  = dot == PathStr::npos || dot == 0 ? PathStr() : name.substr(dot);
    for (int n = 1; n < 100000; ++n) {
        const PathStr to = trash + "/" + (n == 1 ? name : stem + " " + std::to_string(n) + ext);
        if (::lstat(to.c_str(), &st) != 0)
            return to;
    }
    return PathStr();
}

// An item and all in it, gone. False when any of it stays.
bool remove_tree(const PathStr& path)
{
    struct stat st;
    if (::lstat(path.c_str(), &st) != 0)
        return errno == ENOENT;
    // (One the user locked in the Finder: the Trash is emptied all the same.)
    if (st.st_flags & (UF_IMMUTABLE | UF_APPEND))
        (void)::lchflags(path.c_str(), st.st_flags & ~(uint32_t)(UF_IMMUTABLE | UF_APPEND));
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

// `work` on a thread of its own; `done(ok)` back on the frame thread.
void off_thread(std::function<bool()> work, std::function<void(bool)> done)
{
    work::run("bin_mac: off_thread", [work = std::move(work), done = std::move(done)] {
        const bool ok = work();
        say_changed();
        dil::post([done, ok] {
            if (done)
                done(ok);
        });
    });
}

// What the system said of a move to the trash, as an errno.
int errno_of(NSError* error)
{
    if (!error)
        return EIO;
    if ([error.domain isEqualToString:NSCocoaErrorDomain] && error.code == NSFeatureUnsupportedError)
        return ENOTSUP;   // the volume has no trash
    for (NSError* e = error; e; e = e.userInfo[NSUnderlyingErrorKey])
        if ([e.domain isEqualToString:NSPOSIXErrorDomain] && e.code > 0)
            return (int)e.code;
    if ([error.domain isEqualToString:NSCocoaErrorDomain]) {
        switch (error.code) {
        case NSFileNoSuchFileError:
        case NSFileReadNoSuchFileError: return ENOENT;
        case NSFileReadNoPermissionError:
        case NSFileWriteNoPermissionError: return EACCES;
        case NSFileWriteVolumeReadOnlyError: return EROFS;
        case NSFileWriteOutOfSpaceError: return ENOSPC;
        default: break;
        }
    }
    return EIO;
}

// Every item there is in the trash folders Filo may list, beside the ones its
// record names: `each(entry)`.
void unrecorded(const std::unordered_map<PathStr, PathStr>& known, const std::function<void(const PathStr&)>& each)
{
    for (const PathStr& trash : all_trashes()) {
        DIR* d = ::opendir(trash.c_str());
        if (!d)
            continue;   // not Filo's to list (see above)
        while (const dirent* e = ::readdir(d)) {
            const char* n = e->d_name;
            if ((n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0))) || !strcmp(n, ".DS_Store"))
                continue;
            const PathStr entry = trash + "/" + n;
            if (!known.count(entry))
                each(entry);
        }
        ::closedir(d);
    }
}

} // namespace

// ---- src/posix/bin_posix.h ------------------------------------------------------------

bool none_for(const PathStr& dir)
{
    PathStr trash;
    return !dir.empty() && dir[0] == '/' && trash_for(dir, trash, false) == ENOTSUP;
}

int put(const PathStr& path, PathStr& entry, const std::function<int(const PathStr&, const PathStr&)>& mover)
{
    PathStr clean = path;
    while (clean.size() > 1 && clean.back() == '/')
        clean.pop_back();
    if (trash_end(clean))
        return EINVAL;   // (in a trash already: deleted from there, never put there again)
    struct stat st;
    if (::lstat(clean.c_str(), &st) != 0)
        return errno;
    if (mover) {
        // By the helper that runs as root: the one rename, into the folder
        // the system would have picked.
        PathStr trash;
        if (const int e = trash_for(parent_of(clean), trash))
            return e;
        const PathStr to = free_in(trash, leaf_of(clean), S_ISDIR(st.st_mode));
        if (to.empty())
            return EEXIST;
        const int e = mover(clean, to);
        if (e != 0)
            return e == EXDEV ? ENOTSUP : e;
        entry = to;
    } else {
        @autoreleasepool {
            NSString* s = [NSString stringWithUTF8String:clean.c_str()];
            if (!s)
                return EILSEQ;
            NSURL*   now   = nil;
            NSError* error = nil;
            // (isDirectory said: nothing is asked of the item, and a link stays a link.)
            if (![NSFileManager.defaultManager trashItemAtURL:[NSURL fileURLWithPath:s isDirectory:S_ISDIR(st.st_mode)]
                                             resultingItemURL:&now
                                                        error:&error])
                return errno_of(error);
            if (!now.fileSystemRepresentation)
                return EIO;
            entry = now.fileSystemRepresentation;
        }
    }
    ledger_put(entry, clean);
    say_changed();
    return 0;
}

void forget(const PathStr& entry)
{
    if (ledger_drop(entry))
        say_changed();
}

bool list(Listing& out, const std::atomic<bool>& cancel)
{
    std::unordered_map<PathStr, PathStr> known;
    for (auto& it : ledger_all())
        known.insert(std::move(it));
    std::vector<std::pair<PathStr, PathStr>> all(known.begin(), known.end());
    unrecorded(known, [&](const PathStr& entry) { all.push_back({ entry, PathStr() }); });
    for (const auto& it : all) {
        if (cancel.load(std::memory_order_relaxed))
            break;
        const PathStr& entry = it.first;
        const PathStr& was   = it.second;
        const size_t   at    = out.entries.size();
        if (!listing_append(out, entry))
            continue;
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
    return !cancel.load(std::memory_order_relaxed);
}

void on_changed(std::function<void()> changed)
{
    {
        std::lock_guard<std::mutex> g(g_changed_m);
        g_changed = std::move(changed);
    }
    // What another program does to the home trash (the Finder): heard only
    // where Filo may open that folder at all.
    static std::atomic<bool> begun{ false };
    if (begun.exchange(true))
        return;
    work::run("bin_mac: on_changed", [] {
        const int fd = ::open(home_trash().c_str(), O_EVTONLY | O_CLOEXEC);
        if (fd < 0)
            return;
        const int kq = ::kqueue();
        if (kq < 0) {
            ::close(fd);
            return;
        }
        struct kevent want;
        EV_SET(&want, fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE | NOTE_EXTEND | NOTE_DELETE | NOTE_RENAME, 0, nullptr);
        if (::kevent(kq, &want, 1, nullptr, 0, nullptr) == 0) {
            for (;;) {
                struct kevent got;
                const int     n = ::kevent(kq, nullptr, 0, &got, 1, nullptr);
                if (n < 0 && errno == EINTR)
                    continue;
                if (n <= 0)
                    break;
                say_changed();
                if (got.fflags & (NOTE_DELETE | NOTE_RENAME))
                    break;
            }
        }
        ::close(kq);
        ::close(fd);
    });
}

// ---- src/bin.h --------------------------------------------------------------------------

bool is_top(const PathStr& path) { return path == shellfolder::kRecycleBin; }
bool in_bin(const PathStr& path) { return is_top(path) || trash_end(path) != 0; }

PathStr entry_of(const PathStr& path)
{
    const size_t root = trash_end(path);
    if (!root || path.size() <= root + 1)
        return PathStr();
    const size_t end = path.find('/', root + 1);
    if (end == PathStr::npos || end + 1 >= path.size())
        return PathStr();   // the entry itself
    return path.substr(0, end);
}

PathStr original_of(const PathStr& entry) { return is_entry(entry) ? ledger_was(entry) : PathStr(); }

// Each back where it was, the folders on the way made. Where its name is
// taken now it goes beside that, as "name (2)" -- nothing here asks. One with
// no record of where it was (the Finder put it there) stays: said by `done`.
void restore(const std::vector<PathStr>& entries, std::function<void(bool)> done, const PathStr&)
{
    off_thread([entries] {
        bool all = true;
        for (const PathStr& entry : entries) {
            struct stat st;
            if (!is_entry(entry) || ::lstat(entry.c_str(), &st) != 0)
                continue;   // not in the trash any more
            const PathStr was = ledger_was(entry);
            if (was.empty() || !make_dirs(parent_of(was), 0755)) {
                all = false;
                continue;
            }
            const PathStr to = free_beside(was, S_ISDIR(st.st_mode));
            if (to.empty() || move_tree(entry, to) != 0) {
                all = false;
                continue;
            }
            ledger_drop(entry);
        }
        return all;
    }, std::move(done));
}

void purge(const std::vector<PathStr>& entries, std::function<void(bool)> done)
{
    off_thread([entries] {
        bool all = true;
        for (const PathStr& entry : entries) {
            if (!is_entry(entry))
                continue;   // (never a trash's own folder, nor anything outside one)
            if (remove_tree(entry))
                ledger_drop(entry);
            else
                all = false;
        }
        return all;
    }, std::move(done));
}

// Everything the Trash's list shows: what Filo put there, and where it may
// list the folders, the rest of them.
void empty(std::function<void(bool)> done)
{
    off_thread([] {
        bool                                 all = true;
        std::unordered_map<PathStr, PathStr> known;
        for (auto& it : ledger_all())
            known.insert(std::move(it));
        std::vector<PathStr> entries;
        for (const auto& it : known)
            entries.push_back(it.first);
        unrecorded(known, [&](const PathStr& entry) { entries.push_back(entry); });
        for (const PathStr& entry : entries) {
            if (!is_entry(entry))
                continue;
            if (remove_tree(entry))
                ledger_drop(entry);
            else
                all = false;
        }
        return all;
    }, std::move(done));
}

void drop_orphans(const std::vector<PathStr>& entries)
{
    bool any = false;
    for (const PathStr& entry : entries) {
        struct stat st;
        if (is_entry(entry) && ::lstat(entry.c_str(), &st) != 0 && errno == ENOENT)
            any = ledger_drop(entry) || any;
    }
    if (any)
        say_changed();
}

} // namespace bin
} // namespace fx

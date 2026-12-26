// Reading a folder on Linux and macOS -- see src/listing.h. The folder's names
// come a buffer at a time from the system's own call (getdents64 on Linux),
// and each is asked what it is through the folder's own handle, so no path is
// put together or walked again for it. The records are the ones Windows
// fills: FILE_ATTRIBUTE_* bits and FILETIME ticks (src/posix/os_posix.h).
#include "src/listing.h"

#include "src/posix/os_posix.h"

#include <cerrno>
#include <chrono>
#include <cstring>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/syscall.h>
#endif

namespace fx {

namespace {

// One item of a folder as both readers want it. `name` lives until the next.
struct Item
{
    const char* name;
    int         len;
    uint32_t    attrs;
    int64_t     size;
    int64_t     mtime, ctime;
};

// What `name` in the folder `fd` is. False when it is gone since it was listed.
bool ask(int fd, const char* name, Item& out)
{
    mode_t mode = 0;
#ifdef __linux__
    struct statx sx;
    if (::statx(fd, name, AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT | AT_STATX_DONT_SYNC,
                STATX_TYPE | STATX_MODE | STATX_SIZE | STATX_MTIME | STATX_BTIME, &sx) != 0)
        return false;
    mode      = sx.stx_mode;
    out.size  = (int64_t)sx.stx_size;
    out.mtime = os::ticks_of(sx.stx_mtime.tv_sec, sx.stx_mtime.tv_nsec);
    out.ctime = (sx.stx_mask & STATX_BTIME) ? os::ticks_of(sx.stx_btime.tv_sec, sx.stx_btime.tv_nsec) : 0;
#else
    struct stat st;
    if (::fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return false;
    mode      = st.st_mode;
    out.size  = (int64_t)st.st_size;
    out.mtime = os::ticks_of(st.st_mtimespec.tv_sec, st.st_mtimespec.tv_nsec);
    out.ctime = os::ticks_of(st.st_birthtimespec.tv_sec, st.st_birthtimespec.tv_nsec);
#endif
    // A link to a folder is a folder to go into, as a junction is; its size
    // and dates stay the link's own.
    bool to_dir = false;
    if (S_ISLNK(mode)) {
        struct stat target;
        to_dir = ::fstatat(fd, name, &target, 0) == 0 && S_ISDIR(target.st_mode);
    }
    out.name  = name;
    out.len   = (int)strlen(name);
    out.attrs = os::attrs_of(mode, name, to_dir);
    if (out.attrs & os::kAttrDir)
        out.size = 0;
    return true;
}

// The folder's items handed to `each`, "." and ".." left out; `between` is
// called after each buffer of names and ends the read by answering false.
// 0, or the error that stopped it; `opened` says whether the folder was.
template <class Each, class Between>
uint32_t read_folder(const PathStr& dir, bool& opened, Each&& each, Between&& between)
{
    const int fd = ::open(dir.empty() ? "/" : dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    opened       = fd >= 0;
    if (fd < 0)
        return os::error_of(errno);
    uint32_t error = 0;
#ifdef __linux__
    struct linux_dirent64
    {
        uint64_t       d_ino;
        int64_t        d_off;
        unsigned short d_reclen;
        unsigned char  d_type;
        char           d_name[1];
    };
    std::vector<char> buffer(256 * 1024);
    for (;;) {
        const long n = ::syscall(SYS_getdents64, fd, buffer.data(), buffer.size());
        if (n < 0) {
            if (errno == EINTR)
                continue;
            error = os::error_of(errno);
            break;
        }
        if (n == 0)
            break;
        for (long at = 0; at < n;) {
            const linux_dirent64* d = reinterpret_cast<const linux_dirent64*>(buffer.data() + at);
            at += d->d_reclen;
            const char* name = d->d_name;
            if (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2])))
                continue;
            Item it;
            if (ask(fd, name, it) && it.len > 0 && it.len < 0xFFFF)
                each(it);
        }
        if (!between())
            break;
    }
    ::close(fd);
#else
    DIR* d = ::fdopendir(fd);
    if (!d) {
        error = os::error_of(errno);
        ::close(fd);
        return error;
    }
    int count = 0;
    for (;;) {
        errno                   = 0;
        const struct dirent* de = ::readdir(d);
        if (!de) {
            error = errno ? os::error_of(errno) : 0;
            break;
        }
        const char* name = de->d_name;
        if (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2])))
            continue;
        Item it;
        if (ask(fd, name, it) && it.len > 0 && it.len < 0xFFFF)
            each(it);
        if (++count % 1024 == 0 && !between())
            break;
    }
    ::closedir(d);
#endif
    return error;
}

// Where the extension's dot is; `len` for none (a folder has none, and a dot
// the name starts with is the name).
inline int ext_of(const char* name, int len, bool is_dir)
{
    if (!is_dir)
        for (int i = len - 1; i > 0; --i)
            if (name[i] == '.')
                return i;
    return len;
}

} // namespace

bool listing_append(Listing& l, const PathStr& path)
{
    Item it;
    if (!ask(AT_FDCWD, path.c_str(), it))
        return false;
    const size_t slash = path.find_last_of('/');
    const char*  name  = path.c_str() + (slash == PathStr::npos ? 0 : slash + 1);
    const int    len   = (int)strlen(name);
    if (len <= 0 || len >= 0xFFFF)
        return false;
    Entry e;
    e.name            = (uint32_t)l.names.size();
    e.len             = (uint16_t)len;
    // (Asked by its whole path: hidden is by its own name's dot.)
    e.attrs = it.attrs & ~os::kAttrHidden;
    if (name[0] == '.')
        e.attrs = (e.attrs & ~os::kAttrNormal) | os::kAttrHidden;
    e.mtime           = it.mtime;
    e.ctime           = it.ctime;
    const bool is_dir = (e.attrs & os::kAttrDir) != 0;
    e.size            = is_dir ? 0 : it.size;
    e.ext             = (uint16_t)ext_of(name, len, is_dir);
    l.names.insert(l.names.end(), name, name + len);
    l.entries.push_back(e);
    if (is_dir)
        ++l.dirs;
    else {
        ++l.files;
        l.bytes += e.size;
    }
    return true;
}

bool enumerate(const PathStr& dir, Listing& out, const std::atomic<bool>& cancel,
               const std::function<void(const Listing&, size_t from)>& progress, int progress_ms)
{
    out.dir = dir;
    out.entries.clear();
    out.names.clear();
    out.dirs = out.files = 0;
    out.bytes = 0;
    out.error = 0;

    using clock = std::chrono::steady_clock;
    auto   told_at   = clock::now();
    size_t told      = 0;
    bool   cancelled = false;
    bool   opened    = false;
    const uint32_t error = read_folder(
        dir, opened,
        [&](const Item& it) {
            Entry e;
            e.name            = (uint32_t)out.names.size();
            e.len             = (uint16_t)it.len;
            e.attrs           = it.attrs;
            e.mtime           = it.mtime;
            e.ctime           = it.ctime;
            const bool is_dir = (e.attrs & os::kAttrDir) != 0;
            e.size            = is_dir ? 0 : it.size;
            e.ext             = (uint16_t)ext_of(it.name, it.len, is_dir);
            out.names.insert(out.names.end(), it.name, it.name + it.len);
            out.entries.push_back(e);
            if (is_dir)
                ++out.dirs;
            else {
                ++out.files;
                out.bytes += e.size;
            }
        },
        [&] {
            if (cancel.load(std::memory_order_relaxed)) {
                cancelled = true;
                return false;
            }
            if (progress) {
                const auto now = clock::now();
                if (std::chrono::duration_cast<std::chrono::milliseconds>(now - told_at).count() >= progress_ms) {
                    progress(out, told);
                    told    = out.entries.size();
                    told_at = now;
                }
            }
            return true;
        });
    if (!opened) {
        out.error = error;
        return false;
    }
    if (cancelled || cancel.load(std::memory_order_relaxed))
        return false;
    if (error) {
        out.error = error;
        return out.entries.size() > 0;   // what was read is still shown
    }
    return true;
}

uint32_t visit_dir(const PathStr& dir, const std::atomic<bool>& cancel, const std::function<void(const DirEntry&)>& each)
{
    bool opened = false;
    return read_folder(
        dir, opened,
        [&](const Item& it) {
            DirEntry d;
            d.name            = it.name;
            d.len             = it.len;
            d.attrs           = it.attrs;
            const bool is_dir = (d.attrs & os::kAttrDir) != 0;
            d.size            = is_dir ? 0 : it.size;
            d.mtime           = it.mtime;
            d.ctime           = it.ctime;
            d.ext             = ext_of(it.name, it.len, is_dir);
            each(d);
        },
        [&] { return !cancel.load(std::memory_order_relaxed); });
}

} // namespace fx

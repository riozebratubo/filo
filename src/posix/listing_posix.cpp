// Reading a folder on Linux and macOS -- see src/listing.h. The folder's names
// come a buffer at a time from the system's own call. On Linux (getdents64)
// each is asked what it is through the folder's own handle, so no path is put
// together or walked again for it; on macOS (getattrlistbulk) the same call
// says what each is. The records are the ones Windows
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
#ifdef __APPLE__
#include <sys/attr.h>
#include <sys/vnode.h>

#include "src/mac/mac.h"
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

#ifdef __APPLE__
// A folder whose name's extension says the system shows it as one item.
inline uint32_t package_bit(const char* name, int len, uint32_t attrs)
{
    if (!(attrs & os::kAttrDir))
        return 0;
    for (int i = len - 1; i > 0; --i) {
        if (name[i] == '.')
            return mac::package_ext(name + i, len - i) ? os::kAttrPackage : 0;
        if (name[i] == ' ' || len - i > 24)
            break;   // (no extension is that long, or has a space)
    }
    return 0;
}
#endif

// What `name` in the folder `fd` is. False when it is gone since it was listed.
bool ask(int fd, const char* name, Item& out)
{
    mode_t mode = 0;
#ifndef __linux__
    uint32_t flags = 0;
#endif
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
    flags     = st.st_flags;
    out.size  = (int64_t)st.st_size;
    out.mtime = os::ticks_of(st.st_mtimespec.tv_sec, st.st_mtimespec.tv_nsec);
    // (A volume that keeps no such date says 1970: none.)
    out.ctime = st.st_birthtimespec.tv_sec ? os::ticks_of(st.st_birthtimespec.tv_sec, st.st_birthtimespec.tv_nsec) : 0;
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
#ifdef __APPLE__
    out.attrs = os::attrs_of(mode, name, to_dir, flags);
    {
        // (Asked by a whole path too: the name is its last part.)
        const char* leaf = strrchr(name, '/');
        leaf             = leaf ? leaf + 1 : name;
        out.attrs |= package_bit(leaf, (int)strlen(leaf), out.attrs);
    }
#else
    out.attrs = os::attrs_of(mode, name, to_dir);
#endif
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
#elif defined(__APPLE__)
    // The names with what each is, a buffer at a time, in one call for them
    // all: no item is asked again but a link (does it lead to a folder?).
    struct attrlist want{};
    want.bitmapcount = ATTR_BIT_MAP_COUNT;
    want.commonattr  = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME | ATTR_CMN_ERROR | ATTR_CMN_OBJTYPE | ATTR_CMN_CRTIME |
                       ATTR_CMN_MODTIME | ATTR_CMN_FLAGS | ATTR_CMN_ACCESSMASK;
    want.dirattr     = ATTR_DIR_MOUNTSTATUS;
    want.fileattr    = ATTR_FILE_DATALENGTH;
    std::vector<char> buffer(256 * 1024);
    bool              plain = false;   // the volume cannot answer so: each name asked by itself
    for (;;) {
        const int n = ::getattrlistbulk(fd, &want, buffer.data(), buffer.size(), FSOPT_PACK_INVAL_ATTRS);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == ENOTSUP || errno == EINVAL) {
                plain = true;
                break;
            }
            error = os::error_of(errno);
            break;
        }
        if (n == 0)
            break;
        const char* at = buffer.data();
        for (int i = 0; i < n; ++i) {
            const char* rec = at;
            uint32_t    length;
            memcpy(&length, rec, sizeof length);
            at += length;
            const char* p = rec + sizeof length;
            attribute_set_t got;
            memcpy(&got, p, sizeof got);
            p += sizeof got;
            // Every common one asked for is there, in the system's own order
            // (the error first, then by the bits' order), whether the volume
            // could say it or not (`got` says which it could); then a folder's
            // own or a file's own, by what the item is.
            uint32_t failed = 0;
            memcpy(&failed, p, sizeof failed);
            p += sizeof failed;
            attrreference_t ref;
            memcpy(&ref, p, sizeof ref);
            const char* name = p + ref.attr_dataoffset;
            const int   len  = ref.attr_length > 0 ? (int)ref.attr_length - 1 : 0;
            p += sizeof ref;
            fsobj_type_t type = VNON;
            memcpy(&type, p, sizeof type);
            p += sizeof type;
            struct timespec made{}, written{};
            memcpy(&made, p, sizeof made);
            p += sizeof made;
            memcpy(&written, p, sizeof written);
            p += sizeof written;
            uint32_t flags = 0, access = 0;
            memcpy(&access, p, sizeof access);
            p += sizeof access;
            memcpy(&flags, p, sizeof flags);
            p += sizeof flags;
            uint32_t mounted = 0;
            off_t    size    = 0;
            if (type == VDIR)
                memcpy(&mounted, p, sizeof mounted);
            else
                memcpy(&size, p, sizeof size);
            if (name < rec || name + len >= at)
                continue;   // (never: a name outside its own record)
            if (len <= 0 || len >= 0xFFFF || (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]))))
                continue;
            Item it;
            const uint32_t need = ATTR_CMN_NAME | ATTR_CMN_OBJTYPE | ATTR_CMN_MODTIME | ATTR_CMN_FLAGS | ATTR_CMN_ACCESSMASK;
            if (failed || (got.commonattr & need) != need || written.tv_sec == 0 || (type != VREG && type != VDIR && type != VLNK) ||
                (type == VREG && !(got.fileattr & ATTR_FILE_DATALENGTH)) || (type == VDIR && (mounted || (flags & SF_FIRMLINK)))) {
                // Asked by itself: what the volume would not say of it in the
                // list; what is no file, folder or link (a pipe, a device);
                // and a folder another volume is mounted on or stands in for
                // (the list says the folder underneath: its dates, not the
                // volume's).
                if (ask(fd, name, it))
                    each(it);
                continue;
            }
            const mode_t mode = (mode_t)(access & 07777) | (type == VDIR ? S_IFDIR : type == VLNK ? S_IFLNK : type == VREG ? S_IFREG : 0);
            bool         to_dir = false;
            if (type == VLNK) {
                struct stat target;
                to_dir = ::fstatat(fd, name, &target, 0) == 0 && S_ISDIR(target.st_mode);
            }
            it.name  = name;
            it.len   = len;
            it.attrs = os::attrs_of(mode, name, to_dir, flags);
            it.attrs |= package_bit(name, len, it.attrs);
            it.size  = (it.attrs & os::kAttrDir) ? 0 : (int64_t)size;
            it.mtime = os::ticks_of(written.tv_sec, written.tv_nsec);
            it.ctime = (got.commonattr & ATTR_CMN_CRTIME) && made.tv_sec ? os::ticks_of(made.tv_sec, made.tv_nsec) : 0;
            each(it);
        }
        if (!between())
            break;
    }
    if (!plain) {
        ::close(fd);
        return error;
    }
    // (fdopendir starts where the handle is: back at the folder's first name.)
    ::lseek(fd, 0, SEEK_SET);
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
    // (Asked by its whole path: hidden is by its own name's dot -- and by the
    // item's own flag, where the system keeps one.)
#ifdef __APPLE__
    e.attrs = it.attrs;
#else
    e.attrs = it.attrs & ~os::kAttrHidden;
#endif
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

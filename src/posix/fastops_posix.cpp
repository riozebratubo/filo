// What Filo's copy / move / delete engine (src/fastops.cpp) asks of the
// system (src/fastops_os.h), on Linux and macOS: each over one item's own
// calls (src/posix/fileops_posix.h). Errors go back as the engine carries
// them, an HRESULT's number around the error shared code tests (os::err).
#include "src/fastops_os.h"

#include "src/posix/fileops_posix.h"
#include "src/posix/os_posix.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/sysmacros.h>
#endif
#include <unistd.h>

#ifdef __APPLE__
#include "src/mac/mac.h"
#include <sys/attr.h>
#include <sys/mount.h>
#endif

namespace fx {
namespace fastops {
namespace sys {

Hr hr_of(uint32_t error) { return error == 0 ? kOk : (Hr)(int32_t)(0x80070000u | (error & 0xFFFFu)); }

bool job_wide(Hr hr)
{
    const uint32_t e = (uint32_t)hr & 0xFFFFu;
    return e == os::err::disk_full || e == os::err::over_quota || e == os::err::write_protect || e == os::err::no_device ||
           e == os::err::not_ready || e == os::err::net_name_gone || e == os::err::net_unreachable;
}

bool stat(const PathStr& p, Seen& s)
{
    os::Info i;
    if (!os::stat(p, i))
        return false;
    s.attrs = i.attrs;
    s.size  = (uint64_t)i.size;
    s.time  = (uint64_t)i.mtime;
    s.made  = (uint64_t)i.ctime;
    return true;
}

uint32_t attrs_of(const PathStr& p) { return os::attrs(p); }

bool same_file(const PathStr& a, const PathStr& b)
{
    struct stat sa, sb;
    return ::stat(a.c_str(), &sa) == 0 && ::stat(b.c_str(), &sb) == 0 && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

bool inside_by_id(const PathStr& inner, const PathStr& outer)
{
    struct stat so;
    if (::stat(outer.c_str(), &so) != 0)
        return false;
    PathStr at = inner;
    for (;;) {
        struct stat si;
        if (::stat(at.c_str(), &si) == 0 && si.st_dev == so.st_dev && si.st_ino == so.st_ino)
            return true;
        while (at.size() > 1 && at.back() == '/')
            at.pop_back();
        const size_t cut = at.find_last_of('/');
        if (cut == PathStr::npos || at.size() <= 1)
            return false;
        at.erase(cut == 0 ? 1 : cut);
    }
}

// The one attribute an item can be given here is read-only: nobody may write
// it, or its owner may again (a link has no mode of its own; a folder's
// write bit is who may add to it, and is left alone). Hidden is the name's.
bool set_own_attrs(const PathStr& p, uint32_t attrs)
{
    struct stat st;
    if (::lstat(p.c_str(), &st) != 0) {
        os::set_last_error(os::error_of(errno));
        return false;
    }
    if (!S_ISREG(st.st_mode))
        return true;
    const bool   read_only = (attrs & os::kAttrReadOnly) != 0;
    const mode_t now       = st.st_mode & 07777;
    const mode_t want      = read_only ? (now & ~(mode_t)0222) : ((now & 0222) ? now : (now | 0200));
    if (want == now)
        return true;
    if (::chmod(p.c_str(), want) == 0)
        return true;
    os::set_last_error(os::error_of(errno));
    return false;
}

bool delete_item(const PathStr& p)
{
    const int e = pfile::remove_item(p);
    if (e == 0)
        return true;
    os::set_last_error(os::error_of(e));
    return false;
}

// A link is a link; nothing else stands for another item here.
bool is_link(const PathStr&, uint32_t attrs) { return (attrs & os::kAttrLink) != 0; }

// (Whoever shows a folder hears of its changes from the kernel.)
void notify_dirs(const std::vector<PathStr>&) {}

// On a volume that is taken out: one the kernel marks so.
bool removable(const PathStr& p)
{
#ifdef __linux__
    struct stat st;
    if (::stat(p.c_str(), &st) != 0)
        return false;
    char path[96];
    // (A partition's device has no such mark of its own: its disk's, one up.)
    for (const char* form : { "/sys/dev/block/%u:%u/removable", "/sys/dev/block/%u:%u/../removable" }) {
        snprintf(path, sizeof path, form, major(st.st_dev), minor(st.st_dev));
        const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            continue;
        char      mark = 0;
        const bool got = ::read(fd, &mark, 1) == 1;
        ::close(fd);
        if (got)
            return mark == '1';
    }
#elif defined(__APPLE__)
    return mac::disk_facts(p).removable;
#else
    (void)p;
#endif
    return false;
}

// (Every name is bytes the journal writes as they are.)
bool journal_safe(const Char*, int) { return true; }

void raise(volatile long& flag) { __atomic_store_n(const_cast<long*>(&flag), 1L, __ATOMIC_SEQ_CST); }

Hr copy_file(const PathStr& src, const PathStr& dst, bool fresh, bool restartable, volatile long* stop,
             const std::function<Next(bool, uint64_t)>& step)
{
    const unsigned flags = fresh ? pfile::kFresh : restartable ? pfile::kResume : 0u;
    const int      e     = pfile::copy_item(src, dst, flags, [&](uint64_t at) {
        if (stop && __atomic_load_n(const_cast<long*>(stop), __ATOMIC_SEQ_CST))
            return pfile::Next::Cancel;
        switch (step ? step(true, at) : Next::Go) {
        case Next::Cancel: return pfile::Next::Cancel;
        // Filo is ending: a restartable copy keeps what it has for the next start.
        case Next::Stop: return restartable ? pfile::Next::Stop : pfile::Next::Cancel;
        default: return pfile::Next::Go;
        }
    });
    return e == ECANCELED ? hr_of(os::err::cancelled) : hr_of(os::error_of(e));
}

Hr move_into_place(const PathStr& from, const PathStr& to, bool replace)
{
    return hr_of(os::error_of(pfile::rename_item(from, to, replace)));
}

// The same bytes in both, `b` read from the disk itself: what the kernel
// keeps of it in memory is let go first, so the read goes to the disk.
bool same_bytes(const PathStr& a, const PathStr& b, const std::function<bool()>& cancelled)
{
    // What is no file has no bytes to read: a link is the same when it names
    // the same, anything else when it is the same kind of thing.
    struct stat sa, sb;
    if (::lstat(a.c_str(), &sa) != 0 || ::lstat(b.c_str(), &sb) != 0)
        return false;
    if (!S_ISREG(sa.st_mode) || !S_ISREG(sb.st_mode)) {
        if ((sa.st_mode & S_IFMT) != (sb.st_mode & S_IFMT))
            return false;
        if (!S_ISLNK(sa.st_mode))
            return true;
        char      ta[4096], tb[4096];
        const ssize_t na = ::readlink(a.c_str(), ta, sizeof ta), nb = ::readlink(b.c_str(), tb, sizeof tb);
        return na >= 0 && na == nb && memcmp(ta, tb, (size_t)na) == 0;
    }
    const int fa = ::open(a.c_str(), O_RDONLY | O_CLOEXEC);
    if (fa < 0)
        return false;
    const int fb = ::open(b.c_str(), O_RDONLY | O_CLOEXEC);
    if (fb < 0) {
        ::close(fa);
        return false;
    }
#ifdef __linux__
    ::fdatasync(fb);
    ::posix_fadvise(fb, 0, 0, POSIX_FADV_DONTNEED);
    ::posix_fadvise(fb, 0, 0, POSIX_FADV_SEQUENTIAL);
    ::posix_fadvise(fa, 0, 0, POSIX_FADV_SEQUENTIAL);
#elif defined(__APPLE__)
    ::fsync(fb);
    ::fcntl(fb, F_NOCACHE, 1);   // read from the disk, past what the kernel keeps of it
    ::fcntl(fb, F_RDAHEAD, 1);
    ::fcntl(fa, F_RDAHEAD, 1);
#endif
    const size_t      kChunk = 1u << 20;
    std::vector<char> ba(kChunk), bb(kChunk);
    auto fill = [](int fd, char* to, size_t len) -> ssize_t {
        size_t got = 0;
        while (got < len) {
            const ssize_t n = ::read(fd, to + got, len - got);
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                return -1;
            }
            if (n == 0)
                break;
            got += (size_t)n;
        }
        return (ssize_t)got;
    };
    bool same = true;
    while (same && !cancelled()) {
        const ssize_t n = fill(fb, bb.data(), kChunk);
        const ssize_t m = n < 0 ? -1 : fill(fa, ba.data(), kChunk);
        if (n < 0 || m != n || memcmp(ba.data(), bb.data(), (size_t)n) != 0)
            same = false;
        else if ((size_t)n < kChunk)
            break;
    }
    ::close(fa);
    ::close(fb);
    return same && !cancelled();
}

bool copies_links() { return true; }

#ifdef __APPLE__
// "._name" beside "name", in AppleDouble's form, on a volume that keeps no
// extended attributes itself: the system wrote it, reads it back as the
// item's attributes, and takes it away with the item.
bool sidecar(const PathStr& dir, const char* name)
{
    if (name[0] != '.' || name[1] != '_' || !name[2])
        return false;
    // (pathconf's _PC_XATTR_SIZE_BITS says 31 for FAT too: the system's stand-in counts.)
    struct
    {
        uint32_t                length;
        vol_capabilities_attr_t caps;
    } __attribute__((aligned(4), packed)) vol;
    struct attrlist want = {};
    want.bitmapcount     = ATTR_BIT_MAP_COUNT;
    want.volattr         = ATTR_VOL_INFO | ATTR_VOL_CAPABILITIES;
    struct statfs fs;
    if (::statfs(dir.c_str(), &fs) != 0 || ::getattrlist(fs.f_mntonname, &want, &vol, sizeof vol, 0) != 0)
        return false;
    if ((vol.caps.valid[VOL_CAPABILITIES_INTERFACES] & VOL_CAP_INT_EXTENDED_ATTR) &&
        (vol.caps.capabilities[VOL_CAPABILITIES_INTERFACES] & VOL_CAP_INT_EXTENDED_ATTR))
        return false;   // the volume keeps them itself: a "._name" there is somebody's file
    struct stat st;
    if (::lstat((dir + "/" + (name + 2)).c_str(), &st) != 0)
        return false;
    const PathStr at = dir + "/" + name;
    if (::lstat(at.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    const int fd = ::open(at.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    unsigned char head[4] = {};
    const bool    is      = ::read(fd, head, 4) == 4 && head[0] == 0x00 && head[1] == 0x05 && head[2] == 0x16 && head[3] == 0x07;
    ::close(fd);
    return is;
}
#else
bool sidecar(const PathStr&, const char*) { return false; }
#endif

// A folder's mode, dates and extended attributes given to its copy.
void carry_folder(const PathStr& original, const PathStr& copy) { pfile::carry_meta(original, copy, false); }

} // namespace sys
} // namespace fastops
} // namespace fx

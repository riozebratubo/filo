// One item's changes on the disk, and the helper that makes them as root --
// see fileops_posix.h.
#include "src/posix/fileops_posix.h"

#include "src/posix/os_posix.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/statvfs.h>
#include <sys/syscall.h>
#ifndef FICLONE
#define FICLONE _IOW(0x94, 9, int)
#endif
#endif
#ifdef __APPLE__
#include <copyfile.h>
#include <crt_externs.h>
#include <poll.h>
#include <sys/clonefile.h>

#include <functional>
#endif

extern char** environ;

namespace fx {
namespace pfile {

namespace {

const size_t kChunk = 1u << 20;   // what a copy is told about, and can be paused, slowed or stopped at

// Extended attributes (a file's tags, its access list, what a program keeps
// on it), as far as the copy's volume takes them: none refused is an error.
void carry_xattrs_fd(int in, int out)
{
#ifdef __linux__
    const ssize_t len = ::flistxattr(in, nullptr, 0);
    if (len <= 0)
        return;
    std::vector<char> names((size_t)len);
    const ssize_t     got = ::flistxattr(in, names.data(), names.size());
    std::vector<char> value;
    for (ssize_t at = 0; at < got; at += (ssize_t)strlen(names.data() + at) + 1) {
        const char*   name = names.data() + at;
        const ssize_t n    = ::fgetxattr(in, name, nullptr, 0);
        if (n < 0)
            continue;
        value.resize((size_t)n);
        if (::fgetxattr(in, name, value.data(), value.size()) == n)
            (void)::fsetxattr(out, name, value.data(), (size_t)n, 0);
    }
#elif defined(__APPLE__)
    // (The system's own: the attributes -- a file's tags, where it was
    // downloaded from, its resource fork -- and its access list.)
    (void)::fcopyfile(in, out, nullptr, COPYFILE_XATTR | COPYFILE_ACL);
#else
    (void)in;
    (void)out;
#endif
}

void carry_xattrs_path(const char* src, const char* dst)
{
#ifdef __linux__
    const ssize_t len = ::llistxattr(src, nullptr, 0);
    if (len <= 0)
        return;
    std::vector<char> names((size_t)len);
    const ssize_t     got = ::llistxattr(src, names.data(), names.size());
    std::vector<char> value;
    for (ssize_t at = 0; at < got; at += (ssize_t)strlen(names.data() + at) + 1) {
        const char*   name = names.data() + at;
        const ssize_t n    = ::lgetxattr(src, name, nullptr, 0);
        if (n < 0)
            continue;
        value.resize((size_t)n);
        if (::lgetxattr(src, name, value.data(), value.size()) == n)
            (void)::lsetxattr(dst, name, value.data(), (size_t)n, 0);
    }
#elif defined(__APPLE__)
    (void)::copyfile(src, dst, nullptr, COPYFILE_XATTR | COPYFILE_ACL | COPYFILE_NOFOLLOW);
#else
    (void)src;
    (void)dst;
#endif
}

void times_of(const struct stat& st, struct timespec ts[2])
{
#ifdef __APPLE__
    ts[0] = st.st_atimespec;
    ts[1] = st.st_mtimespec;
#else
    ts[0] = st.st_atim;
    ts[1] = st.st_mtim;
#endif
}

// The mode a copy gets: the original's -- but its set-user and set-group bits
// only where the copy is the same owner's and group's as the original (asked of
// the copy itself, by its handle or its path, once its owner has been given or
// not). Kept otherwise, a copy made by the administrator's helper was root's
// own with the bit that runs it as root, whatever its bytes; what `cp` does
// without -p.
mode_t carried_mode(const struct stat& original, int copy_fd, const char* copy_path)
{
    mode_t      mode = original.st_mode & 07777;
    struct stat copy;
    const bool  asked = copy_fd >= 0 ? ::fstat(copy_fd, &copy) == 0 : copy_path && ::lstat(copy_path, &copy) == 0;
    if (!asked || copy.st_uid != original.st_uid)
        mode &= ~(mode_t)S_ISUID;
    if (!asked || copy.st_gid != original.st_gid)
        mode &= ~(mode_t)S_ISGID;
    return mode;
}

// A name beside `dst` nothing has: where a copy that takes a file's place is
// written first (".filopart", as the fast engine's own: src/fastops.cpp).
PathStr part_beside(const PathStr& dst)
{
    static std::atomic<unsigned> n{ 0 };
    const size_t                 cut = dst.find_last_of('/');
    return dst.substr(0, cut == PathStr::npos ? 0 : cut + 1) + ".filo-" + std::to_string((long)::getpid()) + "-" +
           std::to_string(++n) + ".filopart";
}

// Whether something that is no plain file -- a link, a pipe -- has an item in
// its way that it is to take the place of: 0 none (or kFresh: made under its
// own name, refused when that is taken), 1 one there, else an errno (a
// folder: that is the caller's to merge or refuse).
int in_the_way(const char* dst, unsigned flags, bool& taken)
{
    taken = false;
    if (flags & kFresh)
        return 0;
    struct stat there;
    if (::lstat(dst, &there) != 0)
        return 0;
    if (S_ISDIR(there.st_mode))
        return EISDIR;
    taken = true;
    return 0;
}

bool write_whole(int fd, const char* buf, size_t len)
{
    while (len > 0) {
        const ssize_t n = ::write(fd, buf, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        buf += n;
        len -= (size_t)n;
    }
    return true;
}

#ifdef __APPLE__
// copyfile's word on how far it is: told on (every kChunk), and stopped when
// the answer says so.
struct CopyTold
{
    const std::function<int(uint64_t)>* told;
    uint64_t                            last   = 0;
    int                                 stop   = 0;
    int                                 failed = 0;
};

int copy_said(int what, int stage, copyfile_state_t state, const char*, const char*, void* ctx)
{
    CopyTold& t = *static_cast<CopyTold*>(ctx);
    // What went wrong ends the copy here: told to go on, copyfile tries the
    // same write again and again (a full disk never ended).
    if (stage == COPYFILE_ERR) {
        t.failed = errno ? errno : EIO;
        return COPYFILE_QUIT;
    }
    if (what != COPYFILE_COPY_DATA || stage != COPYFILE_PROGRESS)
        return COPYFILE_CONTINUE;
    off_t done = 0;
    if (::copyfile_state_get(state, COPYFILE_STATE_COPIED, &done) != 0 || (uint64_t)done < t.last + kChunk)
        return COPYFILE_CONTINUE;
    t.last = (uint64_t)done;
    if (const int e = (*t.told)(t.last)) {
        t.stop = e;
        return COPYFILE_QUIT;
    }
    return COPYFILE_CONTINUE;
}
#endif

// A file's bytes from `off` on. 0, an errno, or ECANCELED with `keep` saying
// whether what is there stays.
// `sparse`: the file has parts that were never written (a virtual disk, a
// download still being filled): only what is written is read and copied, and
// the copy has the same parts left out. Read and written through, such a
// file's copy was as large on the disk as the file says it is -- a 100 GB
// disk image holding 2 GB filled the volume.
int copy_bytes(int in, int out, uint64_t off, uint64_t size, const Step& step, bool& keep, bool sparse)
{
    keep = false;
    auto told = [&](uint64_t at) -> int {
        if (!step)
            return 0;
        const Next n = step(at);
        if (n == Next::Go)
            return 0;
        keep = n == Next::Stop;
        return ECANCELED;
    };
#ifdef __linux__
    // The whole file as the original's own blocks, where the volume can.
    if (off == 0 && size > 0 && ::ioctl(out, FICLONE, in) == 0)
        return told(size);
    bool by_kernel     = true;
    bool kernel_copied = false;   // its own copy has brought something
#else
    bool by_kernel = false;
#endif
#ifdef __APPLE__
    // The whole file by the system's own copy, which says how far it is; a
    // copy carried on from its first part, and what that copy refuses, is
    // read and written below. So is a file with parts that were never
    // written: the system's copy is not known to leave them out, and the
    // reading below goes by the written parts alone.
    if (off == 0 && size > 0 && !sparse) {
        const std::function<int(uint64_t)> on = told;
        CopyTold                           t;
        t.told = &on;
        copyfile_state_t state = ::copyfile_state_alloc();
        ::copyfile_state_set(state, COPYFILE_STATE_STATUS_CB, (const void*)&copy_said);
        ::copyfile_state_set(state, COPYFILE_STATE_STATUS_CTX, &t);
        const int r = ::fcopyfile(in, out, state, COPYFILE_DATA);
        const int e = errno;
        ::copyfile_state_free(state);
        if (t.stop)
            return t.stop;
        if (r == 0)
            return t.last == size ? 0 : told(size);
        if (t.failed)
            return t.failed;
        if (e != ENOTSUP && e != EINVAL)
            return e ? e : EIO;
        if (::lseek(in, 0, SEEK_SET) < 0 || ::lseek(out, 0, SEEK_SET) < 0 || ::ftruncate(out, 0) != 0)
            return errno;
    }
#endif
    std::vector<char> buf;
    bool              holes    = false;   // some part was passed over: the copy's length is set at the end
    uint64_t          data_end = off;     // (sparse) where the written part being copied ends
#ifndef SEEK_DATA
    sparse = false;
#endif
    for (;;) {
        ssize_t n    = 0;
        size_t  want = kChunk;
#ifdef SEEK_DATA
        if (sparse && off >= data_end) {
            // The next written part: where it starts, and where it ends.
            const off_t data = ::lseek(in, (off_t)off, SEEK_DATA);
            if (data < 0 && errno == ENXIO) {
                // Nothing written from here to the end: the copy is as long.
                const off_t end = ::lseek(in, 0, SEEK_END);
                if (end > (off_t)off)
                    off = (uint64_t)end;
                if (::ftruncate(out, (off_t)off) != 0)
                    return errno;
                return told(off);
            }
            const off_t hole = data < 0 ? -1 : ::lseek(in, data, SEEK_HOLE);
            if (hole < 0) {
                sparse = false;   // the volume cannot say: read through
                if (::lseek(in, (off_t)off, SEEK_SET) < 0)
                    return errno;
            } else {
                if ((uint64_t)data > off) {
                    holes = true;
                    off   = (uint64_t)data;
                }
                data_end = (uint64_t)hole;
                if (::lseek(in, (off_t)off, SEEK_SET) < 0 || ::lseek(out, (off_t)off, SEEK_SET) < 0)
                    return errno;
            }
        }
        if (sparse && data_end - off < want)
            want = (size_t)(data_end - off);
#endif
#ifdef __linux__
        if (by_kernel) {
            n = ::copy_file_range(in, nullptr, out, nullptr, want, 0);
            if (n < 0 && (errno == EXDEV || errno == EINVAL || errno == ENOSYS || errno == EOPNOTSUPP || errno == EBADF ||
                          errno == ETXTBSY || errno == EPERM || errno == EACCES)) {
                // Not between these two (another kind of volume, an old kernel): read and written.
                by_kernel = false;
                if (::lseek(in, (off_t)off, SEEK_SET) < 0 || ::lseek(out, (off_t)off, SEEK_SET) < 0)
                    return errno;
                continue;
            }
            // Nothing by its first call: a file the kernel makes up as it is
            // read (/proc, /sys) says it is empty, and kernels 5.3 to 5.18
            // answered "the end" and copied nothing -- an empty copy, said to
            // be done. Read through instead, which ends at its real end.
            if (n == 0 && !kernel_copied) {
                by_kernel = false;
                continue;
            }
            kernel_copied = kernel_copied || n > 0;
        }
#endif
        if (!by_kernel) {
            if (buf.empty())
                buf.resize(1u << 20);
            n = ::read(in, buf.data(), std::min(buf.size(), want));
            if (n > 0 && !write_whole(out, buf.data(), (size_t)n))
                return errno;
        }
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return errno;
        }
        if (n == 0) {
            // (The file ended inside what was to be written: it was cut meanwhile.)
            if (holes && ::ftruncate(out, (off_t)off) != 0)
                return errno;
            return 0;
        }
        off += (uint64_t)n;
        if (const int stop = told(off))
            return stop;
    }
}

} // namespace

int copy_item(const PathStr& src, const PathStr& dst, unsigned flags, const Step& step)
{
    struct stat st;
    if (::lstat(src.c_str(), &st) != 0)
        return errno;
    if (S_ISDIR(st.st_mode))
        return EISDIR;
    struct timespec ts[2];
    times_of(st, ts);
    if (!S_ISREG(st.st_mode)) {
        // Over what is there: made beside it and put in its place once it is
        // whole, as a file's copy is (below). What was there was taken away
        // first, and a link or a device that then could not be made (no leave
        // for it, a volume that keeps none) left nothing under the name.
        bool taken = false;
        if (const int e = in_the_way(dst.c_str(), flags, taken))
            return e;
        const PathStr made = taken ? part_beside(dst) : dst;
        if (S_ISLNK(st.st_mode)) {
            std::vector<char> to(4096);
            ssize_t           n;
            while ((n = ::readlink(src.c_str(), to.data(), to.size())) == (ssize_t)to.size())
                to.resize(to.size() * 2);
            if (n < 0)
                return errno;
            if (::symlink(std::string(to.data(), (size_t)n).c_str(), made.c_str()) != 0)
                return errno;
        } else if (::mknod(made.c_str(), st.st_mode & ~(mode_t)(S_ISUID | S_ISGID), st.st_rdev) != 0)
            return errno;
        carry_xattrs_path(src.c_str(), made.c_str());
        if (flags & kKeepOwner)
            (void)::lchown(made.c_str(), st.st_uid, st.st_gid);
        (void)::utimensat(AT_FDCWD, made.c_str(), ts, AT_SYMLINK_NOFOLLOW);
        if (taken && ::rename(made.c_str(), dst.c_str()) != 0) {
            const int e = errno;
            (void)::unlink(made.c_str());
            return e;
        }
        return 0;
    }

    // Never onto itself: the same file under another spelling of its name (a
    // volume that finds names whatever their case), or by a second name it
    // has (a hard link) -- writing "over" it would empty the original.
    {
        struct stat there;
        if (::lstat(dst.c_str(), &there) == 0 && there.st_dev == st.st_dev && there.st_ino == st.st_ino)
            return (flags & kFresh) ? EEXIST : EINVAL;
    }
#ifdef __APPLE__
    // The whole file as the original's own blocks, where the volume can (APFS,
    // on one volume): made in one step with its mode, dates and attributes.
    // Only where nothing has the name: what is there is written over as itself.
    if (!(flags & kResume)) {
        struct stat there;
        if (::lstat(dst.c_str(), &there) != 0 &&
            ::clonefile(src.c_str(), dst.c_str(), CLONE_NOFOLLOW | ((flags & kKeepOwner) ? 0u : (unsigned)CLONE_NOOWNERCOPY)) == 0) {
            (void)::utimensat(AT_FDCWD, dst.c_str(), ts, AT_SYMLINK_NOFOLLOW);
            // (Whole in one step: told once. Cancelled, it goes; stopped to
            // be carried on, it stays -- there is nothing left to carry on.)
            const Next next = step ? step((uint64_t)st.st_size) : Next::Go;
            if (next == Next::Cancel)
                (void)::unlink(dst.c_str());
            return next == Next::Go ? 0 : ECANCELED;
        }
        if ((flags & kFresh) && errno == EEXIST)
            return EEXIST;
    }
#endif
    const int in = ::open(src.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (in < 0)
        return errno;
    int      out   = -1;
    bool     made  = false;
    uint64_t start = 0;
    PathStr  part;   // where the copy is written until it is whole, when it takes a file's place
    if (flags & kFresh) {
        out  = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        made = out >= 0;
    } else if (flags & kResume) {
        out = ::open(dst.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
        // (Its first part taken away meanwhile: begun again, not "not found".)
        if (out < 0 && errno == ENOENT) {
            out  = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
            made = out >= 0;
        }
        struct stat part;
        if (out >= 0 && (::fstat(out, &part) != 0 || !S_ISREG(part.st_mode) || (uint64_t)part.st_size > (uint64_t)st.st_size)) {
            ::close(out);
            ::close(in);
            return EINVAL;   // not this copy's first part
        }
        if (out >= 0) {
            // Carried on from where the part and the original stop being the
            // same, not from the part's length: after a power cut a file can
            // be as long as it was said to be with nothing in its last
            // stretch, and the copy carried on behind that was whole in size
            // and wrong inside. (Read once, both: less than copying it again.)
            const uint64_t had  = (uint64_t)part.st_size;
            const int      look = ::open(dst.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
            if (look >= 0) {
                std::vector<char> a(kChunk), b(kChunk);
                while (start < had) {
                    const size_t  want = (size_t)std::min<uint64_t>(kChunk, had - start);
                    const ssize_t na   = ::pread(in, a.data(), want, (off_t)start);
                    const ssize_t nb   = ::pread(look, b.data(), want, (off_t)start);
                    if ((na < 0 || nb < 0) && errno == EINTR)
                        continue;
                    const size_t both = na > 0 && nb > 0 ? (size_t)std::min(na, nb) : 0;
                    size_t       same = 0;
                    while (same < both && a[same] == b[same])
                        ++same;
                    start += same;
                    if (same < want)
                        break;
                    if (step && step(start) != Next::Go) {
                        ::close(look);
                        ::close(out);
                        ::close(in);
                        return ECANCELED;   // (what was there stays: it is the copy's first part)
                    }
                }
                ::close(look);
            }
            if (start < had && ::ftruncate(out, (off_t)start) != 0)
                start = 0, (void)::ftruncate(out, 0);
            if (::lseek(in, (off_t)start, SEEK_SET) < 0 || ::lseek(out, (off_t)start, SEEK_SET) < 0) {
                const int e = errno;
                ::close(out);
                ::close(in);
                return e;
            }
        }
    } else {
        // Over what is there: a file is written over as itself; anything
        // else (a link: never through it) goes first.
        struct stat there;
        const bool  was = ::lstat(dst.c_str(), &there) == 0;
        if (was && S_ISDIR(there.st_mode)) {
            ::close(in);
            return EISDIR;
        }
        if (was && !S_ISREG(there.st_mode) && ::unlink(dst.c_str()) != 0) {
            const int e = errno;
            ::close(in);
            return e;
        }
        made = !was || !S_ISREG(there.st_mode);
        if (!made) {
            // A file there now: the copy is written beside it and takes its
            // name once it is whole. Written over where it lay, a copy that
            // failed or was cancelled half-way left its first part under the
            // name, and the file that had it was gone. (Still the owner's it
            // was, where that is this user's to give. Where the folder takes
            // no new file -- only the file itself may be written -- it is
            // written over as before: there is no other way.)
            // One nobody may write is not replaced unasked: refused, as
            // writing over it was (the rename asks nothing of the file).
            if (::faccessat(AT_FDCWD, dst.c_str(), W_OK, AT_EACCESS) != 0) {
                const int e = errno;
                ::close(in);
                return e;
            }
            // Where the volume has no room for both it is written over as
            // before: a large file replaced on a nearly full volume said
            // "no space" though the new one fits in the old one's place.
            struct statvfs vfs;
            const bool     room = ::statvfs(dst.c_str(), &vfs) != 0 || (uint64_t)vfs.f_bavail * vfs.f_frsize >= (uint64_t)st.st_size;
            part                = room ? part_beside(dst) : PathStr();
            out                 = room ? ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600) : -1;
            if (out < 0)
                part.clear();
            else if (!(flags & kKeepOwner))
                (void)::fchown(out, there.st_uid, there.st_gid);
        }
        if (out < 0)
            out = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    }
    if (out < 0) {
        const int e = errno;
        ::close(in);
        return e;
    }
    if (start > 0 && step && step(start) != Next::Go) {
        ::close(out);
        ::close(in);
        return ECANCELED;   // (what was there stays: it is the copy's first part)
    }
    bool keep = false;
    // (Fewer blocks than its length takes: parts of it were never written.)
    const bool sparse = st.st_size > (off_t)(1 << 20) && (int64_t)st.st_blocks * 512 < (int64_t)st.st_size - (int64_t)(1 << 20);
    int        e      = copy_bytes(in, out, start, (uint64_t)st.st_size, step, keep, sparse);
    // Stopped to be carried on at the next start: what there is of it is put
    // on the disk first, so the part that start finds is the part written.
    if (e == ECANCELED && keep)
        (void)::fsync(out);
    if (e == 0) {
        carry_xattrs_fd(in, out);
        if (flags & kKeepOwner)
            (void)::fchown(out, st.st_uid, st.st_gid);
        if (::fchmod(out, carried_mode(st, out, nullptr)) != 0 && errno != EPERM && errno != EOPNOTSUPP)
            e = errno;
#ifdef __APPLE__
        // (Kept out of sight in the Finder: its copy too.)
        if (st.st_flags & UF_HIDDEN)
            (void)::fchflags(out, UF_HIDDEN);
#endif
        (void)::futimens(out, ts);
    }
    if (::close(out) != 0 && e == 0)
        e = errno;
    ::close(in);
    if (!part.empty()) {
        if (e == 0 && ::rename(part.c_str(), dst.c_str()) != 0)
            e = errno;
        if (e != 0)
            (void)::unlink(part.c_str());
        return e;
    }
    if (e != 0 && !keep && (made || (flags & kResume)))
        (void)::unlink(dst.c_str());
    return e;
}

int carry_meta(const PathStr& src, const PathStr& dst, bool owner)
{
    struct stat st;
    if (::lstat(src.c_str(), &st) != 0)
        return errno;
    struct timespec ts[2];
    times_of(st, ts);
    carry_xattrs_path(src.c_str(), dst.c_str());
    if (owner)
        (void)::lchown(dst.c_str(), st.st_uid, st.st_gid);
    int e = 0;
    if (!S_ISLNK(st.st_mode) && ::chmod(dst.c_str(), carried_mode(st, -1, dst.c_str())) != 0 && errno != EPERM &&
        errno != EOPNOTSUPP)
        e = errno;
#ifdef __APPLE__
    if (st.st_flags & UF_HIDDEN) {
        struct stat there;
        if (::lstat(dst.c_str(), &there) == 0)
            (void)::lchflags(dst.c_str(), there.st_flags | UF_HIDDEN);
    }
#endif
    (void)::utimensat(AT_FDCWD, dst.c_str(), ts, AT_SYMLINK_NOFOLLOW);
    return e;
}

int make_dir(const PathStr& path) { return ::mkdir(path.c_str(), 0777) == 0 ? 0 : errno; }

int make_file(const PathStr& path)
{
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (fd < 0)
        return errno;
    ::close(fd);
    return 0;
}

int remove_item(const PathStr& path)
{
    struct stat st;
    if (::lstat(path.c_str(), &st) != 0)
        return errno;
    return (S_ISDIR(st.st_mode) ? ::rmdir(path.c_str()) : ::unlink(path.c_str())) == 0 ? 0 : errno;
}

int rename_item(const PathStr& from, const PathStr& to, bool replace)
{
    if (replace)
        return os::same_item_respelled(from, to) ? os::respell(from, to) : ::rename(from.c_str(), to.c_str()) == 0 ? 0 : errno;
#if defined(__linux__) && defined(SYS_renameat2)
    if (::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), 1 /* RENAME_NOREPLACE */) == 0)
        return 0;
    // (The item itself under another spelling of its name: src/posix/os_posix.h.)
    if (errno == EEXIST && os::same_item_respelled(from, to))
        return os::respell(from, to);
    if (errno != ENOSYS && errno != EINVAL)
        return errno;
#endif
#ifdef __APPLE__
    if (::renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) == 0)
        return 0;
    if (errno != ENOTSUP && errno != EINVAL && errno != EEXIST)
        return errno;
#endif
    // (Where it cannot be refused in one step: looked for, then moved. The
    // same item under another spelling of its name is a rename all the same.)
    struct stat there, own;
    if (::lstat(to.c_str(), &there) == 0 &&
        (::lstat(from.c_str(), &own) != 0 || own.st_dev != there.st_dev || own.st_ino != there.st_ino))
        return EEXIST;
    return ::rename(from.c_str(), to.c_str()) == 0 ? 0 : errno;
}

int set_meta(const PathStr& path, const Meta& m)
{
    struct stat st;
    if (::lstat(path.c_str(), &st) != 0)
        return errno;
    // The owner first: changing it takes the set-user bits off a mode.
    if ((m.set_uid || m.set_gid) &&
        ::lchown(path.c_str(), m.set_uid ? m.uid : (uid_t)-1, m.set_gid ? m.gid : (gid_t)-1) != 0)
        return errno;
    // (A link has no mode of its own here.)
    if (m.set_mode && !S_ISLNK(st.st_mode) && ::chmod(path.c_str(), m.mode & 07777) != 0)
        return errno;
    if (m.set_mtime || m.set_atime) {
        struct timespec ts[2];
        ts[0].tv_sec = ts[1].tv_sec = 0;
        ts[0].tv_nsec = ts[1].tv_nsec = UTIME_OMIT;
        if (m.set_atime)
            os::unix_of(m.atime, ts[0]);
        if (m.set_mtime)
            os::unix_of(m.mtime, ts[1]);
        if (::utimensat(AT_FDCWD, path.c_str(), ts, AT_SYMLINK_NOFOLLOW) != 0)
            return errno;
    }
    return 0;
}

// ---- the helper that runs as root ---------------------------------------------------
//
// Over two pipes (its standard input and output). It says "FILO1\n" once it
// is up -- the user has agreed by then. A call: the operation's letter, its
// flags, two paths (each a length and its bytes) and a Meta; the answer is
// 'R' and the errno. A copy says 'P' and the bytes so far as it goes, and
// waits each time for 'g' (go on), 'c' (stop, the partial copy removed) or
// 's' (stop, kept). What was asked for -- a folder's names, an item's mode --
// goes before the answer: 'D', its length and its bytes.

namespace {

const char kHelperArg[] = "--filo-root-helper";
const char kHello[]     = "FILO1\n";

struct Wire
{
    char     op;
    uint32_t flags;
    uint32_t a_len, b_len;
    Meta     meta;
};

bool read_whole(int fd, void* to, size_t len)
{
    char* p = (char*)to;
    while (len > 0) {
        const ssize_t n = ::read(fd, p, len);
        if (n == 0)
            return false;
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

[[noreturn]] void serve()
{
    ::signal(SIGPIPE, SIG_IGN);
    if (!write_whole(1, kHello, sizeof kHello - 1))
        ::_exit(1);
    for (;;) {
        Wire w;
        if (!read_whole(0, &w, sizeof w) || w.a_len > 65536 || w.b_len > 65536)
            ::_exit(0);   // the pipe closed: Filo is done with it, or gone
        std::string a(w.a_len, 0), b(w.b_len, 0);
        if ((w.a_len && !read_whole(0, &a[0], w.a_len)) || (w.b_len && !read_whole(0, &b[0], w.b_len)))
            ::_exit(0);
        int e = EINVAL;
        switch (w.op) {
        case 'c':
            e = copy_item(a, b, w.flags, [](uint64_t at) {
                char msg[1 + sizeof at];
                msg[0] = 'P';
                memcpy(msg + 1, &at, sizeof at);
                char ack = 'c';
                if (!write_whole(1, msg, sizeof msg) || !read_whole(0, &ack, 1))
                    return Next::Cancel;
                return ack == 'g' ? Next::Go : ack == 's' ? Next::Stop : Next::Cancel;
            });
            break;
        case 'm': e = carry_meta(a, b, (w.flags & kKeepOwner) != 0); break;
        case 'd': e = make_dir(a); break;
        case 'f': e = make_file(a); break;
        case 'x': e = remove_item(a); break;
        case 'r': e = rename_item(a, b, (w.flags & 1) != 0); break;
        case 's': e = set_meta(a, w.meta); break;
        case 'l':
        case 't': {
            std::string data;
            if (w.op == 'l') {
                // The folder's names, each with its end.
                if (DIR* d = ::opendir(a.c_str())) {
                    errno = 0;
                    while (const dirent* de = ::readdir(d)) {
                        const char* n = de->d_name;
                        if (n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0)))
                            continue;
                        data.append(n, strlen(n) + 1);
                    }
                    e = errno;
                    ::closedir(d);
                } else
                    e = errno;
            } else {
                struct stat st;
                e = ::lstat(a.c_str(), &st) == 0 ? 0 : errno;
                if (e == 0) {
                    const uint32_t mode = (uint32_t)st.st_mode;
                    data.assign((const char*)&mode, sizeof mode);
                }
            }
            if (e == 0) {
                const uint32_t len = (uint32_t)data.size();
                std::string    head(1, 'D');
                head.append((const char*)&len, sizeof len);
                if (!write_whole(1, head.data(), head.size()) || !write_whole(1, data.data(), data.size()))
                    ::_exit(0);
            }
            break;
        }
        default: break;
        }
        char          msg[1 + sizeof(int32_t)];
        const int32_t code = e;
        msg[0]             = 'R';
        memcpy(msg + 1, &code, sizeof code);
        if (!write_whole(1, msg, sizeof msg))
            ::_exit(0);
    }
}

} // namespace

void serve_if_helper(int argc, char** argv)
{
    if (argc == 2 && strcmp(argv[1], kHelperArg) == 0)
        serve();
}

#ifdef __linux__
// Before main, and before the program's own start makes a window: the helper
// is this program started again, and has nothing to show. (The arguments as
// the kernel keeps them: what runs before main is not handed them everywhere.)
__attribute__((constructor)) static void helper_at_start()
{
    // (As long as the program's own path may be, and the helper's word after
    // it: read into 512 bytes, a program in a folder deep enough was never
    // seen to be the helper, and came up as a second Filo that was root.)
    static char buf[PATH_MAX + 64];
    const int   fd = ::open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    ssize_t n = 0;
    for (;;) {
        const ssize_t got = ::read(fd, buf + n, sizeof buf - 1 - (size_t)n);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            break;
        n += got;
        if ((size_t)n >= sizeof buf - 1)
            break;
    }
    ::close(fd);
    if (n <= 0)
        return;
    buf[n] = 0;
    // Two arguments, the second the helper's word.
    const char* second = buf + strlen(buf) + 1;
    if (second >= buf + n || strcmp(second, kHelperArg) != 0)
        return;
    const char* third = second + strlen(second) + 1;
    if (third < buf + n)
        return;
    serve();
}
#elif defined(__APPLE__)
// The same on macOS, where main is the host's and makes an application first.
__attribute__((constructor)) static void helper_at_start()
{
    const int* const argc = ::_NSGetArgc();
    char*** const    argv = ::_NSGetArgv();
    if (argc && argv && *argv)
        serve_if_helper(*argc, *argv);
}
#endif

namespace {

// This program's own file.
bool own_file(char* exe, size_t cap)
{
#ifdef __linux__
    const ssize_t n = ::readlink("/proc/self/exe", exe, cap - 1);
    if (n <= 0)
        return false;
    exe[n] = 0;
    return true;
#else
    const PathStr own = os::exe_path();
    if (own.empty() || own.size() >= cap)
        return false;
    memcpy(exe, own.c_str(), own.size() + 1);
    return true;
#endif
}

// A pipe neither end of which a program started later is left holding.
int own_pipe(int fd[2])
{
#ifdef __linux__
    return ::pipe2(fd, O_CLOEXEC);
#else
    if (::pipe(fd) != 0)
        return -1;
    ::fcntl(fd[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(fd[1], F_SETFD, FD_CLOEXEC);
    return 0;
#endif
}

#ifdef __APPLE__
// macOS' own prompt for an administrator's name and password is AppleScript's
// "do shell script ... with administrator privileges". The script it runs is
// handed none of the caller's pipes, so the helper's two ends are named ones
// (FIFOs) in a folder only this user may enter, taken away once both are open.
// `pid`: the prompt's process, which lasts as long as the helper does.
// `admin` false: the same script without the prompt (FILO_HELPER_VIA=script:
// to try the script and the pipes; the helper is then this user's).
bool open_prompted(const char* exe, bool admin, pid_t& pid, int& to, int& from, PathStr& why, bool& never)
{
    char dir[] = "/tmp/filo-helper-XXXXXX";
    if (!::mkdtemp(dir)) {
        why = "the prompt for administrator rights could not be started";
        return false;
    }
    const PathStr in_path = PathStr(dir) + "/in", out_path = PathStr(dir) + "/out";
    auto          tidy    = [&] {
        ::unlink(in_path.c_str());
        ::unlink(out_path.c_str());
        ::rmdir(dir);
    };
    // (Both ends held here until the helper has its own: opening one end
    // alone waits for the other, for ever when the prompt is dismissed.)
    int hold_in = -1, hold_out = -1;
    if (::mkfifo(in_path.c_str(), 0600) != 0 || ::mkfifo(out_path.c_str(), 0600) != 0 ||
        (hold_in = ::open(in_path.c_str(), O_RDWR | O_CLOEXEC)) < 0 || (hold_out = ::open(out_path.c_str(), O_RDWR | O_CLOEXEC)) < 0) {
        if (hold_in >= 0)
            ::close(hold_in);
        tidy();
        why = "the prompt for administrator rights could not be started";
        return false;
    }
    // A text as AppleScript writes one; the shell's own quoting is the script's ("quoted form of").
    auto text = [](const PathStr& t) {
        std::string out = "\"";
        for (const char c : t) {
            if (c == '\\' || c == '"')
                out += '\\';
            out += c;
        }
        return out + "\"";
    };
    const std::string script = "do shell script \"exec \" & quoted form of " + text(exe) + " & \" " + kHelperArg +
                               " < \" & quoted form of " + text(in_path) + " & \" > \" & quoted form of " + text(out_path) +
                               (admin ? " with administrator privileges" : "");
    const char* argv[] = { "/usr/bin/osascript", "-e", script.c_str(), nullptr };
    posix_spawn_file_actions_t acts;
    posix_spawn_file_actions_init(&acts);
    posix_spawn_file_actions_addopen(&acts, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&acts, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&acts, 2, "/dev/null", O_WRONLY, 0);
    const int e = ::posix_spawn(&pid, argv[0], &acts, nullptr, const_cast<char* const*>(argv), environ);
    posix_spawn_file_actions_destroy(&acts);
    if (e != 0) {
        never = e == ENOENT;   // (no osascript: there is nothing to ask with)
        ::close(hold_in);
        ::close(hold_out);
        tidy();
        why = "the prompt for administrator rights could not be started";
        return false;
    }
    // Its first word, once the user has agreed -- or the prompt's end without one.
    char   hello[sizeof kHello - 1];
    size_t got = 0;
    bool   up  = false;
    for (;;) {
        pollfd    p = { hold_out, POLLIN, 0 };
        const int r = ::poll(&p, 1, 200);
        if (r > 0) {
            const ssize_t n = ::read(hold_out, hello + got, sizeof hello - got);
            if (n > 0)
                got += (size_t)n;
            if (got == sizeof hello) {
                up = memcmp(hello, kHello, sizeof hello) == 0;
                break;
            }
            continue;
        }
        if (r < 0 && errno != EINTR)
            break;
        int status = 0;
        if (::waitpid(pid, &status, WNOHANG) == pid) {
            pid = 0;   // dismissed, or the name and password were not an administrator's
            break;
        }
    }
    if (up) {
        // Ends of its own kind each: the helper gone is then the pipe's end.
        to   = ::open(in_path.c_str(), O_WRONLY | O_CLOEXEC);
        from = ::open(out_path.c_str(), O_RDONLY | O_CLOEXEC);
        up   = to >= 0 && from >= 0;
    }
    ::close(hold_in);
    ::close(hold_out);
    tidy();
    if (!up) {
        if (to >= 0)
            ::close(to);
        if (from >= 0)
            ::close(from);
        to = from = -1;
        if (pid > 0) {
            int status = 0;
            ::waitpid(pid, &status, 0);
        }
        pid = 0;
        why = "administrator rights were not given";
        return false;
    }
    ::signal(SIGPIPE, SIG_IGN);   // (the helper gone is an answer -- EPIPE --, not the end of Filo)
    return true;
}
#endif

#ifdef __linux__
// Filo run from an AppImage is a file inside the image's own mount, which is
// the user's alone (FUSE: not even root may look into it), so the helper
// cannot be started from there. A copy of the program is: put in a folder of
// its own that only this user may enter, on a volume programs may be run
// from, and taken away once the helper runs (or did not). "" when this is no
// AppImage, or no such copy could be made (`exe` is then tried as it is).
PathStr helper_copy(const char* exe, PathStr& folder)
{
    const char* const appdir = ::getenv("APPDIR");
    if (!::getenv("APPIMAGE") || !appdir || appdir[0] != '/' || strncmp(exe, appdir, strlen(appdir)) != 0)
        return PathStr();
    std::vector<PathStr> where;
    if (const char* run = ::getenv("XDG_RUNTIME_DIR"))
        if (run[0] == '/')
            where.push_back(run);
    const PathStr home = os::known_folder(os::Folder::Home);
    if (!home.empty())
        where.push_back(home + "/.cache");
    where.push_back("/tmp");
    for (const PathStr& at : where) {
        struct statvfs vfs;
        if (::statvfs(at.c_str(), &vfs) != 0 || (vfs.f_flag & (ST_NOEXEC | ST_RDONLY)))
            continue;
        PathStr dir = at + "/filo-helper-XXXXXX";
        if (!::mkdtemp(&dir[0]))
            continue;
        const PathStr to  = dir + "/filo";
        const int     in  = ::open(exe, O_RDONLY | O_CLOEXEC);
        const int     out = in < 0 ? -1 : ::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0700);
        bool          ok  = out >= 0;
        std::vector<char> buf(256 * 1024);
        while (ok) {
            const ssize_t n = ::read(in, buf.data(), buf.size());
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0) {
                ok = n == 0;
                break;
            }
            ok = os::write_all(out, buf.data(), (size_t)n);
        }
        if (in >= 0)
            ::close(in);
        if (out >= 0)
            ok = ::close(out) == 0 && ok;
        if (ok) {
            folder = dir;
            return to;
        }
        ::unlink(to.c_str());
        ::rmdir(dir.c_str());
    }
    return PathStr();
}
#endif

} // namespace

bool Elevated::open(PathStr& why)
{
    if (ok())
        return true;
    char exe[4096];
    if (!own_file(exe, sizeof exe)) {
        why    = "this program's own file could not be found";
        never_ = true;
        return false;
    }
#ifdef __linux__
    // (The copy an AppImage's helper is started from, gone again when this returns.)
    struct Copy
    {
        PathStr file, folder;
        ~Copy()
        {
            if (!file.empty()) {
                ::unlink(file.c_str());
                ::rmdir(folder.c_str());
            }
        }
    } copy;
    {
        const char* const how = getenv("FILO_HELPER_VIA");
        if (!(how && strcmp(how, "direct") == 0)) {
            copy.file = helper_copy(exe, copy.folder);
            if (!copy.file.empty() && copy.file.size() < sizeof exe)
                memcpy(exe, copy.file.c_str(), copy.file.size() + 1);
        }
    }
#endif
    // FILO_HELPER_VIA=direct: the helper started as the user it is (to try the
    // pipe's talk without a password; it can do no more than Filo itself).
    const char* via    = getenv("FILO_HELPER_VIA");
    const bool  direct = via && strcmp(via, "direct") == 0;
#ifdef __APPLE__
    if (!direct) {
        pid_t pid = 0;
        int   to = -1, from = -1;
        if (!open_prompted(exe, !(via && strcmp(via, "script") == 0), pid, to, from, why, never_))
            return false;
        pid_  = pid;
        to_   = to;
        from_ = from;
        return true;
    }
#endif
    int in[2], out[2];
    if (own_pipe(in) != 0) {
        why = "the prompt for administrator rights could not be started";
        return false;
    }
    if (own_pipe(out) != 0) {
        ::close(in[0]);
        ::close(in[1]);
        why = "the prompt for administrator rights could not be started";
        return false;
    }
    const char* with_prompt[] = { "pkexec", exe, kHelperArg, nullptr };
    const char* plain[]       = { exe, kHelperArg, nullptr };
    const char** argv         = direct ? plain : with_prompt;
    posix_spawn_file_actions_t acts;
    posix_spawn_file_actions_init(&acts);
    posix_spawn_file_actions_adddup2(&acts, in[0], 0);
    posix_spawn_file_actions_adddup2(&acts, out[1], 1);
    pid_t     pid = 0;
    const int e   = ::posix_spawnp(&pid, argv[0], &acts, nullptr, const_cast<char* const*>(argv), environ);
    posix_spawn_file_actions_destroy(&acts);
    ::close(in[0]);
    ::close(out[1]);
    if (e != 0) {
        never_ = e == ENOENT;   // (no pkexec: there is nothing to ask with)
        ::close(in[1]);
        ::close(out[0]);
        why = e == ENOENT ? "this system has no way to ask for administrator rights (pkexec was not found)"
                          : PathStr("the prompt for administrator rights could not be started");
        return false;
    }
    char hello[sizeof kHello - 1];
    if (!read_whole(out[0], hello, sizeof hello) || memcmp(hello, kHello, sizeof hello) != 0) {
        ::close(in[1]);
        ::close(out[0]);
        int status = 0;
        ::waitpid(pid, &status, 0);
        // (pkexec: 126 the prompt was dismissed, 127 not allowed or not asked.)
        why = WIFEXITED(status) && WEXITSTATUS(status) == 126 ? "administrator rights were not given"
                                                             : "administrator rights could not be had";
        return false;
    }
    pid_  = pid;
    to_   = in[1];
    from_ = out[0];
    return true;
}

void Elevated::close()
{
    if (to_ >= 0)
        ::close(to_);   // (the helper ends at its pipe's end)
    if (from_ >= 0)
        ::close(from_);
    to_ = from_ = -1;
    if (pid_ > 0) {
        int status = 0;
        ::waitpid(pid_, &status, 0);
    }
    pid_ = 0;
}

int Elevated::call(char op, const PathStr& a, const PathStr& b, uint32_t flags, const Meta* m, const Step* step,
                   std::string* data)
{
    if (!ok())
        return EPERM;
    Wire w{};
    w.op    = op;
    w.flags = flags;
    w.a_len = (uint32_t)a.size();
    w.b_len = (uint32_t)b.size();
    if (m)
        w.meta = *m;
    std::string msg((const char*)&w, sizeof w);
    msg += a;
    msg += b;
    if (!write_whole(to_, msg.data(), msg.size())) {
        close();
        return EPIPE;
    }
    for (;;) {
        char kind = 0;
        if (!read_whole(from_, &kind, 1)) {
            close();
            return EPIPE;
        }
        if (kind == 'P') {
            uint64_t at = 0;
            if (!read_whole(from_, &at, sizeof at)) {
                close();
                return EPIPE;
            }
            const Next next = step && *step ? (*step)(at) : Next::Go;
            const char ack  = next == Next::Go ? 'g' : next == Next::Stop ? 's' : 'c';
            if (!write_whole(to_, &ack, 1)) {
                close();
                return EPIPE;
            }
            continue;
        }
        if (kind == 'D') {
            uint32_t    len = 0;
            std::string got;
            if (!read_whole(from_, &len, sizeof len)) {
                close();
                return EPIPE;
            }
            got.resize(len);
            if (len && !read_whole(from_, &got[0], len)) {
                close();
                return EPIPE;
            }
            if (data)
                data->swap(got);
            continue;
        }
        int32_t code = EPIPE;
        if (kind != 'R' || !read_whole(from_, &code, sizeof code)) {
            close();
            return EPIPE;
        }
        return code;
    }
}

int Elevated::copy_item(const PathStr& src, const PathStr& dst, unsigned flags, const Step& step)
{
    return call('c', src, dst, flags, nullptr, &step);
}
int Elevated::carry_meta(const PathStr& src, const PathStr& dst, bool owner)
{
    return call('m', src, dst, owner ? kKeepOwner : 0, nullptr, nullptr);
}
int Elevated::make_dir(const PathStr& path) { return call('d', path, PathStr(), 0, nullptr, nullptr); }
int Elevated::make_file(const PathStr& path) { return call('f', path, PathStr(), 0, nullptr, nullptr); }
int Elevated::remove_item(const PathStr& path) { return call('x', path, PathStr(), 0, nullptr, nullptr); }
int Elevated::rename_item(const PathStr& from, const PathStr& to, bool replace)
{
    return call('r', from, to, replace ? 1 : 0, nullptr, nullptr);
}
int Elevated::set_meta(const PathStr& path, const Meta& m) { return call('s', path, PathStr(), 0, &m, nullptr); }

int Elevated::list_dir(const PathStr& path, std::vector<PathStr>& names)
{
    std::string data;
    const int   e = call('l', path, PathStr(), 0, nullptr, nullptr, &data);
    names.clear();
    if (e == 0)
        for (size_t at = 0; at < data.size();) {
            const size_t end = std::min(data.find('\0', at), data.size());
            if (end > at)
                names.emplace_back(data, at, end - at);
            at = end + 1;
        }
    return e;
}

int Elevated::stat_item(const PathStr& path, uint32_t& mode)
{
    std::string data;
    const int   e = call('t', path, PathStr(), 0, nullptr, nullptr, &data);
    if (e != 0)
        return e;
    if (data.size() != sizeof mode)
        return EIO;
    memcpy(&mode, data.data(), sizeof mode);
    return 0;
}

} // namespace pfile
} // namespace fx

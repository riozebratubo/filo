// One item's changes on the disk, and the helper that makes them as root --
// see fileops_posix.h.
#include "src/posix/fileops_posix.h"

#include "src/posix/os_posix.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <fcntl.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/syscall.h>
#ifndef FICLONE
#define FICLONE _IOW(0x94, 9, int)
#endif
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

// What is in the way of something that is no plain file taken away (never a
// folder: that is the caller's to merge or refuse).
int clear_way(const char* dst, unsigned flags)
{
    if (flags & kFresh)
        return 0;
    struct stat there;
    if (::lstat(dst, &there) != 0)
        return 0;
    if (S_ISDIR(there.st_mode))
        return EISDIR;
    return ::unlink(dst) == 0 ? 0 : errno;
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

// A file's bytes from `off` on. 0, an errno, or ECANCELED with `keep` saying
// whether what is there stays.
int copy_bytes(int in, int out, uint64_t off, uint64_t size, const Step& step, bool& keep)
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
    bool by_kernel = true;
#else
    bool by_kernel = false;
#endif
    std::vector<char> buf;
    for (;;) {
        ssize_t n = 0;
#ifdef __linux__
        if (by_kernel) {
            n = ::copy_file_range(in, nullptr, out, nullptr, kChunk, 0);
            if (n < 0 && (errno == EXDEV || errno == EINVAL || errno == ENOSYS || errno == EOPNOTSUPP || errno == EBADF ||
                          errno == ETXTBSY || errno == EPERM || errno == EACCES)) {
                // Not between these two (another kind of volume, an old kernel): read and written.
                by_kernel = false;
                if (::lseek(in, (off_t)off, SEEK_SET) < 0 || ::lseek(out, (off_t)off, SEEK_SET) < 0)
                    return errno;
                continue;
            }
        }
#endif
        if (!by_kernel) {
            if (buf.empty())
                buf.resize(1u << 20);
            n = ::read(in, buf.data(), buf.size());
            if (n > 0 && !write_whole(out, buf.data(), (size_t)n))
                return errno;
        }
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return errno;
        }
        if (n == 0)
            return 0;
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
        if (const int e = clear_way(dst.c_str(), flags))
            return e;
        if (S_ISLNK(st.st_mode)) {
            std::vector<char> to(4096);
            ssize_t           n;
            while ((n = ::readlink(src.c_str(), to.data(), to.size())) == (ssize_t)to.size())
                to.resize(to.size() * 2);
            if (n < 0)
                return errno;
            if (::symlink(std::string(to.data(), (size_t)n).c_str(), dst.c_str()) != 0)
                return errno;
        } else if (::mknod(dst.c_str(), st.st_mode, st.st_rdev) != 0)
            return errno;
        carry_xattrs_path(src.c_str(), dst.c_str());
        if (flags & kKeepOwner)
            (void)::lchown(dst.c_str(), st.st_uid, st.st_gid);
        (void)::utimensat(AT_FDCWD, dst.c_str(), ts, AT_SYMLINK_NOFOLLOW);
        return 0;
    }

    const int in = ::open(src.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (in < 0)
        return errno;
    int      out   = -1;
    bool     made  = false;
    uint64_t start = 0;
    if (flags & kFresh) {
        out  = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        made = out >= 0;
    } else if (flags & kResume) {
        out = ::open(dst.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
        struct stat part;
        if (out >= 0 && (::fstat(out, &part) != 0 || !S_ISREG(part.st_mode) || (uint64_t)part.st_size > (uint64_t)st.st_size)) {
            ::close(out);
            ::close(in);
            return EINVAL;   // not this copy's first part
        }
        if (out >= 0) {
            start = (uint64_t)part.st_size;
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
        out  = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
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
    int  e    = copy_bytes(in, out, start, (uint64_t)st.st_size, step, keep);
    if (e == 0) {
        carry_xattrs_fd(in, out);
        if (flags & kKeepOwner)
            (void)::fchown(out, st.st_uid, st.st_gid);
        if (::fchmod(out, st.st_mode & 07777) != 0 && errno != EPERM && errno != EOPNOTSUPP)
            e = errno;
        (void)::futimens(out, ts);
    }
    if (::close(out) != 0 && e == 0)
        e = errno;
    ::close(in);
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
    if (!S_ISLNK(st.st_mode) && ::chmod(dst.c_str(), st.st_mode & 07777) != 0 && errno != EPERM && errno != EOPNOTSUPP)
        e = errno;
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
        return ::rename(from.c_str(), to.c_str()) == 0 ? 0 : errno;
#if defined(__linux__) && defined(SYS_renameat2)
    if (::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), 1 /* RENAME_NOREPLACE */) == 0)
        return 0;
    if (errno != ENOSYS && errno != EINVAL)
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
// 's' (stop, kept).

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
    char      buf[512];
    const int fd = ::open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    const ssize_t n = ::read(fd, buf, sizeof buf - 1);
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
#endif

bool Elevated::open(PathStr& why)
{
    if (ok())
        return true;
    char          exe[4096];
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) {
        why = "this program's own file could not be found";
        return false;
    }
    exe[n] = 0;
    int in[2], out[2];
    if (::pipe2(in, O_CLOEXEC) != 0)
        return false;
    if (::pipe2(out, O_CLOEXEC) != 0) {
        ::close(in[0]);
        ::close(in[1]);
        return false;
    }
    // FILO_HELPER_VIA=direct: the helper started as the user it is (to try the
    // pipe's talk without a password; it can do no more than Filo itself).
    const char* via    = getenv("FILO_HELPER_VIA");
    const bool  direct = via && strcmp(via, "direct") == 0;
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

int Elevated::call(char op, const PathStr& a, const PathStr& b, uint32_t flags, const Meta* m, const Step* step)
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

} // namespace pfile
} // namespace fx

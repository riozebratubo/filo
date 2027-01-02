// The small OS helper on Linux and macOS -- see src/os.h -- and the system's
// half of src/listing.h that is no folder read (text, Filo's own files, the
// temporary folder). The records stay in Windows' forms: what the system says
// in its own (mode bits, seconds since 1970, errno) is turned here.
#include "src/posix/os_posix.h"
#include "src/work.h"

#include "src/listing.h"
#include "src/listing_os.h"

#include <atomic>
#include <cerrno>
#include <climits>
#include <clocale>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <unordered_set>

#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <langinfo.h>
#include <locale.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <wctype.h>

#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

#include <thread>
#include <vector>

#ifdef __linux__
#include <sys/sendfile.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434   // (the same number on every kind of processor)
#endif
#endif

extern char** environ;
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <sys/event.h>
#include <sys/attr.h>
#include <sys/mount.h>
#endif

namespace fx {
namespace os {

// ---- errors ---------------------------------------------------------------------

namespace {

thread_local uint32_t t_error = 0;

struct ErrPair
{
    int      no;
    uint32_t code;
};
// errno as the Windows number shared code tests. The first entry for a code
// is the one its words are taken from (error_text).
const ErrPair kErrors[] = {
    { ENOENT, err::not_found },        { ENOTDIR, err::path_not_found }, { EACCES, err::access_denied },
    { EPERM, err::access_denied },     { EISDIR, err::access_denied },   { EXDEV, err::not_same_device },
    { EROFS, err::write_protect },     { EIO, err::failure },
#ifdef ENOMEDIUM
    { ENOMEDIUM, err::not_ready },
#endif
    { ETXTBSY, err::in_use },          { ENOTSUP, err::not_supported },  { ENOSYS, err::not_supported },
    { ENODEV, err::no_device },        { ENXIO, err::no_device },        { ESTALE, err::net_name_gone },
    { ENOTCONN, err::net_name_gone },  { EINVAL, err::bad_parameter },   { ENOSPC, err::disk_full },
    { EILSEQ, err::bad_name },         { ENOTEMPTY, err::not_empty },    { ELOOP, err::bad_path },
    { EBUSY, err::busy },              { EEXIST, err::exists },          { ENAMETOOLONG, err::name_too_long },
    { ECANCELED, err::cancelled },     { ENETUNREACH, err::net_unreachable }, { EHOSTUNREACH, err::net_unreachable },
    { ETIMEDOUT, err::net_error },     { EDQUOT, err::over_quota },      { EFBIG, err::disk_full },
    { EMFILE, err::busy },             { ENFILE, err::busy },            { ENOMEM, err::busy },
};

} // namespace

uint32_t error_of(int no)
{
    if (no == 0)
        return err::none;
    for (const ErrPair& p : kErrors)
        if (p.no == no)
            return p.code;
    return err::failure;
}

bool fail()
{
    t_error = error_of(errno);
    return false;
}

uint32_t last_error() { return t_error; }
void     set_last_error(uint32_t e) { t_error = e; }

PathStr error_words(uint32_t code)
{
    if (code == err::file_exists)
        code = err::exists;
    for (const ErrPair& p : kErrors)
        if (p.code == code) {
            char        buf[256] = {};
            const char* said     = buf;
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
            said = ::strerror_r(p.no, buf, sizeof buf);
#else
            if (::strerror_r(p.no, buf, sizeof buf) != 0)
                buf[0] = 0;
#endif
            return said ? PathStr(said) : PathStr();
        }
    return PathStr();
}

PathStr error_text(uint32_t code)
{
    PathStr out = error_words(code);
    return out.empty() ? "error " + std::to_string(code) : out;
}

// ---- what this system has -------------------------------------------------------

#ifndef __APPLE__   // (the Mac's: src/mac/os_mac.mm)
const Caps& caps()
{
    static const Caps c = [] {
        Caps w;
        w.permissions   = true;
        w.devices        = true;   // src/posix/mtp_usb.cpp over src/linux/usb_linux.cpp
        w.devicesTaken   = true;
        w.trash          = true;   // src/posix/bin_posix.h
        w.trashPerVolume = true;
        w.openWith       = true;   // src/linux/apps_linux.cpp
        w.dilDrops       = true;   // src/linux/dnd_linux.cpp
        w.caseSensitive = true;
        return w;
    }();
    return c;
}

// (src/os.h Words. "Computer" is src/linux/places_linux.cpp's heading().)
const Words& words()
{
    static const Words w = [] {
        Words t;
        t.bin      = "Trash";
        t.system   = "Linux";
        t.systems  = "Linux's";
        t.files    = "the file manager";
        t.computer = "Computer";
        t.drive    = "volume";
        t.drives   = "volumes";
        t.bar      = "launcher icon";
        t.barHint  = "Filo's icon in the desktop's launcher or dock shows how far the operations are, and asks for attention when one failed "
                     "(until it is dismissed). Drawn by KDE Plasma, Ubuntu's dock, Dash to Dock, Dash to Panel and Plank; GNOME by itself shows none of it.";
        t.wheel    = "as many rows as the desktop's mouse settings say (KDE's; 3 where the desktop has no such setting, as GNOME)";
        t.kept     = "In your settings folder (~/.config, or where XDG_CONFIG_HOME says). A settings.json put beside the program -- beside the "
                     ".AppImage file, for one -- makes a portable copy.";
        t.upElse   = "";   // (nowhere: "/" has nothing above it)
        t.trashRow = " The Trash is this section's last row, and goes with it.";
        t.binNames = "gets the files where the Trash keeps them";
        t.ownIcons = "launcher (.desktop file)";
        t.hidden   = "Files and folders whose name starts with a dot";
        t.network  = "Shares and other places mounted from the network (NFS, SMB, SSH)";
        t.devicesTaken = " While Filo has a device no other program does. One the desktop's own phone folder holds (GNOME's "
                         "mounts every phone as it is plugged in) is ejected there only after you say yes, and a device another "
                         "program keeps is shown with who holds it. Off: Filo leaves phones and cameras to the desktop.";
        return t;
    }();
    return w;
}

// (src/os.h Fonts. A family is found by fontconfig; one that is not installed
// leaves the system's own.)
const Fonts& fonts()
{
    static const Fonts f = { "The system's own|Sans|Serif|Monospace|DejaVu Sans|Noto Sans|Liberation Sans|Ubuntu|Cantarell",
                             { "", "sans-serif", "serif", "monospace", "DejaVu Sans", "Noto Sans", "Liberation Sans", "Ubuntu",
                               "Cantarell" },
                             "the family's name as the system lists it (\"DejaVu Serif\", \"Noto Sans Mono\")" };
    return f;
}
#endif

// (src/os.h Notice.) What CMakeLists.txt and DIL put into Filo off Windows:
// the bars' icons (res/fonts/FiloIcons.ttf, with its licence beside it), and
// on Linux the window system's protocol files DIL makes its bindings from
// (dil/third_party/wayland-protocols) and libdecor's header (the library
// itself is the desktop's, found when Filo runs). Nothing else: gdk-pixbuf,
// fontconfig, xkbcommon and the display's libraries are the system's own.
namespace {

#ifndef __APPLE__
// (Written by tools/wayland-notices.py from the protocol files themselves.)
const char kWaylandNotice[] =
#include "src/posix/wayland_notice.inc"

// dil/third_party/libdecor/libdecor.h's own first lines.
const char kLibdecorNotice[] =
    "Copyright \xC2\xA9" " 2017-2018 Red Hat Inc.\n"
    "Copyright \xC2\xA9" " 2018 Jonas \xC3\x85" "dahl\n"
    "Copyright \xC2\xA9" " 2019 Christian Rauch\n"
    "\n"
    "Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated "
    "documentation files (the \"Software\"), to deal in the Software without restriction, including without limitation "
    "the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to "
    "permit persons to whom the Software is furnished to do so, subject to the following conditions:\n"
    "\n"
    "The above copyright notice and this permission notice (including the next paragraph) shall be included in all "
    "copies or substantial portions of the Software.\n"
    "\n"
    "THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO "
    "THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE "
    "AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, "
    "TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE "
    "SOFTWARE.";
#endif

const Notice kNotices[] = {
    { "Fluent UI System Icons (the icons of the bars and menus)  -  MIT License", "Copyright (c) 2020 Microsoft Corporation", true },
#ifndef __APPLE__
    { "Wayland and its protocols (what Filo and the desktop say to each other)  -  MIT License, and its older form", kWaylandNotice, false },
    { "libdecor (its header; a window's frame on GNOME)  -  MIT License", kLibdecorNotice, false },
#endif
};

} // namespace

const Notice* notices(int& count)
{
    count = (int)(sizeof kNotices / sizeof *kNotices);
    return kNotices;
}

// ---- times and attributes ---------------------------------------------------------

namespace {

const int64_t kEpochTicks = 116444736000000000LL;   // 1601 to 1970, in 100 ns

} // namespace

int64_t ticks_of(int64_t seconds, long nanos) { return kEpochTicks + seconds * 10000000LL + nanos / 100; }

void unix_of(int64_t ticks, struct timespec& out)
{
    int64_t since = ticks - kEpochTicks;
    int64_t sec   = since / 10000000LL;
    int64_t rest  = since % 10000000LL;
    if (rest < 0) {
        rest += 10000000LL;
        --sec;
    }
    out.tv_sec  = (time_t)sec;
    out.tv_nsec = (long)(rest * 100);
}

uint32_t attrs_of(mode_t mode, const char* leaf, bool link_to_dir, uint32_t flags)
{
    uint32_t a = 0;
#ifdef __APPLE__
    // What the system itself keeps out of sight (~/Library, /private, /Volumes).
    if (flags & UF_HIDDEN)
        a |= kAttrHidden;
#ifdef SF_DATALESS
    // iCloud's file that is not on this Mac: reading it brings it down (os.h kAttrNotHere).
    if (flags & SF_DATALESS)
        a |= kAttrOffline;
#endif
#else
    (void)flags;
#endif
    if (S_ISDIR(mode) || link_to_dir)
        a |= kAttrDir;
    if (S_ISLNK(mode))
        a |= kAttrLink;
    // A name that starts with a dot is one the system's own tools leave out.
    if (leaf && leaf[0] == '.' && leaf[1] && !(leaf[1] == '.' && !leaf[2]))
        a |= kAttrHidden;
    // Nobody may write it: what "read-only" is here.
    if (!S_ISDIR(mode) && !S_ISLNK(mode) && (mode & (S_IWUSR | S_IWGRP | S_IWOTH)) == 0)
        a |= kAttrReadOnly;
#ifdef __APPLE__
    // The system's own bookkeeping in a folder and at a volume's top -- how the
    // Finder last showed it, its trash, its change log, a file's second half
    // on a volume that keeps none: "system" items, out of sight unless asked
    // for (list.showSystem), as Windows' desktop.ini is.
    if (leaf && leaf[0] == '.' && leaf[1]) {
        static const char* const kOwn[] = { ".DS_Store", ".localized", ".Trashes", ".Trash", ".fseventsd", ".Spotlight-V100",
                                            ".DocumentRevisions-V100", ".TemporaryItems", ".VolumeIcon.icns", ".apdisk",
                                            ".metadata_never_index", ".com.apple.timemachine.donotpresent", ".file", ".vol",
                                            ".nofollow", ".resolve" };
        bool own = leaf[1] == '_';   // "._name": the attributes of "name", beside it
        for (const char* n : kOwn)
            own = own || strcmp(leaf, n) == 0;
        if (own)
            a |= kAttrSystem | kAttrHidden;
    } else if (leaf && strcmp(leaf, "Icon\r") == 0)
        a |= kAttrSystem | kAttrHidden;   // a folder's own picture
#endif
    return a ? a : kAttrNormal;
}

namespace {

const char* leaf_of(const PathStr& path)
{
    size_t end = path.size();
    while (end > 1 && path[end - 1] == '/')
        --end;
    const size_t cut = path.find_last_of('/', end ? end - 1 : 0);
    return path.c_str() + (cut == PathStr::npos ? 0 : cut + 1);
}

void info_of(const struct stat& st, const char* leaf, bool link_to_dir, Info& out)
{
#ifdef __APPLE__
    out.attrs = attrs_of(st.st_mode, leaf, link_to_dir, st.st_flags);
#else
    out.attrs = attrs_of(st.st_mode, leaf, link_to_dir);
#endif
    out.size  = S_ISDIR(st.st_mode) ? 0 : (int64_t)st.st_size;
    out.mode  = (uint32_t)(st.st_mode & 07777);
    out.uid   = (uint32_t)st.st_uid;
    out.gid   = (uint32_t)st.st_gid;
#ifdef __APPLE__
    out.mtime = ticks_of(st.st_mtimespec.tv_sec, st.st_mtimespec.tv_nsec);
    out.atime = ticks_of(st.st_atimespec.tv_sec, st.st_atimespec.tv_nsec);
    out.ctime = st.st_birthtimespec.tv_sec ? ticks_of(st.st_birthtimespec.tv_sec, st.st_birthtimespec.tv_nsec) : 0;
#else
    out.mtime = ticks_of(st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
    out.atime = ticks_of(st.st_atim.tv_sec, st.st_atim.tv_nsec);
    out.ctime = 0;   // when it was made: asked where it is shown (statx, src/posix/listing_posix.cpp)
#endif
}

#ifdef __linux__
// When an item was made, where the filesystem keeps that; 0 when it does not.
int64_t made_ticks(int dirfd, const char* path, int flags)
{
    struct statx sx;
    if (::statx(dirfd, path, flags, STATX_BTIME, &sx) == 0 && (sx.stx_mask & STATX_BTIME))
        return ticks_of(sx.stx_btime.tv_sec, sx.stx_btime.tv_nsec);
    return 0;
}
#endif

} // namespace

std::string user_name(uint32_t uid)
{
    char           buf[4096];
    struct passwd  pw;
    struct passwd* got = nullptr;
    if (::getpwuid_r((uid_t)uid, &pw, buf, sizeof buf, &got) == 0 && got && got->pw_name)
        return got->pw_name;
    return std::to_string(uid);
}

std::string group_name(uint32_t gid)
{
    char          buf[4096];
    struct group  gr;
    struct group* got = nullptr;
    if (::getgrgid_r((gid_t)gid, &gr, buf, sizeof buf, &got) == 0 && got && got->gr_name)
        return got->gr_name;
    return std::to_string(gid);
}

namespace {

bool number_of(const std::string& text, uint32_t& out)
{
    if (text.empty() || text.size() > 10)
        return false;
    uint64_t v = 0;
    for (const char c : text) {
        if (c < '0' || c > '9')
            return false;
        v = v * 10 + (uint64_t)(c - '0');
    }
    if (v >= 0xFFFFFFFFull)
        return false;
    out = (uint32_t)v;
    return true;
}

} // namespace

bool set_mode(const PathStr& path, uint32_t mode) { return ::chmod(path.c_str(), (mode_t)(mode & 07777)) == 0 ? true : fail(); }
bool make_link(const PathStr& target, const PathStr& path) { return ::symlink(target.c_str(), path.c_str()) == 0 ? true : fail(); }

bool user_id(const std::string& name, uint32_t& uid)
{
    char           buf[4096];
    struct passwd  pw;
    struct passwd* got = nullptr;
    if (::getpwnam_r(name.c_str(), &pw, buf, sizeof buf, &got) == 0 && got) {
        uid = (uint32_t)got->pw_uid;
        return true;
    }
    return number_of(name, uid);
}

bool group_id(const std::string& name, uint32_t& gid)
{
    char          buf[4096];
    struct group  gr;
    struct group* got = nullptr;
    if (::getgrnam_r(name.c_str(), &gr, buf, sizeof buf, &got) == 0 && got) {
        gid = (uint32_t)got->gr_gid;
        return true;
    }
    return number_of(name, gid);
}

bool stat(const PathStr& path, Info& out)
{
    struct stat st;
    if (::lstat(path.c_str(), &st) != 0)
        return fail();
    bool to_dir = false;
    if (S_ISLNK(st.st_mode)) {
        struct stat target;
        to_dir = ::stat(path.c_str(), &target) == 0 && S_ISDIR(target.st_mode);
    }
    info_of(st, leaf_of(path), to_dir, out);
#ifdef __linux__
    out.ctime = made_ticks(AT_FDCWD, path.c_str(), AT_SYMLINK_NOFOLLOW);
#endif
    return true;
}

bool stat_target(const PathStr& path, Info& out)
{
    struct stat st;
    if (::stat(path.c_str(), &st) != 0)
        return fail();
    info_of(st, leaf_of(path), false, out);
#ifdef __linux__
    out.ctime = made_ticks(AT_FDCWD, path.c_str(), 0);
#endif
    return true;
}

uint32_t attrs(const PathStr& path)
{
    struct stat st;
    if (::lstat(path.c_str(), &st) != 0) {
        fail();
        return kAttrNone;
    }
    bool to_dir = false;
    if (S_ISLNK(st.st_mode)) {
        struct stat target;
        to_dir = ::stat(path.c_str(), &target) == 0 && S_ISDIR(target.st_mode);
    }
#ifdef __APPLE__
    return attrs_of(st.st_mode, leaf_of(path), to_dir, st.st_flags);
#else
    return attrs_of(st.st_mode, leaf_of(path), to_dir);
#endif
}

// Read-only is the write bits (taken from everyone; given back to whoever may
// read); the other attributes have nothing to be kept in.
bool set_attrs(const PathStr& path, uint32_t attrs)
{
    struct stat st;
    if (::stat(path.c_str(), &st) != 0)
        return fail();
    mode_t mode = st.st_mode & 07777;
    if (attrs & kAttrReadOnly)
        mode &= ~(mode_t)(S_IWUSR | S_IWGRP | S_IWOTH);
    else if ((mode & (S_IWUSR | S_IWGRP | S_IWOTH)) == 0)
        mode |= S_IWUSR;
    if (mode == (st.st_mode & 07777))
        return true;
    return ::chmod(path.c_str(), mode) == 0 ? true : fail();
}

// ---- whole files ------------------------------------------------------------------

bool read_file(const PathStr& path, std::string& out, int64_t limit, unsigned flags, uint32_t* error, bool* whole)
{
    out.clear();
    if (whole)
        *whole = false;
    // (O_NONBLOCK: a named pipe opened for reading would wait for a writer,
    // for ever when none comes. A file reads the same with it.)
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        fail();
        if (error)
            *error = t_error;
        return false;
    }
    (void)flags;
    struct stat st;
    bool        read_ok = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
    if (read_ok && st.st_size > 0 && st.st_size < limit) {
        out.resize((size_t)st.st_size);
        size_t got = 0;
        while (got < out.size()) {
            const ssize_t n = ::read(fd, &out[got], out.size() - got);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                break;
            got += (size_t)n;
        }
        read_ok = got == out.size();
        if (!read_ok)
            got = 0;
        out.resize(got);
    }
    ::close(fd);
    if (whole)
        *whole = read_ok;
    return true;
}

void say_out(const std::string& text)
{
    fputs(text.c_str(), stdout);
    fflush(stdout);
}

bool append_file(const PathStr& path, const std::string& text)
{
    const int fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0666);
    if (fd < 0)
        return fail();
    const ssize_t put = ::write(fd, text.data(), text.size());
    const bool    ok  = put == (ssize_t)text.size();
    if (!ok)
        fail();
    ::close(fd);
    return ok;
}

void sync_parent(const PathStr& path)
{
    const size_t  cut = path.find_last_of('/');
    const PathStr dir = cut == PathStr::npos ? PathStr(".") : cut == 0 ? PathStr("/") : path.substr(0, cut);
    const int     fd  = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
}

bool write_all(int fd, const void* buf, size_t len)
{
    const char* at = static_cast<const char*>(buf);
    while (len > 0) {
        const ssize_t n = ::write(fd, at, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        at += n;
        len -= (size_t)n;
    }
    return true;
}

bool replace_file(const PathStr& from, const PathStr& to, bool through)
{
    if (::rename(from.c_str(), to.c_str()) != 0)
        return fail();
    if (through)
        sync_parent(to);
    return true;
}

bool remove_file(const PathStr& path) { return ::unlink(path.c_str()) == 0 ? true : fail(); }
bool make_dir(const PathStr& path) { return ::mkdir(path.c_str(), 0777) == 0 ? true : fail(); }
bool remove_dir(const PathStr& path) { return ::rmdir(path.c_str()) == 0 ? true : fail(); }

// (src/posix/os_posix.h. Not two names of one file on a volume that tells
// them apart -- hard links: those have more than one link, and a folder has
// no second name.)
bool same_item_respelled(const PathStr& from, const PathStr& to)
{
    if (from == to)
        return false;
    struct stat a, b;
    if (::lstat(from.c_str(), &a) != 0 || ::lstat(to.c_str(), &b) != 0)
        return false;
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && (S_ISDIR(a.st_mode) || a.st_nlink == 1);
}

int respell(const PathStr& from, const PathStr& to)
{
    // (A short name of its own in the folder: the new name with more after
    // it was too long a name where the new one was near the 255 bytes a name
    // may have, and the rename was refused.)
    static std::atomic<unsigned> serial{ 0 };
    const size_t                 cut = to.find_last_of('/');
    PathStr                      aside;
    struct stat                  st;
    do
        aside = to.substr(0, cut == PathStr::npos ? 0 : cut + 1) + ".filo-" + std::to_string((long)::getpid()) + "-" +
                std::to_string(++serial) + "-case";
    while (::lstat(aside.c_str(), &st) == 0);
    if (::rename(from.c_str(), aside.c_str()) != 0)
        return errno;
    if (::rename(aside.c_str(), to.c_str()) != 0) {
        const int e = errno;
        ::rename(aside.c_str(), from.c_str());
        return e;
    }
    return 0;
}

bool rename(const PathStr& from, const PathStr& to)
{
#if defined(__linux__) && defined(SYS_renameat2)
    if (::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), 1 /* RENAME_NOREPLACE */) == 0)
        return true;
    if (errno == EEXIST && same_item_respelled(from, to)) {
        const int e = respell(from, to);
        if (e == 0)
            return true;
        errno = e;
        return fail();
    }
    if (errno != ENOSYS && errno != EINVAL)
        return fail();
#endif
#ifdef __APPLE__
    // (RENAME_EXCL lets the same item through under another spelling of its
    // name -- "a" to "A" where names are found whatever their case.)
    if (::renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) == 0)
        return true;
    if (errno != ENOTSUP && errno != EINVAL)
        return fail();
#endif
    // (Where the system cannot refuse in one step: looked for, then moved.)
    struct stat st;
    if (::lstat(to.c_str(), &st) == 0) {
        struct stat src;
        if (::lstat(from.c_str(), &src) != 0 || src.st_dev != st.st_dev || src.st_ino != st.st_ino) {
            t_error = err::exists;
            return false;
        }
    }
    return ::rename(from.c_str(), to.c_str()) == 0 ? true : fail();
}

bool copy_file(const PathStr& from, const PathStr& to, bool keep)
{
    // (O_NONBLOCK: a named pipe is not waited on -- see read_file().)
    const int in = ::open(from.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (in < 0)
        return fail();
    struct stat st;
    if (::fstat(in, &st) != 0) {
        fail();
        ::close(in);
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        errno = S_ISDIR(st.st_mode) ? EISDIR : ENOTSUP;   // (a file's bytes only: a pipe or a device has none to copy)
        fail();
        ::close(in);
        return false;
    }
    const int out = ::open(to.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | (keep ? O_EXCL : O_TRUNC), st.st_mode & 0777);
    if (out < 0) {
        fail();
        if (keep && errno == EEXIST)
            t_error = err::file_exists;
        ::close(in);
        return false;
    }
    bool              ok = true;
    std::vector<char> buf(256 * 1024);
    for (;;) {
        const ssize_t n = ::read(in, buf.data(), buf.size());
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 || (n > 0 && !write_all(out, buf.data(), (size_t)n))) {
            ok = false;
            fail();
        }
        if (n <= 0 || !ok)
            break;
    }
    if (ok) {
#ifdef __APPLE__
        const struct timespec times[2] = { st.st_atimespec, st.st_mtimespec };
#else
        const struct timespec times[2] = { st.st_atim, st.st_mtim };
#endif
        ::futimens(out, times);
    }
    ::close(in);
    if (::close(out) != 0 && ok) {
        ok = false;
        fail();
    }
    if (!ok)
        ::unlink(to.c_str());
    return ok;
}

// ---- a file held open -----------------------------------------------------------

namespace {

inline int   fd_of(void* h) { return (int)(intptr_t)h; }
inline void* handle_of(int fd) { return (void*)(intptr_t)fd; }

} // namespace

bool File::open_read(const PathStr& path, unsigned flags)
{
    close();
    // Only what has bytes of its own to read. A named pipe opened plainly
    // waits for a writer -- for ever when none comes, and nothing could cancel
    // the icon reader, the zip or the hashes that asked -- so it is opened
    // without waiting, looked at, and refused; so is a device or a socket.
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return fail();
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        const bool dir = S_ISDIR(st.st_mode);
        ::close(fd);
        t_error = dir ? err::access_denied : err::not_supported;
        return false;
    }
#ifdef POSIX_FADV_SEQUENTIAL
    if (flags & kReadSequential)
        ::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#else
    (void)flags;
#endif
    h_ = handle_of(fd);
    return true;
}

bool File::open_append(const PathStr& path, bool fresh)
{
    close();
    const int fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC | (fresh ? O_CREAT | O_EXCL : 0), 0666);
    if (fd < 0) {
        fail();
        if (fresh && errno == EEXIST)
            t_error = err::file_exists;
        return false;
    }
    h_ = handle_of(fd);
    return true;
}

bool File::open_write(const PathStr& path, bool fresh)
{
    close();
    // (Read too: what was written is read back where it is finished off -- src/zip.cpp.)
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | (fresh ? O_EXCL : O_TRUNC), 0666);
    if (fd < 0) {
        fail();
        if (fresh && errno == EEXIST)
            t_error = err::file_exists;
        return false;
    }
    h_ = handle_of(fd);
    return true;
}

void File::close()
{
    if (ok())
        ::close(fd_of(h_));
    h_ = none();
}

bool File::info(Info& out) const
{
    struct stat st;
    if (::fstat(fd_of(h_), &st) != 0)
        return fail();
    info_of(st, nullptr, false, out);
#ifdef __linux__
    out.ctime = made_ticks(fd_of(h_), "", AT_EMPTY_PATH);
#endif
    return true;
}

bool File::size(int64_t& out) const
{
    struct stat st;
    if (::fstat(fd_of(h_), &st) != 0)
        return fail();
    out = (int64_t)st.st_size;
    return true;
}

bool File::read(void* buf, uint32_t len, uint32_t& got)
{
    got = 0;
    for (;;) {
        const ssize_t n = ::read(fd_of(h_), buf, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return fail();
        got = (uint32_t)n;
        return true;
    }
}

bool File::write(const void* buf, uint32_t len) { return write_all(fd_of(h_), buf, len) ? true : fail(); }

bool File::flush() { return ::fsync(fd_of(h_)) == 0 ? true : fail(); }

bool File::read_at(uint64_t at, void* buf, uint32_t len, uint32_t& got)
{
    got = 0;
    for (;;) {
        const ssize_t n = ::pread(fd_of(h_), buf, len, (off_t)at);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return fail();
        got = (uint32_t)n;
        return true;
    }
}

bool File::write_at(uint64_t at, const void* buf, uint32_t len, uint32_t& put)
{
    put = 0;
    const char* from = static_cast<const char*>(buf);
    while (put < len) {
        const ssize_t n = ::pwrite(fd_of(h_), from + put, len - put, (off_t)(at + put));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return fail();
        put += (uint32_t)n;
    }
    return true;
}

bool File::truncate(uint64_t size) { return ::ftruncate(fd_of(h_), (off_t)size) == 0 ? true : fail(); }

bool File::set_mtime(int64_t ticks)
{
    struct timespec times[2];
    times[0].tv_sec  = 0;
    times[0].tv_nsec = UTIME_OMIT;
    unix_of(ticks, times[1]);
    return ::futimens(fd_of(h_), times) == 0 ? true : fail();
}

// ---- a folder's items -------------------------------------------------------------

namespace {

// `pattern` is the folder with "*" after its separator (os.h): the folder.
PathStr folder_of(const PathStr& pattern)
{
    PathStr dir = pattern;
    if (!dir.empty() && dir.back() == '*')
        dir.pop_back();
    while (dir.size() > 1 && dir.back() == '/')
        dir.pop_back();
    return dir;
}

bool item_of(int dirfd, const struct dirent* de, DirItem& out)
{
    struct stat st;
    if (::fstatat(dirfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return false;   // gone since it was listed
    bool to_dir = false;
    if (S_ISLNK(st.st_mode)) {
        struct stat target;
        to_dir = ::fstatat(dirfd, de->d_name, &target, 0) == 0 && S_ISDIR(target.st_mode);
    }
    Info info;
    info_of(st, de->d_name, to_dir, info);
    out.name       = de->d_name;
    out.short_name = "";
    out.attrs      = info.attrs;
    out.size       = info.size;
    out.ctime      = info.ctime;
    out.mtime      = info.mtime;
    out.link       = S_ISLNK(st.st_mode);
    return true;
}

inline bool dots(const char* n) { return n[0] == '.' && (!n[1] || (n[1] == '.' && !n[2])); }

} // namespace

// ("." and ".." are not handed out: every caller leaves them out.)
uint32_t list_dir(const PathStr& pattern, unsigned flags, const std::function<bool(const DirItem&)>& each, bool* opened)
{
    (void)flags;
    DIR* d = ::opendir(folder_of(pattern).c_str());
    if (opened)
        *opened = d != nullptr;
    if (!d) {
        fail();
        return t_error;
    }
    uint32_t error = 0;
    for (;;) {
        errno                   = 0;
        const struct dirent* de = ::readdir(d);
        if (!de) {
            error = errno ? error_of(errno) : 0;
            break;
        }
        if (dots(de->d_name))
            continue;
        DirItem it;
        if (item_of(::dirfd(d), de, it) && !each(it))
            break;
    }
    ::closedir(d);
    return error;
}

struct Dir::State
{
    DIR* d = nullptr;
};

bool Dir::open(const PathStr& pattern, unsigned flags)
{
    (void)flags;
    close();
    DIR* d = ::opendir(folder_of(pattern).c_str());
    if (!d) {
        fail();
        error_ = t_error;
        return false;
    }
    error_ = 0;
    s_     = new State;
    s_->d  = d;
    return true;
}

bool Dir::next(DirItem& out)
{
    if (!s_)
        return false;
    for (;;) {
        errno                   = 0;
        const struct dirent* de = ::readdir(s_->d);
        if (!de) {
            error_ = errno ? error_of(errno) : 0;
            return false;
        }
        if (!dots(de->d_name) && item_of(::dirfd(s_->d), de, out))
            return true;
    }
}

void Dir::close()
{
    if (s_) {
        ::closedir(s_->d);
        delete s_;
        s_ = nullptr;
    }
}

// Names are found by their own spelling only: the item there is, is the one named.
// (On macOS the usual volume finds a name whatever its case: the name is asked
// of the item itself.)
bool spelled_name(const PathStr& path, PathStr& name)
{
#ifdef __APPLE__
    struct
    {
        uint32_t       length;
        attrreference_t ref;
        char           text[NAME_MAX * 3 + 1];
    } __attribute__((aligned(4), packed)) buf;
    struct attrlist want{};
    want.bitmapcount = ATTR_BIT_MAP_COUNT;
    want.commonattr  = ATTR_CMN_NAME;
    if (::getattrlist(path.c_str(), &want, &buf, sizeof buf, FSOPT_NOFOLLOW) == 0 && buf.ref.attr_length > 1) {
        const char* at = (const char*)&buf.ref + buf.ref.attr_dataoffset;
        // (A volume's top answers with the volume's name, which need not be
        // the folder's it is mounted on: taken only where it is the name asked
        // for, case aside.)
        if (at >= (const char*)&buf && at + buf.ref.attr_length <= (const char*)&buf + sizeof buf) {
            PathStr leaf = leaf_of(path);
            while (!leaf.empty() && leaf.back() == '/')
                leaf.pop_back();
            const PathStr said(at, buf.ref.attr_length - 1);
            if (!leaf.empty() && strcasecmp(said.c_str(), leaf.c_str()) == 0) {
                name = said;
                return true;
            }
        }
    }
#endif
    struct stat st;
    if (::lstat(path.c_str(), &st) != 0)
        return fail();
    name = leaf_of(path);
    while (!name.empty() && name.back() == '/')
        name.pop_back();
    return true;
}

// ---- the environment --------------------------------------------------------------

bool env_set(const Char* name)
{
    const char* v = ::getenv(name);
    return v && *v;
}

PathStr env(const Char* name)
{
    const char* v = ::getenv(name);
    return v ? PathStr(v) : PathStr();
}

namespace {

PathStr home_dir()
{
    const char* h = ::getenv("HOME");
    if (h && *h)
        return h;
    struct passwd  pw;
    struct passwd* found = nullptr;
    char           buf[4096];
    if (::getpwuid_r(::getuid(), &pw, buf, sizeof buf, &found) == 0 && found && found->pw_dir)
        return found->pw_dir;
    return "/";
}

} // namespace

// "$NAME", "${NAME}" and a "~" the path starts with; a name that is not set
// stays as it was written.
void expand_env(PathStr& s)
{
    PathStr out;
    size_t  i = 0;
    if (!s.empty() && s[0] == '~' && (s.size() == 1 || s[1] == '/')) {
        out = home_dir();
        i   = 1;
    }
    while (i < s.size()) {
        if (s[i] != '$' || i + 1 >= s.size()) {
            out += s[i++];
            continue;
        }
        size_t from = i + 1, to = from;
        bool   brace = s[from] == '{';
        if (brace) {
            ++from;
            to = s.find('}', from);
            if (to == PathStr::npos) {
                out += s[i++];
                continue;
            }
        } else {
            to = from;
            while (to < s.size() && (isalnum((unsigned char)s[to]) || s[to] == '_'))
                ++to;
        }
        const PathStr name = s.substr(from, to - from);
        const char*   v    = name.empty() ? nullptr : ::getenv(name.c_str());
        const size_t  end  = brace ? to + 1 : to;
        if (v)
            out += v;
        else
            out.append(s, i, end - i);
        i = end;
    }
    s.swap(out);
}

// (src/posix/os_posix.h.)
namespace {
std::atomic<std::string (*)()> g_launch_token{ nullptr };
}

void set_launch_token(std::string (*make)()) { g_launch_token = make; }

// ---- started programs' ends (src/posix/os_posix.h reap()) ---------------------------
// One thread for them all: on Linux each program is a handle (pidfd) the
// thread waits on beside a pipe that says "one more"; on a Mac the kernel's
// queue says which process ended. Where neither can be had for a program (an
// old kernel) it gets the thread of its own it always had.
namespace {

void reap_alone(pid_t pid)
{
    work::run("os_posix: reap_alone", [pid] {
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
    });
}

#ifdef __linux__
std::mutex         g_reap_m;
std::vector<pid_t> g_reap_new;        // under g_reap_m: handed over, not yet waited on
int                g_reap_wake[2] = { -1, -1 };
bool               g_reap_up      = false;   // under g_reap_m

void reap_all()
{
    struct One
    {
        pid_t pid;
        int   fd;
    };
    std::vector<One> held;
    for (;;) {
        std::vector<pollfd> fds(held.size() + 1);
        fds[0] = { g_reap_wake[0], POLLIN, 0 };
        for (size_t i = 0; i < held.size(); ++i)
            fds[i + 1] = { held[i].fd, POLLIN, 0 };
        if (::poll(fds.data(), (nfds_t)fds.size(), -1) < 0 && errno != EINTR)
            ::usleep(200 * 1000);   // (never: not spun on)
        for (size_t i = held.size(); i-- > 0;) {
            if (!(fds[i + 1].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
            int status = 0;
            while (::waitpid(held[i].pid, &status, 0) < 0 && errno == EINTR) {
            }
            ::close(held[i].fd);
            held.erase(held.begin() + (ptrdiff_t)i);
        }
        if (fds[0].revents & POLLIN) {
            char skip[64];
            (void)!::read(g_reap_wake[0], skip, sizeof skip);
        }
        std::vector<pid_t> more;
        {
            std::lock_guard<std::mutex> g(g_reap_m);
            more.swap(g_reap_new);
        }
        for (const pid_t pid : more) {
            const int fd = (int)::syscall(SYS_pidfd_open, pid, 0);
            if (fd < 0) {
                reap_alone(pid);
                continue;
            }
            ::fcntl(fd, F_SETFD, FD_CLOEXEC);
            held.push_back({ pid, fd });
        }
    }
}
#endif

} // namespace

void reap(pid_t pid)
{
    if (pid <= 0)
        return;
#ifdef __linux__
    {
        std::lock_guard<std::mutex> g(g_reap_m);
        if (!g_reap_up) {
            if (::pipe2(g_reap_wake, O_CLOEXEC | O_NONBLOCK) != 0) {
                reap_alone(pid);
                return;
            }
            g_reap_up = true;
            work::run("os_posix: reap", [] { reap_all(); });
        }
        g_reap_new.push_back(pid);
    }
    const char one = 1;
    (void)!::write(g_reap_wake[1], &one, 1);
#elif defined(__APPLE__)
    // (The queue made once; an event for each process, taken out by itself
    // when it has said the process ended.)
    static std::mutex m;
    static int        queue = -1;
    {
        std::lock_guard<std::mutex> g(m);
        if (queue < 0) {
            queue = ::kqueue();
            if (queue >= 0) {
                ::fcntl(queue, F_SETFD, FD_CLOEXEC);
                const int q = queue;
                work::run("os_posix: reap", [q] {
                    for (;;) {
                        struct kevent ev;
                        const int     n = ::kevent(q, nullptr, 0, &ev, 1, nullptr);
                        if (n < 0 && errno != EINTR)
                            ::usleep(200 * 1000);
                        if (n <= 0)
                            continue;
                        int status = 0;
                        while (::waitpid((pid_t)ev.ident, &status, 0) < 0 && errno == EINTR) {
                        }
                    }
                });
            }
        }
    }
    struct kevent add;
    EV_SET(&add, pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
    // (ESRCH: it has ended already -- its end is there to take.)
    if (queue < 0 || ::kevent(queue, &add, 1, nullptr, 0, nullptr) != 0) {
        if (queue >= 0 && errno == ESRCH) {
            int status = 0;
            ::waitpid(pid, &status, WNOHANG);
        } else
            reap_alone(pid);
    }
#else
    reap_alone(pid);
#endif
}

int spawn_program(pid_t* pid, const char* file, bool search, const posix_spawn_file_actions_t* acts, char* const argv[])
{
    // What an AppImage's runtime told Filo about Filo's own image is not the
    // other program's: one that reads APPDIR would look for its files in Filo's.
    const bool         image = ::getenv("APPIMAGE") && ::getenv("APPDIR");
    std::vector<char*> env;
    for (char** e = environ; e && *e; ++e) {
        static const char* const kOwn[] = { "APPIMAGE=", "APPDIR=", "ARGV0=", "OWD=" };
        bool                     own    = false;
        if (image)
            for (const char* k : kOwn)
                own = own || strncmp(*e, k, strlen(k)) == 0;
        if (!own)
            env.push_back(*e);
    }
    // (set_launch_token(): what lets its window come to the front.)
    std::string token, startup;
    if (const auto make = g_launch_token.load()) {
        const std::string t = make();
        if (!t.empty()) {
            token   = "XDG_ACTIVATION_TOKEN=" + t;
            startup = "DESKTOP_STARTUP_ID=" + t;
            for (size_t i = env.size(); i-- > 0;)
                if (strncmp(env[i], "XDG_ACTIVATION_TOKEN=", 21) == 0 || strncmp(env[i], "DESKTOP_STARTUP_ID=", 19) == 0)
                    env.erase(env.begin() + (ptrdiff_t)i);
            env.push_back(&token[0]);
            env.push_back(&startup[0]);
        }
    }
    env.push_back(nullptr);
    // A pipe's end is a signal again there: the host has Filo take it as an
    // error, and what is ignored stays ignored in a program started (a shell's
    // "yes | head" then wrote "Broken pipe" and went on).
    posix_spawnattr_t attr;
    ::posix_spawnattr_init(&attr);
    sigset_t plain;
    sigemptyset(&plain);
    sigaddset(&plain, SIGPIPE);
    ::posix_spawnattr_setsigdefault(&attr, &plain);
    ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);
    const int e = search ? ::posix_spawnp(pid, file, acts, &attr, argv, env.data()) : ::posix_spawn(pid, file, acts, &attr, argv, env.data());
    ::posix_spawnattr_destroy(&attr);
    return e;
}

PathStr exe_path()
{
#ifdef __linux__
    char          buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf);
    return n > 0 && n < (ssize_t)sizeof buf ? PathStr(buf, (size_t)n) : PathStr();
#elif defined(__APPLE__)
    char     buf[PATH_MAX * 2];
    uint32_t size = sizeof buf;
    if (::_NSGetExecutablePath(buf, &size) != 0)
        return PathStr();
    char whole[PATH_MAX];
    return ::realpath(buf, whole) ? PathStr(whole) : PathStr(buf);
#else
    return PathStr();
#endif
}

// "." and ".." worked out by the path's own text (a link above is not followed,
// as a typed path means it); a separator at its end kept.
PathStr full_path(const PathStr& p)
{
    if (p.empty())
        return PathStr();
    PathStr whole = p;
    if (whole[0] != '/') {
        char cwd[PATH_MAX];
        if (!::getcwd(cwd, sizeof cwd))
            return PathStr();
        whole = PathStr(cwd) + "/" + whole;
    }
    std::vector<PathStr> parts;
    size_t               i = 0;
    while (i < whole.size()) {
        while (i < whole.size() && whole[i] == '/')
            ++i;
        const size_t end = std::min(whole.find('/', i), whole.size());
        if (end > i) {
            const PathStr part = whole.substr(i, end - i);
            if (part == "..") {
                if (!parts.empty())
                    parts.pop_back();
            } else if (part != ".")
                parts.push_back(part);
        }
        i = end;
    }
    PathStr out;
    for (const PathStr& part : parts)
        out += "/" + part;
    if (out.empty())
        return "/";
    if (whole.back() == '/')
        out += '/';
    return out;
}

// ---- drives and volumes -----------------------------------------------------------

// One tree from "/": what Windows calls a drive is the tree's root here. The
// places to browse from are src/bridge_os.h's (mounts, the user's folders).
std::vector<PathStr> drive_roots() { return { "/" }; }

uint32_t drive_type(const PathStr& root)
{
    struct stat st;
    if (::stat(root.c_str(), &st) != 0)
        return kDriveNone;
    return kDriveFixed;
}

uint32_t volume_flags(const PathStr&) { return 0; }

// (Nothing on the clipboard is Filo's until the stage that brings it.)
uint32_t clip_serial() { return 0; }

// ---- text -------------------------------------------------------------------------

namespace {

// Code page 437, the first PC's: what a zip entry without its UTF-8 mark is in.
const uint16_t kCp437[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248, 0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,
};

void put_utf8(std::string& out, uint32_t c)
{
    if (c < 0x80)
        out += (char)c;
    else if (c < 0x800) {
        out += (char)(0xC0 | (c >> 6));
        out += (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += (char)(0xE0 | (c >> 12));
        out += (char)(0x80 | ((c >> 6) & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
    } else {
        out += (char)(0xF0 | (c >> 18));
        out += (char)(0x80 | ((c >> 12) & 0x3F));
        out += (char)(0x80 | ((c >> 6) & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
    }
}

// One code point of well-formed UTF-8 at s[i] (advancing i); a byte that is
// none is given back as it is, `plain` false.
uint32_t take_utf8(const std::string& s, size_t& i, bool& plain)
{
    const unsigned char c = (unsigned char)s[i];
    int                 n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    plain                 = n > 0 && i + (size_t)n <= s.size();
    if (!plain) {
        ++i;
        return c;
    }
    uint32_t v = n == 1 ? c : c & (0xFF >> (n + 1));
    for (int k = 1; k < n; ++k) {
        const unsigned char t = (unsigned char)s[i + (size_t)k];
        if ((t & 0xC0) != 0x80) {
            plain = false;
            ++i;
            return c;
        }
        v = (v << 6) | (t & 0x3F);
    }
    i += (size_t)n;
    return v;
}

// The letters' cases by Unicode's own tables, whatever language the user's
// settings name (a Turkish "i" is not to change a file's name here).
locale_t case_locale()
{
    static const locale_t loc = [] {
        locale_t l = ::newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
        if (!l)
            l = ::newlocale(LC_CTYPE_MASK, "en_US.UTF-8", (locale_t)0);
        return l;
    }();
    return loc;
}

void recase(PathStr& s, bool up)
{
    const locale_t loc = case_locale();
    PathStr        out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        const size_t from  = i;
        bool         plain = false;
        uint32_t     c     = take_utf8(s, i, plain);
        if (!plain) {
            out += s[from];
            continue;
        }
        if (c < 0x80)
            c = up ? (c >= 'a' && c <= 'z' ? c - 32 : c) : (c >= 'A' && c <= 'Z' ? c + 32 : c);
        else if (loc)
            c = (uint32_t)(up ? ::towupper_l((wint_t)c, loc) : ::towlower_l((wint_t)c, loc));
        put_utf8(out, c);
    }
    s.swap(out);
}

} // namespace

PathStr dos_text(const char* s, bool)
{
    std::string out;
    for (; *s; ++s) {
        const unsigned char c = (unsigned char)*s;
        put_utf8(out, c < 0x80 ? c : kCp437[c - 0x80]);
    }
    return out;
}

void upper(PathStr& s) { recase(s, true); }
void lower(PathStr& s) { recase(s, false); }

// ---- names, by the volume they are on ----------------------------------------------
// Whether "A" and "a" are one name is the volume's to say, not the system's:
// a FAT or exFAT stick on Linux finds a name whatever its case, the usual Mac
// volume does too, and a Mac volume made case-sensitive does not. A PATH's
// key (name_key, and src/listing.h fold(), which is the same question) and two
// paths compared (same_text) go by the volume the path is on. A name by
// itself -- no "/" first -- says nothing of where it is and is its own bytes
// (kNamesFold: the folder's own read gives a name as the disk has it).
//
// The volumes are read from the kernel's list, again when three seconds have
// passed since the last time; nothing on a volume is asked on Linux, and on a
// Mac only a volume of this computer's own, once.
namespace {

struct Volume
{
    PathStr  at;      // where it is mounted
    uint64_t id = 0;  // which one (a Mac's: the same place can be another volume later)
    bool     folds = false;
};
struct Volumes
{
    std::vector<Volume> list;
    std::unordered_set<PathStr> kernels;   // where the kernel's own file systems are mounted (kernel_tree)
    bool                any = false;   // one of them folds
    uint64_t            read_at = 0;
    bool                read = false;
};

#ifdef __APPLE__
const bool kFoldsUsually = true;

void read_volumes(Volumes& v)
{
    int n = ::getfsstat(nullptr, 0, MNT_NOWAIT);
    if (n <= 0)
        return;
    std::vector<struct statfs> all((size_t)n + 8);
    n = ::getfsstat(all.data(), (int)(all.size() * sizeof(struct statfs)), MNT_NOWAIT);
    if (n <= 0)
        return;
    std::vector<Volume> now;
    for (int i = 0; i < n; ++i) {
        Volume one;
        one.at = all[(size_t)i].f_mntonname;
        one.id = ((uint64_t)(uint32_t)all[(size_t)i].f_fsid.val[0] << 32) | (uint32_t)all[(size_t)i].f_fsid.val[1];
        bool known = false;
        for (const Volume& o : v.list)
            if (o.at == one.at && o.id == one.id) {
                one.folds = o.folds;
                known     = true;
            }
        if (!known) {
            // (A share is not asked: a server that does not answer would hold the caller. Most find a name whatever its case.)
            one.folds = !(all[(size_t)i].f_flags & MNT_LOCAL) || ::pathconf(one.at.c_str(), _PC_CASE_SENSITIVE) != 1;
        }
        now.push_back(std::move(one));
    }
    v.list.swap(now);
}
#else
const bool kFoldsUsually = false;

void read_volumes(Volumes& v)
{
    FILE* f = ::fopen("/proc/self/mountinfo", "re");
    if (!f)
        return;
    std::vector<Volume>         now;
    std::unordered_set<PathStr> kernels;
    char                        line[8192];
    while (::fgets(line, sizeof line, f)) {
        // "36 35 98:0 /mnt1 /mnt2 rw,noatime master:1 - ext3 /dev/root rw,errors=continue"
        std::vector<std::string> words;
        for (char* at = line; *at;) {
            while (*at == ' ' || *at == '\n')
                ++at;
            char* end = at;
            while (*end && *end != ' ' && *end != '\n')
                ++end;
            if (end > at)
                words.emplace_back(at, (size_t)(end - at));
            at = end;
        }
        size_t dash = 6;
        while (dash < words.size() && words[dash] != "-")
            ++dash;
        if (words.size() < 7 || dash + 1 >= words.size())
            continue;
        Volume one;
        // (A space in a mount's path is written "\040".)
        const std::string& w = words[4];
        for (size_t i = 0; i < w.size(); ++i) {
            if (w[i] == '\\' && i + 3 < w.size() && w[i + 1] >= '0' && w[i + 1] <= '3') {
                one.at += (char)strtol(w.substr(i + 1, 3).c_str(), nullptr, 8);
                i += 3;
            } else
                one.at += w[i];
        }
        // FAT and exFAT find a name whatever its case; so does any volume
        // mounted to (ntfs3's, cifs's and jfs's "nocase"). The rest do not --
        // NTFS as Linux mounts it keeps "A" and "a" apart.
        const std::string& type = words[dash + 1];
        const std::string  opts = "," + words[5] + "," + (dash + 3 < words.size() ? words[dash + 3] : std::string()) + ",";
        one.folds = type == "vfat" || type == "msdos" || type == "exfat" || opts.find(",nocase,") != std::string::npos;
        static const char* const kKernels[] = { "proc", "sysfs", "devtmpfs", "devpts", "cgroup", "cgroup2", "securityfs",
                                                "pstore", "bpf", "debugfs", "tracefs", "configfs", "fusectl", "mqueue",
                                                "hugetlbfs", "binfmt_misc", "efivarfs", "nsfs", "rpc_pipefs", "selinuxfs" };
        for (const char* k : kKernels)
            if (type == k)
                kernels.insert(one.at);
        now.push_back(std::move(one));
    }
    ::fclose(f);
    v.list.swap(now);
    v.kernels.swap(kernels);
}
#endif

std::mutex g_volumes_m;
Volumes    g_volumes;

// Under g_volumes_m: the list as it is now, read again when it is three seconds old.
Volumes& volumes_now()
{
    Volumes&       v   = g_volumes;
    const uint64_t now = ticks_ms();
    if (!v.read || now - v.read_at > 3000) {
        read_volumes(v);
        v.read    = true;
        v.read_at = now;
        v.any     = false;
        for (const Volume& o : v.list)
            v.any = v.any || o.folds;
    }
    return v;
}

// The volume `path` (absolute) is on finds a name whatever its case.
bool folds_at(const Char* path, size_t n)
{
    if (n == 0 || path[0] != '/')
        return false;
    std::lock_guard<std::mutex> lock(g_volumes_m);
    Volumes&                    v = volumes_now();
    if (v.list.empty())
        return kFoldsUsually;
    if (!v.any)
        return false;
    // The volume mounted deepest on the way to it.
    const Volume* best = nullptr;
    for (const Volume& o : v.list) {
        const size_t len = o.at.size();
        if (len > n || memcmp(o.at.data(), path, len) != 0 || (len > 1 && len < n && path[len] != '/'))
            continue;
        if (!best || len >= best->at.size())   // (the later of two at one place lies over the earlier)
            best = &o;
    }
    return best ? best->folds : kFoldsUsually;
}

// `s` in one case, each letter kept at its length (a key stands where its
// path stood: src/bridge.cpp cuts one by the other's lengths). A letter whose
// other case is longer or shorter in UTF-8 stays as it is.
void recase_in_place(PathStr& s, bool up)
{
    const locale_t loc = case_locale();
    std::string    one;
    for (size_t i = 0; i < s.size();) {
        const size_t from  = i;
        bool         plain = false;
        const uint32_t c   = take_utf8(s, i, plain);
        if (!plain)
            continue;
        uint32_t to = c;
        if (c < 0x80)
            to = up ? (c >= 'a' && c <= 'z' ? c - 32 : c) : (c >= 'A' && c <= 'Z' ? c + 32 : c);
        else if (loc)
            to = (uint32_t)(up ? ::towupper_l((wint_t)c, loc) : ::towlower_l((wint_t)c, loc));
        if (to == c)
            continue;
        one.clear();
        put_utf8(one, to);
        if (one.size() == i - from)
            memcpy(&s[from], one.data(), one.size());
    }
}

} // namespace

void name_key(PathStr& s)
{
    if (folds_at(s.data(), s.size()))
        recase_in_place(s, true);
}

#ifdef __linux__
// (src/os.h. By the kernel's list of mounts, as the volumes' cases are.)
bool kernel_tree(const PathStr& dir)
{
    if (dir.size() < 2 || dir[0] != '/')
        return false;
    std::lock_guard<std::mutex> lock(g_volumes_m);
    const Volumes&              v = volumes_now();
    if (v.kernels.empty())
        return false;
    if (dir.back() != '/')
        return v.kernels.count(dir) != 0;
    PathStr d = dir;
    while (d.size() > 1 && d.back() == '/')
        d.pop_back();
    return v.kernels.count(d) != 0;
}
#endif
void name_key_low(PathStr& s)
{
    if (folds_at(s.data(), s.size()))
        recase_in_place(s, false);
}

// (One unit of the path's text: a letter of UTF-8 past ASCII is several, and
// is left to upper() / lower().)
Char upper_char(Char c) { return c >= 'a' && c <= 'z' ? (Char)(c - 32) : c; }
bool is_alnum(Char c) { return (unsigned char)c >= 0x80 || isalnum((unsigned char)c) != 0; }

bool same_text(const Char* a, int na, const Char* b, int nb)
{
    if (na < 0)
        na = (int)strlen(a);
    if (nb < 0)
        nb = (int)strlen(b);
    if (na != nb)
        return false;
    if (memcmp(a, b, (size_t)na) == 0)
        return true;
    // Two paths on a volume that finds a name whatever its case (see above).
    if (!folds_at(a, (size_t)na) || !folds_at(b, (size_t)nb))
        return false;
    PathStr ka(a, (size_t)na), kb(b, (size_t)nb);
    recase_in_place(ka, true);
    recase_in_place(kb, true);
    return ka == kb;
}

bool same_text(const PathStr& a, const PathStr& b) { return same_text(a.data(), (int)a.size(), b.data(), (int)b.size()); }

bool same_ext(const Char* a, int na, const Char* b, int nb)
{
    if (na < 0)
        na = (int)strlen(a);
    if (nb < 0)
        nb = (int)strlen(b);
    return na == nb && ::strncasecmp(a, b, (size_t)na) == 0;
}

// ---- time -------------------------------------------------------------------------

void sleep_ms(unsigned ms) { ::usleep((useconds_t)ms * 1000); }

namespace {

DateTime date_of(const struct tm& t, int ms)
{
    DateTime d;
    d.year = t.tm_year + 1900, d.month = t.tm_mon + 1, d.day = t.tm_mday;
    d.hour = t.tm_hour, d.minute = t.tm_min, d.second = t.tm_sec, d.ms = ms;
    d.weekday = t.tm_wday;
    return d;
}

struct tm tm_of(const DateTime& d)
{
    struct tm t{};
    t.tm_year = d.year - 1900, t.tm_mon = d.month - 1, t.tm_mday = d.day;
    t.tm_hour = d.hour, t.tm_min = d.minute, t.tm_sec = d.second;
    t.tm_wday  = d.weekday;
    t.tm_isdst = -1;
    return t;
}

} // namespace

DateTime local_now()
{
    struct timespec now;
    ::clock_gettime(CLOCK_REALTIME, &now);
    struct tm t{};
    ::localtime_r(&now.tv_sec, &t);
    return date_of(t, (int)(now.tv_nsec / 1000000));
}

// (The zone's rules for the date's own year are the C library's: its zone
// files hold every change there was.)
bool utc_to_local(int64_t ticks, DateTime& local)
{
    struct timespec ts;
    unix_of(ticks, ts);
    struct tm t{};
    if (!::localtime_r(&ts.tv_sec, &t))
        return false;
    local = date_of(t, (int)(ts.tv_nsec / 1000000));
    return true;
}

bool local_to_utc(const DateTime& local, int64_t& ticks)
{
    struct tm    t = tm_of(local);
    errno          = 0;
    const time_t s = ::mktime(&t);
    if (s == (time_t)-1 && errno != 0)
        return false;
    ticks = ticks_of((int64_t)s, (long)local.ms * 1000000L);
    return true;
}

bool utc_ticks(const DateTime& utc, int64_t& ticks)
{
    if (utc.month < 1 || utc.month > 12 || utc.day < 1 || utc.day > 31 || utc.hour < 0 || utc.hour > 23 || utc.minute < 0 ||
        utc.minute > 59 || utc.second < 0 || utc.second > 59 || utc.year < 1601)
        return false;
    struct tm t = tm_of(utc);
    t.tm_isdst  = 0;
    const time_t s = ::timegm(&t);
    // (timegm carries a day there is none of -- the 31st of June -- into the next month.)
    if (t.tm_mday != utc.day || t.tm_mon != utc.month - 1)
        return false;
    ticks = ticks_of((int64_t)s, (long)utc.ms * 1000000L);
    return true;
}

#ifndef __APPLE__   // (the Mac's settings are not in the environment: src/mac/os_mac.mm)
// By the user's own settings for dates and times (LC_TIME), without changing
// the program's locale: the numbers it writes elsewhere stay as they are.
bool short_date_time(const DateTime& local, std::string& out)
{
    static const locale_t loc = ::newlocale(LC_TIME_MASK, "", (locale_t)0);
    static const bool     half = [] {
        if (!loc)
            return false;
        const char* fmt = ::nl_langinfo_l(T_FMT, loc);
        return fmt && (strstr(fmt, "%r") || strstr(fmt, "%I") || strstr(fmt, "%l"));
    }();
    const struct tm t = tm_of(local);
    char            d[64], h[64];
    const size_t    nd = loc ? ::strftime_l(d, sizeof d, "%x", &t, loc) : ::strftime(d, sizeof d, "%Y-%m-%d", &t);
    const size_t    nt = loc && half ? ::strftime_l(h, sizeof h, "%I:%M %p", &t, loc) : ::strftime(h, sizeof h, "%H:%M", &t);
    if (nd == 0 || nt == 0)
        return false;
    out = std::string(d, nd) + " " + std::string(h, nt);
    return true;
}
#endif

uint64_t ticks_ms()
{
    struct timespec t;
#ifdef CLOCK_BOOTTIME
    ::clock_gettime(CLOCK_BOOTTIME, &t);
#else
    ::clock_gettime(CLOCK_MONOTONIC, &t);
#endif
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

uint64_t fine_ticks()
{
    struct timespec t;
    ::clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

uint32_t pid() { return (uint32_t)::getpid(); }

int64_t now_ticks()
{
    struct timespec now;
    ::clock_gettime(CLOCK_REALTIME, &now);
    return ticks_of(now.tv_sec, now.tv_nsec);
}

// ---- the user's folders -----------------------------------------------------------
#ifndef __APPLE__   // (the Mac's folders, screens and About lines: src/mac/os_mac.mm)

namespace {

// ~/.config/user-dirs.dirs: XDG_DOWNLOAD_DIR="$HOME/Downloads" (xdg-user-dirs).
PathStr xdg_user_dir(const char* key, const char* fallback)
{
    const PathStr home = home_dir();
    PathStr       conf = env("XDG_CONFIG_HOME");
    if (conf.empty())
        conf = home + "/.config";
    // The file read once for the file as it is (its date and size): every
    // asking read it through again -- seven times for one folder's picture
    // (src/linux/icons_linux.cpp), each a file opened.
    std::string text;
    {
        static std::mutex  m;
        static PathStr     kept_of;
        static std::string kept;
        static int64_t     kept_stamp = -1, kept_size = -1;
        const PathStr      file = conf + "/user-dirs.dirs";
        struct stat        st;
        const bool         there = ::stat(file.c_str(), &st) == 0;
        const int64_t      stamp = there ? (int64_t)st.st_mtim.tv_sec * 1000000000LL + (int64_t)st.st_mtim.tv_nsec : 0;
        const int64_t      size  = there ? (int64_t)st.st_size : 0;
        std::lock_guard<std::mutex> g(m);
        if (kept_of != file || kept_stamp != stamp || kept_size != size) {
            kept.clear();
            if (there)
                read_file(file, kept, 1 << 20);
            kept_of    = file;
            kept_stamp = stamp;
            kept_size  = size;
        }
        text = kept;
    }
    const std::string want = std::string(key) + "=";
    size_t            at   = 0;
    while (at < text.size()) {
        const size_t end  = std::min(text.find('\n', at), text.size());
        std::string  line = text.substr(at, end - at);
        at                = end + 1;
        const size_t from = line.find_first_not_of(" \t");
        if (from == std::string::npos || line.compare(from, want.size(), want) != 0)
            continue;
        std::string v = line.substr(from + want.size());
        while (!v.empty() && (v.back() == '\r' || v.back() == ' ' || v.back() == '\t'))
            v.pop_back();
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
            v = v.substr(1, v.size() - 2);
        if (v.compare(0, 5, "$HOME") == 0)
            v = home + v.substr(5);
        while (v.size() > 1 && v.back() == '/')
            v.pop_back();
        if (!v.empty() && v[0] == '/' && v != home)   // (a folder the user switched off is written as $HOME itself)
            return v;
    }
    return fallback ? home + "/" + fallback : PathStr();
}

} // namespace

// (An AppImage's program is inside its read-only mount: beside it means
// beside the .AppImage file, which the runtime names in APPIMAGE.)
PathStr portable_folder(const PathStr& exe_folder)
{
    const PathStr image = env("APPIMAGE");
    const size_t  cut   = image.rfind('/');
    if (!image.empty() && image[0] == '/' && cut != PathStr::npos)
        return cut == 0 ? PathStr("/") : image.substr(0, cut);
    return exe_folder;
}
PathStr settings_leaf(const PathStr&) { return "filo"; }   // ~/.config/filo

PathStr known_folder(Folder which, Known how)
{
    PathStr out;
    switch (which) {
    case Folder::Desktop: out = xdg_user_dir("XDG_DESKTOP_DIR", "Desktop"); break;
    case Folder::Documents: out = xdg_user_dir("XDG_DOCUMENTS_DIR", "Documents"); break;
    case Folder::Downloads: out = xdg_user_dir("XDG_DOWNLOAD_DIR", "Downloads"); break;
    case Folder::Pictures: out = xdg_user_dir("XDG_PICTURES_DIR", "Pictures"); break;
    case Folder::Music: out = xdg_user_dir("XDG_MUSIC_DIR", "Music"); break;
    case Folder::Videos: out = xdg_user_dir("XDG_VIDEOS_DIR", "Videos"); break;
    case Folder::Home: out = home_dir(); break;
    case Folder::Settings:
        out = env("XDG_CONFIG_HOME");
        if (out.empty() || out[0] != '/')
            out = home_dir() + "/.config";
        break;
    }
    if (how == Known::Made && !out.empty())
        make_folders(out);
    else if (how == Known::Checked && !out.empty()) {
        struct stat st;
        if (::stat(out.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
            out.clear();
    }
    return out;
}

// (The screens' work areas: src/posix/windows_posix.cpp.)

// ---- for the About page -----------------------------------------------------------

std::string system_text()
{
    std::string name;
#ifdef __linux__
    std::string text;
    read_file("/etc/os-release", text, 1 << 20);
    size_t p = text.compare(0, 12, "PRETTY_NAME=") == 0 ? 0 : text.find("\nPRETTY_NAME=");
    if (p != std::string::npos) {
        p               = text.find('=', p) + 1;
        const size_t end = std::min(text.find('\n', p), text.size());
        name             = text.substr(p, end - p);
        if (name.size() >= 2 && name.front() == '"' && name.back() == '"')
            name = name.substr(1, name.size() - 2);
    }
#endif
    struct utsname u{};
    if (::uname(&u) == 0) {
        const std::string kernel = std::string(u.sysname) + " " + u.release;
        name                     = name.empty() ? kernel : name + " (" + kernel + ")";
    }
    return name.empty() ? std::string("POSIX") : name;
}

bool memory_use(uint64_t& priv, uint64_t& resident)
{
#ifdef __linux__
    std::string text;
    {
        // (A /proc file says its size is 0: read to its end, not by its size.)
        const int fd = ::open("/proc/self/status", O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            return false;
        char    buf[8192];
        ssize_t n;
        while ((n = ::read(fd, buf, sizeof buf)) > 0)
            text.append(buf, (size_t)n);
        ::close(fd);
    }
    auto kb = [&](const char* key, uint64_t& out) {
        const size_t at = text.find(key);
        if (at == std::string::npos)
            return false;
        out = strtoull(text.c_str() + at + strlen(key), nullptr, 10) * 1024u;
        return true;
    };
    uint64_t anon = 0, swap = 0;
    if (!kb("VmRSS:", resident) || !kb("RssAnon:", anon))
        return false;
    kb("VmSwap:", swap);
    priv = anon + swap;
    return true;
#else
    (void)priv;
    (void)resident;
    return false;
#endif
}
#endif   // !__APPLE__

} // namespace os

// ---- src/listing.h's system half that is no folder read --------------------------

PathStr     widen(const std::string& s) { return s; }
std::string narrow(const Char* s, int n) { return n <= 0 ? std::string() : std::string(s, (size_t)n); }

// (A path of any length is taken as it is.)
PathStr long_path(const PathStr& path) { return path; }
PathStr startable_dir(const PathStr& dir) { return dir; }

bool make_folders(const PathStr& dir)
{
    PathStr d = dir;
    while (d.size() > 1 && d.back() == '/')
        d.pop_back();
    if (d.empty())
        return false;
    auto is_dir = [](const char* p) {
        struct stat st;
        return ::stat(p, &st) == 0 && S_ISDIR(st.st_mode);
    };
    if (is_dir(d.c_str()))
        return true;
    // From the first folder that is missing, down.
    size_t len = d.size();
    while (len > 1) {
        const size_t up = d.find_last_of('/', len - 1);
        if (up == PathStr::npos || up == 0)
            break;
        d[up]         = '\0';
        const bool ok = is_dir(d.c_str());
        d[up]         = '/';
        if (ok)
            break;
        len = up;
    }
    for (;;) {
        const char keep = d[len];   // (d[size()] is its '\0')
        d[len]          = '\0';
        const bool made = ::mkdir(d.c_str(), 0777) == 0 || errno == EEXIST;
        d[len]          = keep;
        if (!made) {
            os::fail();
            return false;
        }
        if (len >= d.size())
            break;
        len = std::min(d.find('/', len + 1), d.size());
    }
    return is_dir(d.c_str());
}

bool save_file(const PathStr& path, const std::string& text, unsigned long* error, bool flush)
{
    auto failed = [&] {
        os::fail();
        if (error)
            *error = os::last_error();
        return false;
    };
    // A file that is a link (settings kept in a folder of the user's own, and
    // linked from here) is written where the link leads: put in place by a
    // rename under its own name, the link would be a plain file after.
    PathStr     real = path;
    struct stat was;
    if (::lstat(path.c_str(), &was) == 0 && S_ISLNK(was.st_mode)) {
        char whole[PATH_MAX];
        if (::realpath(path.c_str(), whole))
            real = whole;
    }
    // Under a name of this process's and this save's own: two Filos saving the
    // same file at once (a second one started with --instance) both wrote
    // into the one "<name>.tmp" -- nothing here keeps a second writer out, as
    // Windows does -- and what took the file's place was the two mixed.
    static std::atomic<unsigned> serial{ 0 };
    const PathStr tmp = real + "." + std::to_string((long)::getpid()) + "-" + std::to_string(++serial) + ".tmp";
    const int     fd  = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (fd < 0)
        return failed();
    // (Who may read it stays as it was: a file kept to the user alone was
    // everyone's to read after its first save.)
    struct stat old;
    if (::stat(real.c_str(), &old) == 0 && S_ISREG(old.st_mode))
        (void)::fchmod(fd, old.st_mode & 0777);
    // On the disk before it takes the old one's place; a short write (a full
    // disk) leaves the old file as it was.
    bool ok = os::write_all(fd, text.data(), text.size()) && (!flush || ::fsync(fd) == 0);
    if (!ok)
        os::fail();
    if (::close(fd) != 0 && ok) {
        ok = false;
        os::fail();
    }
    if (ok && ::rename(tmp.c_str(), real.c_str()) != 0) {
        ok = false;
        os::fail();
    }
    if (!ok) {
        ::unlink(tmp.c_str());
        if (error)
            *error = os::last_error();
        return false;
    }
    if (flush)
        os::sync_parent(real);
    return true;
}

// Where TMPDIR says; else /tmp -- but on Linux not a /tmp that is kept in
// memory (tmpfs, as many systems have it): a film opened from a phone is
// gigabytes, and would be held in memory there. Then a folder of Filo's own
// in the user's cache ("~/.cache/filo/tmp"), which is on a disk. Found once.
PathStr temp_folder()
{
    static const PathStr folder = [] {
        PathStr     t = os::env("TMPDIR");
        struct stat st;
        const bool  said = !t.empty() && t[0] == '/' && ::stat(t.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
        if (!said) {
            t = "/tmp";
#ifdef __linux__
            struct statfs fs;
            if (::statfs("/tmp", &fs) == 0 && (unsigned long)fs.f_type == 0x01021994ul /* TMPFS_MAGIC */) {
                PathStr cache = os::env("XDG_CACHE_HOME");
                if (cache.empty() || cache[0] != '/')
                    cache = os::known_folder(os::Folder::Home) + "/.cache";
                cache += "/filo/tmp";
                if (make_folders(cache) && ::access(cache.c_str(), W_OK | X_OK) == 0) {
                    ::chmod(cache.c_str(), 0700);
                    t = cache;
                }
            }
#endif
        }
        if (t.back() != '/')
            t += '/';
        return t;
    }();
    return folder;
}

// A file with no name where the system has those (gone with its handle, and
// with Filo however it ends); else one made and taken out of its folder at once.
void* open_temp_file(const Char* prefix, unsigned long* error)
{
    const PathStr dir = temp_folder();
#ifdef O_TMPFILE
    {
        const int fd = ::open(dir.c_str(), O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
        if (fd >= 0)
            return (void*)(intptr_t)fd;
    }
#endif
    PathStr name = dir + (prefix ? prefix : "") + "XXXXXX";
    const int fd = ::mkstemp(&name[0]);
    if (fd < 0) {
        os::fail();
        if (error)
            *error = os::last_error();
        return (void*)(intptr_t)-1;
    }
    ::unlink(name.c_str());
    return (void*)(intptr_t)fd;
}

// Names are told apart by their own bytes: "A" and "a" are two files. What is
// shown is ordered without case all the same, and searched so, for ASCII's
// letters (a letter of UTF-8 past them is several units: compared as written).
// The tables are asked by a unit made unsigned 16 bits wide -- a byte past
// ASCII lands in the last 128 places -- and every place is the unit itself.
// ---- a name's letters as units (src/os.h) ---------------------------------------

namespace {

// The code point at s[i] (UTF-8), i moved past it. A byte that is no part of
// one is a unit of its own (0xDC80 and up: half a pair that stands alone, so
// two such names still differ), as a name is any bytes at all here.
inline uint32_t next_point(const Char* s, int n, int& i)
{
    const unsigned char c = (unsigned char)s[i++];
    if (c < 0x80)
        return c;
    int      more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
    uint32_t cp   = more == 3 ? (c & 0x07u) : more == 2 ? (c & 0x0Fu) : (c & 0x1Fu);
    if (more < 0 || i + more > n)
        return 0xDC00u + c;
    for (int k = 0; k < more; ++k) {
        const unsigned char t = (unsigned char)s[i + k];
        if ((t & 0xC0) != 0x80)
            return 0xDC00u + c;
        cp = (cp << 6) | (t & 0x3Fu);
    }
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF) || cp < (more == 1 ? 0x80u : more == 2 ? 0x800u : 0x10000u))
        return 0xDC00u + c;
    i += more;
    return cp;
}

inline void put_point(PathStr& out, uint32_t cp)
{
    if (cp < 0x80)
        out += (char)cp;
    else if (cp < 0x800) {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

} // namespace

Unit unit_past_ascii(const Char* s, int n, int& i)
{
    const uint32_t cp = next_point(s, n, i);
    return cp < 0x10000 ? (Unit)cp : (Unit)(0xD800 + ((cp - 0x10000) >> 10));
}

Units::Units(const Char* s, int len) : s_(s), len_(len)
{
    // Never more units than bytes.
    Unit* to = small_;
    if (len > (int)(sizeof small_ / sizeof small_[0]))
        to = heap_ = (Unit*)malloc((size_t)len * sizeof(Unit));
    int count = 0, i = 0;
    while (i < len) {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            to[count++] = c;
            ++i;
            continue;
        }
        const uint32_t cp = next_point(s, len, i);
        if (cp < 0x10000)
            to[count++] = (Unit)cp;
        else {
            to[count++] = (Unit)(0xD800 + ((cp - 0x10000) >> 10));
            to[count++] = (Unit)(0xDC00 + ((cp - 0x10000) & 0x3FF));
        }
    }
    p = to;
    n = count;
}

Units::~Units() { free(heap_); }

// A letter found is every byte it is written in (a mark put over half of one
// would cut it in two).
void Units::back(int* at, std::vector<int>* hits) const
{
    const bool want_hits = hits && !hits->empty();
    if (!want_hits && !(at && *at > 0))
        return;
    std::vector<int> bytes;
    size_t           h    = 0;
    int              unit = 0, i = 0;
    bool             at_done = !at;
    while (i < len_ && (!at_done || (want_hits && h < hits->size()))) {
        const int      from  = i;
        const uint32_t cp    = next_point(s_, len_, i);
        const int      units = cp < 0x10000 ? 1 : 2;
        if (!at_done && *at < unit + units) {
            *at     = from;
            at_done = true;
        }
        if (want_hits) {
            bool hit = false;
            while (h < hits->size() && (*hits)[h] < unit + units) {
                hit = hit || (*hits)[h] >= unit;
                ++h;
            }
            if (hit)
                for (int b = from; b < i; ++b)
                    bytes.push_back(b);
        }
        unit += units;
    }
    if (want_hits)
        hits->swap(bytes);
}

void map_units(PathStr& s, const Unit* table)
{
    bool plain = true;
    for (Char& c : s) {
        if ((unsigned char)c >= 0x80) {
            plain = false;
            break;
        }
        c = (Char)table[(unsigned char)c];
    }
    if (plain)
        return;
    PathStr   out;
    const int n = (int)s.size();
    out.reserve(s.size());
    for (int i = 0; i < n;) {
        const int      from = i;
        const uint32_t cp   = next_point(s.data(), n, i);
        if (cp >= 0x10000 || (cp >= 0xD800 && cp <= 0xDFFF))
            out.append(s, (size_t)from, (size_t)(i - from));   // as it was
        else
            put_point(out, table[cp]);
    }
    s.swap(out);
}

// (A phone's names: src/mtp.cpp. Half a pair by itself is U+FFFD.)
PathStr text_of_units(const uint8_t* bytes, size_t count)
{
    PathStr out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        uint32_t cp = (uint32_t)bytes[i * 2] | ((uint32_t)bytes[i * 2 + 1] << 8);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < count) {
            const uint32_t low = (uint32_t)bytes[i * 2 + 2] | ((uint32_t)bytes[i * 2 + 3] << 8);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                ++i;
            }
        }
        if (cp >= 0xD800 && cp <= 0xDFFF)
            cp = 0xFFFD;
        put_point(out, cp);
    }
    return out;
}

// The two tables: no system call answers either question here, so they are
// Unicode's own, written out by tools/casetables.py. `upper` tells a small
// letter from a capital (where a word starts, which of two names that differ
// by case goes first); a name is the same as another by its own bytes alone
// (kNamesFold), not through this table.
#include "src/posix/casetables.inc"

void listing_tables(Unit* upper, Unit* order)
{
    for (int i = 0; i < 65536; ++i)
        upper[i] = (Unit)i;
    for (int c = 'a'; c <= 'z'; ++c)
        upper[c] = (Unit)(c - 32);
    for (const auto& pair : kUpperPairs)
        upper[pair[0]] = pair[1];
    for (int i = 0; i < 65536; ++i)
        order[i] = upper[i];
    for (const auto& pair : kBasePairs)
        order[pair[0]] = upper[pair[1]];
}

} // namespace fx

// What src/bridge.cpp asks of the system (src/bridge_os.h) on Linux: being the
// one Filo, the places there are to browse from, and a file opened as the
// desktop opens it.
//
// One Filo for every window: the first to start listens on a socket of its
// own in the user's runtime folder; one started after it writes the folder it
// was asked for there and ends. (DIL's own single instance, the desktop's
// org.freedesktop.Application, hands over files only: a second Filo started
// with nothing asks for a window too, and "--instance=<name>" is a Filo of its
// own.)
#include "src/bridge_os.h"
#include "src/work.h"

#include "src/posix/bin_posix.h"
#include "src/linux/mime_linux.h"
#include "src/devclip.h"
#include "src/jobs.h"
#include "src/openwith.h"
#include "src/ops.h"
#include "src/props.h"

#include "src/posix/drive_posix.h"
#include "src/posix/os_posix.h"

#include "src/bridge.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_flick.h"
#include "dil/support/linux/dil_desktop_linux.h"
#include "dil/runtime/dil_grab.h"
#include "dil/runtime/dil_input.h"
#include "dil/runtime/dil_keycodes.h"
#include "dil/runtime/dil_log.h"
#include "dil/runtime/dil_pick.h"
#include "dil/runtime/dil_screen.h"
#include "dil/runtime/dil_windows.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

#include <algorithm>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace fx {
namespace devclip {
uint32_t puts_posix();   // src/posix/devclip_posix.cpp: how many times a device's items were put on the clipboard
}
} // namespace fx

namespace fx {
namespace ops {
void clip_watch();   // (below: the clipboard looked at from then on)
}
namespace bridge {
namespace sys {

namespace {

const auto g_process_start = std::chrono::steady_clock::now();

PathStr g_instance;          // "--instance=<name>"
int     g_listen_fd = -1;    // the socket this Filo, the first, is asked on
int     g_wake[2]   = { -1, -1 };
std::atomic<bool> g_served{ false };   // the listening thread has ended
Events      g_events;
std::mutex  g_events_m;
bool        g_listening = false;
std::vector<std::string> g_asked_early;   // asked for before listen(): handed over by it

PathStr socket_path()
{
    PathStr dir = os::env("XDG_RUNTIME_DIR");
    struct stat st;
    if (dir.empty() || dir[0] != '/' || ::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        // No runtime folder: one of this user's own in /tmp, which is everyone's --
        // a folder, not a link, the user's, closed to the others. Where it cannot
        // be had there is no socket ("": this Filo is one of its own).
        dir = "/tmp/filo-" + std::to_string((unsigned long)::getuid());
        ::mkdir(dir.c_str(), 0700);
        if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & 077) != 0)
            return PathStr();
    }
    PathStr name = "filo-" + std::to_string((unsigned long)::getuid());
    for (const char c : g_instance)
        name += isalnum((unsigned char)c) || c == '-' || c == '_' ? c : '_';
    if (!g_instance.empty())
        name.insert(name.size() - g_instance.size(), "-");
    return dir + "/" + name + ".sock";
}

bool fill(sockaddr_un& addr, const PathStr& path)
{
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof addr.sun_path)
        return false;
    memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    return true;
}

void asked(const std::string& path)
{
    dil::post([path] {
        void (*open)(const std::string&) = nullptr;
        {
            std::lock_guard<std::mutex> g(g_events_m);
            if (!g_listening) {
                g_asked_early.push_back(path);
                return;
            }
            open = g_events.open;
        }
        if (open)
            open(path);
    });
}

void serve()
{
    for (;;) {
        pollfd fds[2] = { { g_listen_fd, POLLIN, 0 }, { g_wake[0], POLLIN, 0 } };
        if (::poll(fds, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (fds[1].revents)
            break;
        const int c = ::accept4(g_listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0)
            continue;
        // One message a connection: the folders, to the other end's close. (As
        // long as a command line gets: cut short, its last name was another's.)
        std::string text;
        char        buf[4096];
        pollfd      one = { c, POLLIN, 0 };
        while (text.size() < (8u << 20) && ::poll(&one, 1, 2000) > 0) {
            const ssize_t n = ::read(c, buf, sizeof buf);
            if (n <= 0)
                break;
            text.append(buf, (size_t)n);
        }
        const char ack = 1;
        (void)!::write(c, &ack, 1);
        ::close(c);
        asked(text);
    }
    g_served = true;
}

} // namespace

void name_instance(const PathStr& name) { g_instance = name; }

bool be_the_instance(const std::function<std::string()>& path)
{
    const PathStr at = socket_path();
    sockaddr_un   addr;
    if (!fill(addr, at))
        return true;   // (no socket to be asked on: a Filo of its own)
    for (int tries = 0; tries < 3; ++tries) {
        // Is one up? It takes the folder, and this one ends.
        const int c = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (c < 0)
            return true;
        if (::connect(c, (const sockaddr*)&addr, sizeof addr) == 0) {
            const std::string text = path();
            os::write_all(c, text.data(), text.size());
            ::shutdown(c, SHUT_WR);
            char   ack = 0;
            pollfd one = { c, POLLIN, 0 };
            if (::poll(&one, 1, 5000) > 0)
                (void)!::read(c, &ack, 1);
            ::close(c);
            if (ack == 1)
                return false;
            // (It took the connection and never answered: taken as gone.)
        } else
            ::close(c);
        // None: this one is it. A socket file left by a Filo that was killed
        // is in the way of bind(); only the one that holds the lock beside it
        // may take it away, so two started at once do not both think so.
        const int lock = ::open((at + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (lock < 0)
            return true;
        struct flock fl{};
        fl.l_type   = F_WRLCK;
        fl.l_whence = SEEK_SET;
        if (::fcntl(lock, F_SETLK, &fl) != 0) {
            ::close(lock);   // another is coming up: asked again in a moment
            os::sleep_ms(100);
            continue;
        }
        ::unlink(at.c_str());
        const int s = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (s < 0 || ::bind(s, (const sockaddr*)&addr, sizeof addr) != 0 || ::listen(s, 16) != 0 || ::pipe2(g_wake, O_CLOEXEC) != 0) {
            if (s >= 0)
                ::close(s);
            ::close(lock);
            return true;
        }
        // (The lock is held for as long as this Filo runs: its handle is never closed.)
        g_listen_fd = s;
        work::run("bridge_linux: be_the_instance", [] { serve(); });
        return true;
    }
    return true;
}

namespace {

std::thread::id g_frame_thread;

// (src/posix/os_posix.h set_launch_token().) The display's to make, on the
// frame thread: asked from another, it is made there and waited for a moment.
std::string launch_token()
{
    const auto make = []() -> std::string {
        dil::desktop::lx::Display* d = dil::desktop::lx::current_display();
        return d ? d->launch_token() : std::string();
    };
    if (std::this_thread::get_id() == g_frame_thread)
        return make();
    struct Wait
    {
        std::mutex              m;
        std::condition_variable cv;
        bool                    done = false;
        std::string             token;
    };
    auto w = std::make_shared<Wait>();
    dil::post([w, make] {
        std::string t = make();
        std::lock_guard<std::mutex> g(w->m);
        w->token = std::move(t);
        w->done  = true;
        w->cv.notify_all();
    });
    std::unique_lock<std::mutex> lock(w->m);
    w->cv.wait_for(lock, std::chrono::milliseconds(500), [&] { return w->done; });
    return w->done ? w->token : std::string();
}

} // namespace

void listen(const Events& e)
{
    g_frame_thread = std::this_thread::get_id();
    os::set_launch_token(&launch_token);
    std::vector<std::string> early;
    {
        std::lock_guard<std::mutex> g(g_events_m);
        g_events    = e;
        g_listening = true;
        early.swap(g_asked_early);
    }
    for (const std::string& p : early)
        if (e.open)
            e.open(p);
    // What the trash holds changed (Filo's own doing, or another program's).
    bin::on_changed([] {
        void (*said)() = nullptr;
        {
            std::lock_guard<std::mutex> g(g_events_m);
            if (g_listening)
                said = g_events.bin;
        }
        if (said)
            said();
    });
    start_drive();
}

// ---- the desktop's own shares ---------------------------------------------------------
// A share GNOME's file manager mounted ("smb://", "sftp://", "dav://") is a
// folder inside the desktop's one folder for them, $XDG_RUNTIME_DIR/gvfs: no
// mount of the kernel's list, so none of mounts() below -- the test there for
// "/gvfs/" in a mount's path never found one, and no such share was ever a
// row. They are read here instead, by the thread of listen_broadcasts() (the
// folder is another program's to answer for: never asked on the frame
// thread), and roots() hands out what was read last.
namespace {

PathStr gvfs_dir()
{
    PathStr run = os::env("XDG_RUNTIME_DIR");
    if (run.empty() || run[0] != '/')
        run = "/run/user/" + std::to_string((unsigned long)::getuid());
    return run + "/gvfs";
}

std::mutex           g_gvfs_m;
std::vector<PathStr> g_gvfs;   // under g_gvfs_m: the shares there now, each its whole path

// Read again. True when they are not the ones read last.
bool gvfs_read()
{
    std::vector<PathStr> now;
    const PathStr        dir = gvfs_dir();
    if (DIR* d = ::opendir(dir.c_str())) {
        while (const dirent* e = ::readdir(d)) {
            const char* n = e->d_name;
            // (A phone or a camera the desktop holds is Filo's own to show: src/mtp.h.)
            if (n[0] == '.' || strncmp(n, "mtp:", 4) == 0 || strncmp(n, "gphoto2:", 8) == 0 || strncmp(n, "afc:", 4) == 0)
                continue;
            now.push_back(dir + "/" + n);
        }
        ::closedir(d);
    }
    std::sort(now.begin(), now.end());
    std::lock_guard<std::mutex> g(g_gvfs_m);
    if (now == g_gvfs)
        return false;
    g_gvfs.swap(now);
    return true;
}

} // namespace

// A root's name for the lists: a volume's is its folder's (the desktop mounts
// one under its own label, /media/<user>/<label>); a share's is made from
// what its folder says of it ("smb-share:server=nas,share=films": "films on nas").
PathStr volume_name(const PathStr& root)
{
    if (root == "/")
        return "File System";
    PathStr r = root;
    while (r.size() > 1 && r.back() == '/')
        r.pop_back();
    const PathStr leaf   = r.substr(r.find_last_of('/') + 1);
    const PathStr shares = gvfs_dir() + "/";
    const size_t  colon  = leaf.find(':');
    if (r.compare(0, shares.size(), shares) != 0 || colon == PathStr::npos)
        return leaf;
    auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    PathStr server, share;
    for (size_t at = colon + 1; at < leaf.size();) {
        const size_t  end = std::min(leaf.find(',', at), leaf.size());
        const PathStr one = leaf.substr(at, end - at);
        at                = end + 1;
        const size_t eq = one.find('=');
        if (eq == PathStr::npos)
            continue;
        PathStr value;   // ("%2F" and its like, as the folder's name writes them)
        for (size_t i = eq + 1; i < one.size(); ++i) {
            if (one[i] == '%' && i + 2 < one.size() && digit(one[i + 1]) >= 0 && digit(one[i + 2]) >= 0) {
                value += (char)(digit(one[i + 1]) * 16 + digit(one[i + 2]));
                i += 2;
            } else
                value += one[i];
        }
        const PathStr key = one.substr(0, eq);
        if (key == "share")
            share = value;
        else if ((key == "server" || key == "host") && server.empty())
            server = value;
    }
    if (server.empty())
        return leaf;
    return share.empty() ? server : share + " on " + server;
}

// A volume mounted or let go: the kernel marks its list of mounts
// (/proc/self/mountinfo) as changed for whoever waits on it, and the list has
// to be read through before it says so again. Told a moment later (one stick
// is several changes), on the frame thread, once for them all.
void listen_broadcasts()
{
    static std::atomic<bool> begun{ false };
    if (begun.exchange(true))
        return;
    work::run("bridge_linux: listen_broadcasts", [] {
        const int fd = ::open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            return;
        char buf[4096];
        const auto say = [] {
            dil::post([] {
                void (*devices)() = nullptr;
                {
                    std::lock_guard<std::mutex> g(g_events_m);
                    if (g_listening)
                        devices = g_events.devices;
                }
                if (devices)
                    devices();
            });
        };
        // The desktop's own shares (gvfs_read()) are in no list the kernel
        // marks, and what their folder holds is made up by another program,
        // which the kernel tells nobody of: looked at every five seconds --
        // only where the desktop has such a folder at all (GNOME and its kin).
        struct stat    folder;
        const bool     shares = ::stat(gvfs_dir().c_str(), &folder) == 0 && S_ISDIR(folder.st_mode);
        if (shares && gvfs_read())
            say();
        for (;;) {
            pollfd    p = { fd, POLLPRI | POLLERR, 0 };
            const int n = ::poll(&p, 1, shares ? 5000 : -1);
            if (n < 0 && errno != EINTR)
                break;
            const bool mounted = n > 0 && (p.revents & (POLLPRI | POLLERR)) != 0;
            if (mounted) {
                os::sleep_ms(300);
                ::lseek(fd, 0, SEEK_SET);
                while (::read(fd, buf, sizeof buf) > 0) {
                }
            }
            const bool shared = shares && gvfs_read();
            if (mounted || shared)
                say();
        }
        ::close(fd);
    });
}

// (No volume is held by a watch here -- src/linux/watch_linux.cpp -- so none
// is listened to for being asked to go.)
void listen_clipboard() { ops::clip_watch(); }
void watch_volumes() {}

void stop_listening()
{
    {
        std::lock_guard<std::mutex> g(g_events_m);
        g_listening = false;
        g_events    = Events();
    }
    if (g_listen_fd < 0)
        return;
    const char one = 1;
    (void)!::write(g_wake[1], &one, 1);
    for (int i = 0; i < 100 && !g_served; ++i)
        os::sleep_ms(10);
    ::close(g_listen_fd);
    g_listen_fd = -1;
    const PathStr at = socket_path();
    if (!at.empty())
        ::unlink(at.c_str());
}

// ---- this process ------------------------------------------------------------------

double since_process_ms()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_process_start).count();
}

// (A folder a program stands in cannot be unmounted with its volume.)
PathStr leave_start_folder()
{
    char    buf[4096];
    PathStr was = ::getcwd(buf, sizeof buf) ? PathStr(buf) : PathStr();
    if (::chdir("/") != 0)
        dil::log_info("filo", "the start folder could not be left");
    return was;
}

PathStr home_path()
{
    const PathStr home = os::known_folder(os::Folder::Home);
    return home.empty() ? PathStr("/") : home;
}

// ---- places ------------------------------------------------------------------------

void enumerate_shares(const PathStr& server, Listing& out)
{
    out.dir = server;
    out.entries.clear();
    out.names.clear();
    out.dirs = out.files = 0;
    out.bytes = 0;
    out.error = os::err::not_supported;
}

namespace {

// "\040" and its like in /proc/self/mountinfo's paths.
PathStr unescaped(const std::string& s)
{
    PathStr out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 3 < s.size() && isdigit((unsigned char)s[i + 1])) {
            out += (char)strtol(s.substr(i + 1, 3).c_str(), nullptr, 8);
            i += 3;
        } else
            out += s[i];
    }
    return out;
}

struct Mount
{
    PathStr at, type, source;
};

// A /proc file says its size is 0: read to its end.
std::string read_proc(const char* path)
{
    std::string text;
    const int   fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return text;
    char    buf[16384];
    ssize_t n;
    while ((n = ::read(fd, buf, sizeof buf)) > 0)
        text.append(buf, (size_t)n);
    ::close(fd);
    return text;
}

std::vector<Mount> mounts()
{
    std::vector<Mount> out;
    const std::string  text = read_proc("/proc/self/mountinfo");
    size_t             at   = 0;
    while (at < text.size()) {
        const size_t      end  = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, end - at);
        at                     = end + 1;
        // id parent major:minor root mount-point options [optional...] - type source super-options
        std::vector<std::string> f;
        size_t                   i = 0;
        while (i < line.size()) {
            const size_t e = std::min(line.find(' ', i), line.size());
            f.push_back(line.substr(i, e - i));
            i = e + 1;
        }
        size_t dash = 6;
        while (dash < f.size() && f[dash] != "-")
            ++dash;
        if (f.size() < 7 || dash + 2 >= f.size())
            continue;
        Mount m;
        m.at     = unescaped(f[4]);
        m.type   = f[dash + 1];
        m.source = unescaped(f[dash + 2]);
        out.push_back(std::move(m));
    }
    return out;
}

bool starts(const PathStr& s, const char* pre)
{
    const size_t n = strlen(pre);
    return s.compare(0, n, pre) == 0 && (s.size() == n || s[n] == '/' || pre[n - 1] == '/');
}

// A mount a person put there or plugged in -- not the system's own (/proc,
// /sys, /boot, a snap's image, a container's layers).
bool browsable(const Mount& m)
{
    static const char* const kNot[] = { "proc", "sysfs", "devtmpfs", "devpts", "tmpfs", "cgroup", "cgroup2", "securityfs",
                                        "pstore", "bpf", "debugfs", "tracefs", "configfs", "fusectl", "mqueue", "hugetlbfs",
                                        "autofs", "binfmt_misc", "efivarfs", "squashfs", "overlay", "nsfs", "ramfs",
                                        "rpc_pipefs", "fuse.portal", "fuse.gvfsd-fuse", "fuse.snapfuse", "selinuxfs" };
    for (const char* t : kNot)
        if (m.type == t)
            return false;
    if (m.at == "/")
        return true;
    // (/var itself and its system folders, /opt, /srv, /root, /etc, /.snapshots:
    // the parts of the system's own disk a Btrfs or ZFS installation mounts one
    // by one -- each was a "volume" in the list. /home stays: a disk of its own
    // for many, and its free space is the user's to see. So does what is under
    // /var/mnt and /var/home, where some systems keep the user's.)
    if (m.at == "/var")
        return false;
    for (const char* sys : { "/boot", "/proc", "/sys", "/dev", "/snap", "/var/lib", "/var/snap", "/var/log", "/var/cache", "/var/tmp",
                             "/var/spool", "/var/crash", "/run", "/tmp", "/usr", "/nix", "/opt", "/srv", "/root", "/etc",
                             "/.snapshots" })
        if (starts(m.at, sys) && !starts(m.at, "/run/media") && !starts(m.at, "/run/user"))
            return false;
    // (A share the desktop mounted is no mount of this list: gvfs_read().)
    if (starts(m.at, "/run/user"))
        return false;
    return true;
}

} // namespace

std::vector<PathStr> roots()
{
    std::vector<PathStr> out{ "/" };
    for (const Mount& m : mounts()) {
        if (m.at == "/" || !browsable(m))
            continue;
        bool had = false;
        for (const PathStr& r : out)
            had = had || r == m.at;
        if (!had)
            out.push_back(m.at);
    }
    {
        std::lock_guard<std::mutex> g(g_gvfs_m);
        out.insert(out.end(), g_gvfs.begin(), g_gvfs.end());
    }
    return out;
}

bool drive_facts(const PathStr& root, PathStr& label, bool& sized, uint64_t& avail, uint64_t& total)
{
    label = volume_name(root);
    // (A share the desktop mounted is not asked how full it is: the question
    // goes to its server, and one that does not answer would hold the caller.)
    const PathStr shares = gvfs_dir() + "/";
    struct statvfs v;
    sized = root.compare(0, shares.size(), shares) != 0 && ::statvfs(root.c_str(), &v) == 0 && v.f_blocks > 0;
    if (sized) {
        avail = (uint64_t)v.f_bavail * v.f_frsize;
        total = (uint64_t)v.f_blocks * v.f_frsize;
    }
    return true;
}

PathStr root_label(const PathStr&, const PathStr& name) { return name; }

// "PNG image": the desktop's name for a kind of file, in the user's language
// (the shared MIME database: src/linux/mime_linux.h), by the extension alone.
// One it does not know is "XYZ file", by the extension's own letters.
PathStr type_name(const PathStr& key, bool dir)
{
    if (dir) {
        const PathStr folder = mime::comment("inode/directory");
        return folder.empty() ? PathStr("Folder") : folder;
    }
    if (key.size() < 2 || key[0] != '.')
        return "File";
    const PathStr known = mime::comment(mime::of_ext(key));
    if (!known.empty())
        return known;
    PathStr ext = key.substr(1);
    os::upper(ext);
    return ext + " file";
}

// ---- opening ------------------------------------------------------------------------

namespace {

std::string file_uri(const PathStr& path)
{
    static const char kHex[] = "0123456789ABCDEF";
    std::string       out    = "file://";
    for (const char ch : path) {
        const unsigned char c = (unsigned char)ch;
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~')
            out += ch;
        else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

// A program: a file that may be run and is the machine's own code (ELF) -- an
// AppImage, a binary. A script is not one here: it is opened as the desktop
// opens it (in an editor, by most), as the desktop's own file manager does.
// Nor is a shared library, which often has the bit set too.
bool is_program(const PathStr& file)
{
    struct stat st;
    if (::stat(file.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || ::access(file.c_str(), X_OK) != 0)
        return false;
    const size_t  slash = file.rfind('/');
    const PathStr name  = slash == PathStr::npos ? file : file.substr(slash + 1);
    if (name.size() > 3 && (name.compare(name.size() - 3, 3, ".so") == 0 || name.find(".so.") != PathStr::npos))
        return false;
    const int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    unsigned char head[18] = {};
    const ssize_t n        = ::read(fd, head, sizeof head);
    ::close(fd);
    if (n < (ssize_t)sizeof head || memcmp(head, "\177ELF", 4) != 0)
        return false;
    // e_type, in the file's own byte order: ET_EXEC (2) or ET_DYN (3, a PIE).
    const unsigned type = head[5] == 2 ? (unsigned)head[16] << 8 | head[17] : (unsigned)head[17] << 8 | head[16];
    return type == 2 || type == 3;
}

// Started as a program of its own, in `dir`. Not with what an AppImage's
// runtime told Filo about Filo's own image: a program that reads APPDIR
// would look for its files in Filo's.
bool run_program(const PathStr& file, const PathStr& dir)
{
    // (os::spawn_program leaves the image's own variables out.)
    const char* argv[] = { file.c_str(), nullptr };
    posix_spawn_file_actions_t acts;
    posix_spawn_file_actions_init(&acts);
    if (!dir.empty())
        posix_spawn_file_actions_addchdir_np(&acts, dir.c_str());
    pid_t     pid = 0;
    const int e   = os::spawn_program(&pid, file.c_str(), false, &acts, const_cast<char* const*>(argv));
    posix_spawn_file_actions_destroy(&acts);
    if (e != 0)
        return false;
    os::reap(pid);   // (its end taken, whenever it comes)
    return true;
}

} // namespace

// A program is run. Anything else goes through the desktop's own "open this"
// (the portal DIL asks); xdg-open when that cannot be asked.
void shell_open(const PathStr& file, const PathStr& dir)
{
    // (The desktop has no program for a program: an AppImage went to what
    // opens disk images, and nothing started.)
    if (is_program(file) && run_program(file, dir))
        return;
    // (A launcher starts its program: the desktop's "open this" had it in a
    // text editor, under the program's own icon in the list.)
    if (openwith::start_launcher(file))
        return;
    if (dil::url::open_external(file_uri(file)))
        return;
    work::run("bridge_linux: shell_open", [file, dir] {
        const char* argv[] = { "xdg-open", file.c_str(), nullptr };
        posix_spawn_file_actions_t acts;
        posix_spawn_file_actions_init(&acts);
        if (!dir.empty())
            posix_spawn_file_actions_addchdir_np(&acts, dir.c_str());
        pid_t pid = 0;
        if (os::spawn_program(&pid, "xdg-open", true, &acts, const_cast<char* const*>(argv)) == 0)
            os::reap(pid);
        posix_spawn_file_actions_destroy(&acts);
    });
}

// (A shortcut file is Windows'; a link here is the file system's own, and is
// followed by it.)
PathStr link_target(const PathStr&) { return PathStr(); }

PathStr pick_folder(void*, const Char* title, const PathStr& dir)
{
    struct Wait
    {
        std::mutex              m;
        std::condition_variable cv;
        bool                    done = false;
        PathStr                 picked;
    };
    auto w = std::make_shared<Wait>();
    const std::string t = title ? title : "";
    dil::post([w, t, dir] {
        dil::platform::FolderRequest r;
        r.title     = t;
        r.start_dir = dir;
        const bool asked = dil::platform::can_pick_folder() &&
                           dil::platform::pick_folder(r, [w](const dil::platform::PickResult& res) {
                               std::lock_guard<std::mutex> g(w->m);
                               if (res.ok)
                                   w->picked = res.path;
                               w->done = true;
                               w->cv.notify_all();
                           });
        if (!asked) {
            std::lock_guard<std::mutex> g(w->m);
            w->done = true;
            w->cv.notify_all();
        }
    });
    std::unique_lock<std::mutex> lock(w->m);
    w->cv.wait(lock, [&] { return w->done; });
    return w->picked;
}

void set_text_render(int) {}

// The lines a notch of the wheel scrolls, where the desktop has such a
// setting: KDE's (System Settings, Mouse: "WheelScrollLines" under [KDE] in
// kdeglobals, which Qt's programs follow). GNOME and the rest have none --
// their programs scroll a fixed step -- so 3 there, the usual default. Asked
// at each notch: the files are looked at again when one's date has changed.
namespace {

float kde_wheel_lines()
{
    static PathStr  files[2];
    static int64_t  stamps[2] = { -1, -1 };
    static float    lines     = 3.0f;
    if (files[0].empty()) {
        const PathStr config = os::known_folder(os::Folder::Settings);
        files[0]             = config + "/kdeglobals";
        files[1]             = config + "/kdedefaults/kdeglobals";
    }
    bool changed = false;
    for (int i = 0; i < 2; ++i) {
        struct stat st;
        const int64_t now = ::stat(files[i].c_str(), &st) == 0 ? (int64_t)st.st_mtime * 1000000000LL + (int64_t)st.st_mtim.tv_nsec : 0;
        changed           = changed || now != stamps[i];
        stamps[i]         = now;
    }
    if (!changed)
        return lines;
    lines = 3.0f;
    // (The user's own file first; the defaults' only where it does not say.)
    for (int i = 0; i < 2; ++i) {
        std::string text;
        if (!stamps[i] || !os::read_file(files[i], text, 4 << 20))
            continue;
        bool   in_kde = false, found = false;
        size_t at     = 0;
        while (at < text.size() && !found) {
            size_t end = text.find('\n', at);
            if (end == std::string::npos)
                end = text.size();
            std::string line = text.substr(at, end - at);
            at               = end + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
                line.pop_back();
            if (!line.empty() && line[0] == '[')
                in_kde = line == "[KDE]";
            else if (in_kde && line.compare(0, 17, "WheelScrollLines=") == 0) {
                const int n = atoi(line.c_str() + 17);
                if (n >= 1 && n <= 100) {
                    lines = (float)n;
                    found = true;
                }
            }
        }
        if (found)
            break;
    }
    return lines;
}

} // namespace

void follow_wheel()
{
    if (os::env("XDG_CURRENT_DESKTOP").find("KDE") == PathStr::npos)
        return;   // (DIL's own answer without a hook: 3)
    dil::set_wheel_lines_hook(+[]() -> float { return kde_wheel_lines(); });
}

// ---- windows and keys ---------------------------------------------------------------

// (A window is known here by DIL's own: the desktop gives a program neither
// its windows' order nor where on the screen they are.)
void* native_window(const void* window) { return const_cast<void*>(window); }
// (last_used(): src/posix/windows_posix.cpp. to_screen() is asked for the
// system's own menu alone, which only Windows has.)
bool  to_screen(void*, double, double, int&, int&) { return false; }

bool shift_down() { return (dil::input::held_modifiers_app() & dil::keys::ShiftModifier) != 0; }
bool ctrl_down() { return (dil::input::held_modifiers_app() & dil::keys::ControlModifier) != 0; }

} // namespace sys
} // namespace bridge

// ---- the files on the clipboard (src/ops.h) ------------------------------------------
//
// The desktop's own, as its file managers leave them there: "text/uri-list"
// (every one reads it), GNOME's "x-special/gnome-copied-files" (a first line
// "cut" or "copy", then the same list: how Files, Nemo, Caja and Thunar tell a
// cut) and KDE's "application/x-kde-cutselection" ("1": Dolphin's), with the
// paths as plain text for a paste into anything else. Through DIL's display
// (the Wayland data device, X11's selections): the frame thread's.
//
// The desktop tells a program nothing when the clipboard changes hands: what
// it offers is looked at every so often, and a change said then.

namespace ops {

namespace {

namespace lx = dil::desktop::lx;

const char* const kUris  = "text/uri-list";
const char* const kGnome = "x-special/gnome-copied-files";
const char* const kKde   = "application/x-kde-cutselection";

uint32_t        g_clip_serial = 1;
std::string     g_clip_seen;        // the kinds of data the clipboard offered when last looked at
uint32_t        g_clip_puts   = 0;
dil::TimerHandle g_clip_watch;

std::string uri_of(const PathStr& path)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string       out   = "file://";
    for (unsigned char c : path) {
        if (c == '/' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~')
            out += (char)c;
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

// "file:///a%20b" (or "file://host/a") as a path; "" for anything else.
PathStr path_of_uri(const std::string& uri)
{
    if (uri.compare(0, 7, "file://") != 0)
        return PathStr();
    auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    PathStr out;
    for (size_t i = 7; i < uri.size(); ++i) {
        if (uri[i] == '%' && i + 2 < uri.size() && digit(uri[i + 1]) >= 0 && digit(uri[i + 2]) >= 0) {
            out += (char)(digit(uri[i + 1]) * 16 + digit(uri[i + 2]));
            i += 2;
        } else
            out += uri[i];
    }
    const size_t slash = out.find('/');
    return slash == PathStr::npos ? PathStr() : out.substr(slash);
}

std::vector<std::string> lines_of(const std::string& body)
{
    std::vector<std::string> out;
    for (size_t at = 0; at < body.size();) {
        const size_t end  = std::min(body.find('\n', at), body.size());
        std::string  line = body.substr(at, end - at);
        at                = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == '\0'))
            line.pop_back();
        if (!line.empty())
            out.push_back(std::move(line));
    }
    return out;
}

bool has(const std::vector<std::string>& types, const char* type)
{
    for (const std::string& t : types)
        if (t == type)
            return true;
    return false;
}

// What the clipboard offers now, as one text: different once anything else is put there.
// A phone's items are put there as plain text (src/posix/devclip_posix.cpp), which
// offers the kinds any text does: over a text already there -- a path copied as
// text, the empty one clip_clear() leaves, what a remote desktop's clipboard keeps
// -- nothing was seen to change, and Paste stayed off for them. Their count says it.
std::string offered()
{
    lx::Display* d = lx::current_display();
    std::string  out;
    if (d)
        for (const std::string& t : d->clipboard_types())
            out += t + "\n";
    out += "devices " + std::to_string(devclip::puts_posix()) + "\n";
    return out;
}

void clip_said()
{
    dil::post([] {
        void (*changed)() = nullptr;
        {
            std::lock_guard<std::mutex> g(bridge::sys::g_events_m);
            if (bridge::sys::g_listening)
                changed = bridge::sys::g_events.clipboard;
        }
        if (changed)
            changed();
    });
}

// Looked at again: a change counted and said.
void clip_look()
{
    std::string now = offered();
    if (now == g_clip_seen)
        return;
    g_clip_seen.swap(now);
    ++g_clip_serial;
    clip_said();
}

} // namespace

namespace {

// Looked at only while a window of Filo's has the keyboard: Paste is nobody's
// to press otherwise, and on X11 each look is a question put to the program
// that owns the clipboard, waited for on this thread. (clip_serial() looks by
// itself whenever it is asked.) With no such window the next look is further
// off: a Filo left behind other programs woke up every 700 ms for nothing.
// (Behind other programs it is looked for again only twice a minute: the
// window that takes the keyboard says so itself -- clip_wake() -- and this is
// only for a say that never came.)
void clip_tick()
{
    const bool ours = dil::windows::app_active();
    if (ours)
        clip_look();
    g_clip_watch.cancel();
    g_clip_watch = dil::after(ours ? 700 : 30000, [] { clip_tick(); });
}

bool g_clip_on = false;   // clip_watch() has begun it

} // namespace

void clip_wake()
{
    if (g_clip_on)
        clip_tick();
}

// (bridge_os.h's listen_clipboard(): from here on the clipboard is watched.)
void clip_watch()
{
    g_clip_seen = offered();
    g_clip_on   = true;
    clip_tick();
}

bool clip_set(const std::vector<PathStr>& paths, bool cut)
{
    lx::Display* d = lx::current_display();
    if (!d || paths.empty())
        return false;
    std::string uris, gnome = cut ? "cut" : "copy", plain;
    for (const PathStr& p : paths) {
        const std::string u = uri_of(p);
        uris += u + "\r\n";
        gnome += "\n" + u;
        plain += (plain.empty() ? "" : "\n") + p;
    }
    std::vector<std::pair<std::string, std::string>> items = { { kUris, uris }, { kGnome, gnome } };
    if (cut)
        items.push_back({ kKde, "1" });
    items.push_back({ "text/plain;charset=utf-8", plain });
    items.push_back({ "UTF8_STRING", plain });
    // (A kind of its own each time, so that two puts never offer the same kinds:
    // that is all there is to tell one clipboard from the next by.)
    items.push_back({ "application/x-filo-" + std::to_string(os::pid()) + "-" + std::to_string(++g_clip_puts), "1" });
    d->clipboard_put(items);
    clip_look();
    return true;
}

bool clip_get(std::vector<PathStr>& paths, bool& cut)
{
    paths.clear();
    cut            = false;
    lx::Display* d = lx::current_display();
    if (!d)
        return false;
    const std::vector<std::string> types = d->clipboard_types();
    std::string                    body;
    if (has(types, kGnome) && d->clipboard_read(kGnome, body)) {
        const std::vector<std::string> lines = lines_of(body);
        cut = !lines.empty() && lines[0] == "cut";
        for (size_t i = 1; i < lines.size(); ++i) {
            const PathStr p = path_of_uri(lines[i]);
            if (!p.empty())
                paths.push_back(p);
        }
        if (!paths.empty())
            return true;
    }
    body.clear();
    if (!has(types, kUris) || !d->clipboard_read(kUris, body))
        return false;
    for (const std::string& line : lines_of(body)) {
        const PathStr p = line[0] == '#' ? PathStr() : path_of_uri(line);
        if (!p.empty())
            paths.push_back(p);
    }
    std::string mark;
    cut = has(types, kKde) && d->clipboard_read(kKde, mark) && !mark.empty() && mark[0] == '1';
    return !paths.empty();
}

bool clip_has_files()
{
    lx::Display* d = lx::current_display();
    if (!d)
        return false;
    const std::vector<std::string> types = d->clipboard_types();
    return has(types, kUris) || has(types, kGnome) || devclip::on_clipboard();   // (a phone's items: Filo's own)
}

// (Nothing takes a clipboard away here: an empty text is put in the files' place.)
void clip_clear()
{
    if (lx::Display* d = lx::current_display()) {
        d->set_clipboard_text(std::string());
        clip_look();
    }
}

uint32_t clip_serial()
{
    clip_look();
    return g_clip_serial;
}

void  set_clip_window(void*) {}
void* clip_window() { return nullptr; }

} // namespace ops
} // namespace fx

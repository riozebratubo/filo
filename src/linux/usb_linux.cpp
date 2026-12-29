// A phone's or camera's USB interface on Linux (src/posix/usb_pipe.h), by the
// kernel's own doors and no library: what is plugged in is read from sysfs
// (/sys/bus/usb/devices: every descriptor, no device opened for it), the
// device is spoken to through usbfs (/dev/bus/usb/BBB/DDD: the interface
// claimed, each transfer one ioctl), and a device coming or going is heard on
// the kernel's uevent socket.
//
// Opening the device node is the desktop's to allow: udev gives a phone to the
// user at the screen (the "uaccess" tag systemd and libmtp's rules put on MTP
// and PTP devices). The one claim to the interface is usually the desktop's
// already -- GNOME mounts every phone as it is plugged in (gvfs), KDE when its
// folder is opened (kio) -- so who holds the device is said, and either can
// be asked to let go once the user has said yes to that: gvfs's mount by
// `gio mount -u` (what "Eject" in the file manager does), KDE's helper by
// being asked to end (let_go_kio()).
#include "src/posix/usb_pipe.h"
#include "src/work.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include <dirent.h>
#include <signal.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <unistd.h>
#include <linux/netlink.h>
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>

extern char** environ;

namespace fx {
namespace mtp {
namespace usb {

namespace {

const char* const kSys = "/sys/bus/usb/devices";

// A small file of sysfs, without the line's end. "" when there is none.
std::string sys_text(const std::string& path)
{
    std::string out;
    const int   fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return out;
    char    buf[256];
    ssize_t n;
    while ((n = ::read(fd, buf, sizeof buf)) > 0)
        out.append(buf, (size_t)n);
    ::close(fd);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '))
        out.pop_back();
    return out;
}

unsigned sys_hex(const std::string& path) { return (unsigned)strtoul(sys_text(path).c_str(), nullptr, 16); }

std::vector<std::string> names_in(const std::string& dir)
{
    std::vector<std::string> out;
    DIR*                     d = ::opendir(dir.c_str());
    if (!d)
        return out;
    while (dirent* e = ::readdir(d))
        if (e->d_name[0] != '.')
            out.push_back(e->d_name);
    ::closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

// A device with an MTP or PTP interface: where it is, and the interface's pipes.
struct Spot
{
    Found       found;
    std::string node;              // /dev/bus/usb/BBB/DDD
    int         interface = 0;
    unsigned    in = 0, out = 0, irq = 0;   // endpoint addresses
    uint32_t    pin = 512, pout = 512, pirq = 64;
};

bool scan(std::vector<Spot>& out)
{
    out.clear();
    DIR* d = ::opendir(kSys);
    if (!d)
        return false;
    ::closedir(d);
    for (const std::string& name : names_in(kSys)) {
        // "1-2", "1-2.3": a device. ("usb1": a root hub; "1-2:1.0": an interface.)
        if (name.compare(0, 3, "usb") == 0 || name.find(':') != std::string::npos)
            continue;
        const std::string dev = std::string(kSys) + "/" + name;
        const int         bus = atoi(sys_text(dev + "/busnum").c_str()), num = atoi(sys_text(dev + "/devnum").c_str());
        if (bus <= 0 || num <= 0)
            continue;
        for (const std::string& part : names_in(dev)) {
            if (part.compare(0, name.size() + 1, name + ":") != 0)
                continue;
            const std::string  itf   = dev + "/" + part;
            const std::string  label = sys_text(itf + "/interface");
            const bool         still = sys_hex(itf + "/bInterfaceClass") == 6 && sys_hex(itf + "/bInterfaceSubClass") == 1 &&
                                       sys_hex(itf + "/bInterfaceProtocol") == 1;
            const bool         named = label.find("MTP") != std::string::npos || label.find("mtp") != std::string::npos;
            if (!still && !named)
                continue;
            Spot s;
            for (const std::string& ep : names_in(itf)) {
                if (ep.compare(0, 3, "ep_") != 0)
                    continue;
                const std::string  e     = itf + "/" + ep;
                const unsigned     addr  = sys_hex(e + "/bEndpointAddress");
                const unsigned     kind  = sys_hex(e + "/bmAttributes") & 3;
                const uint32_t     packet = sys_hex(e + "/wMaxPacketSize") & 0x7FF;
                if (kind == 2 && (addr & 0x80) && !s.in)
                    s.in = addr, s.pin = packet ? packet : 512;
                else if (kind == 2 && !(addr & 0x80) && !s.out)
                    s.out = addr, s.pout = packet ? packet : 512;
                else if (kind == 3 && (addr & 0x80) && !s.irq)
                    s.irq = addr, s.pirq = packet ? packet : 64;
            }
            if (!s.in || !s.out)
                continue;   // (not the interface it says it is)
            char buf[64];
            snprintf(buf, sizeof buf, "/dev/bus/usb/%03d/%03d", bus, num);
            s.node = buf;
            snprintf(buf, sizeof buf, "usb:%03d/%03d", bus, num);
            s.found.id           = buf;
            s.found.manufacturer = sys_text(dev + "/manufacturer");
            s.found.product      = sys_text(dev + "/product");
            s.found.serial       = sys_text(dev + "/serial");
            s.found.vendor       = (uint16_t)sys_hex(dev + "/idVendor");
            s.found.model        = (uint16_t)sys_hex(dev + "/idProduct");
            s.found.still_image  = still;
            s.found.named_mtp    = named;
            s.interface          = (int)sys_hex(itf + "/bInterfaceNumber");
            out.push_back(s);
            break;   // one interface a device
        }
    }
    return true;
}

// ---- the desktop's own phone mount, asked to let go ------------------------------------

// A program run and what it printed. False when it could not be started.
bool run(const std::vector<std::string>& args, std::string* printed)
{
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC) != 0)
        return false;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    std::vector<char*> argv;
    for (const std::string& a : args)
        argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t     pid = 0;
    const int rc  = ::posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    ::close(fds[1]);
    if (rc != 0) {
        ::close(fds[0]);
        return false;
    }
    // (Ten seconds at most: a mount that does not answer is not waited for.)
    std::string out;
    char        buf[4096];
    for (int waited = 0; waited < 10000;) {
        pollfd p = { fds[0], POLLIN, 0 };
        const int ready = ::poll(&p, 1, 250);
        if (ready < 0 && errno != EINTR)
            break;
        if (ready <= 0) {
            waited += 250;
            continue;
        }
        const ssize_t n = ::read(fds[0], buf, sizeof buf);
        if (n <= 0)
            break;
        out.append(buf, (size_t)n);
    }
    ::close(fds[0]);
    int status = 0;
    for (int i = 0; i < 40 && ::waitpid(pid, &status, WNOHANG) == 0; ++i)
        ::usleep(50 * 1000);
    if (printed)
        *printed = out;
    return true;
}

// gvfs's mount of the device at `node` unmounted: what "Eject" does. Its
// address is read from gvfs's own list (the volume that names the node), so
// nothing is guessed of how a release of gvfs writes one.
void let_go(const std::string& node)
{
    std::string listed;
    if (!run({ "gio", "mount", "-li" }, &listed))
        return;
    const std::string mark = "unix-device: '" + node + "'";
    std::string       uri;
    bool              ours = false;
    for (size_t at = 0; at < listed.size();) {
        size_t end = listed.find('\n', at);
        if (end == std::string::npos)
            end = listed.size();
        std::string line = listed.substr(at, end - at);
        at               = end + 1;
        const size_t first = line.find_first_not_of(" \t");
        line               = first == std::string::npos ? std::string() : line.substr(first);
        if (line.compare(0, 7, "Volume(") == 0 || line.compare(0, 6, "Drive(") == 0)
            ours = false;
        else if (line.find(mark) != std::string::npos)
            ours = true;
        else if (ours && line.compare(0, 16, "activation_root=") == 0) {
            uri = line.substr(16);
            break;
        }
    }
    if (!uri.empty())
        run({ "gio", "mount", "-u", uri }, nullptr);
}

// KDE's phone folder is kept by the session's I/O helper (kiod6, kiod5 before
// Plasma 6: kio-extras' "kmtpd" module opens every phone once the folder is
// looked at, and has no call that lets one go). The helper itself is asked to
// end -- what `kquitapp6 kiod6` does: its application's quit, over the
// session's bus -- which closes the device; the desktop starts it again by
// itself when a program next needs it. By the first of the tools that is
// installed (no bus library is linked).
bool is_kio(const std::string& who) { return who == "kiod6" || who == "kiod5"; }

void let_go_kio(const std::string& who)
{
    const std::string service = "org.kde." + who;
    if (run({ "kquitapp" + who.substr(4), who }, nullptr))
        return;
    if (run({ "busctl", "--user", "call", service, "/MainApplication", "org.qtproject.Qt.QCoreApplication", "quit" }, nullptr))
        return;
    if (run({ "dbus-send", "--session", "--type=method_call", "--dest=" + service, "/MainApplication",
              "org.qtproject.Qt.QCoreApplication.quit" }, nullptr))
        return;
    run({ "gdbus", "call", "--session", "--dest", service, "--object-path", "/MainApplication", "--method",
          "org.qtproject.Qt.QCoreApplication.quit" }, nullptr);
}

// The program that has the device open (another one of this user's), "" unknown;
// `pid`, when asked for, its process.
std::string holder_scan(const std::string& node, pid_t* pid);

// (A device left with the program that holds it is tried again every few
// seconds -- src/posix/mtp_usb.cpp -- and each try asked who holds it: every
// process's open files gone through, again and again. Who it is, is kept for
// half a minute; asked with `pid`, to end that process, it is looked for anew.)
std::string holder_of(const std::string& node, pid_t* pid = nullptr)
{
    static std::mutex  m;
    static std::string kept_node, kept_who;
    static uint64_t    kept_at = 0;
    const uint64_t     now     = os::ticks_ms();
    if (!pid) {
        std::lock_guard<std::mutex> g(m);
        if (kept_node == node && now - kept_at < 30000)
            return kept_who;
    }
    const std::string who = holder_scan(node, pid);
    std::lock_guard<std::mutex> g(m);
    // (Nobody found is not kept: the desktop may be a moment from opening it.)
    kept_node = who.empty() ? std::string() : node;
    kept_who  = who;
    kept_at   = now;
    return who;
}

std::string holder_scan(const std::string& node, pid_t* pid)
{
    const pid_t self = ::getpid();
    for (const std::string& name : names_in("/proc")) {
        if (name[0] < '0' || name[0] > '9' || atoi(name.c_str()) == (int)self)
            continue;
        const std::string fds = "/proc/" + name + "/fd";
        for (const std::string& fd : names_in(fds)) {
            char          to[256];
            const ssize_t n = ::readlink((fds + "/" + fd).c_str(), to, sizeof to - 1);
            if (n > 0 && std::string(to, (size_t)n) == node) {
                if (pid)
                    *pid = (pid_t)atoi(name.c_str());
                return sys_text("/proc/" + name + "/comm");
            }
        }
    }
    return std::string();
}

// gvfs keeps each phone by a process of its own ("gvfsd-mtp", "gvfsd-gphoto2":
// one a mount). Unmounting it -- `gio mount -u`, the file manager's Eject --
// ends with a reset of the device (libmtp's way of closing one), and a phone
// answers a reset by coming back as what it is set to be when plugged in:
// most as "charging only", with no files to hand over, and the others as a
// phone the desktop mounts again before Filo has it. So that process is ended
// instead: the kernel closes the device with it, nothing is reset, the
// desktop's phone folder goes, and Filo claims the device. (Seen with a
// Xiaomi on GNOME 50, 2026-12-28.)
bool is_gvfs_mount(const std::string& who) { return who.compare(0, 6, "gvfsd-") == 0; }

void let_go_gvfs(pid_t pid)
{
    if (pid > 1)
        ::kill(pid, SIGTERM);
}

// ---- a device taken ------------------------------------------------------------------

int result_of(int error)
{
    return error == ETIMEDOUT ? kTimeout : error == EPIPE ? kStall : error == ENODEV || error == ESHUTDOWN ? kGone : kError;
}

class UsbfsPipe final : public Pipe
{
public:
    UsbfsPipe(int fd, const Spot& s) : fd_(fd), s_(s) {}
    ~UsbfsPipe() override
    {
        unsigned n = (unsigned)s_.interface;
        ::ioctl(fd_, USBDEVFS_RELEASEINTERFACE, &n);
        ::close(fd_);
    }

    int out(const uint8_t* p, uint32_t n, int ms) override
    {
        if (!n)
            return bulk(s_.out, nullptr, 0, ms);   // an empty packet
        uint32_t done = 0;
        while (done < n) {
            const uint32_t k  = std::min(n - done, most_.load());
            const int      rc = bulk(s_.out, const_cast<uint8_t*>(p) + done, k, ms);
            if (rc == kShrink)
                continue;
            if (rc < 0)
                return rc;
            done += (uint32_t)rc;
            if ((uint32_t)rc < k)
                break;
        }
        return (int)done;
    }

    int in(uint8_t* to, uint32_t n, int ms) override
    {
        uint32_t got = 0;
        while (got < n) {
            const uint32_t k  = std::min(n - got, most_.load());
            const int      rc = bulk(s_.in, to + got, k, ms);
            if (rc == kShrink)
                continue;
            if (rc < 0)
                return got ? (int)got : rc;
            got += (uint32_t)rc;
            if ((uint32_t)rc < k)
                break;   // the device's transfer ended
        }
        return (int)got;
    }

    int event(uint8_t* to, uint32_t n, int ms) override
    {
        if (!s_.irq || n < s_.pirq) {
            ::usleep((useconds_t)ms * 1000);
            return kTimeout;
        }
        const int rc = bulk(s_.irq, to, n / s_.pirq * s_.pirq, ms);
        return rc == kShrink ? kError : rc;
    }

    int control(uint8_t type, uint8_t request, uint16_t value, uint8_t* data, uint16_t n, int ms) override
    {
        usbdevfs_ctrltransfer c{};
        c.bRequestType = type;
        c.bRequest     = request;
        c.wValue       = value;
        c.wIndex       = (uint16_t)s_.interface;
        c.wLength      = n;
        c.timeout      = (uint32_t)(ms > 0 ? ms : 1);
        c.data         = data;
        const int rc = ::ioctl(fd_, USBDEVFS_CONTROL, &c);
        return rc >= 0 ? rc : result_of(errno);
    }

    void clear_in() override
    {
        unsigned ep = s_.in;
        ::ioctl(fd_, USBDEVFS_CLEAR_HALT, &ep);
    }
    void clear_out() override
    {
        unsigned ep = s_.out;
        ::ioctl(fd_, USBDEVFS_CLEAR_HALT, &ep);
    }

    uint32_t packet_in() const override { return s_.pin; }
    uint32_t packet_out() const override { return s_.pout; }
    uint32_t most() const override { return most_.load(); }
    // (A read of one packet given up has taken nothing: asked again often,
    // so the engine's word that the device left is heard soon.)
    int patience() const override { return 5000; }

private:
    enum : int { kShrink = -100 };

    // One transfer: the bytes moved, a usb_pipe.h error, or kShrink -- the
    // kernel had no room for one this long (it copies each through a buffer
    // of its own), and most_ is now half of what it was.
    int bulk(unsigned ep, uint8_t* p, uint32_t n, int ms)
    {
        for (;;) {
            usbdevfs_bulktransfer b{};
            b.ep      = ep;
            b.len     = n;
            b.timeout = (unsigned)(ms > 0 ? ms : 1);
            b.data    = p;
            const int rc = ::ioctl(fd_, USBDEVFS_BULK, &b);
            if (rc >= 0)
                return rc;
            if (errno == EINTR)
                continue;
            if (errno == ENOMEM && n > 16384) {
                most_ = std::max<uint32_t>(16384, std::min(most_.load(), n) / 2 / 1024 * 1024);
                return kShrink;
            }
            return result_of(errno);
        }
    }

    int                   fd_;
    Spot                  s_;
    // The most one transfer asks the kernel for; whole packets of either size.
    std::atomic<uint32_t> most_{ 256u << 10 };
};

bool claim(int fd, int interface)
{
    unsigned n = (unsigned)interface;
    return ::ioctl(fd, USBDEVFS_CLAIMINTERFACE, &n) == 0;
}

} // namespace

bool list(std::vector<Found>& out)
{
    out.clear();
    std::vector<Spot> spots;
    if (!scan(spots))
        return false;
    for (const Spot& s : spots)
        out.push_back(s.found);
    return true;
}

Pipe* open(const PathStr& id, bool ask, Why& why, PathStr& said, bool& can_ask)
{
    why = Why::Gone;
    said.clear();
    can_ask = false;
    std::vector<Spot> spots;
    scan(spots);
    const Spot* spot = nullptr;
    for (const Spot& s : spots)
        if (s.found.id == id)
            spot = &s;
    if (!spot)
        return nullptr;
    const int fd = ::open(spot->node.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        if (errno == EACCES || errno == EPERM) {
            why  = Why::Denied;
            said = "Linux does not let this user open the device (" + spot->node +
                   "): no udev rule gives phones and cameras to the user at the screen";
        } else
            why = errno == ENOENT || errno == ENODEV ? Why::Gone : Why::Failed;
        return nullptr;
    }
    bool mine = claim(fd, spot->interface);
    if (!mine && errno == EBUSY) {
        // A driver of the kernel's own on it: taken off. Another program
        // (usbfs, as Filo): the desktop's mount is asked to let go.
        usbdevfs_getdriver has{};
        has.interface = (unsigned)spot->interface;
        if (::ioctl(fd, USBDEVFS_GETDRIVER, &has) == 0 && strcmp(has.driver, "usbfs") != 0) {
            usbdevfs_ioctl off{};
            off.ifno       = spot->interface;
            off.ioctl_code = USBDEVFS_DISCONNECT;
            ::ioctl(fd, USBDEVFS_IOCTL, &off);
            mine = claim(fd, spot->interface);
        } else if (ask) {
            pid_t             pid = 0;
            const std::string who = holder_of(spot->node, &pid);
            if (is_kio(who))
                let_go_kio(who);
            else if (is_gvfs_mount(who))
                let_go_gvfs(pid);
            else
                let_go(spot->node);
            for (int i = 0; i < 30 && !(mine = claim(fd, spot->interface)) && errno == EBUSY; ++i)
                ::usleep(100 * 1000);
        }
    }
    if (!mine) {
        const int error = errno;
        if (error == EBUSY) {
            const std::string who = holder_of(spot->node);
            why     = Why::Held;
            // (gvfs's mount: its process is ended; KDE's helper is asked to end.)
            can_ask = who.compare(0, 5, "gvfsd") == 0 || is_kio(who);
            said = (who.empty() ? std::string("Another program") : "Another program (" + who + ")") +
                   " is using this device. Eject it there, or close that program: Filo takes the device then";
        } else
            why = error == ENODEV ? Why::Gone : Why::Failed;
        ::close(fd);
        return nullptr;
    }
    why = Why::None;
    return new UsbfsPipe(fd, *spot);
}

void watch(std::function<void()> changed)
{
    work::run("usb_linux: watch", [changed = std::move(changed)] {
        // The kernel's own notices (what udev listens to; any user may).
        const int s = ::socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
        sockaddr_nl a{};
        a.nl_family = AF_NETLINK;
        a.nl_groups = 1;
        if (s >= 0 && ::bind(s, (sockaddr*)&a, sizeof a) == 0) {
            static const char kUsb[] = "SUBSYSTEM=usb";   // (with its zero: not "usbmisc")
            char              buf[8192];
            for (;;) {
                const ssize_t n = ::recv(s, buf, sizeof buf, 0);
                if (n < 0 && errno != EINTR && errno != ENOBUFS)
                    break;
                if (n <= 0 || !::memmem(buf, (size_t)n, kUsb, sizeof kUsb))
                    continue;
                // A moment later, once for all a device says as it comes --
                // and after udev has given its node to the user.
                ::usleep(1000 * 1000);
                while (::recv(s, buf, sizeof buf, MSG_DONTWAIT) > 0) {
                }
                changed();
            }
        }
        if (s >= 0)
            ::close(s);
        // No such socket here (a sandbox): the list is looked at now and then.
        std::string was;
        for (;;) {
            ::usleep(3000 * 1000);
            std::vector<Spot> spots;
            scan(spots);
            std::string now;
            for (const Spot& sp : spots)
                now += sp.found.id + ";";
            if (now != was) {
                was = now;
                changed();
            }
        }
    });
}

} // namespace usb
} // namespace mtp
} // namespace fx

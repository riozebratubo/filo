// Which disk a path is on (src/disks.h), and what kind it is (src/sizes.h
// drive_kind), on Linux and macOS: a volume is known by the device number its
// items carry.
#include "src/disks.h"
#include "src/sizes.h"

#include "src/posix/os_posix.h"

#include <mutex>
#include <unordered_map>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/sysmacros.h>
#include <sys/vfs.h>
#endif
#ifdef __APPLE__
#include "src/mac/mac.h"
#endif

namespace fx {

namespace {

// `path`'s own device, or that of the nearest folder above it that is there
// (a destination not made yet is on its parent's volume).
bool device_of(const PathStr& path, dev_t& dev)
{
    PathStr at = path;
    for (;;) {
        struct stat st;
        if (::stat(at.c_str(), &st) == 0) {
            dev = st.st_dev;
            return true;
        }
        while (at.size() > 1 && at.back() == '/')
            at.pop_back();
        const size_t cut = at.find_last_of('/');
        if (cut == PathStr::npos || at.size() <= 1)
            return false;
        at.erase(cut == 0 ? 1 : cut);
    }
}

} // namespace

namespace disks {

std::vector<PathStr> keys_of(const PathStr& path)
{
    dev_t dev = 0;
    if (!device_of(path, dev))
        return {};
#ifdef __APPLE__
    // The whole disk: every volume of one container is on the same one, each
    // with a device number of its own.
    const std::string key = mac::disk_facts(path).key;
    if (!key.empty())
        return { key };
#endif
    return { "dev:" + std::to_string((unsigned long long)dev) };
}

void forget_all()
{
#ifdef __APPLE__
    mac::volumes_changed();
#endif
}

bool same_volume(const PathStr& a, const PathStr& b)
{
    dev_t da = 0, db = 0;
    return device_of(a, da) && device_of(b, db) && da == db;
}

} // namespace disks

namespace sizes {

namespace {

std::mutex                              g_kinds_m;
std::unordered_map<unsigned long long, int> g_kinds;

#ifdef __linux__
bool read_small(const std::string& path, std::string& out)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char          buf[64];
    const ssize_t n = ::read(fd, buf, sizeof buf);
    ::close(fd);
    if (n <= 0)
        return false;
    out.assign(buf, (size_t)n);
    return true;
}

int kind_of_device(const PathStr& dir, dev_t dev)
{
    struct statfs fs;
    if (::statfs(dir.c_str(), &fs) == 0) {
        switch ((unsigned long)fs.f_type) {
        case 0x6969:       // NFS
        case 0xFF534D42:   // CIFS
        case 0xFE534D42:   // SMB2
        case 0x517B:       // SMB
        case 0x65735546:   // FUSE (sshfs, the desktop's own mounts)
        case 0x01021997:   // 9p
            return 3;
        case 0x01021994:   // tmpfs
        case 0x858458F6:   // ramfs
            return 1;
        default: break;
        }
    }
    // The block device's own word; a partition's is its whole disk's.
    const std::string base = "/sys/dev/block/" + std::to_string(major(dev)) + ":" + std::to_string(minor(dev));
    std::string       text;
    if (read_small(base + "/queue/rotational", text) || read_small(base + "/../queue/rotational", text))
        return text[0] == '0' ? 1 : 2;
    return 0;
}
#endif

} // namespace

int drive_kind(const PathStr& dir)
{
    dev_t dev = 0;
    if (!device_of(dir, dev))
        return 0;
    const unsigned long long key = (unsigned long long)dev;
    {
        std::lock_guard<std::mutex> g(g_kinds_m);
        const auto it = g_kinds.find(key);
        if (it != g_kinds.end())
            return it->second;
    }
#ifdef __linux__
    const int kind = kind_of_device(dir, dev);
#elif defined(__APPLE__)
    const int kind = mac::disk_facts(dir).kind;
#else
    const int kind = 0;
#endif
    std::lock_guard<std::mutex> g(g_kinds_m);
    g_kinds[key] = kind;
    return kind;
}

void drives_changed()
{
    std::lock_guard<std::mutex> g(g_kinds_m);
    g_kinds.clear();
}

} // namespace sizes

} // namespace fx

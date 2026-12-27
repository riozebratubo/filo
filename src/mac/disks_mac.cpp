// The volumes there are on macOS and the disks under them (src/mac/mac.h):
// what src/posix/disks_posix.cpp, the copy engine and the places ask. A
// volume is asked of the kernel (getfsstat), its disk of Disk Arbitration and
// the I/O registry -- once a volume, kept until volumes come or go.
#include "src/mac/mac.h"

#include <CoreFoundation/CoreFoundation.h>
#include <DiskArbitration/DiskArbitration.h>
#include <IOKit/IOBSD.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>

#include <sys/attr.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>
#include <mutex>
#include <unordered_map>

namespace fx {
namespace mac {

std::vector<Volume> volumes()
{
    std::vector<Volume> out;
    int                 n = ::getfsstat(nullptr, 0, MNT_NOWAIT);
    if (n <= 0)
        return out;
    std::vector<struct statfs> all((size_t)n + 8);
    n = ::getfsstat(all.data(), (int)(all.size() * sizeof(struct statfs)), MNT_NOWAIT);
    for (int i = 0; i < n; ++i) {
        const struct statfs& fs = all[(size_t)i];
        Volume               v;
        v.at       = fs.f_mntonname;
        v.type     = fs.f_fstypename;
        v.from     = fs.f_mntfromname;
        v.local    = (fs.f_flags & MNT_LOCAL) != 0;
        v.browse   = (fs.f_flags & MNT_DONTBROWSE) == 0;
        v.readonly = (fs.f_flags & MNT_RDONLY) != 0;
        out.push_back(std::move(v));
    }
    return out;
}

namespace {

std::mutex                                       g_m;
std::unordered_map<unsigned long long, DiskFacts> g_facts;   // by the volume's device number

std::string text_of(CFStringRef s)
{
    if (!s)
        return std::string();
    char buf[1024];
    return CFStringGetCString(s, buf, sizeof buf, kCFStringEncodingUTF8) ? std::string(buf) : std::string();
}

// "//user@server/share" (or "server:/export"): the server.
std::string server_of(const char* from)
{
    std::string s = from;
    if (s.compare(0, 2, "//") == 0) {
        s.erase(0, 2);
        const size_t end = s.find('/');
        if (end != std::string::npos)
            s.erase(end);
        const size_t at = s.rfind('@');
        if (at != std::string::npos)
            s.erase(0, at + 1);
        return s;
    }
    const size_t colon = s.find(":/");
    return colon == std::string::npos ? std::string() : s.substr(0, colon);
}

// The volume's own name, as the Finder shows it.
std::string name_of(const char* mount)
{
    struct
    {
        uint32_t        length;
        attrreference_t ref;
        char            text[768];
    } __attribute__((aligned(4), packed)) buf;
    struct attrlist want{};
    want.bitmapcount = ATTR_BIT_MAP_COUNT;
    want.volattr     = ATTR_VOL_INFO | ATTR_VOL_NAME;
    if (::getattrlist(mount, &want, &buf, sizeof buf, 0) != 0 || buf.ref.attr_length <= 1)
        return std::string();
    const char* at = (const char*)&buf.ref + buf.ref.attr_dataoffset;
    if (at < (const char*)&buf || at + buf.ref.attr_length > (const char*)&buf + sizeof buf)
        return std::string();
    return std::string(at, buf.ref.attr_length - 1);
}

// What is under the device `bsd` ("disk3s1"): its whole disk, whether that is
// solid state, and whether it is taken out or outside the computer.
void ask_disk(const char* bsd, DiskFacts& out)
{
    DASessionRef session = DASessionCreate(kCFAllocatorDefault);
    if (!session)
        return;
    if (DADiskRef disk = DADiskCreateFromBSDName(kCFAllocatorDefault, session, bsd)) {
        if (CFDictionaryRef d = DADiskCopyDescription(disk)) {
            auto flag = [&](CFStringRef key, bool& set, bool& value) {
                const void* v = CFDictionaryGetValue(d, key);
                if (v && CFGetTypeID(v) == CFBooleanGetTypeID()) {
                    set   = true;
                    value = CFBooleanGetValue((CFBooleanRef)v);
                }
            };
            bool had = false, removable = false, ejectable = false, internal = true;
            flag(kDADiskDescriptionMediaRemovableKey, had, removable);
            flag(kDADiskDescriptionMediaEjectableKey, had, ejectable);
            flag(kDADiskDescriptionDeviceInternalKey, had, internal);
            out.removable = removable || ejectable || !internal;
            CFRelease(d);
        }
        if (DADiskRef whole = DADiskCopyWholeDisk(disk)) {
            if (const char* name = DADiskGetBSDName(whole))
                out.key = std::string("disk:") + name;
            CFRelease(whole);
        }
        // Solid state or turning: said by the storage driver, somewhere above
        // the volume in the registry (through a container and its physical
        // store, for APFS).
        const io_service_t media = DADiskCopyIOMedia(disk);
        if (media) {
            const CFTypeRef traits = IORegistryEntrySearchCFProperty(media, kIOServicePlane, CFSTR(kIOPropertyDeviceCharacteristicsKey),
                                                                     kCFAllocatorDefault,
                                                                     kIORegistryIterateRecursively | kIORegistryIterateParents);
            if (traits) {
                if (CFGetTypeID(traits) == CFDictionaryGetTypeID()) {
                    const void* medium = CFDictionaryGetValue((CFDictionaryRef)traits, CFSTR(kIOPropertyMediumTypeKey));
                    if (medium && CFGetTypeID(medium) == CFStringGetTypeID()) {
                        const std::string m = text_of((CFStringRef)medium);
                        out.kind            = m == kIOPropertyMediumTypeSolidStateKey ? 1 : m == kIOPropertyMediumTypeRotationalKey ? 2 : 0;
                    }
                }
                CFRelease(traits);
            }
            IOObjectRelease(media);
        }
        CFRelease(disk);
    }
    CFRelease(session);
}

// `path`'s own volume, or that of the nearest folder above it that is there.
bool statfs_of(const PathStr& path, struct statfs& fs, struct stat& st)
{
    PathStr at = path;
    for (;;) {
        if (::stat(at.c_str(), &st) == 0 && ::statfs(at.c_str(), &fs) == 0)
            return true;
        while (at.size() > 1 && at.back() == '/')
            at.pop_back();
        const size_t cut = at.find_last_of('/');
        if (cut == PathStr::npos || at.size() <= 1)
            return false;
        at.erase(cut == 0 ? 1 : cut);
    }
}

} // namespace

DiskFacts disk_facts(const PathStr& path)
{
    struct statfs fs;
    struct stat   st;
    if (!statfs_of(path, fs, st))
        return DiskFacts();
    const unsigned long long dev = (unsigned long long)st.st_dev;
    {
        std::lock_guard<std::mutex> g(g_m);
        const auto                  it = g_facts.find(dev);
        if (it != g_facts.end())
            return it->second;
    }
    DiskFacts f;
    f.key  = "dev:" + std::to_string(dev);
    f.name = name_of(fs.f_mntonname);
    if (!(fs.f_flags & MNT_LOCAL)) {
        f.kind = 3;
        const std::string server = server_of(fs.f_mntfromname);
        if (!server.empty())
            f.key = "net:" + server;
    } else if (strncmp(fs.f_mntfromname, "/dev/", 5) == 0)
        ask_disk(fs.f_mntfromname + 5, f);
    std::lock_guard<std::mutex> g(g_m);
    g_facts[dev] = f;
    return f;
}

void volumes_changed()
{
    std::lock_guard<std::mutex> g(g_m);
    g_facts.clear();
}

bool folds_names(const PathStr& path)
{
    const long said = ::pathconf(path.c_str(), _PC_CASE_SENSITIVE);
    return said == 0;   // (-1, not known: taken as telling names apart, the careful answer)
}

} // namespace mac
} // namespace fx

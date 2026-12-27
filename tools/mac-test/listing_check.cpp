// Filo's folder read on macOS (src/posix/listing_posix.cpp, getattrlistbulk)
// against the plain one (readdir + lstat), item for item: names, sizes, dates,
// what each is. tools/mac-test/run.sh builds and runs it.
//
//     listing_check <folder>...      each folder read both ways and compared
#include "src/listing.h"
#include "src/posix/os_posix.h"
#include "src/mac/mac.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

namespace fx {
namespace mac {
// (The real one asks the system's type database, which needs Cocoa: the usual ones here.)
bool package_ext(const char* ext, int len)
{
    const std::string e(ext, (size_t)len);
    return e == ".app" || e == ".bundle" || e == ".framework";
}
} // namespace mac
namespace os {
const Caps& caps()
{
    static const Caps c;
    return c;
}
PathStr known_folder(Folder, Known) { return PathStr(); }
} // namespace os
} // namespace fx

using namespace fx;

struct Plain
{
    uint32_t attrs;
    int64_t  size, mtime, ctime;
};

static int check(const char* dir)
{
    std::map<std::string, Plain> plain;
    DIR* d = ::opendir(dir);
    if (!d) {
        printf("%s: cannot be opened (%s)\n", dir, strerror(errno));
        return 1;
    }
    while (const dirent* e = ::readdir(d)) {
        const char* n = e->d_name;
        if (n[0] == '.' && (!n[1] || (n[1] == '.' && !n[2])))
            continue;
        struct stat st;
        if (::fstatat(dirfd(d), n, &st, AT_SYMLINK_NOFOLLOW) != 0)
            continue;
        bool to_dir = false;
        if (S_ISLNK(st.st_mode)) {
            struct stat t;
            to_dir = ::fstatat(dirfd(d), n, &t, 0) == 0 && S_ISDIR(t.st_mode);
        }
        Plain p;
        p.attrs = os::attrs_of(st.st_mode, n, to_dir, st.st_flags);
        if ((p.attrs & os::kAttrDir) && mac::package_ext(strrchr(n, '.') ? strrchr(n, '.') : "", strrchr(n, '.') ? (int)strlen(strrchr(n, '.')) : 0))
            p.attrs |= os::kAttrPackage;
        p.size  = (p.attrs & os::kAttrDir) ? 0 : (int64_t)st.st_size;
        p.mtime = os::ticks_of(st.st_mtimespec.tv_sec, st.st_mtimespec.tv_nsec);
        p.ctime = st.st_birthtimespec.tv_sec ? os::ticks_of(st.st_birthtimespec.tv_sec, st.st_birthtimespec.tv_nsec) : 0;
        plain[n] = p;
    }
    ::closedir(d);

    Listing           l;
    std::atomic<bool> cancel{ false };
    const auto        t0 = std::chrono::steady_clock::now();
    const bool        ok = enumerate(dir, l, cancel, nullptr, 100);
    const double      ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    int               bad = 0;
    if (!ok)
        printf("%s: enumerate failed, error %u\n", dir, l.error), ++bad;
    size_t seen = 0;
    for (const Entry& e : l.entries) {
        const std::string name(l.names.data() + e.name, e.len);
        const auto        it = plain.find(name);
        if (it == plain.end()) {
            printf("  %s: listed, but not there by readdir\n", name.c_str()), ++bad;
            continue;
        }
        ++seen;
        const Plain& p = it->second;
        if (e.attrs != p.attrs || e.size != p.size || e.mtime != p.mtime || e.ctime != p.ctime) {
            printf("  %s: attrs %x/%x size %lld/%lld mtime %lld/%lld made %lld/%lld\n", name.c_str(), e.attrs, p.attrs,
                   (long long)e.size, (long long)p.size, (long long)e.mtime, (long long)p.mtime, (long long)e.ctime, (long long)p.ctime);
            ++bad;
        }
        const bool is_dir = (e.attrs & os::kAttrDir) != 0;
        const char* dot   = is_dir ? nullptr : strrchr(name.c_str(), '.');
        const int   ext   = dot && dot != name.c_str() ? (int)(dot - name.c_str()) : (int)name.size();
        if (e.ext != ext)
            printf("  %s: extension at %d, should be %d\n", name.c_str(), (int)e.ext, ext), ++bad;
    }
    if (seen != plain.size())
        printf("  %zu of %zu items listed\n", seen, plain.size()), ++bad;
    printf("%s: %zu items (%zu folders, %zu files, %lld bytes), %.2f ms: %s\n", dir, l.entries.size(), (size_t)l.dirs, (size_t)l.files,
           (long long)l.bytes, ms, bad ? "DIFFERENT" : "the same");
    return bad;
}

int main(int argc, char** argv)
{
    int bad = 0;
    for (int i = 1; i < argc; ++i)
        bad += check(argv[i]);
    return bad ? 1 : 0;
}

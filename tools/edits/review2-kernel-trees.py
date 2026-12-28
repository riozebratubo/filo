# Review round 2, item 18 (2026-12-28): the folder sizes' walk and the watch of
# everything under a folder do not go into the kernel's own trees (/proc, /sys,
# /dev...): "/" said 128 TB (a /proc file the size of all memory), and the
# watch spent its folders on them. The edit's record. Run from the filo folder.
import io

def edit(path, pairs):
    s = io.open(path, encoding='utf-8', newline='').read()
    for a, b in pairs:
        a = a.replace('\n', '\r\n')
        b = b.replace('\n', '\r\n')
        assert s.count(a) == 1, (path, s.count(a), a[:70])
        s = s.replace(a, b)
    io.open(path, 'w', encoding='utf-8', newline='').write(s)

edit('src/os.h', [
('''// The same extension or word, case aside on every system (".ZIP" is a zip
''', '''// `dir` is where a file system of the kernel's own is put into the tree --
// /proc, /sys, /dev and their like on Linux: what is in it is no file on any
// disk (one there says it is as large as all memory), so the folder sizes'
// walk and a watch of everything under a folder do not go into it. A folder
// in it shown by itself is read as any other. Never one on Windows or a Mac.
#if defined(__linux__)
bool kernel_tree(const PathStr& dir);
#else
inline bool kernel_tree(const PathStr&) { return false; }
#endif

// The same extension or word, case aside on every system (".ZIP" is a zip
'''),
])

edit('src/sizes.cpp', [
('''            sub.append(e.name, (size_t)e.len);
            int64_t kept_bytes = 0;
''', '''            sub.append(e.name, (size_t)e.len);
            if (os::kernel_tree(sub))
                return;   // (/proc, /sys: nothing on a disk)
            int64_t kept_bytes = 0;
'''),
])

edit('src/linux/watch_linux.cpp', [
('''            if (found.empty() || job.w->gone)
                continue;
''', '''            // (Not into the kernel's own trees -- /proc, /sys: tens of thousands
            // of folders that are no files, and nothing the sizes count.)
            {
                const PathStr in = job.abs == "/" ? job.abs : job.abs + "/";
                size_t        kept = 0;
                for (size_t i = 0; i < found.size(); ++i)
                    if (!os::kernel_tree(in + found[i])) {
                        if (kept != i)
                            found[kept] = std::move(found[i]);
                        ++kept;
                    }
                found.resize(kept);
            }
            if (found.empty() || job.w->gone)
                continue;
'''),
])

edit('src/posix/os_posix.cpp', [
('''struct Volumes
{
    std::vector<Volume> list;
    bool                any = false;   // one of them folds
''', '''struct Volumes
{
    std::vector<Volume> list;
    std::unordered_set<PathStr> kernels;   // where the kernel's own file systems are mounted (kernel_tree)
    bool                any = false;   // one of them folds
'''),
('''        one.folds = type == "vfat" || type == "msdos" || type == "exfat" || opts.find(",nocase,") != std::string::npos;
        now.push_back(std::move(one));
    }
    ::fclose(f);
    v.list.swap(now);
}
''', '''        one.folds = type == "vfat" || type == "msdos" || type == "exfat" || opts.find(",nocase,") != std::string::npos;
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
'''),
('''    std::vector<Volume> now;
    char                line[8192];
''', '''    std::vector<Volume>         now;
    std::unordered_set<PathStr> kernels;
    char                        line[8192];
'''),
('''// The volume `path` (absolute) is on finds a name whatever its case.
bool folds_at(const Char* path, size_t n)
{
    if (n == 0 || path[0] != '/')
        return false;
    static std::mutex m;
    static Volumes    v;
    std::lock_guard<std::mutex> lock(m);
    const uint64_t              now = ticks_ms();
    if (!v.read || now - v.read_at > 3000) {
        read_volumes(v);
        v.read    = true;
        v.read_at = now;
        v.any     = false;
        for (const Volume& o : v.list)
            v.any = v.any || o.folds;
    }
''', '''std::mutex g_volumes_m;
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
'''),
('''void name_key(PathStr& s)
{
    if (folds_at(s.data(), s.size()))
        recase_in_place(s, true);
}
''', '''void name_key(PathStr& s)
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
'''),
('''#include <mutex>

#include <dirent.h>
''', '''#include <mutex>
#include <unordered_set>

#include <dirent.h>
'''),
])
print('ok')

// One item's own calls on macOS (src/posix/fileops_posix.cpp), tried directly:
// a copy that says how far it is, stopped and carried on; a file never copied
// onto itself under another spelling of its name; a name taken refused in one
// step; and the same calls through the helper (started as this user:
// FILO_HELPER_VIA=direct, set here). tools/mac-test/run.sh builds and runs it.
//
//     fileops_check <an empty folder> [<a folder on another volume> [<a folder on a volume with under 8 MB free>]]
#include "src/posix/fileops_posix.h"
#include "src/posix/os_posix.h"
#include "src/mac/mac.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace fx {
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

static int g_bad = 0;

static const size_t kBig = 8u << 20;   // the file copied: several of the engine's steps (1 MiB each)

static void expect(bool ok, const char* what)
{
    printf("%s  %s\n", ok ? "ok  " : "BAD ", what);
    if (!ok)
        ++g_bad;
}

static void write_file(const std::string& path, size_t bytes, char fill)
{
    FILE* f = fopen(path.c_str(), "wb");
    std::vector<char> buf(1 << 16, fill);
    for (size_t at = 0; at < bytes; at += buf.size())
        fwrite(buf.data(), 1, std::min(buf.size(), bytes - at), f);
    fclose(f);
}

static std::string read_file(const std::string& path)
{
    std::string out;
    FILE*       f = fopen(path.c_str(), "rb");
    if (!f)
        return out;
    char   buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        out.append(buf, n);
    fclose(f);
    return out;
}

static off_t size_of(const std::string& path)
{
    struct stat st;
    return ::lstat(path.c_str(), &st) == 0 ? st.st_size : -1;
}

static void copies(const std::string& dir, const std::string& to, const char* where)
{
    printf("-- copies, %s\n", where);
    const std::string src = dir + "/big.bin";
    write_file(src, kBig, 'x');
    ::chmod(src.c_str(), 0640);

    int told = 0;
    int e    = pfile::copy_item(src, to + "/big-copy.bin", pfile::kFresh, [&](uint64_t) {
        ++told;
        return pfile::Next::Go;
    });
    expect(e == 0 && size_of(to + "/big-copy.bin") == (off_t)kBig, "a copy, whole");
    printf("      told %d times\n", told);
    struct stat a, b;
    ::stat(src.c_str(), &a);
    ::stat((to + "/big-copy.bin").c_str(), &b);
    expect((b.st_mode & 0777) == 0640 && a.st_mtimespec.tv_sec == b.st_mtimespec.tv_sec, "...with its mode and date");

    e = pfile::copy_item(src, to + "/big-copy.bin", pfile::kFresh, nullptr);
    expect(e == EEXIST, "a name taken refused (fresh)");

    // Stopped part way, the part removed; then stopped with the part kept, and carried on.
    // (A clone is made in one step and told once: cancelled it goes, stopped it stays whole.)
    const bool clone = told == 1;
    if (clone)
        printf("      (made in one step here: a clone)\n");
    e = pfile::copy_item(src, to + "/cancelled.bin", pfile::kFresh, [&](uint64_t done) {
        return done >= (kBig / 4) ? pfile::Next::Cancel : pfile::Next::Go;
    });
    expect(e == ECANCELED && size_of(to + "/cancelled.bin") < 0, "a copy cancelled part way leaves nothing");
    e = pfile::copy_item(src, to + "/kept.bin", pfile::kFresh, [&](uint64_t done) {
        return done >= (kBig / 4) ? pfile::Next::Stop : pfile::Next::Go;
    });
    const off_t part = size_of(to + "/kept.bin");
    expect(e == ECANCELED && part > 0 && (clone ? part == (off_t)kBig : part < (off_t)kBig), "a copy stopped part way keeps what it has");
    printf("      kept: %lld bytes\n", (long long)part);
    uint64_t first = 0;
    e              = pfile::copy_item(src, to + "/kept.bin", pfile::kResume, [&](uint64_t done) {
        if (!first)
            first = done;
        return pfile::Next::Go;
    });
    expect(e == 0 && size_of(to + "/kept.bin") == (off_t)kBig && first == (uint64_t)part, "...and is carried on from there");
    expect(read_file(to + "/kept.bin") == read_file(src), "...to the same bytes");
}

int main(int argc, char** argv)
{
    pfile::serve_if_helper(argc, argv);
    if (argc < 2) {
        fprintf(stderr, "fileops_check <an empty folder> [<a folder on another volume>]\n");
        return 2;
    }
    const std::string dir = argv[1];

    copies(dir, dir, "on one volume");
    if (argc > 2)
        copies(dir, argv[2], "to another volume");

    if (argc > 3) {
        printf("-- a full volume\n");
        // Copies until one does not fit (a few at most).
        int         e = 0;
        std::string to;
        for (int n = 1; n <= 6 && e == 0; ++n) {
            to = std::string(argv[3]) + "/fill-" + std::to_string(n) + ".bin";
            e  = pfile::copy_item(dir + "/big.bin", to, pfile::kFresh, [](uint64_t) { return pfile::Next::Go; });
        }
        expect(e == ENOSPC, "a copy that does not fit ends saying so");
        if (e != ENOSPC)
            printf("      answered %d (%s)\n", e, strerror(e));
        expect(size_of(to) < 0, "...and leaves nothing");
    }

    printf("-- names\n");
    const std::string a = dir + "/name.txt", up = dir + "/NAME.TXT";
    write_file(a, 5, 'a');
    const bool folds = mac::folds_names(dir);
    printf("      this volume %s\n", folds ? "finds a name whatever its case" : "tells names apart by case");
    int e = pfile::copy_item(a, up, 0, nullptr);
    if (folds) {
        expect(e == EINVAL && read_file(a) == "aaaaa", "a file is not copied onto itself under another case (it is whole)");
        e = pfile::copy_item(a, up, pfile::kFresh, nullptr);
        expect(e == EEXIST && read_file(a) == "aaaaa", "...nor as a fresh copy");
        e = pfile::rename_item(a, up, false);
        PathStr said;
        expect(e == 0 && os::spelled_name(a, said) && said == "NAME.TXT", "renamed to another case of its own name");
        expect(os::rename(up, a) && os::spelled_name(up, said) && said == "name.txt", "...and back, by the helper's rename");
    } else
        expect(e == 0 && read_file(up) == "aaaaa", "a copy beside it under another case");
    const std::string other = dir + "/other.txt";
    write_file(other, 3, 'o');
    e = pfile::rename_item(a, other, false);
    expect(e == EEXIST && read_file(other) == "ooo", "a rename onto another item's name refused");
    expect(!os::rename(a, other) && os::last_error() == os::err::exists, "...by the helper's rename too");
    e = pfile::rename_item(a, other, true);
    expect(e == 0 && read_file(other) == "aaaaa", "...and done when asked to replace");
    const std::string hard = dir + "/hard.txt";
    ::link(other.c_str(), hard.c_str());
    e = pfile::copy_item(other, hard, 0, nullptr);
    expect(e == EINVAL && read_file(other) == "aaaaa", "a file is not copied onto a second name of its own");

    printf("-- the helper, as this user\n");
    ::setenv("FILO_HELPER_VIA", "direct", 1);
    pfile::Elevated root;
    PathStr         why;
    if (!root.open(why)) {
        expect(false, "the helper started");
        printf("      %s\n", why.c_str());
    } else {
        expect(true, "the helper started");
        expect(root.make_dir(dir + "/by-helper") == 0, "a folder made");
        expect(root.make_file(dir + "/by-helper/new.txt") == 0, "a file made");
        expect(root.make_file(dir + "/by-helper/new.txt") == EEXIST, "...refused the second time");
        int told = 0;
        e        = root.copy_item(dir + "/big.bin", dir + "/by-helper/big.bin", pfile::kFresh, [&](uint64_t) {
            ++told;
            return pfile::Next::Go;
        });
        expect(e == 0 && size_of(dir + "/by-helper/big.bin") == (off_t)kBig, "a copy");
        expect(root.rename_item(dir + "/by-helper/new.txt", dir + "/by-helper/renamed.txt", false) == 0, "a rename");
        pfile::Meta m;
        m.set_mode = true;
        m.mode     = 0600;
        struct stat st;
        expect(root.set_meta(dir + "/by-helper/renamed.txt", m) == 0 && ::stat((dir + "/by-helper/renamed.txt").c_str(), &st) == 0 &&
                   (st.st_mode & 0777) == 0600,
               "a mode set");
        expect(root.carry_meta(dir, dir + "/by-helper", false) == 0, "a folder's mode and dates carried");
        expect(root.remove_item(dir + "/by-helper/renamed.txt") == 0 && size_of(dir + "/by-helper/renamed.txt") < 0, "an item removed");
        root.close();
        expect(!root.ok(), "the helper ended");
    }
    // The way the real one is started -- the system's script runner, two
    // named pipes -- without the question for a password (so: as this user).
    // A folder with a space and a quote in its name is on the way to the pipes'
    // and the program's paths only where this program is in one.
    printf("-- the helper, through the system's script (no password asked)\n");
    ::setenv("FILO_HELPER_VIA", "script", 1);
    pfile::Elevated scripted;
    if (!scripted.open(why)) {
        expect(false, "the helper started");
        printf("      %s\n", why.c_str());
    } else {
        expect(true, "the helper started");
        expect(scripted.make_dir(dir + "/by-script") == 0 && size_of(dir + "/by-script") >= 0, "a folder made");
        int told = 0;
        e        = scripted.copy_item(dir + "/big.bin", dir + "/by-script/big.bin", pfile::kFresh, [&](uint64_t) {
            ++told;
            return pfile::Next::Go;
        });
        expect(e == 0 && size_of(dir + "/by-script/big.bin") == (off_t)kBig, "a copy");
        scripted.close();
        expect(!scripted.ok(), "the helper ended");
    }
    printf("%s\n", g_bad ? "SOMETHING IS WRONG" : "all as it should be");
    return g_bad ? 1 : 0;
}

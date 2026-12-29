# Review round 5's fixes (2026-12-29), as exact replacements: each must be found
# once. Run from the repository's top: python tools/edits/review5.py
import io
import sys

done = 0


def rep(path, old, new):
    global done
    with io.open(path, encoding='utf-8', newline='') as f:
        text = f.read()
    crlf = '\r\n' in text
    if crlf:
        old = old.replace('\n', '\r\n')
        new = new.replace('\n', '\r\n')
    n = text.count(old)
    if n != 1:
        sys.exit('%s: found %d times, not once:\n%s' % (path, n, old))
    with io.open(path, 'w', encoding='utf-8', newline='') as f:
        f.write(text.replace(old, new))
    done += 1


# ---- 1. a link in an archive made on Unix is extracted as a link ----------------------

H = 'src/os.h'
rep(H, r'''bool        set_mode(const PathStr& path, uint32_t mode);
''', r'''bool        set_mode(const PathStr& path, uint32_t mode);
// ...and a link made at `path` that names `target` (as written: nothing is
// asked of what it names). False where it could not be made, or where there
// are no such links to make (last_error() says).
bool        make_link(const PathStr& target, const PathStr& path);
''')
rep('src/win/os_win.cpp', r'''bool        set_mode(const PathStr&, uint32_t) { return false; }
''', r'''bool        set_mode(const PathStr&, uint32_t) { return false; }
bool        make_link(const PathStr&, const PathStr&)
{
    ::SetLastError(ERROR_NOT_SUPPORTED);
    return false;
}
''')
O = 'src/posix/os_posix.cpp'
rep(O, r'''bool set_mode(const PathStr& path, uint32_t mode) { return ::chmod(path.c_str(), (mode_t)(mode & 07777)) == 0 ? true : fail(); }
''', r'''bool set_mode(const PathStr& path, uint32_t mode) { return ::chmod(path.c_str(), (mode_t)(mode & 07777)) == 0 ? true : fail(); }
bool make_link(const PathStr& target, const PathStr& path) { return ::symlink(target.c_str(), path.c_str()) == 0 ? true : fail(); }
''')

Z = 'src/zip.cpp'
rep(Z, r'''        bool         top  = false;   // a file at the top: in `made` once it is written
    };
''', r'''        bool         top  = false;   // a file at the top: in `made` once it is written
        bool         link = false;   // a link: what the entry holds is the path it names
    };
''')
rep(Z, r'''        if ((st.m_version_made_by >> 8) == 3)   // made on Unix: the mode is in the high half
            t.mode = (st.m_external_attr >> 16) & 07777;
''', r'''        if ((st.m_version_made_by >> 8) == 3) {   // made on Unix: the mode is in the high half
            t.mode = (st.m_external_attr >> 16) & 07777;
            // A link (the kind of item is in the bits above the mode): made as
            // one where the system has them. It came out as a small text file
            // holding the path it names.
            t.link = os::caps().permissions && ((st.m_external_attr >> 16) & 0170000) == 0120000 && st.m_uncomp_size > 0 &&
                     st.m_uncomp_size <= 4096;
        }
''')
rep(Z, r'''    std::vector<uint8_t>  whole(tasks.size(), 0);   // each task's file written to its end
''', r'''    std::vector<uint8_t>  whole(tasks.size(), 0);   // each task's file written to its end
    std::vector<std::string> links(tasks.size());   // each link's target, read by a worker: made at the end
''')
rep(Z, r'''            const Task& t = tasks[k];
            Sink        s;
''', r'''            const Task& t = tasks[k];
            if (t.link) {
                // Only read here: the links are made once every file is
                // written (below), so nothing of this archive is written
                // through one of its own links to somewhere outside the folder.
                std::string to((size_t)t.size, '\0');
                const bool  got = mz_zip_reader_extract_to_mem(&z, t.index, &to[0], to.size(), 0) != 0;
                if (got && to.find('\0') == std::string::npos)
                    links[k] = std::move(to);
                else {
                    std::lock_guard<std::mutex> g(m);
                    if (!give_up(t.path, got ? fx::PathStr(FX_T("a link that names nothing")) : zip_error(z), 0))
                        stop = true;
                }
                done += t.size;
                continue;
            }
            Sink        s;
''')
rep(Z, r'''    if (stop)
        return false;   // `error` says why (give_up)
''', r'''    if (stop)
        return false;   // `error` says why (give_up)
    // The links, now that the files are all there (a name a folder or a file
    // of the archive has taken meanwhile is refused, and said).
    for (size_t k = 0; k < tasks.size(); ++k) {
        if (links[k].empty())
            continue;
        if (os::make_link(widen(links[k]), long_path(tasks[k].path)))
            whole[k] = 1;
        else {
            const uint32_t why = os::last_error();
            if (!give_up(tasks[k].path, os::error_text(why), why))
                return false;
        }
    }
''')

# ---- 2. the shares GNOME's file manager mounted are in the list of volumes ------------

B = 'src/linux/bridge_linux.cpp'
rep(B, r'''#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
''', r'''#include <algorithm>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
''')
rep(B, r'''// A volume mounted or let go: the kernel marks its list of mounts
''', r'''// ---- the desktop's own shares ---------------------------------------------------------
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
''')
rep(B, r'''        char buf[4096];
        for (;;) {
            pollfd p = { fd, POLLPRI | POLLERR, 0 };
            if (::poll(&p, 1, -1) < 0 && errno != EINTR)
                break;
            if (!(p.revents & (POLLPRI | POLLERR)))
                continue;
            os::sleep_ms(300);
            ::lseek(fd, 0, SEEK_SET);
            while (::read(fd, buf, sizeof buf) > 0) {
            }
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
        }
''', r'''        char buf[4096];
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
''')
rep(B, r'''    if (starts(m.at, "/run/user"))
        return m.at.find("/gvfs/") != PathStr::npos;   // a share the desktop mounted
    return true;
''', r'''    // (A share the desktop mounted is no mount of this list: gvfs_read().)
    if (starts(m.at, "/run/user"))
        return false;
    return true;
''')
rep(B, r'''        if (!had)
            out.push_back(m.at);
    }
    return out;
}
''', r'''        if (!had)
            out.push_back(m.at);
    }
    {
        std::lock_guard<std::mutex> g(g_gvfs_m);
        out.insert(out.end(), g_gvfs.begin(), g_gvfs.end());
    }
    return out;
}
''')
rep(B, r'''    // A volume is known by where it is: the desktop mounts one under its own
    // label (/media/<user>/<label>).
    if (root == "/")
        label = "File System";
    else {
        PathStr r = root;
        while (r.size() > 1 && r.back() == '/')
            r.pop_back();
        label = r.substr(r.find_last_of('/') + 1);
    }
    struct statvfs v;
    sized = ::statvfs(root.c_str(), &v) == 0 && v.f_blocks > 0;
''', r'''    label = volume_name(root);
    // (A share the desktop mounted is not asked how full it is: the question
    // goes to its server, and one that does not answer would hold the caller.)
    const PathStr shares = gvfs_dir() + "/";
    struct statvfs v;
    sized = root.compare(0, shares.size(), shares) != 0 && ::statvfs(root.c_str(), &v) == 0 && v.f_blocks > 0;
''')

P = 'src/linux/places_linux.cpp'
rep(P, r'''namespace fx {
namespace places {
''', r'''namespace fx {
namespace bridge {
namespace sys {
PathStr volume_name(const PathStr& root);   // src/linux/bridge_linux.cpp: a root's name for the lists
}
} // namespace bridge
namespace places {
''')
rep(P, r'''        add(v, v == "/" ? PathStr("File System") : leaf(v));
''', r'''        add(v, bridge::sys::volume_name(v));
''')

# ---- 3. a prompt for administrator rights dismissed can be asked for again ------------

F = 'src/posix/fileops_posix.h'
rep(F, r'''    bool ok() const { return pid_ > 0; }
''', r'''    bool ok() const { return pid_ > 0; }
    // open() failed because this system has no such prompt to ask with: asking
    // again would fail the same way. (A prompt that was dismissed, or a
    // password that was wrong, is not that: it can be asked for again.)
    bool never() const { return never_; }
''')
rep(F, r'''    int   to_  = -1, from_ = -1;
''', r'''    int   to_  = -1, from_ = -1;
    bool  never_ = false;
''')
C = 'src/posix/fileops_posix.cpp'
rep(C, r'''bool open_prompted(const char* exe, bool admin, pid_t& pid, int& to, int& from, PathStr& why)
''', r'''bool open_prompted(const char* exe, bool admin, pid_t& pid, int& to, int& from, PathStr& why, bool& never)
''')
rep(C, r'''    if (e != 0) {
        ::close(hold_in);
        ::close(hold_out);
''', r'''    if (e != 0) {
        never = e == ENOENT;   // (no osascript: there is nothing to ask with)
        ::close(hold_in);
        ::close(hold_out);
''')
rep(C, r'''    if (!own_file(exe, sizeof exe)) {
        why = "this program's own file could not be found";
        return false;
    }
''', r'''    if (!own_file(exe, sizeof exe)) {
        why    = "this program's own file could not be found";
        never_ = true;
        return false;
    }
''')
rep(C, r'''        if (!open_prompted(exe, !(via && strcmp(via, "script") == 0), pid, to, from, why))
''', r'''        if (!open_prompted(exe, !(via && strcmp(via, "script") == 0), pid, to, from, why, never_))
''')
rep(C, r'''    if (own_pipe(in) != 0)
        return false;
    if (own_pipe(out) != 0) {
        ::close(in[0]);
        ::close(in[1]);
        return false;
    }
''', r'''    if (own_pipe(in) != 0) {
        why = "the prompt for administrator rights could not be started";
        return false;
    }
    if (own_pipe(out) != 0) {
        ::close(in[0]);
        ::close(in[1]);
        why = "the prompt for administrator rights could not be started";
        return false;
    }
''')
rep(C, r'''    if (e != 0) {
        ::close(in[1]);
        ::close(out[0]);
''', r'''    if (e != 0) {
        never_ = e == ENOENT;   // (no pkexec: there is nothing to ask with)
        ::close(in[1]);
        ::close(out[0]);
''')
A = 'src/posix/ask_posix.cpp'
rep(A, r'''            else {
                no_root_ = true;
                trouble  = why;
            }
''', r'''            else {
                // Not offered again only where there is nothing to ask with.
                // A prompt dismissed, or a password mistyped, took the offer
                // away for the rest of the job: the job had to be cancelled
                // and begun again to get it back.
                no_root_ = root_.never();
                trouble  = why;
            }
''')
rep('src/posix/ask_posix.h', r'''    bool                     no_root_  = false;   // asked for and not given: not offered again
''', r'''    bool                     no_root_  = false;   // nothing to ask for it with here: not offered again
''')

# ---- 4. macOS: a name spelled another way on the disk is gone -------------------------

M = 'src/mac/watch_mac.cpp'
rep(M, r'''    void deliver(const std::shared_ptr<Batch>& b)
    {
''', r'''    // Whether the item found at `path` has its name spelled another way on
    // the disk. The usual volume here finds a name whatever its case, and the
    // system says both names of a rename: "a.txt" renamed "A.txt" was found
    // under both, and the old row stayed beside the new one. (What
    // src/linux/watch_linux.cpp's spelled_so() is for, asked of the item itself.)
    static bool respelled(const PathStr& path)
    {
        PathStr said;
        if (!os::spelled_name(path, said))
            return false;   // (not there: the look that follows says so)
        const size_t cut = path.find_last_of('/');
        return path.compare(cut == PathStr::npos ? 0 : cut + 1, PathStr::npos, said) != 0;
    }

    void deliver(const std::shared_ptr<Batch>& b)
    {
''')
rep(M, r'''            for (const PathStr& name : names) {
                if (listing_append(b->present, base + name)) {
''', r'''            for (const PathStr& name : names) {
                if (respelled(base + name))
                    b->gone.push_back(name);
                else if (listing_append(b->present, base + name)) {
''')
rep(M, r'''                if (!listing_append(b->deep_present, base + rel)) {
''', r'''                if (respelled(base + rel) || !listing_append(b->deep_present, base + rel)) {
''')

# ---- 5. many renames in a chain are done without a call inside a call for each --------

R = 'src/posix/ops_posix.cpp'
rep(R, r'''        std::function<void(size_t)> go = [&](size_t i) {
            if (state[i] != 0 || stopped)
                return;
            if (pairs[i].first == pairs[i].second) {
                state[i] = 2;
                return;
            }
            state[i]       = 1;
            const size_t h = holder[i];
            if (h != kNone && state[h] == 0)
                go(h);
            if (h != kNone && state[h] == 1) {
                // A ring: the holder steps aside, and takes its own name when its turn comes.
                PathStr temp;
                do
                    temp = folder_of(now[h]) + ".filo-rename-" + std::to_string(::getpid()) + "-" + std::to_string(++temps);
                while (!device && there(temp));
                move_to(h, temp, false);
            }
            state[i] = !stopped && move_to(i, pairs[i].second, true) ? 2 : 3;
        };
        for (size_t i = 0; i < n; ++i)
            go(i);
''', r'''        // (The items that wait on each other are kept in a list, the last of
        // them renamed first: this called itself for each holder, and names
        // moved up by one -- "photo 1" to "photo 2", "photo 2" to "photo 3",
        // a thousand of them -- were a thousand calls deep on a thread whose
        // stack is half a megabyte on a Mac.)
        std::vector<size_t> chain;
        const auto          go = [&](size_t first) {
            chain.clear();
            for (size_t i = first; state[i] == 0 && !stopped;) {
                if (pairs[i].first == pairs[i].second) {
                    state[i] = 2;
                    break;
                }
                state[i] = 1;
                chain.push_back(i);
                if (holder[i] == kNone)
                    break;
                i = holder[i];
            }
            for (size_t k = chain.size(); k-- > 0;) {
                const size_t i = chain[k];
                const size_t h = holder[i];
                if (h != kNone && state[h] == 1) {
                    // A ring: the holder steps aside, and takes its own name when its turn comes.
                    PathStr temp;
                    do
                        temp = folder_of(now[h]) + ".filo-rename-" + std::to_string(::getpid()) + "-" + std::to_string(++temps);
                    while (!device && there(temp));
                    move_to(h, temp, false);
                }
                state[i] = !stopped && move_to(i, pairs[i].second, true) ? 2 : 3;
            }
        };
        for (size_t i = 0; i < n; ++i)
            go(i);
''')

# ---- 6. macOS: a file with parts never written is copied by its written parts ---------

rep(C, r'''    // read and written below.
    if (off == 0 && size > 0) {
''', r'''    // read and written below. So is a file with parts that were never
    // written: the system's copy is not known to leave them out, and the
    // reading below goes by the written parts alone.
    if (off == 0 && size > 0 && !sparse) {
''')

# ---- 7. the setting that takes the Computer section away says the Trash goes with it --

rep(H, r'''    const char* upElse   = "";   // "{up else}": where Up from a root goes without the Overview ("" where there is nowhere)
''', r'''    const char* upElse   = "";   // "{up else}": where Up from a root goes without the Overview ("" where there is nowhere)
    const char* trashRow = "";   // "{trash row}": what the tree's first section's hint adds where the bin is its last row ("" elsewhere)
''')
rep(H, r'''                  { "{up else}", w.upElse },
''', r'''                  { "{up else}", w.upElse },
                  { "{trash row}", w.trashRow },
''')
rep(O, r'''        t.upElse   = "";   // (nowhere: "/" has nothing above it)
''', r'''        t.upElse   = "";   // (nowhere: "/" has nothing above it)
        t.trashRow = " The Trash is this section's last row, and goes with it.";
''')
rep('src/mac/os_mac.mm', r'''        t.upElse   = "";   // (nowhere: "/" has nothing above it)
''', r'''        t.upElse   = "";   // (nowhere: "/" has nothing above it)
        t.trashRow = " The Trash is this section's last row, and goes with it.";
''')
G = 'src/config.cpp'
rep(G, r'''"The {drives}, each opening to its folders."''', r'''"The {drives}, each opening to its folders.{trash row}"''')

# ---- 8. three hints name a root by this system's word for it --------------------------

rep(G, 'The kinds of drive below say where.', 'The kinds of {drive} below say where.')
rep(G, 'A move within one drive never waits.', 'A move within one {drive} never waits.')
rep(G, 'A move to another drive always checks quickly', 'A move to another {drive} always checks quickly')

print('%d replacements' % done)

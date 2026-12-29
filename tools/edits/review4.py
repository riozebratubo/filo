# Review round 4's fixes (2026-12-29), as exact replacements: each must be found
# once. Run from the repository's top: python tools/edits/review4.py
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


# ---- 1. the helper lists a folder and says what an item is --------------------------

H = 'src/posix/fileops_posix.h'
rep(H, '#include <functional>\n', '#include <functional>\n#include <string>\n#include <vector>\n')
rep(H, '''    int set_meta(const PathStr& path, const Meta& m);

private:
    int call(char op, const PathStr& a, const PathStr& b, uint32_t flags, const Meta* m, const Step* step);
''', '''    int set_meta(const PathStr& path, const Meta& m);
    // A folder's names ("." and ".." left out), and what an item is (its mode,
    // as lstat says it): for a folder that is closed to the user.
    int list_dir(const PathStr& path, std::vector<PathStr>& names);
    int stat_item(const PathStr& path, uint32_t& mode);

private:
    int call(char op, const PathStr& a, const PathStr& b, uint32_t flags, const Meta* m, const Step* step,
             std::string* data = nullptr);
''')

C = 'src/posix/fileops_posix.cpp'
rep(C, '#include <fcntl.h>\n#include <spawn.h>\n', '#include <dirent.h>\n#include <fcntl.h>\n#include <spawn.h>\n')
rep(C, '#include <sys/stat.h>\n#include <sys/wait.h>\n#include <sys/xattr.h>\n',
    '#include <sys/stat.h>\n#include <sys/statvfs.h>\n#include <sys/wait.h>\n#include <sys/xattr.h>\n')
rep(C, '''// waits each time for 'g' (go on), 'c' (stop, the partial copy removed) or
// 's' (stop, kept).
''', '''// waits each time for 'g' (go on), 'c' (stop, the partial copy removed) or
// 's' (stop, kept). What was asked for -- a folder's names, an item's mode --
// goes before the answer: 'D', its length and its bytes.
''')
rep(C, '''        case 's': e = set_meta(a, w.meta); break;
        default: break;
        }
''', '''        case 's': e = set_meta(a, w.meta); break;
        case 'l':
        case 't': {
            std::string data;
            if (w.op == 'l') {
                // The folder's names, each with its end.
                if (DIR* d = ::opendir(a.c_str())) {
                    errno = 0;
                    while (const dirent* de = ::readdir(d)) {
                        const char* n = de->d_name;
                        if (n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0)))
                            continue;
                        data.append(n, strlen(n) + 1);
                    }
                    e = errno;
                    ::closedir(d);
                } else
                    e = errno;
            } else {
                struct stat st;
                e = ::lstat(a.c_str(), &st) == 0 ? 0 : errno;
                if (e == 0) {
                    const uint32_t mode = (uint32_t)st.st_mode;
                    data.assign((const char*)&mode, sizeof mode);
                }
            }
            if (e == 0) {
                const uint32_t len = (uint32_t)data.size();
                std::string    head(1, 'D');
                head.append((const char*)&len, sizeof len);
                if (!write_whole(1, head.data(), head.size()) || !write_whole(1, data.data(), data.size()))
                    ::_exit(0);
            }
            break;
        }
        default: break;
        }
''')
rep(C, '''int Elevated::call(char op, const PathStr& a, const PathStr& b, uint32_t flags, const Meta* m, const Step* step)
{''', '''int Elevated::call(char op, const PathStr& a, const PathStr& b, uint32_t flags, const Meta* m, const Step* step,
                   std::string* data)
{''')
rep(C, '''            continue;
        }
        int32_t code = EPIPE;
''', '''            continue;
        }
        if (kind == 'D') {
            uint32_t    len = 0;
            std::string got;
            if (!read_whole(from_, &len, sizeof len)) {
                close();
                return EPIPE;
            }
            got.resize(len);
            if (len && !read_whole(from_, &got[0], len)) {
                close();
                return EPIPE;
            }
            if (data)
                data->swap(got);
            continue;
        }
        int32_t code = EPIPE;
''')
rep(C, '''int Elevated::set_meta(const PathStr& path, const Meta& m) { return call('s', path, PathStr(), 0, &m, nullptr); }
''', '''int Elevated::set_meta(const PathStr& path, const Meta& m) { return call('s', path, PathStr(), 0, &m, nullptr); }

int Elevated::list_dir(const PathStr& path, std::vector<PathStr>& names)
{
    std::string data;
    const int   e = call('l', path, PathStr(), 0, nullptr, nullptr, &data);
    names.clear();
    if (e == 0)
        for (size_t at = 0; at < data.size();) {
            const size_t end = std::min(data.find('\\0', at), data.size());
            if (end > at)
                names.emplace_back(data, at, end - at);
            at = end + 1;
        }
    return e;
}

int Elevated::stat_item(const PathStr& path, uint32_t& mode)
{
    std::string data;
    const int   e = call('t', path, PathStr(), 0, nullptr, nullptr, &data);
    if (e != 0)
        return e;
    if (data.size() != sizeof mode)
        return EIO;
    memcpy(&mode, data.data(), sizeof mode);
    return 0;
}
''')

J = 'src/posix/jobs_posix.cpp'
rep(J, '''        // (As the user only: the helper lists nothing. What they may not
        // read, they may not copy out either.)
''', '''        // (A folder closed to the user is listed by the helper, once they
        // have let it start: asked "as the administrator", it was started and
        // then answered the same refusal, since it listed nothing.)
''')
rep(J, '''                                 return err;
                             },
                             [&](pfile::Elevated&) { return EACCES; });
        return took(r);
    }
''', '''                                 return err;
                             },
                             [&](pfile::Elevated& root) { return root.list_dir(dir, out); });
        return took(r);
    }

    // What `path` is (`st`: its mode alone, where the helper had to say it:
    // an item in a folder the user may not look into). False: not known.
    bool what_is(const PathStr& path, struct stat& st, const std::string& text)
    {
        return took(doer.run(text, [&] { return lstat_of(path, st) ? 0 : errno; },
                             [&](pfile::Elevated& root) {
                                 uint32_t  mode = 0;
                                 const int e    = root.stat_item(path, mode);
                                 if (e == 0) {
                                     const struct stat none{};
                                     st         = none;
                                     st.st_mode = (mode_t)mode;
                                 }
                                 return e;
                             }));
    }
''')
rep(J, '''        if (!lstat_of(path, st))
            return errno == ENOENT;
''', '''        if (!lstat_of(path, st)) {
            if (errno == ENOENT)
                return true;
            if (!what_is(path, st, "Could not delete " + path))
                return false;
        }
''')
rep(J, '''            return took(doer.run("Could not read " + src, [&] { struct stat s; return lstat_of(src, s) ? 0 : errno; },
                                 [&](pfile::Elevated&) { return EACCES; })) &&
                   carry(src, dst, top);
''', '''            if (!what_is(src, st, "Could not read " + src))
                return false;
''')

# ---- 2. a file's name never inside a quoted argument of a launcher's line -----------

A = 'src/linux/apps_linux.cpp'
rep(A, '''// (inside it a backslash keeps the next character).
std::vector<std::string> exec_words(const std::string& exec)
{
    std::vector<std::string> out;
    std::string              cur;
    bool                     any = false, quoted = false;
''', '''// (inside it a backslash keeps the next character). `in_quotes`: for each,
// whether any of it was written between quotes.
std::vector<std::string> exec_words(const std::string& exec, std::vector<bool>* in_quotes = nullptr)
{
    std::vector<std::string> out;
    std::string              cur;
    bool                     any = false, quoted = false, had_quote = false;
''')
rep(A, '''            quoted = any = true;
        } else if (c == ' ' || c == '\\t') {
            if (any)
                out.push_back(cur);
            cur.clear();
            any = false;
''', '''            quoted = any = had_quote = true;
        } else if (c == ' ' || c == '\\t') {
            if (any) {
                out.push_back(cur);
                if (in_quotes)
                    in_quotes->push_back(had_quote);
            }
            cur.clear();
            any = had_quote = false;
''')
rep(A, '''    if (any)
        out.push_back(cur);
    return out;
}

// Whether the line names files at all''', '''    if (any) {
        out.push_back(cur);
        if (in_quotes)
            in_quotes->push_back(had_quote);
    }
    return out;
}

// Whether the line names files at all''')
rep(A, '''// The arguments for `paths` (one, unless the line takes several).
std::vector<std::string> exec_args(const std::vector<std::string>& words, const Entry& e,
                                   const std::vector<std::string>& paths)
{
    std::vector<std::string> out;
    for (const std::string& w : words) {
''', '''// The arguments for `paths` (one, unless the line takes several).
//
// A file's name is never put inside a quoted argument that holds more than
// the name (sh -c "view %f"): what is quoted so is a command for a shell to
// read, and a file called "$(...).txt" was then a command too. The
// specification leaves a code there undefined; `unsafe` says the line has one.
std::vector<std::string> exec_args(const std::vector<std::string>& words, const Entry& e,
                                   const std::vector<std::string>& paths, const std::vector<bool>& in_quotes,
                                   bool* unsafe = nullptr)
{
    std::vector<std::string> out;
    for (size_t k = 0; k < words.size(); ++k) {
        const std::string& w     = words[k];
        const bool         shell = k < in_quotes.size() && in_quotes[k] && w.size() > 2;
''')
rep(A, '''            if (c == '%')
                a += '%';
            else if ((c == 'f' || c == 'F') && !paths.empty())
''', '''            if (c == '%')
                a += '%';
            else if (shell && (c == 'f' || c == 'F' || c == 'u' || c == 'U')) {
                if (unsafe)
                    *unsafe = true;
                dropped = true;
            } else if ((c == 'f' || c == 'F') && !paths.empty())
''')
rep(A, '''    std::vector<std::string> words = exec_words(e.exec);
    bool                     files = false, several = false;
    exec_takes(words, files, several);
    if (!files)''', '''    std::vector<bool>        in_quotes;
    std::vector<std::string> words = exec_words(e.exec, &in_quotes);
    bool                     files = false, several = false;
    exec_takes(words, files, several);
    if (!files)''')
rep(A, '''        std::vector<std::string> args = before;
        for (std::string& a : exec_args(words, e, run))
            args.push_back(std::move(a));
''', '''        bool                     unsafe = false;
        std::vector<std::string> args   = before;
        for (std::string& a : exec_args(words, e, run, in_quotes, &unsafe))
            args.push_back(std::move(a));
        if (unsafe) {
            why = "its launcher puts the file's name inside a quoted command, where a name could be read as a command";
            return false;
        }
''')
rep(A, '''    for (std::string& a : exec_args(exec_words(e.exec), e, {}))''',
    '''    for (std::string& a : exec_args(exec_words(e.exec), e, {}, {}))''')

# ---- 3. a file the kernel says is empty is read through -----------------------------

rep(C, '''    bool by_kernel = true;
#else''', '''    bool by_kernel     = true;
    bool kernel_copied = false;   // its own copy has brought something
#else''')
rep(C, '''                    return errno;
                continue;
            }
        }
#endif
        if (!by_kernel) {''', '''                    return errno;
                continue;
            }
            // Nothing by its first call: a file the kernel makes up as it is
            // read (/proc, /sys) says it is empty, and kernels 5.3 to 5.18
            // answered "the end" and copied nothing -- an empty copy, said to
            // be done. Read through instead, which ends at its real end.
            if (n == 0 && !kernel_copied) {
                by_kernel = false;
                continue;
            }
            kernel_copied = kernel_copied || n > 0;
        }
#endif
        if (!by_kernel) {''')

# ---- 4. the drive tiles' menu: no separator with nothing under it -------------------

rep('ui/browser.dil', '''        MenuSeparator { }
        MenuItem { text: dTr("Properties"); visible: Caps.shellPlaces && Caps.shellProperties;''',
    '''        MenuSeparator { visible: Caps.shellPlaces && Caps.shellProperties; height: visible ? implicitHeight : 0 }
        MenuItem { text: dTr("Properties"); visible: Caps.shellPlaces && Caps.shellProperties;''')

# ---- small: an APK's icon is its application's, not a permission's ------------------

P = 'src/appicons.cpp'
rep(P, '''    // android:icon, else android:roundIcon: the application's (the first
    // element that has one; an activity's own comes after it).
    uint32_t icon = 0, round = 0;
    each_element(manifest, [&](const std::string&, const std::vector<Attr>& attrs) {
''', '''    // android:icon, else android:roundIcon: the application's (the first
    // element that has one; an activity's own comes after it). Not another
    // element's: a permission or an instrumentation written before the
    // application may have a picture too, and that was taken for the app's.
    uint32_t icon = 0, round = 0;
    each_element(manifest, [&](const std::string& name, const std::vector<Attr>& attrs) {
        if (name != "application" && name != "activity" && name != "activity-alias")
            return true;
''')

# ---- small: an adaptive icon put together is kept; a picture up to 2 MB is ----------

rep(P, '''struct Kept
{
''', '''struct Kept
{
    std::vector<uint8_t> drawn;   // an adaptive icon put together: its pixels (then no bytes)
    int                  drawn_w = 0, drawn_h = 0;
''')
rep(P, '''bool kept(const Kept& key, int want, Kept& out)
{''', '''size_t weight(const Kept& k) { return k.bytes.size() + k.drawn.size(); }

bool kept(const Kept& key, int want, Kept& out)
{''')
rep(P, '''    if (k.bytes.size() > kMostKeptBytes / 8)
        return;''', '''    if (weight(k) > kMostKeptBytes / 4)
        return;''')
rep(P, 'g_kept_bytes -= g_kept[i].bytes.size();', 'g_kept_bytes -= weight(g_kept[i]);')
rep(P, 'g_kept_bytes + k.bytes.size() > kMostKeptBytes', 'g_kept_bytes + weight(k) > kMostKeptBytes')
rep(P, 'g_kept_bytes += e.bytes.size();', 'g_kept_bytes += weight(e);')
rep(P, 'g_kept_bytes += k.bytes.size();', 'g_kept_bytes += weight(k);')
rep(P, '''            *theme_icon = had.theme;
        return !had.bytes.empty()''', '''            *theme_icon = had.theme;
        if (!had.drawn.empty()) {
            rgba   = had.drawn;
            width  = had.drawn_w;
            height = had.drawn_h;
            return true;
        }
        return !had.bytes.empty()''')
rep(P, '''    if (drawn)
        return true;
''', '''    if (drawn) {
        // (Kept as it was put together: the file was opened, its table gone
        // through and two layers unpacked again each time it was asked for.)
        k.drawn    = rgba;
        k.drawn_w  = width;
        k.drawn_h  = height;
        k.good_for = want;
        keep(std::move(k));
        return true;
    }
''')

# ---- small: a rename by case alone goes through a short name -------------------------

O = 'src/posix/os_posix.cpp'
rep(O, '''    const PathStr aside = to + ".filo-" + std::to_string((long)::getpid()) + "-case";
''', '''    // (A short name of its own in the folder: the new name with more after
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
''')

# ---- small: a file replaced where there is no room for both; a read-only one --------

rep(C, '''            part = part_beside(dst);
            out  = ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
''', '''            // One nobody may write is not replaced unasked: refused, as
            // writing over it was (the rename asks nothing of the file).
            if (::faccessat(AT_FDCWD, dst.c_str(), W_OK, AT_EACCESS) != 0) {
                const int e = errno;
                ::close(in);
                return e;
            }
            // Where the volume has no room for both it is written over as
            // before: a large file replaced on a nearly full volume said
            // "no space" though the new one fits in the old one's place.
            struct statvfs vfs;
            const bool     room = ::statvfs(dst.c_str(), &vfs) != 0 || (uint64_t)vfs.f_bavail * vfs.f_frsize >= (uint64_t)st.st_size;
            part                = room ? part_beside(dst) : PathStr();
            out                 = room ? ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600) : -1;
''')

# ---- small: a copy carried on whose first part is gone begins again -----------------

rep(C, '''        out = ::open(dst.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
        struct stat part;
''', '''        out = ::open(dst.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
        // (Its first part taken away meanwhile: begun again, not "not found".)
        if (out < 0 && errno == ENOENT) {
            out  = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
            made = out >= 0;
        }
        struct stat part;
''')

# ---- small: the Permissions page looks at the USB devices once a time ---------------

L = 'src/linux/perms_linux.cpp'
rep(L, '''// The device nodes of the phones and cameras connected ("usb:001/004":
// src/linux/usb_linux.cpp scan()); `closed`: only those this user may not open.
std::vector<std::string> nodes(bool closed)
{
    std::vector<std::string>       out;
    std::vector<mtp::usb::Found>   found;
    mtp::usb::list(found);
    for (const mtp::usb::Found& f : found) {
        if (f.id.compare(0, 4, "usb:") != 0)
            continue;
        const std::string node = "/dev/bus/usb/" + f.id.substr(4);
        if (!closed || (::access(node.c_str(), R_OK | W_OK) != 0 && (errno == EACCES || errno == EPERM)))
            out.push_back(node);
    }
    return out;
}
''', '''// The device nodes of the phones and cameras connected ("usb:001/004":
// src/linux/usb_linux.cpp scan()).
std::vector<std::string> connected()
{
    std::vector<std::string>     out;
    std::vector<mtp::usb::Found> found;
    mtp::usb::list(found);
    for (const mtp::usb::Found& f : found)
        if (f.id.compare(0, 4, "usb:") == 0)
            out.push_back("/dev/bus/usb/" + f.id.substr(4));
    return out;
}

// ...and of those, the ones this user may not open. (Of a list already made:
// the devices were gone through twice each time the page looked.)
std::vector<std::string> closed_of(const std::vector<std::string>& all)
{
    std::vector<std::string> out;
    for (const std::string& node : all)
        if (::access(node.c_str(), R_OK | W_OK) != 0 && (errno == EACCES || errno == EPERM))
            out.push_back(node);
    return out;
}
''')
rep(L, '''    const bool        prompt = can_prompt();
''', '''    const bool        prompt = can_prompt();
    const std::vector<std::string> all = connected();
''')
rep(L, 'nodes(false).empty() ? State::Absent : nodes(true).empty() ? State::Allowed : State::Refused',
    'all.empty() ? State::Absent : closed_of(all).empty() ? State::Allowed : State::Refused')
rep(L, 'const std::vector<std::string> closed = nodes(true);', 'const std::vector<std::string> closed = closed_of(connected());')

print('%d replacements' % done)

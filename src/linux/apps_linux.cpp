// "Open with" on a freedesktop desktop (src/openwith.h): which programs take
// a kind of file, as the MIME applications specification says, and a program
// started as its desktop entry says.
//
// The programs of a kind: the user's and the system's mimeapps.list (the
// default, the ones added, the ones taken away), then every applications
// folder's mimeinfo.cache (what each installed program says it opens) -- for
// the kind itself, then for the kinds it is one of (a Python script is text).
// Nothing is kept between two asks but the desktop entries read: a program
// installed while Filo runs is in the next menu.
#include "src/openwith.h"

#include "src/commands_os.h"
#include "src/linux/mime_linux.h"
#include "src/linux/thumbs_linux.h"
#include "src/posix/os_posix.h"

#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_set>

extern char** environ;

namespace fx {
namespace openwith {

namespace {

bool is_file(const std::string& path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string trimmed(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t'))
        ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n'))
        --b;
    return s.substr(a, b - a);
}

void split(const std::string& list, char sep, std::vector<std::string>& out)
{
    size_t at = 0;
    while (at <= list.size()) {
        size_t end = list.find(sep, at);
        if (end == std::string::npos)
            end = list.size();
        const std::string one = trimmed(list.substr(at, end - at));
        if (!one.empty())
            out.push_back(one);
        at = end + 1;
    }
}

// A key file's lines: fn(section, key, value).
template <class F>
void each_ini(const std::string& path, F&& fn)
{
    std::string text;
    if (!os::read_file(path, text, 16 << 20))
        return;
    std::string section;
    size_t      at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        const std::string line = trimmed(text.substr(at, end - at));
        at                     = end + 1;
        if (line.empty() || line[0] == '#')
            continue;
        if (line[0] == '[') {
            const size_t close = line.find(']');
            section            = line.substr(1, close == std::string::npos ? std::string::npos : close - 1);
            continue;
        }
        const size_t eq = line.find('=');
        if (eq != std::string::npos)
            fn(section, trimmed(line.substr(0, eq)), trimmed(line.substr(eq + 1)));
    }
}

// The desktops this session is ("ubuntu:GNOME"), as written and in lower case.
const std::vector<std::string>& desktops()
{
    static const std::vector<std::string> d = [] {
        std::vector<std::string> out;
        split(os::env("XDG_CURRENT_DESKTOP"), ':', out);
        return out;
    }();
    return d;
}

std::string lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

// The user's language, as a desktop entry writes it: "pt_BR", then "pt".
const std::vector<std::string>& langs()
{
    static const std::vector<std::string> l = [] {
        std::vector<std::string> out;
        std::string              v;
        for (const char* name : { "LC_ALL", "LC_MESSAGES", "LANG" }) {
            v = os::env(name);
            if (!v.empty())
                break;
        }
        v = v.substr(0, v.find_first_of(".@"));
        if (v.empty() || v == "C" || v == "POSIX")
            return out;
        out.push_back(v);
        if (v.find('_') != std::string::npos)
            out.push_back(v.substr(0, v.find('_')));
        return out;
    }();
    return l;
}

// The folders a mimeapps.list may be in, the one that counts most first;
// `apps`: an applications folder (it has a mimeinfo.cache too).
struct Place
{
    std::string dir;
    bool        apps;
};
const std::vector<Place>& places()
{
    static const std::vector<Place> p = [] {
        std::vector<Place> out;
        const std::string  own = os::known_folder(os::Folder::Settings);
        if (!own.empty())
            out.push_back({ own, false });
        std::vector<std::string> more;
        const std::string        dirs = os::env("XDG_CONFIG_DIRS");
        split(dirs.empty() ? std::string("/etc/xdg") : dirs, ':', more);
        for (const std::string& d : more)
            out.push_back({ d, false });
        for (const std::string& d : mime::data_dirs())
            out.push_back({ d + "/applications", true });
        return out;
    }();
    return p;
}

// ---- desktop entries -----------------------------------------------------------------

struct Entry
{
    std::string file;   // "" : there is none, or it is not a program to show
    std::string name, exec, dir, icon;
    bool        terminal  = false;
    bool        no_display = false;
};

std::mutex                   g_entries_m;
std::map<std::string, Entry> g_entries;   // by id, with the file's time: read again when it changed
std::map<std::string, time_t> g_entry_time;

// "kde4-okular.desktop" may be applications/kde4/okular.desktop.
std::string entry_file(const std::string& id)
{
    for (const Place& p : places()) {
        if (!p.apps)
            continue;
        std::string rel = id;
        for (;;) {
            if (is_file(p.dir + "/" + rel))
                return p.dir + "/" + rel;
            const size_t dash = rel.find('-', rel.find_last_of('/') == std::string::npos ? 0 : rel.find_last_of('/') + 1);
            if (dash == std::string::npos)
                break;
            rel[dash] = '/';
        }
    }
    return std::string();
}

bool in_list(const std::string& list, const std::vector<std::string>& any)
{
    std::vector<std::string> items;
    split(list, ';', items);
    for (const std::string& i : items)
        for (const std::string& a : any)
            if (i == a)
                return true;
    return false;
}

Entry read_entry(const std::string& file)
{
    Entry       e;
    std::string type, try_exec, only, never, name_any;
    std::string name_lang[2];
    bool        hidden = false, has_only = false;
    each_ini(file, [&](const std::string& section, const std::string& key, const std::string& value) {
        if (section != "Desktop Entry")
            return;
        if (key == "Type")
            type = value;
        else if (key == "Name")
            name_any = value;
        else if (key == "Exec")
            e.exec = value;
        else if (key == "TryExec")
            try_exec = value;
        else if (key == "Path")
            e.dir = value;
        else if (key == "Icon")
            e.icon = value;
        else if (key == "Terminal")
            e.terminal = value == "true";
        else if (key == "NoDisplay")
            e.no_display = value == "true";
        else if (key == "Hidden")
            hidden = value == "true";
        else if (key == "OnlyShowIn") {
            only     = value;
            has_only = true;
        } else if (key == "NotShowIn")
            never = value;
        else if (key.compare(0, 5, "Name[") == 0 && key.back() == ']') {
            const std::string l = key.substr(5, key.size() - 6);
            for (size_t i = 0; i < langs().size() && i < 2; ++i)
                if (l == langs()[i])
                    name_lang[i] = value;
        }
    });
    e.name = !name_lang[0].empty() ? name_lang[0] : !name_lang[1].empty() ? name_lang[1] : name_any;
    bool ok = type == "Application" && !hidden && !e.exec.empty() && !e.name.empty();
    ok      = ok && (!has_only || in_list(only, desktops())) && !in_list(never, desktops());
    if (ok && !try_exec.empty()) {
        const std::string found = commands::sys::find_program(try_exec);
        ok                      = found.find('/') != std::string::npos && ::access(found.c_str(), X_OK) == 0;
    }
    if (ok)
        e.file = file;
    return e;
}

// The entry of `id`; its `file` is "" when it is not one to offer.
Entry entry(const std::string& id)
{
    const std::string file = entry_file(id);
    struct stat       st;
    if (file.empty() || ::stat(file.c_str(), &st) != 0)
        return Entry();
    std::lock_guard<std::mutex> lock(g_entries_m);
    const auto                  it = g_entries.find(id);
    if (it != g_entries.end() && g_entry_time[id] == st.st_mtime && (it->second.file.empty() || it->second.file == file))
        return it->second;
    Entry e          = read_entry(file);
    g_entries[id]    = e;
    g_entry_time[id] = st.st_mtime;
    return e;
}

// ---- the kinds a file is of ----------------------------------------------------------

// "child parent" lines (share/mime/subclasses), and "alias real" (aliases).
struct Kinds
{
    std::multimap<std::string, std::string> parents;
    std::map<std::string, std::string>      real;
};
const Kinds& kinds()
{
    static const Kinds k = [] {
        Kinds out;
        for (const std::string& d : mime::data_dirs())
            for (int which = 0; which < 2; ++which) {
                std::string text;
                if (!os::read_file(d + (which ? "/mime/aliases" : "/mime/subclasses"), text, 16 << 20))
                    continue;
                std::vector<std::string> lines;
                split(text, '\n', lines);
                for (const std::string& l : lines) {
                    const size_t sp = l.find(' ');
                    if (sp == std::string::npos)
                        continue;
                    if (which)
                        out.real.emplace(l.substr(0, sp), trimmed(l.substr(sp + 1)));
                    else
                        out.parents.emplace(l.substr(0, sp), trimmed(l.substr(sp + 1)));
                }
            }
        return out;
    }();
    return k;
}

// Whether a file with a name that says nothing reads as text: its first
// bytes have no NUL and nothing else a text would not.
bool looks_like_text(const std::string& path)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return false;
    unsigned char buf[4096];
    const ssize_t n = ::read(fd, buf, sizeof buf);
    ::close(fd);
    if (n <= 0)
        return false;
    for (ssize_t i = 0; i < n; ++i)
        if (buf[i] < 9 || (buf[i] > 13 && buf[i] < 32 && buf[i] != 27))
            return false;
    return true;
}

// The kind, then the kinds it is one of, the nearest first.
std::vector<std::string> types_of(const std::string& path, bool folder)
{
    std::vector<std::string> out;
    if (folder)
        out.push_back("inode/directory");
    else {
        std::string t = mime::of_name(path.substr(path.find_last_of('/') + 1));
        if (t.empty() && looks_like_text(path))
            t = "text/plain";
        if (t.empty())
            return out;
        out.push_back(t);
    }
    const Kinds& k = kinds();
    for (size_t i = 0; i < out.size() && out.size() < 32; ++i) {
        const std::string t  = out[i];
        const auto        add = [&](const std::string& s) {
            if (s != "application/octet-stream" && std::find(out.begin(), out.end(), s) == out.end())
                out.push_back(s);
        };
        const auto real = k.real.find(t);
        if (real != k.real.end())
            add(real->second);
        const auto range = k.parents.equal_range(t);
        for (auto it = range.first; it != range.second; ++it)
            add(it->second);
        if (t.compare(0, 5, "text/") == 0)
            add("text/plain");
    }
    return out;
}

// The programs of one kind, in the order the specification gives: `first` the
// default (the first one named that is there), then the rest.
void apps_of_type(const std::string& type, std::string& first, std::vector<std::string>& rest)
{
    std::unordered_set<std::string> gone;
    std::vector<std::string>        defaults;
    const auto take = [&](const std::string& list) {
        std::vector<std::string> ids;
        split(list, ';', ids);
        for (const std::string& id : ids)
            if (!gone.count(id) && std::find(rest.begin(), rest.end(), id) == rest.end())
                rest.push_back(id);
    };
    for (const Place& p : places()) {
        std::vector<std::string> files;
        for (const std::string& d : desktops())
            files.push_back(p.dir + "/" + lower(d) + "-mimeapps.list");
        files.push_back(p.dir + "/mimeapps.list");
        for (const std::string& f : files) {
            std::string added, removed;
            each_ini(f, [&](const std::string& section, const std::string& key, const std::string& value) {
                if (key != type)
                    return;
                if (section == "Default Applications")
                    split(value, ';', defaults);
                else if (section == "Added Associations")
                    added = value;
                else if (section == "Removed Associations")
                    removed = value;
            });
            take(added);
            std::vector<std::string> ids;
            split(removed, ';', ids);
            gone.insert(ids.begin(), ids.end());
        }
        if (p.apps) {
            std::string cached;
            each_ini(p.dir + "/mimeinfo.cache", [&](const std::string& section, const std::string& key, const std::string& value) {
                if (section == "MIME Cache" && key == type)
                    cached = value;
            });
            take(cached);
        }
    }
    for (const std::string& id : defaults)
        if (first.empty() && !entry(id).file.empty())
            first = id;
}

// ---- starting one --------------------------------------------------------------------

// The Exec line as its arguments: split at spaces, a quoted one kept whole
// (inside it a backslash keeps the next character).
std::vector<std::string> exec_words(const std::string& exec)
{
    std::vector<std::string> out;
    std::string              cur;
    bool                     any = false, quoted = false;
    for (size_t i = 0; i < exec.size(); ++i) {
        const char c = exec[i];
        if (quoted) {
            if (c == '\\' && i + 1 < exec.size())
                cur += exec[++i];
            else if (c == '"')
                quoted = false;
            else
                cur += c;
        } else if (c == '"') {
            quoted = any = true;
        } else if (c == ' ' || c == '\t') {
            if (any)
                out.push_back(cur);
            cur.clear();
            any = false;
        } else {
            cur += c;
            any = true;
        }
    }
    if (any)
        out.push_back(cur);
    return out;
}

// Whether the line names files at all, and whether it takes several at once.
void exec_takes(const std::vector<std::string>& words, bool& files, bool& several)
{
    files = several = false;
    for (const std::string& w : words)
        for (size_t i = 0; i + 1 < w.size(); ++i)
            if (w[i] == '%') {
                const char c = w[i + 1];
                if (c == 'F' || c == 'U')
                    files = several = true;
                else if (c == 'f' || c == 'u')
                    files = true;
                ++i;
            }
}

// The arguments for `paths` (one, unless the line takes several).
std::vector<std::string> exec_args(const std::vector<std::string>& words, const Entry& e,
                                   const std::vector<std::string>& paths)
{
    std::vector<std::string> out;
    for (const std::string& w : words) {
        if (w == "%F" || w == "%U") {
            for (const std::string& p : paths)
                out.push_back(w == "%U" ? thumbs::uri_of(p) : p);
            continue;
        }
        if (w == "%i") {
            if (!e.icon.empty()) {
                out.push_back("--icon");
                out.push_back(e.icon);
            }
            continue;
        }
        std::string a;
        bool        dropped = false;
        for (size_t i = 0; i < w.size(); ++i) {
            if (w[i] != '%' || i + 1 >= w.size()) {
                a += w[i];
                continue;
            }
            const char c = w[++i];
            if (c == '%')
                a += '%';
            else if ((c == 'f' || c == 'F') && !paths.empty())
                a += paths[0];
            else if ((c == 'u' || c == 'U') && !paths.empty())
                a += thumbs::uri_of(paths[0]);
            else if (c == 'c')
                a += e.name;
            else if (c == 'k')
                a += e.file;
            else
                dropped = true;   // (a code no longer used, or a file's with none to give)
        }
        if (!a.empty() || !dropped)
            out.push_back(a);
    }
    return out;
}

// A terminal for a program that needs one, with what goes before the command.
bool terminal(std::vector<std::string>& before)
{
    static const struct
    {
        const char* program;
        const char* flag;
    } kTerminals[] = {
        { "xdg-terminal-exec", nullptr }, { "x-terminal-emulator", "-e" }, { "gnome-terminal", "--" },
        { "ptyxis", "--" },               { "kgx", "-e" },                 { "konsole", "-e" },
        { "xfce4-terminal", "-x" },       { "xterm", "-e" },
    };
    for (const auto& t : kTerminals) {
        const std::string found = commands::sys::find_program(t.program);
        if (found.find('/') == std::string::npos)
            continue;
        before.push_back(found);
        if (t.flag)
            before.push_back(t.flag);
        return true;
    }
    return false;
}

bool spawn(const std::vector<std::string>& args, const std::string& dir, std::string& why)
{
    if (args.empty())
        return false;
    std::vector<const char*> argv;
    for (const std::string& a : args)
        argv.push_back(a.c_str());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t acts;
    posix_spawn_file_actions_init(&acts);
    if (!dir.empty())
        posix_spawn_file_actions_addchdir_np(&acts, dir.c_str());
    pid_t     pid = 0;
    const int e   = ::posix_spawnp(&pid, argv[0], &acts, nullptr, const_cast<char* const*>(argv.data()), environ);
    posix_spawn_file_actions_destroy(&acts);
    if (e != 0) {
        why = os::error_text(os::error_of(e));
        return false;
    }
    std::thread([pid] {   // (its end taken, whenever it comes)
        int status = 0;
        ::waitpid(pid, &status, 0);
    }).detach();
    return true;
}

} // namespace

void apps_for(const PathStr& path, bool folder, std::vector<App>& out)
{
    std::string              first;
    std::vector<std::string> ids;
    for (const std::string& type : types_of(path, folder)) {
        std::string              f;
        std::vector<std::string> rest;
        apps_of_type(type, f, rest);
        if (first.empty())
            first = f;
        if (!f.empty() && std::find(ids.begin(), ids.end(), f) == ids.end())
            ids.push_back(f);
        for (const std::string& id : rest)
            if (std::find(ids.begin(), ids.end(), id) == ids.end())
                ids.push_back(id);
    }
    if (!first.empty()) {
        ids.erase(std::remove(ids.begin(), ids.end(), first), ids.end());
        ids.insert(ids.begin(), first);
    }
    for (const std::string& id : ids) {
        const Entry e = entry(id);
        // One kept out of the desktop's menus is offered only as the default.
        if (e.file.empty() || (e.no_display && id != first))
            continue;
        bool files = false, several = false;
        exec_takes(exec_words(e.exec), files, several);
        if (!files && e.no_display)
            continue;
        out.push_back({ id, e.name });
        if (out.size() >= 24)
            break;
    }
}

bool start(const std::string& id, const std::vector<PathStr>& paths, std::string& why)
{
    const Entry e = entry(id);
    if (e.file.empty() || paths.empty()) {
        why = os::error_text(os::err::not_found);
        return false;
    }
    std::vector<std::string> words = exec_words(e.exec);
    bool                     files = false, several = false;
    exec_takes(words, files, several);
    if (!files)   // (a line that names none is given one, as the desktops do)
        words.push_back("%f");
    std::vector<std::string> before;
    if (e.terminal && !terminal(before)) {
        why = os::error_text(os::err::not_found);
        return false;
    }
    std::vector<std::vector<std::string>> runs;
    if (several)
        runs.push_back(paths);
    else
        for (const std::string& p : paths)
            runs.push_back({ p });
    bool ok = true;
    for (const auto& run : runs) {
        std::vector<std::string> args = before;
        for (std::string& a : exec_args(words, e, run))
            args.push_back(std::move(a));
        std::string dir = e.dir;
        if (dir.empty()) {
            const size_t slash = run[0].find_last_of('/');
            dir                = slash == 0 ? "/" : slash == std::string::npos ? std::string() : run[0].substr(0, slash);
        }
        ok = spawn(args, dir, why) && ok;
    }
    return ok;
}

} // namespace openwith
} // namespace fx

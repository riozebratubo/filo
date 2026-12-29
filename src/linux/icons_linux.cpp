// The desktop's icons for the list and the tree (src/icons.h): the icon theme
// the user has set, asked by the kind a name is of (src/linux/mime_linux.h).
// A kind of file has one picture, by its extension alone; a folder the system
// knows (Home, Downloads), a volume and a launcher (.desktop) have their own.
//
// A theme is read as the icon theme specification says: its index.theme names
// the folders and what size each holds, and a theme without a picture hands on
// to the ones it inherits, "hicolor" last. A PNG is decoded by DIL. A theme of
// SVGs alone (Adwaita, Breeze) is drawn by the desktop's own gdk-pixbuf, found
// while running and loaded only when such a picture is first wanted; without
// it those themes give nothing and the rows keep Filo's glyphs.
//
// The Icons view's picture of a file is its thumbnail from the desktop's cache
// (src/linux/thumbs_linux.h), its icon, larger, where it has none.
//
// Not yet: a theme changed while Filo runs.
#include "src/icons.h"
#include "src/work.h"

#include "src/bridge_os.h"
#include "src/shellfolder.h"
#include "src/appicons.h"
#include "src/listing.h"   // make_folders(), save_file()
#include "src/linux/mime_linux.h"
#include "src/linux/thumbs_linux.h"
#include "src/posix/devthumb_posix.h"

#include "dil/runtime/dil.h"

#include <dirent.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fx {
namespace icons {

namespace {

// ---- what each picture number stands for ------------------------------------------
// "t.png" a kind of file, "t/" a folder, "i<path>" one item, "h<path>" /
// "H<path>" an item for the Icons view. As src/win/icons.cpp keeps them: a
// number is never given to a second key, and past kMostItems the quarter of
// the single items not asked about for the longest is let go.

struct Key
{
    std::string key;
    uint64_t    used = 0;
};
std::mutex                           g_lock;
std::unordered_map<int, Key>         g_keys;
std::unordered_map<std::string, int> g_ids;
int                                  g_next_id = 0;
uint64_t                             g_tick    = 0;
size_t                               g_items   = 0;
const size_t                         kMostItems = 40000;

// Under the lock.
void trim()
{
    if (g_items <= kMostItems)
        return;
    std::vector<std::pair<uint64_t, int>> by_use;
    by_use.reserve(g_items);
    for (const auto& it : g_keys)
        if (it.second.key[0] != 't')
            by_use.push_back({ it.second.used, it.first });
    const size_t drop = by_use.size() / 4;
    std::nth_element(by_use.begin(), by_use.begin() + (ptrdiff_t)drop, by_use.end());
    for (size_t i = 0; i < drop; ++i) {
        const auto it = g_keys.find(by_use[i].second);
        g_ids.erase(it->second.key);
        g_keys.erase(it);
        --g_items;
    }
}

std::string source_of(const std::string& key)
{
    std::lock_guard<std::mutex> lock(g_lock);
    const auto                  it = g_ids.find(key);
    int                         id = 0;
    if (it != g_ids.end()) {
        id              = it->second;
        g_keys[id].used = ++g_tick;
    } else {
        id = g_next_id++;
        g_keys.emplace(id, Key{ key, ++g_tick });
        g_ids.emplace(key, id);
        if (key[0] != 't') {
            ++g_items;
            trim();
        }
    }
    return "image://fxicon/" + std::to_string(id);
}

// ---- small things -------------------------------------------------------------------

bool is_dir(const std::string& path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool is_file(const std::string& path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool ends_with(const std::string& s, const char* tail)
{
    const size_t n = strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

std::string trimmed(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r'))
        ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n'))
        --b;
    return s.substr(a, b - a);
}

// An ini file's lines (index.theme, a .desktop file, kdeglobals):
// fn(section, key, value).
template <class F>
void each_ini(const std::string& path, F&& fn)
{
    std::string text;
    if (!os::read_file(path, text, 8 << 20))
        return;
    std::string section;
    size_t      at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        const std::string line = trimmed(text.substr(at, end - at));
        at                     = end + 1;
        if (line.empty() || line[0] == '#' || line[0] == ';')
            continue;
        if (line[0] == '[') {
            section = line.substr(1, line.find(']') == std::string::npos ? std::string::npos : line.find(']') - 1);
            continue;
        }
        const size_t eq = line.find('=');
        if (eq != std::string::npos)
            fn(section, trimmed(line.substr(0, eq)), trimmed(line.substr(eq + 1)));
    }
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

// ---- the desktop's own picture reader, for an SVG ------------------------------------

struct Pixbuf
{
    void* (*from_file_at_scale)(const char*, int, int, int, void**) = nullptr;
    int (*width)(const void*)                                     = nullptr;
    int (*height)(const void*)                                    = nullptr;
    int (*rowstride)(const void*)                                 = nullptr;
    int (*channels)(const void*)                                  = nullptr;
    const unsigned char* (*pixels)(const void*)                   = nullptr;
    void (*unref)(void*)                                          = nullptr;
    bool ok                                                       = false;
};

// Whether there is one (the library is on the disk): asked before anything is
// loaded, when a theme's SVGs are counted in or left out.
// Looked for in the folders most systems keep their libraries in; a system
// that keeps them elsewhere (another kind of processor's folder, NixOS's
// store) has it loaded to find out -- there every theme of SVGs was taken
// for one with no pictures at all, and the rows kept Filo's glyphs.
void* g_pixbuf_handle = nullptr;   // loaded by have_pixbuf_lib(), for pixbuf() to take

bool have_pixbuf_lib()
{
    static const bool have = [] {
        for (const char* dir : { "/usr/lib/x86_64-linux-gnu", "/usr/lib/aarch64-linux-gnu", "/usr/lib64", "/usr/lib",
                                 "/lib64", "/lib" })
            if (is_file(std::string(dir) + "/libgdk_pixbuf-2.0.so.0"))
                return true;
        g_pixbuf_handle = ::dlopen("libgdk_pixbuf-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
        return g_pixbuf_handle != nullptr;
    }();
    return have;
}

std::mutex g_pixbuf_m;   // one picture at a time through it

// Under g_pixbuf_m.
const Pixbuf& pixbuf()
{
    static Pixbuf p;
    static bool   tried = false;
    if (tried)
        return p;
    tried   = true;
    void* h = have_pixbuf_lib() && g_pixbuf_handle ? g_pixbuf_handle : ::dlopen("libgdk_pixbuf-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!h)
        return p;
    p.from_file_at_scale = (decltype(p.from_file_at_scale))::dlsym(h, "gdk_pixbuf_new_from_file_at_scale");
    p.width              = (decltype(p.width))::dlsym(h, "gdk_pixbuf_get_width");
    p.height             = (decltype(p.height))::dlsym(h, "gdk_pixbuf_get_height");
    p.rowstride          = (decltype(p.rowstride))::dlsym(h, "gdk_pixbuf_get_rowstride");
    p.channels           = (decltype(p.channels))::dlsym(h, "gdk_pixbuf_get_n_channels");
    p.pixels             = (decltype(p.pixels))::dlsym(h, "gdk_pixbuf_read_pixels");
    p.unref              = (decltype(p.unref))::dlsym(h, "g_object_unref");
    p.ok = p.from_file_at_scale && p.width && p.height && p.rowstride && p.channels && p.pixels && p.unref;
    return p;
}

bool load_scaled(const std::string& file, int want, std::vector<uint8_t>& rgba, int& width, int& height)
{
    std::lock_guard<std::mutex> one(g_pixbuf_m);
    const Pixbuf&               p = pixbuf();
    if (!p.ok)
        return false;
    void* pb = p.from_file_at_scale(file.c_str(), want, want, 1, nullptr);
    if (!pb)
        return false;
    const int            w = p.width(pb), h = p.height(pb), stride = p.rowstride(pb), n = p.channels(pb);
    const unsigned char* px = p.pixels(pb);
    const bool           ok = px && w > 0 && h > 0 && (n == 3 || n == 4);
    if (ok) {
        rgba.resize((size_t)w * h * 4);
        for (int y = 0; y < h; ++y) {
            const unsigned char* src = px + (size_t)y * stride;
            uint8_t*             dst = rgba.data() + (size_t)y * w * 4;
            if (n == 4)
                memcpy(dst, src, (size_t)w * 4);
            else
                for (int x = 0; x < w; ++x) {
                    dst[x * 4 + 0] = src[x * 3 + 0];
                    dst[x * 4 + 1] = src[x * 3 + 1];
                    dst[x * 4 + 2] = src[x * 3 + 2];
                    dst[x * 4 + 3] = 255;
                }
        }
        width  = w;
        height = h;
    }
    p.unref(pb);
    return ok;
}

bool load_file(const std::string& file, int want, std::vector<uint8_t>& rgba, int& width, int& height)
{
    if (!ends_with(file, ".png"))
        return load_scaled(file, want > 0 ? want : 48, rgba, width, height);
    std::string bytes, error;
    if (!os::read_file(file, bytes, 64 << 20))
        return false;
    return dil::decode_image_bytes((const uint8_t*)bytes.data(), bytes.size(), rgba, width, height, error);
}

// ---- icon themes --------------------------------------------------------------------

struct Dir
{
    std::string sub;                 // "48x48/mimetypes"
    int         size      = 0;       // in pixels: Size times Scale
    int         min = 0, max = 0;    // what it is meant to be shown at
    bool        scalable  = false;
};

struct Theme
{
    std::string              name;
    std::vector<std::string> roots;     // every .../icons/<name> there is
    std::vector<Dir>         dirs;
    std::vector<std::string> parents;
    // The names in roots[r]/dirs[d] (at r * dirs.size() + d), read when first
    // looked in: 1 a PNG, 2 an SVG.
    std::vector<std::unordered_map<std::string, uint8_t>> names;
    std::vector<uint8_t>                                  read;
};

std::mutex                              g_theme_m;   // the themes and what was found in them
std::unordered_map<std::string, Theme*> g_themes;
std::vector<Theme*>                     g_chain;     // the user's theme, what it inherits, hicolor
std::unordered_map<std::string, std::string> g_found;   // "name@size" -> file ("" : none)
std::vector<std::string>                g_bases;     // the folders themes are in

// Under g_theme_m.
Theme* theme(const std::string& name)
{
    const auto it = g_themes.find(name);
    if (it != g_themes.end())
        return it->second;
    Theme* t = new Theme;
    t->name  = name;
    g_themes.emplace(name, t);
    std::string index;
    for (const std::string& b : g_bases)
        if (is_dir(b + "/" + name)) {
            t->roots.push_back(b + "/" + name);
            if (index.empty() && is_file(b + "/" + name + "/index.theme"))
                index = b + "/" + name + "/index.theme";
        }
    if (index.empty())
        return t;
    std::vector<std::string>             listed;
    std::unordered_map<std::string, Dir> by_sub;
    struct Raw
    {
        int  size = 0, scale = 1, min = -1, max = -1, threshold = 2;
        int  type = 2;   // 0 fixed, 1 scalable, 2 threshold
    };
    std::unordered_map<std::string, Raw> raw;
    each_ini(index, [&](const std::string& section, const std::string& key, const std::string& value) {
        if (section == "Icon Theme") {
            if (key == "Directories" || key == "ScaledDirectories")
                split(value, ',', listed);
            else if (key == "Inherits")
                split(value, ',', t->parents);
            return;
        }
        Raw& r = raw[section];
        if (key == "Size")
            r.size = atoi(value.c_str());
        else if (key == "Scale")
            r.scale = std::max(1, atoi(value.c_str()));
        else if (key == "MinSize")
            r.min = atoi(value.c_str());
        else if (key == "MaxSize")
            r.max = atoi(value.c_str());
        else if (key == "Threshold")
            r.threshold = atoi(value.c_str());
        else if (key == "Type")
            r.type = value == "Fixed" ? 0 : value == "Scalable" ? 1 : 2;
    });
    for (const std::string& sub : listed) {
        const auto r = raw.find(sub);
        if (r == raw.end() || r->second.size <= 0)
            continue;
        const Raw& w = r->second;
        Dir        d;
        d.sub      = sub;
        d.size     = w.size * w.scale;
        d.scalable = w.type == 1;
        if (w.type == 0)
            d.min = d.max = d.size;
        else if (w.type == 1) {
            d.min = (w.min < 0 ? w.size : w.min) * w.scale;
            d.max = (w.max < 0 ? w.size : w.max) * w.scale;
        } else {
            d.min = (w.size - w.threshold) * w.scale;
            d.max = (w.size + w.threshold) * w.scale;
        }
        t->dirs.push_back(std::move(d));
    }
    t->names.resize(t->roots.size() * t->dirs.size());
    t->read.assign(t->roots.size() * t->dirs.size(), 0);
    return t;
}

// Under g_theme_m.
const std::unordered_map<std::string, uint8_t>& names_in(Theme& t, size_t root, size_t dir)
{
    const size_t at = root * t.dirs.size() + dir;
    auto&        m  = t.names[at];
    if (t.read[at])
        return m;
    t.read[at] = 1;
    DIR* d     = ::opendir((t.roots[root] + "/" + t.dirs[dir].sub).c_str());
    if (!d)
        return m;
    while (const dirent* e = ::readdir(d)) {
        const char*  n   = e->d_name;
        const size_t len = strlen(n);
        if (len < 5)
            continue;
        const uint8_t kind = strcmp(n + len - 4, ".png") == 0 ? 1 : strcmp(n + len - 4, ".svg") == 0 ? 2 : 0;
        if (kind)
            m[std::string(n, len - 4)] |= kind;
    }
    ::closedir(d);
    return m;
}

// How far a folder's pictures are from the size wanted: 0 for one made for
// it; one that has to be made larger counts four times one made smaller.
int off_by(const Dir& d, int want)
{
    if (want >= d.min && want <= d.max)
        return 0;
    return want < d.min ? d.min - want : (want - d.max) * 4;
}

// Under g_theme_m. The file of `name` in the theme `t` alone, nearest `want`
// pixels; "" when it has none. An SVG is drawn at any size, so it is as good
// as a PNG three pixels off, whichever folder it is in -- and no good at all
// without something to draw it.
std::string in_theme(Theme& t, const std::string& name, int want)
{
    struct Try
    {
        int    cost, off;
        size_t dir;
        bool   svg;
    };
    std::vector<Try> order;
    const bool       svg_ok = have_pixbuf_lib();
    for (size_t d = 0; d < t.dirs.size(); ++d) {
        const int off = off_by(t.dirs[d], want);
        if (!t.dirs[d].scalable)
            order.push_back({ off, off, d, false });
        if (svg_ok)
            order.push_back({ t.dirs[d].scalable ? 3 : std::min(off, 3), off, d, true });
    }
    std::sort(order.begin(), order.end(), [](const Try& a, const Try& b) {
        if (a.cost != b.cost)
            return a.cost < b.cost;
        if (a.off != b.off)
            return a.off < b.off;
        return a.dir < b.dir;
    });
    for (const Try& o : order)
        for (size_t r = 0; r < t.roots.size(); ++r) {
            const auto& names = names_in(t, r, o.dir);
            const auto  it    = names.find(name);
            if (it != names.end() && (it->second & (o.svg ? 2 : 1)))
                return t.roots[r] + "/" + t.dirs[o.dir].sub + "/" + name + (o.svg ? ".svg" : ".png");
        }
    return std::string();
}

// Under g_theme_m. The first of `names` the themes have: each theme is asked
// for every name before the one it inherits is (the user's theme's general
// picture of a kind before another theme's exact one). Then a picture that
// belongs to no theme (share/pixmaps, where programs put their own).
std::string find_icon(const std::vector<std::string>& names, int want)
{
    std::string key;
    for (const std::string& n : names)
        key += n + ",";
    key += "@" + std::to_string(want);
    const auto had = g_found.find(key);
    if (had != g_found.end())
        return had->second;
    std::string file;
    for (Theme* t : g_chain) {
        for (const std::string& n : names)
            if (!(file = in_theme(*t, n, want)).empty())
                break;
        if (!file.empty())
            break;
    }
    if (file.empty())
        for (const std::string& n : names) {
            for (const std::string& d : mime::data_dirs()) {
                const std::string base = d + "/pixmaps/" + n;
                if (is_file(base + ".png"))
                    file = base + ".png";
                else if (have_pixbuf_lib() && is_file(base + ".svg"))
                    file = base + ".svg";
                if (!file.empty())
                    break;
            }
            if (!file.empty())
                break;
        }
    g_found.emplace(std::move(key), file);
    return file;
}

// The theme the user has set, as the desktop it is set in says.
std::string theme_name()
{
    const std::string asked = os::env("FILO_ICON_THEME");
    if (!asked.empty())
        return asked;
    const std::string config  = os::known_folder(os::Folder::Settings);
    const std::string desktop = os::env("XDG_CURRENT_DESKTOP");
    std::string       name;
    if (desktop.find("KDE") != std::string::npos)
        for (const char* file : { "/kdeglobals", "/kdedefaults/kdeglobals" }) {
            each_ini(config + file, [&](const std::string& section, const std::string& key, const std::string& value) {
                if (name.empty() && section == "Icons" && key == "Theme")
                    name = value;
            });
            if (!name.empty())
                return name;
        }
    // GNOME and what follows it (Cinnamon, MATE, Budgie, Xfce by its own daemon)
    // keep it where only their own tool reads: asked of it, two seconds at most.
    // That is a program started, and the first folder's rows waited for it at
    // every start: what it said the last time is kept ("icon-theme" in Filo's
    // cache folder) and taken at once, and it is asked again behind the rows,
    // for the next start (a theme changed is one start late).
    const auto ask = []() -> std::string {
        std::string said;
        if (FILE* p = ::popen("timeout 2 gsettings get org.gnome.desktop.interface icon-theme 2>/dev/null", "r")) {
            char   buf[256];
            size_t n = fread(buf, 1, sizeof buf - 1, p);
            ::pclose(p);
            buf[n] = 0;
            said   = trimmed(buf);
            if (said.size() >= 2 && said.front() == '\'' && said.back() == '\'')
                said = said.substr(1, said.size() - 2);
        }
        return said;
    };
    std::string cache = os::env("XDG_CACHE_HOME");
    if (cache.empty() || cache[0] != '/')
        cache = os::known_folder(os::Folder::Home) + "/.cache";
    cache += "/filo";
    const std::string kept_at = cache + "/icon-theme";
    const auto        keep    = [cache, kept_at](const std::string& theme) {
        if (make_folders(cache))
            save_file(kept_at, theme + "\n", nullptr, false);
    };
    std::string kept;
    os::read_file(kept_at, kept, 4096);
    kept = trimmed(kept);
    while (!kept.empty() && (kept.back() == '\n' || kept.back() == '\r'))
        kept.pop_back();
    if (!kept.empty() && kept.find('/') == std::string::npos) {
        work::run("icons_linux: theme_name", [ask, keep, kept] {
            const std::string now = ask();
            if (!now.empty() && now != kept)
                keep(now);
        });
        return kept;
    }
    name = ask();
    if (!name.empty()) {
        keep(name);
        return name;
    }
    for (const char* file : { "/gtk-4.0/settings.ini", "/gtk-3.0/settings.ini" }) {
        each_ini(config + file, [&](const std::string&, const std::string& key, const std::string& value) {
            if (name.empty() && key == "gtk-icon-theme-name")
                name = value;
        });
        if (!name.empty())
            return name;
    }
    return std::string();
}

// The themes are found and the first pictures looked for on a thread of their
// own, started with the program: naming a picture (for_type, on the frame
// thread) waits for it only if a folder's rows are made before it is through.
std::mutex              g_ready_m;
std::condition_variable g_ready_cv;
bool                    g_ready  = false;
bool                    g_usable = false;   // the themes have a folder's or a file's picture

void find_themes()
{
    std::string name = theme_name();
    {
        std::lock_guard<std::mutex> lock(g_theme_m);
        const std::string           home = os::known_folder(os::Folder::Home);
        if (!home.empty())
            g_bases.push_back(home + "/.icons");
        for (const std::string& d : mime::data_dirs())
            g_bases.push_back(d + "/icons");
        // The chain: the theme, then what it inherits (each once, in the order
        // named), then the themes most desktops have, then hicolor.
        std::vector<std::string> todo;
        if (!name.empty())
            todo.push_back(name);
        for (const char* n : { "Adwaita", "breeze", "hicolor" })
            todo.push_back(n);
        for (size_t i = 0; i < todo.size(); ++i) {
            bool had = todo[i] == "hicolor" && i + 1 < todo.size();   // (that one last)
            for (const Theme* t : g_chain)
                had = had || t->name == todo[i];
            if (had)
                continue;
            Theme* t = theme(todo[i]);
            if (t->roots.empty())
                continue;
            g_chain.push_back(t);
            todo.insert(todo.begin() + (ptrdiff_t)i + 1, t->parents.begin(), t->parents.end());
        }
        const bool usable = !find_icon({ "folder", "inode-directory" }, 16).empty() ||
                            !find_icon({ "text-x-generic", "application-octet-stream", "unknown" }, 16).empty();
        std::lock_guard<std::mutex> ready(g_ready_m);
        g_usable = usable;
        g_ready  = true;
    }
    g_ready_cv.notify_all();
}

bool usable()
{
    std::unique_lock<std::mutex> lock(g_ready_m);
    g_ready_cv.wait(lock, [] { return g_ready; });
    return g_usable;
}

// ---- which pictures stand for what ---------------------------------------------------

const char* const kAnyFile[] = { "application-octet-stream", "application-x-generic", "unknown", "text-x-generic" };

void names_of_ext(const std::string& ext, std::vector<std::string>& out)
{
    if (ext.size() > 1)
        mime::icon_names(mime::of_ext(ext), out);
    out.insert(out.end(), std::begin(kAnyFile), std::end(kAnyFile));
}

void names_of_folder(std::vector<std::string>& out)
{
    out.push_back("folder");
    out.push_back("inode-directory");
}

// An SVG that is bytes (an AppImage's own picture: src/appicons.h): drawn by
// the desktop's reader, which takes a file -- one in memory only.
bool svg_pixels(const std::string& bytes, int want, std::vector<uint8_t>& rgba, int& width, int& height)
{
    const int fd = ::memfd_create("filo-icon", MFD_CLOEXEC);
    if (fd < 0)
        return false;
    const bool ok = ::write(fd, bytes.data(), bytes.size()) == (ssize_t)bytes.size() &&
                    load_scaled("/proc/self/fd/" + std::to_string(fd), want, rgba, width, height);
    ::close(fd);
    return ok;
}

// One item's: a folder the desktop knows, a volume, a launcher by the icon it
// names (`file`: a picture named by its path there), a file by its whole name.
void names_of_item(const std::string& path, std::vector<std::string>& out, std::string& file)
{
    if (path == shellfolder::kOverview) {
        out.push_back("computer");
        return;
    }
    if (path == shellfolder::kRecycleBin) {
        out.push_back("user-trash");
        return;
    }
    // A device, one of its storages, or a folder on one (Pinned, Recent).
    if (mtp::is_mtp(path)) {
        mtp::Where  w;
        mtp::Device d;
        mtp::split(path, w);
        if (!w.parts.empty()) {
            names_of_folder(out);
            return;
        }
        const bool known = mtp::device(w.device, d);
        if (known && w.storage && d.storages.size() > 1)
            out.push_back("media-flash");   // one storage of several: a card
        else if (known && d.kind == mtp::Kind::Camera)
            out.push_back("camera-photo");
        else if (known && d.kind == mtp::Kind::Player)
            out.push_back("multimedia-player");
        out.push_back("phone");
        out.push_back("drive-removable-media");
        return;
    }
    struct stat st;
    if (::stat(path.c_str(), &st) != 0)
        st.st_mode = 0;
    if (S_ISDIR(st.st_mode)) {
        static const struct
        {
            os::Folder  which;
            const char* name;
        } known[] = {
            { os::Folder::Home, "user-home" },           { os::Folder::Desktop, "user-desktop" },
            { os::Folder::Documents, "folder-documents" }, { os::Folder::Downloads, "folder-download" },
            { os::Folder::Pictures, "folder-pictures" },   { os::Folder::Music, "folder-music" },
            { os::Folder::Videos, "folder-videos" },
        };
        for (const auto& k : known)
            if (os::known_folder(k.which) == path)
                out.push_back(k.name);
        if (out.empty()) {
            // The tree's root, or another volume's.
            // (The volumes there are, kept for a few seconds: the kernel's
            // list of mounts was read through for every folder pictured.)
            bool volume = path == "/";
            if (!volume) {
                static std::mutex               m;
                static std::vector<std::string> kept;
                static uint64_t                 kept_at = 0;
                std::lock_guard<std::mutex>     g(m);
                const uint64_t                  now = os::ticks_ms();
                if (kept_at == 0 || now - kept_at > 3000) {
                    kept    = bridge::sys::roots();
                    kept_at = now ? now : 1;
                }
                for (const std::string& r : kept)
                    volume = volume || r == path;
            }
            if (volume) {
                if (path != "/")
                    out.push_back("drive-removable-media");
                out.push_back("drive-harddisk");
            }
        }
        names_of_folder(out);
        return;
    }
    const std::string leaf = path.substr(path.find_last_of('/') + 1);
    if (ends_with(leaf, ".desktop")) {
        std::string icon;
        each_ini(path, [&](const std::string& section, const std::string& key, const std::string& value) {
            if (icon.empty() && section == "Desktop Entry" && key == "Icon")
                icon = value;
        });
        if (!icon.empty() && icon[0] == '/')
            file = icon;
        else if (!icon.empty())
            out.push_back(icon);
    }
    const std::string type = mime::of_name(leaf);
    if (!type.empty())
        mime::icon_names(type, out);
    else if (st.st_mode & 0111)
        out.push_back("application-x-executable");
    out.insert(out.end(), std::begin(kAnyFile), std::end(kAnyFile));
}

bool provide(const char* id, int want_w, int want_h, std::vector<uint8_t>& rgba, int& width, int& height)
{
    std::string key;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        const auto                  it = g_keys.find(atoi(id));
        if (it == g_keys.end())
            return false;
        it->second.used = ++g_tick;
        key             = it->second.key;
    }
    if (!usable())
        return false;
    int want = want_w > want_h ? want_w : want_h;
    // The Icons view's picture: the item's thumbnail, or its icon at that size
    // (after a unit separator, what the file was when its row was made: not
    // its path).
    if (key[0] == 'h' || key[0] == 'H') {
        const size_t stamp = key.find('\x1f');
        if (stamp != std::string::npos)
            key.erase(stamp);
        if (want <= 0)
            want = 96;
        // A phone's or camera's item: the picture the device keeps of it,
        // else its kind's icon (it is no file the desktop could picture).
        const bool device = mtp::is_mtp(key.substr(1));
        if (device && key[0] == 'h' && devthumb::pixels(key.substr(1), rgba, width, height))
            return true;
        if (!device && key[0] == 'h' && thumbs::get(key.substr(1), want, rgba, width, height))
            return true;
        if (device)
            key = devthumb::kind_key(key.substr(1));
        else
            key[0] = 'i';
    }
    if (want <= 0)
        want = 16;
    std::vector<std::string> names;
    std::string              file;
    if (key == "t/")
        names_of_folder(names);
    else if (key[0] == 't')
        names_of_ext(key.substr(1), names);
    else {
        // Another system's program, or a program here with a launcher beside it:
        // its own picture, read out of the file -- or, of a launcher's, the
        // name the theme may know it by (src/appicons.h).
        std::string theme;
        if (key[0] == 'i' && key.size() > 1 && key[1] == '/' && appicons::pixels(key.substr(1), want, rgba, width, height, &theme))
            return true;
        if (!theme.empty() && theme[0] != '/')
            names.push_back(theme);
        names_of_item(key.substr(1), names, file);
    }
    if (!file.empty() && is_file(file) && load_file(file, want, rgba, width, height))
        return true;
    {
        std::lock_guard<std::mutex> lock(g_theme_m);
        file = find_icon(names, want);
    }
    return !file.empty() && load_file(file, want, rgba, width, height);
}

std::string lower(const char* s, int len)
{
    std::string out(s, (size_t)len);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return out;
}

} // namespace

void start()
{
    thumbs::set_loader(&load_scaled);
    appicons::set_svg_reader(&svg_pixels);
    dil::add_image_sized_provider("fxicon", &provide);
    work::run("icons_linux: start", [] { find_themes(); });
}

std::string for_type(const Char* ext, int len, bool folder)
{
    if (!usable())
        return std::string();   // Filo's own glyph
    return source_of(folder ? std::string("t/") : "t" + lower(ext, len));
}

std::string for_item(const PathStr& path, uint64_t)
{
    if (!usable())
        return std::string();
    return source_of("i" + path);
}

std::string for_thumb(const PathStr& path, bool thumbnail, uint64_t stamp)
{
    if (!usable())
        return std::string();
    return source_of((thumbnail ? "h" : "H") + path + '\x1f' + std::to_string(stamp));
}

// A launcher names its own picture; so may another system's program, or a
// program with a bare name (src/appicons.h).
bool own_icon(const Char* ext, int len) { return lower(ext, len) == ".desktop" || appicons::by_ext(ext, len); }

// (A folder says nothing of its own look in its attributes here; the ones the
// desktop knows are pictured where they are pinned: for_item.)
bool own_folder_icon(uint32_t) { return false; }

} // namespace icons
} // namespace fx

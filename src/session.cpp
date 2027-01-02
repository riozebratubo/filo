// Where the windows go -- see session.h.

#include "src/session.h"
#include "src/work.h"

#include "src/config.h"
#include "src/listing.h"
#include "src/ownfile.h"

#include "dil/json/dil_json.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"
#include "dil/support/dil_desktop.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace session {

namespace {

struct Closed
{
    fx::PathStr  folder;
    int          slot = 0;
    uint64_t    at   = 0;   // os::ticks_ms() when it closed
};

std::vector<Geo>          g_slots;      // by number, from 0; w == 0: never seen
std::vector<bool>         g_used;
std::vector<Geo>          g_closed;     // places windows closed at, the newest last
std::vector<Closed>       g_closing;    // this run's closes, in order
std::vector<fx::PathStr>  g_last;       // the last session's windows
int                       g_last_front = -1;   // ...and which was used last
int                       g_end_front  = -1;   // the number of the window used last, when the end's closes began
fx::PathStr               g_last_folder;
std::vector<fx::PathStr>  g_slot_folders;   // by window number: the folder it showed last
std::vector<fx::PathStr>  g_pins;          // the Pinned section, once the user changed it
bool                      g_pins_set = false;
// The folders gone to, newest first: the tree's Recent section and the palette.
std::vector<fx::PathStr>  g_recent;
const size_t              kMaxRecent = 50;

struct View
{
    fx::PathStr  folder;   // lower case
    int          mode = 0, size = 96;
};
struct Columns
{
    fx::PathStr      folder;   // lower case
    std::vector<int> pairs;    // field, width, field, width...
};
std::vector<Columns> g_columns;   // the newest last, as the views

struct Sort
{
    fx::PathStr  folder;   // lower case
    int          key        = 0;
    bool         descending = false;
};
std::vector<Sort> g_sorts;   // the newest last, as the views

std::vector<View> g_views;   // the newest last; the oldest go when there are too many
const size_t      kMaxViews = 3000;

fx::PathStr lowered(fx::PathStr s)
{
    os::name_key_low(s);
    return s;
}

// A folder's place in one of the lists above (newest last), looked up by its
// lower-case path: each folder gone to asked all three lists, a backward pass
// of string compares over up to 3,000 each. Made again only after a list
// changed (a view, a sort or columns set: far rarer than a folder gone to).
template <class T>
struct Index
{
    std::unordered_map<fx::PathStr, size_t> at;
    bool                                      dirty = true;

    // The entry for `key` in `list`, or nullptr.
    T* find(std::vector<T>& list, const fx::PathStr& key)
    {
        if (dirty) {
            at.clear();
            at.reserve(list.size());
            for (size_t i = 0; i < list.size(); ++i)
                at[list[i].folder] = i;   // a later one wins, as the backward pass had it
            dirty = false;
        }
        const auto it = at.find(key);
        return it == at.end() ? nullptr : &list[it->second];
    }
};
Index<View>    g_views_at;
Index<Columns> g_columns_at;
Index<Sort>    g_sorts_at;
dil::TimerHandle          g_save;

bool same_folder(const fx::PathStr& a, const fx::PathStr& b)
{
    return os::same_text(a, b);
}

fx::PathStr file() { return cfg::folder() + FX_SEP FX_T("session.json"); }
own::File   g_file;   // (what of it was read: src/ownfile.h)

dil::json::Value to_json(const Geo& g)
{
    dil::json::Value v = dil::json::object();
    v.set("x", dil::json::Value(g.x));
    v.set("y", dil::json::Value(g.y));
    v.set("width", dil::json::Value(g.w));
    v.set("height", dil::json::Value(g.h));
    v.set("placed", dil::json::Value(g.placed));
    v.set("maximized", dil::json::Value(g.maximized));
    v.set("tree", dil::json::Value(g.tree));
    v.set("treeWidth", dil::json::Value(g.tree_w));
    dil::json::Value cols = dil::json::array();
    for (int c : g.col)
        cols.push_back(dil::json::Value(c));
    v.set("columns", cols);
    dil::json::Value open = dil::json::array();
    for (const std::string& o : g.tree_open)
        open.push_back(dil::json::Value(o));
    v.set("treeOpen", open);
    return v;
}

Geo from_json(const dil::json::Value& v)
{
    Geo g;
    g.x         = (int)v["x"].to_int();
    g.y         = (int)v["y"].to_int();
    g.w         = (int)v["width"].to_int();
    g.h         = (int)v["height"].to_int();
    g.placed    = v["placed"].to_bool();
    g.maximized = v["maximized"].to_bool();
    g.tree      = v["tree"].to_bool(true);
    g.tree_w    = (int)v["treeWidth"].to_int();
    for (int c = 0; c < 3; ++c)
        g.col[c] = (int)v["columns"][c].to_int();
    for (const dil::json::Value& o : v["treeOpen"])
        if (o.is_string())
            g.tree_open.push_back(o.str());
    return g;
}

// Everything session.json holds, as it was at one moment: copied on the frame
// thread, made into text and written on a worker. With a few thousand folders'
// views, columns and sorts the file passes a megabyte, and it was made and
// written on the frame thread 700 ms after every folder change.
struct Snap
{
    std::vector<Geo>          slots, closed;
    std::vector<fx::PathStr>  last;
    int                       last_front = -1;
    fx::PathStr               last_folder;
    std::vector<fx::PathStr>  slot_folders;
    std::vector<View>         views;
    std::vector<Columns>      columns;
    std::vector<Sort>         sorts;
    bool                      pins_set = false;
    std::vector<fx::PathStr>  pins, recent;
    fx::PathStr               dir, file;   // cfg::folder(), and session.json in it
    uint64_t                  serial = 0;  // later snapshots have larger ones
};

uint64_t g_snap_serial = 0;

Snap snap()
{
    Snap s;
    s.slots       = g_slots;
    s.closed      = g_closed;
    s.last        = g_last;
    s.last_front  = g_last_front;
    s.last_folder = g_last_folder;
    s.slot_folders = g_slot_folders;
    s.views      = g_views;
    s.columns     = g_columns;
    s.sorts       = g_sorts;
    s.pins_set    = g_pins_set;
    s.pins        = g_pins;
    s.recent      = g_recent;
    s.dir         = cfg::folder();
    s.file        = file();
    s.serial      = ++g_snap_serial;
    return s;
}

// One write at a time, and never an older snapshot over a newer one (a worker
// that was slow to start, the last write at the end).
std::mutex g_write_lock;
uint64_t   g_written = 0;

void write(const Snap& s)
{
    dil::json::Value root  = dil::json::object();
    dil::json::Value slots = dil::json::array();
    for (const Geo& g : s.slots)
        slots.push_back(to_json(g));
    dil::json::Value closed = dil::json::array();
    for (const Geo& g : s.closed)
        closed.push_back(to_json(g));
    dil::json::Value last = dil::json::array();
    for (const fx::PathStr& f : s.last)
        last.push_back(dil::json::Value(narrow(f)));
    root.set("places", slots);
    root.set("closed", closed);
    root.set("lastWindows", last);
    root.set("lastFront", dil::json::Value(s.last_front));
    root.set("lastFolder", dil::json::Value(narrow(s.last_folder)));
    dil::json::Value slot_folders = dil::json::array();
    for (const fx::PathStr& f : s.slot_folders)
        slot_folders.push_back(dil::json::Value(narrow(f)));
    root.set("windowFolders", slot_folders);
    dil::json::Value views = dil::json::array();
    for (const View& v : s.views) {
        dil::json::Value o = dil::json::object();
        o.set("folder", dil::json::Value(narrow(v.folder)));
        o.set("view", dil::json::Value(v.mode));
        o.set("size", dil::json::Value(v.size));
        views.push_back(o);
    }
    root.set("views", views);
    dil::json::Value columns = dil::json::array();
    for (const Columns& c : s.columns) {
        dil::json::Value o     = dil::json::object();
        dil::json::Value pairs = dil::json::array();
        for (int v : c.pairs)
            pairs.push_back(dil::json::Value(v));
        o.set("folder", dil::json::Value(narrow(c.folder)));
        o.set("fields", pairs);
        columns.push_back(o);
    }
    root.set("columns", columns);
    dil::json::Value sorts = dil::json::array();
    for (const Sort& o : s.sorts) {
        dil::json::Value v = dil::json::object();
        v.set("folder", dil::json::Value(narrow(o.folder)));
        v.set("by", dil::json::Value(o.key));
        v.set("descending", dil::json::Value(o.descending));
        sorts.push_back(v);
    }
    root.set("sorts", sorts);
    if (s.pins_set) {
        dil::json::Value pins = dil::json::array();
        for (const fx::PathStr& f : s.pins)
            pins.push_back(dil::json::Value(narrow(f)));
        root.set("pins", pins);
    }
    dil::json::Value recent = dil::json::array();
    for (const fx::PathStr& f : s.recent)
        recent.push_back(dil::json::Value(narrow(f)));
    root.set("recent", recent);
    const std::string text = root.dump(2) + "\n";

    std::lock_guard<std::mutex> lock(g_write_lock);
    if (s.serial < g_written)
        return;   // a later one is on disk already
    g_written = s.serial;
    make_folders(s.dir);   // (the long form: SHCreateDirectoryEx stops at MAX_PATH)
    // (save_file: with session.json open in an editor the rename was refused,
    // without a word, and the last folder and the windows were never saved.)
    if (!g_file.may_write(s.file))
        return;   // (said in the log; the next save asks again)
    unsigned long err = 0;
    if (!save_file(s.file, text, &err))
        dil::log_info("filo", "session not saved: session.json could not be written (error %lu)", err);
}

void (*g_on_changed)() = nullptr;

void save_soon()
{
    g_save.cancel();
    g_save = dil::after(700, [] {
        if (g_on_changed)
            g_on_changed();
        // What there is now, copied here; made into text and written off the frame thread.
        auto s = std::make_shared<Snap>(snap());
        work::run("session: save_soon", [s] { write(*s); }, work::Kept);
    });
}

Geo sized()
{
    Geo g;
    g.w = cfg::i("win.width");
    g.h = cfg::i("win.height");
    g.tree = cfg::b("tree.show");
    return g;
}

// A window's place is its content's: this much above it is its title bar (dp).
const int kTitleBar = 32;

// A screen's work area in dp, the title bar's room taken off its top.
struct Area
{
    int l = 0, t = 0, r = 0, b = 0;
    explicit Area(const os::Rect& px)
    {
        const float s = dil::desktop::scale() > 0.0f ? dil::desktop::scale() : 1.0f;
        l = (int)((float)px.left / s);
        t = (int)((float)px.top / s) + kTitleBar;
        r = (int)((float)px.right / s);
        b = (int)((float)px.bottom / s);
    }
};

// `g` stepped off the bottom or the right of the screen `from` is on: at its
// top, or its left, again. (A dozen windows opened at once went out of sight.)
void step_back_in(Geo& g, const Geo& from)
{
    const float    s  = dil::desktop::scale() > 0.0f ? dil::desktop::scale() : 1.0f;
    const os::Rect at = { (int)((float)from.x * s), (int)((float)from.y * s), (int)((float)(from.x + from.w) * s),
                          (int)((float)(from.y + from.h) * s) };
    os::Rect       work;
    if (!os::work_area_near(at, work))
        return;
    const Area a(work);
    if (g.y + g.h > a.b)
        g.y = a.t;
    if (g.x + g.w > a.r)
        g.x = a.l;
}

// 0 stepped from the active window, 1 the centre of the mouse's screen, 2 over
// the active window. `size`: the size to give it.
Geo by_rule(int rule, const Geo* active, Geo size)
{
    Geo g       = size;
    g.maximized = false;
    if (rule != 1 && active && active->w > 0 && active->placed) {
        const int step = rule == 0 ? cfg::i("win.cascadeStep") : 0;
        g.x      = active->x + step;
        g.y      = active->y + step;
        g.w      = active->w;
        g.h      = active->h;
        g.tree   = active->tree;
        g.tree_w = active->tree_w;
        for (int c = 0; c < 3; ++c)
            g.col[c] = active->col[c];
        g.placed = true;
        if (step > 0)
            step_back_in(g, *active);
        return g;
    }
    // The centre; also where there is no window to go by. Left to the system,
    // that first one's place was not known until it was up, and the windows
    // opened with it had none to step from: they were all centred, one on another.
    os::Rect work;
    if (os::work_area_at_pointer(work)) {
        const Area a(work);
        g.x      = std::max(a.l, a.l + (a.r - a.l - g.w) / 2);
        g.y      = std::max(a.t, a.t + (a.b - a.t - g.h) / 2);
        g.placed = true;
    }
    return g;   // not placed: the system centres it
}

} // namespace

void load()
{
    // (Delete shared too: another Filo's save renames its file over this one.)
    std::string text;
    // Thousands of folders' views, columns and sorts pass a megabyte: 64 MB is "not a session file".
    // (One there that could not be read, or is not a session file, is put aside
    // before the first save writes over it: src/ownfile.h.)
    if (!g_file.read(file(), text, 64 << 20))
        return;
    dil::json::Value root;
    if (!dil::json::parse(text, root) || !root.is_object()) {
        g_file.not_ours();
        return;
    }
    for (const dil::json::Value& v : root["places"])
        g_slots.push_back(from_json(v));
    for (const dil::json::Value& v : root["closed"])
        g_closed.push_back(from_json(v));
    for (const dil::json::Value& v : root["lastWindows"])
        if (v.is_string())
            g_last.push_back(widen(v.str()));
    g_last_front = (int)root["lastFront"].to_int(-1);
    if (g_last_front >= (int)g_last.size())
        g_last_front = -1;
    g_last_folder = widen(root["lastFolder"].to_string());
    for (const dil::json::Value& v : root["windowFolders"])
        g_slot_folders.push_back(v.is_string() ? widen(v.str()) : fx::PathStr());
    for (const dil::json::Value& v : root["views"]) {
        View w;
        w.folder = widen(v["folder"].to_string());
        w.mode   = (int)v["view"].to_int();
        w.size   = (int)v["size"].to_int(96);
        // (As the window takes them, a hand edit's too: kept as written, a
        // view 7 or a size 9000 went back into the file at every save.)
        w.mode   = w.mode < 0 || w.mode > 2 ? 0 : w.mode;
        w.size   = w.size < 32 ? 32 : w.size > 256 ? 256 : w.size;
        if (!w.folder.empty())
            g_views.push_back(w);
    }
    for (const dil::json::Value& v : root["columns"]) {
        Columns c;
        c.folder = widen(v["folder"].to_string());
        for (const dil::json::Value& n : v["fields"])
            c.pairs.push_back((int)n.to_int());
        if (!c.folder.empty())
            g_columns.push_back(c);
    }
    for (const dil::json::Value& v : root["sorts"]) {
        Sort o;
        o.folder     = widen(v["folder"].to_string());
        o.key        = (int)v["by"].to_int();
        o.descending = v["descending"].to_bool();
        // (Every field a list can be sorted by, kLastField: held to the first
        // seven, a folder sorted by its marks or by a hash forgot it at each start.)
        if (!o.folder.empty() && o.key >= 0 && o.key <= kLastField)
            g_sorts.push_back(o);
    }
    if (root["pins"].is_array()) {
        g_pins_set = true;
        for (const dil::json::Value& v : root["pins"])
            if (v.is_string())
                g_pins.push_back(widen(v.str()));
    }
    for (const dil::json::Value& v : root["recent"])
        if (v.is_string() && g_recent.size() < kMaxRecent)
            g_recent.push_back(widen(v.str()));
}

// `item` (its folder set) made the newest of `list`, an older one of the same
// folder taken out, the oldest let go past kMaxViews.
template <class T>
void put_newest(std::vector<T>& list, Index<T>& index, T item)
{
    // The index kept up as it goes where that is one entry's change: a
    // column's width dragged writes the same folder at every move, and a
    // rebuild of the whole index (3,000 folders) each time was the cost.
    T* const was = index.find(list, item.folder);   // (made first, when out of date)
    if (was && was == &list.back()) {
        *was = std::move(item);   // the newest already: changed in place, nothing moves
        return;
    }
    if (!was && list.size() < kMaxViews) {
        index.at[item.folder] = list.size();   // a new one at the end: nothing moves either
        list.push_back(std::move(item));
        return;
    }
    if (was)
        list.erase(list.begin() + (ptrdiff_t)(was - list.data()));
    list.push_back(std::move(item));
    if (list.size() > kMaxViews)
        list.erase(list.begin());
    index.dirty = true;   // the others moved up a place
}

bool columns_of(const fx::PathStr& folder, std::vector<int>& field_width_pairs)
{
    const Columns* c = g_columns_at.find(g_columns, lowered(folder));
    if (!c)
        return false;
    field_width_pairs = c->pairs;
    return true;
}

void set_columns(const fx::PathStr& folder, const std::vector<int>& field_width_pairs)
{
    if (folder.empty())
        return;
    Columns c;
    c.folder = lowered(folder);
    c.pairs  = field_width_pairs;
    put_newest(g_columns, g_columns_at, std::move(c));
    save_soon();
}

bool sort_of(const fx::PathStr& folder, int& key, bool& descending)
{
    const Sort* o = g_sorts_at.find(g_sorts, lowered(folder));
    if (!o)
        return false;
    key        = o->key;
    descending = o->descending;
    return true;
}

void set_sort(const fx::PathStr& folder, int key, bool descending)
{
    if (folder.empty())
        return;
    Sort o;
    o.folder     = lowered(folder);
    o.key        = key;
    o.descending = descending;
    put_newest(g_sorts, g_sorts_at, std::move(o));
    save_soon();
}

void forget_layout(const fx::PathStr& folder)
{
    const fx::PathStr name = lowered(folder);
    for (size_t i = g_sorts.size(); i-- > 0;)
        if (g_sorts[i].folder == name)
            g_sorts.erase(g_sorts.begin() + (ptrdiff_t)i);
    for (size_t i = g_columns.size(); i-- > 0;)
        if (g_columns[i].folder == name)
            g_columns.erase(g_columns.begin() + (ptrdiff_t)i);
    g_sorts_at.dirty   = true;
    g_columns_at.dirty = true;
    save_soon();
}

bool view_of(const fx::PathStr& folder, int& mode, int& size)
{
    const View* v = g_views_at.find(g_views, lowered(folder));
    if (!v)
        return false;
    mode = v->mode;
    size = v->size;
    return true;
}

void set_view(const fx::PathStr& folder, int mode, int size)
{
    if (folder.empty())
        return;
    View v;
    v.folder = lowered(folder);
    v.mode   = mode;
    v.size   = size;
    put_newest(g_views, g_views_at, std::move(v));
    save_soon();
}

// The usual six until the user changes the pins: asked of Windows once, not
// at every look (each navigation, palette letter and menu asked all six).
const std::vector<fx::PathStr>& default_pins()
{
    static const std::vector<fx::PathStr> usual_pins = [] {
        std::vector<fx::PathStr> out;
        const os::Folder usual[] = { os::Folder::Desktop,  os::Folder::Documents, os::Folder::Downloads,
                                     os::Folder::Pictures, os::Folder::Music,     os::Folder::Videos };
        for (const os::Folder id : usual) {
            const fx::PathStr path = os::known_folder(id);
            if (!path.empty())
                out.push_back(path);
        }
        return out;
    }();
    return usual_pins;
}

// The pins now, without a copy.
const std::vector<fx::PathStr>& pin_list() { return g_pins_set ? g_pins : default_pins(); }

std::vector<fx::PathStr> pins() { return pin_list(); }

bool is_pinned(const fx::PathStr& folder)
{
    for (const fx::PathStr& f : pin_list())
        if (same_folder(f, folder))
            return true;
    return false;
}

void toggle_pin(const fx::PathStr& folder)
{
    if (folder.empty())
        return;
    // From here on the list is the user's own.
    g_pins     = pins();
    g_pins_set = true;
    bool was   = false;
    for (size_t i = 0; i < g_pins.size(); ++i)
        if (same_folder(g_pins[i], folder)) {
            g_pins.erase(g_pins.begin() + (ptrdiff_t)i);
            was = true;
            break;
        }
    if (!was)
        g_pins.push_back(folder);
    save_soon();
}

void move_pin(int from, int to)
{
    g_pins     = pins();
    g_pins_set = true;
    const int n = (int)g_pins.size();
    if (to < 0)
        to = 0;
    if (to >= n)
        to = n - 1;
    if (from < 0 || from >= n || from == to)
        return;
    fx::PathStr f = g_pins[(size_t)from];
    g_pins.erase(g_pins.begin() + from);
    g_pins.insert(g_pins.begin() + to, f);
    save_soon();
}

void pin_at(const fx::PathStr& folder, int at)
{
    if (folder.empty())
        return;
    g_pins     = pins();
    g_pins_set = true;
    for (size_t i = 0; i < g_pins.size(); ++i)
        if (same_folder(g_pins[i], folder)) {
            g_pins.erase(g_pins.begin() + (ptrdiff_t)i);
            break;
        }
    if (at < 0 || at > (int)g_pins.size())
        at = (int)g_pins.size();
    g_pins.insert(g_pins.begin() + at, folder);
    save_soon();
}

namespace {

// A path without its last '\' (a drive's root keeps it).
fx::PathStr trimmed(fx::PathStr s)
{
    while (s.size() > fx::kRootLen && s.back() == fx::kSep)
        s.pop_back();
    return s;
}

// The records of `list` whose folder moved, at their new place (lower case).
// One record a folder: where the moved one meets an old record already at the
// new path (a folder that was there once), the moved one stays; else the newest.
template <class T, class Now>
bool rekey(std::vector<T>& list, Index<T>& index, const Now& now_of)
{
    std::vector<uint8_t> moved(list.size(), 0);
    bool                 any = false;
    for (size_t i = 0; i < list.size(); ++i) {
        const fx::PathStr now = now_of(list[i].folder);
        if (now.empty())
            continue;
        list[i].folder = lowered(now);
        moved[i]       = 1;
        any            = true;
    }
    if (!any)
        return false;
    std::unordered_set<fx::PathStr> moved_keys, kept;
    for (size_t i = 0; i < list.size(); ++i)
        if (moved[i])
            moved_keys.insert(list[i].folder);
    std::vector<T> out;
    out.reserve(list.size());
    for (size_t i = list.size(); i-- > 0;) {
        if (!moved[i] && moved_keys.count(list[i].folder))
            continue;
        if (!kept.insert(list[i].folder).second)
            continue;
        out.push_back(std::move(list[i]));
    }
    std::reverse(out.begin(), out.end());
    list.swap(out);
    index.dirty = true;
    return true;
}

} // namespace

void paths_moved(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& pairs, bool& pins, bool& recent)
{
    pins = recent = false;
    // Lower-case old path -> where it is now. (Never a drive's root.)
    std::unordered_map<fx::PathStr, fx::PathStr> to_of;
    for (const auto& pr : pairs) {
        fx::PathStr from = lowered(trimmed(pr.first));
        if (from.size() <= fx::kRootLen || pr.second.empty())
            continue;
        to_of[std::move(from)] = trimmed(pr.second);
    }
    if (to_of.empty())
        return;
    // Where `path` is now: the deepest folder of it (or it) that moved, with
    // the rest of it after; "" when nothing it is in moved. One look-up a
    // folder of it -- not every record against every pair (a batch rename of
    // thousands, the session's thousands of records).
    auto now_of = [&](const fx::PathStr& path) -> fx::PathStr {
        const fx::PathStr low = lowered(path);    // (the same length: the rest is cut from `path`)
        for (size_t cut = low.size(); cut > 0;) {
            const auto it = to_of.find(low.substr(0, cut));
            if (it != to_of.end())
                return it->second + path.substr(cut);
            const size_t up = low.find_last_of(fx::kSep, cut - 1);
            if (up == fx::PathStr::npos)
                break;
            cut = up;
        }
        return fx::PathStr();
    };
    // A list of paths (pins, Recent): each moved one where it is now, the
    // first of two that are one folder now kept -- with `once` (two windows
    // of the last session may show one folder).
    auto follow = [&](std::vector<fx::PathStr>& list, bool once) {
        bool any = false;
        for (fx::PathStr& p : list) {
            fx::PathStr now = now_of(p);
            if (!now.empty()) {
                p   = std::move(now);
                any = true;
            }
        }
        if (!any || !once)
            return any;
        std::vector<fx::PathStr> out;
        for (const fx::PathStr& p : list) {
            bool twice = false;
            for (const fx::PathStr& o : out)
                twice = twice || same_folder(o, p);
            if (!twice)
                out.push_back(p);
        }
        list.swap(out);
        return true;
    };
    bool changed = false;
    {
        std::vector<fx::PathStr> list = pin_list();
        if (follow(list, true)) {
            g_pins     = std::move(list);
            g_pins_set = true;
            pins       = true;
            changed    = true;
        }
    }
    if (follow(g_recent, true)) {
        recent  = true;
        changed = true;
    }
    changed = follow(g_last, false) || changed;
    changed = follow(g_slot_folders, false) || changed;
    {
        const fx::PathStr now = now_of(g_last_folder);
        if (!now.empty()) {
            g_last_folder = now;
            changed       = true;
        }
    }
    changed = rekey(g_views, g_views_at, now_of) || changed;
    changed = rekey(g_columns, g_columns_at, now_of) || changed;
    changed = rekey(g_sorts, g_sorts_at, now_of) || changed;
    if (changed)
        save_soon();
}

std::vector<fx::PathStr> recents() { return g_recent; }

bool add_recent(const fx::PathStr& folder)
{
    if (folder.empty())
        return false;
    if (!g_recent.empty() && same_folder(g_recent.front(), folder))
        return false;   // already the newest: nothing changed
    for (size_t i = 0; i < g_recent.size(); ++i)
        if (same_folder(g_recent[i], folder)) {
            g_recent.erase(g_recent.begin() + (ptrdiff_t)i);
            break;
        }
    g_recent.insert(g_recent.begin(), folder);
    if (g_recent.size() > kMaxRecent)
        g_recent.resize(kMaxRecent);
    save_soon();
    return true;
}

void forget_recent(const fx::PathStr& folder)
{
    for (size_t i = 0; i < g_recent.size(); ++i)
        if (same_folder(g_recent[i], folder)) {
            g_recent.erase(g_recent.begin() + (ptrdiff_t)i);
            save_soon();
            return;
        }
}

int take_slot()
{
    for (size_t i = 0; i < g_used.size(); ++i)
        if (!g_used[i]) {
            g_used[i] = true;
            return (int)i;
        }
    g_used.push_back(true);
    return (int)g_used.size() - 1;
}

Geo place(int slot, const Geo* active)
{
    const int how      = cfg::i("win.placement");
    const int fallback = cfg::i("win.fallback");
    if (how == 0) {   // numbered places
        if (slot >= 0 && slot < (int)g_slots.size() && g_slots[(size_t)slot].w > 0)
            return g_slots[(size_t)slot];
        return by_rule(fallback, active, sized());
    }
    if (how == 1) {   // where a window was last closed
        if (!g_closed.empty()) {
            const Geo g = g_closed.back();
            g_closed.pop_back();
            save_soon();
            return g;
        }
        return by_rule(fallback, active, sized());
    }
    return by_rule(how - 2, active, sized());
}

void zoom_geo(Geo& g, double k)
{
    if (g.w <= 0)
        return;   // never seen
    g.x = (int)std::lround(g.x * k);
    g.y = (int)std::lround(g.y * k);
    g.w = std::max(1, (int)std::lround(g.w * k));
    g.h = std::max(1, (int)std::lround(g.h * k));
}

void zoomed(double k)
{
    for (Geo& g : g_slots)
        zoom_geo(g, k);
    for (Geo& g : g_closed)
        zoom_geo(g, k);
    save_soon();
}

void update(int slot, const Geo& g)
{
    if (slot < 0 || g.w <= 0)
        return;
    if ((int)g_slots.size() <= slot)
        g_slots.resize((size_t)slot + 1);
    g_slots[(size_t)slot] = g;
    save_soon();
}

void release(int slot, const Geo& g, const fx::PathStr& folder, int front)
{
    if (slot >= 0 && slot < (int)g_used.size())
        g_used[(size_t)slot] = false;
    if (g.w > 0) {
        g_closed.push_back(g);
        if (g_closed.size() > 16)
            g_closed.erase(g_closed.begin());
    }
    Closed c;
    c.folder = folder;
    c.slot   = slot;
    c.at     = os::ticks_ms();
    // The first close of what may be the end (none within five seconds before).
    if (g_closing.empty() || c.at - g_closing.back().at > 5000)
        g_end_front = front;
    // end() takes only those closed within five seconds of the last: those
    // older than a minute are let go here (every window closed in a run was
    // kept until Filo ended).
    g_closing.erase(std::remove_if(g_closing.begin(), g_closing.end(),
                                   [&](const Closed& o) { return c.at - o.at > 60000; }),
                    g_closing.end());
    g_closing.push_back(c);
    save_soon();
}

void end()
{
    // The last session: the windows closed within a few seconds of the last
    // one (closed together: a shutdown, "close all"), in their numbers' order.
    g_last.clear();
    if (!g_closing.empty()) {
        const uint64_t       final = g_closing.back().at;
        std::vector<Closed>   kept;
        for (const Closed& c : g_closing)
            if (final - c.at <= 5000)
                kept.push_back(c);
        std::stable_sort(kept.begin(), kept.end(), [](const Closed& a, const Closed& b) { return a.slot < b.slot; });
        g_last_front = -1;
        for (const Closed& c : kept) {
            if (c.slot == g_end_front)
                g_last_front = (int)g_last.size();
            g_last.push_back(c.folder);
        }
    }
    g_save.cancel();
    write(snap());   // here and now: Filo may end right after
}

std::vector<fx::PathStr> last_windows() { return g_last; }
int                      last_front() { return g_last_front; }

fx::PathStr last_folder() { return g_last_folder; }

void set_last_folder(const fx::PathStr& folder)
{
    if (folder == g_last_folder)
        return;
    g_last_folder = folder;
    save_soon();
}

fx::PathStr slot_folder(int slot)
{
    return slot >= 0 && slot < (int)g_slot_folders.size() ? g_slot_folders[(size_t)slot] : fx::PathStr();
}

void set_slot_folder(int slot, const fx::PathStr& folder)
{
    if (slot < 0 || folder.empty() || folder == slot_folder(slot))
        return;
    if ((int)g_slot_folders.size() <= slot)
        g_slot_folders.resize((size_t)slot + 1);
    g_slot_folders[(size_t)slot] = folder;
    save_soon();
}

void on_changed(void (*fn)()) { g_on_changed = fn; }

} // namespace session
} // namespace fx

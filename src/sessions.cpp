// Saved sessions -- see sessions.h.

#include "src/sessions.h"

#include "src/bridge.h"
#include "src/config.h"
#include "src/listing.h"

#include "dil/json/dil_json.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"
#include "dil/support/dil_desktop.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace fx {
namespace sessions {

namespace {

struct Win
{
    std::wstring path;
    session::Geo geo;   // x, y, w, h, placed, maximized: what a session keeps of a window
    bool         minimized = false;
};

struct Saved
{
    int              id  = 0;       // for good: what "loaded" names (its place in the list moves)
    bool             def = false;   // Default: always there, never deleted
    std::string      name;
    int64_t          at = 0;        // when it was saved: a FILETIME's ticks, UTC
    std::vector<Win> wins;
    int              front = -1;    // the window of `wins` used last; -1: not known
};

// The windows open now, as a session keeps them, and which of them was used last.
struct Now
{
    std::vector<Win> wins;
    int              front = -1;
};

// A window closed this run: the end keeps those closed together.
struct Closed
{
    int          slot = 0;
    Win          win;
    ULONGLONG    at = 0;
};

std::vector<Saved>            g_list;
int                           g_next_id     = 1;
int                           g_loaded      = 0;   // the loaded session's id; 0: none
int                           g_last_loaded = 0;   // the one loaded last, kept in the file for the next start
std::vector<Closed>           g_closing;
int                           g_end_front = -1;   // the number of the window used last, when the end's closes began
// The windows a load closed (load_session): their numbers, and when. Their
// closes are no end's: Filo quit within five seconds of loading a session
// kept the OLD session's windows in the new one too (end() takes every close
// of the last five seconds).
std::vector<std::pair<int, ULONGLONG>> g_swapped_out;
dil::TimerHandle              g_auto;
dil::VecModel<ui::SessionRow> g_rows;
int                           g_open_serial = 0;

std::wstring file() { return cfg::folder() + L"\\sessions.json"; }

bool enabled() { return cfg::b("sessions.enabled"); }
bool auto_on() { return enabled() && cfg::b("sessions.autoSave"); }

int64_t now_ticks()
{
    FILETIME ft{};
    ::GetSystemTimeAsFileTime(&ft);
    return (int64_t)(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
}

int index_of(int id)
{
    for (size_t i = 0; i < g_list.size(); ++i)
        if (g_list[i].id == id)
            return (int)i;
    return -1;
}

Saved* loaded() { const int i = index_of(g_loaded); return i < 0 ? nullptr : &g_list[(size_t)i]; }

int default_id()
{
    for (const Saved& s : g_list)
        if (s.def)
            return s.id;
    return 0;
}

bool valid(int index) { return index >= 0 && index < (int)g_list.size(); }

// A name typed, without the spaces around it.
std::string trimmed(std::string s)
{
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
        s.pop_back();
    size_t lead = 0;
    while (lead < s.size() && (s[lead] == ' ' || s[lead] == '\t'))
        ++lead;
    return s.substr(lead);
}

// The lists the menu and the Manage window show, made again from g_list.
void publish()
{
    std::vector<ui::SessionRow> rows;
    std::vector<std::string>    labels;
    for (const Saved& s : g_list) {
        ui::SessionRow r;
        r.name    = s.name;
        r.when    = bridge::time_text(s.at);
        r.windows = s.wins.size() == 1 ? std::string("1 window") : std::to_string(s.wins.size()) + " windows";
        r.fixed   = s.def;
        r.loaded  = s.id == g_loaded;
        for (const Win& w : s.wins) {   // the folders, for a tooltip: one a line
            if (!r.folders.empty())
                r.folders += "\n";
            r.folders += narrow(w.path);
        }
        std::string label = s.name;
        if (r.loaded)
            label += " (loaded)";
        if (!r.when.empty())
            label += "  —  " + r.when;
        labels.push_back(menu_safe(label));   // (menu items: a name's '&' kept)
        rows.push_back(std::move(r));
    }
    g_rows.assign(std::move(rows));
    ui::Sess::set_labels(labels);
    ui::Sess::set_count((int)g_list.size());
    ui::Sess::set_loaded(index_of(g_loaded));
    ui::Sess::set_enabled(enabled());
    ui::Sess::set_autoSave(cfg::b("sessions.autoSave"));
}

void write()
{
    dil::json::Value root     = dil::json::object();
    dil::json::Value sessions = dil::json::array();
    for (const Saved& s : g_list) {
        dil::json::Value o = dil::json::object();
        o.set("id", dil::json::Value(s.id));
        if (s.def)
            o.set("default", dil::json::Value(true));
        o.set("name", dil::json::Value(s.name));
        o.set("saved", dil::json::Value((long long)s.at));
        dil::json::Value wins = dil::json::array();
        for (const Win& w : s.wins) {
            dil::json::Value v = dil::json::object();
            v.set("path", dil::json::Value(narrow(w.path)));
            v.set("x", dil::json::Value(w.geo.x));
            v.set("y", dil::json::Value(w.geo.y));
            v.set("width", dil::json::Value(w.geo.w));
            v.set("height", dil::json::Value(w.geo.h));
            v.set("placed", dil::json::Value(w.geo.placed));
            v.set("maximized", dil::json::Value(w.geo.maximized));
            v.set("minimized", dil::json::Value(w.minimized));
            wins.push_back(v);
        }
        o.set("windows", wins);
        o.set("front", dil::json::Value(s.front));
        sessions.push_back(o);
    }
    root.set("loaded", dil::json::Value(g_last_loaded));
    root.set("sessions", sessions);
    const std::string text = root.dump(2) + "\n";
    make_folders(cfg::folder());   // (the long form: SHCreateDirectoryEx stops at MAX_PATH)
    unsigned long err = 0;
    if (!save_file(file(), text, &err))
        dil::log_info("filo", "sessions not saved: sessions.json could not be written (error %lu)", err);
}

// The changes kept, and shown.
void changed()
{
    write();
    publish();
}

void set_loaded(int id)
{
    g_loaded = id;
    if (id)
        g_last_loaded = id;
}

// The open windows, as a session keeps them.
Now open_wins()
{
    Now        now;
    const int  front = bridge::front_slot();
    for (const bridge::OpenPlace& o : bridge::open_places()) {
        if (o.path.empty())
            continue;
        Win w;
        w.path          = o.path;
        w.geo.x         = o.geo.x;
        w.geo.y         = o.geo.y;
        w.geo.w         = o.geo.w;
        w.geo.h         = o.geo.h;
        w.geo.placed    = o.geo.placed;
        w.geo.maximized = o.geo.maximized;
        w.minimized     = o.minimized;
        if (o.slot == front)
            now.front = (int)now.wins.size();
        now.wins.push_back(w);
    }
    return now;
}

bool same_wins(const std::vector<Win>& a, const std::vector<Win>& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const session::Geo &g = a[i].geo, &h = b[i].geo;
        if (::CompareStringOrdinal(a[i].path.c_str(), -1, b[i].path.c_str(), -1, TRUE) != CSTR_EQUAL ||
            g.x != h.x || g.y != h.y || g.w != h.w || g.h != h.h || g.placed != h.placed || g.maximized != h.maximized ||
            a[i].minimized != b[i].minimized)
            return false;
    }
    return true;
}

// The loaded session made the windows open now (none open: left as it is).
void save_loaded_now()
{
    g_auto.cancel();
    Saved* s = loaded();
    if (!s)
        return;
    Now now = open_wins();
    if (now.wins.empty() || (same_wins(now.wins, s->wins) && now.front == s->front))
        return;
    s->wins  = std::move(now.wins);
    s->front = now.front;
    s->at    = now_ticks();
    changed();
}

// A place whose title bar is on no screen now (its monitor unplugged, the
// screens arranged otherwise): moved onto the nearest screen's work area,
// its size kept (made smaller only where the screen is). In dp, as a
// window's place is (session.h).
session::Geo onto_screen(session::Geo g)
{
    if (!g.placed || g.w <= 0 || g.h <= 0)
        return g;
    const float s = dil::desktop::scale() > 0.0f ? dil::desktop::scale() : 1.0f;
    // The title bar's strip: what has to be on a screen for the window to be moved by hand.
    const int  strip = 32;
    const RECT bar   = { (LONG)((float)g.x * s), (LONG)((float)g.y * s), (LONG)((float)(g.x + g.w) * s),
                         (LONG)((float)(g.y + strip) * s) };
    MONITORINFO mi{ sizeof mi };
    if (!::GetMonitorInfoW(::MonitorFromRect(&bar, MONITOR_DEFAULTTONEAREST), &mi))
        return g;
    const int l = (int)((float)mi.rcWork.left / s), t = (int)((float)mi.rcWork.top / s);
    const int r = (int)((float)mi.rcWork.right / s), b = (int)((float)mi.rcWork.bottom / s);
    // Enough of the bar on that screen to take hold of: kept where it is.
    const int seen_w = std::min(g.x + g.w, r) - std::max(g.x, l);
    const int seen_h = std::min(g.y + strip, b) - std::max(g.y, t);
    if (seen_w >= std::min(120, g.w) && seen_h >= strip / 2)
        return g;
    g.w = std::min(g.w, r - l);
    g.h = std::min(g.h, b - t);
    g.x = std::max(l, std::min(g.x, r - g.w));
    g.y = std::max(t, std::min(g.y, b - g.h));
    return g;
}

// Session `index`'s windows asked for -- minimised as they were, the one
// used last made the active window -- as paths new_pane() takes (`asked`)
// or asked for at once. One with none opens one window at the Start folder.
// All of them minimised, the one used last opens as it was before (Filo is
// seen to be there).
std::vector<std::string> wins_of(int index, bool ask)
{
    // (Copied, once: a window made at once could change the list under the loop.)
    const Saved             s    = g_list[(size_t)index];
    const std::vector<Win>& wins = s.wins;
    std::vector<std::string> out;
    if (wins.empty()) {
        if (ask)
            bridge::request_window(std::string());
        return out;
    }
    bool all_min = true;
    for (const Win& w : wins)
        all_min = all_min && w.minimized;
    // Not known (a file of before, or no window was ever in front): the last one.
    const int front = s.front >= 0 && s.front < (int)wins.size() ? s.front : (int)wins.size() - 1;
    for (size_t i = 0; i < wins.size(); ++i) {
        const bool is_front = (int)i == front;
        const bool minimized = wins[i].minimized && !(all_min && is_front);
        if (ask)
            bridge::request_placed(wins[i].path, onto_screen(wins[i].geo), minimized, is_front);
        else
            out.push_back(bridge::placed_request(wins[i].path, onto_screen(wins[i].geo), minimized, is_front));
    }
    return out;
}

void open_wins_of(int index) { wins_of(index, true); }

} // namespace

void load()
{
    g_list.clear();
    // (Delete shared too: another Filo's save renames its file over this one.)
    HANDLE h = ::CreateFileW(long_path(file()).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        std::string   text;
        LARGE_INTEGER size{};
        if (::GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < (16 << 20)) {
            text.resize((size_t)size.QuadPart);
            DWORD got = 0;
            if (!::ReadFile(h, &text[0], (DWORD)text.size(), &got, nullptr))
                got = 0;
            text.resize(got);
        }
        ::CloseHandle(h);
        dil::json::Value root;
        if (!text.empty() && dil::json::parse(text, root)) {
            // (The first sessions.json was the list alone.)
            const dil::json::Value& list = root.is_array() ? root : root["sessions"];
            if (root.is_object())
                g_last_loaded = (int)root["loaded"].to_int();
            for (const dil::json::Value& o : list) {
                Saved s;
                s.id   = (int)o["id"].to_int();
                s.def  = o["default"].to_bool();
                s.name = o["name"].to_string();
                s.at   = o["saved"].to_int();
                for (const dil::json::Value& v : o["windows"]) {
                    Win w;
                    w.path          = widen(v["path"].to_string());
                    w.geo.x         = (int)v["x"].to_int();
                    w.geo.y         = (int)v["y"].to_int();
                    w.geo.w         = (int)v["width"].to_int();
                    w.geo.h         = (int)v["height"].to_int();
                    w.geo.placed    = v["placed"].to_bool();
                    w.geo.maximized = v["maximized"].to_bool();
                    w.minimized     = v["minimized"].to_bool();
                    if (!w.path.empty())
                        s.wins.push_back(w);
                }
                s.front = (int)o["front"].to_int(-1);
                if (s.front >= (int)s.wins.size())
                    s.front = -1;
                // Default may be empty; another session with no windows is nothing.
                if (s.def || !s.wins.empty())
                    g_list.push_back(std::move(s));
            }
        }
    }
    // Ids: each one once (a hand edit, the first file had none).
    for (Saved& s : g_list)
        g_next_id = std::max(g_next_id, s.id + 1);
    std::vector<int> seen;
    for (Saved& s : g_list) {
        if (s.id <= 0 || std::find(seen.begin(), seen.end(), s.id) != seen.end())
            s.id = g_next_id++;
        seen.push_back(s.id);
    }
    // Default: always there, one of them.
    bool had_default = false;
    for (Saved& s : g_list) {
        s.def       = s.def && !had_default;
        had_default = had_default || s.def;
    }
    if (!had_default) {
        Saved d;
        d.id   = g_next_id++;
        d.def  = true;
        d.name = "Default";
        d.at   = now_ticks();
        g_list.insert(g_list.begin(), std::move(d));
    }
    if (index_of(g_last_loaded) < 0)
        g_last_loaded = default_id();
    // The last loaded is loaded again where its windows are what Filo starts
    // with (When Filo starts); otherwise Default is. Some session is always
    // loaded, so auto-save always has one to follow (none loaded, it did
    // nothing at all with the Start folder start choice).
    set_loaded(start_choice() == 2 ? g_last_loaded : default_id());
    publish();
}

int start_choice()
{
    // Sessions on: the Sessions page's When Filo starts; off, General's
    // (whose session choice then starts as one window at the Start folder).
    if (enabled())
        return cfg::i("sessions.start");
    const int how = cfg::i("start.windows");
    return how == 2 ? 0 : how;
}

void retext()
{
    if (!auto_on())
        g_auto.cancel();
    if (!loaded())
        set_loaded(default_id());
    publish();
}

std::vector<std::string> start_windows()
{
    const int i = index_of(g_loaded);
    return i < 0 ? std::vector<std::string>() : wins_of(i, false);
}

std::string next_name()
{
    // "Session N": one more than the highest such name there is.
    int top = (int)g_list.size() - 1;   // (not counting Default)
    for (const Saved& s : g_list) {
        // (The whole name: "Session 2024 trip" is no number 2024 -- the next
        // new one was "Session 2025".)
        int n = 0, used = 0;
        if (std::sscanf(s.name.c_str(), "Session %d%n", &n, &used) == 1 && (size_t)used == s.name.size() && n > top &&
            n < 1000000)   // (and not one past INT_MAX)
            top = n;
    }
    return "Session " + std::to_string(top + 1);
}

void save(const std::string& name)
{
    if (!enabled())
        return;
    Saved s;
    s.id   = g_next_id++;
    s.name = trimmed(name);
    if (s.name.empty())
        s.name = next_name();
    s.at = now_ticks();
    Now now = open_wins();
    s.wins  = std::move(now.wins);
    s.front = now.front;
    if (s.wins.empty())
        return;
    g_auto.cancel();
    set_loaded(s.id);
    g_list.push_back(std::move(s));
    changed();
}

void add(int index)
{
    if (enabled() && valid(index))
        open_wins_of(index);
}

bool unsaved_ask()
{
    if (!enabled() || auto_on() || cfg::i("sessions.unsaved") != 1)
        return false;
    const Saved* s = loaded();
    return s && !same_wins(open_wins().wins, s->wins);
}

bool needs_ask(int index) { return valid(index) && unsaved_ask(); }

void exit_all()
{
    // Every window closed in one go: the end keeps them all (window_closed(), end()).
    for (int pane : bridge::open_panes())
        bridge::close_window(pane);
}

void save_loaded() { save_loaded_now(); }

void load_session(int index)
{
    if (!enabled() || !valid(index))
        return;
    // The session loaded until now keeps its windows as they are, with auto-save on.
    if (auto_on())
        save_loaded_now();
    g_auto.cancel();
    // The new windows first, then the old ones closed: one of those is never
    // the last window (which would end Filo, or ask about running jobs).
    const std::vector<int> old = bridge::open_panes();
    set_loaded(g_list[(size_t)index].id);
    g_closing.clear();
    {
        const ULONGLONG at = ::GetTickCount64();
        for (const bridge::OpenPlace& o : bridge::open_places())
            g_swapped_out.push_back({ o.slot, at });
    }
    changed();
    open_wins_of(index);
    for (int pane : old)
        bridge::close_window(pane);
}

void rename(int index, const std::string& typed)
{
    const std::string name = trimmed(typed);
    if (!valid(index) || name.empty() || g_list[(size_t)index].name == name)
        return;
    g_list[(size_t)index].name = name;
    changed();
}

void move(int index, int by)
{
    const int to = index + by;
    if (!valid(index) || !valid(to) || by == 0)
        return;
    Saved s = std::move(g_list[(size_t)index]);
    g_list.erase(g_list.begin() + index);
    g_list.insert(g_list.begin() + to, std::move(s));
    changed();
}

void remove(int index)
{
    if (!valid(index) || g_list[(size_t)index].def)
        return;
    const int id = g_list[(size_t)index].id;
    g_list.erase(g_list.begin() + index);
    // The loaded one gone: Default is loaded (nothing opens or closes).
    if (g_loaded == id)
        set_loaded(default_id());
    if (g_last_loaded == id)
        g_last_loaded = default_id();
    changed();
}

void set_auto_save(bool on) { cfg::set_bool("sessions.autoSave", on, "Sessions menu"); }

void manage() { ui::Sess::set_openSerial(++g_open_serial); }

void windows_changed()
{
    if (!auto_on() || !loaded())
        return;
    g_auto.cancel();
    g_auto = dil::after(1200, [] { save_loaded_now(); });
}

void window_closed(int slot, const std::wstring& path, const session::Geo& g, bool minimized, bool others)
{
    Closed c;
    c.slot          = slot;
    c.win.path      = path;
    c.win.geo.x     = g.x;
    c.win.geo.y     = g.y;
    c.win.geo.w     = g.w;
    c.win.geo.h     = g.h;
    c.win.geo.placed    = g.placed;
    c.win.geo.maximized = g.maximized;
    c.win.minimized     = minimized;
    c.at            = ::GetTickCount64();
    // Closed by a load (its close may come a little later): not the end's.
    // (Ten seconds at most: a number a later window takes again is its own.)
    g_swapped_out.erase(std::remove_if(g_swapped_out.begin(), g_swapped_out.end(),
                                       [&](const std::pair<int, ULONGLONG>& s) { return c.at - s.second > 10000; }),
                        g_swapped_out.end());
    for (auto it = g_swapped_out.begin(); it != g_swapped_out.end(); ++it)
        if (it->first == slot) {
            g_swapped_out.erase(it);
            if (others)
                windows_changed();
            return;
        }
    // The first close of what may be the end (none within five seconds
    // before): the window used last, while every window is still on screen.
    if (g_closing.empty() || c.at - g_closing.back().at > 5000)
        g_end_front = bridge::front_slot(true);
    g_closing.erase(std::remove_if(g_closing.begin(), g_closing.end(), [&](const Closed& o) { return c.at - o.at > 60000; }),
                    g_closing.end());
    g_closing.push_back(c);
    // One closed while others stay: it drops out of the session.
    if (others)
        windows_changed();
}

void end()
{
    g_auto.cancel();
    Saved* s = loaded();
    if (!auto_on() || !s || g_closing.empty())
        return;
    // The windows closed together at the end (within a few seconds of the
    // last one: Filo closed, a shutdown), in their numbers' order, as
    // session::end() takes them for "the windows closed last".
    const ULONGLONG     final = g_closing.back().at;
    std::vector<Closed> kept;
    for (const Closed& c : g_closing)
        if (final - c.at <= 5000 && !c.win.path.empty())
            kept.push_back(c);
    std::stable_sort(kept.begin(), kept.end(), [](const Closed& a, const Closed& b) { return a.slot < b.slot; });
    std::vector<Win> wins;
    int              front = -1;
    for (const Closed& c : kept) {
        if (c.slot == g_end_front)
            front = (int)wins.size();
        wins.push_back(c.win);
    }
    if (wins.empty() || (same_wins(wins, s->wins) && front == s->front))
        return;
    s->wins  = std::move(wins);
    s->front = front;
    s->at    = now_ticks();
    write();
}

dil::Model<ui::SessionRow>* rows() { return &g_rows; }

} // namespace sessions
} // namespace fx

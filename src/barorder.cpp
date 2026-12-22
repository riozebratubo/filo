// The top bar's arrangement -- see barorder.h.

#include "src/barorder.h"

#include "src/config.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace bar {

namespace {

// The built-in pieces in the default order: today's bar. A "div" is a divider.
const char* const kDefault[] = {
    "tree", "back", "forward", "up", "path", "pin", "search", "view", "sort", "refresh", "div",
    "newFolder", "newFile", "rename", "delete", "div", "cut", "copy", "paste", "div",
};

// The built-in keys by Slot, for the fixed buttons that are pieces of their
// own (the bin's buttons go with "delete").
const char* const kSlotKey[SCount] = {
    "tree", "back", "forward", "up", "path", "pin", "search", "view", "sort", "refresh",
    "newFolder", "newFile", "rename", "delete", "cut", "copy", "paste",
    "delete", "delete", "delete", "delete",
};

bool is_div(const std::string& k) { return k == "div"; }
bool is_cmd(const std::string& k) { return k.size() > 4 && k.compare(0, 4, "cmd:") == 0; }

// The Slot of a built-in piece's own button, -1 for a key that is none.
int slot_of(const std::string& k)
{
    for (int s = 0; s < SRestore; ++s)
        if (k == kSlotKey[s])
            return s;
    return -1;
}

bool builtin(const std::string& k) { return slot_of(k) >= 0; }

std::vector<std::string> split(const std::string& text)
{
    std::vector<std::string> out;
    std::string              cur;
    for (char c : text) {
        if (c == ',') {
            if (!cur.empty())
                out.push_back(cur);
            cur.clear();
        } else if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
            cur += c;
    }
    if (!cur.empty())
        out.push_back(cur);
    return out;
}

std::string join(const std::vector<std::string>& v)
{
    std::string out;
    for (const std::string& k : v) {
        if (!out.empty())
            out += ',';
        out += k;
    }
    return out;
}

int index_of(const std::vector<std::string>& v, const std::string& k)
{
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i] == k)
            return (int)i;
    return -1;
}

// ---- a window's bar ------------------------------------------------------------

struct Window
{
    dil::BoxLayout*          bar = nullptr;
    std::vector<dil::Item*>  slots;        // by Slot
    dil::Item*               more = nullptr;
    dil::Item*               menu = nullptr;
    std::vector<dil::Item*>  divs;         // by the divider Repeater's index
    std::vector<dil::Item*>  cmds;         // by the command Repeater's index (Cmd.barIds)
    std::vector<std::string> keys;         // the order laid out
    std::vector<std::string> cmd_ids;
    std::vector<dil::Item*>  faded;        // the dragged piece's items, drawn faint
};

std::unordered_map<int, Window*> g_windows;

Window* window(int pane)
{
    const auto it = g_windows.find(pane);
    return it == g_windows.end() ? nullptr : it->second;
}

// The items of piece `at` of the order: a button, a divider, a command's
// button, or Delete and the bin's buttons beside it.
void items_of(const Window& w, int at, std::vector<dil::Item*>& out)
{
    out.clear();
    if (at < 0 || at >= (int)w.keys.size())
        return;
    const std::string& k = w.keys[(size_t)at];
    if (is_div(k)) {
        int nth = 0;
        for (int i = 0; i < at; ++i)
            nth += is_div(w.keys[(size_t)i]) ? 1 : 0;
        if (nth < (int)w.divs.size() && w.divs[(size_t)nth])
            out.push_back(w.divs[(size_t)nth]);
    } else if (is_cmd(k)) {
        const int c = index_of(w.cmd_ids, k.substr(4));
        if (c >= 0 && c < (int)w.cmds.size() && w.cmds[(size_t)c])
            out.push_back(w.cmds[(size_t)c]);
    } else {
        const int s = slot_of(k);
        if (s < 0 || s >= (int)w.slots.size())
            return;
        out.push_back(w.slots[(size_t)s]);
        if (s == SDelete)
            for (int b = SRestore; b < SCount && b < (int)w.slots.size(); ++b)
                out.push_back(w.slots[(size_t)b]);
    }
}

// The hook (dil::BoxLayout::order_fn): the children in the order's sequence,
// those of no piece of it (deleted buttons; they are hidden) after them, ⋯ and
// ☰ last. Every frame the bar is laid out after a change, never otherwise.
void order_children(void* ctx, std::vector<dil::Item*>& kids)
{
    const Window& w = *static_cast<const Window*>(ctx);
    std::vector<dil::Item*> out;
    out.reserve(kids.size());
    std::vector<char>       used(kids.size(), 0);
    // Each child's place, looked up once (every piece's items were found by
    // going through all the children: pieces x children at each layout).
    std::unordered_map<const dil::Item*, size_t> at_of;
    at_of.reserve(kids.size());
    for (size_t i = 0; i < kids.size(); ++i)
        at_of.emplace(kids[i], i);   // (the first, should one be there twice)
    const auto take = [&](dil::Item* it) {
        if (!it)
            return;
        const auto f = at_of.find(it);
        if (f != at_of.end() && !used[f->second]) {
            used[f->second] = 1;
            out.push_back(it);
        }
    };
    std::vector<dil::Item*> its;
    for (int at = 0; at < (int)w.keys.size(); ++at) {
        items_of(w, at, its);
        for (dil::Item* it : its)
            take(it);
    }
    for (size_t i = 0; i < kids.size(); ++i)
        if (!used[i] && kids[i] != w.more && kids[i] != w.menu) {
            used[i] = 1;
            out.push_back(kids[i]);
        }
    take(w.more);
    take(w.menu);
    // Anything left (none expected) keeps its place at the end.
    for (size_t i = 0; i < kids.size(); ++i)
        if (!used[i])
            out.push_back(kids[i]);
    kids.swap(out);
}

// The span of the items of piece `at` that are laid out and shown, in px.
bool span_of(const Window& w, int at, float& x0, float& x1)
{
    std::vector<dil::Item*> its;
    items_of(w, at, its);
    bool any = false;
    for (const dil::Item* it : its) {
        if (!it || !it->visible || it->frame.w <= 0.0f)
            continue;
        if (!any) {
            x0  = it->frame.x;
            x1  = it->frame.x + it->frame.w;
            any = true;
        } else {
            x0 = std::min(x0, it->frame.x);
            x1 = std::max(x1, it->frame.x + it->frame.w);
        }
    }
    return any;
}

} // namespace

// ---- the order ---------------------------------------------------------------

std::vector<std::string> defaults(const std::vector<std::string>& cmd_ids)
{
    std::vector<std::string> out(std::begin(kDefault), std::end(kDefault));
    for (const std::string& id : cmd_ids)
        out.push_back("cmd:" + id);
    return out;
}

std::vector<std::string> merge(const std::string& order, const std::string& known_text,
                               const std::vector<std::string>& cmd_ids)
{
    const std::vector<std::string> saved = split(order);
    if (saved.empty())
        return defaults(cmd_ids);
    std::unordered_set<std::string> known;
    for (const std::string& k : split(known_text))
        known.insert(k);
    std::unordered_set<std::string> cmds;
    for (const std::string& id : cmd_ids)
        cmds.insert(id);

    std::vector<std::string>        out;
    std::unordered_set<std::string> have;
    for (const std::string& k : saved) {
        if (is_div(k))
            out.push_back(k);
        else if ((builtin(k) || (is_cmd(k) && cmds.count(k.substr(4)))) && have.insert(k).second)
            out.push_back(k);
    }
    // Built-in pieces it never knew of (a later Filo's): after the piece before
    // them in the default order, or first. Path and search are never deleted:
    // missing (a hand edit), they come back the same way.
    for (size_t d = 0; d < sizeof kDefault / sizeof *kDefault; ++d) {
        const std::string k = kDefault[d];
        if (is_div(k) || have.count(k))
            continue;
        if (known.count(k) && k != "path" && k != "search")
            continue;   // deleted
        int at = 0;
        for (size_t p = d; p-- > 0;) {
            const int i = is_div(kDefault[p]) ? -1 : index_of(out, kDefault[p]);
            if (i >= 0) {
                at = i + 1;
                break;
            }
        }
        out.insert(out.begin() + at, k);
        have.insert(k);
    }
    // Commands put on the toolbar since: after the last command placed, or at the end.
    for (const std::string& id : cmd_ids) {
        const std::string k = "cmd:" + id;
        if (have.count(k) || known.count(k))
            continue;
        int at = (int)out.size();
        for (size_t i = out.size(); i-- > 0;)
            if (is_cmd(out[i])) {
                at = (int)i + 1;
                break;
            }
        out.insert(out.begin() + at, k);
        have.insert(k);
    }
    return out;
}

void save(const std::vector<std::string>& keys, const std::vector<std::string>& cmd_ids)
{
    std::vector<std::string> known;
    for (const char* k : kDefault)
        if (!is_div(k))
            known.push_back(k);
    for (const std::string& id : cmd_ids)
        known.push_back("cmd:" + id);
    // The default bar is saved as nothing: it then follows a later Filo's default.
    if (keys == defaults(cmd_ids)) {
        cfg::set_text("bar.order", "", "toolbar");
        cfg::set_text("bar.known", "", "toolbar");
        return;
    }
    cfg::set_text("bar.known", join(known), "toolbar");
    cfg::set_text("bar.order", join(keys), "toolbar");
}

void reset_saved()
{
    cfg::set_text("bar.order", "", "toolbar");
    cfg::set_text("bar.known", "", "toolbar");
}

void forget_known(const std::string& key)
{
    std::vector<std::string> known = split(cfg::s("bar.known"));
    const int                at    = index_of(known, key);
    if (at < 0)
        return;   // (the default bar knows nothing: nothing to forget)
    known.erase(known.begin() + at);
    cfg::set_text("bar.known", join(known), "toolbar");
}

std::vector<std::string> moved(const std::vector<std::string>& keys, int from, int to)
{
    if (from < 0 || from >= (int)keys.size())
        return keys;
    std::vector<std::string> out = keys;
    const std::string        k   = out[(size_t)from];
    out.erase(out.begin() + from);
    to = std::max(0, std::min(to, (int)out.size()));
    out.insert(out.begin() + to, k);
    return out;
}

std::vector<std::string> removed(const std::vector<std::string>& keys, int at)
{
    if (at < 0 || at >= (int)keys.size() || !deletable(keys[(size_t)at]))
        return keys;
    std::vector<std::string> out = keys;
    out.erase(out.begin() + at);
    return out;
}

std::vector<std::string> inserted(const std::vector<std::string>& keys, int at, const std::string& key)
{
    std::vector<std::string> out = keys;
    if (!is_div(key) && index_of(out, key) >= 0)
        return out;   // there already
    const int pos = at < 0 || at >= (int)out.size() ? (int)out.size() : at + 1;
    out.insert(out.begin() + pos, key);
    return out;
}

std::vector<std::string> deleted(const std::vector<std::string>& keys, const std::vector<std::string>& cmd_ids)
{
    std::vector<std::string> out;
    for (const char* k : kDefault)
        if (!is_div(k) && deletable(k) && index_of(keys, k) < 0)
            out.push_back(k);
    for (const std::string& id : cmd_ids) {
        const std::string k = "cmd:" + id;
        if (index_of(keys, k) < 0)
            out.push_back(k);
    }
    return out;
}

bool deletable(const std::string& key) { return key != "path" && key != "search" && !key.empty(); }

int divs(const std::vector<std::string>& keys)
{
    int n = 0;
    for (const std::string& k : keys)
        n += is_div(k) ? 1 : 0;
    return n;
}

int cmd_index(const std::string& key, const std::vector<std::string>& cmd_ids)
{
    return is_cmd(key) ? index_of(cmd_ids, key.substr(4)) : -1;
}

// ---- what a window shows -------------------------------------------------------

ui::BarPlan plan(const std::vector<std::string>& keys, const std::vector<std::string>& cmd_ids,
                 const std::vector<bool>& cmd_bin, double ww, bool in_bin, bool bin_top, bool on_device,
                 bool editing, double search_w, bool search_on_top)
{
    // Each piece's room in dp with the bar's 2 dp spacing after it: a button 32,
    // a divider 1 (in edit mode a 10 dp handle), the path at least 120 (less
    // while edited), the search bar's slot what it is given.
    const size_t        n = keys.size();
    std::vector<double> width(n, 0.0);
    std::vector<char>   shown(n, 0), cut(n, 0);
    for (size_t i = 0; i < n; ++i) {
        const std::string& k = keys[i];
        double             w = 34.0;
        if (is_div(k))
            w = editing ? 12.0 : 3.0;
        else if (k == "path")
            w = editing ? 42.0 : 122.0;
        else if (k == "search")
            w = editing ? (search_on_top ? 122.0 : 0.0) : (search_w > 0.0 ? search_w + 2.0 : 0.0);
        else if (k == "newFolder" || k == "newFile" || k == "rename" || k == "cut" || k == "copy" || k == "paste")
            w = in_bin ? 0.0 : 34.0;
        else if (k == "delete")
            w = in_bin ? 3 * 34.0 : 34.0;
        else if (is_cmd(k)) {
            const int c = index_of(cmd_ids, k.substr(4));
            w = c >= 0 && !on_device && (!in_bin || (c < (int)cmd_bin.size() && cmd_bin[(size_t)c])) ? 34.0 : 0.0;
        } else if (!builtin(k))
            w = 0.0;
        width[i] = w;
        shown[i] = w > 0.0 ? 1 : 0;
    }

    // The bar's padding (6 each side) and ☰; ⋯ when something has no room.
    const double fixed = 12.0 + 34.0;
    double       sum   = 0.0;
    for (size_t i = 0; i < n; ++i)
        sum += shown[i] ? width[i] : 0.0;
    bool more = false;
    if (!editing && fixed + sum > ww) {
        more              = true;
        const double room = ww - fixed - 34.0;
        for (size_t i = n; i-- > 0 && sum > room;)
            if (shown[i] && keys[i] != "path" && keys[i] != "search") {
                shown[i] = 0;
                cut[i]   = 1;
                sum -= width[i];
            }
    }
    // A divider only between two pieces shown, never two together (not while
    // edited: there every one is a piece to move or delete).
    if (!editing) {
        // Whether a piece (not a divider) is shown after each place: one pass
        // from the end, not a look ahead from every divider.
        std::vector<char> piece_after(n + 1, 0);
        for (size_t i = n; i-- > 0;)
            piece_after[i] = piece_after[i + 1] || (shown[i] && !is_div(keys[i]));
        int last = -1;   // the last piece shown before, -1 none
        for (size_t i = 0; i < n; ++i) {
            if (!shown[i])
                continue;
            if (is_div(keys[i])) {
                const bool after = piece_after[i + 1] != 0;
                if (last < 0 || is_div(keys[(size_t)last]) || !after) {
                    shown[i] = 0;
                    sum -= width[i];
                    continue;
                }
            }
            last = (int)i;
        }
    }

    ui::BarPlan p;
    p.pv.assign(SCount, false);
    p.cv.assign(cmd_ids.size(), false);
    for (size_t i = 0; i < n; ++i) {
        const std::string& k = keys[i];
        if (is_div(k)) {
            p.dv.push_back(shown[i] != 0);
            continue;
        }
        if (cut[i] && !is_div(k)) {
            if (k == "delete" && in_bin) {
                p.more.push_back("restore");
                p.more.push_back(bin_top ? "emptyBin" : "restoreWhole");
                p.more.push_back("deleteForever");
            } else
                p.more.push_back(k);
        }
        if (!shown[i])
            continue;
        if (is_cmd(k)) {
            const int c = index_of(cmd_ids, k.substr(4));
            if (c >= 0)
                p.cv[(size_t)c] = true;
        } else if (k == "delete") {
            p.pv[SDelete]        = !in_bin;
            p.pv[SRestore]       = in_bin;
            p.pv[SRestoreWhole]  = in_bin && !bin_top;
            p.pv[SDeleteForever] = in_bin;
            p.pv[SEmptyBin]      = in_bin && bin_top;
        } else {
            const int s = slot_of(k);
            if (s >= 0)
                p.pv[(size_t)s] = true;
        }
    }
    p.moreShown = more && !p.more.empty();
    double others = 0.0;
    for (size_t i = 0; i < n; ++i)
        if (shown[i] && keys[i] != "path")
            others += width[i];
    p.pathW = std::max(editing ? 40.0 : 120.0, ww - fixed - (p.moreShown ? 34.0 : 0.0) - others - 2.0);
    return p;
}

// ---- a window's bar ------------------------------------------------------------

void attach(int pane, dil::BoxLayout* bar, const std::vector<dil::Item*>& slots, dil::Item* more, dil::Item* menu)
{
    Window*& w = g_windows[pane];
    if (!w)
        w = new Window();
    w->bar   = bar;
    w->slots = slots;
    w->more  = more;
    w->menu  = menu;
    if (bar) {
        bar->order_ctx = w;
        bar->order_fn  = &order_children;
        bar->reorder();
    }
}

void forget(int pane)
{
    const auto it = g_windows.find(pane);
    if (it == g_windows.end())
        return;
    if (it->second->bar) {
        it->second->bar->order_fn  = nullptr;
        it->second->bar->order_ctx = nullptr;
    }
    delete it->second;
    g_windows.erase(it);
}

void apply(int pane, const std::vector<std::string>& keys, const std::vector<std::string>& cmd_ids)
{
    Window* w = window(pane);
    if (!w || (w->keys == keys && w->cmd_ids == cmd_ids))
        return;
    w->keys    = keys;
    w->cmd_ids = cmd_ids;
    if (w->bar)
        w->bar->reorder();
}

void item_added(int pane, int kind, int index, dil::Item* it)
{
    Window* w = window(pane);
    if (!w || index < 0 || !it)
        return;
    // The list follows the Repeater's copies as itemAdded / itemRemoved
    // say them: a copy added at `index` moves those after it on by one.
    std::vector<dil::Item*>& v = kind == 0 ? w->divs : w->cmds;
    // An address freed by the other Repeater and given to this copy: never in two lists.
    for (dil::Item*& p : kind == 0 ? w->cmds : w->divs)
        if (p == it)
            p = nullptr;
    if (index > (int)v.size())
        v.resize((size_t)index, nullptr);
    v.insert(v.begin() + index, it);
    if (w->bar)
        w->bar->reorder();
}

void item_removed(int pane, int kind, int index)
{
    Window* w = window(pane);
    if (!w || index < 0)
        return;
    std::vector<dil::Item*>& v = kind == 0 ? w->divs : w->cmds;
    if (index >= (int)v.size())
        return;
    // Gone already (the copy is removed before this is heard): forgotten,
    // and those after it move back by one.
    dil::Item* const it = v[(size_t)index];
    v.erase(v.begin() + index);
    w->faded.erase(std::remove(w->faded.begin(), w->faded.end(), it), w->faded.end());
}

int piece_at(int pane, float x)
{
    const Window* w = window(pane);
    if (!w)
        return -1;
    for (int at = 0; at < (int)w->keys.size(); ++at) {
        float x0 = 0, x1 = 0;
        if (span_of(*w, at, x0, x1) && x >= x0 && x < x1)
            return at;
    }
    return -1;
}

bool piece_span(int pane, int at, float& x, float& wd)
{
    const Window* w = window(pane);
    float         x0 = 0, x1 = 0;
    if (!w || !span_of(*w, at, x0, x1))
        return false;
    x  = x0;
    wd = x1 - x0;
    return true;
}

int drop_index(int pane, float x, int drag)
{
    const Window* w = window(pane);
    if (!w || drag < 0 || drag >= (int)w->keys.size())
        return drag;
    // The other pieces shown, by where they are in the order without the
    // dragged one, and how many of them have their middle left of x.
    std::vector<int> others;
    int              before = 0;
    for (int at = 0; at < (int)w->keys.size(); ++at) {
        if (at == drag)
            continue;
        float x0 = 0, x1 = 0;
        if (!span_of(*w, at, x0, x1))
            continue;
        others.push_back(at < drag ? at : at - 1);
        if ((x0 + x1) * 0.5f < x)
            ++before;
    }
    if (others.empty())
        return drag;
    if (before == 0)
        return others.front();
    return others[(size_t)before - 1] + 1;
}

void set_dragged(int pane, int at)
{
    Window* w = window(pane);
    if (!w)
        return;
    // The items themselves are kept: the piece's place in the order moves
    // while it is dragged.
    for (dil::Item* it : w->faded) {
        it->opacity = 1.0f;
        dil::repaint(it);
    }
    w->faded.clear();
    if (at >= 0) {
        items_of(*w, at, w->faded);
        for (dil::Item* it : w->faded) {
            it->opacity = 0.3f;
            dil::repaint(it);
        }
    }
}

} // namespace bar
} // namespace fx

// See src/bridge.h. The marks (src/marks.h), as the windows ask for them.
// (Cut out of src/bridge.cpp as it was; what it shares with that file is
// src/bridge_impl.h.)

#include "src/bridge_impl.h"

namespace fx {
namespace bridge {

// ---- marks (src/marks.h) ----------------------------------------------------------

namespace impl {

// Past this many names changed at once, a window draws all its rows again (and
// sorts again by Mark) instead of finding each one's row.
const size_t kMarksOneByOne = 4096;

bool same_folder(const fx::PathStr& a, const fx::PathStr& b) { return path_within(a, b) && path_within(b, a); }

// Every row of `p` drawn again -- the marks changed in many places, or the
// marks file came in -- and sorted again when it is sorted by Mark.
void marks_refresh(Pane& p)
{
    if (p.closed)
        return;
    p.st.markCount = p.st.canMark ? (int)marks::count(p.path) : 0;
    if (p.sort.key == SortKey::Mark) {
        resort(p);   // (redraws its rows too)
        return;
    }
    if (p.order.empty())
        return;
    p.model.forget();
    p.model.changed(0, (int)p.order.size() - 1);
}

// Names of folder `dir` marked or unmarked: each window showing it follows --
// only those rows drawn again (found by the name index, a look-up each), or
// moved where they now go when it is sorted by Mark.
void marks_changed(const fx::PathStr& dir, const std::vector<fx::PathStr>& names)
{
    for (auto& it : g_panes) {
        Pane& q = *it.second;
        if (q.closed || !q.st.canMark)
            continue;
        if (deep_view(q)) {   // what a search of the subfolders found
            if (path_within(dir, q.path))
                marks_refresh(q);
            continue;
        }
        if (!same_folder(q.path, dir))
            continue;
        q.st.markCount = (int)marks::count(q.path);
        if (q.st.loading || q.preview || names.size() > kMarksOneByOne) {
            marks_refresh(q);
            continue;
        }
        ensure_index(q);
        Changes ch;
        std::vector<uint32_t>& to = q.sort.key == SortKey::Mark ? ch.moved : ch.changed;
        for (const fx::PathStr& n : names) {
            const uint32_t at = lookup(q, n.data(), (int)n.size());
            if (at != kNone)
                to.push_back(at);
        }
        commit(q, ch, false);   // (not on disk: no folder size let go, nothing hashed again)
    }
}

// Whether row `r` of `p` is marked: `entry_marked` is each entry's (the
// folder's own listing, made here) or empty -- what a search of the subfolders
// found: then asked of marks::has.
struct RowMarks
{
    const Pane&          p;
    const Listing&       l;
    std::vector<uint8_t> entry_marked;
    bool                 any = true;   // false: nothing here is marked

    explicit RowMarks(Pane& pane) : p(pane), l(shown(pane))
    {
        // The folder's own rows: its marked names looked up in the name index
        // once (a look-up a mark), then a byte a row -- not a hash of every
        // row's name.
        if (l.in.empty() && &l == pane.listing.get()) {
            const std::vector<fx::PathStr> names = marks::names(pane.path);
            any                                   = !names.empty();
            if (!any)
                return;
            ensure_index(pane);
            entry_marked.assign(l.entries.size(), 0);
            for (const fx::PathStr& n : names) {
                const uint32_t at = lookup(pane, n.data(), (int)n.size());
                if (at != kNone && at < entry_marked.size())
                    entry_marked[at] = 1;
            }
        }
    }
    bool row(int r) const
    {
        if (!any)
            return false;
        const uint32_t at = p.order[(size_t)r];
        return entry_marked.empty() ? marks::has(l, at) : at < entry_marked.size() && entry_marked[at] != 0;
    }
};

void marks_loaded()
{
    for (auto& it : g_panes)
        if (!it.second->closed && it.second->st.canMark)
            marks_refresh(*it.second);
}

} // namespace impl

void mark_rows(int pane, const std::vector<int>& rows, int how)
{
    Pane* p = find(pane);
    if (!p || !p->st.canMark)
        return;
    const Listing& l    = shown(*p);
    const int      n    = (int)p->order.size();
    const bool     deep = !l.in.empty();
    // The rows' names by the folder each is in: one for the folder's own rows,
    // one a folder for what a search of the subfolders found.
    struct Group
    {
        fx::PathStr               dir;
        std::vector<fx::PathStr>  names;
    };
    std::vector<Group>                   groups;
    std::unordered_map<uint32_t, size_t> group_of;   // l.in's folder -> its group
    bool                                 all = true;
    for (int r : rows) {
        if (r < 0 || r >= n)
            continue;
        const uint32_t at = p->order[(size_t)r];
        if (at < l.paths.size())
            continue;   // (an item the shell names: not one of a disk's folder)
        if (how == 0 && all)
            all = marks::has(l, at);
        size_t g = 0;
        if (deep) {
            const auto f = group_of.find(l.in[at]);
            if (f == group_of.end()) {
                g = groups.size();
                group_of.emplace(l.in[at], g);
                groups.push_back({ folder_of(*p, l, at), {} });
            } else
                g = f->second;
        } else if (groups.empty())
            groups.push_back({ l.dir.empty() ? p->path : l.dir, {} });
        const Entry& e = l.entries[at];
        groups[g].names.emplace_back(l.name(e), e.len);
    }
    if (groups.empty())
        return;
    const bool on   = how == 1 || (how == 0 && !all);
    size_t     done = 0;
    for (const Group& g : groups) {
        const std::vector<fx::PathStr> did = marks::set(g.dir, g.names, on);
        done += did.size();
        if (!did.empty())
            marks_changed(g.dir, did);
    }
    // Several at once: said, as nothing else shows what happened off screen.
    if (done > 1)
        note(pane, (on ? "Marked " : "Unmarked ") + bytes_grouped((int64_t)done) + " items", 2500);
}

int mark_state(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || !p->st.canMark)
        return 0;
    const Listing& l      = shown(*p);
    const int      n      = (int)p->order.size();
    int            marked = 0, seen = 0;
    for (int r : rows) {
        if (r < 0 || r >= n)
            continue;
        ++seen;
        marked += marks::has(l, p->order[(size_t)r]) ? 1 : 0;
    }
    return seen == 0 || marked == 0 ? 0 : marked == seen ? 2 : 1;
}

void mark_step(int pane, int from, int by)
{
    Pane* p = find(pane);
    if (!p || !p->st.canMark)
        return;
    const int      n = (int)p->order.size();
    const RowMarks m(*p);
    int            r = -1;
    if (m.any && n > 0) {
        if (by > 0) {
            for (int i = from < 0 ? 0 : from + 1; i < n; ++i)
                if (m.row(i)) {
                    r = i;
                    break;
                }
        } else {
            for (int i = from < 0 || from > n ? n - 1 : from - 1; i >= 0; --i)
                if (m.row(i)) {
                    r = i;
                    break;
                }
        }
    }
    if (r < 0) {
        // Stops at the last (no going round): said whether there are others the other way.
        bool any = false;
        for (int i = 0; m.any && i < n && !any; ++i)
            any = m.row(i);
        note(pane, !any ? "No marked items here" : by > 0 ? "No more marked items below" : "No more marked items above", 3000);
        return;
    }
    // Selected and put in view, as an item just made is (browser.dil focusTick).
    p->st.focusRow    = r;
    p->st.focusRename = false;
    p->st.focusScroll = -1.0;
    p->st.focusKeep   = false;
    ++p->st.focusSerial;
}

void select_marked(int pane)
{
    Pane* p = find(pane);
    if (!p || !p->st.canMark)
        return;
    const int      n = (int)p->order.size();
    const RowMarks m(*p);
    Runs           runs;
    int            count = 0;
    for (int r = 0; m.any && r < n; ++r)
        if (m.row(r)) {
            ++count;
            if (!runs.empty() && runs.back().second + 1 == r)
                runs.back().second = r;
            else
                runs.push_back({ r, r });
        }
    if (runs.empty()) {
        note(pane, "No marked items here", 3000);
        return;
    }
    if (p->view == 0) {
        arm_selection(*p, runs, -1);   // (the keys stay where they are)
        return;
    }
    p->picked.assign((size_t)n, 0);
    for (const std::pair<int, int>& run : runs)
        for (int r = run.first; r <= run.second; ++r)
            p->picked[(size_t)r] = 1;
    (void)count;
    say_picked(*p);
    repaint(*p, 0, n - 1);
}

void unmark_all(int pane)
{
    Pane* p = find(pane);
    if (!p || !p->st.canMark)
        return;
    size_t done = 0;
    if (!deep_view(*p)) {
        const std::vector<fx::PathStr> did = marks::clear(p->path);
        done                                = did.size();
        if (!did.empty())
            marks_changed(p->path, did);
    } else {
        // What a search of the subfolders found: the marked ones it shows.
        std::vector<int> rows;
        const RowMarks   m(*p);
        for (int r = 0; r < (int)p->order.size(); ++r)
            if (m.row(r))
                rows.push_back(r);
        done = rows.size();
        if (done > 1) {
            mark_rows(pane, rows, 2);   // (says how many)
            return;
        }
        if (done == 1)
            mark_rows(pane, rows, 2);
    }
    note(pane, done == 0 ? std::string("No marked items here")
                         : "Unmarked " + bytes_grouped((int64_t)done) + (done == 1 ? " item" : " items"),
         2500);
}

} // namespace bridge
} // namespace fx

// The tree -- see tree.h.

#include "src/tree.h"

#include "src/config.h"
#include "src/icons.h"
#include "src/mtp.h"
#include "src/shellfolder.h"
#include "src/listing.h"
#include "src/session.h"
#include "src/sizes.h"
#include "src/watch.h"

#include "dil/runtime/dil_after.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <iterator>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fx {
namespace tree {

namespace {

enum Kind { Section = 0, Folder = 1, Drive = 2, Place = 3, Storage = 4 };

// Beside each row of the model: what the list does not need to draw it.
struct Node
{
    std::wstring path;
    // `path` folded, and its last part folded: made once in add() (a watch
    // batch folded every open row's path, and every child's name, again).
    std::wstring key, leaf;
    bool         loading = false;
    // A change came while it was being read (what was read may not have it):
    // read once more when this read is in; `again_fresh` asks the device anew.
    bool         again       = false;
    bool         again_fresh = false;
    bool         in_pc   = false;   // under This PC: where reveal() looks
    int          pin     = -1;      // a pinned folder: its place among the pins
    uint64_t     opened  = 0;       // when its folders last arrived (the newest opened are the ones watched)
    // Opened (or read again) and found with no folders: it lost its arrow, and
    // is still watched so a folder made in it brings the arrow back. (Its
    // watch went with its arrow: only F5 brought it back.)
    bool         empty   = false;
    // Its folders the last read left out (hidden or system, the tree not
    // showing them), folded: step_reveal() stops at one of them without
    // reading the folder again.
    std::vector<std::wstring> hidden;
};

void sync_watches();

struct Tree
{
    int                         pane = 0;
    dil::VecModel<ui::TreeRow>  model;
    std::vector<Node>           nodes;     // one a row, in step with the model
    std::wstring                current;   // the pane's folder
    std::wstring                wanted;    // being opened down to, "" when there
    // The open row read again once on the way to `wanted` (folded), its next
    // folder not under it: a folder made a moment ago that the read in hand,
    // or the watch, has not brought yet. Asked once a row, then let go.
    std::wstring                reread;
    int                         cur = -1;  // the row of the pane's folder, -1 when it has none
    int                         storage_at = -1;   // where the Storage section starts, -1 when it is not there
    // Rows still to open again (restore()): their section's title and path.
    std::vector<std::pair<std::string, std::wstring>> restoring;
    // The rows of each folder (Node.key -> rows, top to bottom; one folder can
    // be in the tree more than once: pinned, and under its drive). Made again
    // at the first look after rows came, went or moved (rows_with()). Each
    // folder read, watch batch and step towards a folder scanned every row of
    // the tree -- a restore of many open folders, row count times over.
    std::unordered_map<std::wstring, std::vector<int>> by_key;
    bool                                               by_key_stale = true;
    std::wstring                                       marked;   // mark_current(): `current` folded, as last marked
};

// The rows showing folder `key` (folded), top to bottom; null for none.
const std::vector<int>* rows_with(Tree& t, const std::wstring& key)
{
    if (t.by_key_stale) {
        t.by_key.clear();
        for (int i = 0; i < (int)t.nodes.size(); ++i)
            if (!t.nodes[(size_t)i].key.empty())
                t.by_key[t.nodes[(size_t)i].key].push_back(i);
        t.by_key_stale = false;
    }
    const auto it = t.by_key.find(key);
    return it == t.by_key.end() ? nullptr : &it->second;
}

std::unordered_map<int, std::unique_ptr<Tree>> g_trees;

Tree* find(int pane)
{
    const auto it = g_trees.find(pane);
    return it == g_trees.end() ? nullptr : it->second.get();
}

bool same(const std::wstring& a, const std::wstring& b)
{
    return a.size() == b.size() && ::CompareStringOrdinal(a.data(), (int)a.size(), b.data(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

// Whether `inner` is `outer` or under it.
bool within(const std::wstring& outer, const std::wstring& inner)
{
    if (outer.empty() || inner.size() < outer.size())
        return false;
    if (::CompareStringOrdinal(outer.data(), (int)outer.size(), inner.data(), (int)outer.size(), TRUE) != CSTR_EQUAL)
        return false;
    return inner.size() == outer.size() || outer.back() == L'\\' || inner[outer.size()] == L'\\';
}

std::wstring leaf(const std::wstring& p)
{
    // A place ("::{20D04FE0-...}", "shell:Downloads") by the name the shell gives it.
    if (shellfolder::is_shell(p))
        return shellfolder::name_soon(p);
    const size_t cut = p.find_last_of(L'\\');
    return cut == std::wstring::npos || cut + 1 >= p.size() ? p : p.substr(cut + 1);
}

// A row and its node, not put in yet (add(), add_many()).
// `key`: `path` folded already (the readers fold it off the frame thread), or null.
void make_row(const Tree& t, int kind, int depth, const std::wstring& label, const std::wstring& path, bool in_pc,
              bool expanded, bool expandable, ui::TreeRow& r, Node& n, const std::wstring* key = nullptr)
{
    r = ui::TreeRow();
    r.label      = narrow(label);
    r.kind       = kind;
    r.depth      = depth;
    r.expandable = kind != Section && expandable;
    // A folder is a folder; a drive, a pinned folder and a place have their own picture.
    if (kind != Section && cfg::i("list.icons") == 0)
        r.icon = kind == Folder ? icons::for_type(L"", 0, true) : icons::for_item(path);
    r.expanded   = expanded;
    r.current    = !path.empty() && same(path, t.current);
    n       = Node();
    n.path  = path;
    n.in_pc = in_pc;
    if (!path.empty()) {
        if (key)
            n.key = *key;
        else {
            n.key = path;
            fold(n.key);
        }
        const size_t cut = n.key.find_last_of(L'\\');
        n.leaf           = cut == std::wstring::npos ? n.key : n.key.substr(cut + 1);
    }
}

// Rows put in at `at`, all at once: the rows after them move once (one at a
// time, a folder of thousands of subfolders opened above a big open one
// moved every row below for each of them).
void add_many(Tree& t, int at, std::vector<ui::TreeRow>& rows, std::vector<Node>& nodes)
{
    if (rows.empty())
        return;
    const int k = (int)rows.size();
    t.model.insert_many(at, std::move(rows));
    t.nodes.insert(t.nodes.begin() + at, std::make_move_iterator(nodes.begin()), std::make_move_iterator(nodes.end()));
    t.by_key_stale = true;
    rows.clear();
    nodes.clear();
    // (As add() below, for each of them.)
    if (t.storage_at >= 0 && at <= t.storage_at)
        t.storage_at += k;
}

void add(Tree& t, int at, int kind, int depth, const std::wstring& label, const std::wstring& path, bool in_pc,
         bool expanded = false, bool expandable = true)
{
    ui::TreeRow r;
    Node        n;
    make_row(t, kind, depth, label, path, in_pc, expanded, expandable, r, n);
    t.model.insert(at, r);
    t.nodes.insert(t.nodes.begin() + at, std::move(n));
    t.by_key_stale = true;
    // A row above Storage (a folder opened, a section refilled) moves it down;
    // storage() puts it back from where it starts. Unshifted, the next drive
    // refresh cut the tree from inside an opened drive: the drives after it
    // and Places were lost (user's tree with Pinned and Recent off, 11-16).
    // A row put in where Storage starts belongs above it too (the last
    // drive's or device's folders opened, the Devices heading with Places
    // off): storage() makes its own heading before it says where it starts.
    if (t.storage_at >= 0 && at <= t.storage_at)
        ++t.storage_at;
}

// Rows [from, to) taken out, Storage's start moved up with them.
void remove_rows(Tree& t, int from, int to)
{
    if (to <= from)
        return;
    t.model.remove(from, to - from);
    t.nodes.erase(t.nodes.begin() + from, t.nodes.begin() + to);
    t.by_key_stale = true;
    if (t.storage_at >= to)
        t.storage_at -= to - from;
    else if (t.storage_at > from)
        t.storage_at = from;
}

std::wstring known(REFKNOWNFOLDERID id)
{
    PWSTR        raw = nullptr;
    std::wstring out;
    if (SUCCEEDED(::SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &raw)) && raw)
        out = raw;
    ::CoTaskMemFree(raw);
    return out;
}

// The drives and how full they are, as the bridge last read them.
std::vector<ui::DriveRow> g_storage;

// The Storage section, last in the tree: taken out and put back as the
// drives are now. The rest of the tree stays as it is.
void storage(Tree& t)
{
    // The same drives as are shown: only what changed of each is said (how
    // full it is), so the rows are not taken out and put back under the pointer.
    if (cfg::b("tree.storage") && t.storage_at >= 0 && !g_storage.empty() &&
        t.storage_at + 1 + (int)g_storage.size() == (int)t.nodes.size()) {
        bool same_drives = true;
        for (size_t i = 0; i < g_storage.size() && same_drives; ++i)
            same_drives = same(t.nodes[(size_t)t.storage_at + 1 + i].path, widen(g_storage[i].root));
        if (same_drives) {
            for (size_t i = 0; i < g_storage.size(); ++i) {
                const int   at = t.storage_at + 1 + (int)i;
                ui::TreeRow r  = t.model.rows()[(size_t)at];
                if (r.sub == g_storage[i].free && r.used == g_storage[i].used && r.label == g_storage[i].label)
                    continue;
                r.label = g_storage[i].label;
                r.sub   = g_storage[i].free;
                r.used  = g_storage[i].used;
                t.model.set(at, r);
            }
            return;
        }
    }
    if (t.storage_at >= 0 && t.storage_at < (int)t.nodes.size()) {
        t.model.remove(t.storage_at, (int)t.nodes.size() - t.storage_at);
        t.nodes.erase(t.nodes.begin() + t.storage_at, t.nodes.end());
        t.by_key_stale = true;
    }
    t.storage_at = -1;
    if (!cfg::b("tree.storage") || g_storage.empty())
        return;
    const int head = (int)t.nodes.size();
    add(t, head, Section, 0, L"Storage", L"", false);   // (storage_at -1 meanwhile: add() moves nothing)
    t.storage_at = head;
    for (const ui::DriveRow& d : g_storage) {
        const int at = (int)t.nodes.size();
        add(t, at, Storage, 1, widen(d.label), widen(d.root), false, false, false);
        ui::TreeRow r = t.model.rows()[(size_t)at];
        r.sub         = d.free;
        r.used        = d.used;
        t.model.set(at, r);
    }
}

// A row of the Pinned or Recent section: what it shows.
struct SectionRow
{
    std::wstring label, path;
    bool         expandable = true;
    int          pin        = -1;
};

// The Pinned section's rows (each by its folder's own name, numbered for
// their order), or Recent's (the folders gone to last).
std::vector<SectionRow> section_rows(const wchar_t* title)
{
    std::vector<SectionRow> out;
    if (wcscmp(title, L"Pinned") == 0) {
        const std::vector<std::wstring> pins = session::pins();
        for (size_t i = 0; i < pins.size(); ++i)
            out.push_back({ leaf(pins[i]), pins[i], true, (int)i });
    } else if (wcscmp(title, L"Recent") == 0) {
        const std::vector<std::wstring> recent = session::recents();
        const int                       most   = cfg::i("tree.recentCount");
        for (size_t i = 0; i < recent.size() && (int)out.size() < most; ++i)
            out.push_back({ leaf(recent[i]), recent[i], false, -1 });
    }
    return out;
}

// The rows under a section's heading, made.
int add_section_rows(Tree& t, int at, const wchar_t* title)
{
    int n = 0;
    if (wcscmp(title, L"Devices") == 0) {
        // Each device opens to its storages -- or, with one, straight to its folders.
        for (const mtp::Device& d : mtp::devices()) {
            add(t, at + n, Drive, 1, d.name, mtp::open_path(d.key), true, false, !d.storages.empty());
            ++n;
        }
        return n;
    }
    for (const SectionRow& s : section_rows(title)) {
        add(t, at + n, Place, 1, s.label, s.path, false, false, s.expandable);
        t.nodes[(size_t)(at + n)].pin = s.pin;
        ++n;
    }
    return n;
}

void mark_current(Tree& t);
int  end_of(const Tree& t, int row);

// A section's rows brought to what they show now, in their order: a row that
// stays keeps what is open under it (moved with it when the order changed),
// one that went is taken out with all under it, one that came goes in. The
// rest of the tree stays as it is. (Made again whole, every device event --
// a phone's free space changing during a copy -- closed every opened pinned
// folder and dropped its read on the way.)
// Whether a row under it was taken out: its watch may go (sync_watches()).
bool refill(Tree& t, const wchar_t* title)
{
    const std::string name = narrow(std::wstring(title));
    int               head = -1;
    for (int i = 0; i < (int)t.nodes.size(); ++i)
        if (t.model.rows()[(size_t)i].kind == Section && t.model.rows()[(size_t)i].label == name) {
            head = i;
            break;
        }
    if (head < 0)
        return false;
    auto section_end = [&] {
        int i = head + 1;
        while (i < (int)t.nodes.size() && t.model.rows()[(size_t)i].kind != Section)
            ++i;
        return i;
    };
    int at = head + 1;
    for (const SectionRow& s : section_rows(title)) {
        std::wstring key = s.path;
        fold(key);
        const int end   = section_end();
        int       found = -1;
        for (int i = at; i < end; i = end_of(t, i))
            if (t.nodes[(size_t)i].key == key) {
                found = i;
                break;
            }
        if (found < 0) {
            add(t, at, Place, 1, s.label, s.path, false, false, s.expandable);
            t.nodes[(size_t)at].pin = s.pin;
            ++at;
            continue;
        }
        if (found != at) {
            // Its rows (and all open under it) up to where it goes now.
            const int n = end_of(t, found) - found;
            t.model.move(found, at, n);
            std::rotate(t.nodes.begin() + at, t.nodes.begin() + found, t.nodes.begin() + found + n);
            t.by_key_stale = true;
        }
        t.nodes[(size_t)at].pin = s.pin;
        const std::string label = narrow(s.label);
        if (t.model.rows()[(size_t)at].label != label) {
            ui::TreeRow r = t.model.rows()[(size_t)at];
            r.label       = label;
            t.model.set(at, r);
        }
        at = end_of(t, at);
    }
    // What is left after them: gone (or shown twice).
    const int  end  = section_end();
    const bool gone = end > at;
    remove_rows(t, at, end);   // (keeps Storage's start where it is)
    mark_current(t);
    return gone;
}

void fill(Tree& t)
{
    t.storage_at = -1;
    if (cfg::b("tree.pinned")) {
        add(t, (int)t.nodes.size(), Section, 0, L"Pinned", L"", false);
        // The user's pins (the usual six until one is added or taken out).
        add_section_rows(t, (int)t.nodes.size(), L"Pinned");
    }
    if (cfg::b("tree.recent")) {
        add(t, (int)t.nodes.size(), Section, 0, L"Recent", L"", false);
        add_section_rows(t, (int)t.nodes.size(), L"Recent");
    }
    if (cfg::b("tree.thisPC")) {
        add(t, (int)t.nodes.size(), Section, 0, L"This PC", L"", false);
        // Overview first: the drives as tiles in the list.
        if (cfg::b("tree.overview"))
            add(t, (int)t.nodes.size(), Place, 1, L"This PC", shellfolder::kOverview, false, false, false);
        wchar_t     all[512];
        const DWORD n = ::GetLogicalDriveStringsW(511, all);
        for (const wchar_t* d = all; n > 0 && n < 512 && *d; d += wcslen(d) + 1)
            if (::GetDriveTypeW(d) != DRIVE_NO_ROOT_DIR)
                add(t, (int)t.nodes.size(), Drive, 1, std::wstring(d, 2), d, true);
    }
    // Phones and cameras (src/mtp.h): the heading only while one is connected.
    if (cfg::b("tree.devices") && !mtp::devices().empty()) {
        add(t, (int)t.nodes.size(), Section, 0, L"Devices", L"", false);
        add_section_rows(t, (int)t.nodes.size(), L"Devices");
    }
    if (cfg::b("tree.places")) {
        add(t, (int)t.nodes.size(), Section, 0, L"Places", L"", false);
        add(t, (int)t.nodes.size(), Place, 1, L"This PC", shellfolder::kThisPC, false, false, false);
        add(t, (int)t.nodes.size(), Place, 1, L"Network", shellfolder::kNetwork, false, false, false);
        add(t, (int)t.nodes.size(), Place, 1, L"Recycle Bin", shellfolder::kRecycleBin, false, false, false);
    }
    storage(t);
}

// The rows under `row`: deeper than it, up to the next that is not.
int end_of(const Tree& t, int row)
{
    const int depth = t.model.rows()[(size_t)row].depth;
    int       i     = row + 1;
    while (i < (int)t.nodes.size() && t.model.rows()[(size_t)i].depth > depth)
        ++i;
    return i;
}

// Only the rows of the folder marked before and of the pane's folder now are
// looked at (rows_with()): a row is made marked or not by `current` as it is
// then (make_row), and `current` changes only with a call here after it.
// (Every row of the tree was compared, at every folder read.)
void mark_current(Tree& t)
{
    t.cur = -1;
    std::wstring now_key = t.current;
    fold(now_key);
    auto look = [&](const std::wstring& key) {
        if (key.empty())
            return;
        const std::vector<int>* rows = rows_with(t, key);
        if (!rows)
            return;
        for (const int i : *rows) {
            const bool now = !t.nodes[(size_t)i].path.empty() && same(t.nodes[(size_t)i].path, t.current);
            // Under This PC when it is there twice (a pinned place is also a folder of a drive).
            if (now && (t.cur < 0 || t.nodes[(size_t)i].in_pc))
                t.cur = i;
            if (t.model.rows()[(size_t)i].current != now) {
                ui::TreeRow r = t.model.rows()[(size_t)i];
                r.current     = now;
                t.model.set(i, r);
            }
        }
    };
    if (t.marked != now_key)
        look(t.marked);   // those marked before: unmarked
    look(now_key);
    t.marked = now_key;
}

void step_reveal(Tree& t);
void step_restore(Tree& t);

void collapse(Tree& t, int row)
{
    // A read on its way (the disk changed, F5) is let go: it opened the row
    // again, with its folders, when it came in after the row was closed.
    t.nodes[(size_t)row].loading = false;
    t.nodes[(size_t)row].again   = false;
    remove_rows(t, row + 1, end_of(t, row));
    ui::TreeRow r = t.model.rows()[(size_t)row];
    r.expanded    = false;
    t.model.set(row, r);
    mark_current(t);
    sync_watches();
}

// A subfolder as read: its name, and its path (a device's storage is named
// otherwise than its path says).
struct Sub
{
    std::wstring name, path;
    std::wstring key;   // `path` folded, on the reader (it was folded three times a subfolder on the frame thread)
};

void expand(Tree& t, int row, bool fresh = false);

// The subfolders of `path` arrived: they go in under its row, wherever it is by now.
// `error`: what stopped the read (Listing.error), 0 for none. A read that
// failed was taken for "no subfolders": F5 while a share was away for a moment,
// or a phone did not answer, took out everything open under the row and its
// arrow with it (the list keeps its rows on the same failure). Now: gone or
// refused, as before (nothing to show under it); any other failure leaves the
// row as it was; a read that stopped part way merges what it reached and
// takes nothing out.
void loaded(int pane, const std::wstring& path, const std::shared_ptr<std::vector<Sub>>& names,
            const std::shared_ptr<std::vector<std::wstring>>& hidden, uint32_t error)
{
    Tree* t = find(pane);
    if (!t)
        return;
    int row = -1;
    {
        std::wstring key = path;
        fold(key);
        if (const std::vector<int>* rows = rows_with(*t, key))
            for (const int i : *rows)
                if (t->nodes[(size_t)i].loading && same(t->nodes[(size_t)i].path, path)) {
                    row = i;
                    break;
                }
    }
    if (row < 0)
        return;
    static uint64_t tick           = 0;
    t->nodes[(size_t)row].loading = false;
    const bool hard = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND || error == ERROR_ACCESS_DENIED ||
                      error == ERROR_DIRECTORY;
    if (error != 0 && !hard && names->empty()) {
        // Could not be read just now: the row stays as it is (open with what
        // it shows, or closed with its arrow). Not read again for a change
        // that came meanwhile, and the reveal on its way stops here -- asked
        // again, each would read the place that does not answer over and over.
        t->nodes[(size_t)row].again       = false;
        t->nodes[(size_t)row].again_fresh = false;
        if (!t->wanted.empty() && within(path, t->wanted)) {
            t->wanted.clear();
            mark_current(*t);
        }
        step_restore(*t);
        return;
    }
    const bool part = error != 0 && !hard;   // stopped part way: what it did not reach is not gone
    t->nodes[(size_t)row].opened  = ++tick;
    if (part) {
        // (Looked up in a set: a find in the list for each was n * m.)
        std::vector<std::wstring>&       had = t->nodes[(size_t)row].hidden;
        std::unordered_set<std::wstring> known(had.begin(), had.end());
        for (std::wstring& h : *hidden)
            if (known.insert(h).second)
                had.push_back(std::move(h));
    } else
        t->nodes[(size_t)row].hidden = std::move(*hidden);
    t->nodes[(size_t)row].empty   = names->empty();
    ui::TreeRow r                 = t->model.rows()[(size_t)row];
    r.expanded                    = !names->empty();
    r.expandable                  = !names->empty();   // nothing under it: no arrow
    if (!(r == t->model.rows()[(size_t)row]))
        t->model.set(row, r);
    const bool in_pc = t->nodes[(size_t)row].in_pc;

    // The folders under it as they are now, into those it shows (none, when
    // it is opened; its own, when it is read again because the disk changed):
    // what went is taken out with all under it, what came goes in at its
    // place, and what stays keeps whatever is open under it.
    // Children are told apart by their paths (folded: Sub.key).
    struct Now
    {
        bool   shown = false;
        size_t sub   = 0;   // its index in `names`
    };
    std::unordered_map<std::wstring, Now> now;   // folded path -> shown already, which
    now.reserve(names->size());
    for (size_t i = 0; i < names->size(); ++i)
        now.emplace((*names)[i].key, Now{ false, i });
    std::vector<std::pair<int, int>> shown;       // each child shown: its rows [from, to)
    for (int i = row + 1, end = end_of(*t, row); i < end;) {
        const int next = end_of(*t, i);
        shown.push_back({ i, next });
        i = next;
    }
    // Those gone, taken out from the last; next to each other, in one go (one
    // by one, every row after them moved up again for each).
    int gone_from = -1, gone_to = -1;
    for (size_t k = shown.size(); k-- > 0;) {
        const auto it = now.find(t->nodes[(size_t)shown[k].first].key);
        if (it != now.end()) {
            it->second.shown = true;
            // Renamed in its case only ("photos" -> "Photos"): the same folder
            // by its folded key, so it stayed under its old name for good.
            const Sub& s = (*names)[it->second.sub];
            Node&      c = t->nodes[(size_t)shown[k].first];
            if (c.path != s.path) {
                const std::wstring was = c.path;
                c.path                 = s.path;
                ui::TreeRow cr         = t->model.rows()[(size_t)shown[k].first];
                cr.label               = narrow(s.name);
                t->model.set(shown[k].first, cr);
                // What is open under it says its new name too.
                for (int d = shown[k].first + 1; d < shown[k].second; ++d) {
                    Node& u = t->nodes[(size_t)d];
                    if (u.path.size() > was.size() && u.path[was.size()] == L'\\' && same(u.path.substr(0, was.size()), was))
                        u.path = s.path + u.path.substr(was.size());
                }
            }
            continue;
        }
        if (part)
            continue;   // (not reached by a read that stopped: it stays)
        if (gone_from >= 0 && shown[k].second == gone_from) {
            gone_from = shown[k].first;
            continue;
        }
        if (gone_from >= 0)
            remove_rows(*t, gone_from, gone_to);
        gone_from = shown[k].first;
        gone_to   = shown[k].second;
    }
    if (gone_from >= 0)
        remove_rows(*t, gone_from, gone_to);
    // Where the row's rows end, kept up as they go in: asked of the rows for
    // each subfolder, a folder of 50,000 subfolders was a pass over the rows
    // already in for each -- seconds of a frozen window.
    // Those that came are gathered and put in a run at a time.
    int                      at  = row + 1;
    int                      end = end_of(*t, row);
    std::vector<ui::TreeRow> run_rows;
    std::vector<Node>        run_nodes;
    auto flush_run = [&] {
        const int k = (int)run_rows.size();
        add_many(*t, at, run_rows, run_nodes);
        at += k;
        end += k;
    };
    for (const Sub& s : *names) {
        if (at < end && t->nodes[(size_t)at].key == s.key) {
            flush_run();
            at = end_of(*t, at);   // shown, and in its place
            continue;
        }
        const auto it = now.find(s.key);
        if (it != now.end() && it->second.shown)
            continue;              // shown, elsewhere among them (its order changed): left where it is
        run_rows.emplace_back();
        run_nodes.emplace_back();
        make_row(*t, Folder, r.depth + 1, s.name, s.path, in_pc, false, true, run_rows.back(), run_nodes.back(), &s.key);
    }
    flush_run();
    mark_current(*t);
    sync_watches();
    // A change that came during the read: read once more (what was read may not have it).
    if (t->nodes[(size_t)row].again) {
        const bool fresh                  = t->nodes[(size_t)row].again_fresh;
        t->nodes[(size_t)row].again       = false;
        t->nodes[(size_t)row].again_fresh = false;
        expand(*t, row, fresh);   // (closed meanwhile, collapse() let `again` go)
    }
    step_restore(*t);
    step_reveal(*t);
}

// ---- the readers ----------------------------------------------------------------
//
// The folders to read, read by a few workers: at most kMostReads at once, and
// on one disk (a drive, a share, a device) at most what it takes -- one on a
// hard disk, two otherwise. A thread was started for each folder: F5, or a
// tree put back with many folders open, read them all at once, and a hard
// disk sought back and forth between them.

struct ReadTask
{
    int          pane = 0;
    std::wstring path;
    bool         all = false, fresh = false;
    std::wstring lane;      // its disk
    int          most = 2;  // how many of its disk's may be read at once
};

const int kMostReads = 4;

std::mutex                           g_read_m;
std::deque<ReadTask>                 g_reads;
std::unordered_map<std::wstring, int> g_lane_busy;
int                                  g_readers = 0;

// The disk a path is on, from its text alone (nothing asked of the disk here).
std::wstring lane_of(const std::wstring& path)
{
    if (mtp::is_mtp(path)) {
        mtp::Where w;
        return mtp::split(path, w) ? L"mtp:" + w.device : std::wstring(L"mtp:");
    }
    std::wstring k;
    if (path.compare(0, 2, L"\\\\") == 0) {
        // "\\server\share": up to the share.
        size_t cut = path.find(L'\\', 2);
        if (cut != std::wstring::npos)
            cut = path.find(L'\\', cut + 1);
        k = path.substr(0, cut);
    } else
        k = path.substr(0, 2);
    fold(k);
    return k;
}

void read_task(const ReadTask& task);

void reader()
{
    std::unique_lock<std::mutex> lock(g_read_m);
    for (;;) {
        // The first in line whose disk has room.
        auto busy = [](const ReadTask& r) {
            const auto b = g_lane_busy.find(r.lane);
            return b != g_lane_busy.end() && b->second >= r.most;
        };
        auto it = g_reads.begin();
        while (it != g_reads.end() && busy(*it))
            ++it;
        if (it == g_reads.end()) {
            // Nothing that may start now: those waiting are on a disk being
            // read, and that disk's reader takes them when it is done.
            --g_readers;
            return;
        }
        const ReadTask task = std::move(*it);
        g_reads.erase(it);
        ++g_lane_busy[task.lane];
        lock.unlock();
        read_task(task);
        lock.lock();
        if (--g_lane_busy[task.lane] <= 0)
            g_lane_busy.erase(task.lane);
    }
}

void queue_read(ReadTask task)
{
    std::lock_guard<std::mutex> lock(g_read_m);
    g_reads.push_back(std::move(task));
    if (g_readers < kMostReads) {
        ++g_readers;
        std::thread(reader).detach();
    }
}

// `fresh` (F5): a device's folder asked of the device anew, not of what the engine keeps.
void expand(Tree& t, int row, bool fresh)
{
    Node& n = t.nodes[(size_t)row];
    if (n.loading || n.path.empty())
        return;
    n.loading   = true;
    ReadTask task;
    task.pane  = t.pane;
    task.path  = n.path;
    task.all   = cfg::b("tree.showHidden");
    task.fresh = fresh;
    task.lane  = lane_of(n.path);
    // (Asked here: the kind of a drive is kept once known; a device or a share: two.)
    task.most  = mtp::is_mtp(n.path) || n.path.compare(0, 2, L"\\\\") == 0 ? 2 : sizes::threads_for(n.path, 2);
    queue_read(std::move(task));
}

void read_task(const ReadTask& task)
{
    const int           pane  = task.pane;
    const std::wstring& path  = task.path;
    const bool          all   = task.all;
    const bool          fresh = task.fresh;
    {
        Listing           l;
        std::atomic<bool> never(false);
        // A device's folder through Filo's own engine (kept: no device round
        // trip once listed, unless F5), a disk's straight -- not under a folder
        // Filo is renaming, moving or deleting right now, nor on a drive being
        // ejected (watch::hold_off / hold_drive, as the folder sizes' walk):
        // this read's handle there made Windows refuse it. Refused, the row
        // stays as it is ("could not be read just now", loaded()).
        if (mtp::is_mtp(path))
            mtp::list(path, l, never, fresh);
        else {
            const watch::Reading reading(path);
            if (reading.ok())
                enumerate(path, l, never);
            else {
                l.dir   = path;
                l.error = ERROR_SHARING_VIOLATION;
            }
        }
        // Folders only, and not the hidden or system ones.
        Listing               dirs;
        std::vector<uint32_t> from;   // each kept entry's index in `l` (for its path)
        auto                  hidden = std::make_shared<std::vector<std::wstring>>();   // those left out, folded
        // The names moved, not copied (the entries point into them by offset,
        // so `l`'s entries read them from `dirs` as well): a folder of 100,000
        // files copied all its names to keep its few folders.
        dirs.names = std::move(l.names);
        for (uint32_t i = 0; i < (uint32_t)l.entries.size(); ++i) {
            const Entry& e = l.entries[i];
            if (!Listing::is_dir(e))
                continue;
            if (all || !(e.attrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) {
                dirs.entries.push_back(e);
                from.push_back(i);
            } else {
                std::wstring k(dirs.name(e), e.len);
                fold(k);
                hidden->push_back(std::move(k));
            }
        }
        std::vector<uint32_t> order;
        sort_order(dirs, SortSpec(), order);
        auto names = std::make_shared<std::vector<Sub>>();
        names->reserve(order.size());
        for (uint32_t i : order) {
            Sub s;
            s.name.assign(dirs.name(dirs.entries[i]), dirs.entries[i].len);
            if (from[i] < l.paths.size())
                s.path = l.paths[from[i]];
            else {
                s.path = path;
                if (s.path.back() != L'\\')
                    s.path += L'\\';
                s.path += s.name;
            }
            s.key = s.path;
            fold(s.key);
            names->push_back(std::move(s));
        }
        const std::wstring p     = path;
        const uint32_t     error = l.error;   // (why it stopped, if it did: loaded())
        dil::post([pane, p, names, hidden, error] { loaded(pane, p, names, hidden, error); });
    }
}

// One step down towards `wanted`: the deepest row that holds it is opened,
// and the rows it brings call this again.
void step_reveal(Tree& t)
{
    if (t.wanted.empty())
        return;
    // The rows that can hold it are those of `wanted` itself and of each folder
    // above it ("C:\a\b", "C:\a", "C:\"): looked up by those (rows_with()), not
    // by a pass over every row at each step down.
    int best = -1;
    {
        auto consider = [&](const std::wstring& prefix) {
            std::wstring key = prefix;
            fold(key);
            const std::vector<int>* rows = rows_with(t, key);
            if (!rows)
                return;
            for (const int i : *rows) {
                const Node& n = t.nodes[(size_t)i];
                if (n.in_pc && within(n.path, t.wanted) && (best < 0 || n.path.size() > t.nodes[(size_t)best].path.size()))
                    best = i;
            }
        };
        consider(t.wanted);
        for (size_t cut = t.wanted.size(); cut-- > 0;)
            if (t.wanted[cut] == L'\\') {
                consider(t.wanted.substr(0, cut + 1));   // "C:\" (a root keeps its '\')
                if (cut > 0)
                    consider(t.wanted.substr(0, cut));
            }
    }
    if (best < 0 || same(t.nodes[(size_t)best].path, t.wanted)) {
        t.wanted.clear();
        mark_current(t);
        return;
    }
    // Being read (opened, or read again for a change): loaded() comes back here.
    // (It gave up: a folder made a moment ago was not under its parent yet.)
    if (t.nodes[(size_t)best].loading)
        return;
    const ui::TreeRow& r = t.model.rows()[(size_t)best];
    if (r.expanded) {
        // The next folder down is one its read left out (hidden or system, the
        // tree not showing them): no further, and not read again for it. (Every
        // folder gone to in AppData read its open parent once more -- on a
        // share, a round trip each time.)
        const Node&  n    = t.nodes[(size_t)best];
        size_t       from = n.path.size();
        while (from < t.wanted.size() && t.wanted[from] == L'\\')
            ++from;
        const size_t cut  = t.wanted.find(L'\\', from);
        std::wstring next = t.wanted.substr(from, cut == std::wstring::npos ? std::wstring::npos : cut - from);
        fold(next);
        if (!next.empty() && std::find(n.hidden.begin(), n.hidden.end(), next) != n.hidden.end()) {
            t.wanted.clear();
            mark_current(t);
            return;
        }
    }
    if (r.expanded && t.reread != t.nodes[(size_t)best].key) {
        // Open, and the next folder not under it: maybe made since it was
        // read (the watch's batch not in yet). Read once more, then no further.
        t.reread = t.nodes[(size_t)best].key;
        expand(t, best);
        return;
    }
    if (r.expanded || !r.expandable) {
        // Open already and it is not there (hidden, or gone): no further.
        t.wanted.clear();
        mark_current(t);
        return;
    }
    expand(t, best);
}

// The rows to open again that are in the tree now are opened; their
// subfolders, when they arrive, call this again. Once nothing is being read
// any more, what was not found (gone, hidden, a section switched off) is let go.
void step_restore(Tree& t)
{
    if (t.restoring.empty())
        return;
    // The rows still to open, by their folded paths (each row was compared
    // with every one of them: a tree put back with many folders open did rows
    // times those at every folder that came in).
    std::unordered_multimap<std::wstring, size_t> want;   // folded path -> its place in `restoring`
    want.reserve(t.restoring.size());
    for (size_t k = 0; k < t.restoring.size(); ++k) {
        std::wstring key = t.restoring[k].second;
        fold(key);
        want.emplace(std::move(key), k);
    }
    std::vector<uint8_t> taken(t.restoring.size(), 0);
    std::string          section;
    bool                 busy = false;
    for (size_t i = 0; i < t.nodes.size(); ++i) {
        const ui::TreeRow& r = t.model.rows()[i];
        if (r.kind == Section) {
            section = r.label;
            continue;
        }
        if (t.nodes[i].loading) {
            busy = true;
            continue;
        }
        if (r.expanded || !r.expandable || t.nodes[i].path.empty())
            continue;
        const auto range = want.equal_range(t.nodes[i].key);
        for (auto it = range.first; it != range.second; ++it) {
            const size_t k = it->second;
            if (taken[k] || t.restoring[k].first != section || !same(t.restoring[k].second, t.nodes[i].path))
                continue;
            taken[k] = 1;
            expand(t, (int)i);   // only marks it loading; its rows come in loaded()
            busy = true;
            break;
        }
    }
    if (!busy)
        t.restoring.clear();
    else {
        // Those opened now leave the list (in its order, as erase() left it).
        size_t to = 0;
        for (size_t k = 0; k < t.restoring.size(); ++k)
            if (!taken[k])
                t.restoring[to++] = std::move(t.restoring[k]);
        t.restoring.resize(to);
    }
}

std::vector<std::string> open_rows_of(const Tree& t)
{
    std::vector<std::string> out;
    std::string              section;
    for (size_t i = 0; i < t.nodes.size(); ++i) {
        const ui::TreeRow& r = t.model.rows()[i];
        if (r.kind == Section)
            section = r.label;
        else if (r.expanded && !t.nodes[i].path.empty())
            out.push_back(section + "\t" + narrow(t.nodes[i].path));
    }
    return out;
}

void restore_rows(Tree& t, const std::vector<std::string>& rows)
{
    t.restoring.clear();
    for (const std::string& s : rows) {
        const size_t tab = s.find('\t');
        if (tab != std::string::npos && tab + 1 < s.size())
            t.restoring.emplace_back(s.substr(0, tab), widen(s.substr(tab + 1)));
    }
    step_restore(t);
}

// ---- the opened folders follow the disk ------------------------------------------
//
// Each opened folder is watched (src/watch.h; the folder itself, not what is
// under it), one watch for a folder however many windows have it open, and
// the kMostWatched opened last when there are more. A change that adds or
// takes away one of its folders has it read again and merged (loaded()).

const size_t kMostWatched = 64;

struct Watched
{
    std::wstring  path;
    watch::Handle handle;   // null: it could not start, or it failed since
    uint64_t      id = 0;   // which start this is (a batch of an earlier one is dropped)
};
std::unordered_map<std::wstring, Watched> g_watched;   // folded path -> its watch
uint64_t                                  g_watch_ids = 0;

std::wstring folded(const std::wstring& s)
{
    std::wstring k = s;
    fold(k);
    return k;
}

// Whether the batch changes which folders `row` has under it.
bool changes_folders(const Tree& t, int row, const watch::Batch& b)
{
    if (b.overflow || b.relist)
        return true;   // (relist: too many names came to be told: read again)
    // The batch's names first (few): what went, and the folders there now --
    // wanted (shown) or not (hidden since). A batch of files only touches no
    // row: the children are not looked at at all (a row with 50,000
    // subfolders made a set of them all for every batch of a busy folder).
    // folded name -> 0 gone, 1 folder wanted, 2 folder not wanted; and a wanted one's name as it is now
    std::unordered_map<std::wstring, std::pair<int, std::wstring>> asked;
    for (const std::wstring& name : b.gone)
        asked.emplace(folded(name), std::make_pair(0, std::wstring()));
    const bool all = cfg::b("tree.showHidden");
    for (const Entry& e : b.present.entries) {
        if (!Listing::is_dir(e))
            continue;
        const bool         wanted = all || !(e.attrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM));
        const std::wstring name(b.present.name(e), e.len);
        asked[folded(name)] = { wanted ? 1 : 2, name };   // (here now wins over gone)
    }
    if (asked.empty())
        return false;
    // Then one pass over the children by their kept folded names.
    size_t wanted_seen = 0;
    for (int i = row + 1, end = end_of(t, row); i < end; i = end_of(t, i)) {
        const Node& c  = t.nodes[(size_t)i];
        const auto  it = asked.find(c.leaf);
        if (it == asked.end())
            continue;
        if (it->second.first != 1)
            return true;   // shown, and gone or hidden since
        // Shown, and renamed in its case only: its row says the old name.
        const std::wstring& name = it->second.second;
        if (c.path.size() < name.size() || c.path.compare(c.path.size() - name.size(), name.size(), name) != 0)
            return true;
        ++wanted_seen;
    }
    // A wanted folder not among them: one that came.
    size_t wanted_all = 0;
    for (const auto& a : asked)
        wanted_all += a.second.first == 1 ? 1 : 0;
    return wanted_seen != wanted_all;
}

// Rows found empty whose folder is being looked at again (check_empty): one look at a time each.
std::unordered_set<std::wstring> g_checking;

// A row found empty heard more than could be told (overflow, relist): whether
// it has a folder the tree shows now is asked on a thread, and its arrow comes
// back only if so.
void check_empty(const std::wstring& key, const std::wstring& path)
{
    if (path.empty() || !g_checking.insert(key).second)
        return;
    const bool all = cfg::b("tree.showHidden");
    std::thread([key, path, all] {
        std::wstring pattern = path;
        if (pattern.back() != L'\\')
            pattern += L'\\';
        pattern += L'*';
        bool             any = false;
        WIN32_FIND_DATAW f;
        // Not under a folder Filo is renaming, moving or deleting right now
        // (watch::hold_off), as read_task(): this look's handle made Windows
        // refuse it. Refused: no arrow now; the folder's next batch asks again.
        const watch::Reading reading(path);
        const HANDLE     h = !reading.ok() ? INVALID_HANDLE_VALUE
                                           : ::FindFirstFileExW(long_path(pattern).c_str(), FindExInfoBasic, &f,
                                                                FindExSearchLimitToDirectories, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                    (f.cFileName[0] == L'.' && (f.cFileName[1] == 0 || (f.cFileName[1] == L'.' && f.cFileName[2] == 0))))
                    continue;
                if (all || !(f.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)))
                    any = true;
            } while (!any && ::FindNextFileW(h, &f));
            ::FindClose(h);
        }
        dil::post([key, any] {
            g_checking.erase(key);
            if (!any)
                return;
            bool rearmed = false;
            for (auto& it : g_trees) {
                Tree&                   t    = *it.second;
                const std::vector<int>* rows = rows_with(t, key);
                if (!rows)
                    continue;
                for (const int i : *rows) {
                    Node& m = t.nodes[(size_t)i];
                    if (m.empty && !m.loading && !t.model.rows()[(size_t)i].expanded && m.key == key) {
                        m.empty       = false;
                        ui::TreeRow r = t.model.rows()[(size_t)i];
                        r.expandable  = true;
                        t.model.set(i, r);
                        rearmed       = true;
                    }
                }
            }
            if (rearmed)
                sync_watches();
        });
    }).detach();
}

void on_watch(const std::wstring& key, uint64_t id, const std::shared_ptr<watch::Batch>& b)
{
    const auto w = g_watched.find(key);
    if (w == g_watched.end() || w->second.id != id || !w->second.handle)
        return;   // let go meanwhile (or started again since: F5)
    if (b->failed) {
        // The folder went (the folder above it, when that is open, takes its
        // row out) or cannot be watched: not asked again until it is reopened,
        // or F5 (retry_watches()) -- a share away for a moment had its folders
        // follow the disk no more for the rest of the run.
        watch::stop(w->second.handle);
        return;
    }
    bool rearmed = false;
    for (auto& it : g_trees) {
        Tree& t = *it.second;
        // Its rows only (by the index; nothing below adds or takes out a row).
        const std::vector<int>* rows = rows_with(t, key);
        if (!rows)
            continue;
        for (const int i : *rows) {
            Node& m = t.nodes[(size_t)i];
            // Found empty, and a folder came: its arrow back (not opened unasked).
            if (m.empty && !m.loading && !t.model.rows()[(size_t)i].expanded && m.key == key) {
                if (b->overflow || b->relist) {
                    // Too many changes to be told one by one (a big download into
                    // it): looked at off this thread -- the arrow only for a folder
                    // there. (It came back for any burst of files, and its click
                    // found the folder empty again.)
                    check_empty(key, m.path);
                    continue;
                }
                if (changes_folders(t, i, *b)) {
                    m.empty        = false;
                    ui::TreeRow r  = t.model.rows()[(size_t)i];
                    r.expandable   = true;
                    t.model.set(i, r);
                    rearmed        = true;
                }
                continue;
            }
            // (Loading and not open yet: its first read, which may miss it too.)
            if (m.path.empty() || !(t.model.rows()[(size_t)i].expanded || m.loading) || m.key != key)
                continue;
            if (m.loading)
                m.again = true;   // being read: once more when that is in (it may have missed this)
            else if (changes_folders(t, i, *b))
                expand(t, i);   // read again; loaded() merges what it finds
        }
    }
    if (rearmed)
        sync_watches();   // (its watch is let go: the arrow says the rest)
}

void sync_watches()
{
    // Every folder open in some tree (or found empty), ranked: expanded first, then by when opened last.
    std::unordered_map<std::wstring, std::pair<uint64_t, std::wstring>> open;
    for (auto& it : g_trees) {
        const Tree& t = *it.second;
        for (size_t i = 0; i < t.nodes.size(); ++i) {
            const Node& n = t.nodes[i];
            if (n.path.empty() || !(t.model.rows()[i].expanded || n.empty) || shellfolder::is_shell(n.path))
                continue;
            // Expanded rows first, then those found empty (watched only for their
            // arrow): by when opened alone, empty rows -- always the newest --
            // took the watches of the open folders above them past kMostWatched.
            const uint64_t rank = n.opened | (t.model.rows()[i].expanded ? (1ull << 63) : 0);
            auto&          slot = open[n.key];
            if (rank >= slot.first)
                slot = { rank, n.path };
        }
    }
    if (open.size() > kMostWatched) {
        std::vector<uint64_t> ticks;
        for (const auto& o : open)
            ticks.push_back(o.second.first);
        std::nth_element(ticks.begin(), ticks.end() - (ptrdiff_t)kMostWatched, ticks.end());
        const uint64_t least = ticks[ticks.size() - kMostWatched];
        for (auto o = open.begin(); o != open.end();)
            o = o->second.first < least ? open.erase(o) : std::next(o);
    }
    for (auto w = g_watched.begin(); w != g_watched.end();) {
        if (open.count(w->first)) {
            ++w;
            continue;
        }
        watch::stop(w->second.handle);
        w = g_watched.erase(w);
    }
    for (const auto& o : open) {
        if (g_watched.count(o.first))
            continue;
        const std::wstring key = o.first;
        const uint64_t     id  = ++g_watch_ids;
        Watched            w;
        w.path   = o.second.second;
        w.id     = id;
        w.handle = watch::start(w.path, false, [key, id](std::shared_ptr<watch::Batch> b) {
            dil::post([key, id, b] { on_watch(key, id, b); });
        }, false, true);
        g_watched.emplace(key, std::move(w));   // with no handle too: a folder that cannot be watched is not tried again and again
    }
}

// F5: the watches that could not start, or failed since, are tried again.
void retry_watches()
{
    bool any = false;
    for (auto w = g_watched.begin(); w != g_watched.end();) {
        if (w->second.handle) {
            ++w;
            continue;
        }
        w   = g_watched.erase(w);
        any = true;
    }
    if (any)
        sync_watches();
}

// The drives as they are now, into a tree's This PC section: one that went is
// taken out with all under it, one that came goes in at its letter's place.
void sync_drives(Tree& t)
{
    int head = -1;
    for (int i = 0; i < (int)t.nodes.size(); ++i)
        if (t.model.rows()[(size_t)i].kind == Section && t.model.rows()[(size_t)i].label == "This PC") {
            head = i;
            break;
        }
    if (head < 0)
        return;
    // The drives start after Overview, when it is there.
    if (head + 1 < (int)t.nodes.size() && t.nodes[(size_t)head + 1].path == shellfolder::kOverview)
        ++head;
    std::vector<std::wstring> drives;
    wchar_t                   all[512];
    const DWORD               n = ::GetLogicalDriveStringsW(511, all);
    for (const wchar_t* d = all; n > 0 && n < 512 && *d; d += wcslen(d) + 1)
        if (::GetDriveTypeW(d) != DRIVE_NO_ROOT_DIR)
            drives.push_back(d);
    // Those shown, from the last: out when no longer there.
    std::vector<std::pair<int, int>> shown;
    for (int i = head + 1; i < (int)t.nodes.size() && t.model.rows()[(size_t)i].kind != Section;) {
        const int next = end_of(t, i);
        shown.push_back({ i, next });
        i = next;
    }
    for (size_t k = shown.size(); k-- > 0;) {
        bool there = false;
        for (const std::wstring& d : drives)
            there = there || same(d, t.nodes[(size_t)shown[k].first].path);
        if (!there)
            remove_rows(t, shown[k].first, shown[k].second);
    }
    int at = head + 1;
    for (const std::wstring& d : drives) {
        const bool here = at < (int)t.nodes.size() && t.model.rows()[(size_t)at].kind == Drive;
        if (here && same(t.nodes[(size_t)at].path, d)) {
            at = end_of(t, at);
            continue;
        }
        add(t, at++, Drive, 1, d.substr(0, 2), d, true);
    }
    mark_current(t);
}

// The devices as they are now, into a tree's Devices section: one that went
// is taken out with all under it, one that came goes in; the heading comes
// and goes with them. What is open under a device that stays, stays open.
void sync_devices(Tree& t)
{
    struct Want
    {
        std::wstring name, path;
        bool         openable;
    };
    std::vector<Want> want;
    if (cfg::b("tree.devices"))
        for (const mtp::Device& d : mtp::devices())
            want.push_back({ d.name, mtp::open_path(d.key), !d.storages.empty() });
    int head = -1;
    for (int i = 0; i < (int)t.nodes.size(); ++i)
        if (t.model.rows()[(size_t)i].kind == Section && t.model.rows()[(size_t)i].label == "Devices") {
            head = i;
            break;
        }
    auto section_end = [&](int from) {
        int i = from + 1;
        while (i < (int)t.nodes.size() && t.model.rows()[(size_t)i].kind != Section)
            ++i;
        return i;
    };
    if (want.empty()) {
        if (head >= 0) {
            remove_rows(t, head, section_end(head));
            mark_current(t);
        }
        return;
    }
    if (head < 0) {
        // Before Places, else before Storage, else last.
        int at = t.storage_at >= 0 ? t.storage_at : (int)t.nodes.size();
        for (int i = 0; i < (int)t.nodes.size(); ++i)
            if (t.model.rows()[(size_t)i].kind == Section && t.model.rows()[(size_t)i].label == "Places") {
                at = i;
                break;
            }
        add(t, at, Section, 0, L"Devices", L"", false);   // (where Storage starts, with Places off: above it, add())
        head = at;
    }
    // Those shown, from the last: out when no longer wanted.
    std::vector<std::pair<int, int>> shown;
    for (int i = head + 1; i < (int)t.nodes.size() && t.model.rows()[(size_t)i].kind != Section;) {
        const int next = end_of(t, i);
        shown.push_back({ i, next });
        i = next;
    }
    for (size_t k = shown.size(); k-- > 0;) {
        bool there = false;
        for (const Want& w : want)
            there = there || same(w.path, t.nodes[(size_t)shown[k].first].path);
        if (!there)
            remove_rows(t, shown[k].first, shown[k].second);
    }
    int at = head + 1;
    for (const Want& w : want) {
        // Its row anywhere in the section, not only at `at`: the devices may
        // come in another order than they are shown, and one shown further
        // down was put in a second time. One found there stays where it is
        // (with what is open under it); only the order is then not theirs.
        int found = -1;
        for (int i = head + 1; i < (int)t.nodes.size() && t.model.rows()[(size_t)i].kind != Section; i = end_of(t, i))
            if (t.model.rows()[(size_t)i].kind == Drive && same(t.nodes[(size_t)i].path, w.path)) {
                found = i;
                break;
            }
        if (found >= 0) {
            ui::TreeRow r = t.model.rows()[(size_t)found];
            if (r.label != narrow(w.name) || (!r.expanded && r.expandable != w.openable)) {
                r.label      = narrow(w.name);
                r.expandable = r.expanded || w.openable;
                t.model.set(found, r);
            }
            if (found >= at)
                at = end_of(t, found);
            continue;
        }
        add(t, at++, Drive, 1, w.name, w.path, true, false, w.openable);
    }
    mark_current(t);
    step_reveal(t);
}

} // namespace

void devices_changed()
{
    for (auto& it : g_trees)
        sync_devices(*it.second);
}

void folder_changed(const std::wstring& folder)
{
    std::wstring key = folder;
    fold(key);
    for (auto& it : g_trees) {
        Tree&                   t    = *it.second;
        const std::vector<int>* rows = rows_with(t, key);   // (expand() below only marks a row: no row comes or goes)
        if (!rows)
            continue;
        for (const int i : *rows) {
            Node& n = t.nodes[(size_t)i];
            if (!(t.model.rows()[(size_t)i].expanded || n.loading) || !same(n.path, folder))
                continue;
            if (n.loading)
                n.again = true;   // once more when the read on its way is in
            else
                expand(t, i);   // read again (from what the engine keeps); loaded() merges it
        }
    }
}

void drives_changed()
{
    for (auto& it : g_trees)
        sync_drives(*it.second);
    sync_watches();
}

void watch_again() { retry_watches(); }

void refresh(int pane)
{
    Tree* t = find(pane);
    if (!t)
        return;
    for (int i = 0; i < (int)t->nodes.size(); ++i) {
        const ui::TreeRow& r = t->model.rows()[(size_t)i];
        Node&              n = t->nodes[(size_t)i];
        if (n.path.empty() || r.kind == Section || r.kind == Storage || (shellfolder::is_shell(n.path) && !mtp::is_mtp(n.path)))
            continue;
        if (r.expanded && n.loading) {
            n.again       = true;   // a read on its way: F5's own once it is in
            n.again_fresh = true;
        } else if (r.expanded)
            expand(*t, i, true);   // read again and merged (only marks it: the rows come in loaded())
        // (A pinned folder too -- a Place, as a Recent row is, but one that opens:
        // found empty once, F5 left it without its arrow.)
        else if (!r.expandable && (r.kind == Folder || r.kind == Drive || n.pin >= 0)) {
            ui::TreeRow now = r;   // found empty once: it may have folders by now
            now.expandable  = true;
            t->model.set(i, now);
            n.empty         = false;
        }
    }
    retry_watches();
}

void create(int pane)
{
    auto t  = std::make_unique<Tree>();
    t->pane = pane;
    fill(*t);
    g_trees.emplace(pane, std::move(t));
}

void destroy(int pane)
{
    g_trees.erase(pane);
    sync_watches();
}

void set_storage(const std::vector<ui::DriveRow>& drives)
{
    g_storage = drives;
    for (auto& it : g_trees)
        storage(*it.second);
}

void rebuild_all()
{
    for (auto& it : g_trees) {
        Tree& t = *it.second;
        // Kept open across a settings change too, when the tree's state is kept.
        const std::vector<std::string> open = cfg::b("tree.keepOpen") ? open_rows_of(t) : std::vector<std::string>();
        t.model.assign(std::vector<ui::TreeRow>());
        t.nodes.clear();
        t.by_key_stale = true;
        fill(t);
        t.wanted = cfg::b("tree.follow") ? t.current : std::wstring();
        t.reread.clear();
        mark_current(t);
        restore_rows(t, open);
        step_reveal(t);
    }
    sync_watches();
}

dil::Model<ui::TreeRow>* rows(int pane)
{
    static dil::VecModel<ui::TreeRow> none;
    Tree* t = find(pane);
    return t ? &t->model : &none;
}

int current_row(int pane)
{
    Tree* t = find(pane);
    return t ? t->cur : -1;
}

void toggle(int pane, int row)
{
    Tree* t = find(pane);
    if (!t || row < 0 || row >= (int)t->nodes.size())
        return;
    t->wanted.clear();   // the user's own opening and closing wins
    if (t->model.rows()[(size_t)row].expanded)
        collapse(*t, row);
    else
        expand(*t, row);
}

bool can_open(int pane, int row)
{
    Tree* t = find(pane);
    if (!t || row < 0 || row >= (int)t->nodes.size())
        return false;
    const ui::TreeRow& r = t->model.rows()[(size_t)row];
    return r.kind != Section && r.expandable && !r.expanded;
}

void pins_changed()
{
    bool gone = false;
    for (auto& it : g_trees)
        gone = refill(*it.second, L"Pinned") || gone;
    if (gone)
        sync_watches();   // (an opened pin taken out: its watch goes)
}

void recent_changed()
{
    bool gone = false;
    for (auto& it : g_trees)
        gone = refill(*it.second, L"Recent") || gone;
    if (gone)
        sync_watches();
}

int pin_of(int pane, int row)
{
    Tree* t = find(pane);
    return t && row >= 0 && row < (int)t->nodes.size() ? t->nodes[(size_t)row].pin : -1;
}

int pin_drop(int pane, int from_row, int over_row, int& line_row, bool& below)
{
    line_row = -1;
    below    = false;
    Tree* t  = find(pane);
    if (!t)
        return -1;
    const int n = (int)t->nodes.size();
    if (from_row < 0 || from_row >= n || t->nodes[(size_t)from_row].pin < 0)
        return -1;
    const auto&      rows = t->model.rows();
    std::vector<int> at;   // the pins' rows, top to bottom
    int              from = -1;
    for (int i = 0; i < n; ++i)
        if (t->nodes[(size_t)i].pin >= 0) {
            if (i == from_row)
                from = (int)at.size();
            at.push_back(i);
        }
    // A pin's block: it and the subfolders open under it.
    auto block_end = [&](int r) {
        int j = r + 1;
        while (j < n && t->nodes[(size_t)j].pin < 0 && rows[(size_t)j].kind != Section &&
               rows[(size_t)j].depth > rows[(size_t)r].depth)
            ++j;
        return j - 1;
    };
    // The pin whose block the pointer is over (above the first: the first;
    // past the last one's block, in another section: the last).
    int k = -1;
    for (size_t i = 0; i < at.size(); ++i)
        if (at[i] <= over_row)
            k = (int)i;
    int to;
    if (k < 0)
        to = 0;
    else if (k == (int)at.size() - 1 && over_row > block_end(at[(size_t)k]))
        to = k;
    else if (k > from)
        to = k;   // down onto a pin or into its subfolders: after it
    else if (k < from)
        to = over_row == at[(size_t)k] ? k : k + 1;   // up: before the pin reached, after it while still in its subfolders
    else
        to = from;
    if (to == from)
        return -1;
    if (to < from)
        line_row = at[(size_t)to];
    else {
        line_row = block_end(at[(size_t)to]);
        below    = true;
    }
    return t->nodes[(size_t)at[(size_t)to]].pin;
}

bool is_heading(int pane, int row, const std::string& title)
{
    Tree* t = find(pane);
    return t && row >= 0 && row < (int)t->nodes.size() && t->model.rows()[(size_t)row].kind == Section &&
           t->model.rows()[(size_t)row].label == title;
}

std::string path_of(int pane, int row)
{
    Tree* t = find(pane);
    return t && row >= 0 && row < (int)t->nodes.size() ? narrow(t->nodes[(size_t)row].path) : std::string();
}

void reveal(int pane, const std::wstring& path)
{
    Tree* t = find(pane);
    if (!t)
        return;
    t->current = path;
    t->wanted  = cfg::b("tree.follow") ? path : std::wstring();
    t->reread.clear();
    mark_current(*t);
    step_reveal(*t);
}

std::vector<std::string> open_rows(int pane)
{
    Tree* t = find(pane);
    return t ? open_rows_of(*t) : std::vector<std::string>();
}

void restore(int pane, const std::vector<std::string>& rows)
{
    if (Tree* t = find(pane))
        restore_rows(*t, rows);
}

} // namespace tree
} // namespace fx

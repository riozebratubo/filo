// The palette -- see palette.h.

#include "src/palette.h"
#include "src/work.h"

#include "src/bridge.h"
#include "src/commands.h"
#include "src/icons.h"
#include "src/keys.h"
#include "src/listing.h"
#include "src/session.h"
#include "src/shellfolder.h"
#include "src/watch.h"

#include "dil/runtime/dil_after.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace palette {

namespace {

enum Kind { Folder = 1, Action = 2, Command = 3 };

struct Hit
{
    ui::PaletteRow row;
    int            tier  = 0;   // 2 holds it as written, 1 its letters in order; 0 nothing typed
    int            score = 0;   // how well within its tier (listing.h match_score: whole name, start, word starts...)
    int            order = 0;   // where it came from (recent first, then pinned): between equals
    // The name and what was typed, kept for row.rich: styled only for the lines
    // shown (publish), not for each of up to 5,000 folders that matched.
    fx::PathStr    name;
    fx::PathStr    needle;
};

std::unordered_map<int, std::unique_ptr<dil::VecModel<ui::PaletteRow>>> g_rows;

dil::VecModel<ui::PaletteRow>& model(int pane)
{
    auto& m = g_rows[pane];
    if (!m)
        m = std::make_unique<dil::VecModel<ui::PaletteRow>>();
    return *m;
}

fx::PathStr leaf(const fx::PathStr& p)
{
    fx::PathStr s = p;
    while (s.size() > fx::kRootLen && s.back() == fx::kSep)
        s.pop_back();
    const size_t cut = s.find_last_of(fx::kSep);
    return cut == fx::PathStr::npos || cut + 1 >= s.size() ? s : s.substr(cut + 1);
}

// The name as styled text, the letters that matched in bold.
std::string marked(const fx::PathStr& name, const fx::PathStr& needle)
{
    std::vector<int> hits;   // the letters of the best way it matches (what ranked it)
    if (!needle.empty())
        match_score(name.data(), (int)name.size(), needle.data(), (int)needle.size(), true, &hits);
    std::string out;
    size_t      h    = 0;
    bool        bold = false;
    for (int i = 0; i < (int)name.size(); ++i) {
        const fx::Char ch = name[(size_t)i];
        // A pair of surrogates (an emoji) is one letter: bold when either half
        // matched, and both halves' hits passed over (as bridge.cpp marked()).
        const int n = (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < (int)name.size()) ? 2 : 1;
        while (h < hits.size() && hits[h] < i)
            ++h;
        const bool hit = h < hits.size() && hits[h] < i + n;
        if (hit != bold) {
            out += hit ? "<b>" : "</b>";
            bold = hit;
        }
        if (ch == FX_T('&'))
            out += "&amp;";
        else if (ch == FX_T('<'))
            out += "&lt;";
        else if (ch == FX_T('>'))
            out += "&gt;";
        else {
            out += narrow(name.data() + i, n);
            i += n - 1;
        }
    }
    if (bold)
        out += "</b>";
    return out;
}

// How well `name` matches (0 none); nothing typed matches everything.
int tier_of(const fx::PathStr& name, const fx::PathStr& needle)
{
    if (needle.empty())
        return 3;
    return match(name.data(), (int)name.size(), needle.data(), (int)needle.size(), true);
}

void add(std::vector<Hit>& out, int kind, const fx::PathStr& name, const std::string& detail, const std::string& id,
         const std::string& icon, const fx::PathStr& needle, int order)
{
    const int t = tier_of(name, needle);
    if (t == 0)
        return;
    Hit h;
    h.row.kind   = kind;
    h.row.title  = narrow(name);
    h.row.detail = detail;
    h.row.id     = id;
    h.row.icon   = icon;
    h.tier       = t;
    h.score      = needle.empty() ? 0 : match_score(name.data(), (int)name.size(), needle.data(), (int)needle.size(), true);
    h.order      = order;
    if (!needle.empty()) {
        h.name   = name;
        h.needle = needle;
    }
    out.push_back(std::move(h));
}

// A path is being typed ("D:\dev\an", "\\server\sh"), not a name to find.
bool path_like(const fx::PathStr& typed)
{
    return typed.find(fx::kSep) != fx::PathStr::npos || (typed.size() >= 2 && (fx::kDrivePaths && typed[1] == FX_T(':')));
}

// A typed path made whole: "sub\x" and "..\x" from the window's folder
// `base`, "\Windows" on its drive (or share) -- as the path box takes them. It
// was read from Filo's own current folder, which nobody sees, while the pick
// went to the window's: the list and where it went could differ. What the
// user typed stays as typed otherwise (a last '\' means "list it").
fx::PathStr whole(const fx::PathStr& typed, const fx::PathStr& base)
{
    const bool drive = typed.size() >= 2 && (fx::kDrivePaths && typed[1] == FX_T(':'));
    const bool unc   = typed.compare(0, 2, FX_T("\\\\")) == 0;
    if (drive || unc || base.empty())
        return typed;
    if (!typed.empty() && typed[0] == fx::kSep) {
        if (base.size() >= 2 && (fx::kDrivePaths && base[1] == FX_T(':')))
            return base.substr(0, 2) + typed;
        if (base.compare(0, 2, FX_T("\\\\")) == 0) {
            const size_t server = base.find(fx::kSep, 2);
            const size_t share  = server == fx::PathStr::npos ? server : base.find(fx::kSep, server + 1);
            return base.substr(0, share) + typed;
        }
        return typed;
    }
    return (base.back() == fx::kSep ? base : base + FX_SEP) + typed;
}

// "C:\a\..\b" as "C:\b" (the shown and picked paths; the disk takes either).
fx::PathStr tidy(const fx::PathStr& p)
{
    if (p.find(FX_SEP FX_T(".")) == fx::PathStr::npos)
        return p;
    fx::PathStr full = os::full_path(p);
    if (full.empty())
        return p;
    if (!p.empty() && p.back() == fx::kSep && full.back() != fx::kSep)
        full += fx::kSep;
    return full;
}

// A typed path's folder, listed once for the letters typed after its last
// '\': each letter listed the whole folder again (on a share, seconds of
// waiting a letter for the same answer). Its folders only, hidden ones with
// their attributes (hidden as asked at each use). Kept a few seconds, so a
// folder made meanwhile shows soon. One a window, used only by that window's
// worker (ask_worker()).
struct DirList
{
    struct Sub
    {
        fx::PathStr name;
        uint32_t        attrs = 0;
    };
    fx::PathStr                           key;   // the folder, folded
    std::chrono::steady_clock::time_point at;
    bool                                  ok = false;   // it could be read
    std::vector<Sub>                      subs;
};

const DirList& list_dir(const fx::PathStr& dir, DirList& d)
{
    fx::PathStr key = dir;
    fold(key);
    const auto now = std::chrono::steady_clock::now();
    if (!d.key.empty() && d.key == key && now - d.at < std::chrono::seconds(4))
        return d;
    d.subs.clear();
    // Not under a folder Filo is renaming, moving or deleting right now
    // (watch::hold_off), as the tree's reads: this listing's handle made
    // Windows refuse it. Refused: not listed, and not kept as an answer.
    const watch::Reading reading(dir);
    if (!reading.ok()) {
        d.key.clear();
        d.ok = false;
        return d;
    }
    d.key = key;
    // Folders are all it keeps: asked for those alone, which a file system
    // that can (as a share's server may) answers without the files -- a
    // folder of 50,000 files and a few folders came over whole. (Only a
    // hint to Windows: files that still come are passed over below.)
    bool           opened = false;
    const uint32_t e      = os::list_dir(long_path(dir + FX_T("*")), os::kListFolders, [&](const os::DirItem& f) {
        if (!(f.attrs & os::kAttrDir) ||
            (f.name[0] == FX_T('.') && (f.name[1] == 0 || (f.name[1] == FX_T('.') && f.name[2] == 0))))
            return true;
        DirList::Sub s;
        s.name  = f.name;
        s.attrs = f.attrs;
        d.subs.push_back(std::move(s));
        return true;
    }, &opened);
    // (Nothing matched -- a drive's root with files and no folders, asked for
    // folders alone -- is a folder listed, with none in it: when the folder
    // is there, asked once more in that case only.)
    d.ok = opened;
    if (!d.ok && e == os::err::not_found) {
        const uint32_t a = os::attrs(long_path(dir));
        d.ok             = a != os::kAttrNone && (a & os::kAttrDir);
    }
    d.at = std::chrono::steady_clock::now();   // (from the answer: a slow share's listing is not old at once)
    return d;
}

// What a typed path's listing told of the path itself (folders()).
struct Told
{
    bool asked  = false;   // a path was typed and its folder asked
    bool listed = false;   // ...and listed
    bool folder = false;   // the path is a folder: the one listed, or one of its folders by its whole name
};

// `cache`: the window's last listed folder (a typed path's; none: listed now).
// `told`: what the listing says of the typed path itself.
void folders(std::vector<Hit>& out, const fx::PathStr& typed, uint32_t hide, DirList* cache = nullptr,
             Told* told = nullptr)
{
    fx::PathStr needle = typed;
    fold_search(needle);   // as names are searched: without case or accents
    std::unordered_set<fx::PathStr> seen;
    auto fresh = [&](const fx::PathStr& p) {
        fx::PathStr k = p;
        fold(k);
        return seen.insert(std::move(k)).second;
    };

    // A path typed: that folder, and the folders in it that match what follows
    // the last '\'. This asks the disk: set_query() runs it on a worker.
    int        order     = 0;
    if (path_like(typed)) {
        const size_t cut  = typed.find_last_of(fx::kSep);
        fx::PathStr dir  = cut == fx::PathStr::npos ? typed : typed.substr(0, cut + 1);
        const fx::PathStr typed_part = cut == fx::PathStr::npos ? fx::PathStr() : typed.substr(cut + 1);
        fx::PathStr part = typed_part;
        fold_search(part);
        if (dir.size() == 2 && (fx::kDrivePaths && dir[1] == FX_T(':')))
            dir += fx::kSep;
        DirList        own;
        const DirList& d = list_dir(dir, cache ? *cache : own);
        // What is typed is a folder: the one listed (nothing after its '\'),
        // or one of its folders by its whole name -- from the listing, not
        // asked of the disk again (a share's answer, at every letter).
        // ("D:" alone: its root, the folder listed. It was asked of the disk as
        // "\\?\D:" -- the volume, not a folder: ERROR_INVALID_PARAMETER -- so
        // no line went there and Enter took D:\'s first folder.)
        bool there = false;
        if (d.ok && typed_part.empty())
            there = true;
        else if (d.ok)
            for (const DirList::Sub& s : d.subs)
                if (os::same_text(s.name.c_str(), (int)s.name.size(), typed_part.c_str(), (int)typed_part.size())) {
                    there = true;
                    break;
                }
        if (told) {
            told->asked  = true;
            told->listed = d.ok;
            told->folder = there;
        }
        // (A bare "D:" goes to "D:\", as it is listed.)
        const fx::PathStr go = cut == fx::PathStr::npos && typed_part.empty() ? dir : typed;
        if (there && fresh(go))
            add(out, Folder, go, "Go there", narrow(go), icons::for_item(go), fx::PathStr(), order++);
        // Every folder is looked at; what is counted (and stopped at 5,000,
        // of which the list shows the best) is those that match.
        const size_t most = out.size() + 5000;
        for (const DirList::Sub& s : d.subs) {
            if (out.size() >= most)
                break;
            // Hidden and system folders as the list shows them ($Recycle.Bin,
            // System Volume Information were offered with both switched off).
            if (s.attrs & hide)
                continue;
            const fx::PathStr full = (dir.back() == fx::kSep ? dir : dir + FX_SEP) + s.name;
            if (fresh(full))
                add(out, Folder, s.name, narrow(dir), narrow(full), icons::for_type(FX_T(""), 0, true), part, order++);
        }
        return;
    }

    // The folders gone to (newest first), then the pinned ones, each by its name.
    for (const fx::PathStr& p : session::recents())
        if (fresh(p))
            add(out, Folder, shellfolder::is_shell(p) ? shellfolder::name_soon(p) : leaf(p),
                (shellfolder::is_shell(p) ? std::string() : narrow(p)) + "   recent", narrow(p), icons::for_item(p), needle,
                order++);
    for (const fx::PathStr& p : session::pins())
        if (fresh(p))
            add(out, Folder, shellfolder::is_shell(p) ? shellfolder::name_soon(p) : leaf(p),
                (shellfolder::is_shell(p) ? std::string() : narrow(p)) + "   pinned", narrow(p), icons::for_item(p), needle,
                order++);
}

void actions(std::vector<Hit>& out, const fx::PathStr& typed)
{
    fx::PathStr needle = typed;
    fold_search(needle);   // as names are searched: without case or accents
    int order = 0;
    for (const keys::Action& a : keys::actions())
        add(out, Action, widen(a.label), keys::shown(a.keys), "a:" + a.id, std::string(), needle, order++);
    const std::vector<std::string> names = commands::names();
    for (size_t i = 0; i < names.size(); ++i)
        if (!names[i].empty())
            add(out, Command, widen(names[i]), "your command", "c:" + std::to_string(i), std::string(), needle, order++);
}

// Which text each pane's lines were last asked for, and which of them the
// lines shown answer (publish()).
std::unordered_map<int, uint32_t> g_asked;
std::unordered_map<int, uint32_t> g_shown;
// The whole path of a typed path still being listed on the worker (its lines
// not in yet): Enter goes there (pick()). It took the line under the keys of
// the text before -- a path pasted and Enter pressed before a slow share
// answered went to the first Recent folder.
std::unordered_map<int, fx::PathStr> g_pending;
// What the typed path itself is, by the worker's answer (INVALID_FILE_ATTRIBUTES:
// not there, or not a path): a FILE's path goes there on Enter, not to a folder
// line its name happens to match in part.
std::unordered_map<int, uint32_t> g_path_attrs;
// Enter pressed before the typed path's answer came: which text it was pressed
// on, and when -- enter() waits for the answer that long (the window asks again,
// "w:"), so a quick Enter does what a slow one does. It went to the text as
// typed at once: "C:\dev\andr" + a quick Enter opened the "not there" box,
// the same keys a moment later project.
struct EnterWait
{
    uint32_t                              gen = 0;
    std::chrono::steady_clock::time_point since;
};
std::unordered_map<int, EnterWait> g_enter_wait;
const int                          kEnterWaitMs = 1500;

void publish(int pane, std::vector<Hit>& hits, uint32_t gen, uint32_t path_attrs = os::kAttrNone)
{
    g_shown[pane]      = gen;
    g_path_attrs[pane] = path_attrs;
    // Full matches first, then partial; within each the best match first
    // ("dev" before "old-devices"), then in the order they came -- the most
    // recent folder first. (Each tier was in arrival order only: a typed
    // path's folders in the disk's order, the best of them maybe past the 200 shown.)
    // Only the 200 shown are put in order (up to 5,000 of a big folder's
    // matched, all sorted at every letter): `order` is each hit's own, so the
    // order is total and no stable sort is needed.
    const size_t shown = std::min<size_t>(hits.size(), 200);
    std::partial_sort(hits.begin(), hits.begin() + (std::ptrdiff_t)shown, hits.end(), [](const Hit& a, const Hit& b) {
        if (a.tier != b.tier)
            return a.tier > b.tier;
        if (a.score != b.score)
            return a.score > b.score;
        return a.order < b.order;
    });
    std::vector<ui::PaletteRow> rows;
    rows.reserve(shown);
    for (size_t i = 0; i < shown; ++i) {
        if (!hits[i].needle.empty())
            hits[i].row.rich = marked(hits[i].name, hits[i].needle);
        rows.push_back(std::move(hits[i].row));
    }
    model(pane).assign(std::move(rows));
}

// The typed paths' listings: a worker for each window, which takes that
// window's newest text and drops what was asked before it, and ends when none
// is left. (It was a thread a letter: on a share that does not answer, they
// piled up, each waiting its seconds for a text long since typed over. Then
// one worker for every window: a dead share typed in one held them all, the
// other windows' paths listing nothing until its timeout.)
struct Ask
{
    uint32_t     gen = 0;
    fx::PathStr  typed;
    uint32_t     hide = 0;
};
std::mutex                                        g_ask_lock;
std::unordered_map<int, Ask>                      g_asks;     // pane -> its newest text, not yet listed
std::unordered_set<int>                           g_working;  // panes whose worker runs
std::unordered_map<int, std::shared_ptr<DirList>> g_dirs;     // pane -> its last listed folder (list_dir)

void ask_worker(int pane, uint32_t gen, const fx::PathStr& typed, uint32_t hide)
{
    std::lock_guard<std::mutex> lock(g_ask_lock);
    g_asks[pane] = Ask{ gen, typed, hide };
    if (!g_working.insert(pane).second)
        return;   // (its worker takes this text once the one in hand is listed)
    std::shared_ptr<DirList>& dir = g_dirs[pane];
    if (!dir)
        dir = std::make_shared<DirList>();
    work::run("palette: ask_worker", [pane, cache = dir] {
        for (;;) {
            Ask a;
            {
                std::lock_guard<std::mutex> g(g_ask_lock);
                const auto it = g_asks.find(pane);
                if (it == g_asks.end()) {
                    g_working.erase(pane);
                    return;
                }
                a = std::move(it->second);
                g_asks.erase(it);
            }
            auto hits = std::make_shared<std::vector<Hit>>();
            Told told;
            folders(*hits, a.typed, a.hide, cache.get(), &told);
            // The typed path itself (here, off the frame thread: a share's
            // answer) -- asked only when the listing could not say: its folder
            // listed, and nothing of that name among its folders (a file's, or
            // none). A folder that did not list (a share that stopped answering)
            // is not asked again for it: that was a second wait of its timeout.
            uint32_t attrs = os::kAttrNone;
            if (told.folder)
                attrs = os::kAttrDir;
            else if (!told.asked || told.listed)
                attrs = os::attrs(long_path(a.typed));
            const uint32_t gen   = a.gen;
            dil::post([pane, gen, hits, attrs] {
                if (g_rows.count(pane) && g_asked[pane] == gen)
                    publish(pane, *hits, gen, attrs);
            });
        }
    });
}

} // namespace

dil::Model<ui::PaletteRow>* rows(int pane) { return &model(pane); }

void set_query(int pane, const std::string& text)
{
    fx::PathStr  typed = widen(text);
    const bool   acts  = !typed.empty() && typed[0] == FX_T('>');
    if (acts)
        typed.erase(0, 1);
    while (!typed.empty() && typed[0] == FX_T(' '))
        typed.erase(0, 1);
    // "C:/Users/me" as "C:\Users\me": listed through "\\?\", where '/' is no
    // separator (ERROR_INVALID_NAME), such a path listed nothing. (Not in an
    // action's name: those are matched as typed.)
    if (!acts)
        std::replace(typed.begin(), typed.end(), FX_T('/'), fx::kSep);
    // "D:dev" as "D:\dev" (as the path box): "D:" with more after it and no
    // '\' was listed as a folder called "D:dev" -- through "\\?\", nothing --
    // and Enter went to the drive's current folder of Filo's process.
    if (!acts && typed.size() > 2 && (fx::kDrivePaths && typed[1] == FX_T(':')) && typed[2] != fx::kSep &&
        ((typed[0] >= FX_T('A') && typed[0] <= FX_T('Z')) || (typed[0] >= FX_T('a') && typed[0] <= FX_T('z'))))
        typed.insert(2, 1, fx::kSep);
    // "~" and "~/x", where a path starts at "/": the home folder, as the path
    // box takes them. (It was a folder called "~" in the folder shown.)
    if (!acts && !fx::kDrivePaths && !typed.empty() && typed[0] == FX_T('~') && (typed.size() == 1 || typed[1] == fx::kSep)) {
        const fx::PathStr home = os::known_folder(os::Folder::Home);
        if (!home.empty())
            typed = home + typed.substr(1);
    }
    const uint32_t gen  = ++g_asked[pane];
    const uint32_t hide = bridge::hide_attributes();
    // A path: its folder is listed off the frame thread (a share that is not
    // there answers after seconds, at every letter typed); the lines stay as
    // they were until the answer comes, and an answer to an older text is dropped.
    if (!acts && path_like(typed)) {
        // A relative path ("..\x", "sub\", "\Windows") where the window shows
        // no disk folder (This PC, the Recycle Bin, Network, a phone): nothing
        // to start from. It was listed from Filo's own current folder, which
        // nobody sees, and the pick then went elsewhere (or nowhere).
        const fx::PathStr  base     = bridge::folder_path(pane);
        // (Where paths are one tree, one that starts at "/" is whole: taken for
        // a relative one, "/usr" typed in the Trash or on the computer's page
        // listed nothing and Enter did nothing.)
        const bool         absolute = fx::kDrivePaths ? (typed.size() >= 2 && typed[1] == FX_T(':')) || typed.compare(0, 2, FX_T("\\\\")) == 0
                                                      : typed[0] == fx::kSep;
        if (base.empty() && !absolute) {
            g_pending.erase(pane);
            std::vector<Hit> none;
            publish(pane, none, gen);
            return;
        }
        fx::PathStr full = tidy(whole(typed, base));
        if (full.size() == 2 && (fx::kDrivePaths && full[1] == FX_T(':')))
            full += fx::kSep;   // "D:" is D:\ (a quick Enter goes there too)
        g_pending[pane] = full;
        ask_worker(pane, gen, full, hide);
        return;
    }
    g_pending.erase(pane);
    std::vector<Hit> hits;
    if (acts)
        actions(hits, typed);
    else
        folders(hits, typed, hide);
    publish(pane, hits, gen);
}

std::string enter(int pane, int index)
{
    // A typed path whose listing is not in yet (the lines are another text's),
    // or one that brought no line to pick (a file's path -- only folders are
    // listed -- or a folder that is not there): the path itself is gone to. A
    // file's opens its folder with it selected; one that is not there reopens
    // the path box on it, as a typed path does. (It did nothing once the
    // listing was in: a pasted file path worked only when Enter was quick.)
    // (A line clicked is that line: pick().)
    // Its answer not in yet: waited for (kEnterWaitMs; "w:" -- the window asks
    // again shortly), then decided as below; past the wait, the path as typed.
    const auto pending = g_pending.find(pane);
    if (pending != g_pending.end() && g_asked[pane] != g_shown[pane]) {
        const auto now = std::chrono::steady_clock::now();
        EnterWait& w   = g_enter_wait[pane];
        if (w.gen != g_asked[pane]) {
            w.gen   = g_asked[pane];
            w.since = now;
        }
        if (now - w.since < std::chrono::milliseconds(kEnterWaitMs))
            return "w:";
        g_enter_wait.erase(pane);
        const std::string to = narrow(pending->second);
        g_pending.erase(pending);
        bridge::go(pane, to);
        return std::string();
    }
    g_enter_wait.erase(pane);
    const bool no_line = index < 0 || index >= model(pane).count();
    // A file's path typed (the worker found it a file): it is gone to, unless
    // another line than the first was arrowed to -- the lines are folders whose
    // names only hold its letters.
    bool file = false;
    if (pending != g_pending.end()) {
        const auto a = g_path_attrs.find(pane);
        file = a != g_path_attrs.end() && a->second != os::kAttrNone && !(a->second & os::kAttrDir);
    }
    if (pending != g_pending.end() && (no_line || (file && index <= 0))) {
        const std::string to = narrow(pending->second);
        g_pending.erase(pending);
        bridge::go(pane, to);
        return std::string();
    }
    if (no_line)
        return "n:";   // no line under the keys, no path typed: nothing done
    return pick(pane, index);
}

std::string pick(int pane, int index)
{
    auto& m = model(pane);
    if (index < 0 || index >= m.count())
        return std::string();
    const ui::PaletteRow r = m.row(index);
    if (r.kind == Folder) {
        bridge::go(pane, r.id);
        return std::string();
    }
    return r.id;
}

void forget(int pane)
{
    g_rows.erase(pane);
    g_asked.erase(pane);
    g_shown.erase(pane);
    g_pending.erase(pane);
    g_path_attrs.erase(pane);
    g_enter_wait.erase(pane);
    // (A worker still listing for it ends after that text: its answer is dropped.)
    std::lock_guard<std::mutex> lock(g_ask_lock);
    g_asks.erase(pane);
    g_dirs.erase(pane);
}

} // namespace palette
} // namespace fx

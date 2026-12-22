// The palette -- see palette.h.

#include "src/palette.h"

#include "src/bridge.h"
#include "src/commands.h"
#include "src/icons.h"
#include "src/keys.h"
#include "src/listing.h"
#include "src/session.h"
#include "src/shellfolder.h"
#include "src/watch.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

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
    std::wstring   name;
    std::wstring   needle;
};

std::unordered_map<int, std::unique_ptr<dil::VecModel<ui::PaletteRow>>> g_rows;

dil::VecModel<ui::PaletteRow>& model(int pane)
{
    auto& m = g_rows[pane];
    if (!m)
        m = std::make_unique<dil::VecModel<ui::PaletteRow>>();
    return *m;
}

std::wstring leaf(const std::wstring& p)
{
    std::wstring s = p;
    while (s.size() > 3 && s.back() == L'\\')
        s.pop_back();
    const size_t cut = s.find_last_of(L'\\');
    return cut == std::wstring::npos || cut + 1 >= s.size() ? s : s.substr(cut + 1);
}

// The name as styled text, the letters that matched in bold.
std::string marked(const std::wstring& name, const std::wstring& needle)
{
    std::vector<int> hits;   // the letters of the best way it matches (what ranked it)
    if (!needle.empty())
        match_score(name.data(), (int)name.size(), needle.data(), (int)needle.size(), true, &hits);
    std::string out;
    size_t      h    = 0;
    bool        bold = false;
    for (int i = 0; i < (int)name.size(); ++i) {
        const wchar_t ch = name[(size_t)i];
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
        if (ch == L'&')
            out += "&amp;";
        else if (ch == L'<')
            out += "&lt;";
        else if (ch == L'>')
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
int tier_of(const std::wstring& name, const std::wstring& needle)
{
    if (needle.empty())
        return 3;
    return match(name.data(), (int)name.size(), needle.data(), (int)needle.size(), true);
}

void add(std::vector<Hit>& out, int kind, const std::wstring& name, const std::string& detail, const std::string& id,
         const std::string& icon, const std::wstring& needle, int order)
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
bool path_like(const std::wstring& typed)
{
    return typed.find(L'\\') != std::wstring::npos || (typed.size() >= 2 && typed[1] == L':');
}

// A typed path made whole: "sub\x" and "..\x" from the window's folder
// `base`, "\Windows" on its drive (or share) -- as the path box takes them. It
// was read from Filo's own current folder, which nobody sees, while the pick
// went to the window's: the list and where it went could differ. What the
// user typed stays as typed otherwise (a last '\' means "list it").
std::wstring whole(const std::wstring& typed, const std::wstring& base)
{
    const bool drive = typed.size() >= 2 && typed[1] == L':';
    const bool unc   = typed.compare(0, 2, L"\\\\") == 0;
    if (drive || unc || base.empty())
        return typed;
    if (!typed.empty() && typed[0] == L'\\') {
        if (base.size() >= 2 && base[1] == L':')
            return base.substr(0, 2) + typed;
        if (base.compare(0, 2, L"\\\\") == 0) {
            const size_t server = base.find(L'\\', 2);
            const size_t share  = server == std::wstring::npos ? server : base.find(L'\\', server + 1);
            return base.substr(0, share) + typed;
        }
        return typed;
    }
    return (base.back() == L'\\' ? base : base + L"\\") + typed;
}

// "C:\a\..\b" as "C:\b" (the shown and picked paths; the disk takes either).
std::wstring tidy(const std::wstring& p)
{
    if (p.find(L"\\.") == std::wstring::npos)
        return p;
    // (The size it needs asked first: a 32,768-letter buffer was made and
    // zeroed at every letter typed into the palette.)
    const DWORD need = ::GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (need <= 1)
        return p;
    std::wstring full(need, L'\0');
    const DWORD  n = ::GetFullPathNameW(p.c_str(), need, &full[0], nullptr);
    if (n == 0 || n >= need)
        return p;
    full.resize(n);
    if (!p.empty() && p.back() == L'\\' && full.back() != L'\\')
        full += L'\\';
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
        std::wstring name;
        DWORD        attrs = 0;
    };
    std::wstring                          key;   // the folder, folded
    std::chrono::steady_clock::time_point at;
    bool                                  ok = false;   // it could be read
    std::vector<Sub>                      subs;
};

const DirList& list_dir(const std::wstring& dir, DirList& d)
{
    std::wstring key = dir;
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
    WIN32_FIND_DATAW f;
    // Folders are all it keeps: asked for those alone, which a file system
    // that can (as a share's server may) answers without the files -- a
    // folder of 50,000 files and a few folders came over whole. (Only a
    // hint to Windows: files that still come are passed over below.)
    const HANDLE     h = ::FindFirstFileExW(long_path(dir + L"*").c_str(), FindExInfoBasic, &f, FindExSearchLimitToDirectories,
                                            nullptr, FIND_FIRST_EX_LARGE_FETCH);
    // (Nothing matched -- a drive's root with files and no folders, asked for
    // folders alone -- is a folder listed, with none in it: when the folder
    // is there, asked once more in that case only.)
    d.ok = h != INVALID_HANDLE_VALUE;
    if (!d.ok && ::GetLastError() == ERROR_FILE_NOT_FOUND) {
        const DWORD a = ::GetFileAttributesW(long_path(dir).c_str());
        d.ok          = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
    }
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (f.cFileName[0] == L'.' && (f.cFileName[1] == 0 || (f.cFileName[1] == L'.' && f.cFileName[2] == 0))))
                continue;
            DirList::Sub s;
            s.name  = f.cFileName;
            s.attrs = f.dwFileAttributes;
            d.subs.push_back(std::move(s));
        } while (::FindNextFileW(h, &f));
        ::FindClose(h);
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
void folders(std::vector<Hit>& out, const std::wstring& typed, uint32_t hide, DirList* cache = nullptr,
             Told* told = nullptr)
{
    std::wstring needle = typed;
    fold_search(needle);   // as names are searched: without case or accents
    std::unordered_set<std::wstring> seen;
    auto fresh = [&](const std::wstring& p) {
        std::wstring k = p;
        fold(k);
        return seen.insert(std::move(k)).second;
    };

    // A path typed: that folder, and the folders in it that match what follows
    // the last '\'. This asks the disk: set_query() runs it on a worker.
    int        order     = 0;
    if (path_like(typed)) {
        const size_t cut  = typed.find_last_of(L'\\');
        std::wstring dir  = cut == std::wstring::npos ? typed : typed.substr(0, cut + 1);
        const std::wstring typed_part = cut == std::wstring::npos ? std::wstring() : typed.substr(cut + 1);
        std::wstring part = typed_part;
        fold_search(part);
        if (dir.size() == 2 && dir[1] == L':')
            dir += L'\\';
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
                if (::CompareStringOrdinal(s.name.c_str(), (int)s.name.size(), typed_part.c_str(), (int)typed_part.size(), TRUE) ==
                    CSTR_EQUAL) {
                    there = true;
                    break;
                }
        if (told) {
            told->asked  = true;
            told->listed = d.ok;
            told->folder = there;
        }
        // (A bare "D:" goes to "D:\", as it is listed.)
        const std::wstring go = cut == std::wstring::npos && typed_part.empty() ? dir : typed;
        if (there && fresh(go))
            add(out, Folder, go, "Go there", narrow(go), icons::for_item(go), std::wstring(), order++);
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
            const std::wstring full = (dir.back() == L'\\' ? dir : dir + L"\\") + s.name;
            if (fresh(full))
                add(out, Folder, s.name, narrow(dir), narrow(full), icons::for_type(L"", 0, true), part, order++);
        }
        return;
    }

    // The folders gone to (newest first), then the pinned ones, each by its name.
    for (const std::wstring& p : session::recents())
        if (fresh(p))
            add(out, Folder, shellfolder::is_shell(p) ? shellfolder::name_soon(p) : leaf(p),
                (shellfolder::is_shell(p) ? std::string() : narrow(p)) + "   recent", narrow(p), icons::for_item(p), needle,
                order++);
    for (const std::wstring& p : session::pins())
        if (fresh(p))
            add(out, Folder, shellfolder::is_shell(p) ? shellfolder::name_soon(p) : leaf(p),
                (shellfolder::is_shell(p) ? std::string() : narrow(p)) + "   pinned", narrow(p), icons::for_item(p), needle,
                order++);
}

void actions(std::vector<Hit>& out, const std::wstring& typed)
{
    std::wstring needle = typed;
    fold_search(needle);   // as names are searched: without case or accents
    int order = 0;
    for (const keys::Action& a : keys::actions())
        add(out, Action, widen(a.label), a.keys, "a:" + a.id, std::string(), needle, order++);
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
std::unordered_map<int, std::wstring> g_pending;
// What the typed path itself is, by the worker's answer (INVALID_FILE_ATTRIBUTES:
// not there, or not a path): a FILE's path goes there on Enter, not to a folder
// line its name happens to match in part.
std::unordered_map<int, DWORD> g_path_attrs;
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

void publish(int pane, std::vector<Hit>& hits, uint32_t gen, DWORD path_attrs = INVALID_FILE_ATTRIBUTES)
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
    std::wstring typed;
    uint32_t     hide = 0;
};
std::mutex                                        g_ask_lock;
std::unordered_map<int, Ask>                      g_asks;     // pane -> its newest text, not yet listed
std::unordered_set<int>                           g_working;  // panes whose worker runs
std::unordered_map<int, std::shared_ptr<DirList>> g_dirs;     // pane -> its last listed folder (list_dir)

void ask_worker(int pane, uint32_t gen, const std::wstring& typed, uint32_t hide)
{
    std::lock_guard<std::mutex> lock(g_ask_lock);
    g_asks[pane] = Ask{ gen, typed, hide };
    if (!g_working.insert(pane).second)
        return;   // (its worker takes this text once the one in hand is listed)
    std::shared_ptr<DirList>& dir = g_dirs[pane];
    if (!dir)
        dir = std::make_shared<DirList>();
    std::thread([pane, cache = dir] {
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
            DWORD attrs = INVALID_FILE_ATTRIBUTES;
            if (told.folder)
                attrs = FILE_ATTRIBUTE_DIRECTORY;
            else if (!told.asked || told.listed)
                attrs = ::GetFileAttributesW(long_path(a.typed).c_str());
            const uint32_t gen   = a.gen;
            dil::post([pane, gen, hits, attrs] {
                if (g_rows.count(pane) && g_asked[pane] == gen)
                    publish(pane, *hits, gen, attrs);
            });
        }
    }).detach();
}

} // namespace

dil::Model<ui::PaletteRow>* rows(int pane) { return &model(pane); }

void set_query(int pane, const std::string& text)
{
    std::wstring typed = widen(text);
    const bool   acts  = !typed.empty() && typed[0] == L'>';
    if (acts)
        typed.erase(0, 1);
    while (!typed.empty() && typed[0] == L' ')
        typed.erase(0, 1);
    // "C:/Users/me" as "C:\Users\me": listed through "\\?\", where '/' is no
    // separator (ERROR_INVALID_NAME), such a path listed nothing. (Not in an
    // action's name: those are matched as typed.)
    if (!acts)
        std::replace(typed.begin(), typed.end(), L'/', L'\\');
    // "D:dev" as "D:\dev" (as the path box): "D:" with more after it and no
    // '\' was listed as a folder called "D:dev" -- through "\\?\", nothing --
    // and Enter went to the drive's current folder of Filo's process.
    if (!acts && typed.size() > 2 && typed[1] == L':' && typed[2] != L'\\' &&
        ((typed[0] >= L'A' && typed[0] <= L'Z') || (typed[0] >= L'a' && typed[0] <= L'z')))
        typed.insert(2, 1, L'\\');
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
        const std::wstring base     = bridge::folder_path(pane);
        const bool         absolute = (typed.size() >= 2 && typed[1] == L':') || typed.compare(0, 2, L"\\\\") == 0;
        if (base.empty() && !absolute) {
            g_pending.erase(pane);
            std::vector<Hit> none;
            publish(pane, none, gen);
            return;
        }
        std::wstring full = tidy(whole(typed, base));
        if (full.size() == 2 && full[1] == L':')
            full += L'\\';   // "D:" is D:\ (a quick Enter goes there too)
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
        file = a != g_path_attrs.end() && a->second != INVALID_FILE_ATTRIBUTES && !(a->second & FILE_ATTRIBUTE_DIRECTORY);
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

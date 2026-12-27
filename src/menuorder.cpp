// The two context menus' arrangement -- see menuorder.h.

#include "src/menuorder.h"

#include "src/commands.h"
#include "src/config.h"
#include "src/keys.h"
#include "src/listing.h"

#include <algorithm>
#include <unordered_map>

namespace fx {
namespace menus {

namespace {

// Where an entry shows (all of its bits must hold).
enum Rule
{
    RNotBin    = 1 << 0,
    RBin       = 1 << 1,
    RBinSub    = 1 << 2,    // inside a deleted folder of the Recycle Bin
    RBinTop    = 1 << 3,
    RNotDevice = 1 << 4,
    RStorage   = 1 << 5,
    RFolderRow = 1 << 6,    // opened on a folder of the list (never the folder menu)
    RTarget    = 1 << 7,    // about a folder: a folder row, or the folder menu's own folder
    RZipOne    = 1 << 8,
    RNotMany   = 1 << 9,
    RFileRow   = 1 << 11,   // opened on one file of the list (not a folder)
    RHashCol   = 1 << 12,   // the folder shows the Hash column
    RMarkable  = 1 << 13,   // items can be marked here (a disk's folder)
    // About the items selected: the items menu only. The folder menu opens
    // with nothing selected (a right click on empty space clears the
    // selection, the Menu key opens it only then), and there these did nothing.
    RItems     = 1 << 10,
};
// When it can be picked (else it is greyed).
enum Need
{
    NMake       = 1 << 0,
    NRename     = 1 << 1,
    NPaste      = 1 << 2,
    NUndo       = 1 << 3,
    NRedo       = 1 << 4,
    NBinFilled  = 1 << 5,
    NNotView0   = 1 << 6,
    NNotView1   = 1 << 7,
    NNotView2   = 1 << 8,
    NFolderMake = 1 << 9,   // in the folder menu (about the folder shown): only where items can be made
    NHasMarks   = 1 << 10,  // the folder has marked items
};

struct Def
{
    const char* key;
    const char* text;    // the menu's; nullptr: the Keys page's name (keys::label_of)
    const char* list;    // the Menus page's, when the menu's own depends on the moment
    int         rule;
    int         need;
};

// Every action a menu can have, in the Add menu's order.
const Def kDefs[] = {
    { "open",          "Open",                 nullptr,                          RItems, 0 },
    { "openNewWindow", "Open in new window",   nullptr,                          RFolderRow, 0 },
    { "newWindow",     nullptr,                nullptr,                          0, 0 },
    { "cut",           "Cut",                  nullptr,                          RItems | RNotBin, NMake },
    { "copy",          "Copy",                 nullptr,                          RItems | RNotBin, 0 },
    { "paste",         "Paste",                nullptr,                          RNotBin, NPaste | NMake },
    { "copyPath",      "Copy path",            nullptr,                          0, 0 },
    { "rename",        "Rename",               nullptr,                          RItems | RNotBin, NRename },
    { "batchRename",   "Batch rename...",      nullptr,                          RItems | RNotBin | RNotDevice | RNotMany, NMake },
    { "delete",        "Delete",               nullptr,                          RItems | RNotBin, NMake },
    { "deleteForever", "Delete for good",      nullptr,                          RItems | RNotBin, NMake },
    { "editProps",     "Edit properties...",   nullptr,                          RNotBin | RNotDevice, NFolderMake },
    { "properties",    "Properties",           nullptr,                          RNotDevice, 0 },
    { "hashes",        "Hashes...",            nullptr,                          RItems | RFileRow | RNotMany | RNotBin | RNotDevice, 0 },
    { "computeHashes", "Compute hashes",       "Compute hashes (Hash column, over its size limit too)",
                                                                                     RItems | RNotBin | RNotDevice | RHashCol, 0 },
    { "moreOptions",   "More options...",      "More options... (Windows' menu)", RNotBin | RNotDevice, 0 },
    { "newFolder",     "New folder",           nullptr,                          RNotBin, NMake },
    { "newFile",       "New file",             nullptr,                          RNotBin, NMake },
    { "undo",          "Undo",                 nullptr,                          RNotBin, NUndo },
    { "redo",          "Redo",                 nullptr,                          RNotBin, NRedo },
    { "selectAll",     nullptr,                nullptr,                          0, 0 },
    { "refresh",       "Refresh",              nullptr,                          0, 0 },
    { "compress",      "Compress to zip",      nullptr,                          RItems | RNotBin | RNotDevice, NMake },
    { "extractHere",   "Extract here",         nullptr,                          RZipOne | RNotBin | RNotDevice, 0 },
    { "extractTo",     "Extract to a folder",  "Extract to a folder of its name", RZipOne | RNotBin | RNotDevice, 0 },
    { "extractAsk",    "Extract to...",        nullptr,                          RZipOne | RNotBin | RNotDevice, 0 },
    { "pin",           "Pin to the tree",      "Pin or unpin",                   RTarget | RNotBin, 0 },
    { "mark",          "Mark",                 "Mark / Unmark",                  RItems | RMarkable, 0 },
    { "markSet",       "Mark",                 "Mark (always)",                  RItems | RMarkable, 0 },
    { "markClear",     "Unmark",               "Unmark (always)",                RItems | RMarkable, 0 },
    { "markNext",      "Next marked item",     nullptr,                          RMarkable, NHasMarks },
    { "markPrev",      "Previous marked item", nullptr,                          RMarkable, NHasMarks },
    { "selectMarked",  "Select marked items",  nullptr,                          RMarkable, NHasMarks },
    { "unmarkAll",     "Unmark all here",      nullptr,                          RMarkable, NHasMarks },
    { "sortMark",      nullptr,                nullptr,                          RMarkable, 0 },
    { "back",          nullptr,                nullptr,                          0, 0 },
    { "forward",       nullptr,                nullptr,                          0, 0 },
    { "up",            nullptr,                nullptr,                          0, 0 },
    { "editPath",      nullptr,                nullptr,                          0, 0 },
    { "find",          nullptr,                nullptr,                          0, 0 },
    { "palette",       nullptr,                nullptr,                          0, 0 },
    { "commands",      nullptr,                nullptr,                          0, 0 },
    { "viewDetails",   "View: details",        nullptr,                          0, NNotView0 },
    { "viewList",      "View: list",           nullptr,                          0, NNotView1 },
    { "viewIcons",     "View: icons",          nullptr,                          0, NNotView2 },
    { "thumbBigger",   nullptr,                nullptr,                          0, 0 },
    { "thumbSmaller",  nullptr,                nullptr,                          0, 0 },
    { "sortName",      nullptr,                nullptr,                          0, 0 },
    { "sortModified",  nullptr,                nullptr,                          0, 0 },
    { "sortType",      nullptr,                nullptr,                          0, 0 },
    { "sortSize",      nullptr,                nullptr,                          0, 0 },
    { "sortCreated",   nullptr,                nullptr,                          0, 0 },
    { "sortExtension", nullptr,                nullptr,                          0, 0 },
    { "sortAttributes", nullptr,               nullptr,                          0, 0 },
    { "sortReverse",   nullptr,                nullptr,                          0, 0 },
    { "foldersFirst",  nullptr,                nullptr,                          0, 0 },
    { "toggleHidden",  nullptr,                nullptr,                          0, 0 },
    { "toggleExt",     nullptr,                nullptr,                          0, 0 },
    { "toggleTree",    nullptr,                nullptr,                          0, 0 },
    { "restore",       "Restore",              nullptr,                          RItems | RBin, 0 },
    { "restoreWhole",  "Restore whole folder", nullptr,                          RBinSub, 0 },
    { "purge",         "Delete permanently",   nullptr,                          RItems | RBin, 0 },
    { "emptyBin",      "Empty {bin}",          nullptr,                          RBinTop, NBinFilled },
    { "sizeStorage",   "Calculate folder sizes on this storage", nullptr,        RStorage, 0 },
    { "showOps",       nullptr,                nullptr,                          0, 0 },
    { "settings",      nullptr,                nullptr,                          0, 0 },
    { "closeWindow",   nullptr,                nullptr,                          0, 0 },
};

const char* const kSettingKey[2] = { "menu.items", "menu.folder" };
// A menu the user emptied, as saved (nothing saved is the default menu). No key
// is called so: order() leaves it out.
const char* const kEmpty = "-";

// The menus as Filo had them before they could be edited. "@cmds" is where the
// commands switched on for the menu go.
const char* const kItemsDefault[] = {
    "open", "openWith", "openNewWindow", "sep",
    "restore", "restoreWhole", "purge", "cut", "copy", "copyPath", "copyHash", "sep",
    "rename", "batchRename", "delete", "editProps", "hashes", "computeHashes", "sep",
    "compress", "extractHere", "extractTo", "extractAsk", "sep",
    "mark", "pin", "@cmds", "moreCmds", "properties", "moreOptions",
};
const char* const kFolderDefault[] = {
    "restoreWhole", "emptyBin", "undo", "redo", "sep",
    "newFolder", "newFile", "sep",
    "paste", "copyPath", "refresh", "sep",
    "unmarkAll", "sep",
    "viewDetails", "viewList", "viewIcons", "sortBy", "sep",
    "sizeStorage", "editProps", "properties", "moreOptions",
};

// How many of the commands switched on for the menus the default items menu
// places itself; the rest are in its "More commands" (as before the menus
// could be edited).
const size_t kDefaultCmds = 6;

// Which entries can never show in menu `which`: about items in the folder
// menu, or about the folder row / zip it was opened on.
bool never_in(int rule, int which)
{
    return which == Folder && (rule & (RItems | RFolderRow | RZipOne)) != 0;
}

bool is_sep(const std::string& k) { return k == "sep"; }
bool is_cmd(const std::string& k) { return k.size() > 4 && k.compare(0, 4, "cmd:") == 0; }
// ("openWith": the programs that open the item, where Filo's menu lists them: os::Caps::openWith.)
bool is_sub(const std::string& k)
{
    return k == "sortBy" || k == "moreCmds" || k == "copyHash" || (k == "openWith" && keys::offered(k));
}
// The submenus about items: never in the folder menu.
bool items_sub(const std::string& k) { return k == "copyHash" || k == "openWith"; }
// The entries about files' hashes: shown only while the setting menu.hashes is on.
bool is_hash_key(const std::string& k) { return k == "hashes" || k == "computeHashes" || k == "copyHash"; }

// (None for an action this system does not offer, keys::offered(): a saved
// order's entry for it is read as an unknown key, and left out.)
const Def* def_of(const std::string& k)
{
    for (const Def& d : kDefs)
        if (k == d.key)
            return keys::offered(k) ? &d : nullptr;
    return nullptr;
}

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

bool valid_which(int which) { return which == Items || which == Folder; }

// The commands switched on for the menus: their ids, and what each is called.
std::vector<std::string> cmd_ids_now()
{
    std::vector<std::string> out;
    for (const auto& c : commands::menu_commands())
        out.push_back(c.first);
    return out;
}

std::string cmd_label(const std::string& id)
{
    for (const auto& c : commands::menu_commands())
        if (c.first == id)
            return c.second;
    return id;
}

// The order the page and the edits work on: what every window shows.
std::vector<std::string> current(int which)
{
    return order(which, cfg::s(kSettingKey[which]), cmd_ids_now());
}

void save(int which, const std::vector<std::string>& keys)
{
    // The default menu is saved as nothing: it follows a later Filo's default
    // and takes in the commands switched on for it.
    if (keys == defaults(which, cmd_ids_now()))
        cfg::set_text(kSettingKey[which], "", "menus");
    else
        cfg::set_text(kSettingKey[which], keys.empty() ? std::string(kEmpty) : join(keys), "menus");
    refresh();
}

bool shown_by(int rule, int which, int ctx)
{
    const bool bin    = (ctx & CBin) != 0;
    const bool folder = which == Items ? (ctx & CFolderRow) != 0 : false;
    if ((rule & RNotBin) && bin)
        return false;
    if ((rule & RBin) && !bin)
        return false;
    if ((rule & RBinSub) && (!bin || (ctx & CBinTop)))
        return false;
    if ((rule & RBinTop) && (!bin || !(ctx & CBinTop)))
        return false;
    if ((rule & RNotDevice) && (ctx & CDevice))
        return false;
    if ((rule & RStorage) && !(ctx & CStorage))
        return false;
    if ((rule & RFolderRow) && !folder)
        return false;
    if ((rule & RTarget) && which == Items && !folder)
        return false;
    if ((rule & RZipOne) && (which != Items || !(ctx & CZipOne)))
        return false;
    if ((rule & RNotMany) && (ctx & CMany))
        return false;
    if ((rule & RFileRow) && (which != Items || folder))
        return false;
    if ((rule & RHashCol) && !(ctx & CHashCol))
        return false;
    if ((rule & RMarkable) && !(ctx & CMarkable))
        return false;
    if (never_in(rule, which))
        return false;
    return true;
}

bool enabled_by(int need, int ctx, int view, int which)
{
    if ((need & NMake) && !(ctx & CCanMake))
        return false;
    if ((need & NRename) && !(ctx & CCanRename))
        return false;
    if ((need & NPaste) && !(ctx & CCanPaste))
        return false;
    if ((need & NUndo) && !(ctx & CUndo))
        return false;
    if ((need & NRedo) && !(ctx & CRedo))
        return false;
    if ((need & NBinFilled) && !(ctx & CBinFilled))
        return false;
    if ((need & NNotView0) && view == 0)
        return false;
    if ((need & NNotView1) && view == 1)
        return false;
    if ((need & NFolderMake) && which == Folder && !(ctx & CCanMake))
        return false;
    if ((need & NNotView2) && view == 2)
        return false;
    if ((need & NHasMarks) && !(ctx & CHasMarks))
        return false;
    return true;
}

std::string menu_text(const Def& d)
{
    return d.text ? os::worded(d.text) : keys::label_of(d.key);
}

// Where an entry shows, said on the Menus page (only the narrower places: most
// entries are not offered in the Recycle Bin, and saying so on each said nothing).
std::string note_of(const Def& d, int which)
{
    // (Only one saved before this rule, or written by hand: Add offers none.)
    if ((d.rule & RItems) && which == Folder)
        return "only on items: never in this menu";
    if (d.rule & RBinSub)
        return "only inside a deleted folder";
    if (d.rule & RBinTop)
        return os::worded("only in the {bin}");
    if (d.rule & RBin)
        return os::worded("only in the {bin}");
    if (d.rule & RStorage)
        return "only on a phone's storage";
    if (d.rule & RZipOne)
        return which == Items ? "only on one zip" : "only on one zip: never in this menu";
    if (d.rule & RFolderRow)
        return which == Items ? "only on folders" : "only on folders: never in this menu";
    if ((d.rule & RTarget) && which == Items)
        return "only on folders";
    if (d.rule & RMarkable)
        return "only in a disk's folders";
    return std::string();
}

dil::VecModel<ui::MenuRow> g_rows;
int                        g_which = Items;

// ---- a window's menus -----------------------------------------------------------

struct One
{
    dil::BoxLayout*          column = nullptr;
    dil::Item*               sort   = nullptr;
    dil::Item*               more   = nullptr;
    dil::Item*               hash   = nullptr;   // the Copy hash submenu's row (the items menu's)
    dil::Item*               open   = nullptr;   // the Open with submenu's row (the items menu's)
    std::vector<dil::Item*>  rows;   // by the entries Repeater's index
    std::vector<dil::Item*>  seps;   // by the separators Repeater's index
    std::vector<std::string> keys;
};
struct Window
{
    One menu[2];
};

std::unordered_map<int, Window*> g_windows;

One* one(int pane, int which)
{
    if (!valid_which(which))
        return nullptr;
    const auto it = g_windows.find(pane);
    return it == g_windows.end() ? nullptr : &it->second->menu[which];
}

// The same, made when it is not there yet: a Repeater's copies may be made
// before the window attaches its menus.
One& made(int pane, int which)
{
    Window*& w = g_windows[pane];
    if (!w)
        w = new Window();
    return w->menu[which];
}

// The hook (dil::BoxLayout::order_fn): the rows in the order's sequence, the
// rest (a submenu the menu does not have, copies the Repeaters made past the
// order while it changes; all hidden) after them.
void order_children(void* ctx, std::vector<dil::Item*>& kids)
{
    const One&              m = *static_cast<const One*>(ctx);
    std::vector<dil::Item*> out;
    out.reserve(kids.size());
    std::vector<char>       used(kids.size(), 0);
    // Each child's place, looked up once (as barorder.cpp's: every entry went
    // through all the children).
    std::unordered_map<const dil::Item*, size_t> at_of;
    at_of.reserve(kids.size());
    for (size_t i = 0; i < kids.size(); ++i)
        at_of.emplace(kids[i], i);
    const auto take = [&](dil::Item* it) {
        if (!it)
            return;
        const auto f = at_of.find(it);
        if (f != at_of.end() && !used[f->second]) {
            used[f->second] = 1;
            out.push_back(it);
        }
    };
    size_t entry = 0, sep = 0;
    for (const std::string& k : m.keys) {
        if (is_sep(k)) {
            if (sep < m.seps.size())
                take(m.seps[sep]);
            ++sep;
        } else if (k == "sortBy") {
            take(m.sort);
        } else if (k == "moreCmds") {
            take(m.more);
        } else if (k == "copyHash") {
            take(m.hash);
        } else if (k == "openWith") {
            take(m.open);
        } else {
            if (entry < m.rows.size())
                take(m.rows[entry]);
            ++entry;
        }
    }
    for (size_t i = 0; i < kids.size(); ++i)
        if (!used[i])
            out.push_back(kids[i]);
    kids.swap(out);
}

} // namespace

// ---- the order ---------------------------------------------------------------

std::vector<std::string> defaults(int which, const std::vector<std::string>& cmd_ids)
{
    std::vector<std::string> out;
    const auto put = [&](const char* k) {
        if (std::string(k) == "@cmds") {
            for (size_t i = 0; i < cmd_ids.size() && i < kDefaultCmds; ++i)
                out.push_back("cmd:" + cmd_ids[i]);
        } else if (keys::offered(k))   // (Properties, More options...: only where the system has them)
            out.push_back(k);
    };
    if (which == Folder)
        for (const char* k : kFolderDefault)
            put(k);
    else
        for (const char* k : kItemsDefault)
            put(k);
    return out;
}

std::vector<std::string> order(int which, const std::string& saved, const std::vector<std::string>& cmd_ids)
{
    if (!valid_which(which))
        return {};
    const std::vector<std::string> keys = split(saved);
    std::vector<std::string>       out;
    if (keys.empty())
        out = defaults(which, cmd_ids);
    for (const std::string& k : keys) {
        if (is_sep(k)) {
            out.push_back(k);
            continue;
        }
        const bool known = (is_sub(k) && (which == Items || !items_sub(k))) || def_of(k) ||
                           (is_cmd(k) && index_of(cmd_ids, k.substr(4)) >= 0);
        if (known && index_of(out, k) < 0)
            out.push_back(k);
    }
    return out;
}

std::vector<std::string> entries(const std::vector<std::string>& keys)
{
    std::vector<std::string> out;
    for (const std::string& k : keys)
        if (!is_sep(k) && !is_sub(k))
            out.push_back(k);
    return out;
}

int seps(const std::vector<std::string>& keys)
{
    int n = 0;
    for (const std::string& k : keys)
        n += is_sep(k) ? 1 : 0;
    return n;
}

ui::MenuPlan plan(int which, const std::vector<std::string>& keys, int ctx, int view, const std::string& zip_base,
                  const std::string& zip_stem, const std::string& undo_text, const std::string& redo_text,
                  const std::vector<std::string>& cmd_ids, const std::vector<std::string>& cmd_names,
                  const std::vector<int>& cmd_index, const std::vector<bool>& cmd_bin)
{
    ui::MenuPlan p;
    const bool bin    = (ctx & CBin) != 0;
    const bool device = (ctx & CDevice) != 0;
    // A command this window offers: none on a phone (a command gets paths a
    // program could open), in the Recycle Bin those switched on there.
    const auto cmd_offered = [&](size_t i) {
        return !device && (!bin || (i < cmd_bin.size() && cmd_bin[i]));
    };
    // "More commands": those offered here that the menu does not place itself.
    for (size_t i = 0; i < cmd_ids.size(); ++i)
        if (cmd_offered(i) && index_of(keys, "cmd:" + cmd_ids[i]) < 0 && i < cmd_names.size() && i < cmd_index.size()) {
            p.moreNames.push_back(menu_safe(cmd_names[i]));   // (menu items: a name's '&' kept)
            p.moreIndex.push_back(cmd_index[i]);
        }

    // Each piece shown or not, in the order; then the separators between them.
    std::vector<char> shown(keys.size(), 0);
    const bool        hashes_on = cfg::b("menu.hashes");
    for (size_t at = 0; at < keys.size(); ++at) {
        const std::string& k = keys[at];
        if (is_sep(k))
            continue;
        if (k == "sortBy") {
            shown[at]   = 1;
            p.sortShown = true;
            continue;
        }
        if (k == "moreCmds") {
            shown[at]   = !p.moreNames.empty();
            p.moreShown = shown[at] != 0;
            continue;
        }
        if (k == "copyHash") {
            shown[at]   = hashes_on && shown_by(RItems | RFileRow | RNotBin | RNotDevice, which, ctx);
            p.hashShown = shown[at] != 0;
            continue;
        }
        if (k == "openWith") {
            shown[at]       = is_sub(k) && (ctx & COpenWith) && shown_by(RItems | RNotBin | RNotDevice, which, ctx);
            p.openWithShown = shown[at] != 0;
            continue;
        }
        std::string text;
        bool        on = true;
        if (is_cmd(k)) {
            const int i = index_of(cmd_ids, k.substr(4));
            shown[at]   = i >= 0 && cmd_offered((size_t)i);
            text        = i >= 0 && i < (int)cmd_names.size() ? cmd_names[(size_t)i] : std::string();
        } else if (const Def* d = def_of(k)) {
            shown[at] = shown_by(d->rule, which, ctx) && (hashes_on || !is_hash_key(k));
            on        = enabled_by(d->need, ctx, view, which);
            text      = menu_text(*d);
            if (k == "rename" && (ctx & CMany))
                text = "Rename...";
            else if (k == "pin")
                text = (ctx & CPinned) ? "Unpin from the tree" : "Pin to the tree";
            else if (k == "mark")
                text = (ctx & CMarkedAll) ? "Unmark" : "Mark";
            else if (k == "compress" && !zip_base.empty())
                text = "Compress to " + zip_base + ".zip";
            else if (k == "extractTo" && !zip_stem.empty())
                text = "Extract to " + zip_stem + "\\";
            else if (k == "undo" && !undo_text.empty())
                text = undo_text;
            else if (k == "redo" && !redo_text.empty())
                text = redo_text;
        }
        p.keys.push_back(k);
        // (Shown by menu items: a command's name, the zip's or a folder's in
        // "Compress to" / "Extract to", an undo's text -- their '&' kept.)
        p.text.push_back(menu_safe(text));
        p.shown.push_back(shown[at] != 0);
        p.on.push_back(on);
    }
    // A separator only between two pieces shown, never two together, never at an end.
    bool any     = false;
    int  pending = -1;   // the separator waiting for a piece after it (its place in p.seps)
    for (size_t at = 0; at < keys.size(); ++at) {
        if (is_sep(keys[at])) {
            p.seps.push_back(false);
            if (any && pending < 0)
                pending = (int)p.seps.size() - 1;
        } else if (shown[at]) {
            if (pending >= 0)
                p.seps[(size_t)pending] = true;
            pending = -1;
            any     = true;
        }
    }
    return p;
}

// ---- the settings page --------------------------------------------------------

dil::Model<ui::MenuRow>* rows() { return &g_rows; }

void refresh()
{
    const std::vector<std::string> keys = current(g_which);
    std::vector<ui::MenuRow>       rows;
    rows.reserve(keys.size());
    for (const std::string& k : keys) {
        ui::MenuRow r;
        r.key = k;
        if (is_sep(k)) {
            r.kind  = 1;
            r.label = "Separator";
        } else if (k == "sortBy") {
            r.kind  = 2;
            r.label = "Sort by";
            r.note  = "submenu";
        } else if (k == "moreCmds") {
            r.kind  = 2;
            r.label = "More commands";
            r.note  = "submenu: your commands this menu does not show itself";
        } else if (k == "copyHash") {
            r.kind  = 2;
            r.label = "Copy hash";
            r.note  = "submenu: the Hash column's algorithm; files only";
        } else if (k == "openWith" && is_sub(k)) {
            r.kind  = 2;
            r.label = "Open with";
            r.note  = "submenu: the programs that open the item";
        } else if (is_cmd(k)) {
            r.kind  = 3;
            r.label = cmd_label(k.substr(4));
            r.note  = "your command";
        } else if (const Def* d = def_of(k)) {
            r.kind  = 0;
            r.label = d->list ? std::string(d->list) : menu_text(*d);
            r.note  = note_of(*d, g_which);
        }
        rows.push_back(r);
    }
    // Only what changed is said, so the list keeps its scroll through an edit
    // (it went back to its top when a row came or went): the rows the old and
    // new lists start and end with stay, those between are set, removed or put in.
    // (Looked at in place: read only before the first change below.)
    const std::vector<ui::MenuRow>& old = g_rows.rows();
    const size_t least = std::min(old.size(), rows.size());
    size_t       head  = 0;
    while (head < least && old[head] == rows[head])
        ++head;
    size_t tail = 0;
    while (tail < least - head && old[old.size() - 1 - tail] == rows[rows.size() - 1 - tail])
        ++tail;
    const int was    = (int)(old.size() - head - tail);
    const int now    = (int)(rows.size() - head - tail);
    const int common = std::min(was, now);
    for (int i = 0; i < common; ++i)
        g_rows.set((int)head + i, rows[head + (size_t)i]);
    if (was > now)
        g_rows.remove((int)head + common, was - now);
    for (int i = common; i < now; ++i)
        g_rows.insert((int)head + i, rows[head + (size_t)i]);
}

void show(int which)
{
    if (!valid_which(which))
        return;
    // Another menu: replaced whole (the list back at its top).
    if (which != g_which) {
        g_which = which;
        g_rows.assign({});
    }
    refresh();
}

void move(int which, int from, int to)
{
    if (!valid_which(which))
        return;
    std::vector<std::string> keys = current(which);
    if (from < 0 || from >= (int)keys.size())
        return;
    to = std::max(0, std::min(to, (int)keys.size() - 1));
    if (from == to)
        return;
    const std::string k = keys[(size_t)from];
    keys.erase(keys.begin() + from);
    keys.insert(keys.begin() + to, k);
    save(which, keys);
}

void remove(int which, int at)
{
    if (!valid_which(which))
        return;
    std::vector<std::string> keys = current(which);
    if (at < 0 || at >= (int)keys.size())
        return;
    keys.erase(keys.begin() + at);
    save(which, keys);
}

int insert(int which, int at, const std::string& key)
{
    if (!valid_which(which))
        return -1;
    std::vector<std::string> keys = current(which);
    const bool known = is_sep(key) || is_sub(key) || def_of(key) ||
                       (is_cmd(key) && index_of(cmd_ids_now(), key.substr(4)) >= 0);
    if (!known || (!is_sep(key) && index_of(keys, key) >= 0))
        return -1;
    const int place = at < 0 || at >= (int)keys.size() ? (int)keys.size() : at + 1;
    keys.insert(keys.begin() + place, key);
    save(which, keys);
    return place;
}

void reset(int which)
{
    if (!valid_which(which))
        return;
    cfg::set_text(kSettingKey[which], "", "menus");
    refresh();
}

std::vector<std::string> addable(int which, int kind)
{
    std::vector<std::string> out;
    if (!valid_which(which))
        return out;
    const std::vector<std::string> keys = current(which);
    if (kind == 1) {
        for (const std::string& id : cmd_ids_now())
            if (index_of(keys, "cmd:" + id) < 0)
                out.push_back("cmd:" + id);
        return out;
    }
    out.push_back("sep");
    for (const char* k : { "sortBy", "moreCmds", "copyHash", "openWith" })
        if (is_sub(k) && index_of(keys, k) < 0 && (which == Items || !items_sub(k)))
            out.push_back(k);
    for (const Def& d : kDefs)
        if (index_of(keys, d.key) < 0 && !never_in(d.rule, which) && keys::offered(d.key))
            out.push_back(d.key);
    return out;
}

std::vector<std::string> addable_labels(int which, int kind)
{
    std::vector<std::string> out;
    for (const std::string& k : addable(which, kind)) {
        if (is_sep(k))
            out.push_back("Separator");
        else if (k == "sortBy")
            out.push_back("Sort by (submenu)");
        else if (k == "moreCmds")
            out.push_back("More commands (submenu)");
        else if (k == "copyHash")
            out.push_back("Copy hash (submenu)");
        else if (k == "openWith" && is_sub(k))
            out.push_back("Open with (submenu)");
        else if (is_cmd(k))
            out.push_back(menu_safe(cmd_label(k.substr(4))));   // (the Add menu's items: a name's '&' kept)
        else if (const Def* d = def_of(k)) {
            const std::string note = note_of(*d, which);
            const std::string name = d->list ? std::string(d->list) : menu_text(*d);
            out.push_back(note.empty() ? name : name + "  (" + note + ")");
        }
    }
    return out;
}

void migrate()
{
    // Each where the default has it: after the entry before it there, else
    // before the one after it, else last.
    const auto put = [](std::vector<std::string>& keys, const char* k, std::initializer_list<const char*> after,
                        const char* before) {
        if (index_of(keys, k) >= 0)
            return;
        int place = -1;
        for (const char* a : after)
            if (place < 0 && index_of(keys, a) >= 0)
                place = index_of(keys, a) + 1;
        if (place < 0 && before && index_of(keys, before) >= 0)
            place = index_of(keys, before);
        keys.insert(keys.begin() + (place < 0 ? (int)keys.size() : place), k);
    };
    // A saved menu's order (empty: the default, which has them; "-": emptied, and stays so).
    const auto saved = [](int which, std::vector<std::string>& keys) {
        keys = split(cfg::s(kSettingKey[which]));
        return !keys.empty() && cfg::s(kSettingKey[which]) != kEmpty;
    };
    std::vector<std::string> keys;
    if (!cfg::b("menu.hashKeys")) {
        cfg::set_bool("menu.hashKeys", true, "menus: hash entries added once");
        if (saved(Items, keys)) {
            put(keys, "copyHash", { "copyPath", "copy" }, nullptr);
            put(keys, "hashes", { "editProps" }, "properties");
            put(keys, "computeHashes", { "hashes" }, nullptr);
            cfg::set_text(kSettingKey[Items], join(keys), "menus: hash entries added once");
        }
    }
    // "Open with", where Filo's menu lists the programs: into a saved items menu, once.
    if (keys::offered("openWith") && !cfg::b("menu.openWithKey")) {
        cfg::set_bool("menu.openWithKey", true, "menus: Open with added once");
        if (saved(Items, keys)) {
            put(keys, "openWith", { "open" }, "openNewWindow");
            cfg::set_text(kSettingKey[Items], join(keys), "menus: Open with added once");
        }
    }
    // Marks (2026-12): Mark / Unmark into a saved items menu, Unmark all here
    // into a saved folder menu, once each.
    if (!cfg::b("menu.markKeys")) {
        cfg::set_bool("menu.markKeys", true, "menus: mark entries added once");
        if (saved(Items, keys)) {
            put(keys, "mark", {}, "pin");
            cfg::set_text(kSettingKey[Items], join(keys), "menus: mark entries added once");
        }
        if (saved(Folder, keys)) {
            put(keys, "unmarkAll", { "refresh" }, nullptr);
            cfg::set_text(kSettingKey[Folder], join(keys), "menus: mark entries added once");
        }
    }
}

void command_on(const std::string& id)
{
    // The default menu has it already: at the commands' place, or (past the
    // first six) in its More commands.
    std::vector<std::string> keys = split(cfg::s(kSettingKey[Items]));
    const std::string        k    = "cmd:" + id;
    if (keys.empty() || index_of(keys, k) >= 0)
        return;
    // After the last command it places; with none, before "More commands", Properties or
    // More options, as the default has them; else at the end.
    int place = -1;
    for (int i = 0; i < (int)keys.size(); ++i)
        if (is_cmd(keys[(size_t)i]))
            place = i + 1;
    for (const char* before : { "moreCmds", "properties", "moreOptions" })
        if (place < 0 && index_of(keys, before) >= 0)
            place = index_of(keys, before);
    if (place < 0)
        place = (int)keys.size();
    keys.insert(keys.begin() + place, k);
    cfg::set_text(kSettingKey[Items], join(keys), "menus: a command switched on");
}

void command_off(const std::string& id)
{
    const std::string k = "cmd:" + id;
    for (int which : { (int)Items, (int)Folder }) {
        std::vector<std::string> keys = split(cfg::s(kSettingKey[which]));
        const int                at   = index_of(keys, k);
        if (at < 0)
            continue;   // (the default menu: it follows the switch by itself)
        keys.erase(keys.begin() + at);
        cfg::set_text(kSettingKey[which], keys.empty() ? std::string(kEmpty) : join(keys), "menus");
    }
}

// ---- a window's menus ----------------------------------------------------------

void attach(int pane, int which, dil::BoxLayout* column, dil::Item* sort_row, dil::Item* more_row, dil::Item* hash_row,
            dil::Item* open_row)
{
    if (!valid_which(which))
        return;
    One& m   = made(pane, which);
    m.column = column;
    m.sort   = sort_row;
    m.more   = more_row;
    m.hash   = hash_row;
    m.open   = open_row;
    if (column) {
        column->order_ctx = &m;
        column->order_fn  = &order_children;
        column->reorder();
    }
}

void forget(int pane)
{
    const auto it = g_windows.find(pane);
    if (it == g_windows.end())
        return;
    for (One& m : it->second->menu)
        if (m.column) {
            m.column->order_fn  = nullptr;
            m.column->order_ctx = nullptr;
        }
    delete it->second;
    g_windows.erase(it);
}

void apply(int pane, int which, const std::vector<std::string>& keys)
{
    One* m = one(pane, which);
    if (!m || m->keys == keys)
        return;
    m->keys = keys;
    if (m->column)
        m->column->reorder();
}

void item_added(int pane, int which, int kind, int index, dil::Item* it)
{
    if (!valid_which(which) || index < 0 || !it)
        return;
    One* m = &made(pane, which);
    // As barorder.cpp's: the list follows the Repeater's copies as
    // itemAdded / itemRemoved say them, and an address freed by the other
    // Repeater and given to this copy is never in two lists.
    std::vector<dil::Item*>& v = kind == 0 ? m->rows : m->seps;
    for (dil::Item*& p : kind == 0 ? m->seps : m->rows)
        if (p == it)
            p = nullptr;
    if (index > (int)v.size())
        v.resize((size_t)index, nullptr);
    v.insert(v.begin() + index, it);
    if (m->column)
        m->column->reorder();
}

void item_removed(int pane, int which, int kind, int index)
{
    One* m = one(pane, which);
    if (!m || index < 0)
        return;
    std::vector<dil::Item*>& v = kind == 0 ? m->rows : m->seps;
    if (index >= (int)v.size())
        return;
    v.erase(v.begin() + index);
}

} // namespace menus
} // namespace fx

// Filo's own actions and their keys -- see keys.h.

#include "src/keys.h"

#include "src/commands.h"
#include "src/config.h"
#include "src/keys_os.h"
#include "src/listing.h"
#include "src/ownfile.h"

#include "dil/json/dil_json.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_keyseq.h"
#include "dil/runtime/dil_log.h"

#include <set>
#include <unordered_map>
#include <vector>

namespace fx {
namespace keys {

namespace {

// Every built-in action, in the order the Keys page and the palette list them,
// with its default keys ("" for none).
struct Def
{
    const char* id;
    const char* label;
    const char* main;
    const char* alt;
};
const Def kDefs[] = {
    { "palette",       "Go to a folder (palette)",           "Ctrl+P",       "" },
    { "commands",      "Find an action (palette)",           "Ctrl+Shift+P", "" },
    { "back",          "Back",                               "Alt+Left",     "" },
    { "forward",       "Forward",                            "Alt+Right",    "" },
    { "up",            "Up to the parent folder",            "Alt+Up",       "Backspace" },
    { "refresh",       "Refresh",                            "F5",           "" },
    { "editPath",      "Type a path",                        "Ctrl+L",       "Alt+D" },
    { "find",          "Search this folder",                 "Ctrl+F",       "F3" },
    { "newWindow",     "New window",                         "Ctrl+N",       "" },
    { "openNewWindow", "Open the selected folder in a new window", "",        "" },
    { "closeWindow",   "Close the window",                   "Ctrl+W",       "" },
    { "settings",      "Settings",                           "Ctrl+,",       "" },
    { "newFolder",     "New folder",                         "Ctrl+Shift+N", "" },
    { "newFile",       "New file",                           "",             "" },
    { "rename",        "Rename",                             "F2",           "" },
    { "batchRename",   "Batch rename",                       "Ctrl+Shift+R", "" },
    { "editProps",     "Edit properties (dates, attributes)", "Alt+Return",  "Alt+Enter" },
    { "delete",        "Delete",                             "Delete",       "" },
    { "deleteForever", "Delete for good",                    "Shift+Delete", "" },
    // In the bin (none where the system keeps no deleted items: offered()).
    { "restore",       "Restore the selected items from the {bin}", "",       "" },
    { "restoreWhole",  "Restore the whole deleted folder",   "",             "" },
    { "emptyBin",      "Empty the {bin}",                    "",             "" },
    { "cut",           "Cut",                                "Ctrl+X",       "" },
    { "copy",          "Copy",                               "Ctrl+C",       "" },
    { "paste",         "Paste",                              "Ctrl+V",       "" },
    { "copyPath",      "Copy path",                          "Ctrl+Shift+C", "" },
    { "undo",          "Undo",                               "Ctrl+Z",       "" },
    { "redo",          "Redo",                               "Ctrl+Y",       "Ctrl+Shift+Z" },
    { "selectAll",     "Select all",                         "Ctrl+A",       "" },
    { "compress",      "Compress to zip",                    "",             "" },
    { "extractHere",   "Extract the selected zip here",      "",             "" },
    { "extractTo",     "Extract the selected zip to a folder of its name", "", "" },
    { "extractAsk",    "Extract the selected zip to...",     "",             "" },
    { "hashes",        "Hashes of the selected file",        "",             "" },
    { "computeHashes", "Compute hashes (Hash column)",       "",             "" },
    { "properties",    "Windows' Properties",                "",             "" },
    { "contextMenu",   "Open the menu of the selected items", "Menu",        "Shift+F10" },
    { "pin",           "Pin or unpin this folder",           "",             "" },
    // Marks (src/marks.h). Space is the toggle's (it is not type-to-filter's:
    // a search never begins with a space).
    { "mark",          "Mark or unmark the selected items",  "Space",        "" },
    { "markSet",       "Mark the selected items",            "",             "" },
    { "markClear",     "Unmark the selected items",          "",             "" },
    { "markNext",      "Go to the next marked item",         "Alt+Space",    "" },
    { "markPrev",      "Go to the previous marked item",     "Alt+Shift+Space", "" },
    { "selectMarked",  "Select the marked items",            "",             "" },
    { "unmarkAll",     "Unmark everything in this folder",   "",             "" },
    { "viewDetails",   "View: details",                      "Ctrl+Shift+1", "" },
    { "viewList",      "View: list",                         "Ctrl+Shift+2", "" },
    { "viewIcons",     "View: icons",                        "Ctrl+Shift+3", "" },
    { "thumbBigger",   "Bigger thumbnails",                  "Ctrl+=",       "" },
    { "thumbSmaller",  "Smaller thumbnails",                 "Ctrl+-",       "" },
    { "sortName",      "Sort by name",                       "",             "" },
    { "sortModified",  "Sort by date modified",              "",             "" },
    { "sortType",      "Sort by type",                       "",             "" },
    { "sortSize",      "Sort by size",                       "",             "" },
    { "sortCreated",   "Sort by date created",               "",             "" },
    { "sortExtension", "Sort by extension",                  "",             "" },
    { "sortAttributes", "Sort by attributes",                "",             "" },
    { "sortMark",      "Sort by mark",                       "",             "" },
    { "sortReverse",   "Sort the other way round",           "",             "" },
    { "toggleTree",    "Show or hide the tree",              "",             "" },
    { "toggleHidden",  "Show or hide hidden items",          "Ctrl+H",       "" },
    { "toggleExt",     "Show or hide file extensions",       "",             "" },
    { "foldersFirst",  "Folders first, or mixed",            "",             "" },
    { "showOps",       "Show file operations",               "",             "" },
    { "sizeStorage",   "Calculate folder sizes on this storage", "",          "" },
};
// (The last ten of those without a key were the menus' alone until review
// round 6: "every action can be rebound" did not hold for them, and "Find an
// action" did not find them. A name with "{bin}" is said in this system's word.)
const int kCount = (int)(sizeof kDefs / sizeof *kDefs);

// An action's two default keys on this system: the ones above, unless the
// system has its own for it (src/keys_os.h: none on Windows and Linux).
struct DefKeys
{
    const char* main[sizeof kDefs / sizeof *kDefs];
    const char* alt[sizeof kDefs / sizeof *kDefs];
};
const DefKeys& def_keys()
{
    static const DefKeys keys = [] {
        DefKeys k;
        for (int i = 0; i < kCount; ++i) {
            k.main[i] = kDefs[i].main;
            k.alt[i]  = kDefs[i].alt;
        }
        int                     n     = 0;
        const sys::Other* const other = sys::other_defaults(n);
        for (int o = 0; o < n; ++o)
            for (int i = 0; i < kCount; ++i)
                if (strcmp(other[o].id, kDefs[i].id) == 0) {
                    k.main[i] = other[o].main;
                    k.alt[i]  = other[o].alt;
                }
        return k;
    }();
    return keys;
}
inline const char* def_main(int i) { return def_keys().main[i]; }
inline const char* def_alt(int i) { return def_keys().alt[i]; }

// The keys of the list itself, which no action can have: they move the cursor.
// (Space was one: it is Mark / Unmark's now, which the Keys page can move.)
const char* const kFixed[] = { "Return", "Enter", "Up", "Down", "Left", "Right", "Home", "End", "PageUp", "PageDown",
                               "Escape", "Tab", "Shift+Tab",
                               // The List and Icons views: the cursor moved without the selection, and its item toggled.
                               "Ctrl+Up", "Ctrl+Down", "Ctrl+Left", "Ctrl+Right", "Ctrl+Space" };

// What the user changed: action -> its two keys (texts; "" for none).
std::unordered_map<std::string, std::pair<std::string, std::string>> g_own;
dil::VecModel<ui::KeyRow>                                            g_rows;
dil::TimerHandle                                                     g_save;

fx::PathStr file() { return cfg::folder() + FX_SEP FX_T("keys.json"); }
own::File   g_file;   // (what of it was read: src/ownfile.h)

int index_of(const std::string& id)
{
    for (int i = 0; i < kCount; ++i)
        if (id == kDefs[i].id)
            return i;
    return -1;
}

// The two keys of action `i` now.
std::pair<std::string, std::string> keys_at(int i)
{
    const auto it = g_own.find(kDefs[i].id);
    return it != g_own.end() ? it->second : std::make_pair(std::string(def_main(i)), std::string(def_alt(i)));
}

bool parse(const std::string& text, int& key, int& mods)
{
    return !text.empty() && dil::keys::combo_of(text, key, mods);
}

// Each action's two keys, parsed once each time the keys change: is_own(),
// action_with() and set()'s look for a key's owner parsed every action's
// texts at every call -- for each command at each publish (clash_text,
// own_key), for each action's two keys at each Keys page publish.
struct Parsed
{
    int  key[2]  = { 0, 0 };
    int  mods[2] = { 0, 0 };
    bool ok[2]   = { false, false };
};
std::vector<Parsed> g_parsed;
uint64_t            g_own_gen    = 1;   // moved whenever g_own changes (own_changed)
uint64_t            g_parsed_gen = 0;   // the g_own_gen g_parsed was made for

void own_changed() { ++g_own_gen; }

const Parsed& parsed_at(int i)
{
    if (g_parsed_gen != g_own_gen) {
        g_parsed.assign((size_t)kCount, Parsed());
        for (int a = 0; a < kCount; ++a) {
            if (!offered(kDefs[a].id))
                continue;   // (no key is its: nothing here can take one from it or lose one to it)
            const auto        k       = keys_at(a);
            const std::string* t[2]   = { &k.first, &k.second };
            Parsed&           p       = g_parsed[(size_t)a];
            for (int s = 0; s < 2; ++s)
                p.ok[s] = parse(*t[s], p.key[s], p.mods[s]);
        }
        g_parsed_gen = g_own_gen;
    }
    return g_parsed[(size_t)i];
}

// Whether slot `slot` of action `i` is key + mods now.
bool has(int i, int slot, int key, int mods)
{
    const Parsed& p = parsed_at(i);
    return p.ok[slot] && p.key[slot] == key && p.mods[slot] == mods;
}

const int kCtrlMod = 0x04000000, kAltMod = 0x08000000;

// A key that types a character (letter, digit...) without Ctrl or Alt: it
// belongs to type-to-filter, never to an action. Not Space, which the list
// never types (a search does not begin with one): Mark / Unmark has it.
bool plain(int key, int mods) { return key > 0x20 && key < 0x7F && !(mods & (kCtrlMod | kAltMod)); }

bool g_unsaved = false;   // a save is waiting on g_save (flush() writes it at once)

void write()
{
    g_unsaved = false;
    dil::json::Value root = dil::json::object();
    for (int i = 0; i < kCount; ++i) {
        const auto it = g_own.find(kDefs[i].id);
        if (it == g_own.end())
            continue;
        dil::json::Value pair = dil::json::array();
        pair.push_back(dil::json::Value(it->second.first));
        pair.push_back(dil::json::Value(it->second.second));
        root.set(kDefs[i].id, pair);
    }
    const std::string  text = root.dump(2);
    make_folders(cfg::folder());   // (a first run: nothing else wrote there yet; the long form)
    if (!g_file.may_write(file()))
        return;   // (said in the log)
    unsigned long err = 0;
    if (!save_file(file(), text, &err))
        dil::log_warning("filo", "keys.json not written: error %lu", err);
}

// The page's rows and the windows' Shortcuts follow; saved half a second later.
void publish(bool save)
{
    std::vector<ui::KeyRow> rows;
    for (int i = 0; i < kCount; ++i) {
        if (!offered(kDefs[i].id))
            continue;
        const auto k = keys_at(i);
        ui::KeyRow r;
        r.id          = kDefs[i].id;
        r.label       = os::worded(kDefs[i].label);
        r.main        = shown(k.first);     // (only read on the page: the boxes set a key by its codes)
        r.alt         = shown(k.second);
        r.isDefault   = k.first == def_main(i) && k.second == def_alt(i);
        std::string clash;
        for (const std::string& t : { k.first, k.second }) {
            int key = 0, mods = 0;
            if (!parse(t, key, mods))
                continue;
            const std::string cmd = commands::name_with(key, mods);
            if (!cmd.empty())
                clash = "Also the hotkey of your command \"" + cmd + "\"" +
                        (commands::takes_over(key, mods) ? ", which has it." : "; this action has it.");
        }
        r.clash = clash;
        rows.push_back(r);
    }
    if (rows.size() != g_rows.rows().size())
        g_rows.assign(std::move(rows));
    else
        for (size_t i = 0; i < rows.size(); ++i)
            if (!(rows[i] == g_rows.rows()[i]))
                g_rows.set((int)i, rows[i]);
    ui::KeyMap::set_serial(ui::KeyMap::serial() + 1);
    cfg::keys_changed();   // the settings' hints that name an action's keys
    if (save) {
        g_save.cancel();
        g_unsaved = true;
        g_save    = dil::after(500, [] { write(); });
        commands::refresh();   // their "Filo uses this key" notes follow
    }
}

// Sets one slot, keeping what the user changed only where it differs.
void put(int i, int slot, const std::string& text)
{
    auto k = keys_at(i);
    (slot == 0 ? k.first : k.second) = text;
    if (k.first.empty() && !k.second.empty())
        std::swap(k.first, k.second);   // an alternative alone becomes the main key
    if (k.first == def_main(i) && k.second == def_alt(i))
        g_own.erase(kDefs[i].id);
    else
        g_own[kDefs[i].id] = k;
    own_changed();
}

// The list's own keys (kFixed), parsed once.
bool fixed(int key, int mods)
{
    static const std::vector<std::pair<int, int>> parsed = [] {
        std::vector<std::pair<int, int>> out;
        for (const char* f : kFixed) {
            int k = 0, m = 0;
            if (parse(f, k, m))
                out.push_back({ k, m });
        }
        return out;
    }();
    for (const auto& f : parsed)
        if (f.first == key && f.second == mods)
            return true;
    return false;
}

// Each key with one action: two with one key (a newer Filo's default that the
// user had given to another action, a hand-edited keys.json) left the second
// dead, and the Keys page said nothing. The user's own keys go first, in the
// page's order; a default another action has by the user's choice is dropped.
void one_owner()
{
    std::set<std::pair<int, int>> taken;
    // (Whose keys are the user's, asked once: the first pass may give an
    // action its defaults back, and the second then saw its keys as taken.)
    std::vector<bool> own_at((size_t)kCount);
    for (int i = 0; i < kCount; ++i)
        own_at[(size_t)i] = g_own.count(kDefs[i].id) != 0;
    auto pass = [&](bool own) {
        for (int i = 0; i < kCount; ++i) {
            if (own_at[(size_t)i] != own || !offered(kDefs[i].id))
                continue;
            const auto               k = keys_at(i);
            std::vector<std::string> kept;
            for (const std::string& t : { k.first, k.second }) {
                int key = 0, mods = 0;
                if (t.empty() || (parse(t, key, mods) && !taken.insert({ key, mods }).second))
                    continue;
                kept.push_back(t);
            }
            std::pair<std::string, std::string> now(kept.size() > 0 ? kept[0] : std::string(),
                                                    kept.size() > 1 ? kept[1] : std::string());
            if (now == k)
                continue;
            if (now.first == def_main(i) && now.second == def_alt(i))
                g_own.erase(kDefs[i].id);
            else
                g_own[kDefs[i].id] = now;
            own_changed();
        }
    };
    pass(true);
    pass(false);
}

} // namespace

void load()
{
    g_own.clear();
    // (Delete shared too: another Filo's save renames its file over this one.)
    std::string text;
    if (g_file.read(file(), text, 1 << 20)) {
        dil::json::Value root;
        if (!dil::json::parse(text, root) || !root.is_object())
            g_file.not_ours();   // (put aside before it is written over)
        else
            for (int i = 0; i < kCount; ++i) {
                const dil::json::Value& v = root[kDefs[i].id];
                if (!v.is_array())
                    continue;
                std::pair<std::string, std::string> k(v[0].to_string(), v[1].to_string());
                int key = 0, mods = 0;
                // Not a key, one that types a character, or one of the list's
                // own (Enter, the arrows: a hand-edited file): dropped.
                if (!k.first.empty() && (!parse(k.first, key, mods) || plain(key, mods) || fixed(key, mods)))
                    k.first.clear();
                if (!k.second.empty() && (!parse(k.second, key, mods) || plain(key, mods) || fixed(key, mods)))
                    k.second.clear();
                if (k.first.empty() && !k.second.empty())
                    std::swap(k.first, k.second);
                g_own[kDefs[i].id] = k;
            }
    }
    own_changed();
    one_owner();
    publish(false);
}

std::vector<std::string> of(const std::string& action)
{
    std::vector<std::string> out;
    const int i = index_of(action);
    if (i < 0 || !offered(action))
        return out;
    const auto k = keys_at(i);
    for (const std::string& t : { k.first, k.second }) {
        int key = 0, mods = 0;
        if (parse(t, key, mods) && !commands::takes_over(key, mods))
            out.push_back(t);
    }
    return out;
}

// A key a text box acts on (by key code): Backspace, Delete, the clipboard and
// undo keys, and the arrows / Home / End with Shift or Ctrl (selecting, words).
static bool text_key(int key, int mods)
{
    const int kShiftMod = 0x02000000, kMetaMod = 0x10000000;
    if (mods & (kAltMod | kMetaMod))
        return false;
    const bool ctrl = (mods & kCtrlMod) != 0, shift = (mods & kShiftMod) != 0;
    switch (key) {
    case 0x01000003:   // Backspace
    case 0x01000007:   // Delete
        return true;
    case 0x01000006:   // Insert (Ctrl+Insert copies, Shift+Insert pastes)
    case 0x01000010:   // Home
    case 0x01000011:   // End
    case 0x01000012:   // Left
    case 0x01000013:   // Up
    case 0x01000014:   // Right
    case 0x01000015:   // Down
        return ctrl || shift;
    default: break;
    }
    return ctrl && (key == 'A' || key == 'C' || key == 'V' || key == 'X' || key == 'Z' || key == 'Y');
}

bool edits_text(const std::string& action)
{
    for (const std::string& t : of(action)) {
        int key = 0, mods = 0;
        if (parse(t, key, mods) && text_key(key, mods))
            return true;
    }
    return false;
}

std::vector<Action> actions()
{
    std::vector<Action> out;
    for (int i = 0; i < kCount; ++i) {
        if (!offered(kDefs[i].id))
            continue;
        const auto k = keys_at(i);
        out.push_back({ kDefs[i].id, os::worded(kDefs[i].label),
                        k.first + (k.second.empty() ? "" : (k.first.empty() ? "" : ", ") + k.second) });
    }
    return out;
}

std::string label_of(const std::string& action)
{
    const int i = index_of(action);
    return i < 0 ? std::string() : os::worded(kDefs[i].label);
}

bool offered(const std::string& action)
{
    static const struct
    {
        const char* id;
        bool os::Caps::* cap;
    } kNeeds[] = {
        // The system's own Properties window, and its context menu.
        { "properties", &os::Caps::shellProperties },
        { "moreOptions", &os::Caps::shellMenu },
        // Deleted items kept to be put back: what is done inside the bin.
        { "restore", &os::Caps::trash },
        { "restoreWhole", &os::Caps::trash },
        { "purge", &os::Caps::trash },
        { "emptyBin", &os::Caps::trash },
        // The programs that open an item, where no menu of the system's lists them.
        { "openWith", &os::Caps::openWith },
        // A phone's storage.
        { "sizeStorage", &os::Caps::devices },
    };
    for (const auto& n : kNeeds)
        if (action == n.id)
            return os::caps().*n.cap;
    return true;
}

bool is_own(int key, int mods)
{
    if (fixed(key, mods))
        return true;
    return !action_with(key, mods).empty();
}

std::string action_with(int key, int mods, const std::string& except)
{
    for (int i = 0; i < kCount; ++i) {
        if (except == kDefs[i].id)
            continue;
        if (has(i, 0, key, mods) || has(i, 1, key, mods))
            return kDefs[i].id;
    }
    return std::string();
}

dil::Model<ui::KeyRow>* rows() { return &g_rows; }

std::string key_text(int key, int mods) { return commands::hotkey_text(key, mods); }

std::string shown(const std::string& keys)
{
    // (", " parts an action's two keys; a key that is a comma is "Ctrl+,", and
    // the comma found before a space is then the list's.)
    std::string out;
    size_t      at = 0;
    for (;;) {
        const size_t cut = keys.find(", ", at);
        out += sys::shown(keys.substr(at, cut == std::string::npos ? cut : cut - at));
        if (cut == std::string::npos)
            break;
        out += ", ";
        at = cut + 2;
    }
    return out;
}

std::string clash_text(const std::string& action, int slot, int key, int mods)
{
    (void)slot;
    const std::string text = shown(key_text(key, mods));
    if (text.empty())
        return std::string();
    if (fixed(key, mods))
        return text + " moves through the list; it cannot be given to an action.";
    if (plain(key, mods))
        return text + " types into the search; an action's key needs Ctrl or Alt (or is an F key, Delete...).";
    const std::string other = action_with(key, mods, action);
    if (!other.empty())
        return text + " is the key of \"" + label_of(other) + "\". Use it here, and take it from that action?";
    const std::string cmd = commands::name_with(key, mods);
    if (!cmd.empty())
        return text + " is the hotkey of your command \"" + cmd + "\". Use it here too? The command keeps it only "
                      "with \"Use it anyway\".";
    return std::string();
}

void set(const std::string& action, int slot, int key, int mods)
{
    const int i = index_of(action);
    const std::string text = key_text(key, mods);
    if (i < 0 || text.empty() || plain(key, mods) || fixed(key, mods))
        return;
    slot = slot == 0 ? 0 : 1;
    // The key this box has already: nothing to do. (It went on to the loop
    // below, which took it from the action itself -- the alternative moved
    // into the emptied main slot and was written over: pressing Ctrl+F again
    // in Find's first box lost F3.)
    if (has(i, slot, key, mods))
        return;
    // The action's own other key: the two change places (giving the main slot
    // its alternative dropped the old main key).
    if (has(i, slot == 0 ? 1 : 0, key, mods)) {
        const auto        own = keys_at(i);
        const std::string was = slot == 0 ? own.first : own.second;
        put(i, slot == 0 ? 1 : 0, was);
        put(i, slot, text);
        publish(true);
        return;
    }
    // Taken from whichever other action had it (this one has it in neither slot).
    for (int j = 0; j < kCount; ++j) {
        if (j == i)
            continue;
        if (has(j, 0, key, mods))
            put(j, 0, std::string());
        else if (has(j, 1, key, mods))
            put(j, 1, std::string());
    }
    put(i, slot, text);
    publish(true);
}

void clear(const std::string& action, int slot)
{
    const int i = index_of(action);
    if (i < 0)
        return;
    put(i, slot, std::string());
    publish(true);
}

void reset(const std::string& action)
{
    const int i = index_of(action);
    if (i < 0)
        return;
    // Its defaults come back, taken from any action that has them now.
    for (const char* d : { def_main(i), def_alt(i) }) {
        int key = 0, mods = 0;
        if (!parse(d, key, mods))
            continue;
        for (int j = 0; j < kCount; ++j) {
            if (j == i)
                continue;
            // (has() reads what put() made of j a step before: the cache follows each put.)
            if (has(j, 0, key, mods))
                put(j, 0, std::string());
            else if (has(j, 1, key, mods))
                put(j, 1, std::string());
        }
    }
    g_own.erase(kDefs[i].id);
    own_changed();
    publish(true);
}

void reset_all()
{
    g_own.clear();
    own_changed();
    publish(true);
}

void changed() { publish(false); }

bool refused(int key, int mods)
{
    if (plain(key, mods))
        return true;
    return is_own(key, mods) && action_with(key, mods).empty();
}

void flush()
{
    if (!g_unsaved)
        return;
    g_save.cancel();
    write();
}

} // namespace keys
} // namespace fx

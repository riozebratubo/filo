// The user's own commands -- see commands.h.

#include "src/commands.h"

#include "src/barorder.h"
#include "src/menuorder.h"

#include "src/bridge.h"
#include "src/config.h"
#include "src/icons.h"
#include "src/keys.h"
#include "src/listing.h"
#include "src/shellfolder.h"

#include "dil/json/dil_json.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cwctype>
#include <functional>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "src/bin.h"

namespace fx {
namespace commands {

namespace {

struct Command
{
    std::string name, program, start, parameters, extensions, hotkey;
    bool        each = false, menu = false, toolbar = false, over = false;
    bool        bin = false;          // also offered (menu, bar, hotkey) inside the Recycle Bin
    int         applies = 0;          // 0 anything, 1 files, 2 folders
    int         key = 0, mods = 0;    // the hotkey, as key codes; key 0: none
    // Never shown: what the bar's arrangement knows it by (src/barorder.h),
    // kept whatever is edited -- its place in the list, its name, its program.
    std::string id;
};

std::vector<Command>         g_commands;
dil::VecModel<ui::CommandRow> g_rows;
dil::TimerHandle             g_save;
bool                         g_unsaved = false;   // a save is waiting on g_save (flush() writes it at once)
std::atomic<bool>            g_browsing{ false }; // the program picker is open

// A run waiting for its "many files" warning to be answered: one a window
// (it was one for all of them, and a second window's question took the first
// one's place -- Run in the first window started the second's command).
struct Pending
{
    int                       index = -1;
    // The command as it was asked about: the list may be edited (one removed
    // above it, this one changed) before the question is answered.
    Command                   command;
    int                       pane  = 0;
    std::vector<std::wstring> paths;
    std::vector<bool>         folders;
    std::wstring              folder;
};
std::unordered_map<int, Pending> g_pending;   // by window

// A new command's id: 16 hex digits that no other command in the list has.
std::string new_id()
{
    static uint64_t seq = 0;
    for (;;) {
        LARGE_INTEGER t{};
        ::QueryPerformanceCounter(&t);
        uint64_t v = (uint64_t)t.QuadPart * 0x9E3779B97F4A7C15ull ^ (uint64_t)::GetTickCount64() << 20 ^
                     (uint64_t)::GetCurrentProcessId() << 40 ^ ++seq * 0xBF58476D1CE4E5B9ull;
        v ^= v >> 31;
        char buf[17];
        snprintf(buf, sizeof buf, "%016llx", (unsigned long long)v);
        bool taken = false;
        for (const Command& c : g_commands)
            taken = taken || c.id == buf;
        if (!taken)
            return buf;
    }
}

const int kShift = 0x02000000, kCtrl = 0x04000000, kAlt = 0x08000000;

// Whether Filo uses a key itself: an action's (as the Keys page has them,
// src/keys.h) or one that moves through the list.
bool own_key(int key, int mods) { return key != 0 && keys::is_own(key, mods); }

struct Named
{
    int         key;
    const char* name;
};
const Named kNamed[] = {
    { 0x01000000, "Escape" }, { 0x01000001, "Tab" },    { 0x01000003, "Backspace" }, { 0x01000004, "Return" },
    { 0x01000005, "Enter" },  { 0x01000006, "Insert" }, { 0x01000007, "Delete" },    { 0x01000010, "Home" },
    { 0x01000011, "End" },    { 0x01000012, "Left" },   { 0x01000013, "Up" },        { 0x01000014, "Right" },
    { 0x01000015, "Down" },   { 0x01000016, "PageUp" }, { 0x01000017, "PageDown" },  { 0x20, "Space" },
};

// "Ctrl+Alt+E"; "" for what is no hotkey (a modifier alone).
std::string key_text(int key, int mods)
{
    std::string name;
    if (key >= 0x01000030 && key <= 0x01000047)
        name = "F" + std::to_string(key - 0x01000030 + 1);
    else if (key > 0x20 && key < 0x7F)
        name = std::string(1, (char)(key >= 'a' && key <= 'z' ? key - 'a' + 'A' : key));
    else
        for (const Named& n : kNamed)
            if (n.key == key)
                name = n.name;
    if (name.empty())
        return name;
    std::string out;
    if (mods & kCtrl) out += "Ctrl+";
    if (mods & kAlt) out += "Alt+";
    if (mods & kShift) out += "Shift+";
    return out + name;
}

// A key that types a character (a letter, a digit, Space) without Ctrl or
// Alt: never a hotkey -- it would be taken from type-to-filter.
bool plain_key(int key, int mods) { return key >= 0x20 && key < 0x7F && !(mods & (kCtrl | kAlt)); }

// What stands in the way of a hotkey for the command at `index` (-1: one not
// yet made), as the settings page says it. "" for nothing.
std::string clash_text(int index, int key, int mods, bool over)
{
    const std::string hotkey = key_text(key, mods);
    if (hotkey.empty())
        return std::string();
    if (plain_key(key, mods))
        return hotkey + " types into the search: a hotkey needs Ctrl or Alt.";
    for (size_t i = 0; i < g_commands.size(); ++i)
        if ((int)i != index && g_commands[i].key == key && g_commands[i].mods == mods)
            return "Also the hotkey of \"" + g_commands[i].name + "\": the first of the two runs.";
    if (own_key(key, mods))
        return over ? "Filo's own use of " + hotkey + " is off while this command has it."
                    : "Filo uses " + hotkey + " itself. Switch on \"Use it anyway\" for the command to have it.";
    return std::string();
}

std::wstring file() { return cfg::folder() + L"\\commands.json"; }

void write()
{
    g_unsaved = false;
    dil::json::Value list = dil::json::array();
    for (const Command& c : g_commands) {
        dil::json::Value o = dil::json::object();
        o.set("id", dil::json::Value(c.id));
        o.set("name", dil::json::Value(c.name));
        o.set("program", dil::json::Value(c.program));
        o.set("startIn", dil::json::Value(c.start));
        o.set("parameters", dil::json::Value(c.parameters));
        o.set("hotkey", dil::json::Value(c.hotkey));
        o.set("key", dil::json::Value(c.key));
        o.set("modifiers", dil::json::Value(c.mods));
        o.set("oncePerItem", dil::json::Value(c.each));
        o.set("inMenu", dil::json::Value(c.menu));
        o.set("inToolbar", dil::json::Value(c.toolbar));
        o.set("overFilesKey", dil::json::Value(c.over));
        o.set("inRecycleBin", dil::json::Value(c.bin));
        o.set("appliesTo", dil::json::Value(c.applies));
        o.set("extensions", dil::json::Value(c.extensions));
        list.push_back(o);
    }
    dil::json::Value root = dil::json::object();
    root.set("commands", list);
    const std::string text = root.dump(2) + "\n";
    make_folders(cfg::folder());   // (the long form: SHCreateDirectoryEx stops at MAX_PATH)
    unsigned long err = 0;
    if (!save_file(file(), text, &err))
        dil::log_warning("filo", "commands.json not written: error %lu", err);
}

// The program's full path, for its icon: "notepad.exe" is found on the path.
std::wstring resolved(const std::string& program)
{
    const std::wstring   p = widen(program);
    std::vector<wchar_t> buf(MAX_PATH);
    DWORD                n = ::SearchPathW(nullptr, p.c_str(), L".exe", (DWORD)buf.size(), buf.data(), nullptr);
    // Found deeper than MAX_PATH: the answer is the size it needs (it was
    // taken as not found, and the bar's button had no icon).
    if (n >= buf.size()) {
        buf.resize((size_t)n + 1);
        n = ::SearchPathW(nullptr, p.c_str(), L".exe", (DWORD)buf.size(), buf.data(), nullptr);
    }
    return n > 0 && n < buf.size() ? std::wstring(buf.data(), n) : p;
}

// A toolbar command's icon by its program as written: the program is looked
// up on the path once, not at every publish (each key edit on the Keys page
// publishes; a program on a share gone away held the frame thread). Emptied
// when a command is saved, so a program installed since is found again.
std::unordered_map<std::string, std::string> g_icons;

const std::string& icon_of(const std::string& program)
{
    auto it = g_icons.find(program);
    if (it == g_icons.end())
        it = g_icons.emplace(program, icons::for_item(resolved(program))).first;
    return it->second;
}

// The rows, and what the windows read of the commands (the Cmd global).
// `tell_keys`: the Keys page's rows follow (not when it is the Keys page
// that asked: it has just published them itself).
void publish(bool save, bool tell_keys = true)
{
    std::vector<ui::CommandRow> rows;
    std::vector<std::string>    taken, menu_names, bar_icons, bar_tips;
    std::vector<int>            menu_index, bar_index;
    // The bar's commands by id, and whether each is offered in the Recycle Bin.
    std::vector<std::string>    bar_ids;
    std::vector<bool>           bar_bin;
    // The same for a window in the Recycle Bin: only the commands switched on there.
    std::vector<std::string>    bin_menu_names;
    std::vector<int>            bin_menu_index;
    // The context menus' commands by id (src/menuorder.h places them), and whether
    // each is offered in the Recycle Bin.
    std::vector<std::string>    menu_ids;
    std::vector<bool>           menu_bin;
    for (size_t i = 0; i < g_commands.size(); ++i) {
        const Command& c = g_commands[i];
        ui::CommandRow r;
        r.name       = c.name;
        r.program    = c.program;
        r.start      = c.start;
        r.parameters = c.parameters;
        r.extensions = c.extensions;
        r.hotkey     = c.hotkey;
        r.each       = c.each;
        r.menu       = c.menu;
        r.toolbar    = c.toolbar;
        r.over       = c.over;
        r.bin        = c.bin;
        r.applies    = c.applies;
        r.clash      = clash_text((int)i, c.key, c.mods, c.over);
        r.key        = c.key;
        r.mods       = c.mods;
        r.ownKey     = c.key != 0 && own_key(c.key, c.mods);
        rows.push_back(r);
        if (r.ownKey && c.over)
            taken.push_back(c.hotkey);
        const std::string label = (c.name.empty() ? c.program : c.name);
        if (c.menu && !c.program.empty()) {
            const std::string shown = c.hotkey.empty() ? label : label + "    " + c.hotkey;
            menu_names.push_back(shown);
            menu_index.push_back((int)i);
            menu_ids.push_back(c.id);
            menu_bin.push_back(c.bin);
            if (c.bin) {
                bin_menu_names.push_back(shown);
                bin_menu_index.push_back((int)i);
            }
        }
        if (c.toolbar && !c.program.empty()) {
            const std::string icon = icon_of(c.program);
            const std::string tip  = c.hotkey.empty() ? label : label + " (" + c.hotkey + ")";
            bar_icons.push_back(icon);
            bar_tips.push_back(tip);
            bar_index.push_back((int)i);
            bar_ids.push_back(c.id);
            bar_bin.push_back(c.bin);   // (the bar hides the others in the bin: fx::bar::plan)
        }
    }
    if (rows.size() != g_rows.rows().size())
        g_rows.assign(std::move(rows));
    else
        for (size_t i = 0; i < rows.size(); ++i)
            if (!(rows[i] == g_rows.rows()[i]))
                g_rows.set((int)i, rows[i]);
    ui::Cmd::set_taken(taken);
    ui::Cmd::set_menuNames(menu_names);
    ui::Cmd::set_menuIndex(menu_index);
    ui::Cmd::set_barIcons(bar_icons);
    ui::Cmd::set_barTips(bar_tips);
    ui::Cmd::set_barIndex(bar_index);
    ui::Cmd::set_barIds(bar_ids);
    ui::Cmd::set_barBin(bar_bin);
    ui::Cmd::set_binMenuNames(bin_menu_names);
    ui::Cmd::set_binMenuIndex(bin_menu_index);
    ui::Cmd::set_menuIds(menu_ids);
    ui::Cmd::set_menuBin(menu_bin);
    menus::refresh();   // the Menus page's names of the commands
    if (save) {
        g_save.cancel();
        g_unsaved = true;
        g_save    = dil::after(500, [] { write(); });
    }
    if (tell_keys)
        keys::changed();   // a key taken over (or given back) leaves its action (or comes back to it)
}

bool valid(int index) { return index >= 0 && index < (int)g_commands.size(); }

// ---- running ---------------------------------------------------------------------

std::wstring quoted(const std::wstring& path)
{
    // Quoted for a space, and for what a .bat's command line would take apart
    // ("R&D.txt", "a,b", "100%"); a last backslash is doubled, or it would
    // escape the closing quote.
    if (!path.empty() && path.find_first_of(L" \t&()[]{}^=;!'+,`~%<>|") == std::wstring::npos)
        return path;
    std::wstring out = L"\"" + path;
    if (!path.empty() && path.back() == L'\\')
        out += L'\\';
    return out + L"\"";
}

std::wstring leaf(const std::wstring& path)
{
    const size_t cut = path.find_last_of(L'\\');
    return cut == std::wstring::npos || cut + 1 >= path.size() ? path : path.substr(cut + 1);
}

// `text` with its placeholders written out. `items`: the paths of this start.
std::wstring expand(std::wstring text, const std::vector<std::wstring>& items, const std::wstring& folder)
{
    const std::wstring item = items.empty() ? folder : items[0];
    const std::wstring name = leaf(item);
    const size_t       dot  = name.find_last_of(L'.');
    const bool         has  = dot != std::wstring::npos && dot > 0;
    std::wstring       all, all_raw;
    for (const std::wstring& p : items) {
        if (!all.empty()) {
            all += L' ';
            all_raw += L' ';
        }
        all += quoted(p);
        all_raw += p;
    }
    // Each placeholder's value as it is put in bare (quoted when it needs it),
    // and as it is inside quotes the user wrote ("{item}", "{folder}\out.txt"):
    // as it is, a last backslash doubled only when the user's closing quote
    // comes right after it (it would escape that quote). {items} in quotes of
    // its own ("{items}") is a list -- it takes its own quotes and the user's go.
    const std::wstring stem = has ? name.substr(0, dot) : name;
    struct Sub
    {
        const wchar_t* key;
        std::wstring   value;    // as put in bare
        std::wstring   inside;   // as put in between the user's quotes
        bool           list;     // {items}: the user's quotes are dropped
    };
    const std::wstring ext = has ? name.substr(dot + 1) : std::wstring();
    const Sub subs[] = {
        { L"{items}", all, all_raw, true },
        { L"{item}", quoted(item), item, false },
        { L"{folder}", quoted(folder), folder, false },
        { L"{name}", quoted(name), name, false },
        { L"{stem}", quoted(stem), stem, false },
        // (Quoted bare too: a name may hold & | ^ < > or a space after its
        // last dot -- "photo.jpg&calc" through a .bat ran calc.)
        // (No extension: nothing, as before -- not an empty "" argument.)
        { L"{ext}", ext.empty() ? ext : quoted(ext), ext, false },
    };
    // One pass over the text as it was written: what a placeholder stood for
    // is never read again (a file named "{folder}.txt" stays that name). The
    // user's quotes are followed: a placeholder anywhere inside a quoted
    // argument is put in without quotes of its own (they were only seen when
    // the placeholder was the whole argument, and "{folder}\out.txt" came out
    // as ""C:\My Docs"\out.txt").
    std::wstring out;
    bool         in_q = false;
    for (size_t at = 0; at < text.size();) {
        if (text[at] == L'"') {
            in_q = !in_q;
            out += text[at++];
            continue;
        }
        bool put = false;
        if (text[at] == L'{')
            for (const Sub& s : subs) {
                const size_t len = wcslen(s.key);
                if (text.compare(at, len, s.key) == 0) {
                    const bool next_q = at + len < text.size() && text[at + len] == L'"';
                    const bool whole  = in_q && at > 0 && text[at - 1] == L'"' && next_q;
                    if (whole && s.list) {
                        out.pop_back();   // the user's opening quote
                        out += s.value;
                        at += len + 1;    // ...and the closing one
                        in_q = false;
                    } else if (in_q) {
                        std::wstring v = s.inside;
                        if (next_q && !v.empty() && v.back() == L'\\')
                            v += L'\\';
                        out += v;
                        at += len;
                    } else {
                        out += s.value;
                        at += len;
                    }
                    put = true;
                    break;
                }
            }
        if (!put)
            out += text[at++];
    }
    return out;
}

// Whether the command takes this selection: its kind, and its extensions.
// Nothing selected means the folder shown: not for a command only for files,
// nor one only for some extensions. `why`: what it is for, said when it does not.
bool takes(const Command& c, const std::vector<std::wstring>& paths, const std::vector<bool>& folders,
           std::string& why)
{
    // (A command only for folders: its extensions -- greyed in the editor,
    // kept from before -- say nothing.)
    std::wstring wanted = c.applies == 2 ? std::wstring() : widen(c.extensions);
    for (wchar_t& ch : wanted)
        if (ch >= L'A' && ch <= L'Z')
            ch = (wchar_t)(ch - L'A' + L'a');
    // Said by what actually stood in the way (a .jpg refused by a "files,
    // png" command was told "is only for files").
    const std::string kind_why = c.applies == 1 ? "is only for files" : "is only for folders";
    const std::string ext_why  = "is only for " + c.extensions + " files";
    if (paths.empty() && (c.applies == 1 || !wanted.empty())) {
        why = (c.applies == 1 && wanted.empty() ? kind_why : ext_why) + ": select some first";
        return false;
    }
    // "png; .jpg, txt": the extensions, once (the list was split again for
    // each item selected).
    std::unordered_set<std::wstring> exts;
    for (size_t at = 0; at <= wanted.size();) {
        size_t end = wanted.find_first_of(L";, ", at);
        if (end == std::wstring::npos)
            end = wanted.size();
        std::wstring one = wanted.substr(at, end - at);
        if (!one.empty() && one[0] == L'.')
            one.erase(0, 1);
        if (!one.empty())
            exts.insert(std::move(one));
        at = end + 1;
    }
    for (size_t i = 0; i < paths.size(); ++i) {
        const bool dir = i < folders.size() && folders[i];
        if ((c.applies == 1 && dir) || (c.applies == 2 && !dir)) {
            why = kind_why;
            return false;
        }
        if (!wanted.empty() && !dir) {
            // The item's extension has to be one of them.
            std::wstring       name = leaf(paths[i]);
            const size_t       dot  = name.find_last_of(L'.');
            std::wstring       ext  = dot == std::wstring::npos ? std::wstring() : name.substr(dot + 1);
            for (wchar_t& ch : ext)
                if (ch >= L'A' && ch <= L'Z')
                    ch = (wchar_t)(ch - L'A' + L'a');
            if (ext.empty() || !exts.count(ext)) {
                why = ext_why;
                return false;
            }
        }
    }
    return true;
}

// The longest command line Windows starts a program with (32,767 units, the
// program's own path among them); a .bat or .cmd runs in cmd.exe, which takes
// 8,191 (a longer one failed inside cmd, past Filo's check).
const size_t kMostLine = 32000, kMostCmdLine = 8000;

bool runs_in_cmd(const std::wstring& program)
{
    const size_t dot = program.find_last_of(L'.');
    if (dot == std::wstring::npos || program.find_first_of(L"\\/", dot) != std::wstring::npos)
        return false;
    std::wstring ext = program.substr(dot);
    for (wchar_t& ch : ext)
        if (ch >= L'A' && ch <= L'Z')
            ch = (wchar_t)(ch - L'A' + L'a');
    return ext == L".bat" || ext == L".cmd";
}

void start(int pane, const Command& c, const std::vector<std::wstring>& paths, const std::wstring& folder)
{
    const std::wstring program    = widen(c.program);
    const std::wstring parameters = widen(c.parameters.empty() ? std::string("{items}") : c.parameters);
    // Where it starts: the command's own folder, else the folder shown (when it
    // is one on a disk). A place the shell shows -- "::{...}", and "shell:..."
    // too (Windows refused "shell:Downloads" as the folder to start in, "The
    // directory name is invalid") -- leaves it to Windows.
    std::wstring dir = widen(c.start);
    if (dir.empty() && !shellfolder::is_shell(folder))
        dir = folder;
    std::vector<std::wstring> lines;
    if (c.each && !paths.empty())
        for (const std::wstring& p : paths)
            lines.push_back(expand(parameters, { p }, folder));
    else
        lines.push_back(expand(parameters, paths.empty() ? std::vector<std::wstring>{ folder } : paths, folder));
    // Too many items for one start: nothing is started, and the window says why
    // (it failed without a word).
    const size_t most = runs_in_cmd(program) ? kMostCmdLine : kMostLine;
    for (const std::wstring& line : lines)
        if (program.size() + line.size() > most) {
            const std::string label = c.name.empty() ? c.program : c.name;
            bridge::note(pane, "\"" + label + "\" was not started: " + std::to_string(paths.size()) +
                                   " items make a command line longer than Windows takes. Select fewer, or set the "
                                   "command to start once for each item.",
                         10000);
            return;
        }
    // The shell starts it (a .bat, a .lnk and a document work as a program does), off the frame thread.
    // What did not start is said in the window's status bar (it failed without a word).
    const std::string label = c.name.empty() ? c.program : c.name;
    std::thread([pane, label, program, dir, lines] {
        const HRESULT      co       = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const std::wstring start_in = startable_dir(dir);   // (asked here: a share's answer can be slow)
        DWORD              error    = 0;
        size_t             failed   = 0;
        for (const std::wstring& line : lines) {
            SHELLEXECUTEINFOW info{};
            info.cbSize       = sizeof info;
            info.fMask        = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
            info.lpFile       = program.c_str();
            info.lpParameters = line.c_str();
            info.lpDirectory  = start_in.empty() ? nullptr : start_in.c_str();
            info.nShow        = SW_SHOWNORMAL;
            if (!::ShellExecuteExW(&info)) {
                const DWORD e = ::GetLastError();
                if (!error)
                    error = e;
                ++failed;
                // The program is not there: the next ones would fail the same way.
                if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
                    failed = lines.size();
                    break;
                }
            }
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        if (!failed)
            return;
        // (Of the length the message has, as bridge's error_text: into a fixed
        // 512 letters a longer one failed, and only its number was said.)
        wchar_t* buf = nullptr;
        DWORD    n   = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                            FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr, error, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
        while (buf && n > 0 && (buf[n - 1] == L'\r' || buf[n - 1] == L'\n' || buf[n - 1] == L' ' || buf[n - 1] == L'.'))
            --n;
        std::string why = buf && n ? narrow(buf, (int)n) : "error " + std::to_string(error);
        if (buf)
            ::LocalFree(buf);
        std::string text = "\"" + label + "\" did not start";
        if (lines.size() > 1)
            text += " (" + std::to_string(failed) + " of " + std::to_string(lines.size()) + ")";
        text += ": " + why;
        dil::post([pane, text] { bridge::note(pane, text, 10000); });
    }).detach();
}

} // namespace

void load()
{
    // (Delete shared too, as settings.json is read: another Filo's save puts
    // its file in place by a rename, which an open without it refuses.)
    HANDLE h = ::CreateFileW(long_path(file()).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        std::string   text;
        LARGE_INTEGER size{};
        if (::GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 20)) {
            text.resize((size_t)size.QuadPart);
            DWORD got = 0;
            if (!::ReadFile(h, &text[0], (DWORD)text.size(), &got, nullptr))
                got = 0;
            text.resize(got);
        }
        ::CloseHandle(h);
        dil::json::Value root;
        if (!text.empty() && dil::json::parse(text, root))
            for (const dil::json::Value& v : root["commands"]) {
                Command c;
                c.id         = v["id"].to_string();
                c.name       = v["name"].to_string();
                c.program    = v["program"].to_string();
                c.start      = v["startIn"].to_string();
                c.parameters = v["parameters"].to_string();
                c.extensions = v["extensions"].to_string();
                // As save() keeps them (a hand edit's "e" or extra bits never
                // matched a key pressed: by_key() compares them as they are).
                c.key        = (int)v["key"].to_int();
                c.key        = c.key >= 'a' && c.key <= 'z' ? c.key - 'a' + 'A' : c.key;
                c.mods       = (int)v["modifiers"].to_int() & (kShift | kCtrl | kAlt);
                c.hotkey     = key_text(c.key, c.mods);
                if (c.hotkey.empty())
                    c.key = c.mods = 0;
                c.each    = v["oncePerItem"].to_bool();
                c.menu    = v["inMenu"].to_bool();
                c.toolbar = v["inToolbar"].to_bool();
                c.over    = v["overFilesKey"].to_bool();
                c.bin     = v["inRecycleBin"].to_bool();
                c.applies = (int)v["appliesTo"].to_int();
                if (c.applies < 0 || c.applies > 2)
                    c.applies = 0;   // (as save(): anything)
                if (plain_key(c.key, c.mods)) {   // (from before plain keys were refused)
                    c.key = c.mods = 0;
                    c.hotkey.clear();
                    c.over = false;
                }
                g_commands.push_back(c);
            }
    }
    // A commands.json from before the bar was arranged (or edited by hand)
    // has commands without ids, or two with one: given new ones, and saved.
    bool given = false;
    for (size_t i = 0; i < g_commands.size(); ++i) {
        bool twice = false;
        for (size_t j = 0; j < i; ++j)
            twice = twice || g_commands[j].id == g_commands[i].id;
        if (g_commands[i].id.empty() || twice) {
            g_commands[i].id.clear();
            g_commands[i].id = new_id();
            given = true;
        }
    }
    publish(given);
}

dil::Model<ui::CommandRow>* rows() { return &g_rows; }

int save(int index, const std::string& name, const std::string& program, const std::string& start,
         const std::string& parameters, const std::string& extensions, int key, int modifiers, bool each, bool menu,
         bool toolbar, bool over, int applies, bool in_bin)
{
    Command c;
    c.name       = name.empty() ? std::string("Command") : name;
    c.program    = program;
    c.start      = start;
    c.parameters = parameters;
    c.extensions = extensions;
    c.mods       = modifiers & (kShift | kCtrl | kAlt);
    c.key        = key >= 'a' && key <= 'z' ? key - 'a' + 'A' : key;
    c.hotkey     = key_text(c.key, c.mods);
    if (c.hotkey.empty() || plain_key(c.key, c.mods)) {
        c.key = c.mods = 0;
        c.hotkey.clear();
    }
    c.each    = each;
    c.menu    = menu;
    c.toolbar = toolbar;
    c.bin     = in_bin;
    c.over    = over && own_key(c.key, c.mods);
    c.applies = applies < 0 || applies > 2 ? 0 : applies;
    g_icons.clear();   // looked up again (a program installed or moved since)
    if (valid(index)) {
        const Command& was = g_commands[(size_t)index];
        c.id = was.id;   // the same command, edited
        // Put on the toolbar again (switched off, then on): it comes back to
        // the bar even if the bar's edit mode had deleted it -- the switch
        // said "on the toolbar" while no window showed it. Out of what the
        // saved order knows, it is placed as a new one.
        const bool was_on = was.toolbar && !was.program.empty();
        if (!was_on && c.toolbar && !c.program.empty())
            bar::forget_known("cmd:" + c.id);
        // The context menu's switch: into the items menu as it goes on, out
        // of both menus as it goes off (src/menuorder.h).
        const bool was_menu = was.menu && !was.program.empty();
        const bool is_menu  = c.menu && !c.program.empty();
        g_commands[(size_t)index] = c;
        if (!was_menu && is_menu)
            menus::command_on(c.id);
        else if (was_menu && !is_menu)
            menus::command_off(c.id);
    } else {
        c.id = new_id();
        g_commands.push_back(c);
        index = (int)g_commands.size() - 1;
        if (c.menu && !c.program.empty())
            menus::command_on(c.id);
    }
    publish(true);
    return index;
}

void remove(int index)
{
    if (!valid(index))
        return;
    menus::command_off(g_commands[(size_t)index].id);
    g_commands.erase(g_commands.begin() + index);
    publish(true);
}

void duplicate(int index)
{
    if (!valid(index))
        return;
    Command c = g_commands[(size_t)index];
    c.name += " (copy)";
    // Two commands cannot share a hotkey: the copy starts without one.
    c.key = c.mods = 0;
    c.hotkey.clear();
    c.over = false;
    c.id   = new_id();   // a command of its own: its own place in the bar
    g_commands.insert(g_commands.begin() + index + 1, c);
    if (c.menu && !c.program.empty())
        menus::command_on(c.id);
    publish(true);
}

std::string hotkey_text(int key, int modifiers)
{
    return key_text(key >= 'a' && key <= 'z' ? key - 'a' + 'A' : key, modifiers & (kShift | kCtrl | kAlt));
}

std::string name_with(int key, int mods)
{
    for (const Command& c : g_commands)
        if (c.key != 0 && c.key == key && c.mods == mods && !c.program.empty())
            return c.name.empty() ? c.program : c.name;
    return std::string();
}

bool takes_over(int key, int mods)
{
    for (const Command& c : g_commands)
        if (c.key != 0 && c.key == key && c.mods == mods && c.over && !c.program.empty())
            return true;
    return false;
}

void refresh() { publish(false, false); }   // (from keys::publish: its rows are new already)

std::vector<std::pair<std::string, std::string>> menu_commands()
{
    std::vector<std::pair<std::string, std::string>> out;
    for (const Command& c : g_commands)
        if (c.menu && !c.program.empty())
            out.emplace_back(c.id, c.name.empty() ? c.program : c.name);
    return out;
}

std::vector<std::string> names()
{
    std::vector<std::string> out;
    for (const Command& c : g_commands)
        out.push_back(c.program.empty() ? std::string() : (c.name.empty() ? c.program : c.name));
    return out;
}

bool is_own_key(int key, int modifiers)
{
    return own_key(key >= 'a' && key <= 'z' ? key - 'a' + 'A' : key, modifiers & (kShift | kCtrl | kAlt));
}

std::string hotkey_clash(int index, int key, int modifiers, bool over)
{
    return clash_text(index, key >= 'a' && key <= 'z' ? key - 'a' + 'A' : key, modifiers & (kShift | kCtrl | kAlt), over);
}

bool is_plain_key(int key, int modifiers) { return plain_key(key, modifiers & (kShift | kCtrl | kAlt)); }

namespace {

std::wstring lower_w(std::wstring s)
{
    for (wchar_t& c : s)
        c = (wchar_t)::towlower(c);
    return s;
}

// The fonts Windows has installed, as the registry lists them: the name
// ("Georgia Bold (TrueType)", "Cambria & Cambria Math (TrueType)") and its
// file (a bare name in C:\Windows\Fonts; a full path for a font installed
// for the user only).
std::vector<std::pair<std::wstring, std::wstring>> installed_fonts()
{
    std::vector<std::pair<std::wstring, std::wstring>> out;
    for (HKEY root : { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER }) {
        HKEY k = nullptr;
        if (::RegOpenKeyExW(root, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", 0, KEY_READ, &k) != ERROR_SUCCESS)
            continue;
        for (DWORD i = 0;; ++i) {
            wchar_t name[512];
            wchar_t data[1024];
            DWORD   nn = 512, dn = sizeof data, type = 0;
            const LONG r = ::RegEnumValueW(k, i, name, &nn, nullptr, &type, (BYTE*)data, &dn);
            if (r == ERROR_NO_MORE_ITEMS)
                break;
            if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ))
                continue;
            data[std::min<DWORD>(dn / sizeof(wchar_t), 1023)] = 0;
            std::wstring n(name, nn);
            const size_t paren = n.rfind(L" (");
            if (paren != std::wstring::npos)
                n.resize(paren);   // " (TrueType)", " (OpenType)"
            std::wstring file = data;
            // An expandable one ("%LOCALAPPDATA%\Microsoft\Windows\Fonts\x.ttf")
            // with its variables filled in: as written it was a file nowhere.
            if (type == REG_EXPAND_SZ && file.find(L'%') != std::wstring::npos) {
                const DWORD need = ::ExpandEnvironmentStringsW(file.c_str(), nullptr, 0);
                if (need > 1) {
                    std::wstring full(need, L'\0');
                    const DWORD got = ::ExpandEnvironmentStringsW(file.c_str(), &full[0], need);
                    if (got > 0 && got <= need) {
                        full.resize(got - 1);
                        file = std::move(full);
                    }
                }
            }
            out.emplace_back(n, file);
        }
        ::RegCloseKey(k);
    }
    return out;
}

// A font file's name as "Another font" takes it: the file in the Fonts folder
// without its .ttf ("georgia"); empty for a file the font engine cannot use
// that way (.ttc, .otf: the setting names files that end in .ttf).
std::wstring setting_name_of(const std::wstring& file)
{
    std::wstring base = file;
    const size_t slash = base.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        base.erase(0, slash + 1);
    if (base.size() <= 4 || lower_w(base.substr(base.size() - 4)) != L".ttf")
        return std::wstring();
    base.resize(base.size() - 4);
    return base;
}

// The family "Another font" `current` names ("georgia" -> "Georgia"), for the
// dialog to open on; empty when no installed font has that file.
std::wstring family_of(const std::wstring& current)
{
    if (current.empty())
        return std::wstring();
    const std::wstring want = lower_w(current);
    for (const auto& f : installed_fonts()) {
        if (lower_w(setting_name_of(f.second)) != want)
            continue;
        const size_t amp = f.first.find(L" & ");
        return amp == std::wstring::npos ? f.first : f.first.substr(0, amp);
    }
    return current;   // (a family name typed by hand: the dialog may know it)
}

// The family the font dialog gave ("Georgia") as "Another font" names it: its
// regular face's .ttf ("georgia"). A family with no such file (only a .ttc
// or an .otf) is written as its name, which the engine tries as name.ttf. A
// styled face's .ttf only for a family with no regular face listed at all:
// Cambria's regular is cambria.ttc, and its first .ttf, cambriab.ttf, drew
// every text in Filo bold.
std::wstring setting_of_family(const std::wstring& family)
{
    const std::wstring want = lower_w(family);
    std::wstring regular, other;
    bool         any_exact = false;
    for (const auto& f : installed_fonts()) {
        const std::wstring n = lower_w(f.first);
        bool exact = false, styled = false;
        size_t from = 0;
        for (;;) {   // each of "A & B"
            const size_t amp  = n.find(L" & ", from);
            const std::wstring part = n.substr(from, amp == std::wstring::npos ? std::wstring::npos : amp - from);
            if (part == want || part == want + L" regular")
                exact = true;
            else if (part.compare(0, want.size() + 1, want + L" ") == 0)
                styled = true;
            if (amp == std::wstring::npos)
                break;
            from = amp + 3;
        }
        any_exact = any_exact || exact;
        const std::wstring s = setting_name_of(f.second);
        if (s.empty())
            continue;
        if (exact && regular.empty())
            regular = s;
        else if (styled && other.empty())
            other = s;
    }
    if (!regular.empty())
        return regular;
    if (!other.empty() && !any_exact)
        return other;
    return family;
}

// The folder a picker opens in: `current` if it is a folder, the folder of a
// file, or the nearest folder above it that is there.
std::wstring existing_folder(std::wstring p)
{
    while (!p.empty()) {
        // (A relative path -- "notepad.exe" -- has no folder to open in.)
        // (Through the long form, which takes '\' only.)
        std::wstring back = p;
        std::replace(back.begin(), back.end(), L'/', L'\\');
        const bool  whole = (back.size() >= 3 && back[1] == L':' && back[2] == L'\\') || back.compare(0, 2, L"\\\\") == 0;
        const DWORD a     = whole ? ::GetFileAttributesW(long_path(back).c_str()) : INVALID_FILE_ATTRIBUTES;
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
            return p;
        const size_t slash = p.find_last_of(L"\\/");
        if (slash == std::wstring::npos)
            return std::wstring();
        p.resize(slash == 2 && p[1] == L':' ? 3 : slash);   // "C:\x" -> "C:\"
        if (p.size() == 3 && p[1] == L':' && ::GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES)
            return std::wstring();
    }
    return std::wstring();
}

// The system's dialogs, on the picker's thread (COM is initialised there).
// Each returns false when it was cancelled.
// The system's Open dialog (IFileOpenDialog, as pick_folder()): the old
// GetOpenFileNameW took a 1024-character buffer, and a longer path failed.
// A shortcut picked is followed to its program, as that one did.
bool pick_program(HWND owner, const std::wstring& current, std::wstring& out)
{
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
        return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
    const COMDLG_FILTERSPEC kinds[] = { { L"Programs and scripts", L"*.exe;*.bat;*.cmd;*.ps1;*.lnk;*.com" },
                                        { L"Everything", L"*.*" } };
    dlg->SetFileTypes(2, kinds);
    dlg->SetFileTypeIndex(1);
    dlg->SetTitle(L"The program this command runs");
    // Opens where the program written is (its folder), when it is somewhere.
    const std::wstring start = existing_folder(current);
    if (!start.empty()) {
        IShellItem* at = nullptr;
        if (SUCCEEDED(::SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&at))) && at) {
            dlg->SetFolder(at);
            at->Release();
        }
    }
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* got = nullptr;
        if (SUCCEEDED(dlg->GetResult(&got)) && got) {
            wchar_t* path = nullptr;
            if (SUCCEEDED(got->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out = path;
                ok  = true;
                ::CoTaskMemFree(path);
            }
            got->Release();
        }
    }
    dlg->Release();
    return ok;
}

bool pick_folder(HWND owner, const std::wstring& current, const wchar_t* title, std::wstring& out)
{
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
        return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    dlg->SetTitle(title);
    const std::wstring start = existing_folder(current);
    if (!start.empty()) {
        IShellItem* at = nullptr;
        if (SUCCEEDED(::SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&at)))) {
            dlg->SetFolder(at);
            at->Release();
        }
    }
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* got = nullptr;
        if (SUCCEEDED(dlg->GetResult(&got))) {
            wchar_t* path = nullptr;
            if (SUCCEEDED(got->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out = path;
                ok  = true;
                ::CoTaskMemFree(path);
            }
            got->Release();
        }
    }
    dlg->Release();
    return ok;
}

bool pick_font(HWND owner, const std::wstring& current, std::wstring& out)
{
    LOGFONTW lf{};
    const std::wstring family = family_of(current);
    wcsncpy_s(lf.lfFaceName, family.c_str(), _TRUNCATE);
    lf.lfCharSet = DEFAULT_CHARSET;
    CHOOSEFONTW cf{};
    cf.lStructSize = sizeof cf;
    cf.hwndOwner   = owner;
    cf.lpLogFont   = &lf;
    // TrueType only (the setting names a .ttf); the size and the style are
    // not Filo's to take from here: the family alone is kept.
    cf.Flags = CF_SCREENFONTS | CF_TTONLY | CF_NOVERTFONTS | CF_NOSCRIPTSEL | CF_NOSIZESEL | CF_NOSTYLESEL
             | (family.empty() ? 0 : CF_INITTOLOGFONTSTRUCT);
    if (!::ChooseFontW(&cf) || !lf.lfFaceName[0])
        return false;
    out = setting_of_family(lf.lfFaceName);
    return true;
}

// Runs picker `what` (0 the program, 1 a folder, 2 a font) on a thread of its
// own -- the system's dialog runs its own loop -- and hands what was picked
// to `done` on the UI thread. One at a time, owned by the window in front
// (the settings window): it opened behind it, and could be opened twice.
void pick_async(int what, const std::string& current, std::function<void(const std::string&)> done)
{
    if (g_browsing.exchange(true))
        return;
    const HWND         owner = ::GetForegroundWindow();
    const std::wstring cur   = widen(current);
    std::thread([what, cur, owner, done = std::move(done)] {
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::wstring  got;
        const bool    ok = what == 0 ? pick_program(owner, cur, got)
                         : what == 1 ? pick_folder(owner, cur, L"The folder", got)
                                     : pick_font(owner, cur, got);
        if (SUCCEEDED(co))
            ::CoUninitialize();
        const std::string picked = ok ? narrow(got) : std::string();
        dil::post([picked, ok, done] {
            g_browsing = false;
            if (ok)
                done(picked);
        });
    }).detach();
}

} // namespace

void browse(int asker, int what, const std::string& current)
{
    // What was picked is said through Cmd.browsed, with the editor opening
    // that asked (Cmd.browsedFor) and which picker it was (Cmd.browsedWhat).
    pick_async(what, current, [asker, what](const std::string& picked) {
        ui::Cmd::set_browsed(picked);
        ui::Cmd::set_browsedFor(asker);
        ui::Cmd::set_browsedWhat(what);
        ui::Cmd::set_browsedSerial(ui::Cmd::browsedSerial() + 1);
    });
}

void browse_setting(const std::string& key, int what, const std::string& current)
{
    // Written as the field's own edit would be: the row shows it from the setting.
    pick_async(what, current, [key](const std::string& picked) { cfg::set_text(key, picked, "settings: Browse"); });
}

int by_key(int key, int modifiers)
{
    if (key >= 'a' && key <= 'z')
        key = key - 'a' + 'A';
    const int mods = modifiers & (kShift | kCtrl | kAlt);
    for (size_t i = 0; i < g_commands.size(); ++i) {
        const Command& c = g_commands[i];
        if (c.key == 0 || c.key != key || c.mods != mods || c.program.empty())
            continue;
        // A key Filo uses itself is the command's only when it was said so.
        if (own_key(c.key, c.mods) && !c.over)
            continue;
        return (int)i;
    }
    return -1;
}

bool run(int pane, int index, const std::vector<std::wstring>& paths, const std::vector<bool>& folders,
         const std::wstring& folder)
{
    if (!valid(index))
        return false;
    const Command& c = g_commands[(size_t)index];
    if (c.program.empty())
        return false;
    // Said in the window's status bar: a command that did nothing said nothing.
    const std::string label = c.name.empty() ? c.program : c.name;
    if (!c.bin && bin::in_bin(folder)) {
        bridge::note(pane, "\"" + label + "\" is not on in the Recycle Bin (Settings, Commands)", 5000);
        return false;
    }
    // Nothing selected in a place the shell shows (This PC, Network, the
    // Recycle Bin): the folder shown is no path a program can open -- it got
    // "::{20D04FE0-...}" as its {items}.
    if (paths.empty() && (folder.compare(0, 2, L"::") == 0 || folder.compare(0, 6, L"shell:") == 0)) {
        bridge::note(pane, "\"" + label + "\" needs items selected here: this place is not a folder on a disk", 5000);
        return false;
    }
    std::string why;
    if (!takes(c, paths, folders, why)) {
        bridge::note(pane, "\"" + label + "\" " + why, 5000);
        return false;
    }
    // Many items: asked first, unless the settings say not to.
    if (cfg::b("ops.commandWarn") && (int)paths.size() > cfg::i("ops.commandWarnCount")) {
        Pending& w = g_pending[pane];
        w.index    = index;
        w.command  = c;
        w.pane     = pane;
        w.paths    = paths;
        w.folders  = folders;
        w.folder   = folder;
        ui::Cmd::set_askText(c.each ? "Start \"" + label + "\" " + std::to_string(paths.size()) + " times, once for each selected item?"
                                    : "Start \"" + label + "\" with " + std::to_string(paths.size()) + " selected items?");
        ui::Cmd::set_askPane(pane);
        ui::Cmd::set_askSerial(ui::Cmd::askSerial() + 1);
        return true;
    }
    start(pane, c, paths, folder);
    return true;
}

std::string help_text()
{
    return "Parameters: {items} every selected path, {item} one, {folder} the folder shown, {name} {stem} {ext} "
           "the item's name, its name without the extension, the extension. Empty means {items}. "
           "Paths with spaces are quoted.";
}

std::string items_word() { return "{items}"; }

void flush()
{
    if (!g_unsaved)
        return;
    g_save.cancel();
    write();
}

void run_pending(int pane)
{
    const auto it = g_pending.find(pane);
    if (it == g_pending.end())
        return;
    const Pending w = std::move(it->second);
    g_pending.erase(it);
    if (w.index >= 0 && !w.command.program.empty())
        start(w.pane, w.command, w.paths, w.folder);
}

void drop_pending(int pane) { g_pending.erase(pane); }

} // namespace commands
} // namespace fx

"""Review round 6, part b: what only the menus could do becomes an action (a key on the Keys
page, a line in "Find an action"), and a setting's hint names an action's keys as they are now."""
from subst import sub

# ---- src/keys.cpp: the new actions, and their names in this system's words ----------------
sub('src/keys.cpp', [
    ("""    { "newWindow",     "New window",                         "Ctrl+N",       "" },
""",
     """    { "newWindow",     "New window",                         "Ctrl+N",       "" },
    { "openNewWindow", "Open the selected folder in a new window", "",        "" },
"""),
    ("""    { "deleteForever", "Delete for good",                    "Shift+Delete", "" },
""",
     """    { "deleteForever", "Delete for good",                    "Shift+Delete", "" },
    // In the bin (none where the system keeps no deleted items: offered()).
    { "restore",       "Restore the selected items from the {bin}", "",       "" },
    { "restoreWhole",  "Restore the whole deleted folder",   "",             "" },
    { "emptyBin",      "Empty the {bin}",                    "",             "" },
"""),
    ("""    { "compress",      "Compress to zip",                    "",             "" },
""",
     """    { "compress",      "Compress to zip",                    "",             "" },
    { "extractHere",   "Extract the selected zip here",      "",             "" },
    { "extractTo",     "Extract the selected zip to a folder of its name", "", "" },
    { "extractAsk",    "Extract the selected zip to...",     "",             "" },
    { "hashes",        "Hashes of the selected file",        "",             "" },
    { "computeHashes", "Compute hashes (Hash column)",       "",             "" },
"""),
    ("""    { "showOps",       "Show file operations",               "",             "" },
};
""",
     """    { "showOps",       "Show file operations",               "",             "" },
    { "sizeStorage",   "Calculate folder sizes on this storage", "",          "" },
};
// (The last ten of those without a key were the menus' alone until review
// round 6: "every action can be rebound" did not hold for them, and "Find an
// action" did not find them. A name with "{bin}" is said in this system's word.)
"""),
    ("""        r.label       = kDefs[i].label;
""",
     """        r.label       = os::worded(kDefs[i].label);
"""),
    ("""        out.push_back({ kDefs[i].id, kDefs[i].label,
""",
     """        out.push_back({ kDefs[i].id, os::worded(kDefs[i].label),
"""),
    ("""    return i < 0 ? std::string() : kDefs[i].label;
""",
     """    return i < 0 ? std::string() : os::worded(kDefs[i].label);
"""),
    ("""    ui::KeyMap::set_serial(ui::KeyMap::serial() + 1);
    if (save) {
""",
     """    ui::KeyMap::set_serial(ui::KeyMap::serial() + 1);
    cfg::keys_changed();   // the settings' hints that name an action's keys
    if (save) {
"""),
])

# ---- src/config.*: "{keys:find}" in a hint -------------------------------------------------
sub('src/config.h', [
    ("""bool was_read();
""",
     """bool was_read();

// The keys changed (src/keys.cpp): the hints that name an action's keys
// ("{keys:find}") are written again.
void keys_changed();
"""),
])
sub('src/config.cpp', [
    ('as F2 does. A double click', 'as {keys:rename} does. A double click'),
    ('Ctrl+= and Ctrl+- change a folder\'s own.', '{keys:thumbBigger} and {keys:thumbSmaller} change a folder\'s own.'),
    ('The palette (Ctrl+P) finds them too.', 'The palette ({keys:palette}) finds them too.'),
    ('Off: Ctrl+F or F3 only.', 'Off: {keys:find} only.'),
    ('deleted without the {bin} (Shift+Delete).', 'deleted without the {bin} ({keys:deleteForever}).'),
    ('as Shift+Delete always does', 'as {keys:deleteForever} always does'),
    ("""ui::SettingRow row_of(const Def& d, bool with_category)
{
""",
     """// A hint as it is read: this system's words (os::worded), and for
// "{keys:find}" the keys that action has now, as the Keys page shows them
// ("Ctrl+F or F3"; a Mac's signs). The hints named the default keys as
// letters: wrong once a key was changed, and never a Mac's.
std::string hint_of(const Def& d)
{
    std::string text = os::worded(d.hint);
    const char  mark[] = "{keys:";
    for (size_t at = 0; (at = text.find(mark, at)) != std::string::npos;) {
        const size_t end = text.find('}', at);
        if (end == std::string::npos)
            break;
        const std::string id = text.substr(at + sizeof mark - 1, end - at - (sizeof mark - 1));
        std::string       said;
        for (const std::string& k : keys::of(id))
            said += (said.empty() ? "" : " or ") + keys::shown(k);
        if (said.empty())
            said = "the key given to \\"" + keys::label_of(id) + "\\" on the Keys page";
        text.replace(at, end - at + 1, said);
        at += said.size();
    }
    return text;
}

ui::SettingRow row_of(const Def& d, bool with_category)
{
"""),
    ("""    r.hint  = with_category ? std::string(d.category) + "  -  " + os::worded(d.hint) : os::worded(d.hint);
""",
     """    r.hint  = with_category ? std::string(d.category) + "  -  " + hint_of(d) : hint_of(d);
"""),
    ("""holds(os::worded(d.label).c_str(), needle) || holds(os::worded(d.hint).c_str(), needle) || holds(d.category, needle))""",
     """holds(os::worded(d.label).c_str(), needle) || holds(hint_of(d).c_str(), needle) || holds(d.category, needle))"""),
    ("""bool was_read() { return g_read_once; }
""",
     """bool was_read() { return g_read_once; }

void keys_changed()
{
    if (!g_ints.empty())   // (before load(): nothing to show yet)
        refresh_rows();
}
"""),
])

# ---- ui/browser.dil: what each does, its Shortcut, and the bar editor's tip ----------------
sub('ui/browser.dil', [
    ("""        } else if id == "contextMenu" {
            win.keyMenu()
        }
    }
""",
     """        } else if id == "contextMenu" {
            win.keyMenu()
        } else if id == "openNewWindow" {
            // What only the menus did (on the row they were opened on), by a
            // key or the palette: on the selection, and said when it is not
            // what the action takes -- nothing happened, without a word.
            let rows = win.selection()
            if rows.length == 1 && Fx.rowIsFolder(win.pane, rows[0]) {
                Fx.openInNewWindow(win.pane, rows[0])
            } else {
                Fx.sayNote(win.pane, dTr("Open in new window: select one folder first"))
            }
        } else if id == "extractHere" || id == "extractTo" || id == "extractAsk" {
            let rows = win.selection()
            if rows.length == 1 && Fx.rowIsZip(win.pane, rows[0]) && !win.st.inBin && !win.st.onDevice {
                Fx.extract(win.pane, rows[0], id == "extractHere" ? 0 : id == "extractTo" ? 1 : 2)
            } else {
                Fx.sayNote(win.pane, dTr("Extract: select one zip file in a disk's folder first"))
            }
        } else if id == "hashes" {
            let rows = win.selection()
            if rows.length == 1 && !Fx.rowIsFolder(win.pane, rows[0]) && !win.st.inBin && !win.st.onDevice {
                Fx.hashes(win.pane, [rows[0]])
            } else {
                Fx.sayNote(win.pane, dTr("Hashes: select one file in a disk's folder first"))
            }
        } else if id == "computeHashes" {
            let rows = win.selection()
            if win.hashField == 0 || win.st.inBin || win.st.onDevice {
                Fx.sayNote(win.pane, dTr("Compute hashes: this folder's details view has no Hash column"))
            } else if rows.length > 0 {
                Fx.computeHashes(win.pane, rows)
            }
        } else if id == "restore" {
            let rows = win.selection()
            if !win.st.inBin {
                Fx.sayNote(win.pane, dTr("Restore is for deleted items: open the %1 first").arg(Words.bin))
            } else if rows.length > 0 {
                Fx.restore(win.pane, rows)
            }
        } else if id == "restoreWhole" {
            if win.st.inBin && !win.st.binTop {
                Fx.restoreWhole(win.pane)
            } else {
                Fx.sayNote(win.pane, dTr("Restore whole folder is for a deleted folder opened from the %1").arg(Words.bin))
            }
        } else if id == "emptyBin" {
            if win.st.binTop {
                win.askEmptyBin()
            } else {
                Fx.sayNote(win.pane, dTr("Empty the %1: open the %1 first").arg(Words.bin))
            }
        } else if id == "sizeStorage" {
            if win.st.onStorage {
                Fx.sizeStorage(win.pane)
            } else {
                Fx.sayNote(win.pane, dTr("Folder sizes of a storage: open a phone's or camera's storage first"))
            }
        }
    }
"""),
    ("""    Shortcut { sequences: KeyMap.of("showOps", KeyMap.serial); enabled: !win.typing || !KeyMap.editsText("showOps", KeyMap.serial); onActivated: { win.runAction("showOps") } }
""",
     """    Shortcut { sequences: KeyMap.of("showOps", KeyMap.serial); enabled: !win.typing || !KeyMap.editsText("showOps", KeyMap.serial); onActivated: { win.runAction("showOps") } }
    // What only the menus did until they were actions too (no keys of their own: the Keys page gives them).
    Shortcut { sequences: KeyMap.of("openNewWindow", KeyMap.serial); enabled: !win.typing; onActivated: { win.runAction("openNewWindow") } }
    Shortcut { sequences: KeyMap.of("extractHere", KeyMap.serial); enabled: !win.typing; onActivated: { win.runAction("extractHere") } }
    Shortcut { sequences: KeyMap.of("extractTo", KeyMap.serial); enabled: !win.typing; onActivated: { win.runAction("extractTo") } }
    Shortcut { sequences: KeyMap.of("extractAsk", KeyMap.serial); enabled: !win.typing; onActivated: { win.runAction("extractAsk") } }
    Shortcut { sequences: KeyMap.of("hashes", KeyMap.serial); enabled: !win.typing; onActivated: { win.runAction("hashes") } }
    Shortcut { sequences: KeyMap.of("computeHashes", KeyMap.serial); enabled: !win.typing; onActivated: { win.runAction("computeHashes") } }
    Shortcut { sequences: KeyMap.of("restore", KeyMap.serial); enabled: !win.typing; onActivated: { win.runAction("restore") } }
    Shortcut { sequences: KeyMap.of("restoreWhole", KeyMap.serial); enabled: !win.typing; onActivated: { win.runAction("restoreWhole") } }
    Shortcut { sequences: KeyMap.of("emptyBin", KeyMap.serial); enabled: !win.typing; onActivated: { win.runAction("emptyBin") } }
    Shortcut { sequences: KeyMap.of("sizeStorage", KeyMap.serial); enabled: !win.typing; onActivated: { win.runAction("sizeStorage") } }
"""),
    ("""            tip: dTr("Save or discard the bar's changes (Ctrl+S saves, Escape discards)")
""",
     """            // (The key as this system writes it: a Mac's signs, KeyMap.shown.)
            tip: dTr("Save or discard the bar's changes (%1 saves, Escape discards)").arg(KeyMap.shown("Ctrl+S"))
"""),
])

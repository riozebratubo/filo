// The two context menus' arrangement: the items menu (opened on a row of the
// list) and the folder menu (opened on its empty space). The user edits both
// on the settings window's Menus page -- adds, removes and reorders entries --
// and each has its own Reset to default.
//
// An entry is named by a key: one of Filo's actions (the Keys page's, keys.cpp,
// plus those only a menu has: "open", "extractHere", "moreOptions"...), "sep"
// (a separator; any number of them), "sortBy" and "moreCmds" (the two fixed
// submenus), or "cmd:<id>" for one of the user's commands (commands.cpp's
// hidden id). An entry keeps the rule of where it shows: Restore only in the
// Recycle Bin, Extract only on one zip, and so on; a separator shows only
// between two entries that do.
//
// What is saved (settings.json, menu.items / menu.folder) is the order, with
// commas between; empty is the default menu (which has the first six commands
// switched on for the menu at the commands' place, the others in its "More
// commands"). A command's "Show it in the
// context menu" switch puts it into the items menu (switched on) and takes it
// out of both (off); "More commands" lists those switched on that the menu
// does not place itself.
//
// A window's menus are written once in browser.dil -- a Repeater of entries, one
// of separators, and the two submenus -- and their rows are put in the saved
// order natively (dil::BoxLayout::order_fn on the Menu's column), as the top
// bar's buttons are (barorder.h): nothing is built again when a menu opens.
#pragma once

#include "globals.dil.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_model.h"

#include <string>
#include <vector>

namespace fx {
namespace menus {

enum Which
{
    Items  = 0,
    Folder = 1,
};

// What a window says about itself as a menu opens (MenuPlan, plan()).
enum Ctx
{
    CBin       = 1 << 0,    // in the Recycle Bin
    CBinTop    = 1 << 1,    // its top (not inside a deleted folder)
    CDevice    = 1 << 2,    // on a phone or camera
    CStorage   = 1 << 3,    // a phone's storage itself
    CFolderRow = 1 << 4,    // the items menu: opened on a folder
    CZipOne    = 1 << 5,    // the items menu: one zip selected
    CMany      = 1 << 6,    // more than one item selected
    CCanMake   = 1 << 7,    // the folder can be changed
    CCanRename = 1 << 8,
    CCanPaste  = 1 << 9,
    CUndo      = 1 << 10,
    CRedo      = 1 << 11,
    CBinFilled = 1 << 12,   // the Recycle Bin holds something
    CPinned    = 1 << 13,   // the folder the menu is about is pinned
    CHashCol   = 1 << 14,   // the folder shows the Hash column
    CMarkable  = 1 << 15,   // items can be marked here (src/marks.h)
    CMarkedAll = 1 << 16,   // the items menu: every item it is about is marked (Unmark)
    CHasMarks  = 1 << 17,   // the folder has marked items
    COpenWith  = 1 << 18,   // the items menu: the desktop names programs for the item it was opened on
};

// ---- the order ---------------------------------------------------------------

// The default menu, with "cmd:<id>" for the first six of `cmd_ids` (the commands
// switched on for the menu) at the commands' place; its "More commands" lists the rest.
std::vector<std::string> defaults(int which, const std::vector<std::string>& cmd_ids);
// What a window shows: the saved order (empty: the default), with unknown
// keys, doubled entries and commands not in `cmd_ids` left out.
std::vector<std::string> order(int which, const std::string& saved, const std::vector<std::string>& cmd_ids);
// The entries a menu's Repeater makes rows for: the order without separators
// and submenus. And how many separators it has.
std::vector<std::string> entries(const std::vector<std::string>& keys);
int                      seps(const std::vector<std::string>& keys);

// What a menu shows as it opens, from what the window says (Ctx bits and the
// texts that depend on it). `cmd_*` are Cmd.menuIds / menuNames / menuIndex /
// menuBin: every command switched on for the menu.
ui::MenuPlan plan(int which, const std::vector<std::string>& keys, int ctx, int view, const std::string& zip_base,
                  const std::string& zip_stem, const std::string& undo_text, const std::string& redo_text,
                  const std::vector<std::string>& cmd_ids, const std::vector<std::string>& cmd_names,
                  const std::vector<int>& cmd_index, const std::vector<bool>& cmd_bin);

// ---- the settings page --------------------------------------------------------

// The Menus page's list: the menu shown (`show`), an entry a row.
dil::Model<ui::MenuRow>* rows();
void show(int which);
// Edits, saved at once (an order equal to the default is saved as nothing).
void move(int which, int from, int to);
void remove(int which, int at);
// `key` put right after `at` (-1 or past the end: at the end). Returns where it went.
int  insert(int which, int at, const std::string& key);
void reset(int which);
// What could be added: every key the menu does not have (a separator always),
// and what the Add menu calls each. `kind`: 0 an action or submenu, 1 a command.
std::vector<std::string> addable(int which, int kind);
std::vector<std::string> addable_labels(int which, int kind);

// A command's switch turned on: put into the items menu, after its last
// command (or at the commands' place); turned off or removed: out of both.
void command_on(const std::string& id);
// Once (setting menu.hashKeys): a saved items menu made before the hash
// entries were gets them, each where the default menu has it. After that the
// Menus page owns them like any other entry.
void migrate();
void command_off(const std::string& id);
// The commands or the saved orders changed: the page's rows made again.
void refresh();

// ---- a window's menus ----------------------------------------------------------

// The Menu's column, and the rows of its two submenus ("sortBy", "moreCmds").
void attach(int pane, int which, dil::BoxLayout* column, dil::Item* sort_row, dil::Item* more_row,
            dil::Item* hash_row, dil::Item* open_row = nullptr);
void forget(int pane);
void apply(int pane, int which, const std::vector<std::string>& keys);
// A Repeater's copy made or gone: `kind` 0 an entry's row, 1 a separator.
void item_added(int pane, int which, int kind, int index, dil::Item* it);
void item_removed(int pane, int which, int kind, int index);

} // namespace menus
} // namespace fx

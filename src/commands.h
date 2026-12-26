// The user's own commands: a program started with the selected items in its
// parameters, by a hotkey (and, when the command says so, from the context
// menu or the top bar). Kept in commands.json beside settings.json and edited
// on the settings window's Commands page.
//
// Parameters take placeholders -- {items} every selected path, {item} the
// first (or the one, when the program is started once for each), {folder} the
// folder shown, {name} {stem} {ext} the item's name, its name without the
// extension, the extension -- and a path with a space in it is quoted. Empty
// parameters are {items}; with nothing selected the folder shown stands for
// the selection.
#pragma once

#include "src/os.h"

#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include <string>
#include <utility>
#include <vector>

namespace fx {
namespace commands {

void load();

// The settings page's list, and what it does to a command. A command is
// written whole, from its editor: `index` -1 makes a new one. `key` and
// `modifiers` are modifier codes (0: no hotkey). Returns where it is.
dil::Model<ui::CommandRow>* rows();
int  save(int index, const std::string& name, const std::string& program, const std::string& start,
          const std::string& parameters, const std::string& extensions, int key, int modifiers, bool each, bool menu,
          bool toolbar, bool over, int applies, bool in_bin);
void remove(int index);
void duplicate(int index);     // a copy after it, without the hotkey
// For the editor: a key as text ("Ctrl+Alt+E"; "" for a modifier alone),
// whether Filo uses it itself, and what stands in its way for command `index`.
std::string hotkey_text(int key, int modifiers);
bool        is_own_key(int key, int modifiers);
std::string hotkey_clash(int index, int key, int modifiers, bool over);
bool        is_plain_key(int key, int modifiers);   // types a character, no Ctrl/Alt: never a hotkey
// The system's pickers: `what` 0 the program (a file), 1 a folder, 2 a font
// (Windows' font dialog; the family picked comes back as "Another font"
// names it, its .ttf without the extension). `current` is where the picker
// opens. `asker`: said back as Cmd.browsedFor, `what` as Cmd.browsedWhat.
void browse(int asker, int what, const std::string& current);
// The same for a text setting: what is picked is written into setting `key`.
void browse_setting(const std::string& key, int what, const std::string& current);
void flush();                                        // a save still waiting, written now (Filo ends)

// What the window shows `paths` (and which of them are folders) as its
// selection in `folder`. True when the command ran, or asked to be confirmed.
bool run(int pane, int index, const std::vector<fx::PathStr>& paths, const std::vector<bool>& folders,
         const fx::PathStr& folder);
// The command whose hotkey this is, -1 for none.
int  by_key(int key, int modifiers);
// The run that waits for its "many files" warning to be answered in window
// `pane` (each window asks for its own): started, or let go.
void run_pending(int pane);
void drop_pending(int pane);

// For the Keys page (src/keys.h): the command whose hotkey this is ("" for
// none), whether one took it over from Filo ("Use it anyway"), and the rows
// read again (Filo's keys changed under them).
std::string name_with(int key, int mods);
bool        takes_over(int key, int mods);
void        refresh();
// Every command's name by its index ("" for one with no program), for the palette.
std::vector<std::string> names();
// The commands switched on for the context menus, in the list's order: each
// one's id and what it is called (src/menuorder.h).
std::vector<std::pair<std::string, std::string>> menu_commands();

// What the settings page says about the placeholders, and the one empty parameters stand for.
std::string help_text();
std::string items_word();

} // namespace commands
} // namespace fx

// Filo's own actions and their keys (round 2): every
// built-in action has a main and an alternative key, the user can change both
// on the settings window's Keys page, and keys.json (beside settings.json)
// keeps what differs from the defaults. The windows' Shortcuts read their keys
// with KeyMap.of("<action>") (a bound `sequences`, DIL's); the palette lists the
// same actions (ui/palette.dil). A key one of the user's commands took over
// ("Use it anyway", src/commands.h) is left out of the action that had it.
#pragma once

#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include <string>
#include <vector>

namespace fx {
namespace keys {

void load();

// The keys of an action, as Shortcut sequences ("Ctrl+C"); none for an
// unknown one. Commands that took a key over have it instead.
std::vector<std::string> of(const std::string& action);

// Whether one of the action's keys is one a text box uses itself (Backspace,
// Delete, Ctrl+C, Shift+Left...): the windows' Shortcuts that otherwise work
// while something is typed stand aside then, so the key reaches the box.
bool edits_text(const std::string& action);

// Every action, in the palette's order: its id, what it is called, and its
// keys as one text ("Ctrl+C", "Ctrl+L, Alt+D" -- main, then alternative).
struct Action
{
    std::string id, label, keys;
};
std::vector<Action> actions();
std::string         label_of(const std::string& action);

// Whether an action is offered on this system: one that only makes sense with
// something the system has (src/os.h Caps: its own Properties window, its
// menu, a bin, phones) is left out without it -- of the Keys page, the
// palette, the menus and what the Menus page can add -- and has no key. Asked
// of every action's id, a menu's own ("moreOptions", "restore"...) too; true
// for one that needs nothing. What keys.json says of one not offered is kept.
bool offered(const std::string& action);

// Whether a key is one of Filo's own: an action's, or one of the fixed keys of
// the list (arrows, Enter, Home...). `key`/`mods` are key codes.
bool is_own(int key, int mods);
// The action that has a key ("" for none), leaving out `except`.
std::string action_with(int key, int mods, const std::string& except = std::string());

// The Keys page.
dil::Model<ui::KeyRow>* rows();
// `slot` 0 the main key, 1 the alternative. Setting a key another action has
// takes it from that one (the page asks first: clash_text()).
void        set(const std::string& action, int slot, int key, int mods);
void        clear(const std::string& action, int slot);
void        reset(const std::string& action);
void        reset_all();
std::string clash_text(const std::string& action, int slot, int key, int mods);
std::string key_text(int key, int mods);
// A key's text, or an action's keys ("Ctrl+L, Alt+D"), as this system writes
// them where they are only read: the same but on a Mac (src/keys_os.h shown()).
// Never what is saved, parsed or given to a Shortcut.
std::string shown(const std::string& keys);

// Something the keys depend on changed (a command took a key or gave it back):
// the Shortcuts read them again.
void changed();

// A key no action can be given: one that moves through the list, or one that
// types a character without Ctrl or Alt (it belongs to type-to-filter).
bool refused(int key, int mods);

// A save still waiting (half a second after a change), written now: Filo ends.
void flush();

} // namespace keys
} // namespace fx

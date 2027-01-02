// The top bar's order as plain work on lists of keys (src/barorder.h says what
// a key is): the default bar, a saved order brought up to the pieces there are
// now, and the edits of one. Nothing of the app here -- no setting read, no
// window: tests/barkeys_test.cpp.
#pragma once

#include <string>
#include <vector>

namespace fx {
namespace bar {

// The fixed buttons, in the order browser.dil registers them (attach) and the
// order BarPlan.pv lists them in.
enum Slot
{
    STree, SBack, SForward, SUp, SPath, SPin, SSearch, SView, SSort, SRefresh,
    SNewFolder, SNewFile, SRename, SDelete, SCut, SCopy, SPaste,
    SRestore, SRestoreWhole, SDeleteForever, SEmptyBin,
    SCount
};

// ---- keys --------------------------------------------------------------------

bool is_div(const std::string& k);   // a divider
bool is_cmd(const std::string& k);   // "cmd:<id>"
// The Slot of a built-in piece's own button, -1 for a key that is none.
int  slot_of(const std::string& k);
bool builtin(const std::string& k);
// A saved list taken apart (commas between, blanks aside) and put together.
std::vector<std::string> split(const std::string& text);
std::string              join(const std::vector<std::string>& v);
int                      index_of(const std::vector<std::string>& v, const std::string& k);

// ---- the order ---------------------------------------------------------------

// The default bar: today's, with a "cmd:<id>" for each command at its end.
std::vector<std::string> defaults(const std::vector<std::string>& cmd_ids);
// What is saved, made the order to show: unknown keys and commands no longer
// on the toolbar dropped, new pieces put in. Empty saved: the default.
std::vector<std::string> merge(const std::string& order, const std::string& known,
                               const std::vector<std::string>& cmd_ids);
// Every piece an order saved now is made against (bar.known): the built-in
// ones and the toolbar's commands.
std::vector<std::string> known_of(const std::vector<std::string>& cmd_ids);

// Edits of an order (the window's copy while it is edited).
std::vector<std::string> moved(const std::vector<std::string>& keys, int from, int to);
std::vector<std::string> removed(const std::vector<std::string>& keys, int at);
// `key` put right after `at` (-1 or past the end: at the end).
std::vector<std::string> inserted(const std::vector<std::string>& keys, int at, const std::string& key);
// The pieces that could be put back: every built-in one and command not in `keys`
// (path and search are never deleted), in the default order.
std::vector<std::string> deleted(const std::vector<std::string>& keys, const std::vector<std::string>& cmd_ids);
// Whether the user may delete it.
bool deletable(const std::string& key);
// How many dividers the order has; a "cmd:<id>" key's index in `cmd_ids` (-1: none).
int divs(const std::vector<std::string>& keys);
int cmd_index(const std::string& key, const std::vector<std::string>& cmd_ids);

} // namespace bar
} // namespace fx

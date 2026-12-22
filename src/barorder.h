// The top bar's arrangement: which pieces it has, in which order, and how a
// window lays them out.
//
// A piece is named by a key: a built-in button ("tree", "back", ... "paste"),
// "path" (the crumbs), "search" (the slot the search bar lies over when it is
// on top), "div" (a divider; any number of them), or "cmd:<id>" for each of
// the user's commands that is on the toolbar (commands.cpp's hidden id). The
// ⋯ and ☰ buttons are not pieces: they stay at the right-hand end.
//
// "delete" stands for the Recycle Bin's buttons too: inside the bin, Restore,
// Restore whole folder / Empty Recycle Bin and Delete permanently show where
// Delete is (and new / rename / cut / copy / paste are not offered there).
//
// What is saved (settings.json, bar.order / bar.known) is the order, and every
// piece that order was made against. A piece in `known` but not in the order
// was deleted by the user; one in neither is new (a later Filo's button, a
// command switched onto the toolbar) and goes after its neighbour.
//
// A window's bar is a HorizontalLayout whose children are put in that order
// natively (dil::BoxLayout::order_fn): nothing is built again when the order
// changes, the buttons stay as they are written in browser.dil.
#pragma once

#include "globals.dil.h"

#include "dil/runtime/dil.h"

#include <string>
#include <utility>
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

// ---- the order ---------------------------------------------------------------

// The default bar: today's, with a "cmd:<id>" for each command at its end.
std::vector<std::string> defaults(const std::vector<std::string>& cmd_ids);
// What is saved, made the order to show: unknown keys and commands no longer
// on the toolbar dropped, new pieces put in. Empty saved: the default.
std::vector<std::string> merge(const std::string& order, const std::string& known,
                               const std::vector<std::string>& cmd_ids);
// Saved as the order (bar.order), with everything it was made against (bar.known).
void save(const std::vector<std::string>& keys, const std::vector<std::string>& cmd_ids);
// The saved arrangement dropped: every window shows the default bar (Settings,
// "Reset every setting" when the toolbar is to go back too).
void reset_saved();
// `key` taken out of what the saved order knows (bar.known): next time it is
// read as a new piece and put in, not as one the user deleted. A command
// switched onto the toolbar again.
void forget_known(const std::string& key);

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

// ---- what a window shows -------------------------------------------------------

// Which pieces are shown and which go into ⋯ for a window `ww` dp wide: the
// rightmost first, the path and the search slot never; a divider only between
// two pieces shown. Editing: everything offered is shown, ⋯ is not.
ui::BarPlan plan(const std::vector<std::string>& keys, const std::vector<std::string>& cmd_ids,
                 const std::vector<bool>& cmd_bin, double ww, bool in_bin, bool bin_top, bool on_device,
                 bool editing, double search_w, bool search_on_top);

// ---- a window's bar ------------------------------------------------------------

// The bar's layout and its fixed children (Slot order), then ⋯ and ☰, which
// stay last. Puts the hook on the layout.
void attach(int pane, dil::BoxLayout* bar, const std::vector<dil::Item*>& slots, dil::Item* more, dil::Item* menu);
void forget(int pane);   // the window is gone
// The order the window lays out, and the commands the bar has (Cmd.barIds).
void apply(int pane, const std::vector<std::string>& keys, const std::vector<std::string>& cmd_ids);
// A divider (kind 0) or a command's button (kind 1), made or gone, at `index`
// of its Repeater (as items are added and removed: those after it move along).
void item_added(int pane, int kind, int index, dil::Item* it);
void item_removed(int pane, int kind, int index);

// In px of the window: the piece of the order under x (-1: none), the room
// it takes (x, w), and where `drag` would go put down at x.
int  piece_at(int pane, float x);
bool piece_span(int pane, int at, float& x, float& w);
int  drop_index(int pane, float x, int drag);
// The piece being dragged is drawn faint; -1: none.
void set_dragged(int pane, int at);

} // namespace bar
} // namespace fx

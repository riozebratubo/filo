// Where Filo's windows go, and what is kept from one run to the next
// (session.json, beside settings.json): the place of each numbered window,
// the places windows were closed at, the windows of the last session, the
// folder shown last. Places are in dp on the desktop, as a Window's x, y,
// width and height are.
#pragma once

#include "src/os.h"

#include <string>
#include <utility>
#include <vector>

namespace fx {
namespace session {

struct Geo
{
    int  x = 0, y = 0, w = 0, h = 0;
    bool placed    = false;   // x and y mean something; else the system centres it
    bool maximized = false;
    bool tree      = true;    // the tree is shown
    int  tree_w    = 0;       // its width; 0: the default
    int  col[3]    = { 0, 0, 0 };   // the Modified, Type and Size columns' widths; 0: the default
    // The tree's opened rows when the window closed, each "<section>	<path>"
    // (tree::open_rows); opened again when "tree.keepOpen" is on.
    std::vector<std::string> tree_open;
};

// The view a folder was last given: 0 details, 1 list, 2 icons, and the
// thumbnails' side. False when it was never given one.
bool view_of(const fx::PathStr& folder, int& mode, int& size);
void set_view(const fx::PathStr& folder, int mode, int size);

// The columns a folder's details view was last given, after the name: for each,
// in their order, the field (listing.h SortKey) and its width in dp. False when
// it was never given any.
bool columns_of(const fx::PathStr& folder, std::vector<int>& field_width_pairs);
void set_columns(const fx::PathStr& folder, const std::vector<int>& field_width_pairs);

// What a folder was last sorted by (a SortKey of listing.h) and which way.
// False when it was never sorted by hand.
bool sort_of(const fx::PathStr& folder, int& key, bool& descending);
void set_sort(const fx::PathStr& folder, int key, bool descending);

// The folder goes back to having no columns and no sort of its own.
void forget_layout(const fx::PathStr& folder);

// The folders of the tree's Pinned section, in its order. Until the user pins
// or unpins one they are the usual six (Desktop, Documents, Downloads...).
std::vector<fx::PathStr>  pins();
bool                      is_pinned(const fx::PathStr& folder);
void                      toggle_pin(const fx::PathStr& folder);
// A pin moved to another place in the list; a folder pinned at `at` (-1: last).
void                      move_pin(int from, int to);
void                      pin_at(const fx::PathStr& folder, int at);

// The folders gone to, newest first (at most 50 kept). add_recent: false when
// nothing changed (it was the newest already).
std::vector<fx::PathStr>  recents();
bool                      add_recent(const fx::PathStr& folder);
void                      forget_recent(const fx::PathStr& folder);

// Folders renamed or moved (each from -> to, as full paths): the pins, the
// Recent list, the last folders and every folder's own view, columns and sort
// that are those folders or under them follow them there. `pins` / `recent`:
// whether those lists changed (the tree shows them).
void paths_moved(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& pairs, bool& pins, bool& recent);

void load();

// `fn` is called on the frame thread a moment after anything kept here
// changed (as it is saved): for what follows the pins or the Recent list
// outside Filo's windows.
void on_changed(void (*fn)());

// The lowest number no open window has; it is that window's until release().
int take_slot();

// Where the window of `slot` opens, by the settings ("win.placement" and the
// rest). `active` is the window in front, null when there is none.
Geo place(int slot, const Geo* active);

// The zoom changed ("ui.zoomStep"): a dp is another number of pixels, and a window
// keeps its pixels. Every kept place times `k` (the old zoom over the new), so
// each is where it was on screen; zoom_geo() is one place's. The tree's and
// the columns' widths stay as they are: they grow with what they hold.
void zoom_geo(Geo& g, double k);
void zoomed(double k);

// The window moved, was sized, maximised, or its tree shown or hidden.
void update(int slot, const Geo& g);

// The window closed, showing `folder`. `front`: the number of the window
// used last as this one closes (-1: not known) -- kept from the first of the
// closes that end Filo, while every window is still up.
void release(int slot, const Geo& g, const fx::PathStr& folder, int front = -1);

// The last window closed: everything is written now.
void end();

// The folders of the windows that were closed together when Filo last ended,
// and which of them was the one used last (-1: not known).
std::vector<fx::PathStr> last_windows();
int                      last_front();

fx::PathStr  last_folder();
void         set_last_folder(const fx::PathStr& folder);

// The folder the window of `slot` showed last (kept as it goes, so a crash
// leaves it too); "" when that number never showed one.
fx::PathStr  slot_folder(int slot);
void         set_slot_folder(int slot, const fx::PathStr& folder);

} // namespace session
} // namespace fx

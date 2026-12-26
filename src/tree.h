// The tree at a window's left: sections (Pinned, This PC), and under them
// folders that open to their subfolders. Kept flat -- one row for each line
// shown -- so the list that draws it is a plain list, and a folder's
// subfolders are read (on a worker) only when it is opened. One tree a pane.
#pragma once

#include "src/os.h"

#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include <string>
#include <vector>

namespace fx {
namespace tree {

void create(int pane);
void destroy(int pane);
// The settings of the tree changed: every tree is made again.
void rebuild_all();
// The drives and how full they are, for the Storage section (the tree's last).
void set_storage(const std::vector<ui::DriveRow>& drives);

dil::Model<ui::TreeRow>* rows(int pane);

// The row of the pane's folder, -1 while the tree does not show it.
int current_row(int pane);

// The arrow of a row: opens or closes it.
void toggle(int pane, int row);
// Whether a row has folders under it and is closed.
bool can_open(int pane, int row);
// The path a row stands for; empty for a section's heading.
std::string path_of(int pane, int row);

// A drive came or went: every tree's This PC section follows.
void drives_changed();
// The opened folders whose watch ended are watched again (a drive that was
// asked to go, and let go of, stayed after all: an Eject that failed).
void watch_again();
// A phone or camera came, went, or its storages changed (src/mtp.h): every
// tree's Devices section follows.
void devices_changed();
// What a device folder holds changed: trees that have it open read it again.
void folder_changed(const fx::PathStr& folder);
// F5 in the pane's window: its tree's opened folders are read again.
void refresh(int pane);

// The Pinned or Recent section changed: only its rows are made again, in every
// tree (what is open elsewhere stays open).
void pins_changed();
void recent_changed();
// A pinned row's place among the pins, -1 for any other row.
int  pin_of(int pane, int row);
// A pin dragged from `from_row` with the pointer over `over_row`: the place
// among the pins it goes to, -1 for where it is. Counted in pins, not rows --
// a pin's open subfolders are part of its place. `line_row`, `below`: where
// the line that shows it is drawn (above that row, or under it).
int  pin_drop(int pane, int from_row, int over_row, int& line_row, bool& below);
// Whether a row is the heading of the section called `title` ("Pinned").
bool is_heading(int pane, int row, const std::string& title);
// The pane went to `path`: the tree opens down to it and marks it.
void reveal(int pane, const fx::PathStr& path);

// The rows open now, each "<section>\t<path>" (UTF-8), top to bottom: what a
// window place keeps when its window closes (session::Geo::tree_open).
std::vector<std::string> open_rows(int pane);
// Opens those rows again, each as its parent's subfolders arrive: the tree as
// the window place left it ("tree.keepOpen"). One gone from the disk is let go.
void restore(int pane, const std::vector<std::string>& rows);

} // namespace tree
} // namespace fx

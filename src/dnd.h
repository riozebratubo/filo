// Drag and drop the shell's way, as Explorer does it -- not DIL's
// DropArea and Drag.
//
// In: each Filo window's IDropTarget (given to DIL by
// set_drop_target_maker()) hands what is over it to the shell's own drop
// target of the folder under the pointer -- a row's folder, a tree row's, or
// the folder shown -- so copy, move and link (by the keys held, and the same-
// drive rule), the right-drag menu, dropping onto a .zip or a program, the
// Recycle Bin and conflicts are all the shell's. The drag's picture is drawn
// by the shell's drag image helper.
//
// Out: the rows dragged become the shell's data object for those items, and
// SHDoDragDrop carries them, from the main window's procedure (DIL's
// run_modal_drag()), to Filo's own windows, Explorer or any other program.
//
// Which window a point is over, and which row, is the window's to say: the
// target tells the pane where the drag is (bridge::drag_at), the window
// answers on its next frame (bridge::drag_on), and the folder it names is used
// from then on.
#pragma once

#include "src/os.h"

#include <string>
#include <vector>

namespace fx {
namespace dnd {

// Before the first window: Filo's drop targets in place of DIL's.
void install();

// Drags `paths` (items of `folder`) out: the shell's drag loop, started at the
// next turn of the main window's messages. False when it cannot start;
// `missing` then says how many of them the shell no longer finds (none is
// dragged without them).
// `has_folder`: one of them is a folder (the tree's Pinned heading takes those).
bool start_drag(const std::vector<fx::PathStr>& paths, const fx::PathStr& folder, size_t* missing = nullptr,
                bool has_folder = false);

} // namespace dnd
} // namespace fx

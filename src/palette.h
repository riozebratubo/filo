// The palette (round 2): one box at the top of a
// window. Ctrl+P finds folders -- the ones gone to last, the pinned ones, and
// with a path typed the folders in it -- and '>' typed first (or Ctrl+Shift+P)
// finds actions: Filo's own (src/keys.h, with their keys), the user's commands
// and the switches. Names that hold what is typed come first, then those that
// hold its letters in order, matched letters in bold -- the filter's matching.
#pragma once

#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include <string>

namespace fx {
namespace palette {

dil::Model<ui::PaletteRow>* rows(int pane);
void                        set_query(int pane, const std::string& text);
// Row `index` picked: a folder is gone to here (and "" returned); an action
// returns "a:<id>" for the window to do, a command "c:<index>".
std::string                 pick(int pane, int index);
// Enter in the box: pick(), unless a typed path brought no line under the keys
// (one not there) or is a file's (and the first line is under the keys) --
// then that path is gone to, and "" returned. A typed path still being listed
// (the lines are an older text's): "w:" -- the window asks again shortly --
// until its answer is in, or for 1.5 s, then the path as typed.
// "n:" when there is no line `index` and nothing pending (nothing done).
std::string                 enter(int pane, int index);
void                       forget(int pane);

} // namespace palette
} // namespace fx

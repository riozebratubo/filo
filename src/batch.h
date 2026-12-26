// Batch rename (round 2): the selected items renamed
// by a pattern, with a preview. F2 with several items selected, Ctrl+Shift+R,
// or "Batch rename..." in the row menu opens it (ui/tools.dil BatchWindow, one
// for every window).
//
// Pattern tokens, Total Commander's: [N] the name without its extension, [E]
// the extension, [C] the counter (start, step, digits beside it), [YMD] the
// modified date (20261116), [hms] its time (140205), [P] the parent folder's
// name. The name pattern and the extension pattern are applied, then find /
// replace (plain, or a regular expression in JavaScript's syntax with $1...),
// then the case. One undo step.
#pragma once

#include "src/os.h"

#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include <cstdint>
#include <string>
#include <vector>

namespace fx {
namespace batch {

// The items (full paths) to rename, from the window of `pane`; the host shows
// the batch window (Batch.openSerial).
// `modified` (FILETIME ticks) and `folders`: each item's, as the list that
// selected them has it; left out, the disk is asked about each.
void open(int pane, const std::vector<fx::PathStr>& paths, const std::vector<int64_t>& modified = {},
          const std::vector<bool>& folders = {});

dil::Model<ui::BatchRow>* rows();
// What the window says; the preview follows at once. `case_mode` 0 as it is,
// 1 lower, 2 UPPER, 3 Each Word, 4 First letter.
void set(const std::string& pattern, const std::string& ext_pattern, int start, int step, int digits,
         const std::string& find, const std::string& replace, bool regex, int case_mode);
// Renames them (one undo step). False when a name clashes, the expression is
// not valid, or nothing changes.
bool apply();
// The items found "already there" asked about again (a few at a time, on the
// window's timer): one taken away meanwhile, and the preview is made again.
void recheck();
// The first row after `after` that cannot be renamed so (wrapping round), -1 for none.
int next_clash(int after);

} // namespace batch
} // namespace fx

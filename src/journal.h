// The undo journal: what Filo did, step by step, so Ctrl+Z can take it back
// and Ctrl+Y do it again. One for every Filo
// window, for this session: the last 200 steps, fewer when they are huge (a
// million items in all). A step is undone by the opposite
// operation, run as a job (src/jobs.h): copies go to the Recycle Bin, a move
// goes back, what went to the Recycle Bin comes out of it, a rename is
// renamed back. A delete for good has no step. A new operation empties the
// redo list.
#pragma once

#include "src/os.h"

#include <cstdint>
#include <string>
#include <vector>

namespace fx {
namespace journal {

enum class What
{
    NewItem,    // made: to = the new item (folder: is_folder)
    Rename,     // from -> to
    Copy,       // each pair: source -> the copy made
    Move,       // each pair: where it was -> where it is
    Recycle,    // each pair: where it was -> (pidl: the item in the Recycle Bin)
    Compress,   // sources (from) -> the archive (to)
    Extract,    // archive (zip) into dest; made: to of each pair
    Props       // each pair: an item (from), its dates and attributes before and after
};

// An item's dates and attributes, as the properties editor changes them.
struct Meta
{
    bool     has      = false;
    uint64_t created  = 0;   // FILETIME, 100 ns since 1601
    uint64_t modified = 0;
    uint64_t accessed = 0;
    uint32_t attrs    = 0;   // FILE_ATTRIBUTE_*
    // Where os::caps().permissions: who may do what with it, and whose it is.
    uint32_t mode = 0, uid = 0, gid = 0;
};

struct Pair
{
    fx::PathStr          from;
    fx::PathStr          to;
    std::vector<uint8_t> pidl;
    Meta                 before, after;   // Props: the item's, before and after the change
};

struct Step
{
    int               id = 0;
    What              what = What::Copy;
    std::vector<Pair> pairs;
    bool              is_folder = false;
    // Extract, to do it again.
    fx::PathStr  zip, dest;
    bool         strip_top = false, staged = false;
};

// A step done: on the undo list. `redo`: it was done again by redo (the redo
// list is kept); otherwise the redo list is emptied.
void add(Step s, bool redo = false);

// Takes back the last step / does the last undone one again, from the window
// of `pane` (its status bar says what). False when there is none.
bool undo(int pane);
bool redo(int pane);

// An undo that deletes from a phone or camera (a copy, a new item, a zip
// made there: it has no Recycle Bin) is asked first, in the window of `pane`
// (bridge::ask_undo); its answer comes here. Yes: it runs; no: the step stays
// on the undo list.
void undo_answer(int pane, bool yes);

// A job that undid step `id` ended: the step goes to the redo list when it worked.
// One that worked only in part says which of the step's items it did undo
// (`done`) and which were no longer there to undo (`gone`), each by the path
// the undo acted on (a Recycle or Props step: the pair's `from`; any other:
// its `to`). The undone part goes to the redo list, the gone part is dropped,
// and the rest stays on the undo list where the step stood, for Ctrl+Z to try
// again (the whole step went back, and an item gone for good failed every
// later Ctrl+Z; or the whole step counted as undone, and what was not was lost).
// `renamed`: items an undone delete put back under another name, the one they
// had being taken by now -- each (where it was, where it is): the redo deletes
// it where it is. (By its old path it would delete the item that took its name.)
void undone(int id, bool ok, const std::vector<fx::PathStr>& done = {}, const std::vector<fx::PathStr>& gone = {},
            const std::vector<std::pair<fx::PathStr, fx::PathStr>>& renamed = {});

// "Copy of 3 items": what a step is, for "Undo ..." and the status bar.
std::string label(const Step& s);

} // namespace journal
} // namespace fx

// The Recycle Bin: what may be done there. Nothing but putting back and
// deleting for good -- no new items, renames, copies, moves, pastes or drops,
// in the bin itself or in a deleted folder opened from it.
//
// The bin's own entries are named by the shell's parsing name, which for a
// deleted item is the file behind it: "D:\$RECYCLE.BIN\<sid>\$R1ZCKM8". Beside
// each $R... is its $I... record, which holds the path it was deleted from.
// Putting an entry back and deleting it for good go through the bin's own
// items (the shell's), so the record goes with it.
#pragma once

#include "src/os.h"

#include <functional>
#include <string>
#include <vector>

namespace fx {
namespace bin {

// Whether `path` is the bin (the shell place) or anything inside a
// volume's own "$RECYCLE.BIN" folder, right under its root (a deleted folder
// opened from it). One of that name deeper down is a plain folder.
bool in_bin(const fx::PathStr& path);

// Whether `path` is the bin itself, the place its entries are listed in.
bool is_top(const fx::PathStr& path);

// Whether what is in folder `dir` has no bin to go to -- its volume has none,
// and none can be made there (read-only, not the user's to write, a share):
// a delete there is for good, and is asked first as one. Never on Windows,
// where the shell says so itself.
bool none_for(const fx::PathStr& dir);

// For a path inside a deleted folder ("X:\$RECYCLE.BIN\<sid>\$Rxxx\sub\a.txt"):
// the bin entry it belongs to ("X:\$RECYCLE.BIN\<sid>\$Rxxx"); "" for one
// that is not inside one (or is the entry itself).
fx::PathStr entry_of(const fx::PathStr& path);

// Where a bin entry ("...\$Rxxx") was deleted from, whole: "D:\work\src",
// read from its $I record; "" when the record cannot be read.
fx::PathStr original_of(const fx::PathStr& entry);

// Each on a thread of its own; `done(ok)` is called on the frame thread.
// Entries are named as the bin lists them ("...\$Rxxx").
// `wait_free`, when given: a folder a window has just left (the entry or one
// inside it), whose watch thread may still hold a handle there -- Windows will
// not move a folder while one is open. The restore waits (3 s at most) until
// nothing has it open, then runs once: it is never tried again, since a try
// that asked about a clash and was answered Skip would only ask again.
void restore(const std::vector<fx::PathStr>& entries, std::function<void(bool)> done,
             const fx::PathStr& wait_free = fx::PathStr());
void purge(const std::vector<fx::PathStr>& entries, std::function<void(bool)> done);
void empty(std::function<void(bool)> done);

// The record ("$Ixxx") of each bin item ("...\$Rxxx") that is no longer in
// the bin is deleted: an item taken out by the copy engine (an undone delete)
// leaves it behind. One whose item is still there is left alone.
void drop_orphans(const std::vector<fx::PathStr>& entries);

} // namespace bin
} // namespace fx

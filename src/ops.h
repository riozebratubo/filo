// The quick file operations -- a new item, a rename -- done by the Windows
// shell's own engine (IFileOperation) on a thread of their own, so a window
// never waits; `done` is called on the frame thread when it ended. Copy, move,
// delete and zips are jobs (src/jobs.h): queued, with progress and conflicts.
// The clipboard holds files the way Explorer puts them there, so copy and
// paste work between the two.
#pragma once

#include "src/os.h"

#include <functional>
#include <string>
#include <vector>

namespace fx {
namespace ops {

// `ok`: the engine ran it all and nothing was cancelled.
using Done = std::function<void(bool ok)>;

// A name that is free in `dir`: "New folder", then "New folder (2)"...
fx::PathStr free_name(const fx::PathStr& dir, const fx::PathStr& stem, const fx::PathStr& ext);

// A new item called `name` in `dir` (a redo's): refused, with a note, when
// something has that name now. `made` (frame thread): its path -- on a phone,
// the one the device gave it.
using MadeDone = std::function<void(bool ok, const fx::PathStr& made)>;
void new_item(const fx::PathStr& dir, const fx::PathStr& name, bool folder, MadeDone done);
// "New folder", "New folder (2)"...: the first free name of `stem` + `ext`, looked
// for and made on a worker, one new item at a time; `done` (frame thread) has
// the name it got.
void new_free_item(const fx::PathStr& dir, const fx::PathStr& stem, const fx::PathStr& ext, bool folder,
                   std::function<void(bool ok, const fx::PathStr& name)> done);
void rename(const fx::PathStr& path, const fx::PathStr& new_name, Done done);

// Many renames at once (batch rename, and undoing one): each `from` full path
// takes the last part of its `to` (a rename never moves: `to`'s folder is
// not looked at, so it may name the folder as it was or as it will be).
// Names swapped among them (a -> b, b -> a) work. Items inside others of the
// batch (a folder and a file under it, picked from a subfolder search) are
// renamed first, while the folders above them still have their old names.
// What could not be renamed is put back. `done` gets the pairs that were
// renamed, each as (its path before, its path after the whole batch), so
// they can be given back to this function to undo or redo it.
using ManyDone = std::function<void(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& renamed, bool all)>;
void rename_many(std::vector<std::pair<fx::PathStr, fx::PathStr>> pairs, ManyDone done);

// Files on the clipboard, as Explorer's copy (or cut) leaves them. False when
// they could not be put there (another program held the clipboard throughout).
bool clip_set(const std::vector<fx::PathStr>& paths, bool cut);
bool clip_get(std::vector<fx::PathStr>& paths, bool& cut);
bool clip_has_files();
void clip_clear();
// The clipboard's sequence number: different once anything is put on it.
uint32_t clip_serial();
// The window the clipboard is opened with (Filo's message window, on the
// frame thread): what Filo puts there is that window's. Opened with none, the
// clipboard's owner became none, which SetClipboardData is documented to
// refuse. Null until set (then none, as before). An HWND.
void  set_clip_window(void* hwnd);
void* clip_window();
// One of Filo's windows has the keyboard again: where the clipboard is
// looked at now and then (Linux, macOS -- the system says nothing of a
// change), it is looked at now and often again. Nothing on Windows, which says.
void  clip_wake();

} // namespace ops
} // namespace fx

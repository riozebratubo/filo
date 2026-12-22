// Marks: items the user marked (Space, the items menu's Mark), kept by path.
// A marked item shows a dot on its icon; the Mark column shows and sorts them;
// Alt+Space goes to the next one. Only for a disk's folders (bridge decides).
//
// Kept in memory as one small set of names for each folder that has marks
// (by its folded path), each set never changed once made -- an edit makes the
// folder a new one -- so a sort on a worker reads them without a lock held.
// A folder with no marks costs one look-up per listing; with no marks at all,
// an atomic read.
//
// Saved in marks.txt in Filo's data folder, a moment after each change, on a
// worker: "filo-marks 1", then for each folder a line ">C:\path" followed by
// its marked names, one a line (a name never holds '>' or a line break).
// Read at start on a worker, so the start never waits on it; a folder's read
// waits for it a moment at most (wait_ready), so its first rows come marked.
#pragma once

#include "src/listing.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fx {
namespace marks {

// Once, at start, after cfg::load() (cfg::folder()): marks.txt read on a
// worker. `loaded` is called on the frame thread once it is in (the windows'
// rows are read again: a folder read before it showed no marks).
void load_async(void (*loaded)());
// Whether the file was read (or there was none); waits up to `ms` for it. Any thread.
bool wait_ready(int ms);

// Whether entry `index` of `l` is marked: by l.dir, or in what a walk found by
// its folder under l.dir. Any thread (a cache of its own on each).
bool has(const Listing& l, uint32_t index);
// The same for every entry of `l` (1 marked), for a sort by Mark. Any thread.
void fill(const Listing& l, std::vector<uint8_t>& out);
// How many names are marked in folder `dir` (some may be gone from it).
size_t count(const std::wstring& dir);
// The names marked in `dir`, as they were marked.
std::vector<std::wstring> names(const std::wstring& dir);

// ---- edits (frame thread; saved a moment later) -----------------------------

// `names` of folder `dir` marked (`on`) or not. Returns those that changed.
std::vector<std::wstring> set(const std::wstring& dir, const std::vector<std::wstring>& names, bool on);
// Every mark of `dir` gone; returns the names that were marked.
std::vector<std::wstring> clear(const std::wstring& dir);
// The marks of `dir` whose names `present` does not know are let go (the
// folder was read whole: they were deleted or moved by another program).
// True when any went.
bool prune(const std::wstring& dir, const std::function<bool(const wchar_t*, int)>& present);
// Items renamed or moved by Filo (each from -> to, whole paths): a marked
// item keeps its mark where it went, and the marks inside a folder that went
// go with it. The folders whose marks changed (as given, not folded) into `touched`.
bool moved(const std::vector<std::pair<std::wstring, std::wstring>>& pairs, std::vector<std::wstring>* touched = nullptr);

// Moved by every change: what a cache of marks is checked against.
uint64_t generation();

// A save waiting is written now (Filo ends).
void flush();

} // namespace marks
} // namespace fx

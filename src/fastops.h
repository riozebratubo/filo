// Filo's own copy / move engine and its parallel delete for good, beside
// Windows' engine (IFileOperation, src/jobs.cpp perform()). Setting
// ops.engine; used only with Filo's own progress window and, for copies and
// moves, Filo's own dialog for names already taken (the clashes are settled by
// jobs.cpp before anything here runs).
//
// Ported to C++ from rustyfiles (crates/rf-win/src/fastcopy.rs and
// fastdelete.rs), MIT License:
//
//   Copyright (c) 2026 Özer Güzel (gelenmedya)
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy
//   of this software and associated documentation files (the "Software"), to deal
//   in the Software without restriction, including without limitation the rights
//   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
//   copies of the Software, and to permit persons to whom the Software is
//   furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all
//   copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
//   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
//   SOFTWARE.
//
// The copy engine:
// - CopyFile2 on several threads (attributes, times and streams come along):
//   2 when a hard disk is on either side, 4 for a share, a USB drive or a
//   drive not known, the CPU's cores (4 to 16) for SSDs.
// - Files of 8 MB or more start first (they set the pace; small ones fill the
//   gaps); the small ones are taken from each destination folder in turn --
//   threads writing into one folder wait on its lock.
// - A move within one volume is a rename. To another volume it is a copy, and
//   each original is deleted only once its copy checks out (size and date at
//   least), folders only once empty.
// - "Replace" copies to a part name beside the file first (".name.<tag>.filopart",
//   not hidden: it takes the original's attributes, and those are what the
//   swap puts in place) and swaps it in, so a failed or cancelled copy never
//   costs the file that was there.
// - An error that is the whole job's (a full disk, a share or drive gone)
//   stops it with one message; only a file's own failures go to Windows' engine.
// - A cut-off job's Resume and Forget touch only what the job made: a file at
//   a destination created after the cut (the journal's last write) is the
//   user's, and is kept.
// - Pause, the speed limit (ops.speedLimit, all copies together) and the
//   progress run in CopyFile2's progress callback. Checks (ops.verify): off,
//   quick (size and date) or full (the copy's bytes read back past the cache).
// - Crash-safe: the plan goes to a journal (synced) before the first byte, and
//   finished files are recorded as they end. A Filo that was killed or
//   crashed finds the job at its next start (interrupted()) and carries it on
//   with the same answers (Transfer::resume()). Files of 2 GB or more of a
//   journaled job are copied restartably (a cut-off one goes on mid-file).
// - Left to Windows' engine (the caller, from Outcome::to_shell): an item
//   with a link or junction in it (other reparse points -- OneDrive's and other
//   cloud placeholders, deduplicated files -- are copied as the files they
//   are), a folder into itself, a folder that cannot
//   be listed whole, and every file that fails here (in use, access denied:
//   Windows' engine can ask for elevation and says what holds a file).
//
// The delete: the files of a tree deleted on several threads, then the
// emptied folders, deepest first. Links and junctions are removed as links,
// never entered (each item deleted through a handle of its own, read-only
// flags ignored). A drive's or share's root is never emptied. What is still
// there afterwards goes to Windows' engine.
//
// Everything here blocks: call it on a job's thread.
#pragma once

#include "src/os.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fx {
namespace fastops {

enum class Verify
{
    Off   = 0,
    Quick = 1,   // same size and modification time
    Full  = 2    // same bytes, the copy read from the disk (not the cache)
};

// How a job steers the engine and hears from it.
struct Control
{
    const std::atomic<bool>* cancel  = nullptr;   // the user cancelled
    const std::atomic<bool>* paused  = nullptr;
    // Filo is ending (not the user's cancel): a journaled job stops where it
    // is and keeps its journal, to be carried on at the next start.
    const std::atomic<bool>* cut_off = nullptr;
    // Bytes copied so far of the whole, and the item at (empty: the same).
    // From any copy thread, at most every 50 ms.
    std::function<void(uint64_t done, uint64_t total, const fx::PathStr& item)> bytes;
    // A count instead of bytes (the delete, the full check): `what` it is at.
    std::function<void(uint64_t done, uint64_t total, const fx::PathStr& what)> count;
    // While what is to be done is listed (before any copy or delete): the
    // items found so far. From the job's thread, every 500 or so.
    std::function<void(size_t found)> looking;
    // Folders are about to be renamed or removed (a move's renames, its
    // originals' folders, a delete's folders): from the job's thread, before
    // the first of them, maybe more than once. The job has Filo's own watches
    // under them let go only from here on (watch::hold_off) -- copying and
    // deleting files needs no such thing, and takes most of a job's time.
    std::function<void()> folders;
};

// One item of a transfer, its clash settled: where it goes, and whether what
// is there is replaced. A folder's target is not there (Filo merges a folder
// onto one of the same name item by item: those are units of their own).
struct Unit
{
    fx::PathStr  src, dst;
    bool         replace = false;
};

// What the engine left to Windows' engine.
struct Left
{
    size_t       unit = 0;
    fx::PathStr  src, dst;
    bool         whole  = false;   // the unit itself (a link inside, or the unit is this file)
    bool         exists = false;   // a file found at dst meanwhile: not to be replaced unasked
};

struct Outcome
{
    std::vector<size_t> gone;      // units no longer there when planned (or, resumed, whose original went since)
    std::vector<Left>   to_shell;
    bool                cancelled = false;
    // An error that is the whole job's, not a file's (the disk is full, the
    // share or the drive went away): the copying stopped there, and nothing
    // that failed is handed to Windows' engine (it would fail each again).
    long                fatal = 0;   // an HRESULT; 0 none
    // Resumed: files found where the job's copies go that were put there after
    // it was cut off -- not the job's, so kept (and those copies not made).
    size_t              theirs = 0;
};

class Transfer
{
public:
    // `title`: the job's, kept in the journal for its row at the next start.
    Transfer(std::vector<Unit> units, bool move, Verify verify, const fx::PathStr& title, Control c);
    // A cut-off one carried on: its plan and answers from the journal.
    // Null when the journal cannot be read (it is removed then).
    static std::unique_ptr<Transfer> resume(const fx::PathStr& journal, Control c);
    ~Transfer();

    const std::vector<Unit>& units() const;
    bool                     is_move() const;

    // Plans (a few folder listings), journals, copies or renames.
    Outcome run();
    // After the caller handed Outcome::to_shell to Windows' engine: the copies
    // checked, a move's originals that checked out taken away (folders only
    // when empty), the journal ended -- kept when Filo is ending mid-copy. A
    // user's cancel takes away the folders it made that are still empty.
    // `bad`: originals whose copy did not check out (kept). `kept`: a move's
    // originals whose copy checked out but that could not be deleted (in use,
    // no access): for Windows' engine to try, then sweep_originals().
    void finish(std::vector<fx::PathStr>& bad, std::vector<fx::PathStr>& kept);
    // A move's original folders taken away again where empty now.
    void sweep_originals();
    // Per unit, once finished: it went, for its undo pair. A copy: it is at its
    // destination (a folder at least in part). A move: also its original went
    // -- a file's whole, a folder's at least in part (an undo then merges back
    // into what stayed). A move cancelled before any original went: none.
    std::vector<bool> done() const;

    struct Impl;

private:
    std::unique_ptr<Impl> d_;
};

// A job cut off when a Filo was killed or crashed.
struct Interrupted
{
    fx::PathStr       journal;   // claimed by this process (renamed to its number)
    fx::PathStr       title;
    bool              move = false;
    size_t            files = 0, done = 0;   // planned / recorded finished
    std::vector<Unit> units;
};

// Where journals live (once, at start). Without it nothing is journaled.
void set_journal_dir(const fx::PathStr& dir);
// The cut-off jobs of Filos no longer running (`alive(pid)` says). Each is
// claimed for this process, so two Filos starting together do not both offer
// it. Journals that never got past planning are removed.
std::vector<Interrupted> interrupted(const std::function<bool(unsigned long)>& alive);
// A cut-off job given up: what it copied whole stays; its part files and the
// half-written copy of each file it was at go, and so does its journal.
void forget(const fx::PathStr& journal);

// Every copy of Filo's engine together, bytes per second; 0 none.
void set_speed_limit(uint64_t bytes_per_second);

// Deletes `paths` for good. What is still there afterwards -- and what was not
// for this engine (no longer there, in the Recycle Bin's folder) -- is in
// `left`, for Windows' engine. Stops at a cancel (the rest stays).
void delete_permanent(const std::vector<fx::PathStr>& paths, const Control& c, std::vector<fx::PathStr>& left);

// A file, an empty folder, or a link (the link itself) deleted through a
// handle of its own: read-only ignored (Windows 10 1809+) or taken off the
// item's own handle and put back when it stays -- never by path, which went to
// a link's target. False with GetLastError() saying why (ERROR_DIR_NOT_EMPTY
// for a folder with something in it).
bool remove_item(const fx::PathStr& path);

// An item's own attributes set to `attrs` (FILE_ATTRIBUTE_*: those
// SetFileAttributesW takes, the cloud pin's two among them; none left is
// "normal"), through a handle opened on the item itself -- a link is the
// link, never its target. False with GetLastError() saying why.
bool set_item_attrs(const fx::PathStr& path, unsigned long attrs);

// A plain disk or share path (C:\..., \\server\share\...), not a place only
// the shell shows, a phone, or an item in the Recycle Bin's folder.
bool plain_path(const fx::PathStr& path);

} // namespace fastops
} // namespace fx

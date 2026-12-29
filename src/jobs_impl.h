// What src/jobs.cpp and the system's half of it (src/win/jobs_shell.cpp, ...)
// share: a job's records, the few functions both call, and what the shared
// half asks of the system -- its own file engine, the properties only it has,
// a look at another process. Included by those two files only.
#pragma once

#include "src/jobs.h"

#include "src/journal.h"
#include "src/os.h"
#include "src/watch.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace fx {
namespace jobs {
namespace impl {

using Clock = std::chrono::steady_clock;

// Interrupted: a copy or move of Filo's own engine cut off when a Filo was
// killed or crashed (its journal, src/fastops.h), listed at the next start
// for Resume or Forget. It never runs as itself: Resume submits a new job.
enum State { Preparing = 0, Waiting = 1, Checking = 2, Asking = 3, Running = 4, Paused = 5, Done = 6, Failed = 7, Cancelled = 8,
             Interrupted = 9 };

// A name that clashes, as the conflict window shows it.
struct Clash
{
    size_t       leaf = 0;     // which of the job's leaves
    fx::PathStr  name;
    fx::PathStr  where;        // the folder it is going into
    bool         src_dir = false, dst_dir = false;
    uint64_t     src_size = 0, dst_size = 0;
    int64_t      src_time = 0, dst_time = 0;   // written (FILETIME ticks)
    // Another item of this same job goes to that name (a subfolder search's
    // two "a.txt" pasted into one folder): `holder` is its leaf, and the "dst"
    // fields above are its. It was not seen at all -- each was checked against
    // the folder as it was, and the second replaced the first unasked (a move
    // lost the first for good). `on_disk`: the name is taken in the folder too.
    bool         own     = false;
    size_t       holder  = 0;
    bool         on_disk = false;
};

// One thing the engine is given: an item, where it goes, under what name.
struct Leaf
{
    fx::PathStr          src, dest_dir, name;
    std::vector<uint8_t> pidl;
    bool                 dir     = false;
    bool                 skip    = false;
    bool                 replace = false;
    // What the scan saw of it (a file's size), so it is not asked of the disk again.
    bool                 known   = false;
    uint64_t             size    = 0;
    int64_t              time    = 0;   // ...and its date, in FILETIME ticks (another item of the job clashing with it is shown it)
};

struct Job
{
    int         id = 0;
    Request     req;
    std::string title;
    void*       owner = nullptr;   // the window the system's own dialogs belong to (sys::front_window())
    bool        own_progress  = true;
    bool        own_conflicts = true;
    // Filo's own engine (src/fastops.h, setting ops.engine) for its copies and
    // moves, and for its deletes for good; its check of copies (ops.verify).
    bool        fast_copy   = false;
    bool        fast_delete = false;
    int         verify      = 0;
    // An Interrupted row: the cut-off job's journal, and how far it got.
    fx::PathStr  cut_journal;
    size_t       cut_files = 0, cut_done = 0;

    // On the frame thread.
    std::vector<fx::PathStr> disks;
    bool              queued = true;
    bool              forced = false;
    int               state  = Preparing;
    Clock::time_point created, started, ended;
    bool              finished_handled = false;
    std::string       blocked_by;

    // Between the job's thread and the frame thread.
    std::mutex              m;
    std::condition_variable cv;
    std::atomic<bool>       cancel{ false };
    std::atomic<bool>       paused{ false };
    std::atomic<bool>       thread_done{ false };  // its thread has finished its work (shutdown() waits for it)
    std::atomic<int>        phase{ 0 };            // 1 checking, 2 asking, 3 running
    fx::PathStr             item;                  // under m
    std::atomic<uint64_t>   done_bytes{ 0 }, total_bytes{ 0 };
    std::atomic<uint64_t>   work_done{ 0 }, work_total{ 0 };
    // A device transfer's bytes still being counted beside it (transfer_any):
    // no fraction is said meanwhile, only the bytes gone so far.
    std::atomic<bool>       counting{ false };
    std::vector<Clash>      clashes;               // under m, while asking
    std::vector<int>        answers;
    bool                    answered = false;

    // Its result, read on the frame thread once it ended.
    bool          ok        = false;
    bool          cancelled = false;
    fx::PathStr   error;
    journal::Step step;
    bool          has_step = false;
    std::vector<fx::PathStr> made;    // what the job made at its destination's top (for the cursor)
    // An undo's job (req.undo_of): the items it did undo, and those it found
    // gone, by the path the undo acted on (journal::undone()).
    std::vector<fx::PathStr> undid, gone;
    // A Restore: the items put back under another name, the one they had being
    // taken by now -- each (where it was deleted from, where it is).
    std::vector<std::pair<fx::PathStr, fx::PathStr>> beside;
    // Folders the job could not list (no access, a share or a phone that did
    // not answer): what is in them was not done, and its end says so. They
    // were taken for empty ones, and the job ended "Done".
    size_t unread = 0;

    // The job's thread's own. What it moves or deletes (run()), and Filo's own
    // watches under those let go -- from its first folder renamed or removed
    // (hold_folders()) to its end.
    std::vector<fx::PathStr>  hold_srcs;
    watch::Hold               hold;
    bool                      holding = false;

    // Speed, smoothed over the last few seconds.
    std::deque<std::pair<Clock::time_point, uint64_t>> samples;
    uint64_t samples_tb = 0;   // the total they were taken against (a count that came in late changes their scale)

    // The state its row was last given (tick()): an ended job's row is the
    // same at every tick, so it is put in once, not again four times a second.
    int row_state = -1;
};


// ---- in src/jobs.cpp -----------------------------------------------------------------

// Where a paused job waits; false once it is cancelled.
bool gate(Job& j);
// The item the job is at, for its row.
void set_item(Job& j, const fx::PathStr& item);
// Filo's own watches under what the job moves or deletes let go, to its end.
void hold_folders(Job& j);
fx::PathStr upper(fx::PathStr s);
fx::PathStr join(const fx::PathStr& dir, const fx::PathStr& name);
// "1 item was no longer there", "3 items were no longer there".
fx::PathStr gone_text(size_t n);

// ---- dates and attributes (Props) -----------------------------------------------------

// What SetFileAttributesW takes; the rest (compressed, encrypted, pinned...)
// is changed each its own way.
const uint32_t kBasicAttrs = os::kAttrReadOnly | os::kAttrHidden | os::kAttrSystem | os::kAttrArchive |
                             os::kAttrNotIndexed;
const uint32_t kPinned   = 0x00080000;   // FILE_ATTRIBUTE_PINNED
const uint32_t kUnpinned = 0x00100000;   // FILE_ATTRIBUTE_UNPINNED
// What SetFileAttributesW also sets, and so clears when it is left out: kept as
// the item has them whenever the basic ones are written. (Hidden ticked on a
// OneDrive file took its "Always keep on this device" off, and a pin set in
// the same Apply was cleared again by the attributes written after it.)
const uint32_t kKeptAttrs = kPinned | kUnpinned | os::kAttrOffline | os::kAttrTemporary;


// ---- the system's half ----------------------------------------------------------------

// What the system says of an error (an HRESULT's number); "Error 0x..." when it has no words.
fx::PathStr error_text(long hr);

// The leaves through the system's own engine (os::caps().shellEngine), `flags`
// of sys::kOp*. False when it failed or was cancelled; `pairs` gets what it
// made where, for the journal.
bool perform(Job& j, Kind kind, const std::vector<Leaf>& leaves, uint32_t flags, std::vector<journal::Pair>& pairs);

// One item to `want`: the dates given, the basic attributes, compression,
// encryption and the cloud pin; where os::caps().permissions, its mode, owner
// and group as `want` has them. `set_*` say which dates. False with `why` on a failure.
bool apply_meta(const fx::PathStr& path, const journal::Meta& want, bool set_c, bool set_m, bool set_a,
                uint32_t on, uint32_t off, int compress, int encrypt, int pin, fx::PathStr& why);

namespace sys {

// How the system's engine is to work (FOF_* / FOFX_*: the numbers are Windows').
const uint32_t kOpSilent         = 0x0004;       // FOF_SILENT: no progress window of its own
const uint32_t kOpKeepBoth       = 0x0008;       // FOF_RENAMEONCOLLISION: a name that is taken gets a new one
const uint32_t kOpNoConfirm      = 0x0010;       // FOF_NOCONFIRMATION: what is in the way is replaced, unasked
const uint32_t kOpAllowUndo      = 0x0040;       // FOF_ALLOWUNDO
const uint32_t kOpMakeFolders    = 0x0200;       // FOF_NOCONFIRMMKDIR: a folder that is missing is made, unasked
const uint32_t kOpWarnForGood    = 0x4000;       // FOF_WANTNUKEWARNING: says so when a delete cannot go to the bin
const uint32_t kOpRecycle        = 0x00080000;   // FOFX_RECYCLEONDELETE
const uint32_t kOpKeepExtensions = 0x00200000;   // FOFX_PRESERVEFILEEXTENSIONS
const uint32_t kOpUndoRecord     = 0x20000000;   // FOFX_ADDUNDORECORD

// A system error (os::err, os::last_error()) as the number error_text() takes.
long hr_of(uint32_t error);

// The most bytes one item may hold and still go to the bin of the volume
// `path` is on (the system's own limit there); UINT64_MAX where there is none
// or it cannot be told, 0 where a delete on that volume is always for good.
uint64_t bin_room(const fx::PathStr& path);

// This program's window in front, to own the system's dialogs (null: none of its own is).
void* front_window();

// A job's thread readied for the system's engine, and let go at its end.
bool thread_begin();
void thread_end(bool begun);
// The job that thread runs, said once it began (what the engine asks the
// user is asked in that job's name, and its Cancel is the job's).
void thread_job(Job& j);

} // namespace sys

} // namespace impl
} // namespace jobs
} // namespace fx
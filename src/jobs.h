// File operations that take time -- copy, move, delete, restore from the
// Recycle Bin, zip and unzip -- as jobs:
//
// - A queue, as TeraCopy has: a job waits while another one runs on any of the
//   physical disks it touches (src/disks.h); jobs on other disks run beside it.
//   A move within one volume (a rename) never waits. A waiting job can be
//   cancelled, moved up or down, or started at once.
// - Progress in Filo's own window (ui/progress.dil), or the shell's, by the
//   setting ops.progress.
// - Name clashes asked by Filo's own dialog (ui/progress.dil ConflictWindow) --
//   Replace / Skip / Keep both / Replace if newer, for one or the remaining --
//   with clashing folders merged; or by the shell's, by the setting ops.conflicts.
// - The work itself is the shell's engine (IFileOperation) on a thread of the
//   job's own, but for zips (src/zip.h), phones (src/mtp.h), and -- setting
//   ops.engine -- copies, moves and deletes for good by Filo's own parallel
//   engine (src/fastops.h), which hands what it cannot do to the shell's.
//   What was made where goes to the undo journal (src/journal.h). A copy of
//   Filo's own engine cut off by a kill or crash comes back at the next start
//   as a row to Resume or Forget.
//
// Everything here is called on the frame thread.
#pragma once

#include "src/os.h"

#include "globals.dil.h"
#include "src/journal.h"

#include "dil/runtime/dil_model.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace dil {
class Item;
}

namespace fx {
namespace jobs {

enum class Kind
{
    Copy,       // items into their dest_dir
    Move,
    Recycle,    // to the Recycle Bin
    Delete,     // for good
    Restore,    // Recycle Bin items (pidl) back to dest_dir / name
    Compress,   // items' src into zip
    Extract,    // zip into dest
    Props       // items' dates and attributes changed (props), or set to metas
};

// What the properties editor changes (src/props.h). A date is set only when
// its set_ is; an attribute bit in attrs_on goes on, in attrs_off off;
// compress / encrypt -1 leave, 0 off, 1 on; pin -1 leave, 1 always keep on
// this device, 2 free up space (cloud files).
struct PropsChange
{
    bool     set_created = false, set_modified = false, set_accessed = false;
    uint64_t created = 0, modified = 0, accessed = 0;
    // A date set to each item's own other one, as it was before (0 created,
    // 1 modified, 2 accessed), in place of the value above; -1 for the value.
    int      created_from = -1, modified_from = -1, accessed_from = -1;
    uint32_t attrs_on = 0, attrs_off = 0;
    int      compress = -1, encrypt = -1, pin = -1;
    // Where os::caps().permissions: the mode's bits switched on and off (the
    // rest as each item has them), and a new owner and group.
    uint32_t mode_on = 0, mode_off = 0;
    bool     set_owner = false, set_group = false;
    uint32_t uid = 0, gid = 0;
    bool     recursive = false;   // everything inside the folders too
};

struct Item
{
    fx::PathStr          src;        // the item; for Restore, its old path (for the title)
    fx::PathStr          dest_dir;   // Copy / Move / Restore: where it goes
    fx::PathStr          name;       // ...and its name there; empty: its own
    std::vector<uint8_t> pidl;       // Restore: the item in the Recycle Bin
};

struct Request
{
    Kind              kind = Kind::Copy;
    std::vector<Item> items;
    int               pane = 0;      // the window that asked: its status bar and cursor

    // Compress: the new archive. Extract: the archive, the folder it goes
    // into, whether the archive's one top folder is left out (its contents
    // go straight in), and whether it goes through a hidden folder beside
    // the rest first (Extract here / to...: what clashes is then asked).
    fx::PathStr zip;
    fx::PathStr  dest;
    bool         strip_top = false;
    bool         staged    = false;

    // Props: the change; or, when `metas` is given (undo / redo), each item's
    // dates and attributes set exactly to its own.
    PropsChange                props;
    std::vector<journal::Meta> metas;

    // The undo journal: 0 a new operation, else the step this undoes; `redo`:
    // the step comes back (its record goes on the undo list, the redo list stays).
    int  undo_of = 0;
    bool redo    = false;
    // False: nothing goes on the journal (a device's file copied to open it).
    bool journal = true;

    // Copy / Move: a job of Filo's own engine cut off when a Filo was killed,
    // carried on by its journal (src/fastops.h); its items are its units.
    fx::PathStr resume;

    // Called on the frame thread when it ended: `ok` nothing failed or was cancelled.
    std::function<void(bool ok)> done;
};

// Queues it; it starts when its disks are free.
void submit(Request r);

// The rows of the progress window.
dil::Model<ui::JobRow>* rows();

// The progress window's buttons.
void cancel(int id);
void pause(int id, bool paused);
void start_now(int id);
void move(int id, int by);     // -1 up, 1 down: among the waiting
void dismiss(int id);          // a finished row goes; a cut-off job's: forgotten (src/fastops.h forget())
void resume_cut(int id);       // a cut-off job's row: carried on as a new job
void dismiss_all();            // every finished row goes

// The conflict window's answer for the clash it shows: 0 replace, 1 skip,
// 2 keep both, 3 replace if newer, -1 cancel the whole job. `all`: the same
// for the rest of this job's clashes.
void answer(int choice, bool all);
// The failure window's (where Filo's own engine does it all, and asks about a
// change that did not work): 0 again, 1 again as the administrator, 2 skip,
// 3 skip all that fail, -1 cancel. Nothing on Windows, whose engine asks itself.
void fail_answer(int choice);

// Any job not finished.
bool busy();
// Any job in the list at all (one that failed stays until it is dismissed).
bool any();
// Every job not finished is cancelled.
void cancel_all();
// `fn` is called (frame thread) each time the list has become empty: nothing
// runs, waits, or is left to read.
void on_idle(std::function<void()> fn);
// `fn` is called (frame thread) each time nothing runs or waits any more after
// something did -- whether or not ended rows stay listed (a failed one stays
// until it is dismissed, and kept the list from ever becoming empty).
void on_settled(std::function<void()> fn);
// The progress window is wanted in front (Ops.showSerial): the status bar's
// current job clicked, the palette, the last window closed with jobs to
// finish. It is never shown otherwise. Nothing with no job in the list.
void show();
// A failed job's whole error onto the clipboard.
void copy_error(int id);

// The taskbar buttons' bars (dil::taskbar_progress, setting ops.taskbarProgress):
// each Filo window's button shows the current job of those it asked for (as
// the status bar picks one) -- or, while the progress window is up, its button
// shows the current job of all. Jobs in Windows' own progress window have none.
//
// The progress window (ui/progress.dil) says which Window it is, and each time
// it is shown or hidden.
void progress_window(const dil::Item* window, bool up);
// The bars put again at once: the setting changed, a window closed.
void refresh_bars();

// At start, once the settings' folder is known: the staging folders an
// "Extract here" left when Filo was killed (listed in pending.json beside
// settings.json) are deleted, on a worker; and the copies Filo's own engine
// was cut off in (its journals, in "jobs" beside settings.json) are listed
// as rows to Resume or Forget, the progress window shown.
void clean_leftovers();
// Whether process `pid` is a Filo still running (another --instance, or a
// Filo of another name): its program called as this one is, or filo.exe.
// One that cannot be looked into (elevated, access denied) counts
// as running -- what it left is not touched. This process: false.
bool filo_alive(unsigned long pid);
// Filo is ending: running jobs are cancelled and given up to two seconds to
// clean up after themselves.
void shutdown();

// A name free in `dir`: "name", then "name (2)"... -- leaving out what a job
// not yet finished will make there, and the paths in `taken` (upper case,
// added to). `is_folder`: no extension is split off ("v1.2 (2)", not "v1 (2).2").
// Asks the disk (a trip each name on a share): off the frame thread.
fx::PathStr free_name(const fx::PathStr& dir, const fx::PathStr& name, std::unordered_set<fx::PathStr>* taken = nullptr,
                       bool is_folder = false);

// free_name() and hold_name() in one step, off the frame thread: the free
// path in `dir`, held already (two asks at once never get the same one). Let
// go right before submit(), as hold_name()'s.
fx::PathStr take_free_path(const fx::PathStr& dir, const fx::PathStr& name, bool is_folder);

// A path free_name() does not hand out while it is held: a job's output
// chosen before the job is submitted (its zip read first), so a second ask
// meanwhile does not pick the same one. Let go right before submit(), which
// holds it itself for as long as the job runs.
void hold_name(const fx::PathStr& path, bool on);

} // namespace jobs
} // namespace fx

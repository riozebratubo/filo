// Between the windows and the folders -- see bridge.h.

#include "src/bridge.h"
#include "src/work.h"
#include "src/bridge_os.h"
#include "src/bin.h"
#include "src/barorder.h"
#include "src/menuorder.h"

#include "src/commands.h"
#include "src/config.h"
#include "src/disks.h"
#include "src/dnd.h"
#include "src/fastops.h"
#include "src/appicons.h"
#include "src/icons.h"
#include "src/batch.h"
#include "src/jobs.h"
#include "src/journal.h"
#include "src/keys.h"
#include "src/palette.h"
#include "src/perms.h"
#include "src/props.h"
#include "src/hashes.h"
#include "src/listing.h"
#include "src/marks.h"
#include "src/devclip.h"
#include "src/mtp.h"
#include "src/ops.h"
#include "src/session.h"
#include "src/sessions.h"
#include "src/shellfolder.h"
#include "src/openwith.h"
#include "src/shellmenu.h"
#include "src/sizes.h"
#include "src/tree.h"
#include "src/walk.h"
#include "src/watch.h"
#include "src/zip.h"

#include "dil/platform/dil_platform.h"
#include "dil/runtime/dil.h"
#include "theme.dil.h"   // Theme.desktopScale (push_settings(): ui.zoomStep)
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_table.h"
#include "dil/runtime/dil_log.h"
#include "dil/render/dil_font.h"
#include "dil/runtime/dil_app_window.h"
#include "dil/runtime/dil_flick.h"
#include "dil/runtime/dil_screen.h"
#include "dil/runtime/dil_windows.h"

#include <algorithm>
#include <utility>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <set>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <iterator>
#include <vector>

namespace fx {
namespace bridge {

namespace {

// A listing this long is sorted on a worker; a shorter one where it stands
// (well under a millisecond a thousand entries).
const size_t kSortInline = 20000;

// FILO_TRACE_TIMING=1: how long starting and reading folders take, in the log
// ("timing" lines; ms since the process was created).
const bool g_trace_timing = os::env_set(FX_T("FILO_TRACE_TIMING"));

using sys::since_process_ms;

void tmark(const char* what)
{
    if (g_trace_timing)
        dil::log_info("timing", "%9.1f  %s", since_process_ms(), what);
}

// How long a new window waits to be shown for its folder's first rows: it
// showed an empty list for a frame first. A slow folder (a share, a phone)
// shows at this, "Reading..." in it.
const int kFirstShowHoldMs = 30;

struct Pane;

// The pane's rows, as the list reads them: made from the compact records when
// a row comes into view, and kept only for the rows last asked for.
class RowModel final : public dil::Model<ui::FileRow>
{
public:
    Pane* pane = nullptr;

    int                count() const override;
    const ui::FileRow& row(int i) const override;

    // Every row kept is stale: the listing or its order changed.
    void forget() { ++stamp_; }
    // Only rows `first`..`last` are stale (their selection changed): the
    // others are kept -- a click made every row in view again (its icon,
    // type and styled name), not only the two whose mark moved.
    void forget(int first, int last)
    {
        if (last - first + 1 >= (int)kSlots) {
            forget();
            return;
        }
        for (int r = first; r <= last; ++r) {
            Slot& s = slots_[(unsigned)r % kSlots];
            if (s.row == r)
                s.row = -1;
        }
    }

private:
    struct Slot
    {
        int         row   = -1;
        uint32_t    stamp = 0;
        ui::FileRow value;
    };
    // More than a window shows at once: a maximised List or small-icon view on
    // a large screen shows several hundred cells (with 256, such a view made
    // its rows again every time one was asked for).
    enum { kSlots = 1024 };
    mutable Slot slots_[kSlots];
    uint32_t     stamp_ = 1;
};

struct Pane
{
    int                              id = 0;
    fx::PathStr                      path;
    // Where each crumb shown (st.crumbs) goes: made with them (say_place), so
    // a click goes where its crumb says even when the path would now be cut
    // into other crumbs (a device whose name or storages arrived meanwhile).
    std::vector<fx::PathStr>         crumb_paths;
    std::shared_ptr<Listing>         listing;      // what is shown; never null
    std::vector<uint32_t>            sorted;       // every entry, in the order asked for
    // The order `sorted` is in (sorted_known: it is in one). The rows are
    // binary-searched only when that is p.sort (order_searchable): a read
    // ends in the sort it began with, and a sort asked meanwhile comes after.
    SortSpec                         sorted_by;
    bool                             sorted_known = false;
    std::vector<uint32_t>            order;        // the rows shown: `sorted`, or what of it the filter keeps
    fx::PathStr                      filter;       // typed to find, folded; empty for none
    bool                             partial = true;   // letters in order match too ("dcmn": documents)
    bool                             deep    = false;  // the filter looks in the subfolders too
    bool                             rank    = false;  // best match first, not the folder's order
    // What `order` was last made from by the whole folder (compute_order):
    // a text typed on from that one is looked for among those rows only
    // (show(), can_narrow()). Not valid while the order is anything else.
    bool                             order_valid   = false;
    fx::PathStr                      order_needle;
    bool                             order_partial = false;
    uint32_t                         order_hide    = 0;
    bool                             order_noext   = false;
    std::shared_ptr<Listing>         found;        // what the walk of the subfolders found so far
    std::vector<uint8_t>             found_kind;   // for each of its entries, 2 a full match, 1 a partial one
    uint32_t                         walk_gen = 0;
    std::shared_ptr<std::atomic<bool>> walk_cancel;
    // What the walk behind `found` looked for, and whether it reached its end:
    // a text typed on from it is found among what it found (narrow_found), the
    // disk not walked again. A new walk starts a moment after the last letter
    // (walk_timer), not at every one.
    fx::PathStr                      walk_needle;
    bool                             walk_partial = false;
    uint32_t                         walk_hide    = 0;
    bool                             walk_noext   = false;
    bool                             walk_done    = false;
    dil::TimerHandle                 walk_timer;
    // F5 under a search of the subfolders walks it again from nothing: what
    // was selected (by found_key), chosen again when that walk (walk_reselect_gen)
    // ends -- the selection and the scroll spot were lost.
    std::vector<fx::PathStr>         walk_reselect;
    fx::PathStr                      walk_reselect_cur, walk_reselect_anc;
    uint32_t                         walk_reselect_gen = 0;
    // Searches of the subfolders that reached their end and were then left
    // for another text (newest last): Backspace back to one of their texts
    // shows it again without walking the disk (restore_walk). Never `found`
    // itself, so never changed; let go when the disk changes under them.
    struct KeptWalk
    {
        fx::PathStr              dir, needle;
        bool                     partial = false;
        uint32_t                 hide    = 0;
        bool                     noext   = false;
        std::shared_ptr<Listing> found;
        std::vector<uint8_t>     kind;
    };
    std::vector<KeptWalk>            kept_walks;
    // Enter with several rows selected, past the settings' count: what the
    // window was asked about (path, folder?), opened when it says yes (open_held).
    std::vector<std::pair<fx::PathStr, bool>> open_held;
    // ...or, asked about the same way, the items "Open with" starts a program
    // for one by one (openwith::one_each), and that program.
    std::vector<fx::PathStr>                  open_with_held;
    openwith::App                             open_with_app;
    bool                             preview = false;   // listing is growing: the read is still running
    std::vector<fx::PathStr>         back, forward;
    SortSpec                         sort;
    uint32_t                         read_gen = 0;      // which read is the current one
    // A read again to compare (resync()) on its way: its number (0: none), and
    // whether another was asked for meanwhile -- one at a time, the last ask
    // run when it ends (a copy of thousands into the folder asked at every batch).
    uint32_t                         resync_running = 0;
    bool                             resync_more    = false;
    uint32_t                         sort_gen = 0;
    std::shared_ptr<std::atomic<bool>> cancel;
    RowModel                         model;
    ui::PaneState                    st;
    // The entry to put the cursor on once the folder is read again (one just
    // made or renamed), and whether its name is then to be typed.
    bool                             closed = false;   // its window closed; kept until the window is gone
    std::vector<std::pair<int, int>> cols;         // the columns after the name: field, width (dp)
    int                              view      = 0;    // 0 details, 1 list, 2 icons
    int                              thumb     = 96;   // the thumbnails' side, dp
    bool                             thumbs_ok = true; // real thumbnails here (the setting, and the kind of drive)
    std::vector<uint8_t>             picked;       // for each row shown, whether it is selected (List and Icons)
    int                              cursor = -1;  // the row the keys are at there
    int                              anchor = -1;  // where a Shift range starts
    int                              slot = -1;    // its number among the open windows (src/session.h)
    session::Geo                     geo;          // where its window is
    int64_t                          total_bytes = 0;   // the status bar's folder total, as say_counts() added it up
    fx::PathStr                      want_name;
    // ...and its whole path, when known: in what a search of the subfolders
    // found, a name alone may be the same name in another folder.
    fx::PathStr                      want_path;
    bool                             want_rename = false;
    // Where the view is scrolled (dp, as the window says it, noteView) and the
    // rows it shows; each folder left keeps its scroll, so going back up to it
    // (Backspace, Up, Back) shows it as it was. `want_scroll` is put back once
    // the folder is read, -1 for none.
    double                           scroll_y   = 0.0;
    int                              view_first = 0;
    int                              view_last  = -1;
    int                              view_span  = 60;     // how many rows (less one) the view showed when last told
    double                           view_unit  = 28.0;   // a row's height (dp), a grid's cell height
    int                              view_cols  = 1;      // rows on one line (a grid's columns)
    // A folder as it was left: its scroll, and the item the keys were on and
    // how far down the view it was (setting nav.return).
    struct Spot
    {
        double       y = 0.0;
        fx::PathStr  name;
        double       offset = 0.0;
        bool         item   = false;
        // The row beside it (before it, so what is above stays put; after it
        // when it was the first), and
        // which side: what tells, coming back, whether the item moved by its
        // own sort value -- then the view goes back to its neighbours.
        fx::PathStr  next;
        int          side = 0;   // +1 after, -1 before, 0 none
        uint64_t     used = 0;   // when it was last left or come back to (scroll_tick)
    };
    std::unordered_map<fx::PathStr,  Spot> scrolls;   // folded path -> how it was left
    uint64_t                         scroll_tick = 0;
    double                           want_scroll = -1.0;
    // A folder gone to: its rows start at the top. Set by navigate(), done
    // (view_to_top) when its rows first replace the folder left's. The view
    // kept the folder left's scroll, and the Flickable sprang back from past
    // the new rows' end -- the list slid down into place.
    bool                             to_top      = false;
    bool                             want_at     = false;   // put want_name `want_offset` down the view
    double                           want_offset = 0.0;
    fx::PathStr                      want_next;          // the item's neighbour when it was left
    int                              want_side = 0;
    dil::TableView*                  table = nullptr;       // the window's details table (set_table)

    // Watching the folder (src/watch.h): changes are applied to the listing as
    // they come; those that come while it is read wait in `pending`.
    watch::Handle                    watcher;
    uint32_t                         watch_gen = 0;
    // Since when everything under the folder is watched with nothing lost: a
    // folder size kept since then is still right (every change under it let it
    // go), so a walk takes it instead of walking again. max(): not so.
    std::chrono::steady_clock::time_point watch_since = std::chrono::steady_clock::time_point::max();
    std::vector<std::shared_ptr<watch::Batch>> pending;
    std::chrono::steady_clock::time_point read_t0;      // FILO_TRACE_TIMING: when read() was asked
    // The window's first showing, held until its first rows are there
    // (dil::windows::hold_first_show): 0 once released.
    int                              show_hold = 0;
    bool                             sorting = false;   // a worker is sorting the listing
    // While it sorts: the entries that came, or whose sort value changed,
    // since it began (commit()) -- its order is right for all the others, so
    // these are put into it when it ends (resort()). It was thrown away and
    // the sort begun again whenever a change came meanwhile: in a folder that
    // changes more often than its sort takes, the new order never showed.
    std::vector<uint32_t>            sort_late;
    // Moved whenever the listing is another whose entries have other numbers
    // (a read, the read's clear, compact()) -- not for writable()'s copy,
    // which keeps them: a sort begun before is of no use to it.
    uint32_t                         listing_epoch = 0;
    // The listing's entries by name (name_hash), made when a change first needs it.
    std::unordered_multimap<uint64_t, uint32_t> by_name;
    const Listing*                   indexed = nullptr;
    // Entries gone (and names written again) since the listing was read: past
    // a share of it, the listing is packed (compact()).
    size_t                           garbage = 0;
    // A watch that ended while its folder is still there is started again, a
    // few times, each wait longer.
    int                              watch_tries = 0;
    dil::TimerHandle                 watch_retry;
    // Moved on every navigate(): a path being checked off the frame thread
    // (go()) is gone to only when the window has not gone elsewhere meanwhile.
    uint32_t                         nav_gen = 0;
    bool                             minimized = false;   // its window is (moved())
    bool                             start_minimized = false;   // its window opens minimised (a session's, or "--min")
    // What the subfolder search found, by path under the folder (found_key),
    // and its `under` folders by name: made when a change on disk first needs
    // them, kept up as results come and go (found_index_ok).
    std::unordered_map<fx::PathStr, uint32_t> found_at;
    std::unordered_map<fx::PathStr,  uint32_t> found_under;
    bool                             found_index_ok = false;

    // Folder sizes (src/sizes.h), added up for this folder's folders.
    bool                             sizes_on = false;
    uint32_t                         size_gen = 0;
    std::shared_ptr<std::atomic<bool>> size_cancel;
    struct SizeDone { fx::PathStr name; int64_t bytes; bool partial; };
    std::vector<SizeDone>            size_ready;   // added up, not yet applied
    dil::TimerHandle                 size_flush;
    std::unordered_map<fx::PathStr, fx::PathStr> size_dirty;    // folded name -> name: changed under it
    // Folders that just came (copied, moved or made here): added up as soon
    // as the change is in the list (size_new_now), not after size_dirty's wait.
    std::vector<fx::PathStr>         size_new;
    // ...handed to one walk at most every kSizeNewMs: a copy pouring folders
    // in brings a batch every 150-600 ms, and each started a walk of its own.
    dil::TimerHandle                 size_new_timer;
    std::chrono::steady_clock::time_point size_new_at;   // when the last such walk began
    dil::TimerHandle                 size_timer;
    struct SizeWalk { bool walking = false; int64_t last_ms = 0; std::chrono::steady_clock::time_point ended; };
    std::unordered_map<fx::PathStr, SizeWalk> size_walks;       // folded name -> its last walk
    // The walks running, each with the names of its roots, steered to the rows
    // on screen first, then the rest in the order shown (steer_sizes).
    struct Steered { std::shared_ptr<sizes::Walk> walk; std::shared_ptr<std::vector<fx::PathStr>> names; };
    std::vector<Steered>             size_steers;
    dil::TimerHandle                 steer_timer;

    // The Hash column (src/hashes.h): the hashes are in the listing (Listing::
    // hashes, in `hash_algo_shown`); the entries asked of the worker and not
    // back yet show "..." (`hash_queued`, entry numbers); `hash_blocked`: the
    // column is on but this kind of drive is not hashed (settings), "-".
    uint32_t                         hash_gen = 0;
    int                              hash_algo_shown = -1;
    bool                             hash_blocked = false;
    std::unordered_set<uint32_t>     hash_queued;
    // Files asked for by hand (Compute hashes, a slow click on a "-"): hashed
    // whatever their size and wherever they are in the list, until they are;
    // by name. `hash_open`: the one whose box opens when its hash comes.
    std::unordered_set<fx::PathStr>  hash_forced;
    fx::PathStr                      hash_open;
    // Names asked again after a read that came back unlike the listing (the
    // file written meanwhile): once each, until the folder is left.
    std::unordered_set<fx::PathStr> hash_retried;
    struct HashDone { fx::PathStr path; int64_t size, mtime; std::string digest; };
    std::vector<HashDone>            hash_ready;   // back from the worker, not yet applied
    dil::TimerHandle                 hash_flush;
    dil::TimerHandle                 hash_timer;
    // The whole ask made again at the next hash_view (anything but a scroll
    // sets it): sorted by hash, a scroll only puts the rows come into view
    // first (hashes::want_front), the rest of the folder still asked.
    bool                             hash_full = true;
    // Copy hash reading files (hashes::many): cancelled by another Copy hash,
    // the status bar's Cancel, or the window closed; its note kept up meanwhile.
    std::shared_ptr<hashes::Many>    hash_copy;
    dil::TimerHandle                 hash_copy_tick;

    // A device's folder (src/mtp.h): the next read asks the device anew (F5),
    // not what the engine keeps; and the device's changes, gathered a moment.
    bool                             mtp_fresh = false;
    dil::TimerHandle                 mtp_soon;
    // resync_device() one at a time (as resync() is): the one running's token,
    // whether another was asked for meanwhile, and whether that one is an F5.
    uint32_t                         mtp_resync_running = 0;
    bool                             mtp_resync_more    = false;
    bool                             mtp_resync_fresh   = false;
    // A phone asked for by the shell's path before it was open: gone to when it is.
    fx::PathStr                      shell_device;
    // A listing go() already made on its way here (a server's shares, asked to
    // see whether it is there): the next read() takes it instead of asking the
    // network again. Used once.
    std::shared_ptr<Listing>         pre_listed;

    // Drag and drop (src/dnd.h): the DIL window it is shown in, and where a
    // drop over it would go now.
    const void*                      window = nullptr;
    fx::PathStr                      drop_to;
    bool                             drop_pin = false;   // over the tree's Pinned heading

    // The details table takes the rows told to the model (inserted, removed,
    // started again) only at its next frame: until then its selection and its
    // current row are in the rows as they were. What was told since it last
    // took them is kept (row_log), so its selection can be read in the rows as
    // they are now (table_selection); and what is to be selected once it has
    // taken them is handed to it (arm_selection) -- then that is the selection.
    struct RowOp { uint8_t kind; int first; int last; };   // 0 inserted, 1 removed, 2 started again
    std::vector<RowOp>               row_log;
    bool                             told = false;       // something was told since the table last took its notices...
    uint32_t                         told_serial = 0;    // ...when its model_serial() was this
    bool                             armed = false;
    std::vector<std::pair<int, int>> armed_runs;
    int                              armed_current = -1;

    // Items just pasted, dropped or extracted here (jobs' `made`): selected
    // once the list has them, or what of them it has when want_many_due passes.
    std::vector<fx::PathStr>         want_many;          // their names (looked up by the name index: try_many)
    std::chrono::steady_clock::time_point want_many_due;
    // want_name set for an item Filo made: forgotten when the list has not
    // shown it by then (a filter hides it), so it does not take the selection
    // minutes later.
    bool                             want_timed = false;
    std::chrono::steady_clock::time_point want_due;
    // What the delete question was asked about (hold_remove).
    std::vector<fx::PathStr>         remove_held;

    // The List view's column width is worked out again only when the rows
    // shown changed since (every notice sets this), not at every count.
    bool                             width_dirty = true;
    // The listing's folders (entry numbers), for the status bar's total of
    // their sizes: made again when the listing is another, grows or shrinks,
    // or an entry turned from a file into a folder or back.
    std::vector<uint32_t>            dir_index;
    const Listing*                   dir_index_of = nullptr;
    size_t                           dir_index_n  = 0;
    bool                             dir_index_dirty = true;
    // When the watch was last started: one that held a while is counted as
    // having held, and its next failure starts the retries again.
    std::chrono::steady_clock::time_point watch_started;
    // The watch's batches that came while the subfolder search was walking:
    // gone ones were applied at once, new ones wait for the walk's end (it
    // may have passed their folder already) -- then all are applied again in
    // order (apply_found is idempotent for what is there already).
    std::vector<std::shared_ptr<watch::Batch>> found_late;
};

std::unordered_map<int, std::unique_ptr<Pane>> g_panes;
int                                            g_next_pane = 1;
dil::VecModel<ui::DriveRow>                    g_drives;
dil::VecModel<ui::FileRow>                     g_no_rows;
ui::PaneState                                  g_no_state;
int                                            g_front = 0;   // the pane of the window used last
// The last window was closed with "finish in the background": Filo stays, with
// the progress window, until its jobs are done (close_pane(), jobs' on_idle).
bool                                           g_background = false;
// "Calculate folder sizes on this storage" walks running: storage root
// (mtp::path_of) -> its cancel (set when the device goes or Filo ends).
std::unordered_map<fx::PathStr, std::shared_ptr<std::atomic<bool>>> g_storage_walks;
dil::TimerHandle                               g_drives_soon;
// The Recycle Bin changed (the system says so, bin_changed()): the
// windows showing it read it again -- a place has no watch of its own.
dil::TimerHandle                               g_bin_soon;
// What Filo cut to the clipboard (folded paths), while the clipboard still
// holds it (its sequence number is g_cut_serial): those rows are drawn dimmed.
std::unordered_set<fx::PathStr>                g_cut;
// The rows last dragged out of a window (only where os::caps().dilDrops): what drop_here() drops.
std::vector<fx::PathStr>                       g_dragged;
uint32_t                                       g_cut_serial = 0;

// The list shows what a walk of the subfolders found, not the folder.
// (A phone's folder too: its walk goes through Filo's engine, which keeps it.)
// Not the device's own page (its storages, or the devices): the filter only
// narrows those rows there, as in any other place -- its walk had nowhere to go.
// "\\server": a computer on the network, not a folder -- what it lists is its
// shares (enumerate_shares), each opened as "\\server\share".
bool is_server(const fx::PathStr& p)
{
    return fx::kDrivePaths && p.size() > 2 && p[0] == fx::kSep && p[1] == fx::kSep && p[2] != FX_T('?') && p[2] != FX_T('.') &&
           p.find(fx::kSep, 2) == fx::PathStr::npos;
}

// Whether items of folder `dir` can be marked (src/marks.h): a disk's folder,
// a share's too -- not a phone's or a camera's, a place the shell shows, a
// server's list of shares or the Recycle Bin.
bool markable(const fx::PathStr& dir)
{
    return !dir.empty() && !mtp::is_mtp(dir) && !shellfolder::is_shell(dir) && !is_server(dir) && !bin::in_bin(dir);
}

// ---- the taskbar button's own menu (src/bridge_os.h jump_list) ----------------------
// The pinned folders and the newest of the recent ones that a "filo <folder>"
// opens: a disk's or a share's, not a phone's or a place of the shell's.
// Written when the lists it shows changed (session::on_changed) or the
// setting ui.jumpList did. Not by a Filo named with --instance: the list is
// kept by the exe's path, and it would write over the one in use.
bool                     g_named_instance = false;
bool                     g_jump_sent      = false;   // the two below are what the button shows
std::vector<fx::PathStr> g_jump_pins, g_jump_recent;

void jump_list_follow()
{
    if (!os::caps().jumpList || g_named_instance)
        return;
    constexpr size_t         kMost = 20;
    std::vector<fx::PathStr> pins, recent;
    if (cfg::b("ui.jumpList")) {
        for (const fx::PathStr& f : session::pins())
            if (markable(f) && pins.size() < kMost)
                pins.push_back(f);
        for (const fx::PathStr& f : session::recents())
            if (markable(f) && recent.size() < kMost)
                recent.push_back(f);
    }
    if (!g_jump_sent) {
        g_jump_sent = true;
        // Switched off before this Filo started: its list was taken away then.
        if (pins.empty() && recent.empty())
            return;
    } else if (pins == g_jump_pins && recent == g_jump_recent) {
        return;
    }
    g_jump_pins   = pins;
    g_jump_recent = recent;
    sys::jump_list(pins, recent);
}

// The marks file came in (marks::load_async): the windows' rows read again.
void marks_loaded();

using sys::enumerate_shares;

// Whether new items can be made in `path` and items pasted or dropped into it:
// a folder of a disk or of a device's storage -- not This PC, the drive tiles,
// Network or another place the shell shows, the Recycle Bin, or a server's
// list of shares.
bool can_make_in(const fx::PathStr& path)
{
    if (mtp::is_mtp(path)) {
        mtp::Where w;
        return mtp::split(path, w) && w.storage != 0;
    }
    return !path.empty() && !shellfolder::is_shell(path) && !bin::in_bin(path) && !is_server(path);
}

bool searchable(const fx::PathStr& path)
{
    if (!mtp::is_mtp(path))
        return !shellfolder::is_shell(path) && !is_server(path);
    mtp::Where w;
    return mtp::split(path, w) && w.storage != 0;
}
bool deep_view(const Pane& p) { return p.deep && !p.filter.empty() && p.found && searchable(p.path); }

const Listing& shown(const Pane& p) { return deep_view(p) ? *p.found : *p.listing; }

// What entry `index` of `l` is opened by: its path, or for a place the shell
// shows what the shell said.
fx::PathStr folder_of(const Pane& p, const Listing& l, uint32_t index);
fx::PathStr join(const fx::PathStr& dir, const fx::Char* name, int len);
fx::PathStr leaf_name(const fx::PathStr& path);
// A device's files copied to be opened (open_device_file): where, and their cleaning.
fx::PathStr  device_temp_root();
bool         remove_folder_tree(const fx::PathStr& dir);
void         clean_device_temps();
// The copies another program's paste of a phone's items made (devclip): kept
// while the clipboard holds them, removed a while after it no longer does.
void         keep_clip_copy(const fx::PathStr& folder);
void         keep_clip_copies_pruned();
fx::PathStr  entry_path(const Pane& p, const Listing& l, uint32_t index)
{
    if (index < l.paths.size())
        return l.paths[index];
    const Entry& e = l.entries[index];
    return join(folder_of(p, l, index), l.name(e), e.len);
}

// The folder entry `index` of `l` is in: the listing's own, or under it for
// what a walk found.
fx::PathStr folder_of(const Pane& p, const Listing& l, uint32_t index)
{
    fx::PathStr dir = l.dir.empty() ? p.path : l.dir;
    if (!l.in.empty() && !l.under[l.in[index]].empty()) {
        if (dir.back() != fx::kSep)
            dir += fx::kSep;
        dir += l.under[l.in[index]];
    }
    return dir;
}

Pane* find(int pane)
{
    const auto it = g_panes.find(pane);
    return it == g_panes.end() ? nullptr : it->second.get();
}

// ---- what was cut ---------------------------------------------------------------

bool cut_has(const fx::PathStr& path)
{
    if (g_cut.empty())
        return false;
    fx::PathStr k = path;
    fold(k);
    return g_cut.count(k) != 0;
}

// What is cut changed: every window's rows are made again (their dimming).
void cut_changed()
{
    for (auto& it : g_panes) {
        Pane& p = *it.second;
        if (p.closed || p.order.empty())
            continue;
        p.model.forget();
        p.model.changed(0, (int)p.order.size() - 1);
    }
    ui::Fx::set_hasCut(!g_cut.empty());
}

// `paths` to the clipboard, copied or cut; the cut ones are remembered while
// the clipboard holds them.
void clip_these(const std::vector<fx::PathStr>& paths, bool cut)
{
    const bool had = !g_cut.empty();
    // A phone's items: virtual files for other programs, Filo's own format for Filo.
    if (!paths.empty() && mtp::is_mtp(paths[0])) {
        // Refused (another program held the clipboard throughout): said, and
        // nothing is marked cut -- the clipboard still has what it had.
        if (!devclip::to_clipboard(paths, cut)) {
            note(g_front, "Could not put them on the clipboard: another program is holding it. Try again.", 5000);
            return;
        }
        keep_clip_copies_pruned();   // (the copy for the item put there before may now go)
    } else if (!ops::clip_set(paths, cut)) {
        // As for a phone's items: said, and nothing marked cut -- it dimmed
        // the rows while the clipboard kept what another program put there.
        note(g_front, "Could not put them on the clipboard: another program is holding it. Try again.", 5000);
        return;
    }
    g_cut.clear();
    if (cut)
        for (fx::PathStr k : paths) {
            fold(k);
            g_cut.insert(std::move(k));
        }
    g_cut_serial = ops::clip_serial();
    if (had || cut)
        cut_changed();
}

// ---- the details table's selection, across the rows told to it -------------------

using Runs = std::vector<std::pair<int, int>>;   // rows [first, last], in order

// Whether the table has yet to take rows told to the model. Once it has, what
// was kept for meanwhile is dropped.
bool table_behind(Pane& p)
{
    if (p.table && p.told && p.table->model_serial() == p.told_serial)
        return true;
    p.told  = false;
    p.armed = false;
    p.row_log.clear();
    return false;
}

void log_rows(Pane& p, uint8_t kind, int first, int last)
{
    if (!p.table)
        return;
    table_behind(p);
    // Started again, or more than is worth following: the table's selection
    // goes with its rows (a reset), or is left to the table (too many).
    if (kind == 2 || p.row_log.size() >= 512) {
        p.row_log.clear();
        p.armed = false;
        p.table->forget_select_after_model();
        kind = 2;
    }
    p.row_log.push_back({ kind, first, last });
    p.told        = true;
    p.told_serial = p.table->model_serial();
}

void rows_inserted(Pane& p, int first, int last)
{
    if (last < first)
        return;
    p.width_dirty = true;
    log_rows(p, 0, first, last);
    p.model.ModelBase::inserted(first, last);
}

void rows_removed(Pane& p, int first, int last)
{
    if (last < first)
        return;
    p.width_dirty = true;
    log_rows(p, 1, first, last);
    p.model.ModelBase::removed(first, last);
}

// The rows shown are now the folder gone to's (navigate()): the view at the
// top. A scroll come back to (try_focus, after this) is said after it, and wins.
void view_to_top(Pane& p)
{
    if (!p.to_top)
        return;
    p.to_top          = false;
    p.st.focusRow     = -1;
    p.st.focusRename  = false;
    p.st.focusKeep    = false;
    p.st.focusScroll  = 0.0;
    ++p.st.focusSerial;
}

void rows_reset(Pane& p)
{
    p.width_dirty = true;
    log_rows(p, 2, 0, 0);
    p.model.ModelBase::reset();
}

// Rows `rows` drawn again: told in order, a run of rows one notice. Told in
// the order a hash map holds them, 10,000 folder sizes arriving at once were
// 10,000 notices that could not merge, past the 4,096 a frame a view takes
// one by one -- a reset of the list, which lost the row the keys were on.
void rows_changed(Pane& p, std::vector<int>& rows)
{
    std::sort(rows.begin(), rows.end());
    for (size_t k = 0; k < rows.size();) {
        const int first = rows[k];
        int       last  = first;
        while (++k < rows.size() && rows[k] <= last + 1)
            last = rows[k];
        p.model.changed(first, last);
    }
}

// `runs` and `current`, rows before the notices of `log`, as rows after them.
// A row that came inside a run is not of it.
void map_runs(const std::vector<Pane::RowOp>& log, Runs& runs, int& current)
{
    Runs out;
    for (const Pane::RowOp& op : log) {
        if (op.kind == 2) {
            runs.clear();
            current = -1;
            continue;
        }
        const int k = op.last - op.first + 1;
        out.clear();
        if (op.kind == 0) {
            for (const std::pair<int, int>& r : runs) {
                if (r.first >= op.first)
                    out.push_back({ r.first + k, r.second + k });
                else if (r.second >= op.first) {
                    out.push_back({ r.first, op.first - 1 });
                    out.push_back({ op.first + k, r.second + k });
                } else
                    out.push_back(r);
            }
            if (current >= op.first)
                current += k;
        } else {
            for (const std::pair<int, int>& r : runs) {
                if (r.second < op.first)
                    out.push_back(r);
                else if (r.first > op.last)
                    out.push_back({ r.first - k, r.second - k });
                else {
                    if (r.first < op.first)
                        out.push_back({ r.first, op.first - 1 });
                    if (r.second > op.last)
                        out.push_back({ op.first, r.second - k });
                }
            }
            if (current > op.last)
                current -= k;
            else if (current >= op.first)
                current = -1;
        }
        runs.swap(out);
    }
}

// The details table's selected rows and its current row, as rows of p.order
// now -- also while the table has yet to take what was told to it.
void table_selection(Pane& p, Runs& runs, int& current)
{
    runs.clear();
    current = -1;
    if (!p.table)
        return;
    if (!table_behind(p)) {
        p.table->selected_row_ranges(runs);
        current = p.table->current_row();
    } else {
        if (p.armed) {
            runs    = p.armed_runs;
            current = p.armed_current;
        } else {
            p.table->selected_row_ranges(runs);
            current = p.table->current_row();
        }
        map_runs(p.row_log, runs, current);
    }
    const int n = (int)p.order.size();
    size_t    w = 0;
    for (std::pair<int, int> r : runs) {
        r.first  = r.first < 0 ? 0 : r.first;
        r.second = r.second >= n ? n - 1 : r.second;
        if (r.first <= r.second)
            runs[w++] = r;
    }
    runs.resize(w);
    if (current >= n)
        current = -1;
}

// The details table's selection is `runs` and its current row `current` (-1:
// left alone), rows of p.order now: at once, or as it takes what it was told.
void arm_selection(Pane& p, const Runs& runs, int current)
{
    if (!p.table)
        return;
    if (table_behind(p)) {
        p.table->select_rows_after_model(runs, current >= 0 ? current : -2);
        p.armed         = true;
        p.armed_runs    = runs;
        p.armed_current = current;
        p.row_log.clear();
    } else {
        p.table->select_row_ranges(runs);
        if (current >= 0)
            p.table->set_current_cell(current, 0);
    }
}

// ---- the selection, by entry, across a list made anew ----------------------------

void say_picked(Pane& p);
void repaint(Pane& p, int first, int last);

const uint32_t kNoEntry = 0xFFFFFFFFu;

// What is selected and where the keys are, as entries of the listing shown
// (not rows): what a list made anew -- the end of a long read, of a search of
// the subfolders, a new sort -- selects again (restore_selection). Those ends
// cleared it: what was picked while "Reading..." or "looking..." was lost.
struct Held
{
    std::vector<uint32_t> entries;
    uint32_t              current = 0xFFFFFFFFu;
    uint32_t              anchor  = 0xFFFFFFFFu;
    bool                  in_view = false;   // the row under the keys was on screen
    bool                  quiet   = false;   // the rows did not move: nothing to put in view
    bool                  any() const { return !entries.empty() || current != 0xFFFFFFFFu; }
};

Held hold_selection(Pane& p)
{
    Held      h;
    Runs      runs;
    int       current = -1, anchor = -1;
    const int n       = (int)p.order.size();
    if (p.view == 0)
        table_selection(p, runs, current);
    else {
        current = p.cursor;
        anchor  = p.anchor;
        for (int r = 0; r < n && r < (int)p.picked.size(); ++r)
            if (p.picked[(size_t)r]) {
                if (!runs.empty() && runs.back().second + 1 == r)
                    runs.back().second = r;
                else
                    runs.push_back({ r, r });
            }
    }
    for (const std::pair<int, int>& r : runs)
        for (int row = r.first; row <= r.second && row < n; ++row)
            h.entries.push_back(p.order[(size_t)row]);
    if (current >= 0 && current < n) {
        h.current = p.order[(size_t)current];
        h.in_view = current >= p.view_first && current <= p.view_last;
    }
    if (anchor >= 0 && anchor < n)
        h.anchor = p.order[(size_t)anchor];
    return h;
}

// `h` selected again in the rows as they are now (entries no longer shown
// are left out); the row under the keys kept in view when it was.
void restore_selection(Pane& p, const Held& h)
{
    if (!h.any())
        return;
    size_t most = 0;
    for (uint32_t e : p.order)
        most = std::max(most, (size_t)e + 1);
    std::vector<uint8_t> mark(most, 0);
    for (uint32_t e : h.entries)
        if (e < most)
            mark[e] = 1;
    Runs runs;
    int  current = -1, anchor = -1;
    for (int r = 0; r < (int)p.order.size(); ++r) {
        const uint32_t e = p.order[(size_t)r];
        if (mark[e]) {
            if (!runs.empty() && runs.back().second + 1 == r)
                runs.back().second = r;
            else
                runs.push_back({ r, r });
        }
        if (e == h.current)
            current = r;
        if (e == h.anchor)
            anchor = r;
    }
    if (p.view == 0) {
        if (!runs.empty() || current >= 0)
            arm_selection(p, runs, current);
    } else {
        p.picked.assign(p.order.size(), 0);
        for (const std::pair<int, int>& r : runs)
            for (int row = r.first; row <= r.second; ++row)
                p.picked[(size_t)row] = 1;
        p.cursor = current;
        p.anchor = anchor >= 0 ? anchor : current;
        if (!h.in_view)
            p.st.cursor = p.cursor;   // (no cursorSerial: the view is not carried to it)
        say_picked(p);
        repaint(p, 0, (int)p.order.size() - 1);
    }
    if (current >= 0 && h.in_view && !h.quiet) {
        p.st.focusRow    = current;
        p.st.focusRename = false;
        p.st.focusScroll = -1.0;
        p.st.focusKeep   = true;
        ++p.st.focusSerial;
    }
}

// The rows told to start again where they are (another column shown, moved,
// the folder's columns reset): the same rows, the same selection.
void rows_again(Pane& p)
{
    Held held  = hold_selection(p);
    held.quiet = true;
    p.model.forget();
    rows_reset(p);
    restore_selection(p, held);
}

// ---- text ----------------------------------------------------------------------

// 1234567 as "1,234,567".
std::string grouped(int64_t n)
{
    // (The sign is not a digit: -123 was "-,123".)
    std::string digits = std::to_string(n), out;
    const size_t sign = !digits.empty() && digits[0] == '-' ? 1 : 0;
    for (size_t k = 0; k < digits.size(); ++k) {
        if (k > sign && (digits.size() - k) % 3 == 0)
            out += ',';
        out += digits[k];
    }
    return out;
}

bool g_plain_icons = false;   // "list.icons" is plain glyphs
bool g_own_icons   = true;    // "list.ownIcons"
int g_size_format = 0;   // "list.sizeFormat": adaptive, kilobytes, bytes
int g_date_format = 0;   // "list.dateFormat": ISO, the system's short
// Read where every row is made and every entry matched: kept here by
// push_settings() (each cfg::b() is a lookup by a key made into a string).
int      g_watch_mode = 0;     // "watch.mode": a handle of its own, the drive's root, the change journal
bool     g_watch_mode_read = false;
bool     g_show_ext  = true;   // "list.showExtensions"
uint32_t g_hide_mask = 0;      // the attributes of what the list leaves out (hidden_mask())

// `format`: "list.sizeFormat" (a worker passes the one it was given: the
// frame thread writes g_size_format).
std::string format_size_as(int64_t bytes, int format)
{
    char b[48];
    if (format == 1)
        return grouped((bytes + 1023) / 1024) + " KB";
    if (format == 2)
        return grouped(bytes);
    if (bytes < 1024) {
        std::snprintf(b, sizeof b, "%lld B", (long long)bytes);
        return b;
    }
    static const char* const units[] = { "KB", "MB", "GB", "TB", "PB" };
    double v = (double)bytes / 1024.0;
    int    u = 0;
    // The unit and the decimals by the value as it will be written: 1023.6 KB
    // read "1024 KB" (not "1.00 MB"), and 9.996 MB "10.00 MB".
    while (std::round(v) >= 1024.0 && u < 4) {
        v /= 1024.0;
        ++u;
    }
    const char* form = std::round(v * 100.0) / 100.0 < 10.0 ? "%.2f %s" : std::round(v * 10.0) / 10.0 < 100.0 ? "%.1f %s" : "%.0f %s";
    std::snprintf(b, sizeof b, form, v, units[u]);
    return b;
}

std::string format_size(int64_t bytes) { return format_size_as(bytes, g_size_format); }

std::string format_time(int64_t ticks)
{
    if (ticks <= 0)
        return std::string();
    // (As it was on that date: utc_to_local, the zone's rules for that year.)
    os::DateTime local;
    if (!os::utc_to_local(ticks, local))
        return std::string();
    if (g_date_format == 1) {
        std::string said;
        if (os::short_date_time(local, said))
            return said;
    }
    char b[32];
    std::snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d", local.year, local.month, local.day, local.hour, local.minute);
    return b;
}

// "PNG File", "File folder": the shell's name for a kind of file, asked once an
// extension. USEFILEATTRIBUTES: the file itself is never touched.
// Wide, for sorting by Type (listing.h set_type_names): asked from the
// frame thread and from the workers that sort, so behind a lock; each name
// is made once and never moves (a node of the map), so a pointer to it stays.
struct TypeName
{
    fx::PathStr  wide;
    std::string  utf8;
};
std::mutex                                g_types_m;
std::unordered_map<fx::PathStr, TypeName> g_types;

const TypeName& type_entry(const fx::Char* ext, int len, bool dir)
{
    fx::PathStr key = dir ? fx::PathStr(FX_T("/")) : fx::PathStr(ext, (size_t)len);
    for (fx::Char& c : key)
        if (c >= FX_T('A') && c <= FX_T('Z'))
            c = (fx::Char)(c - FX_T('A') + FX_T('a'));
    {
        std::lock_guard<std::mutex> lock(g_types_m);
        const auto it = g_types.find(key);
        if (it != g_types.end())
            return it->second;
    }
    fx::PathStr name = sys::type_name(key, dir);
    if (name.empty())
        name = dir ? FX_T("File folder") : FX_T("File");
    std::lock_guard<std::mutex> lock(g_types_m);
    TypeName t;
    t.utf8 = narrow(name);
    t.wide = std::move(name);
    return g_types.emplace(std::move(key), std::move(t)).first->second;   // (another thread's, if it came first)
}

const fx::PathStr& type_name_wide(const fx::Char* ext, int len, bool dir) { return type_entry(ext, len, dir).wide; }

const std::string& type_name(const fx::Char* ext, int len, bool dir) { return type_entry(ext, len, dir).utf8; }

std::string error_text(uint32_t code)
{
    const fx::PathStr words = os::error_words(code);
    return words.empty() ? "Error " + std::to_string(code) : narrow(words);
}

// ---- paths ---------------------------------------------------------------------

bool is_root(const fx::PathStr& p)
{
    if (!fx::kDrivePaths)
        return p.size() == 1 && p[0] == fx::kSep;   // "/"
    if (p.size() == 3 && (fx::kDrivePaths && p[1] == FX_T(':')) && p[2] == fx::kSep)
        return true;
    if (p.compare(0, 2, FX_T("\\\\")) == 0) {   // "\\server\share"
        const size_t share = p.find(fx::kSep, 2);
        return share == fx::PathStr::npos || p.find(fx::kSep, share + 1) == fx::PathStr::npos;
    }
    return false;
}

// `read` (a disk folder's listing) run while nothing holds the folder's place
// off: under a folder Filo is renaming, moving or deleting right now, or on a
// drive being ejected (watch::hold_off / hold_drive), it waits until that is
// over -- the window says "Reading..." meanwhile -- or until `cancel`. Its
// handle there made Windows refuse the rename or the eject. (A hold lasts
// from a job's first folder renamed or removed to its end; a drive's until it
// went or stayed.) On a worker.
// (Two seconds at most -- what hold_off() itself waits -- then read anyway: a
// job on Windows' engine holds from its start to its end, its questions and
// pauses too, and a window opened or refreshed under what it moves said
// "Reading..." for all of that. A listing's handle lives for milliseconds;
// the worst it does is one refused rename, which the engine says.)
template <typename F>
void read_unheld(const fx::PathStr& dir, const std::atomic<bool>& cancel, F read)
{
    for (int waited = 0;; waited += 100) {
        {
            const watch::Reading reading(dir);
            if (reading.ok() || waited >= 2000) {
                read();
                return;
            }
        }
        if (cancel.load())
            return;
        os::sleep_ms(100);
    }
}

// As typed or handed over: %VARS% expanded, made absolute, forward slashes
// turned, no trailing separator except a drive's. A relative path ("sub",
// "..\x", "\Windows") is taken from `base` (the folder a window shows) when
// one is given -- else from Filo's own current folder, which nobody sees.
//
// `typed` false: a path handed over whole -- the command line, another Filo,
// the system's "open", a link's target. On Windows it is read as a typed one
// always was (no name there ends in a space or holds a quote, and a "%" pair
// is a variable wherever it is written). Where a name is any bytes at all it
// is taken as it is: a folder called "Backup " lost its space, one called
// "$USER files" became the user's name, and neither was found.
fx::PathStr clean_path(const fx::PathStr& in, const fx::PathStr& base = fx::PathStr(), bool typed = true)
{
    fx::PathStr s = in;
    const bool  as_typed = typed || fx::kDrivePaths;
    if (as_typed) {
        while (!s.empty() && (s.back() == FX_T(' ') || s.back() == FX_T('"')))
            s.pop_back();
        size_t lead = 0;
        while (lead < s.size() && (s[lead] == FX_T(' ') || s[lead] == FX_T('"')))
            ++lead;
        s.erase(0, lead);
    }
    if (s.empty() || shellfolder::is_shell(s))
        return s;
    // (Where a path starts at "/": "~" and "$HOME", as a shell writes them.)
    if (as_typed &&
        (s.find(FX_T('%')) != fx::PathStr::npos || (!fx::kDrivePaths && (s[0] == FX_T('~') || s.find(FX_T('$')) != fx::PathStr::npos))))
        os::expand_env(s);
    // "\\?\C:\x", "\\?\UNC\server\share": the plain path (long_path puts the
    // prefix back where the disk is asked) -- kept, it was cut into the crumbs
    // "\\?", "C:", "x" and taken for a share's root.
    if (s.compare(0, 8, FX_T("\\\\?\\UNC\\")) == 0)
        s = FX_T("\\\\") + s.substr(8);
    else if (s.compare(0, 4, FX_T("\\\\?\\")) == 0 && s.size() >= 6 && s[5] == FX_T(':'))
        s.erase(0, 4);
    if (fx::kDrivePaths && s.size() == 2 && s[1] == FX_T(':'))
        s += fx::kSep;
    if (!base.empty() && !shellfolder::is_shell(base) && !s.empty() && !(fx::kDrivePaths && s.size() >= 2 && s[1] == FX_T(':'))) {
        const bool rooted = s[0] == fx::kSep || s[0] == FX_T('/');
        const bool unc    = fx::kDrivePaths && s.size() >= 2 && rooted && (s[1] == fx::kSep || s[1] == FX_T('/'));
        if (!rooted) {
            s = join(base, s.data(), (int)s.size());
        } else if (!unc) {
            // "\Windows": on the base's own drive (or share).
            fx::PathStr root;
            if (!fx::kDrivePaths)
                ;   // "/etc": from the one root there is
            else if (base.size() >= 2 && (fx::kDrivePaths && base[1] == FX_T(':')))
                root = base.substr(0, 2);
            else if (base.compare(0, 2, FX_T("\\\\")) == 0) {
                const size_t server = base.find(fx::kSep, 2);
                const size_t share  = server == fx::PathStr::npos ? server : base.find(fx::kSep, server + 1);
                root                = base.substr(0, share);
            }
            s = root + s;
        }
    }
    // (Left as it is when the system cannot say.)
    {
        fx::PathStr full = os::full_path(s);
        if (!full.empty())
            s = std::move(full);
    }
    while (s.size() > 1 && s.back() == fx::kSep && !is_root(s))
        s.pop_back();
    // "\\server\" (is_root takes it for a share's root): the server.
    if (s.size() > fx::kRootLen && s.back() == fx::kSep && is_server(s.substr(0, s.size() - 1)))
        s.pop_back();
    return s;
}

fx::PathStr parent_of(const fx::PathStr& p)
{
    if (is_root(p))
        return fx::PathStr();
    const size_t cut = p.find_last_of(fx::kSep);
    if (cut == fx::PathStr::npos)
        return fx::PathStr();
    fx::PathStr up = p.substr(0, cut);
    if (!fx::kDrivePaths) {
        if (up.empty())
            up += fx::kSep;   // "/home" is in "/"
    } else if (up.size() == 2 && (fx::kDrivePaths && up[1] == FX_T(':')))
        up += fx::kSep;
    return up;
}

fx::PathStr join(const fx::PathStr& dir, const fx::Char* name, int len)
{
    fx::PathStr p = dir;
    if (!p.empty() && p.back() != fx::kSep)
        p += fx::kSep;
    p.append(name, (size_t)len);
    return p;
}

// Whether Overview (the drives as tiles, This PC's first row) is on.
bool overview_on() { return cfg::b("tree.overview"); }

// What is above every drive: Overview, or This PC when Overview is off --
// nothing ("") where the system has no such place and Overview is off.
fx::PathStr top_place()
{
    if (overview_on())
        return fx::PathStr(shellfolder::kOverview);
    return os::caps().shellPlaces ? fx::PathStr(shellfolder::kThisPC) : fx::PathStr();
}

// Where Up goes from `p`: a folder's parent; from a drive, Overview (This PC
// when Overview is off); from a place the shell shows, the place it is in.
// "" when there is nowhere.
fx::PathStr up_of(const fx::PathStr& p)
{
    // A device's folder: its parent; from its top, where the drives are.
    if (mtp::is_mtp(p)) {
        const fx::PathStr up = mtp::up(p);
        if (!up.empty())
            return up;
        return top_place();
    }
    if (shellfolder::is_shell(p)) {
        if (p == shellfolder::kThisPC || p == shellfolder::kOverview)
            return fx::PathStr();
        const fx::PathStr up = shellfolder::parent(p);
        return up.empty() ? fx::PathStr(shellfolder::kThisPC) : up;
    }
    const fx::PathStr up = parent_of(p);
    if (!up.empty())
        return up;
    // A server: Network. A share's root: its server's shares.
    if (is_server(p))
        return fx::PathStr(shellfolder::kNetwork);
    if (p.compare(0, 2, FX_T("\\\\")) == 0 && p.size() > 2 && p[2] != FX_T('?') && p[2] != FX_T('.')) {
        const size_t cut = p.find(fx::kSep, 2);
        if (cut != fx::PathStr::npos && cut > 2)
            return p.substr(0, cut);
    }
    return top_place();
}

// "D:", "dev", "project"; on a share, the server and the share are
// crumbs of their own: "\\server", "share", ... (joined with '\' they give
// the path back: go_crumb).
std::vector<fx::PathStr> crumbs_of(const fx::PathStr& p)
{
    std::vector<fx::PathStr> out;
    size_t at = 0;
    // Where there is one tree: its root is the first crumb, "/".
    if (!fx::kDrivePaths) {
        if (!p.empty() && p[0] == fx::kSep)
            out.push_back(fx::PathStr(1, fx::kSep));
    } else if (p.compare(0, 2, FX_T("\\\\")) == 0) {
        const size_t server = p.find(fx::kSep, 2);
        out.push_back(p.substr(0, server));
        if (server == fx::PathStr::npos)
            return out;
        at = server + 1;
    }
    while (at <= p.size()) {
        const size_t next = p.find(fx::kSep, at);
        const fx::PathStr part = p.substr(at, next == fx::PathStr::npos ? next : next - at);
        if (!part.empty())
            out.push_back(part);
        if (next == fx::PathStr::npos)
            break;
        at = next + 1;
    }
    return out;
}

// A typed path in the letters the disk has it in: "c:\windows" is "C:\Windows".
// Each part is looked up where it is (no link is followed, as a final path
// name would); a part that is not there is kept as typed.
fx::PathStr real_case(const fx::PathStr& p)
{
    if (shellfolder::is_shell(p))
        return p;
    const std::vector<fx::PathStr> parts = crumbs_of(p);
    if (parts.empty())
        return p;
    fx::PathStr out = parts[0];
    if (out.size() == 2 && (fx::kDrivePaths && out[1] == FX_T(':'))) {
        if (out[0] >= FX_T('a') && out[0] <= FX_T('z'))
            out[0] = (fx::Char)(out[0] - FX_T('a') + FX_T('A'));
        out += fx::kSep;
    }
    for (size_t i = 1; i < parts.size(); ++i) {
        if (out.back() != fx::kSep)
            out += fx::kSep;
        fx::PathStr spelled;
        out += os::spelled_name(long_path(out + parts[i]), spelled) ? spelled : parts[i];
    }
    return out;
}

// ---- a pane's state ------------------------------------------------------------

void say_place(Pane& p)
{
    // A place the shell shows goes by the name it shows, as one crumb.
    const bool                      place  = shellfolder::is_shell(p.path);
    // A device's folder: the device's name, then its folders, each a crumb.
    const bool                      device = mtp::is_mtp(p.path);
    // (Asked on a worker: a phone or a computer on the network answers after
    // seconds. Until then its last part; the windows hear when it arrives.)
    const fx::PathStr               shown_as = device ? mtp::display(p.path) : place ? shellfolder::name_soon(p.path) : p.path;
    p.st.path = narrow(shown_as);
    std::vector<fx::PathStr>        crumbs;
    p.crumb_paths.clear();
    if (device) {
        for (const auto& c : mtp::crumbs(p.path)) {
            crumbs.push_back(c.first);
            p.crumb_paths.push_back(c.second);
        }
    } else if (place) {
        crumbs.push_back(shown_as);
        p.crumb_paths.push_back(p.path);
    } else {
        // Each crumb goes to the path up to it: "D:" to "D:\".
        crumbs = crumbs_of(p.path);
        fx::PathStr to;
        for (size_t i = 0; i < crumbs.size(); ++i) {
            if (i > 0 && to.back() != fx::kSep)   // ("/" is its own separator)
                to += fx::kSep;
            to += crumbs[i];
            p.crumb_paths.push_back(to.size() == 2 && (fx::kDrivePaths && to[1] == FX_T(':')) ? to + fx::kSep : to);
        }
    }
    p.st.crumbs.clear();
    for (const fx::PathStr& c : crumbs)
        p.st.crumbs.push_back(narrow(c));
    p.st.title      = is_root(p.path) || crumbs.empty() ? p.st.path : narrow(crumbs.back());
    p.st.canBack    = !p.back.empty();
    p.st.canForward = !p.forward.empty();
    // Everything but This PC has somewhere above it (a place the shell gives no
    // parent for goes up to This PC): known without asking the shell.
    p.st.canUp      = device || !(place && (p.path == shellfolder::kThisPC || p.path == shellfolder::kOverview));
    p.st.overview   = p.path == shellfolder::kOverview;
    p.st.onDevice   = device;
    p.st.onStorage  = device && searchable(p.path);   // (a storage or under one)
    p.st.pinned     = session::is_pinned(p.path);
    p.st.inBin      = bin::in_bin(p.path);
    p.st.binTop     = bin::is_top(p.path);
    p.st.canMake    = can_make_in(p.path);
    p.st.canMark    = markable(p.path);
    p.st.markCount  = p.st.canMark ? (int)marks::count(p.path) : 0;
}

// The rows changed: nothing of the old selection means anything.
void clear_picked(Pane& p)
{
    p.picked.assign(p.order.size(), 0);
    p.cursor = p.anchor = -1;
    p.st.pickedCount = 0;
    p.st.cursor      = -1;
}

void say_list_width(Pane& p, bool force = false);
int  row_height();   // (the settings' row height, at least what the text needs)

// The listing's folders, by entry number (Pane.dir_index): the status bar's
// total goes over these, not over every entry -- it was a pass over the whole
// folder at each count, and counts come every 100 ms while sizes arrive.
const std::vector<uint32_t>& dir_entries(Pane& p)
{
    const Listing& l = *p.listing;
    if (p.dir_index_dirty || p.dir_index_of != &l || p.dir_index_n != l.entries.size()) {
        p.dir_index.clear();
        for (uint32_t i = 0; i < (uint32_t)l.entries.size(); ++i)
            if (Listing::is_dir(l.entries[i]))
                p.dir_index.push_back(i);
        p.dir_index_of    = &l;
        p.dir_index_n     = l.entries.size();
        p.dir_index_dirty = false;
    }
    return p.dir_index;
}

void say_counts(Pane& p)
{
    if (p.picked.size() != p.order.size())
        p.picked.resize(p.order.size(), 0);
    const Listing& l = shown(p);
    p.st.items    = (int)p.order.size();
    p.st.dirs     = l.dirs;
    p.st.files    = l.files;
    // With folder sizes: the folders' added up too, "..." while some are not yet.
    int64_t bytes   = l.bytes;
    bool    sizing  = false;
    bool    sized   = false;
    bool    partial = false;
    if (p.sizes_on && &l == p.listing.get())
        for (uint32_t i : dir_entries(p)) {
            const Entry& e = l.entries[i];
            if (Listing::is_dir(e) && !(e.flags & kGone)) {
                if (e.flags & kSized) {
                    bytes += e.size;
                    sized = true;
                    partial = partial || (e.flags & kPartial);
                }
                if (e.flags & kSizing)
                    sizing = true;
            }
        }
    p.total_bytes = bytes;
    p.st.sizeText = l.files > 0 || sized ? (partial && !sizing ? "\xE2\x89\xA5 " : "") + format_size(bytes) +
                                               (sizing ? "\xE2\x80\xA6" : "")
                                         : std::string();
    say_list_width(p);
}

// The List view's columns: as wide as the longest name shown (it was 260 dp
// whatever the names: long ones cut, short ones leaving half the row empty),
// at most the settings' "view.listMaxWidth". The 64 names longest in letters
// are measured -- not every row's. Only when the rows shown changed since
// (width_dirty), or `force` (the font, the cap, the extensions setting, the view).
void say_list_width(Pane& p, bool force)
{
    if (p.view != 1 || (!force && !p.width_dirty))
        return;   // (still dirty when not in the List view: set_view forces it)
    p.width_dirty = false;
    const Listing& l     = shown(p);
    const bool     noext = !g_show_ext;
    auto           len_of = [&](uint32_t e) {
        const Entry& x = l.entries[e];
        return !Listing::is_dir(x) && noext && x.ext > 0 && x.ext < x.len ? (int)x.ext : (int)x.len;
    };
    const size_t kMost = 64;
    // A small heap of the longest: the shortest of them on top, pushed out by a longer one.
    std::vector<std::pair<int, uint32_t>> top;
    top.reserve(kMost + 1);
    auto shorter = [](const std::pair<int, uint32_t>& a, const std::pair<int, uint32_t>& b) { return a.first > b.first; };
    for (uint32_t e : p.order) {
        if (e >= l.entries.size())
            continue;
        const int n = len_of(e);
        if (top.size() == kMost && n <= top.front().first)
            continue;
        top.push_back({ n, e });
        std::push_heap(top.begin(), top.end(), shorter);
        if (top.size() > kMost) {
            std::pop_heap(top.begin(), top.end(), shorter);
            top.pop_back();
        }
    }
    float              widest = 0.0f;
    dil::font::Face*   face   = dil::font::default_face();
    const float        px     = (float)cfg::f("ui.fontSize");
    for (const auto& t : top) {
        const Entry&      e = l.entries[t.second];
        const std::string s = narrow(l.name(e), t.first);
        const float       w = face ? dil::font::measure(face, px, s.data(), s.data() + s.size()).w : px * 0.6f * (float)t.first;
        widest              = std::max(widest, w);
    }
    // The icon and its gap before the name (12 + the picture, as browser.dil's
    // win.pic: 16 at text size 13, bigger with the text, within the row), the
    // right margin (6), the cell's 2, and a little for a name drawn in bold
    // where it matched.
    const int pic   = std::max(16, std::min(row_height() - 4, (int)std::lround(16.0 * px / 13.0)));
    const int most  = cfg::i("view.listMaxWidth");
    int       width = (int)std::ceil(widest) + 12 + pic + 6 + 2 + 10;
    width           = std::max(120, std::min(most > 0 ? most : 400, width));
    if (top.empty())
        width = 260;
    p.st.listWidth = width;
}

void say_sort(Pane& p)
{
    p.st.sortKey        = (int)p.sort.key;
    p.st.sortDescending = p.sort.descending;
}

// ---- reading and ordering ------------------------------------------------------

// What the list shows of the folder: all of it, or with a filter typed the
// entries whose names hold it as written, then (when partial matches are on)
// those that hold its letters in order -- each group in the folder's order.
// The attributes of what the list leaves out, by the settings.
uint32_t hidden_mask() { return g_hide_mask; }

// Filo's names are shown without their extensions, so `needle` is matched
// against the name as shown: what matched is what is seen in bold. (A pattern,
// "*.mp3", still goes over the whole name.)
bool match_noext(const fx::PathStr& needle)
{
    return !g_show_ext && !is_pattern(needle.data(), (int)needle.size());
}

// The part of an entry's name that is matched.
int shown_len(const Entry& e, bool noext)
{
    return noext && !Listing::is_dir(e) && e.ext > 0 && e.ext < e.len ? e.ext : e.len;
}

// A row's best-match score (src/listing.h match_score), for "best match first".
int rank_of(const Listing& l, const Entry& e, const fx::PathStr& needle, bool partial, bool noext)
{
    return match_score(l.name(e), shown_len(e, noext), needle.data(), (int)needle.size(), partial);
}

// `group` (entries of `l`, in the folder's order) by best match, the folder's
// order between equals.
void rank_group(const Listing& l, std::vector<uint32_t>& group, const fx::PathStr& needle, bool partial, bool noext)
{
    if (group.size() < 2)
        return;
    std::vector<std::pair<int, uint32_t>> scored;
    scored.reserve(group.size());
    for (uint32_t i : group)
        scored.push_back({ rank_of(l, l.entries[i], needle, partial, noext), i });
    std::stable_sort(scored.begin(), scored.end(),
                     [](const std::pair<int, uint32_t>& a, const std::pair<int, uint32_t>& b) { return a.first > b.first; });
    for (size_t k = 0; k < group.size(); ++k)
        group[k] = scored[k].second;
}

// ---- the subfolders ------------------------------------------------------------

fx::PathStr found_key(const Listing& l, uint32_t i);

// What the search found is another list now (a new search, none, one pruned):
// its index is made again when next needed.
void drop_found_index(Pane& p)
{
    p.found_at.clear();
    p.found_under.clear();
    p.found_index_ok = false;
}

void ensure_found_index(Pane& p)
{
    if (p.found_index_ok || !p.found)
        return;
    const Listing& l = *p.found;
    p.found_at.clear();
    p.found_under.clear();
    p.found_at.reserve(l.entries.size() + 64);
    for (uint32_t i = 0; i < (uint32_t)l.entries.size(); ++i)
        if (!(l.entries[i].flags & kGone))
            p.found_at.emplace(found_key(l, i), i);
    for (uint32_t k = 0; k < (uint32_t)l.under.size(); ++k)
        p.found_under.emplace(l.under[k], k);
    p.found_index_ok = true;
}

void stop_walk(Pane& p)
{
    if (p.walk_cancel)
        p.walk_cancel->store(true);
    p.walk_cancel.reset();
    p.walk_timer.cancel();
    ++p.walk_gen;
    p.st.walking = false;
    p.found_late.clear();
}

// What was found, in the list's order: the full matches, then the partial
// ones -- each as the folder is sorted once the walk ended (`sorted`), and as
// they came until then.
// `keep`: what is selected stays selected, wherever it goes (the walk's end, a
// new sort, finds coming or going) -- by `given` when the entries were
// numbered anew since (prune_found), else as the rows are now.
void order_found(Pane& p, bool sorted, bool keep = true, const Held* given = nullptr)
{
    const Held            held = keep && !given ? hold_selection(p) : Held();
    const Listing&        l = *p.found;
    std::vector<uint32_t> all;
    if (sorted)
        sort_order(l, p.sort, all);
    else {
        all.resize(l.entries.size());
        for (size_t i = 0; i < all.size(); ++i)
            all[i] = (uint32_t)i;
    }
    std::vector<uint32_t> loose;
    p.order.clear();
    p.order_valid = false;
    for (uint32_t i : all)
        if (!(l.entries[i].flags & kGone))
            (p.found_kind[i] == 2 ? p.order : loose).push_back(i);
    // Best match first, once the walk is over (rows jumping about as finds
    // arrive could not be clicked).
    if (sorted && p.rank) {
        rank_group(l, p.order, p.filter, p.partial, p.walk_noext);
        rank_group(l, loose, p.filter, p.partial, p.walk_noext);
    }
    p.st.fullMatches = (int)p.order.size();
    p.order.insert(p.order.end(), loose.begin(), loose.end());
    p.st.total = (int)p.order.size();
    clear_picked(p);
    p.model.forget();
    rows_reset(p);
    if (keep)
        restore_selection(p, given ? *given : held);
    say_counts(p);
}

void on_found(int id, uint32_t gen, const std::shared_ptr<Found>& f)
{
    Pane* p = find(id);
    if (!p || p->walk_gen != gen || !p->found)
        return;
    Listing&       l          = *p->found;
    const uint32_t names_base = (uint32_t)l.names.size();
    const uint32_t under_base = (uint32_t)l.under.size();
    const uint32_t first      = (uint32_t)l.entries.size();
    l.names.insert(l.names.end(), f->names.begin(), f->names.end());
    l.under.insert(l.under.end(), f->dirs.begin(), f->dirs.end());
    for (size_t i = 0; i < f->entries.size(); ++i) {
        Entry e = f->entries[i];
        e.name += names_base;
        l.entries.push_back(e);
        l.in.push_back(under_base + f->dir_of[i]);
        p->found_kind.push_back(f->kind[i]);
        if (Listing::is_dir(e))
            ++l.dirs;
        else {
            ++l.files;
            l.bytes += e.size;
        }
    }
    if (p->found_index_ok) {
        for (uint32_t i = first; i < (uint32_t)l.entries.size(); ++i)
            p->found_at.emplace(found_key(l, i), i);
        for (uint32_t k = under_base; k < (uint32_t)l.under.size(); ++k)
            p->found_under.emplace(l.under[k], k);
    }
    // Shown as they come, without starting the list again (which lost the
    // selection and the scroll at every chunk, and made the whole order anew
    // each time): the full matches go in after those already there, the
    // partial ones at the end.
    std::vector<uint32_t> fulls, loose;
    for (uint32_t i = first; i < (uint32_t)l.entries.size(); ++i)
        (p->found_kind[i] == 2 ? fulls : loose).push_back(i);
    p->model.forget();
    p->picked.resize(p->order.size(), 0);
    if (!fulls.empty()) {
        int at = p->st.fullMatches;
        at     = at < 0 ? 0 : at > (int)p->order.size() ? (int)p->order.size() : at;
        const int n = (int)fulls.size();
        p->order.insert(p->order.begin() + at, fulls.begin(), fulls.end());
        p->picked.insert(p->picked.begin() + at, (size_t)n, (uint8_t)0);
        if (p->cursor >= at)
            p->cursor += n;
        if (p->anchor >= at)
            p->anchor += n;
        p->st.cursor = p->cursor;
        rows_inserted(*p,at, at + n - 1);
        p->st.fullMatches = at + n;
    }
    if (!loose.empty()) {
        const int at = (int)p->order.size();
        p->order.insert(p->order.end(), loose.begin(), loose.end());
        p->picked.resize(p->order.size(), 0);
        rows_inserted(*p,at, (int)p->order.size() - 1);
    }
    p->st.total = (int)p->order.size();
    say_counts(*p);
}

void apply_found(Pane& p, const watch::Batch& b);

void resync(Pane& p);

void on_walked(int id, uint32_t gen)
{
    Pane* p = find(id);
    if (!p || p->walk_gen != gen || !p->found)
        return;
    p->st.walking = false;
    p->walk_done  = true;
    // An F5's walk: what was selected before it, chosen again (unless
    // something was picked meanwhile), the row under the keys put in view.
    const bool reselect = p->walk_reselect_gen == gen && (!p->walk_reselect.empty() || !p->walk_reselect_cur.empty()) &&
                          !hold_selection(*p).any();
    if (reselect) {
        ensure_found_index(*p);
        auto at = [&](const fx::PathStr& k) {
            const auto it = p->found_at.find(k);
            return k.empty() || it == p->found_at.end() ? kNoEntry : it->second;
        };
        Held h;
        h.in_view = true;
        for (const fx::PathStr& k : p->walk_reselect) {
            const uint32_t e = at(k);
            if (e != kNoEntry)
                h.entries.push_back(e);
        }
        h.current = at(p->walk_reselect_cur);
        h.anchor  = at(p->walk_reselect_anc);
        order_found(*p, true, true, &h);
    } else
        order_found(*p, true);
    p->walk_reselect.clear();
    p->walk_reselect_cur.clear();
    p->walk_reselect_anc.clear();
    // What came on disk while it walked, in order (apply_found kept it).
    std::vector<std::shared_ptr<watch::Batch>> late;
    late.swap(p->found_late);
    for (const auto& b : late) {
        if (find(id) != p || p->walk_gen != gen || !p->found)
            break;   // (an overflow among them started the search again)
        apply_found(*p, *b);
    }
    // A phone's folder walked to its end: its folders' sizes are known now (the engine keeps the walk).
    if (find(id) == p && mtp::is_mtp(p->path))
        resync(*p);
}

// How long after the last letter typed the subfolders are walked: a word typed
// at speed is one walk, not one a letter (each started, read a part of the
// disk, and was thrown away by the next).
const int kWalkDelayMs = 150;

void start_walk(Pane& p)
{
    stop_walk(p);
    p.found      = std::make_shared<Listing>();
    p.found->dir = p.path;
    p.found_kind.clear();
    drop_found_index(p);
    p.order.clear();
    p.st.fullMatches = 0;
    p.st.total       = 0;
    p.st.walking     = true;
    p.walk_needle    = p.filter;
    p.walk_partial   = p.partial;
    p.walk_hide      = hidden_mask();
    p.walk_noext     = match_noext(p.filter);
    p.walk_done      = false;
    p.order_valid    = false;
    clear_picked(p);
    p.model.forget();
    rows_reset(p);
    say_counts(p);
    auto cancel   = std::make_shared<std::atomic<bool>>(false);
    p.walk_cancel = cancel;
    const int      id  = p.id;
    const uint32_t gen = p.walk_gen;
    p.walk_timer = dil::after(kWalkDelayMs, [id, gen, cancel] {
        Pane* q = find(id);
        if (!q || q->closed || q->walk_gen != gen)
            return;
        walk(q->path, q->filter, q->partial, cancel,
             [id, gen](std::shared_ptr<Found> f) { dil::post([id, gen, f] { on_found(id, gen, f); }); },
             [id, gen] { dil::post([id, gen] { on_walked(id, gen); }); },
             sizes::threads_for(q->path, cfg::i("search.threads")), hidden_mask(),
             q->walk_noext);
    });
}

// ---- searches kept for Backspace (Pane::kept_walks) ----

const size_t kKeptWalks    = 4;        // the last few texts
const size_t kKeptWalkMost = 300000;   // a bigger result is not kept (memory)

void forget_walks(Pane& p) { p.kept_walks.clear(); }

// The search shown, kept before another takes its place -- when it reached
// its end, and not when the same text is about to be walked again (F5, a
// setting): that one is being replaced as out of date.
void keep_walk(Pane& p)
{
    if (!p.found || !p.walk_done || p.st.walking || p.walk_needle.empty() || p.walk_needle == p.filter ||
        p.found->dir != p.path || p.found->entries.size() > kKeptWalkMost)
        return;
    // (A phone's: not watched for changes here, and its engine keeps the walk anyway.)
    if (mtp::is_mtp(p.path))
        return;
    for (size_t i = p.kept_walks.size(); i-- > 0;)
        if (p.kept_walks[i].needle == p.walk_needle)
            p.kept_walks.erase(p.kept_walks.begin() + (ptrdiff_t)i);
    Pane::KeptWalk k;
    k.dir     = p.path;
    k.needle  = p.walk_needle;
    k.partial = p.walk_partial;
    k.hide    = p.walk_hide;
    k.noext   = p.walk_noext;
    k.found   = p.found;
    k.kind    = p.found_kind;
    p.kept_walks.push_back(std::move(k));
    if (p.kept_walks.size() > kKeptWalks)
        p.kept_walks.erase(p.kept_walks.begin());
}

// The filter is a text a kept search looked for (Backspace from "repo" to
// "rep"): that search shown again, the disk not walked. True when it was.
bool restore_walk(Pane& p)
{
    for (size_t i = p.kept_walks.size(); i-- > 0;) {
        const Pane::KeptWalk& k = p.kept_walks[i];
        if (k.dir != p.path || k.needle != p.filter || k.partial != p.partial || k.hide != hidden_mask() ||
            k.noext != match_noext(p.filter))
            continue;
        Pane::KeptWalk got = std::move(p.kept_walks[i]);
        p.kept_walks.erase(p.kept_walks.begin() + (ptrdiff_t)i);
        keep_walk(p);   // the one shown now, for that text typed again
        stop_walk(p);
        p.found        = got.found;
        p.found_kind   = std::move(got.kind);
        p.walk_needle  = got.needle;
        p.walk_partial = got.partial;
        p.walk_hide    = got.hide;
        p.walk_noext   = got.noext;
        p.walk_done    = true;
        p.order_valid  = false;
        drop_found_index(p);
        dil::log_info("filo", "search: %d found kept for this text, no walk", (int)p.found->entries.size());
        order_found(p, true, false);   // another text: a new list, as show() makes one
        return true;
    }
    return false;
}

// The filter typed on from the one the last walk looked for ("rep" to
// "report"): what it finds is among what that walk found, so those are looked
// through again and the disk is left alone. True when that was done. Only
// for a walk that reached its end, with the same modes, and no wildcards:
// - full matches only: a name that holds the new text holds every part of it,
//   so the old text has to be a part of the new;
// - partial ones too: a name with the new text's letters in order has the
//   letters of any text that is itself in order within the new one.
// (What the search found follows the disk meanwhile, apply_found: it is whole.)
bool narrow_found(Pane& p)
{
    if (!p.found || !p.walk_done || p.st.walking || p.walk_needle.empty() || p.walk_partial != p.partial ||
        p.walk_hide != hidden_mask() || p.walk_noext != match_noext(p.filter) || p.found->dir != p.path)
        return false;
    const fx::PathStr& was = p.walk_needle;
    const fx::PathStr& now = p.filter;
    if (was == now)
        return false;   // the same text asked again (a setting changed, F5): walked again
    if (was.find_first_of(FX_T("*?")) != fx::PathStr::npos || now.find_first_of(FX_T("*?")) != fx::PathStr::npos)
        return false;
    bool within = false;
    if (p.partial) {
        size_t k = 0;
        for (size_t i = 0; i < now.size() && k < was.size(); ++i)
            if (now[i] == was[k])
                ++k;
        within = k == was.size();
    } else
        within = now.find(was) != fx::PathStr::npos;
    if (!within)
        return false;

    // A new list of what still matches, the old one left whole: it may be
    // kept for Backspace (keep_walk), and is never changed once kept.
    const Listing&       l  = *p.found;
    auto                 nl = std::make_shared<Listing>();
    std::vector<uint8_t> kind;
    nl->dir   = l.dir;
    nl->under = l.under;
    for (size_t i = 0; i < l.entries.size(); ++i) {
        const Entry& e = l.entries[i];
        if (e.flags & kGone)
            continue;
        const int m = match(l.name(e), shown_len(e, p.walk_noext), now.data(), (int)now.size(), p.partial);
        if (!m)
            continue;
        Entry copy = e;
        copy.name  = (uint32_t)nl->names.size();
        nl->names.insert(nl->names.end(), l.name(e), l.name(e) + e.len);
        nl->entries.push_back(copy);
        nl->in.push_back(l.in[i]);
        kind.push_back((uint8_t)m);
        if (Listing::is_dir(e))
            ++nl->dirs;
        else {
            ++nl->files;
            nl->bytes += e.size;
        }
    }
    dil::log_info("filo", "search: %d of %d found before kept for the longer text, no walk", (int)nl->entries.size(),
                  (int)l.entries.size());
    keep_walk(p);
    p.found = nl;
    p.found_kind.swap(kind);
    drop_found_index(p);
    p.walk_needle = now;
    order_found(p, true, false);   // another text: a new list, as show() makes one
    return true;
}

// The folder an "Extract here" unpacks into before its items are moved in
// (src/jobs.cpp kStagePrefix): Filo's own, for a moment -- never a row.
bool staging(const Listing& l, const Entry& e)
{
    if (!Listing::is_dir(e))
        return false;
    for (const fx::Char* prefix : { FX_T(".filo-extract-") }) {
        const int n = (int)fx::tlen(prefix);
        if (e.len > n && fx::tmemcmp(l.name(e), prefix, (size_t)n) == 0)
            return true;
    }
    return false;
}

// The rows the folder's listing shows, in order (see show()): into `out`, with
// how many fully match the filter and how many entries were looked at.
// `only`, when given: the entries that can match at all (those the order held
// for a shorter text); the rest are not looked at.
void compute_order(const Pane& p, std::vector<uint32_t>& out, int& full, int& total,
                   const std::vector<uint8_t>* only = nullptr)
{
    const Listing& l    = *p.listing;
    const uint32_t hide = hidden_mask();
    total               = (int)p.sorted.size();
    full                = 0;
    if (p.filter.empty()) {
        out.clear();
        out.reserve(p.sorted.size());
        for (uint32_t i : p.sorted)
            if (!(l.entries[i].attrs & hide) && !staging(l, l.entries[i]))
                out.push_back(i);
        total = (int)out.size();
    } else {
        std::vector<uint32_t> loose;
        out.clear();
        const fx::Char* needle = p.filter.data();
        const int      n      = (int)p.filter.size();
        const bool     noext  = match_noext(p.filter);
        int            seen   = 0;
        for (uint32_t i : p.sorted) {
            const Entry& e = l.entries[i];
            if ((e.attrs & hide) || staging(l, e))
                continue;
            ++seen;
            if (only && (i >= only->size() || !(*only)[i]))
                continue;
            const int m = match(l.name(e), shown_len(e, noext), needle, n, p.partial);
            if (m == 2)
                out.push_back(i);
            else if (m == 1)
                loose.push_back(i);
        }
        if (p.rank) {
            rank_group(l, out, p.filter, p.partial, noext);
            rank_group(l, loose, p.filter, p.partial, noext);
        }
        full = (int)out.size();
        out.insert(out.end(), loose.begin(), loose.end());
        total = seen;
    }
}

// FILO_TRACE_VIEW=1: the scroll the window reports and the order folder
// sizes finish in, in the log.
bool g_trace_view = os::env_set(FX_T("FILO_TRACE_VIEW"));

void steer_sizes_soon(Pane& p);

// p.order was just made by compute_order() from the whole folder, for the filter now.
void note_order(Pane& p)
{
    p.order_valid   = !p.preview;
    p.order_needle  = p.filter;
    p.order_partial = p.partial;
    p.order_hide    = hidden_mask();
    p.order_noext   = match_noext(p.filter);
}

bool same_spec(const SortSpec& a, const SortSpec& b)
{
    return a.key == b.key && a.descending == b.descending && a.folders_first == b.folders_first;
}

// Whether the rows shown are the sorted order (less what is hidden) in the
// order sort_less(p.sort) gives: then a row is one binary search away
// (try_focus, commit()'s changed-only path, commit_rows). Each of them
// checked the first conditions itself, and none whether `sorted` was in
// p.sort's order -- a sort changed while the folder was read missed.
bool order_searchable(const Pane& p)
{
    return p.filter.empty() && p.order_valid && !p.preview && !p.sorting && p.order_needle.empty() &&
           p.order_hide == hidden_mask() && p.sorted_known && same_spec(p.sorted_by, p.sort);
}

// Whether the filter now can only keep rows the order shows already: it was
// typed on from the text that order was made for ("rep" to "repo"), with the
// same modes. With full matches only, a name holding the new text holds the
// old one, which is part of it; with partial ones too, a name with the new
// text's letters in order has the old text's, when those are in order within
// the new one. The rows shown are then the only ones looked at (a folder of
// 500,000 entries was gone through whole at every letter).
bool can_narrow(const Pane& p)
{
    if (!p.order_valid || p.preview || p.sorting || p.order_needle.empty() || p.order_needle == p.filter ||
        p.order_partial != p.partial || p.order_hide != hidden_mask() || p.order_noext != match_noext(p.filter))
        return false;
    const fx::PathStr& was = p.order_needle;
    const fx::PathStr& now = p.filter;
    if (is_pattern(was.data(), (int)was.size()) || is_pattern(now.data(), (int)now.size()))
        return false;
    if (!p.partial)
        return now.find(was) != fx::PathStr::npos;
    size_t k = 0;
    for (size_t i = 0; i < now.size() && k < was.size(); ++i)
        if (now[i] == was[k])
            ++k;
    return k == was.size();
}

void hash_soon(Pane& p, bool full = true);
void resort(Pane& p);

void show(Pane& p)
{
    steer_sizes_soon(p);   // the order shown changes: so does what is added up first
    hash_soon(p);          // ...and what is hashed
    if (p.deep && !p.filter.empty() && searchable(p.path)) {
        p.order_valid = false;
        if (restore_walk(p) || narrow_found(p))
            return;
        keep_walk(p);   // (Backspace back to its text shows it again)
        start_walk(p);
        return;
    }
    stop_walk(p);
    p.found.reset();
    drop_found_index(p);
    forget_walks(p);   // the subfolders are not watched now: those kept would go out of date
    // The folder's own order is in another sort than the one asked for: it
    // was changed while a search of the subfolders was shown (resort() orders
    // only what was found then). Sorted now -- here when small, by resort()'s
    // worker after this when not. The folder came back in its old order
    // under a header that said the new one, and what came after was put in
    // by the new sort among rows in the old.
    const bool stale = !p.preview && !p.sorting && p.sorted_known && !same_spec(p.sorted_by, p.sort);
    const bool stale_big = stale && p.listing->entries.size() > kSortInline;
    if (stale && !stale_big) {
        sort_order(*p.listing, p.sort, p.sorted);
        p.sorted_by = p.sort;
    }
    int full = 0, total = 0;
    if (can_narrow(p)) {
        std::vector<uint8_t> only(p.listing->entries.size(), 0);
        for (uint32_t i : p.order)
            if (i < only.size())
                only[i] = 1;
        compute_order(p, p.order, full, total, &only);
    } else
        compute_order(p, p.order, full, total);
    note_order(p);
    p.st.fullMatches = full;
    p.st.total       = total;
    clear_picked(p);
    p.model.forget();
    rows_reset(p);
    say_counts(p);
    if (stale_big)
        resort(p);   // (its worker shows the list again when it is in)
}


void resort(Pane& p)
{
    // (On both early ways out a sort a worker was doing is out of date, its
    // answer dropped by sort_gen: `sorting` is let go here -- left set, it
    // stayed set for good, and every entry that came after went to the end
    // of the order unsorted.)
    if (deep_view(p)) {
        ++p.sort_gen;
        p.sorting = false;
        if (!p.st.walking)
            order_found(p, true);
        return;   // (the folder's own order: made when it is next shown, show())
    }
    const uint32_t gen = ++p.sort_gen;
    if (p.preview) {
        p.sorting = false;
        return;   // the read orders it when it ends
    }
    // What is selected stays selected in the new order (a sort cleared it).
    if (p.listing->entries.size() <= kSortInline) {
        p.sorting = false;   // one a worker was doing is out of date (sort_gen)
        const Held held = hold_selection(p);
        sort_order(*p.listing, p.sort, p.sorted);
        p.sorted_by    = p.sort;
        p.sorted_known = true;
        show(p);
        restore_selection(p, held);
        return;
    }
    const int                      id      = p.id;
    const std::shared_ptr<Listing> listing = p.listing;   // not written to once the read ended
    const SortSpec                 spec    = p.sort;
    const uint32_t                 epoch   = p.listing_epoch;
    p.sorting = true;
    p.sort_late.clear();
    work::run("bridge: resort", [id, gen, listing, spec, epoch] {
        auto order = std::make_shared<std::vector<uint32_t>>();
        sort_order(*listing, spec, *order);
        dil::post([id, gen, listing, order, spec, epoch] {
            Pane* q = find(id);
            if (!q || q->sort_gen != gen)
                return;
            q->sorting = false;
            std::vector<uint32_t> late;
            late.swap(q->sort_late);
            // Another listing altogether (read again, packed): its entries
            // have other numbers. Sorted again, from what it is now.
            if (q->listing != listing && q->listing_epoch != epoch) {
                resort(*q);
                return;
            }
            if (q->listing != listing || !late.empty()) {
                // The listing changed meanwhile (src/watch.h), on a copy that
                // keeps the entries' numbers (writable()): the worker's order
                // stands for every entry not touched since -- those gone are
                // left out, and those that came or moved (`late`) are sorted
                // among themselves and merged in, as commit() merges a batch.
                const Listing&       now = *q->listing;
                std::vector<uint8_t> mark(now.entries.size(), 0);   // 1: came or moved since
                std::vector<uint32_t> in;
                for (uint32_t i : late)
                    if (i < mark.size() && !mark[i]) {
                        mark[i] = 1;
                        if (!(now.entries[i].flags & kGone))
                            in.push_back(i);
                    }
                std::vector<uint32_t> kept;
                kept.reserve(order->size());
                for (uint32_t i : *order)
                    if (i < mark.size() && !mark[i] && !(now.entries[i].flags & kGone))
                        kept.push_back(i);
                auto less = [&](uint32_t a, uint32_t b) { return sort_less(now, spec, a, b); };
                std::sort(in.begin(), in.end(), less);
                std::vector<uint32_t> merged;
                merged.reserve(kept.size() + in.size());
                auto from = kept.cbegin();
                for (uint32_t i : in) {
                    const auto at = std::upper_bound(from, kept.cend(), i, less);
                    merged.insert(merged.end(), from, at);
                    merged.push_back(i);
                    from = at;
                }
                merged.insert(merged.end(), from, kept.cend());
                order->swap(merged);
            }
            const Held held = hold_selection(*q);
            q->sorted       = std::move(*order);
            q->sorted_by    = spec;
            q->sorted_known = true;
            show(*q);
            restore_selection(*q, held);
        });
    });
}

// ---- changes on disk (src/watch.h) -----------------------------------------------

void read(Pane& p);
void refresh_drives();
void navigate(Pane& p, const fx::PathStr& path, bool remember);
void compact(Pane& p);
void start_watch(Pane& p);
void resync(Pane& p);
void watch_failed(Pane& p, const fx::PathStr& moved_to = fx::PathStr());
void mark_size_dirty(Pane& p, const fx::PathStr& name);
void mark_size_new(Pane& p, const fx::PathStr& name);
void size_new_now(Pane& p);
void size_dirty_soon(Pane& p);
void size_all(Pane& p, bool fresh);

// What a batch of changes did to the listing's entries (their indexes).
struct Changes
{
    std::vector<uint32_t> removed;   // gone
    std::vector<uint32_t> added;     // new
    std::vector<uint32_t> moved;     // changed in what the folder is sorted by
    std::vector<uint32_t> changed;   // changed in what it is not
};

// The listing, to be written to: a worker sorting it has its own copy then.
Listing& writable(Pane& p)
{
    if (p.listing.use_count() > 1) {
        const bool indexed = p.indexed == p.listing.get();
        p.listing          = std::make_shared<Listing>(*p.listing);
        p.indexed          = indexed ? p.listing.get() : nullptr;   // the same indexes
    }
    return *p.listing;
}

void ensure_index(Pane& p)
{
    if (p.indexed == p.listing.get())
        return;
    const Listing& l = *p.listing;
    p.by_name.clear();
    p.by_name.reserve(l.entries.size() + 64);
    for (size_t i = 0; i < l.entries.size(); ++i) {
        const Entry& e = l.entries[i];
        if (!(e.flags & kGone))
            p.by_name.emplace(name_hash(l.name(e), e.len), (uint32_t)i);
    }
    p.indexed = p.listing.get();
}

const uint32_t kNone = 0xFFFFFFFFu;

uint32_t lookup(const Pane& p, const fx::Char* name, int len)
{
    const Listing& l     = *p.listing;
    const auto     range = p.by_name.equal_range(name_hash(name, len));
    for (auto it = range.first; it != range.second; ++it) {
        const Entry& e = l.entries[it->second];
        if (!(e.flags & kGone) && same_name(l.name(e), e.len, name, len))
            return it->second;
    }
    return kNone;
}

void unindex(Pane& p, uint32_t index)
{
    const Entry& e     = p.listing->entries[index];
    const auto   range = p.by_name.equal_range(name_hash(p.listing->name(e), e.len));
    for (auto it = range.first; it != range.second; ++it)
        if (it->second == index) {
            p.by_name.erase(it);
            return;
        }
}

void count_out(Listing& l, const Entry& e)
{
    if (Listing::is_dir(e))
        --l.dirs;
    else {
        --l.files;
        l.bytes -= e.size;
    }
}

void count_in(Listing& l, const Entry& e)
{
    if (Listing::is_dir(e))
        ++l.dirs;
    else {
        ++l.files;
        l.bytes += e.size;
    }
}

void remove_entry(Pane& p, uint32_t index, Changes& ch)
{
    Listing& l = *p.listing;
    Entry&   e = l.entries[index];
    unindex(p, index);
    count_out(l, e);
    e.flags = kGone;
    ++p.garbage;
    ch.removed.push_back(index);
}

// Whether a change from `was` to `now` can move the entry in the folder's order.
bool moves(const Pane& p, const Entry& was, const Entry& now, bool renamed)
{
    // A file where a folder was (or the other way): its type name and its
    // extension are others too, not only the folders-first group -- with that
    // off and the list sorted by Type or Extension it was taken as unmoved, the
    // order was left unsorted, and the binary searches in it (sort_place,
    // commit_rows) could miss.
    if (Listing::is_dir(was) != Listing::is_dir(now))
        return true;
    switch (p.sort.key) {
    case SortKey::Name:
    case SortKey::Type:
    case SortKey::Extension: return renamed;
    case SortKey::Modified: return renamed || was.mtime != now.mtime;
    case SortKey::Created: return renamed || was.ctime != now.ctime;
    case SortKey::Size: return renamed || was.size != now.size;
    case SortKey::Attributes: return renamed || was.attrs != now.attrs;
    case SortKey::Crc32:
    case SortKey::Md5:
    case SortKey::Sha1:
    case SortKey::Sha256: return renamed || was.size != now.size || was.mtime != now.mtime;   // (its hash goes)
    case SortKey::Mark: return renamed;   // (a mark is by name, without case: a change of case keeps it)
    }
    return renamed;
}

// Entry `src` of `from` (one looked up by the watch, or read again) into the
// listing: new, or what changed of the one of that name.
uint32_t upsert(Pane& p, const Listing& from, const Entry& src, Changes& ch)
{
    Listing&       l    = *p.listing;
    const fx::Char* name = from.name(src);
    const uint32_t at   = lookup(p, name, src.len);
    if (at == kNone) {
        Entry e = src;
        e.name  = (uint32_t)l.names.size();
        e.flags = 0;
        l.names.insert(l.names.end(), name, name + src.len);
        l.entries.push_back(e);
        const uint32_t index = (uint32_t)l.entries.size() - 1;
        count_in(l, e);
        p.by_name.emplace(name_hash(name, src.len), index);
        ch.added.push_back(index);
        if (Listing::is_dir(e))
            mark_size_new(p, fx::PathStr(name, src.len));
        return index;
    }
    Entry&     e       = l.entries[at];
    const bool renamed = fx::tmemcmp(l.name(e), name, src.len) != 0;   // a change of case
    const bool was_dir = Listing::is_dir(e), now_dir = Listing::is_dir(src);
    Entry      now     = src;
    if (was_dir && now_dir) {
        now.size  = e.size;   // a folder keeps the size added up for it
        now.flags = e.flags;
    } else
        now.flags = 0;
    if (!renamed && e.attrs == now.attrs && e.mtime == now.mtime && e.ctime == now.ctime && e.size == now.size)
        return at;
    const bool move = moves(p, e, now, renamed);
    if (was_dir != now_dir)
        p.dir_index_dirty = true;   // a file where a folder was, or the other way
    count_out(l, e);
    if (renamed) {
        unindex(p, at);
        now.name = (uint32_t)l.names.size();
        l.names.insert(l.names.end(), name, name + src.len);
        p.by_name.emplace(name_hash(name, src.len), at);
    } else
        now.name = e.name;
    if (at < l.hashes.size() && (e.size != now.size || e.mtime != now.mtime))
        l.hashes[at].clear();   // written to: hashed again (hash_view)
    e = now;
    count_in(l, e);
    (move ? ch.moved : ch.changed).push_back(at);
    if (now_dir && !was_dir)
        mark_size_new(p, fx::PathStr(name, src.len));
    return at;
}

// The cursor goes to the entry just made or renamed, once the list shows it.
// A scroll to put back (want_scroll) goes with it, or alone once the folder is
// read when the entry is not there.
void try_many(Pane& p);

void try_focus(Pane& p)
{
    if (p.st.loading)
        return;
    try_many(p);
    // An item Filo made that the list never showed (a filter hides it): not
    // waited for any longer -- it took the selection, and began a rename,
    // whenever it did show.
    if (!p.want_name.empty() && p.want_timed && std::chrono::steady_clock::now() > p.want_due) {
        p.want_name.clear();
        p.want_path.clear();
        p.want_rename = false;
        p.want_timed  = false;
    }
    if (!p.want_name.empty()) {
        const Listing& l      = shown(p);
        const bool     by_path = !p.want_path.empty() && !l.in.empty();
        // The row of `name`: in the folder's own list by its name index (one
        // lookup, then a pass of numbers over the rows -- a name compared with
        // every row at every batch of changes, while an item was waited for,
        // was 500,000 string compares a batch); in what a search found, by
        // name and path. -1: not shown.
        auto row_named = [&](const fx::PathStr& name, bool path_too) -> int {
            if (!deep_view(p)) {
                ensure_index(p);
                const uint32_t at = lookup(p, name.data(), (int)name.size());
                if (at == kNone)
                    return -1;
                // The rows the sorted order (less what is hidden), as commit_rows()
                // takes them: one binary search. It was a pass over every row at
                // each batch for as long as the item was waited for.
                if (order_searchable(p)) {
                    const auto it = std::lower_bound(p.order.begin(), p.order.end(), at, [&](uint32_t a, uint32_t b) {
                        return sort_less(*p.listing, p.sort, a, b);
                    });
                    return it != p.order.end() && *it == at ? (int)(it - p.order.begin()) : -1;
                }
                for (size_t r = 0; r < p.order.size(); ++r)
                    if (p.order[r] == at)
                        return (int)r;
                return -1;
            }
            for (size_t r = 0; r < p.order.size(); ++r) {
                const Entry& e = l.entries[p.order[r]];
                if (e.len == name.size() && os::same_text(l.name(e), e.len, name.data(), e.len) &&
                    (!path_too || os::same_text(entry_path(p, l, p.order[r]).c_str(), -1, p.want_path.c_str(), -1)))
                    return (int)r;
            }
            return -1;
        };
        const int found = row_named(p.want_name, by_path);
        if (found >= 0) {
            const size_t i = (size_t)found;
            {
                p.st.focusRow    = (int)i;
                p.st.focusRename = p.want_rename;
                p.st.focusScroll = p.want_at ? -3.0 : p.want_scroll;   // -3: at focusOffset
                p.st.focusOffset = p.want_offset;
                // The item no longer beside its neighbour: it moved by its own
                // sort value. The neighbour goes to its old height (-4, row
                // focusAnchor), the item is selected where it is now.
                if (p.want_at && p.want_side != 0 && !p.want_next.empty()) {
                    const int k = row_named(p.want_next, false);
                    if (k >= 0 && k != (int)i + p.want_side) {
                        const int cols   = p.view_cols > 0 ? p.view_cols : 1;
                        p.st.focusScroll = -4.0;
                        p.st.focusAnchor = k;
                        p.st.focusOffset = p.want_offset + (double)(k / cols - (k - p.want_side) / cols) * p.view_unit;
                    }
                }
                p.st.focusKeep = false;
                ++p.st.focusSerial;
                // The table has rows to take yet: it is told the selection that
                // follows them too, so whichever of the two (its taking them,
                // the window's answer to focusSerial) comes last says the same.
                if (p.view == 0 && table_behind(p)) {
                    const bool by_anchor = p.st.focusScroll == -4.0 && p.st.focusAnchor >= 0 &&
                                           !cfg::b("nav.keysFromChild");
                    arm_selection(p, Runs{ { (int)i, (int)i } }, by_anchor ? p.st.focusAnchor : (int)i);
                }
                p.want_name.clear();
                p.want_path.clear();
                p.want_rename = false;
                p.want_timed  = false;
                p.want_scroll = -1.0;
                p.want_at     = false;
                return;
            }
        }
    }
    p.want_at = false;   // the item is not there: the scroll as it was, if any
    if (p.want_scroll >= 0.0) {
        p.st.focusRow    = -1;
        p.st.focusRename = false;
        p.st.focusScroll = p.want_scroll;
        p.st.focusKeep = false;
        ++p.st.focusSerial;
        p.want_scroll = -1.0;
    }
}

void say_picked(Pane& p);
void repaint(Pane& p, int first, int last);

// Items a job made here (pasted, dropped, extracted; want_many): selected, all
// of them, once the list shows them all -- or what it shows of them when the
// wait is over -- and the first put in view.
void try_many(Pane& p)
{
    if (p.want_many.empty() || p.st.loading)
        return;
    const bool late = std::chrono::steady_clock::now() > p.want_many_due;
    if (deep_view(p)) {   // the list shows what a search found, not the folder
        if (late)
            p.want_many.clear();
        return;
    }
    // Not all in the folder yet (a paste still landing): said by the name
    // index, a look-up each. Their entries are marked by number, and the rows
    // are a test of a number each: every row's name was folded into a string
    // and looked up in a set of the names (500,000 rows: half a million
    // strings at the end of a paste, and at every batch after it until the
    // wait was over).
    ensure_index(p);
    const Listing&       l = *p.listing;
    std::vector<uint8_t> mark(l.entries.size(), 0);
    size_t               wanted = 0;   // their entries, each once (two names may be one entry's)
    for (const fx::PathStr& name : p.want_many) {
        const uint32_t at = lookup(p, name.data(), (int)name.size());
        if (at == kNone) {
            if (!late)
                return;   // more of them to come
            continue;
        }
        if (at < mark.size() && !mark[at]) {
            mark[at] = 1;
            ++wanted;
        }
    }
    Runs   runs;
    size_t found = 0;
    for (size_t i = 0; i < p.order.size(); ++i) {
        const uint32_t e = p.order[i];
        if (e >= mark.size() || !mark[e])
            continue;
        ++found;
        if (!runs.empty() && runs.back().second + 1 == (int)i)
            runs.back().second = (int)i;
        else
            runs.push_back({ (int)i, (int)i });
    }
    if (found < wanted && !late)
        return;   // more of them to come (one the filter hides waits for the time to pass)
    p.want_many.clear();
    if (runs.empty())
        return;
    const int first = runs.front().first;
    if (p.view == 0)
        arm_selection(p, runs, first);
    else {
        p.picked.assign(p.order.size(), 0);
        for (const std::pair<int, int>& r : runs)
            for (int row = r.first; row <= r.second; ++row)
                p.picked[(size_t)row] = 1;
        p.cursor = p.anchor = first;
        say_picked(p);
        repaint(p, 0, (int)p.order.size() - 1);
    }
    // Into view, the selection left as it was just made (focusKeep).
    p.st.focusRow    = first;
    p.st.focusRename = false;
    p.st.focusScroll = -1.0;
    p.st.focusKeep   = true;
    ++p.st.focusSerial;
}

// The rows go from p.order to `next`, told to the views as rows removed,
// inserted and changed, so what is selected and where the list is scrolled
// stay. `moved` entries are taken out and put back; `changed` ones are said
// to have changed where they are.
// A re-sort from a change on disk (a file growing in a list sorted by size)
// keeps the view still: the row the keys are on, when it is in view, or else
// the top row in view, stays at the same height (the scroll moves by what
// moved above it, PaneState.keepScroll); and what was selected stays selected,
// the moved rows too (PaneState.reselect: the table lets a moved row's
// selection go, so arm_selection() hands it to the table again). See reorder_rows().
void reorder_rows(Pane& p, std::vector<uint32_t>& next, const std::vector<uint32_t>& moved,
                  const std::vector<uint32_t>& changed);

// Of the entries a batch said may have moved in the order (`moved_in`: their
// sort value changed), those that are where they were: between the same rows
// as before. They are only changed -- a file growing in a list sorted by size
// or date was taken out and put back at each batch, which let go of its
// selection and ended a name being typed on it. The rest go to `moved`.
void settle_moved(const Pane& p, const std::vector<uint32_t>& next, const std::vector<uint32_t>& moved_in,
                  std::vector<uint32_t>& moved, std::vector<uint32_t>& changed)
{
    moved.clear();
    if (moved_in.empty())
        return;
    const size_t         n = p.listing->entries.size();
    std::vector<uint8_t> mark(n, 0);   // 1 shown before, 2 shown now, 4 moved
    for (uint32_t e : p.order)
        if (e < n)
            mark[e] |= 1;
    for (uint32_t e : next)
        if (e < n)
            mark[e] |= 2;
    for (uint32_t e : moved_in)
        if (e < n)
            mark[e] |= 4;
    // Each one's place before: the row that stays before it, and its own row.
    std::unordered_map<uint32_t, std::pair<uint32_t, int>> place;
    uint32_t                                               prev = kNone;
    for (size_t r = 0; r < p.order.size(); ++r) {
        const uint32_t e = p.order[r];
        if (e >= n || (mark[e] & 3) != 3)
            continue;
        if (mark[e] & 4)
            place[e] = { prev, (int)r };
        else
            prev = e;
    }
    // ...and now: after the same row that stays, and after those settled
    // since it in the order they were in.
    prev         = kNone;
    int last_row = -1;
    for (uint32_t e : next) {
        if (e >= n || (mark[e] & 3) != 3)
            continue;
        if (!(mark[e] & 4)) {
            prev     = e;
            last_row = -1;
            continue;
        }
        const auto it = place.find(e);
        if (it != place.end() && it->second.first == prev && it->second.second > last_row) {
            mark[e]  = (uint8_t)(mark[e] & ~4);
            last_row = it->second.second;
            changed.push_back(e);
        }
    }
    for (uint32_t e : moved_in)
        if (e >= n || (mark[e] & 4))
            moved.push_back(e);
}

void reorder(Pane& p, std::vector<uint32_t>& next, const std::vector<uint32_t>& moved_in,
             const std::vector<uint32_t>& changed_in)
{
    std::vector<uint32_t> moved, changed = changed_in;
    settle_moved(p, next, moved_in, moved, changed);

    const int n = (int)p.order.size();
    // What is selected and where the keys are, in the rows as they are now:
    // the details table's own (read through what it has yet to take), or the
    // pane's in the List and Icons views.
    Runs runs;
    int  current = -1;
    if (p.view == 0)
        table_selection(p, runs, current);
    else {
        current = p.cursor;
        for (int r = 0; r < n && r < (int)p.picked.size(); ++r)
            if (p.picked[(size_t)r]) {
                if (!runs.empty() && runs.back().second + 1 == r)
                    runs.back().second = r;
                else
                    runs.push_back({ r, r });
            }
    }
    if (current >= n)
        current = -1;
    std::unordered_set<uint32_t> moving(moved.begin(), moved.end());
    // The row held still: the one the keys are on, in view and not itself
    // moving (following it would carry the view away); else the first row in
    // view that stays where it is.
    // (Nor one that is going.)
    std::vector<uint8_t> stays(p.listing->entries.size(), 0);   // 1 stays shown, 2 selected
    for (uint32_t e : next)
        if (e < stays.size())
            stays[e] = 1;
    auto still = [&](int r) {
        const uint32_t e = p.order[(size_t)r];
        return e < stays.size() && (stays[e] & 1) && !moving.count(e);
    };
    int anchor = -1;
    if (current >= p.view_first && current <= p.view_last && current >= 0 && still(current))
        anchor = current;
    for (int r = p.view_first < 0 ? 0 : p.view_first; anchor < 0 && r <= p.view_last && r < n; ++r)
        if (still(r))
            anchor = r;
    const uint32_t anchor_e  = anchor >= 0 ? p.order[(size_t)anchor] : kNone;
    const uint32_t current_e = current >= 0 ? p.order[(size_t)current] : kNone;
    // The entries selected, marked: a walk of the runs, not of every row.
    bool any_selected = false;
    for (const std::pair<int, int>& r : runs)
        for (int row = r.first; row <= r.second && row < n; ++row) {
            const uint32_t e = p.order[(size_t)row];
            if (e < stays.size()) {
                stays[e] |= 2;
                any_selected = true;
            }
        }

    reorder_rows(p, next, moved, changed);

    // Where they are now.
    int  anchor_now = -1, current_now = -1;
    Runs now;
    int  count = 0;
    for (int r = 0; r < (int)p.order.size(); ++r) {
        const uint32_t e = p.order[(size_t)r];
        if (e == anchor_e)
            anchor_now = r;
        if (e == current_e)
            current_now = r;
        if (any_selected && e < stays.size() && (stays[e] & 2)) {
            ++count;
            if (!now.empty() && now.back().second + 1 == r)
                now.back().second = r;
            else
                now.push_back({ r, r });
        }
    }
    const int cols = p.view_cols > 0 ? p.view_cols : 1;
    // At the very top it stays at the top: what comes in first is seen.
    if (p.scroll_y > 0.5 && anchor >= 0 && anchor_now >= 0 && anchor_now / cols != anchor / cols) {
        const double y = p.scroll_y + (double)(anchor_now / cols - anchor / cols) * p.view_unit;
        p.scroll_y        = y < 0.0 ? 0.0 : y;
        p.st.keepScroll   = p.scroll_y;
        ++p.st.keepSerial;
    }
    p.st.reselectAll = false;   // (reorder_rows started the list again)
    if (p.view == 0) {
        // The table is told what is selected after the rows it has yet to
        // take: the same entries, wherever they went -- a row that came
        // inside a selected run is not selected with it, a moved one stays
        // selected, and it is so in the frame the table takes them, before a
        // click of that frame (a timer a frame later undid such a click).
        if (table_behind(p) && (any_selected || current_now >= 0))
            arm_selection(p, now, current_now);
    } else if (any_selected) {
        p.picked.assign(p.order.size(), 0);
        for (const std::pair<int, int>& r : now)
            for (int row = r.first; row <= r.second; ++row)
                p.picked[(size_t)row] = 1;
        p.st.pickedCount = count;
        if (current_now >= 0) {
            p.cursor    = current_now;
            p.st.cursor = current_now;
        }
        p.model.changed(0, (int)p.order.size() - 1);
    }
}

void reorder_rows(Pane& p, std::vector<uint32_t>& next, const std::vector<uint32_t>& moved,
                  const std::vector<uint32_t>& changed)
{
    const Listing&       l = *p.listing;
    std::vector<uint8_t> mark(l.entries.size(), 0);   // 1 shown before, 2 shown now, 4 moved, 8 changed
    for (uint32_t i : p.order)
        if (i < mark.size())
            mark[i] |= 1;
    for (uint32_t i : next)
        mark[i] |= 2;
    for (uint32_t i : moved)
        mark[i] |= 4;
    for (uint32_t i : changed)
        mark[i] |= 8;

    // The rows that stay must stay in their order; when they do not (should
    // not happen), the list starts again.
    std::vector<uint32_t> stay_old, stay_new;
    for (uint32_t i : p.order)
        if (i < mark.size() && (mark[i] & 2) && !(mark[i] & 4))
            stay_old.push_back(i);
    for (uint32_t i : next)
        if ((mark[i] & 1) && !(mark[i] & 4))
            stay_new.push_back(i);

    const uint32_t cur_entry = p.cursor >= 0 && (size_t)p.cursor < p.order.size() ? p.order[(size_t)p.cursor] : kNone;
    const uint32_t anc_entry = p.anchor >= 0 && (size_t)p.anchor < p.order.size() ? p.order[(size_t)p.anchor] : kNone;
    p.model.forget();

    if (stay_old != stay_new) {
        p.order = std::move(next);
        clear_picked(p);
        rows_reset(p);
        p.st.reselectAll = true;   // reorder() selects it all again
        return;
    }

    // Removed, from the back: runs of rows that went, as one notice each.
    {
        int i = (int)p.order.size() - 1;
        while (i >= 0) {
            const uint32_t e = p.order[(size_t)i];
            if (e < mark.size() && (mark[e] & 2) && !(mark[e] & 4)) {
                --i;
                continue;
            }
            int last = i;
            while (i >= 0) {
                const uint32_t f = p.order[(size_t)i];
                if (f < mark.size() && (mark[f] & 2) && !(mark[f] & 4))
                    break;
                --i;
            }
            const int first = i + 1;
            if ((size_t)last < p.picked.size())
                p.picked.erase(p.picked.begin() + first, p.picked.begin() + last + 1);
            rows_removed(p,first, last);
        }
    }
    p.order = std::move(next);
    // Inserted, in order: runs of rows that came.
    {
        const int n = (int)p.order.size();
        int       j = 0;
        while (j < n) {
            const uint32_t e = p.order[(size_t)j];
            if ((mark[e] & 1) && !(mark[e] & 4)) {
                ++j;
                continue;
            }
            const int first = j;
            while (j < n && !((mark[p.order[(size_t)j]] & 1) && !(mark[p.order[(size_t)j]] & 4)))
                ++j;
            if ((size_t)first <= p.picked.size())
                p.picked.insert(p.picked.begin() + first, (size_t)(j - first), (uint8_t)0);
            rows_inserted(p,first, j - 1);
        }
        for (int k = 0; k < n; ++k) {
            const uint32_t e = p.order[(size_t)k];
            if ((mark[e] & 8) && (mark[e] & 1) && !(mark[e] & 4))
                p.model.changed(k, k);
        }
    }
    p.picked.resize(p.order.size(), 0);
    // The List and Icons views' cursor and anchor follow their entries.
    p.cursor = p.anchor = -1;
    for (size_t k = 0; k < p.order.size(); ++k) {
        if (p.order[k] == cur_entry)
            p.cursor = (int)k;
        if (p.order[k] == anc_entry)
            p.anchor = (int)k;
    }
    int count = 0;
    for (uint8_t on : p.picked)
        count += on ? 1 : 0;
    p.st.pickedCount = count;
    p.st.cursor      = p.cursor;
}

// A batch of a few names come or gone, none moved, no filter: their rows put
// in or taken out where they are, each found by a binary search in the rows
// shown (they are the sorted order less what is hidden) -- the whole order was
// made anew for each such batch, and the selection and the scroll carried
// across it: about eight passes over the folder on the frame thread, twice for
// a temporary file made and deleted in a folder of 500,000. False when the
// batch is not one of these (the whole way is taken then). `p.sorted` is
// already as the batch left it.
bool commit_rows_moved(Pane& p, const Changes& ch);

bool commit_rows(Pane& p, const Changes& ch)
{
    if (!order_searchable(p) || ch.added.size() + ch.removed.size() + ch.moved.size() > 256)
        return false;
    if (!ch.moved.empty())
        return commit_rows_moved(p, ch);
    const Listing& l    = *p.listing;
    const uint32_t hide = hidden_mask();
    auto less = [&](uint32_t a, uint32_t b) { return sort_less(l, p.sort, a, b); };
    // An entry's row, -1 when it is not shown. (A gone entry keeps its record
    // as it was: it is still found where it stood.)
    auto row_of = [&](uint32_t e) -> int {
        const auto it = std::lower_bound(p.order.begin(), p.order.end(), e, less);
        return it != p.order.end() && *it == e ? (int)(it - p.order.begin()) : -1;
    };
    auto shows = [&](uint32_t e) {
        const Entry& x = l.entries[e];
        return !(x.flags & kGone) && !(x.attrs & hide) && !staging(l, x);
    };
    // One that changed so that it shows or hides now: the whole way.
    for (uint32_t e : ch.changed)
        if (shows(e) != (row_of(e) >= 0))
            return false;
    std::vector<int> gone_rows;
    for (uint32_t e : ch.removed) {
        const int r = row_of(e);
        if (r >= 0)
            gone_rows.push_back(r);
    }
    std::sort(gone_rows.begin(), gone_rows.end());
    gone_rows.erase(std::unique(gone_rows.begin(), gone_rows.end()), gone_rows.end());
    std::vector<uint32_t> come;
    for (uint32_t e : ch.added)
        if (shows(e))
            come.push_back(e);
    std::sort(come.begin(), come.end(), less);

    const int n = (int)p.order.size();
    p.picked.resize((size_t)n, 0);
    // What is selected and where the keys are (the details table's, through
    // what it has yet to take), and the row the view is held at -- as reorder().
    Runs runs;
    int  current = -1;
    if (p.view == 0)
        table_selection(p, runs, current);
    auto stays = [&](int r) { return !std::binary_search(gone_rows.begin(), gone_rows.end(), r); };
    const int keys = p.view == 0 ? current : p.cursor;
    int       anchor = -1;
    if (keys >= 0 && keys < n && keys >= p.view_first && keys <= p.view_last && stays(keys))
        anchor = keys;
    for (int r = p.view_first < 0 ? 0 : p.view_first; anchor < 0 && r <= p.view_last && r < n; ++r)
        if (stays(r))
            anchor = r;
    const uint32_t anchor_e = anchor >= 0 ? p.order[(size_t)anchor] : kNone;

    p.model.forget();
    // The rows as they are after the batch, in one pass: those gone left out,
    // those come merged in where they go (each was an erase or an insert that
    // moved the rest of the order and the marks -- up to 256 a batch, 2.5 MB
    // moved each in a folder of 500,000). An entry come goes before the first
    // row that stays and comes after it (std::upper_bound's place, as before).
    // The List and Icons views' cursor and anchor follow their entries; one
    // whose row went is none.
    std::vector<int> come_at;   // the new rows' places in the order now, ascending
    {
        std::vector<uint32_t> next;
        std::vector<uint8_t>  next_picked;
        next.reserve(p.order.size() - gone_rows.size() + come.size());
        next_picked.reserve(next.capacity());
        come_at.reserve(come.size());
        int    new_cursor = -1, new_anchor = -1;
        size_t g = 0, c = 0;
        for (int r = 0; r <= n; ++r) {
            if (r < n && g < gone_rows.size() && gone_rows[g] == r) {
                ++g;
                continue;
            }
            while (c < come.size() && (r == n || less(come[c], p.order[(size_t)r]))) {
                come_at.push_back((int)next.size());
                next.push_back(come[c++]);
                next_picked.push_back(0);
            }
            if (r == n)
                break;
            if (r == p.cursor)
                new_cursor = (int)next.size();
            if (r == p.anchor)
                new_anchor = (int)next.size();
            next.push_back(p.order[(size_t)r]);
            next_picked.push_back(p.picked[(size_t)r]);
        }
        p.order.swap(next);
        p.picked.swap(next_picked);
        p.cursor = new_cursor;
        p.anchor = new_anchor;
    }
    // The notices, as they were told: those gone from the bottom (rows as they
    // were), a run of rows a notice; then those come, in order, side by side
    // one notice (rows as they are now).
    std::vector<Pane::RowOp> ops;
    for (size_t k = gone_rows.size(); k-- > 0;) {
        const int last  = gone_rows[k];
        int       first = last;
        while (k > 0 && gone_rows[k - 1] == first - 1)
            first = gone_rows[--k];
        rows_removed(p, first, last);
        ops.push_back({ 1, first, last });
    }
    for (size_t k = 0; k < come_at.size();) {
        const int first = come_at[k];
        int       last  = first;
        while (k + 1 < come_at.size() && come_at[k + 1] == last + 1)
            last = come_at[++k];
        ++k;
        rows_inserted(p, first, last);
        ops.push_back({ 0, first, last });
    }

    // The selection where its rows went (a row that came inside a selected
    // run is not of it), handed to the table with the rows it has yet to take.
    if (p.view == 0) {
        map_runs(ops, runs, current);
        if (table_behind(p) && (!runs.empty() || current >= 0))
            arm_selection(p, runs, current);
    } else {
        int count = 0;
        for (uint8_t on : p.picked)
            count += on ? 1 : 0;
        p.st.pickedCount = count;
        p.st.cursor      = p.cursor;
    }
    // What was in view stays where it was (at the very top it stays at the top).
    const int cols = p.view_cols > 0 ? p.view_cols : 1;
    if (p.scroll_y > 0.5 && anchor_e != kNone) {
        const int now = row_of(anchor_e);
        if (now >= 0 && now / cols != anchor / cols) {
            const double y = p.scroll_y + (double)(now / cols - anchor / cols) * p.view_unit;
            p.scroll_y      = y < 0.0 ? 0.0 : y;
            p.st.keepScroll = p.scroll_y;
            ++p.st.keepSerial;
        }
    }
    {
        std::vector<int> shown;
        shown.reserve(ch.changed.size());
        for (uint32_t e : ch.changed) {
            const int r = row_of(e);
            if (r >= 0)
                shown.push_back(r);
        }
        rows_changed(p, shown);
    }
    p.st.reselectAll = false;
    p.st.total       = (int)p.order.size();
    p.st.fullMatches = 0;
    return true;
}

// commit_rows() for a batch with entries that may have moved in the order too
// (a file growing in a list sorted by size or by date: the common case). It
// went the whole way -- the order made anew from the folder, then walked four
// or five times (reorder, settle_moved, reorder_rows), with two arrays the size
// of the listing and a hash map, every 600 ms while the file grew. Here: one
// pass that finds the rows of the batch's entries (a moved one's old row cannot
// be searched for: its sort value is another now), one merge pass, notices for
// what went and came. A moved entry that is still between the same rows stays
// where it is and is only drawn again (what settle_moved did: its selection,
// and a name being typed on it, stay); one that is somewhere else goes out and
// comes in at its place, still selected when it was (as reorder() kept it).
// Same conditions as commit_rows(); `p.sorted` is already as the batch left it.
bool commit_rows_moved(Pane& p, const Changes& ch)
{
    const Listing& l    = *p.listing;
    const uint32_t hide = hidden_mask();
    const int      n    = (int)p.order.size();
    auto less  = [&](uint32_t a, uint32_t b) { return sort_less(l, p.sort, a, b); };
    auto shows = [&](uint32_t e) {
        const Entry& x = l.entries[e];
        return !(x.flags & kGone) && !(x.attrs & hide) && !staging(l, x);
    };
    // Each entry of the batch, and each selected one: 1 gone, 2 moved, 4
    // changed, 8 selected, 16 a moved one that stays where it is, 32 a changed
    // one that was shown, 64 a moved one that was shown.
    std::vector<uint8_t> mark(l.entries.size(), 0);
    for (uint32_t e : ch.removed)
        mark[e] |= 1;
    for (uint32_t e : ch.moved)
        mark[e] |= 2;
    for (uint32_t e : ch.changed)
        mark[e] |= 4;
    // What is selected and where the keys are: the details table's (through
    // what it has yet to take), or the List and Icons views' own.
    Runs runs;
    int  current = -1;
    if (p.view == 0)
        table_selection(p, runs, current);
    else
        p.picked.resize((size_t)n, 0);
    for (const std::pair<int, int>& r : runs)
        for (int row = r.first; row <= r.second && row < n; ++row)
            mark[p.order[(size_t)row]] |= 8;
    const int      keys  = p.view == 0 ? current : p.cursor;
    const uint32_t cur_e = keys >= 0 && keys < n ? p.order[(size_t)keys] : kNone;
    const uint32_t anc_e = p.view != 0 && p.anchor >= 0 && p.anchor < n ? p.order[(size_t)p.anchor] : kNone;

    // One pass: the rows of the batch's entries; the rows that stay (neither
    // gone nor moved), in order, for the moved ones' new places.
    std::vector<int>      gone_rows;               // ascending
    std::vector<uint32_t> stay;                    // entries, in their order
    struct Moved
    {
        uint32_t e;
        int      old_row  = -1;
        size_t   old_slot = 0;                     // how many staying rows were before it
    };
    std::vector<Moved> moved;
    moved.reserve(ch.moved.size());
    stay.reserve((size_t)n);
    size_t changed_found = 0;
    for (int r = 0; r < n; ++r) {
        const uint32_t e = p.order[(size_t)r];
        const uint8_t  m = mark[e];
        if (p.view != 0 && p.picked[(size_t)r])
            mark[e] |= 8;
        if (m & 1) {
            gone_rows.push_back(r);
            continue;
        }
        if (m & 2) {
            moved.push_back(Moved{ e, r, stay.size() });
            mark[e] |= 64;
            continue;
        }
        if (m & 4) {
            if (!shows(e))
                return false;   // hidden now (its Hidden attribute): the whole way
            mark[e] |= 32;      // (shown, and still)
            ++changed_found;
        }
        stay.push_back(e);
    }
    // A changed one that was not shown and shows now: the whole way too.
    if (changed_found != ch.changed.size())
        for (uint32_t e : ch.changed)
            if (!(mark[e] & 32) && shows(e))
                return false;
    // The moved ones (shown before or not) and the new: where each goes.
    std::vector<uint32_t> come;
    for (uint32_t e : ch.added)
        if (shows(e))
            come.push_back(e);
    {
        // Each moved one shown before and still shown: at its old slot among
        // the staying rows, it stays. Two of them in one slot do not (their
        // order between themselves may be another now).
        std::unordered_map<size_t, int> per_slot;
        std::vector<size_t>             new_slot(moved.size(), 0);
        for (size_t k = 0; k < moved.size(); ++k) {
            if (!shows(moved[k].e))
                continue;
            new_slot[k] = (size_t)(std::upper_bound(stay.begin(), stay.end(), moved[k].e, less) - stay.begin());
            if (new_slot[k] == moved[k].old_slot)
                ++per_slot[new_slot[k]];
        }
        for (size_t k = 0; k < moved.size(); ++k) {
            const Moved& m = moved[k];
            if (shows(m.e) && new_slot[k] == m.old_slot && per_slot[m.old_slot] == 1)
                mark[m.e] |= 16;   // stays where it is
            else {
                gone_rows.push_back(m.old_row);
                if (shows(m.e))
                    come.push_back(m.e);
            }
        }
        // The moved ones that were not shown and show now. (By their mark: each
        // was looked for among the shown ones, up to 256 x 256 a batch.)
        for (uint32_t e : ch.moved)
            if (!(mark[e] & 64) && shows(e))
                come.push_back(e);
    }
    std::sort(gone_rows.begin(), gone_rows.end());
    std::sort(come.begin(), come.end(), less);

    // The row the view is held at (as reorder()): the one under the keys when
    // in view and staying, else the first in view that stays.
    auto stays = [&](int r) { return !std::binary_search(gone_rows.begin(), gone_rows.end(), r); };
    int anchor = -1;
    if (keys >= 0 && keys < n && keys >= p.view_first && keys <= p.view_last && stays(keys))
        anchor = keys;
    for (int r = p.view_first < 0 ? 0 : p.view_first; anchor < 0 && r <= p.view_last && r < n; ++r)
        if (stays(r))
            anchor = r;
    const uint32_t anchor_e = anchor >= 0 ? p.order[(size_t)anchor] : kNone;

    // The merge: the rows as they are after the batch, with where the new
    // ones went, the selection, the keys and the rows to draw again.
    p.model.forget();
    std::vector<uint32_t> next;
    std::vector<uint8_t>  next_picked;
    std::vector<int>      come_at;
    std::vector<int>      redraw;
    Runs                  now;
    int                   cur_now = -1, anc_now = -1, anchor_now = -1, count = 0;
    next.reserve((size_t)n - gone_rows.size() + come.size());
    if (p.view != 0)
        next_picked.reserve(next.capacity());
    auto put = [&](uint32_t e, bool came) {
        const int row = (int)next.size();
        next.push_back(e);
        if (came)
            come_at.push_back(row);
        else if (mark[e] & (4 | 16))
            redraw.push_back(row);
        const bool sel = (mark[e] & 8) != 0;
        if (p.view != 0)
            next_picked.push_back(sel ? 1 : 0);
        if (sel) {
            ++count;
            if (!now.empty() && now.back().second + 1 == row)
                now.back().second = row;
            else
                now.push_back({ row, row });
        }
        if (e == cur_e)
            cur_now = row;
        if (e == anc_e)
            anc_now = row;
        if (e == anchor_e)
            anchor_now = row;
    };
    size_t g = 0, c = 0;
    for (int r = 0; r <= n; ++r) {
        if (r < n && g < gone_rows.size() && gone_rows[g] == r) {
            ++g;
            continue;
        }
        while (c < come.size() && (r == n || less(come[c], p.order[(size_t)r])))
            put(come[c++], true);
        if (r == n)
            break;
        put(p.order[(size_t)r], false);
    }

    // The notices: what went, from the bottom (rows as they were), a run a
    // notice; then what came, in order (rows as they are now).
    for (size_t k = gone_rows.size(); k-- > 0;) {
        const int last  = gone_rows[k];
        int       first = last;
        while (k > 0 && gone_rows[k - 1] == first - 1)
            first = gone_rows[--k];
        rows_removed(p, first, last);
    }
    p.order.swap(next);
    for (size_t k = 0; k < come_at.size();) {
        const int first = come_at[k];
        int       last  = first;
        while (k + 1 < come_at.size() && come_at[k + 1] == last + 1)
            last = come_at[++k];
        ++k;
        rows_inserted(p, first, last);
    }

    // The selection on its entries, wherever they went (a moved one stays
    // selected), handed to the table with the rows it has yet to take.
    if (p.view == 0) {
        if (table_behind(p) && (!now.empty() || cur_now >= 0))
            arm_selection(p, now, cur_now);
    } else {
        p.picked.swap(next_picked);
        p.cursor         = cur_now;
        p.anchor         = anc_now;
        p.st.pickedCount = count;
        p.st.cursor      = p.cursor;
    }
    // What was in view stays where it was (at the very top it stays at the top).
    const int cols = p.view_cols > 0 ? p.view_cols : 1;
    if (p.scroll_y > 0.5 && anchor >= 0 && anchor_now >= 0 && anchor_now / cols != anchor / cols) {
        const double y = p.scroll_y + (double)(anchor_now / cols - anchor / cols) * p.view_unit;
        p.scroll_y      = y < 0.0 ? 0.0 : y;
        p.st.keepScroll = p.scroll_y;
        ++p.st.keepSerial;
    }
    rows_changed(p, redraw);
    p.st.reselectAll = false;
    p.st.total       = (int)p.order.size();
    p.st.fullMatches = 0;
    return true;
}

// What a batch did, into the order the folder is sorted in and the rows shown.
// `on_disk`: the folder itself changed (a watch's batch, a read compared) --
// not only what Filo shows of it (a folder's size arrived, or is being added up).
void commit(Pane& p, Changes& ch, bool on_disk = true)
{
    if (ch.removed.empty() && ch.added.empty() && ch.moved.empty() && ch.changed.empty())
        return;
    // Something in this folder changed: the size kept for it, and for every
    // folder holding it, is no longer right (a folder emptied while we were
    // in it came back with its old size, sorted where it no longer belongs).
    // Not for a size that only arrived: that dropped the kept sizes of this
    // folder and of every folder above it each time one was merely looked at,
    // so going back up added them all up again.
    if (on_disk && !shellfolder::is_shell(p.path))
        sizes::forget(p.path);
    if (on_disk)
        hash_soon(p);   // a file written to is hashed again, one that came is hashed
    Listing& l = *p.listing;
    // An entry added and then changed in the same batch is only added.
    {
        std::vector<uint8_t> seen(l.entries.size(), 0);
        for (uint32_t i : ch.added)
            seen[i] = 1;
        for (uint32_t i : ch.removed)
            seen[i] = 2;
        auto keep = [&](std::vector<uint32_t>& v) {
            std::vector<uint32_t> out;
            for (uint32_t i : v)
                if (!seen[i]) {
                    out.push_back(i);
                    seen[i] = 3;
                }
            v.swap(out);
        };
        keep(ch.moved);
        keep(ch.changed);
        std::vector<uint32_t> added;
        for (uint32_t i : ch.added)
            if (!(l.entries[i].flags & kGone))
                added.push_back(i);
        ch.added.swap(added);
    }

    // Only changed where they stand (a file growing in a list sorted by name, a
    // folder's size arriving in one sorted by date): the rows are drawn again,
    // nothing else -- each such batch made the whole order anew, about six
    // passes over the folder on the frame thread, every 600 ms while a log was
    // written in a folder of 500,000. Unless what changed shows or hides it
    // (its Hidden attribute), which the slow way below sees to.
    if (ch.added.empty() && ch.removed.empty() && ch.moved.empty() && !deep_view(p) && !p.sorting) {
        std::unordered_map<uint32_t, int> rows;
        for (uint32_t i : ch.changed)
            rows.emplace(i, -1);
        // With no filter the rows are the sorted order less what is hidden
        // (commit_rows' conditions), and these entries' sort values did not
        // change: each row is one binary search. It was a pass over every row
        // with a hash lookup each -- 500,000 a batch, every 600 ms while a log
        // grew in a big folder, and all the way to the end whenever the entry
        // changed was a hidden one.
        if (order_searchable(p)) {
            auto less = [&](uint32_t a, uint32_t b) { return sort_less(l, p.sort, a, b); };
            for (auto& it : rows) {
                const auto at = std::lower_bound(p.order.begin(), p.order.end(), it.first, less);
                if (at != p.order.end() && *at == it.first)
                    it.second = (int)(at - p.order.begin());
            }
        } else {
            size_t seen = 0;
            for (size_t r = 0; r < p.order.size() && seen < rows.size(); ++r) {
                const auto it = rows.find(p.order[r]);
                if (it != rows.end()) {
                    it->second = (int)r;
                    ++seen;
                }
            }
        }
        const uint32_t hide  = hidden_mask();
        const bool     noext = match_noext(p.filter);
        bool           still = true;
        for (const auto& it : rows) {
            const Entry& e     = l.entries[it.first];
            const bool   shows = !(e.attrs & hide) && !staging(l, e) &&
                               (p.filter.empty() ||
                                match(l.name(e), shown_len(e, noext), p.filter.data(), (int)p.filter.size(), p.partial) > 0);
            if (shows != (it.second >= 0)) {
                still = false;
                break;
            }
        }
        if (still) {
            p.model.forget();
            std::vector<int> shown;
            shown.reserve(rows.size());
            for (const auto& it : rows)
                if (it.second >= 0)
                    shown.push_back(it.second);
            rows_changed(p, shown);
            say_counts(p);
            try_focus(p);
            return;
        }
    }

    // The sorted order: those gone or moved out, the new and the moved put in.
    std::vector<uint32_t> in = ch.added;
    in.insert(in.end(), ch.moved.begin(), ch.moved.end());
    {
        std::vector<uint8_t> out(l.entries.size(), 0);
        for (uint32_t i : ch.removed)
            out[i] = 1;
        for (uint32_t i : ch.moved)
            out[i] = 1;
        size_t w = 0;
        for (size_t k = 0; k < p.sorted.size(); ++k)
            if (!out[p.sorted[k]])
                p.sorted[w++] = p.sorted[k];
        p.sorted.resize(w);
    }
    if (p.sorting) {
        // The worker's order takes them in when it ends (resort(): sort_late).
        p.sorted.insert(p.sorted.end(), in.begin(), in.end());
        p.sort_late.insert(p.sort_late.end(), in.begin(), in.end());
    }
    else if (in.size() <= 8)
        for (uint32_t i : in)
            p.sorted.insert(p.sorted.begin() + (ptrdiff_t)sort_place(l, p.sort, p.sorted, i), i);
    else {
        // The new and moved sorted among themselves, then merged in one pass:
        // each one's place found by a binary search from the last one's, the
        // runs between copied whole -- k log n comparisons (a sort by Type
        // looks a type name up at each), not one for every row.
        // It was the whole folder sorted again on the frame thread past 256 of
        // them (a copy into a folder of 500,000: hundreds of ms every batch),
        // and an insert -- the whole order moved -- for each one below that.
        // The same order a full sort gives: sort_less never calls two entries
        // equal (ties go by index).
        auto less = [&](uint32_t a, uint32_t b) { return sort_less(l, p.sort, a, b); };
        std::sort(in.begin(), in.end(), less);
        std::vector<uint32_t> merged;
        merged.reserve(p.sorted.size() + in.size());
        auto from = p.sorted.cbegin();
        for (uint32_t i : in) {
            const auto at = std::upper_bound(from, p.sorted.cend(), i, less);
            merged.insert(merged.end(), from, at);
            merged.push_back(i);
            from = at;
        }
        merged.insert(merged.end(), from, p.sorted.cend());
        p.sorted.swap(merged);
    }

    if (deep_view(p)) {   // the list shows what the subfolders hold, not this
        say_counts(p);
        return;
    }
    if (commit_rows(p, ch)) {
        note_order(p);
        say_counts(p);
        try_focus(p);
        return;
    }
    std::vector<uint32_t> next;
    int                   full = 0, total = 0;
    compute_order(p, next, full, total);
    p.st.fullMatches = full;
    p.st.total       = total;
    reorder(p, next, ch.moved, ch.changed);
    note_order(p);
    say_counts(p);
    try_focus(p);
}

// The folder's entries as `fresh` has them (it was read again): every
// difference applied as a change. Frame thread; about 100 ms a million entries.
// `whole`: `fresh` is all of the folder. A read that stopped part way (a share
// that dropped mid-read) says only what it reached: what it did not reach is
// not taken as gone (it was: rows vanished on F5 until the next good read).
void apply_fresh(Pane& p, const Listing& fresh, bool whole)
{
    writable(p);
    ensure_index(p);
    Changes              ch;
    std::vector<uint8_t> touched(p.listing->entries.size(), 0);
    for (const Entry& e : fresh.entries) {
        const uint32_t at = upsert(p, fresh, e, ch);
        if (at < touched.size())
            touched[at] = 1;
    }
    for (size_t i = 0; whole && i < touched.size(); ++i)
        if (!touched[i] && !(p.listing->entries[i].flags & kGone))
            remove_entry(p, (uint32_t)i, ch);
    commit(p, ch);
    compact(p);
    size_new_now(p);
}

// The folder read again (overflow, F5, a place with no watch) and compared:
// what is selected and where the list is stay.
void resync_device(Pane& p, bool fresh);

void resync(Pane& p)
{
    if (mtp::is_mtp(p.path) && !p.preview) {
        resync_device(p, false);
        return;
    }
    if (shellfolder::is_shell(p.path) || is_server(p.path) || p.preview) {
        read(p);
        return;
    }
    if (p.st.loading)
        return;   // the read running sees it
    // One at a time: asked again while one runs (a long copy into the folder
    // asks at every batch), it runs once more when that one ends -- they piled
    // up on a share that takes seconds to list.
    if (p.resync_running != 0) {
        p.resync_more = true;
        return;
    }
    static uint32_t    s_next = 0;
    const uint32_t     token  = ++s_next == 0 ? ++s_next : s_next;
    p.resync_running          = token;
    p.resync_more             = false;
    const int          id  = p.id;
    const uint32_t     gen = p.read_gen;
    const fx::PathStr  dir = p.path;
    work::run("bridge: resync", [id, gen, dir, token] {
        const auto            t0 = std::chrono::steady_clock::now();
        auto                  fresh = std::make_shared<Listing>();
        std::atomic<bool>     never{ false };
        read_unheld(dir, never, [&] { enumerate(dir, *fresh, never); });
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        dil::post([id, gen, fresh, ms, token] {
            Pane* q = find(id);
            if (!q || q->closed)
                return;
            // Asked for again while it ran: once more, after a pause as long as
            // this read took (300 ms at least) -- a share is not listed back to
            // back for as long as a copy into it goes on. Until then this one
            // still counts as running, so asks meanwhile wait for that.
            if (q->resync_running == token && q->resync_more) {
                q->resync_more = false;
                const int pause = std::max(300, (int)ms);
                dil::after(pause, [id, gen, token] {
                    Pane* r = find(id);
                    if (!r || r->resync_running != token)
                        return;
                    // Asked for by another folder gone to meanwhile, or still this one's turn.
                    const bool more   = r->resync_more;
                    r->resync_running = 0;
                    r->resync_more    = false;
                    if (!r->closed && (r->read_gen == gen || more))
                        resync(*r);
                });
            } else if (q->resync_running == token)
                q->resync_running = 0;
            if (q->read_gen != gen || q->st.loading)
                return;
            if (fresh->error && fresh->entries.empty()) {
                // The folder is not there any more: the window leaves it (as
                // its watch ending would have it).
                if (fresh->error == os::err::not_found || fresh->error == os::err::path_not_found) {
                    watch_failed(*q);
                    return;
                }
                q->st.error = error_text(fresh->error);
                return;
            }
            // Read again: an error said before (a first read that failed, a
            // re-read that hit a share's hiccup) is no longer so. It stayed drawn
            // over the rows after F5 brought them back (resync_device clears it too).
            q->st.error.clear();
            apply_fresh(*q, *fresh, fresh->error == 0);
            if (fresh->error)
                note(id, "Only part of the folder could be read again: " + error_text(fresh->error), 8000);
            q->st.loadMs = ms;
        });
    });
}

// What a device's folder is to the user, by its error (src/mtp.h's codes).
std::string device_error(const fx::PathStr& path, uint32_t code)
{
    if (code == os::err::not_ready) {
        mtp::Device d;
        if (mtp::device_of(path, d) && !d.note.empty())
            return narrow(d.note);
        return "The device shows no storage now (is it locked?)";
    }
    if (code == os::err::unplugged)
        return "The device is not connected";
    if (code == os::err::path_not_found)
        return "This folder is no longer on the device";
    if (code == os::err::failure)
        return "The device did not answer";
    return error_text(code);
}

// A device's folder compared with what it holds now -- from what the engine
// keeps (its events already applied there), or (`fresh`, F5) asked anew.
// What is selected and where the list is stay.
void resync_device(Pane& p, bool fresh)
{
    // A device's own listing (its storages) or all of them: read whole (their
    // entries are named otherwise than their paths, which a compare cannot keep).
    mtp::Where w;
    if (!mtp::split(p.path, w) || !w.storage) {
        p.mtp_fresh = p.mtp_fresh || fresh;
        read(p);
        return;
    }
    if (p.st.loading) {
        p.mtp_fresh = p.mtp_fresh || fresh;
        return;   // the read running sees it
    }
    // One at a time: two running at once (a device event and F5) could end in
    // either order, and an older listing applied last put back what the newer
    // one had taken out. Asked for while one runs: once more when it ends (an
    // F5 among those asks keeps its "fresh").
    if (p.mtp_resync_running != 0) {
        p.mtp_resync_more  = true;
        p.mtp_resync_fresh = p.mtp_resync_fresh || fresh;
        return;
    }
    static uint32_t s_next = 0;
    const uint32_t  token  = ++s_next == 0 ? ++s_next : s_next;
    p.mtp_resync_running   = token;
    p.mtp_resync_more      = false;
    p.mtp_resync_fresh     = false;
    const int          id  = p.id;
    const uint32_t     gen = p.read_gen;
    const fx::PathStr  dir = p.path;
    work::run("bridge: resync_device", [id, gen, dir, fresh, token] {
        const auto        t0    = std::chrono::steady_clock::now();
        auto              now   = std::make_shared<Listing>();
        std::atomic<bool> never{ false };
        mtp::list(dir, *now, never, fresh);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        dil::post([id, gen, now, ms, fresh, token] {
            Pane* q = find(id);
            if (!q || q->closed)
                return;
            // The next one asked for meanwhile: after this one is applied (it
            // compares with what the window shows then).
            bool again = false, again_fresh = false;
            if (q->mtp_resync_running == token) {
                q->mtp_resync_running = 0;
                again                 = q->mtp_resync_more;
                again_fresh           = q->mtp_resync_fresh;
                q->mtp_resync_more    = false;
                q->mtp_resync_fresh   = false;
            }
            struct Again
            {
                int  id;
                bool on, fresh;
                ~Again()
                {
                    Pane* r = on ? find(id) : nullptr;
                    if (r && !r->closed && mtp::is_mtp(r->path))
                        resync_device(*r, fresh);
                }
            } then{ id, again, again_fresh };
            if (q->read_gen != gen || q->st.loading)
                return;
            if (now->error) {
                // Gone (deleted on the phone): up to the nearest folder still
                // there; the device gone or locked: the list says why.
                if (now->error == os::err::path_not_found) {
                    fx::PathStr up = up_of(q->path);
                    navigate(*q, up, false);
                    return;
                }
                q->st.error = device_error(q->path, now->error);
                return;
            }
            q->st.error.clear();
            apply_fresh(*q, *now, true);
            if (fresh)
                q->st.loadMs = ms;
        });
    });
}

// What a device folder holds changed (its event, Filo's own operation): the
// windows showing it compare, a moment later (an upload of many files is an
// event each), and the trees that have it open read it again.
void device_folder_changed(const fx::PathStr& folder)
{
    const fx::PathStr key = [&] {
        fx::PathStr k = folder;
        fold(k);
        return k;
    }();
    for (auto& it : g_panes) {
        Pane& p = *it.second;
        if (p.closed || !mtp::is_mtp(p.path))
            continue;
        fx::PathStr k = p.path;
        fold(k);
        if (k != key)
            continue;
        const int id = p.id;
        p.mtp_soon.cancel();
        p.mtp_soon = dil::after(120, [id] {
            Pane* q = find(id);
            if (q && !q->closed && mtp::is_mtp(q->path))
                resync(*q);
        });
    }
    tree::folder_changed(folder);
}

void refresh_drives();
void device_rows_soon();

// A device came, went, was unlocked (its storages came) or its free space
// changed: the tiles, the trees, and the windows showing one follow.
// A phone or camera another program holds, where that program can be asked
// to let go (the desktop's own phone folder, ejected): asked of the user
// first, once for each time the device is plugged in, in the window in front.
// (Never on Windows: its driver shares a device.)
std::set<fx::PathStr> g_device_asked;
fx::PathStr           g_device_asking;   // the one the open question is about

void ask_for_devices()
{
    const std::vector<mtp::Device> all = mtp::devices();
    for (auto it = g_device_asked.begin(); it != g_device_asked.end();) {
        bool there = false;
        for (const mtp::Device& d : all)
            there = there || d.key == *it;
        it = there ? std::next(it) : g_device_asked.erase(it);
    }
    if (!g_device_asking.empty())
        return;   // one question at a time: the next device at the answer
    for (const mtp::Device& d : all) {
        if (!d.asks || d.key.empty() || g_device_asked.count(d.key))
            continue;
        Pane* p = find(g_front);
        if (!p || p->closed)
            for (auto& it : g_panes)
                if (!it.second->closed)
                    p = it.second.get();
        if (!p || p->closed)
            return;   // no window to ask in: at the next change
        g_device_asked.insert(d.key);
        g_device_asking      = d.key;
        p->st.deviceAskName  = narrow(d.name);
        p->st.deviceAskText  = narrow(d.note) + ".\n\nFilo can eject it there and use it itself. While Filo has it, no other "
                               "program does; plugged in again, it is the desktop's again.";
        ++p->st.deviceAskSerial;
        return;
    }
}

void devices_changed()
{
    ask_for_devices();
    // A storage's size walk on a device that went: stopped.
    for (auto& it : g_storage_walks) {
        mtp::Where w;
        if (mtp::split(it.first, w) && !w.device.empty() && !mtp::present(w.device))
            it.second->store(true);
    }
    // Only the devices' rows: a phone's events say nothing of the disks, and
    // each (one a file written while copying to a phone) asked every disk again.
    device_rows_soon();
    tree::devices_changed();
    // Recent and Pinned rows of a device's folders: by its name now it is known.
    tree::recent_changed();
    tree::pins_changed();
    for (auto& it : g_panes) {
        Pane& p = *it.second;
        // A phone the shell's path named, open now: its folder.
        if (!p.closed && !p.shell_device.empty()) {
            const fx::PathStr device = mtp::from_shell(p.shell_device);
            if (!device.empty()) {
                p.shell_device.clear();
                navigate(p, device, true);
                continue;
            }
        }
        if (p.closed || !mtp::is_mtp(p.path))
            continue;
        mtp::Where w;
        mtp::split(p.path, w);
        mtp::Device d;
        if (!w.device.empty() && !mtp::present(w.device)) {
            // Unplugged: to where the drives are, saying so.
            navigate(p, top_place(), false);
            note(p.id, "The device was disconnected", 6000);
            continue;
        }
        say_place(p);   // its name, its storages' names
        // Could not be read (locked, no storage yet): read now that it may be.
        if (!p.st.error.empty() && !p.st.loading && mtp::device(w.device, d) && !d.storages.empty())
            read(p);
    }
}

// The watch ended: the folder is gone (the window goes to the nearest folder
// still there, as Explorer's does), or it can no longer be watched (a
// change is then seen on F5, or after Filo's own operations).
void watch_failed_then(Pane& p, bool there, const fx::PathStr& up);

// `path` with `from` (it, or a folder above it) renamed or moved to `to`; ""
// when `path` is not under `from`.
fx::PathStr moved_path(const fx::PathStr& path, const fx::PathStr& from, const fx::PathStr& to)
{
    if (from.empty() || to.empty() || !path_within(path, from))
        return fx::PathStr();
    size_t f = from.size();
    while (f > 0 && from[f - 1] == fx::kSep)
        --f;
    fx::PathStr out = to;
    while (out.size() > fx::kRootLen && out.back() == fx::kSep)
        out.pop_back();
    return out + path.substr(f);
}

// The window's folder was renamed or moved (it, or a folder above it): the
// window goes with it, as Explorer's does, at the same scroll and on the same
// item -- it went up to the nearest folder that still had the old path, the
// renamed one not even selected there. Its Back and Forward follow too.
void follow_to(Pane& p, const fx::PathStr& to)
{
    if (to.empty() || p.closed)
        return;
    const double y = p.scroll_y;
    // What the folder's own rows are filtered by stays on: it is the same
    // folder under another name (navigate() ends every search, as for a folder
    // gone to). A search of the subfolders is a walk, and that one ends.
    const fx::PathStr  filter       = deep_view(p) ? fx::PathStr() : p.filter;
    const std::string  filter_shown = p.st.filter;
    fx::PathStr item;
    if (!deep_view(p) && !p.st.loading) {
        const int row = p.view == 0 ? (p.table ? p.table->current_row() : -1) : p.cursor;
        if (row >= 0 && row < (int)p.order.size()) {
            const Listing& l = *p.listing;
            const Entry&   e = l.entries[p.order[(size_t)row]];
            item.assign(l.name(e), e.len);
        }
    }
    navigate(p, to, false);
    if (!filter.empty()) {
        p.filter    = filter;   // (before the read's rows are shown: they come on a later turn)
        p.st.filter = filter_shown;
    }
    p.want_scroll = y;
    if (!item.empty()) {
        p.want_name   = item;
        p.want_path.clear();
        p.want_rename = false;
        p.want_at     = false;
        p.want_timed  = true;
        p.want_due    = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    }
}

// Every window's history entries under `from`, now under `to`.
void follow_history(const fx::PathStr& from, const fx::PathStr& to)
{
    for (auto& it : g_panes)
        for (std::vector<fx::PathStr>* list : { &it.second->back, &it.second->forward })
            for (fx::PathStr& h : *list) {
                const fx::PathStr now = moved_path(h, from, to);
                if (!now.empty())
                    h = now;
            }
}

// The disk is asked off the frame thread: a share that dropped answers each
// question after seconds, and the parents are asked one by one.
// `moved_to`: where the watch saw its folder go (renamed or moved, by any
// program): the window follows it there -- unless that is the Recycle Bin.
void watch_failed(Pane& p, const fx::PathStr& moved_to)
{
    watch::stop(p.watcher);
    const int          id   = p.id;
    const uint32_t     gen  = p.watch_gen;
    const fx::PathStr  path = p.path;
    work::run("bridge: watch_failed", [id, gen, path, moved_to] {
        const uint32_t attrs = os::attrs(long_path(path));
        const bool     there = attrs != os::kAttrNone && (attrs & os::kAttrDir);
        fx::PathStr up, follow;
        if (!there && !moved_to.empty() && !bin::in_bin(moved_to)) {
            const uint32_t a = os::attrs(long_path(moved_to));
            if (a != os::kAttrNone && (a & os::kAttrDir))
                follow = moved_to;
        }
        if (!there && follow.empty()) {
            up = parent_of(path);
            while (!up.empty()) {
                const uint32_t a = os::attrs(long_path(up));
                if (a != os::kAttrNone && (a & os::kAttrDir))
                    break;
                up = parent_of(up);
            }
        }
        dil::post([id, gen, path, there, up, follow] {
            Pane* q = find(id);
            if (!q || q->closed || q->watch_gen != gen || q->path != path || q->watcher)
                return;
            if (!follow.empty()) {
                follow_history(path, follow);
                // Its pin, Recent entry, view, columns and sort go with it --
                // before the window does: navigate() reads the view kept for
                // the path it goes to, and found none there yet (a folder
                // sorted by size, or shown as icons, came back by name, in
                // rows). The windows' scroll spots after, as paths_moved().
                records_moved({ { path, follow } });
                follow_to(*q, follow);
                spots_moved({ { path, follow } });
                return;
            }
            watch_failed_then(*q, there, up);
        });
    });
}

void watch_failed_then(Pane& p, bool there, const fx::PathStr& up)
{
    if (there) {
        // Still there (a share that dropped for a moment, a drive that slept):
        // watched again in a while -- 2 s, then 5, 15 and 60 -- and read
        // again and compared, for what happened meanwhile.
        static const int kWaits[] = { 2000, 5000, 15000, 60000 };
        // A watch that held for a while held: its failure is a new one, with
        // the four tries again. (They were counted over the window's whole
        // stay in the folder: a share that slept four times in a day was
        // never watched again, and nothing said so.)
        if (std::chrono::steady_clock::now() - p.watch_started > std::chrono::minutes(2))
            p.watch_tries = 0;
        if (p.watch_tries >= 4) {
            note(p.id, "This folder is no longer followed: press F5 to see what changed", 15000);
            return;
        }
        {
            const int      id  = p.id;
            const uint32_t gen = p.watch_gen;
            p.watch_retry.cancel();
            p.watch_retry = dil::after(kWaits[p.watch_tries++], [id, gen] {
                Pane* q = find(id);
                if (!q || q->closed || q->watch_gen != gen || q->watcher)
                    return;
                const int tries = q->watch_tries;
                start_watch(*q);
                q->watch_tries = tries;   // counted until a watch holds two minutes (or navigate(), F5)
                if (q->watcher)
                    resync(*q);
                else
                    watch_failed(*q);
            });
        }
        return;
    }
    // Gone (deleted, renamed, moved, sent to the bin): to the nearest folder
    // still there. None (its drive went: a stick pulled out) is where the
    // drives are -- the tiles when they are on, as up_of() and a phone
    // unplugged go; it was This PC whatever the setting.
    // A folder gone while the one above it stays is deleted (or moved where
    // the window could not follow): no longer one of Recent's. One whose
    // drive went is kept: the drive comes back.
    if (!up.empty() && !shellfolder::is_shell(p.path) && !mtp::is_mtp(p.path)) {
        session::forget_recent(p.path);
        tree::recent_changed();
    }
    navigate(p, up.empty() ? top_place() : up, false);
    // That folder went too, between the look and now (a volume let go: the
    // folder it was mounted on is there for a moment more, then removed), so
    // no watch could begin there and nothing would say so: looked at again.
    // (Off Windows, where a folder to mount on is made and removed like that.)
    if (!fx::kDrivePaths && !up.empty() && !p.watcher && !shellfolder::is_shell(p.path) && !is_server(p.path) &&
        !mtp::is_mtp(p.path))
        watch_failed(p);
}

// ---- the subfolder search's results follow the disk ----------------------------
//
// What a subfolder search found (Pane.found) is a list of its own, which the
// folder's listing and its watch knew nothing of: what Filo or anything else
// did under the folder left it stale (a deletion, a move out, a rename, a copy
// in...). While the search is on, the folder is watched with its subtree, by
// path (watch::start's `paths`), and each batch is applied here: what went
// (and all that was inside a folder that went) goes; what changed is read
// anew; a new name that matches comes in; a folder that came (moved, renamed,
// copied, restored or unpacked in) is searched inside, since nothing inside it
// was reported. Rows go and change with notices, so the selection and the
// scroll stay; anything that comes in orders the list anew.

// An entry's path under the folder, folded: "src\UI\MAIN.DIL".
fx::PathStr found_key(const Listing& l, uint32_t i)
{
    fx::PathStr k = l.in.size() > i && l.in[i] < l.under.size() ? l.under[l.in[i]] : fx::PathStr();
    if (!k.empty())
        k += fx::kSep;
    k.append(l.name(l.entries[i]), l.entries[i].len);
    fold(k);
    return k;
}

// An entry put into the results: in folder `dir` (relative), as matched (`kind`).
void found_add(Pane& p, const Listing& from, const Entry& src, const fx::PathStr& dir, uint8_t kind)
{
    Listing& l = *p.found;
    Entry    e = src;
    e.name     = (uint32_t)l.names.size();
    e.flags    = 0;
    const fx::Char* n = from.name(src);
    l.names.insert(l.names.end(), n, n + src.len);
    ensure_found_index(p);
    uint32_t   under = (uint32_t)l.under.size();
    const auto known = p.found_under.find(dir);
    if (known != p.found_under.end())
        under = known->second;
    else {
        l.under.push_back(dir);
        p.found_under.emplace(dir, under);
    }
    l.entries.push_back(e);
    l.in.push_back(under);
    p.found_kind.push_back(kind);
    p.found_at.emplace(found_key(l, (uint32_t)l.entries.size() - 1), (uint32_t)l.entries.size() - 1);
    if (Listing::is_dir(e))
        ++l.dirs;
    else {
        ++l.files;
        l.bytes += e.size;
    }
}

void on_subfound(int id, uint32_t gen, const fx::PathStr& rel, const std::shared_ptr<Found>& f)
{
    Pane* p = find(id);
    if (!p || p->walk_gen != gen || !p->found || !deep_view(*p))
        return;
    ensure_found_index(*p);
    Listing from;   // Found's names, read as a Listing's
    from.names = f->names;
    bool added = false;
    for (size_t i = 0; i < f->entries.size(); ++i) {
        const fx::PathStr&  sub = f->dirs[f->dir_of[i]];
        const fx::PathStr   dir = sub.empty() ? rel : rel + FX_SEP + sub;
        fx::PathStr         k   = dir + FX_SEP;
        k.append(from.name(f->entries[i]), f->entries[i].len);
        fold(k);
        if (p->found_at.count(k))
            continue;
        found_add(*p, from, f->entries[i], dir, f->kind[i]);
        added = true;
    }
    if (added)
        order_found(*p, !p->st.walking);
}

// The inside of folder `rel` (relative), which came while the search was on.
void found_search_in(Pane& p, const fx::PathStr& rel)
{
    if (!p.walk_cancel)
        p.walk_cancel = std::make_shared<std::atomic<bool>>(false);
    const int      id  = p.id;
    const uint32_t gen = p.walk_gen;
    // Two threads at most -- one on a hard disk, as the search's own walk
    // takes it (sizes::threads_for): two there were seeks against each other.
    const int threads = std::min(2, sizes::threads_for(p.path, cfg::i("search.threads")));
    walk(join(p.path, rel.data(), (int)rel.size()), p.filter, p.partial, p.walk_cancel,
         [id, gen, rel](std::shared_ptr<Found> f) { dil::post([id, gen, rel, f] { on_subfound(id, gen, rel, f); }); },
         [] {}, threads, p.walk_hide, p.walk_noext);   // matched as the walk it adds to was
}

// The rows whose results went (kGone) taken out: in one pass, a notice for
// each run of rows (it was an erase and a notice a row: a folder of 10,000
// results deleted was 10,000 erases of the whole order), so what stays keeps
// its selection; the List and Icons views' cursor and anchor follow their
// entries (they stayed at their row numbers: the keys went on from another).
void remove_found_rows(Pane& p)
{
    const Listing& l = *p.found;
    auto gone = [&](uint32_t e) { return e >= l.entries.size() || (l.entries[e].flags & kGone); };
    const uint32_t cur_e = p.cursor >= 0 && p.cursor < (int)p.order.size() ? p.order[(size_t)p.cursor] : kNoEntry;
    const uint32_t anc_e = p.anchor >= 0 && p.anchor < (int)p.order.size() ? p.order[(size_t)p.anchor] : kNoEntry;
    // The runs that go, last first: notices from the bottom keep the rows above them where they are.
    Runs runs;
    for (int r = 0; r < (int)p.order.size(); ++r)
        if (gone(p.order[(size_t)r])) {
            if (!runs.empty() && runs.back().second + 1 == r)
                runs.back().second = r;
            else
                runs.push_back({ r, r });
        }
    if (runs.empty())
        return;
    p.model.forget();
    for (size_t k = runs.size(); k-- > 0;)
        rows_removed(p, runs[k].first, runs[k].second);
    size_t w = 0;
    for (size_t r = 0; r < p.order.size(); ++r) {
        if (gone(p.order[r]))
            continue;
        if (r < p.picked.size() && w < p.picked.size())
            p.picked[w] = p.picked[r];
        p.order[w++] = p.order[r];
    }
    p.order.resize(w);
    p.picked.resize(w, 0);
    int full = 0, picked = 0;
    p.cursor = p.anchor = -1;
    for (size_t r = 0; r < p.order.size(); ++r) {
        full += p.found_kind[p.order[r]] == 2;
        picked += p.picked[r] != 0;
        if (p.order[r] == cur_e)
            p.cursor = (int)r;
        if (p.order[r] == anc_e)
            p.anchor = (int)r;
    }
    p.st.fullMatches = full;
    p.st.total       = (int)p.order.size();
    p.st.pickedCount = picked;
    p.st.cursor      = p.cursor;
}

void apply_found(Pane& p, const watch::Batch& b)
{
    if (!deep_view(p) || !p.found)
        return;
    // (relist: the folder's own names that changed were too many to be told.)
    if (b.overflow || b.deep_overflow || b.relist) {
        forget_walks(p);
        start_walk(p);   // more changed than was said: searched again
        return;
    }
    if (b.gone.empty() && b.present.entries.empty() && b.deep_gone.empty() && b.deep_present.entries.empty())
        return;
    // The searches kept for Backspace did not see this change: let go.
    forget_walks(p);
    // While the walk runs, what came is left to it -- but it may have passed
    // that folder already (the item never showed): the batch is applied again,
    // in order with the others, once the walk ends (on_walked).
    if (p.st.walking && p.found_late.size() < 4096 &&
        (!b.present.entries.empty() || !b.deep_present.entries.empty() || !b.added.empty() || !b.deep_added.empty())) {
        p.found_late.push_back(std::make_shared<watch::Batch>(b));
        if (p.found_late.size() == 4096)
            dil::log_info("filo", "search: 4096 batches while walking; later ones are left to the walk");
    }
    Listing& l = *p.found;
    // By path, from an index kept between batches (made anew for every batch,
    // it cost a string for each of the results each time anything changed
    // anywhere under the folder).
    ensure_found_index(p);
    auto& at = p.found_at;

    std::unordered_set<uint32_t>     removed, changed;
    std::unordered_set<fx::PathStr>  went;   // folded paths that went: taken out in one pass, below
    bool                             added = false;
    auto gone = [&](const fx::PathStr& rel) {
        fx::PathStr k = rel;
        fold(k);
        went.insert(std::move(k));
    };
    // An extract's staging folder, or what is in it: never a result (as the walk leaves it out).
    auto in_staging = [](const fx::PathStr& rel) {
        for (const fx::Char* prefix : { FX_T(".filo-extract-") }) {
            const size_t at = rel.find(prefix);
            if (at != fx::PathStr::npos && (at == 0 || rel[at - 1] == fx::kSep))
                return true;
        }
        return false;
    };
    // `under`: the hidden and system attributes of the folders it is in (the
    // watch's deep_under): in a hidden folder the walk never went into, it is
    // no result -- what changed under AppData or .git came into the results.
    auto present = [&](const Listing& from, const Entry& e, const fx::PathStr& dir, uint32_t under) {
        fx::PathStr rel = dir;
        if (!rel.empty())
            rel += fx::kSep;
        rel.append(from.name(e), e.len);
        if (in_staging(rel))
            return;
        if ((e.attrs | under) & hidden_mask()) {   // hidden now, or in a hidden folder: as if gone
            gone(rel);
            return;
        }
        fx::PathStr k = rel;
        fold(k);
        const auto it = at.find(k);
        if (it != at.end()) {
            Entry& now = l.entries[it->second];
            if (now.flags & kGone)
                return;
            // Counted out as it was and in as it is: a file that became a
            // folder of that name (or the other way) moved between the counts.
            if (Listing::is_dir(now))
                --l.dirs;
            else {
                --l.files;
                l.bytes -= now.size;
            }
            if (Listing::is_dir(e))
                ++l.dirs;
            else {
                ++l.files;
                l.bytes += e.size;
            }
            now.size  = e.size;
            now.mtime = e.mtime;
            now.ctime = e.ctime;
            now.attrs = e.attrs;
            changed.insert(it->second);
            return;
        }
        if (p.st.walking)
            return;   // the walk still running finds it
        const int kind = match(from.name(e), shown_len(e, p.walk_noext), p.filter.data(), (int)p.filter.size(), p.partial);
        if (kind > 0) {
            found_add(p, from, e, dir, (uint8_t)kind);
            added = true;
        }
    };

    for (const fx::PathStr& name : b.gone)
        gone(name);
    for (const fx::PathStr& rel : b.deep_gone)
        gone(rel);
    for (const Entry& e : b.present.entries)
        present(b.present, e, fx::PathStr(), 0);
    for (size_t i = 0; i < b.deep_present.entries.size(); ++i)
        present(b.deep_present, b.deep_present.entries[i], b.deep_dirs[i], i < b.deep_under.size() ? b.deep_under[i] : 0u);
    // What went, and everything that was inside a folder that went: each
    // result's path and the folders above it against the set of those gone.
    // (Each results folder is looked up once, with the folders above it --
    // not every result's own path cut at each of its folders.)
    std::vector<int8_t> dir_went(l.under.size(), -1);
    auto under_went = [&](uint32_t u) {
        if (dir_went[u] < 0) {
            fx::PathStr f = l.under[u];
            fold(f);
            bool hit = !f.empty() && went.count(f) != 0;
            for (size_t cut = f.find_last_of(fx::kSep); !hit && cut != fx::PathStr::npos && cut > 0;
                 cut = f.find_last_of(fx::kSep, cut - 1))
                hit = went.count(f.substr(0, cut)) != 0;
            dir_went[u] = hit ? 1 : 0;
        }
        return dir_went[u] == 1;
    };
    if (!went.empty())
        for (auto it = at.begin(); it != at.end();) {
            const uint32_t i   = it->second;
            const bool     hit = went.count(it->first) != 0 ||
                                 (i < l.in.size() && l.in[i] < l.under.size() && under_went(l.in[i]));
            if (hit) {
                l.entries[it->second].flags |= kGone;
                removed.insert(it->second);
                it = at.erase(it);
            } else
                ++it;
        }
    // Folders that came: what is inside them was never reported. Not one that
    // is hidden or in a hidden folder (the walk leaves those out).
    if (!p.st.walking) {
        // The added names by their hash (the case-blind one same_name agrees
        // with), then one pass over the batch's entries: it was every added
        // name against every entry -- N x N on the frame thread, 400 million
        // steps for 20,000 files extracted into the searched folder.
        if (!b.added.empty() && !b.present.entries.empty()) {
            std::unordered_multimap<uint64_t, size_t> added;
            added.reserve(b.added.size());
            for (size_t k = 0; k < b.added.size(); ++k)
                added.emplace(name_hash(b.added[k].data(), (int)b.added[k].size()), k);
            const uint32_t hide = hidden_mask();
            for (const Entry& e : b.present.entries) {
                if (!Listing::is_dir(e) || (e.attrs & hide))
                    continue;
                const fx::Char* nm    = b.present.name(e);
                const auto     range = added.equal_range(name_hash(nm, e.len));
                for (auto it = range.first; it != range.second; ++it) {
                    const fx::PathStr& name = b.added[it->second];
                    if (same_name(nm, e.len, name.data(), (int)name.size()) && !in_staging(name)) {
                        found_search_in(p, fx::PathStr(nm, e.len));
                        break;   // (one search of it, however often the batch named it)
                    }
                }
            }
        }
        for (size_t i = 0; i < b.deep_added.size(); ++i) {
            const uint32_t under = i < b.deep_added_under.size() ? b.deep_added_under[i] : 0u;
            if (!(under & hidden_mask()) && !in_staging(b.deep_added[i]))
                found_search_in(p, b.deep_added[i]);
        }
    }
    for (uint32_t i : removed) {
        const Entry& e = l.entries[i];
        if (Listing::is_dir(e))
            --l.dirs;
        else {
            --l.files;
            l.bytes -= e.size;
        }
    }

    if (added) {
        order_found(p, !p.st.walking);
        return;
    }
    p.model.forget();
    if (!removed.empty())
        remove_found_rows(p);
    // (Stopped once every one is found: it went to the last row at every batch.)
    size_t left = changed.size();
    for (int r = 0; left > 0 && r < (int)p.order.size(); ++r)
        if (changed.count(p.order[(size_t)r])) {
            p.model.changed(r, r);
            --left;
        }
    say_counts(p);
}

// Whether `name` has the shape of a short (8.3) name -- "PROGRA~1",
// "REPORT~2.DOC": up to eight letters with a "~digits" tail, an extension of
// three at most, no small letters. Only such a name gone that the listing
// never had can be the alias of an entry it has under its long name. (Any
// name with a '~' was taken for one: Office's "~$report.docx" and "~WRL0001.tmp",
// made and deleted within one batch, had the whole folder read again each time.)
bool short_name(const fx::PathStr& name)
{
    const size_t dot  = name.find_last_of(FX_T('.'));
    const size_t stem = dot == fx::PathStr::npos ? name.size() : dot;
    if (stem == 0 || stem > 8 || name.size() - stem > 4)
        return false;
    const size_t tilde = name.find(FX_T('~'));
    if (tilde == fx::PathStr::npos || tilde == 0 || tilde + 1 >= stem)
        return false;
    for (size_t i = tilde + 1; i < stem; ++i)
        if (name[i] < FX_T('0') || name[i] > FX_T('9'))
            return false;
    for (fx::Char c : name)
        if (c == FX_T(' ') || (c >= FX_T('a') && c <= FX_T('z')))
            return false;
    return true;
}

// The listing without the entries that went and the names written over: a
// folder watched for days while files come and go (Downloads, a temp folder)
// otherwise keeps a record and a name for every file it ever held. The rows
// shown do not change: only the numbers the orders name the entries by.
void compact(Pane& p)
{
    Listing& old = *p.listing;
    if (p.garbage < 4096 || p.garbage * 2 < old.entries.size() || p.preview || p.st.loading || !old.paths.empty())
        return;
    auto fresh   = std::make_shared<Listing>();
    fresh->dir   = old.dir;
    fresh->dirs  = old.dirs;
    fresh->files = old.files;
    fresh->bytes = old.bytes;
    fresh->error = old.error;
    std::vector<uint32_t> now(old.entries.size(), kNone);
    fresh->entries.reserve(old.entries.size() - std::min(old.entries.size(), p.garbage));
    for (size_t i = 0; i < old.entries.size(); ++i) {
        const Entry& e = old.entries[i];
        if (e.flags & kGone)
            continue;
        Entry c = e;
        c.name  = (uint32_t)fresh->names.size();
        fresh->names.insert(fresh->names.end(), old.name(e), old.name(e) + e.len);
        now[i] = (uint32_t)fresh->entries.size();
        fresh->entries.push_back(c);
        if (i < old.hashes.size() && !old.hashes[i].empty()) {
            fresh->hashes.resize(fresh->entries.size());
            fresh->hashes.back() = std::move(old.hashes[i]);
        }
    }
    {
        std::unordered_set<uint32_t> queued;
        for (uint32_t i : p.hash_queued)
            if (i < now.size() && now[i] != kNone)
                queued.insert(now[i]);
        p.hash_queued.swap(queued);
    }
    auto renumber = [&](std::vector<uint32_t>& v) {
        size_t w = 0;
        for (uint32_t i : v)
            if (i < now.size() && now[i] != kNone)
                v[w++] = now[i];
        v.resize(w);
    };
    renumber(p.sorted);
    if (!deep_view(p))
        renumber(p.order);   // every row shown is an entry that stays: none goes, none moves
    // A worker still sorting the old listing hands back an order of the old
    // numbers: the pointer differs now, so its result is sorted again (resort()).
    p.listing = fresh;
    ++p.listing_epoch;   // (a sort still running is of the old numbers: resort() starts it over)
    p.indexed = nullptr;
    p.dir_index_dirty = true;   // (the folders' entry numbers are others now)
    p.by_name.clear();
    p.garbage = 0;
    p.model.forget();
}

void apply_batch(Pane& p, const watch::Batch& b)
{
    // A share's folder that could not be opened at all (watch::start() opens
    // one on the watch's thread now): as a null watch was -- not watched, F5
    // starts it again -- or, in the tries after a watch failed, the next try.
    if (b.failed && b.unopened && p.watch_tries == 0) {
        watch::stop(p.watcher);
        return;
    }
    if (b.failed) {
        watch_failed(p, b.moved_to);
        return;
    }
    apply_found(p, b);
    // Sizes kept under the folder's folders where something changed are wrong now.
    if (p.sizes_on)
        for (size_t i = 0; i < b.close.size(); ++i) {
            const fx::PathStr at = join(p.path, b.close[i].data(), (int)b.close[i].size());
            if (i < b.close_moved.size() && b.close_moved[i])
                sizes::forget_tree(at);
            else
                sizes::forget(at);
        }
    if (b.overflow) {
        // Changes were lost: no size kept until now can be trusted to stand
        // for a walk (the folders are walked again, from here on kept anew).
        p.watch_since = std::chrono::steady_clock::now();
        resync(p);
        if (p.sizes_on)
            size_all(p, true);
        return;
    }
    writable(p);
    ensure_index(p);
    Changes ch;
    bool    lost = false;   // a name the listing does not know went (a short name): read it all again
    for (const fx::PathStr& name : b.gone) {
        const uint32_t at = lookup(p, name.data(), (int)name.size());
        if (at != kNone)
            remove_entry(p, at, ch);
        else if (short_name(name))
            lost = true;
    }
    for (const Entry& e : b.present.entries)
        upsert(p, b.present, e, ch);
    for (const fx::PathStr& name : b.deep)
        mark_size_dirty(p, name);
    commit(p, ch);
    compact(p);
    size_new_now(p);
    // Too many of its own names changed to be looked up one by one (a copy of
    // thousands into it): the folder is read once and compared. Unlike an
    // overflow nothing was lost, so the sizes kept stand.
    if (lost || b.relist)
        resync(p);
}

void on_batch(int id, uint32_t gen, const std::shared_ptr<watch::Batch>& b)
{
    Pane* p = find(id);
    if (!p || p->closed || p->watch_gen != gen)
        return;
    if (p->st.loading) {
        p->pending.push_back(b);   // applied once the read ends
        return;
    }
    apply_batch(*p, *b);
}

void start_watch(Pane& p)
{
    watch::stop(p.watcher);
    const uint32_t gen = ++p.watch_gen;
    p.watch_started    = std::chrono::steady_clock::now();
    if (shellfolder::is_shell(p.path) || is_server(p.path))
        return;   // (a server's shares cannot be watched: F5 reads them again)
    const int id = p.id;
    // With the subfolder search on, everything under the folder too, by path,
    // so what it found follows the disk (apply_found).
    // (How it is followed: the setting "watch.mode" -- src/watch.h start().)
    p.watcher    = watch::start(p.path, p.sizes_on || p.deep, [id, gen](std::shared_ptr<watch::Batch> b) {
        dil::post([id, gen, b] { on_batch(id, gen, b); });
    }, p.deep, false, g_watch_mode);
    p.watch_since = p.watcher && (p.sizes_on || p.deep) ? std::chrono::steady_clock::now()
                                                        : std::chrono::steady_clock::time_point::max();
}

// ---- folder sizes (src/sizes.h) ------------------------------------------------------

// A kept size older than this is shown, and added up again.
const int64_t kSizeFreshMs = 60000;

void stop_hashes(Pane& p)
{
    ++p.hash_gen;
    p.hash_queued.clear();
    p.hash_forced.clear();
    p.hash_open.clear();
    p.hash_retried.clear();
    p.hash_ready.clear();
    p.hash_flush.cancel();
    p.hash_timer.cancel();
    p.hash_full = true;
    hashes::want(p.id, p.hash_gen, 0, {}, 1);   // what it asked and was not read goes
}

// Copy hash's reading stopped (nothing is copied).
void stop_hash_copy(Pane& p)
{
    if (p.hash_copy)
        p.hash_copy->cancel.store(true);
    p.hash_copy.reset();
    p.hash_copy_tick.cancel();
    p.st.hashCopying = false;
}

void stop_sizes(Pane& p)
{
    if (p.size_cancel)
        p.size_cancel->store(true);
    p.size_cancel.reset();
    ++p.size_gen;
    p.size_ready.clear();
    p.size_flush.cancel();
    p.size_timer.cancel();
    p.size_dirty.clear();
    p.size_new.clear();
    p.size_new_timer.cancel();
    p.size_walks.clear();
    p.size_steers.clear();
    p.steer_timer.cancel();
}

fx::PathStr folded(const fx::PathStr& s);

// How soon each of `names` (folders of the folder) is wanted: the rows on
// screen first, top down; then every other row in the order shown; then what
// the filter hides, in the folder's sort.
// (Each list of `lists` ranked so, into the answer of the same place: the
// walks running are steered together, with one pass over the folder for all
// of them -- it was a pass over the sorted order and one over the rows for
// each walk, and a copy pouring folders in starts one every 300 ms.)
std::vector<std::vector<uint32_t>> size_ranks_of(Pane& p, const std::vector<const std::vector<fx::PathStr>*>& lists)
{
    std::vector<std::vector<uint32_t>> out(lists.size());
    std::vector<std::vector<uint32_t>> ats(lists.size());
    // The rows and places of these entries only (it was two arrays the size
    // of the folder, made at every steer: each scroll's pause, every 120 ms).
    std::unordered_map<uint32_t, std::pair<int32_t, int32_t>> where;   // entry -> (row, place)
    bool any = false;
    for (size_t j = 0; j < lists.size(); ++j) {
        const std::vector<fx::PathStr>& names = *lists[j];
        out[j].assign(names.size(), 0xFFFFFFFFu);
        ats[j].assign(names.size(), kNone);
        if (names.empty())
            continue;
        if (!any) {
            ensure_index(p);
            any = true;
        }
        for (size_t k = 0; k < names.size(); ++k) {
            ats[j][k] = lookup(p, names[k].data(), (int)names[k].size());
            if (ats[j][k] != kNone)
                where.emplace(ats[j][k], std::make_pair(-1, -1));
        }
    }
    if (where.empty())
        return out;
    for (size_t i = 0; i < p.sorted.size(); ++i) {
        const auto it = where.find(p.sorted[i]);
        if (it != where.end())
            it->second.second = (int32_t)i;
    }
    if (!deep_view(p))
        for (size_t i = 0; i < p.order.size(); ++i) {
            const auto it = where.find(p.order[i]);
            if (it != where.end())
                it->second.first = (int32_t)i;
        }
    const int first = p.view_first, last = p.view_last;
    for (size_t j = 0; j < lists.size(); ++j)
        for (size_t k = 0; k < ats[j].size(); ++k) {
            const uint32_t at = ats[j][k];
            if (at == kNone)
                continue;
            const auto&   w = where[at];
            const int32_t r = w.first;
            if (r >= 0 && r >= first && r <= last)
                out[j][k] = (uint32_t)(r - first);
            else if (r >= 0)
                out[j][k] = 0x01000000u + (uint32_t)r;
            else if (w.second >= 0)
                out[j][k] = 0x40000000u + (uint32_t)w.second;
        }
    return out;
}

std::vector<uint32_t> size_ranks(Pane& p, const std::vector<fx::PathStr>& names)
{
    return std::move(size_ranks_of(p, { &names })[0]);
}

// Each walk running told the ranks of its roots as the list shows them now.
void steer_sizes(Pane& p)
{
    for (auto it = p.size_steers.begin(); it != p.size_steers.end();) {
        bool any = false;
        for (const fx::PathStr& name : *it->names) {
            const auto w = p.size_walks.find(folded(name));
            if (w != p.size_walks.end() && w->second.walking) {
                any = true;
                break;
            }
        }
        if (!any)
            it = p.size_steers.erase(it);   // done with
        else
            ++it;
    }
    if (p.size_steers.empty())
        return;
    std::vector<const std::vector<fx::PathStr>*> lists;
    lists.reserve(p.size_steers.size());
    for (const Pane::Steered& s : p.size_steers)
        lists.push_back(s.names.get());
    std::vector<std::vector<uint32_t>> ranks = size_ranks_of(p, lists);
    for (size_t j = 0; j < p.size_steers.size(); ++j)
        p.size_steers[j].walk->rank(std::move(ranks[j]));
}

// Scrolls and sorts come in bursts: steered once they settle.
void steer_sizes_soon(Pane& p)
{
    if (p.size_steers.empty() || p.steer_timer.active())
        return;
    const int      id  = p.id;
    const uint32_t gen = p.size_gen;
    p.steer_timer      = dil::after(120, [id, gen] {
        Pane* q = find(id);
        if (q && !q->closed && q->size_gen == gen && !q->st.loading)
            steer_sizes(*q);
    });
}

fx::PathStr folded(const fx::PathStr& s)
{
    fx::PathStr k = s;
    fold(k);
    return k;
}

// What was added up since the last time, into the entries.
void flush_sizes(Pane& p)
{
    if (p.size_ready.empty() || p.st.loading)
        return;
    writable(p);
    ensure_index(p);
    Listing& l = *p.listing;
    Changes  ch;
    for (const auto& r : p.size_ready) {
        const uint32_t at = lookup(p, r.name.data(), (int)r.name.size());
        if (at == kNone || !Listing::is_dir(l.entries[at]))
            continue;
        Entry&     e    = l.entries[at];
        const bool same = (e.flags & kSized) && e.size == r.bytes;
        Entry      now  = e;
        now.size        = r.bytes;
        const bool move = !same && moves(p, e, now, false);
        e.size          = r.bytes;
        e.flags         = (e.flags & ~(kSizing | kPartial)) | kSized | (r.partial ? kPartial : 0u);
        (move ? ch.moved : ch.changed).push_back(at);
    }
    p.size_ready.clear();
    commit(p, ch, false);
    say_counts(p);
}

// Adds up the folders named (each a name in the folder), as each is done.
// `fresh` (F5, lost changes): every folder under them walked, no kept size taken.
void size_these(Pane& p, const std::vector<fx::PathStr>& names, bool fresh = false)
{
    if (names.empty() || !p.sizes_on)
        return;
    if (!p.size_cancel)
        p.size_cancel = std::make_shared<std::atomic<bool>>(false);
    writable(p);
    ensure_index(p);
    std::vector<fx::PathStr> roots;
    std::vector<fx::PathStr>  which;
    Changes                   ch;
    for (const fx::PathStr& name : names) {
        const uint32_t at = lookup(p, name.data(), (int)name.size());
        if (at == kNone)
            continue;
        Entry& e = p.listing->entries[at];
        if (!Listing::is_dir(e) || (e.attrs & os::kAttrLink))
            continue;
        Pane::SizeWalk& w = p.size_walks[folded(name)];
        w.walking         = true;
        if (!(e.flags & (kSized | kSizing))) {
            e.flags |= kSizing;
            ch.changed.push_back(at);
        }
        roots.push_back(join(p.path, name.data(), (int)name.size()));
        which.push_back(name);
    }
    commit(p, ch, false);
    say_counts(p);
    if (roots.empty())
        return;
    const int  id    = p.id;
    const uint32_t gen = p.size_gen;
    std::vector<uint32_t> ranks = size_ranks(p, which);
    auto       names_sp = std::make_shared<std::vector<fx::PathStr>>(std::move(which));
    const auto t0       = std::chrono::steady_clock::now();
    auto walk = sizes::walk(std::move(roots), std::move(ranks), p.size_cancel,
                            sizes::threads_for(p.path, cfg::i("sizes.threads")),
                [id, gen, names_sp, t0](size_t i, int64_t bytes, bool partial) {
                    const fx::PathStr  name = (*names_sp)[i];
                    const int64_t      ms   = std::chrono::duration_cast<std::chrono::milliseconds>(
                                               std::chrono::steady_clock::now() - t0).count();
                    dil::post([id, gen, name, bytes, partial, ms] {
                        Pane* q = find(id);
                        if (!q || q->closed || q->size_gen != gen)
                            return;
                        Pane::SizeWalk& w = q->size_walks[folded(name)];
                        w.walking         = false;
                        w.last_ms         = ms;
                        w.ended           = std::chrono::steady_clock::now();
                        q->size_ready.push_back({ name, bytes, partial });
                        if (g_trace_view)
                            dil::log_info("filo", "size done: %s (view %d..%d)", narrow(name).c_str(), q->view_first, q->view_last);
                        // Gathered for a moment: a folder of thousands of folders is
                        // not ordered again for each.
                        if (!q->size_flush.active())
                            q->size_flush = dil::after(100, [id, gen] {
                                Pane* r = find(id);
                                if (r && !r->closed && r->size_gen == gen)
                                    flush_sizes(*r);
                            });
                    });
                },
                nullptr, fresh ? std::chrono::steady_clock::time_point::max() : p.watch_since);
    p.size_steers.push_back(Pane::Steered{ std::move(walk), names_sp });
}

// Every folder of the folder: kept sizes shown at once, the rest (and those
// kept too long, or all when `fresh`) added up.
void size_all(Pane& p, bool fresh)
{
    if (!p.sizes_on || p.st.loading)
        return;
    writable(p);
    Listing&                  l = *p.listing;
    std::vector<fx::PathStr>  todo;
    Changes                   ch;
    for (size_t i = 0; i < l.entries.size(); ++i) {
        Entry& e = l.entries[i];
        if ((e.flags & kGone) || !Listing::is_dir(e) || (e.attrs & os::kAttrLink))
            continue;
        const fx::PathStr name(l.name(e), e.len);
        if (p.size_walks[folded(name)].walking)
            continue;
        int64_t bytes = 0, age = 0;
        bool    partial = false;
        if (sizes::cached(join(p.path, l.name(e), e.len), bytes, age, &partial)) {
            const uint32_t flag = partial ? kPartial : 0u;
            if (!(e.flags & kSized) || e.size != bytes || (e.flags & kPartial) != flag) {
                Entry now = e;
                now.size  = bytes;
                (moves(p, e, now, false) ? ch.moved : ch.changed).push_back((uint32_t)i);
                e.size  = bytes;
                e.flags = (e.flags & ~kPartial) | kSized | flag;
            }
            if (!fresh && age < kSizeFreshMs)
                continue;
        }
        if (fresh)
            sizes::forget(join(p.path, l.name(e), e.len));
        todo.push_back(name);
    }
    ensure_index(p);
    commit(p, ch, false);
    size_these(p, todo, fresh);
}

// ---- the Hash column (src/hashes.h) ---------------------------------------------------

// The algorithm the folder's Hash column shows, -1 when it has none.
int hash_algo(const Pane& p)
{
    for (const auto& c : p.cols)
        if (is_hash_field(c.first))
            return hashes::algo_of(c.first);
    return -1;
}

// Whether the folder's files are hashed for the column: on a disk (never a
// place the shell shows, a phone, the Recycle Bin), of a kind of drive the
// settings let (SSDs always; hard disks and the network when switched on).
bool hash_here(const Pane& p)
{
    if (shellfolder::is_shell(p.path) || is_server(p.path) || mtp::is_mtp(p.path) || bin::in_bin(p.path) ||
        !p.listing || !p.listing->paths.empty())
        return false;
    switch (sizes::drive_kind(p.path)) {
    case 1: return true;
    case 2: return cfg::b("hashes.hdd");
    case 3: return cfg::b("hashes.network");
    default: return false;
    }
}

// The slow click's box on entry `at`, now that there is a hash in it (where its row is now).
void open_hash_box(Pane& p, uint32_t at)
{
    if (at >= p.listing->hashes.size() || p.listing->hashes[at].size() <= 1)
        return;
    // (The rows in the sorted order: one binary search, as try_focus' -- not
    // a pass over every row.)
    if (order_searchable(p)) {
        const auto it = std::lower_bound(p.order.begin(), p.order.end(), at, [&](uint32_t a, uint32_t b) {
            return sort_less(*p.listing, p.sort, a, b);
        });
        if (it != p.order.end() && *it == at) {
            p.st.hashEditRow = (int)(it - p.order.begin());
            p.st.hashEditSerial++;
        }
        return;
    }
    for (size_t r = 0; r < p.order.size(); ++r)
        if (p.order[r] == at) {
            p.st.hashEditRow = (int)r;
            p.st.hashEditSerial++;
            break;
        }
}

// Whether `path` (a file's, as hashed) is in the pane's folder: the worker's
// answers for the folder left were taken by name in the one gone to.
bool in_pane_folder(const Pane& p, const fx::PathStr& path, size_t cut)
{
    fx::PathStr dir = p.path;
    while (dir.size() > fx::kRootLen && dir.back() == fx::kSep)
        dir.pop_back();
    fx::PathStr parent = path.substr(0, cut);
    if (fx::kDrivePaths ? dir.size() == 3 && dir[1] == FX_T(':') && dir[2] == fx::kSep : dir.size() == 1 && dir[0] == fx::kSep)
        dir.pop_back();   // "C:\" -> "C:", as a root's file "C:\a" gives ("/" -> "", as "/a" gives)
    return folded(parent) == folded(dir);
}

// What the column wants hashed now: the files on screen, and every file of
// the folder when it is sorted by hash (on screen first). A hash kept from
// before is taken at once; a file over the settings' size gets "-" (none);
// the rest go to the worker, the pane's earlier asks replaced.
void hash_view(Pane& p)
{
    if (p.closed || p.st.loading || p.preview || deep_view(p))
        return;
    const int  algo    = hash_algo(p);
    const bool here    = algo >= 0 && hash_here(p);
    const bool blocked = algo >= 0 && !here;
    const int  n       = (int)p.order.size();
    // What was asked before the column changed: dropped below even when nothing
    // is asked now (the column taken off, its kind of drive switched off -- the
    // folder's files went on being read, their hashes thrown away).
    bool       dropped = false;
    if (algo != p.hash_algo_shown || blocked != p.hash_blocked) {
        dropped = !p.hash_queued.empty();
        // Another algorithm (or none): the hashes of the one before go. The
        // rows are written again ("-" where the drive is not hashed).
        if (algo != p.hash_algo_shown && !p.listing->hashes.empty())
            writable(p).hashes.clear();
        p.hash_algo_shown = algo;
        p.hash_blocked    = blocked;
        ++p.hash_gen;
        p.hash_full = true;   // (a new gen: everything asked anew)
        p.hash_queued.clear();
        p.model.forget();
        if (n > 0)
            p.model.changed(0, n - 1);
        if (is_hash_field((int)p.sort.key))
            resort(p);
    }
    const bool by_hash = is_hash_field((int)p.sort.key);
    // Sorted by hash and nothing but a scroll since the whole ask: only the
    // rows come into view are put first, the rest of the folder stays asked
    // (it was all of the folder's files looked at again, path by path, 80 ms
    // after every scroll -- tens of ms a time in a folder of 50,000).
    const bool front = by_hash && !p.hash_full && here;
    p.hash_full      = false;
    std::vector<hashes::Job>     jobs;
    std::unordered_set<uint32_t> queued;   // the whole ask's (front: the new ones)
    std::unordered_set<uint32_t> taken;    // looked at in this pass
    Changes                      ch;
    uint32_t                     open_at = kNone;
    if (here && n > 0) {
        Listing& l = writable(p);
        if (l.hashes.size() < l.entries.size())
            l.hashes.resize(l.entries.size());
        const int64_t cap = (int64_t)cfg::i("hashes.maxMB") << 20;
        // The rows on screen. Not told since the folder was gone to (only a
        // scroll or a resize tells them, and a folder that fits does neither):
        // the first rows, as many as the window showed the last time it said.
        const bool told  = p.view_last >= p.view_first && p.view_last >= 0;
        const int  first = told ? std::max(0, p.view_first) : 0;
        const int  last  = std::min(n - 1, told ? p.view_last : p.view_span);
        auto take = [&](uint32_t at) {
            const Entry& e = l.entries[at];
            std::string& h = l.hashes[at];
            if (Listing::is_dir(e) || (e.flags & kGone) || h.size() > 1 || h == "!" || !taken.insert(at).second)
                return;   // a folder, or known, or could not be read, or taken already
            const fx::PathStr  path = join(p.path, l.name(e), e.len);
            std::string        kept;
            const fx::PathStr  name(l.name(e), e.len);
            const bool forced = !p.hash_forced.empty() && p.hash_forced.count(name);
            if (hashes::cached(path, e.size, e.mtime, algo, kept)) {
                h = kept;
                (by_hash ? ch.moved : ch.changed).push_back(at);
                // Asked for by hand and kept already (the Hashes window worked
                // it out): done with, and its box opens as flush_hashes' does.
                if (forced) {
                    p.hash_forced.erase(name);
                    if (!p.hash_open.empty() && same_name(p.hash_open.data(), (int)p.hash_open.size(), name.data(), (int)name.size())) {
                        p.hash_open.clear();
                        open_at = at;
                    }
                }
            } else if (e.size > cap && !forced) {
                if (h != "-") {
                    h = "-";
                    ch.changed.push_back(at);
                }
            } else {
                h.clear();   // ("-" before, under a smaller size setting)
                jobs.push_back(hashes::Job{ path, e.size, e.mtime });
                queued.insert(at);
            }
        };
        for (int r = first; r <= last; ++r)
            take(p.order[(size_t)r]);
        if (!p.hash_forced.empty()) {
            ensure_index(p);
            const std::vector<fx::PathStr> names(p.hash_forced.begin(), p.hash_forced.end());    // (take() erases)
            for (const fx::PathStr& name : names) {
                const uint32_t at = lookup(p, name.data(), (int)name.size());
                if (at != kNone)
                    take(at);
            }
        }
        if (by_hash && !front)
            for (int r = 0; r < n; ++r)
                if (r < first || r > last)
                    take(p.order[(size_t)r]);
    }
    // One hard disk's files one at a time; elsewhere a few at once.
    const int lanes = sizes::threads_for(p.path, 3);
    if (front) {
        // Only "..." coming: what was asked stays asked.
        for (uint32_t at : queued)
            if (p.hash_queued.insert(at).second)
                ch.changed.push_back(at);
        hashes::want_front(p.id, p.hash_gen, algo, std::move(jobs), lanes);
    } else {
        // The rows whose "..." comes or goes.
        for (uint32_t at : queued)
            if (!p.hash_queued.count(at))
                ch.changed.push_back(at);
        for (uint32_t at : p.hash_queued)
            if (!queued.count(at))
                ch.changed.push_back(at);
        const bool asked_before = dropped || !p.hash_queued.empty();
        p.hash_queued.swap(queued);
        if (!jobs.empty() || asked_before)
            hashes::want(p.id, p.hash_gen, algo, std::move(jobs), lanes);
    }
    commit(p, ch, false);
    if (open_at != kNone)
        open_hash_box(p, open_at);
}

// Scrolls, sorts and changes come in bursts: looked at once they settle.
// `full`: not only a scroll -- the whole ask is made again.
void hash_soon(Pane& p, bool full)
{
    if (full)
        p.hash_full = true;
    if (p.hash_timer.active() || (hash_algo(p) < 0 && p.hash_algo_shown < 0))
        return;
    const int id = p.id;
    p.hash_timer = dil::after(80, [id] {
        Pane* q = find(id);
        if (q && !q->closed)
            hash_view(*q);
    });
}

// What the worker handed back since the last time, into the entries.
void flush_hashes(Pane& p)
{
    if (p.hash_ready.empty() || p.st.loading)
        return;
    writable(p);
    ensure_index(p);
    Listing&   l       = *p.listing;
    const bool by_hash = is_hash_field((int)p.sort.key);
    Changes    ch;
    uint32_t   open_at = kNone;
    bool       again   = false;
    if (l.hashes.size() < l.entries.size())
        l.hashes.resize(l.entries.size());
    for (const auto& r : p.hash_ready) {
        const size_t cut = r.path.find_last_of(fx::kSep);
        if (cut == fx::PathStr::npos || !in_pane_folder(p, r.path, cut))
            continue;   // (another folder's: a same-named file here is not it)
        const uint32_t at = lookup(p, r.path.data() + cut + 1, (int)(r.path.size() - cut - 1));
        if (at == kNone)
            continue;
        p.hash_queued.erase(at);
        const Entry& e = l.entries[at];
        if (Listing::is_dir(e) || e.size != r.size || e.mtime != r.mtime) {
            // Written to meanwhile: asked again as it is now. (The watch's own
            // ask came while this read was still going, and was left out as
            // "being read already": the cell stayed empty until a scroll.)
            // Once a name: a file still being written (a download, whose
            // listing lags behind the open file) was read whole over and over.
            ch.changed.push_back(at);
            if (!Listing::is_dir(e) && p.hash_retried.insert(r.path.substr(cut + 1)).second)
                again = true;
            continue;
        }
        l.hashes[at] = r.digest.empty() ? std::string("!") : r.digest;
        (by_hash ? ch.moved : ch.changed).push_back(at);
        const fx::PathStr name = r.path.substr(cut + 1);
        p.hash_forced.erase(name);
        if (!p.hash_open.empty() && same_name(p.hash_open.data(), (int)p.hash_open.size(), name.data(), (int)name.size())) {
            p.hash_open.clear();
            open_at = at;
        }
    }
    p.hash_ready.clear();
    commit(p, ch, false);
    if (again)
        hash_soon(p);
    if (open_at != kNone)
        open_hash_box(p, open_at);
}

// The Hashes window kept a file's hashes: the columns look again.
void hashes_kept()
{
    for (auto& it : g_panes)
        if (!it.second->closed)
            hash_soon(*it.second);
}

void hash_done(int pane, uint32_t gen, int algo, const fx::PathStr& path, int64_t size, int64_t mtime,
               const std::string& digest)
{
    Pane* p = find(pane);
    if (!p || p->closed || p->hash_gen != gen || p->hash_algo_shown != algo)
        return;
    p->hash_ready.push_back(Pane::HashDone{ path, size, mtime, digest });
    // Gathered for a moment: a folder of small files sorted by hash is not
    // ordered again for each.
    if (!p->hash_flush.active())
        p->hash_flush = dil::after(100, [pane, gen] {
            Pane* q = find(pane);
            if (q && !q->closed && q->hash_gen == gen)
                flush_hashes(*q);
        });
}

// Something changed under folder `name` of the folder: added up again soon.
void mark_size_dirty(Pane& p, const fx::PathStr& name)
{
    if (!p.sizes_on)
        return;
    sizes::forget(join(p.path, name.data(), (int)name.size()));
    p.size_dirty[folded(name)] = name;
    size_dirty_soon(p);
}

// Folder `name` just came into the folder (a copy or move into it, a folder
// made here, a file that became a folder): it has no size to show yet, so it
// is added up at once (size_new_now) rather than two seconds later -- the copy
// of a folder showed an empty Size for that long. Every one that came, on
// screen or not (the walk takes those on screen first: size_ranks). What
// changes under it after (the copy still going) waits as any change does
// (size_dirty_soon).
void mark_size_new(Pane& p, const fx::PathStr& name)
{
    if (!p.sizes_on)
        return;
    sizes::forget(join(p.path, name.data(), (int)name.size()));
    p.size_new.push_back(name);
}

const int kSizeNewMs = 300;

void size_new_walk(Pane& p);

// The folders that just came, added up -- once the change is in the list, so
// the walk ranks them by the rows they show on. The first at once; those that
// come within kSizeNewMs of a walk's start wait for the rest of that time and
// go in one walk together.
void size_new_now(Pane& p)
{
    if (p.size_new.empty() || p.size_new_timer.active())
        return;
    const auto now  = std::chrono::steady_clock::now();
    const auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(
                          p.size_new_at + std::chrono::milliseconds(kSizeNewMs) - now).count();
    if (wait <= 0 || !p.sizes_on || p.st.loading) {
        size_new_walk(p);
        return;
    }
    const int      id  = p.id;
    const uint32_t gen = p.size_gen;
    p.size_new_timer   = dil::after((int)wait, [id, gen] {
        Pane* q = find(id);
        if (q && !q->closed && q->size_gen == gen)
            size_new_walk(*q);
    });
}

void size_new_walk(Pane& p)
{
    if (p.size_new.empty())
        return;
    p.size_new_at = std::chrono::steady_clock::now();
    std::vector<fx::PathStr> names;
    names.swap(p.size_new);
    if (!p.sizes_on || p.st.loading)
        return;
    std::vector<fx::PathStr> go;
    go.reserve(names.size());
    for (fx::PathStr& name : names) {
        const fx::PathStr  key = folded(name);
        const auto         w   = p.size_walks.find(key);
        if (w != p.size_walks.end() && w->second.walking) {
            // (one of that name went and came back while its walk ran: that
            // walk's size may be the old one's, so it is added up again after)
            p.size_dirty[key] = name;
            continue;
        }
        p.size_dirty.erase(key);   // (changes under it in the same batch: this walk sees them)
        go.push_back(std::move(name));
    }
    size_these(p, go);
    size_dirty_soon(p);
}

// The changed folders are added up again -- those whose row is on screen, in
// a window that is not minimised, and none sooner than twenty times what its
// last walk took (five seconds at least, ten minutes at most). The others
// keep the size they had until their row comes into view (note_view) or F5.
//
// At a drive's root anything written anywhere on the drive is "under" one of
// its folders: with every changed folder added up again two seconds later,
// C:\Windows and C:\Users were walked over and over for as long as the window
// stood there.
void size_dirty_soon(Pane& p)
{
    if (!p.sizes_on || p.size_dirty.empty() || p.size_timer.active())
        return;
    const int      id  = p.id;
    const uint32_t gen = p.size_gen;
    p.size_timer       = dil::after(2000, [id, gen] {
        Pane* q = find(id);
        if (!q || q->closed || q->size_gen != gen || q->st.loading)
            return;
        std::unordered_set<fx::PathStr> seen;    // the folders on screen, folded
        if (!q->minimized && !deep_view(*q)) {
            const Listing& l = *q->listing;
            for (int r = q->view_first < 0 ? 0 : q->view_first; r <= q->view_last && r < (int)q->order.size(); ++r) {
                const Entry& e = l.entries[q->order[(size_t)r]];
                if (Listing::is_dir(e))
                    seen.insert(folded(fx::PathStr(l.name(e), e.len)));
            }
        }
        const auto                now     = std::chrono::steady_clock::now();
        bool                      waiting = false;
        std::vector<fx::PathStr>  go;
        for (auto it = q->size_dirty.begin(); it != q->size_dirty.end();) {
            if (!seen.count(it->first)) {
                ++it;
                continue;
            }
            const Pane::SizeWalk& w     = q->size_walks[it->first];
            const int64_t         since = std::chrono::duration_cast<std::chrono::milliseconds>(now - w.ended).count();
            const int64_t         wait  = std::min<int64_t>(600000, std::max<int64_t>(5000, w.last_ms * 20));
            if (w.walking || since < wait) {
                waiting = true;   // its turn comes: looked at again
                ++it;
                continue;
            }
            go.push_back(it->second);
            it = q->size_dirty.erase(it);
        }
        size_these(*q, go);
        if (waiting)
            size_dirty_soon(*q);
    });
}

// More of the folder being read, while it is read: shown as it comes.
void free_later(std::shared_ptr<Listing> l, std::unordered_multimap<uint64_t, uint32_t>&& index);

void on_chunk(int id, uint32_t gen, const std::shared_ptr<Listing>& chunk)
{
    Pane* p = find(id);
    if (!p || p->read_gen != gen)
        return;
    dil::windows::release_first_show(std::exchange(p->show_hold, 0));   // rows to show
    if (!p->preview) {
        p->preview      = true;
        p->order_valid  = false;
        // The folder left's listing and index freed off this thread (a big
        // one took a frame here, its first chunk come before read()'s 250 ms clear).
        free_later(std::move(p->listing), std::move(p->by_name));
        p->by_name.clear();
        p->listing      = std::make_shared<Listing>();
        p->listing->dir = p->path;
        ++p->listing_epoch;
        p->indexed      = nullptr;
        p->dir_index_dirty = true;
        p->order.clear();
        p->sorted.clear();
        p->sorted_known   = false;   // (the chunks come in the disk's order)
        p->st.fullMatches = 0;
        p->st.total       = 0;
        clear_picked(*p);
        p->model.forget();
        rows_reset(*p);
        view_to_top(*p);
    }
    Listing&     l     = *p->listing;
    const size_t first = l.entries.size();
    l.entries.insert(l.entries.end(), chunk->entries.begin(), chunk->entries.end());
    l.names.insert(l.names.end(), chunk->names.begin(), chunk->names.end());
    l.dirs  += chunk->dirs;
    l.files += chunk->files;
    l.bytes += chunk->bytes;
    for (size_t i = first; i < l.entries.size(); ++i)
        p->sorted.push_back((uint32_t)i);
    // The search of the subfolders shows what it finds, not this.
    if (deep_view(*p) || (p->deep && !p->filter.empty())) {
        say_counts(*p);
        return;
    }
    // The new entries the list shows, put in as rows: those that match go
    // after the full matches there (or at the end, the partial ones). It was
    // show() at every chunk whenever anything was hidden -- system files, by
    // default -- which started the list again: what was selected or scrolled
    // to while "Reading..." was lost every 120 ms.
    const uint32_t       hide   = hidden_mask();
    const bool           filter = !p->filter.empty();
    const bool           noext  = filter && match_noext(p->filter);
    std::vector<uint32_t> fulls, loose;
    int                  seen = 0;
    for (size_t i = first; i < l.entries.size(); ++i) {
        const Entry& e = l.entries[i];
        if ((e.attrs & hide) || staging(l, e))
            continue;
        ++seen;
        if (!filter) {
            fulls.push_back((uint32_t)i);
            continue;
        }
        const int m = match(l.name(e), shown_len(e, noext), p->filter.data(), (int)p->filter.size(), p->partial);
        if (m == 2)
            fulls.push_back((uint32_t)i);
        else if (m == 1)
            loose.push_back((uint32_t)i);
    }
    p->model.forget();
    p->picked.resize(p->order.size(), 0);
    if (!fulls.empty()) {
        int at = filter ? p->st.fullMatches : (int)p->order.size();
        at     = at < 0 ? 0 : at > (int)p->order.size() ? (int)p->order.size() : at;
        const int n = (int)fulls.size();
        p->order.insert(p->order.begin() + at, fulls.begin(), fulls.end());
        p->picked.insert(p->picked.begin() + at, (size_t)n, (uint8_t)0);
        if (p->cursor >= at)
            p->cursor += n;
        if (p->anchor >= at)
            p->anchor += n;
        p->st.cursor = p->cursor;
        rows_inserted(*p, at, at + n - 1);
        if (filter)
            p->st.fullMatches = at + n;
    }
    if (!loose.empty()) {
        const int at = (int)p->order.size();
        p->order.insert(p->order.end(), loose.begin(), loose.end());
        p->picked.resize(p->order.size(), 0);
        rows_inserted(*p, at, (int)p->order.size() - 1);
    }
    p->st.total = filter ? p->st.total + seen : (int)p->order.size();
    if (!filter)
        p->st.fullMatches = 0;
    say_counts(*p);
}

using NameIndex = std::unordered_multimap<uint64_t, uint32_t>;

// The entries of `l` by name (name_hash), as ensure_index() makes them.
void index_names(const Listing& l, NameIndex& out)
{
    out.clear();
    out.reserve(l.entries.size() + 64);
    for (size_t i = 0; i < l.entries.size(); ++i) {
        const Entry& e = l.entries[i];
        if (!(e.flags & kGone))
            out.emplace(name_hash(l.name(e), e.len), (uint32_t)i);
    }
}

// A folder's listing and index, let go of: a big one freed on a worker -- the
// index of a folder of 500,000 entries took 20-25 ms to free on the window's
// thread, at the next folder gone to.
void free_later(std::shared_ptr<Listing> l, NameIndex&& index)
{
    const size_t n = index.size() + (l && l.use_count() == 1 ? l->entries.size() : 0);
    NameIndex    own(std::move(index));
    index.clear();
    if (n < 20000)
        return;   // (freed here: a thread costs more)
    work::run("bridge: free_later", [l = std::move(l), own = std::move(own)]() mutable {
        own.clear();
        l.reset();
    });
}

void on_read(int id, uint32_t gen, std::shared_ptr<Listing> listing,
             const std::shared_ptr<std::vector<uint32_t>>& order, SortSpec sorted_by, double ms,
             std::shared_ptr<NameIndex> index)
{
    Pane* p = find(id);
    if (!p || p->read_gen != gen)
        return;
    // Its window shown with these rows, in the frame after this (not before them, empty).
    dil::windows::release_first_show(std::exchange(p->show_hold, 0));
    const auto t_apply = std::chrono::steady_clock::now();
    struct Done
    {
        int                                   id;
        std::chrono::steady_clock::time_point t;
        ~Done()
        {
            Pane* p = g_trace_timing ? find(id) : nullptr;   // (gone if the apply closed it)
            if (!p)
                return;
            const double apply = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
            const double total =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - p->read_t0).count();
            dil::log_info("timing", "%9.1f  shown %s: apply on UI %.2f ms, since read asked %.2f ms", since_process_ms(),
                          narrow(p->path).c_str(), apply, total);
            // What the next turn of the loop sees: the frame with these rows drawn by then.
            dil::post([pid = id, t0 = p->read_t0] {
                Pane* q = find(pid);
                if (q)
                    dil::log_info("timing", "%9.1f  next turn %s: since read asked %.2f ms", since_process_ms(),
                                  narrow(q->path).c_str(),
                                  std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            });
        }
    } done{ id, t_apply };
    // Shown as it was read (a long read): what was selected meanwhile stays
    // selected in the sorted list. The preview's entries are the read's own,
    // by the same numbers (its chunks were copied off the read in order).
    const bool was_preview = p->preview && !deep_view(*p);
    const Held held        = was_preview ? hold_selection(*p) : Held();
    p->preview = false;
    // The one left freed off this thread; the new one taken over whole, so
    // size_all()'s writable() has it alone and does not copy it (it copied
    // the whole listing of a big folder every time it was gone to).
    free_later(std::move(p->listing), std::move(p->by_name));
    p->listing = std::move(listing);
    ++p->listing_epoch;
    p->hash_queued.clear();   // (entry numbers of the old listing; its hashes went with it)
    ++p->hash_gen;
    p->dir_index_dirty = true;   // (another listing: its address may be a freed one's)
    p->by_name.clear();
    if (index) {
        p->by_name.swap(*index);   // made by the read, beside the sort
        p->indexed = p->listing.get();
    } else
        p->indexed = nullptr;
    p->garbage = 0;
    p->sorted  = std::move(*order);
    // In the sort the read began with: a sort asked meanwhile is resort()'s,
    // below -- until then the rows are not searched as p.sort's (order_searchable).
    p->sorted_by    = sorted_by;
    p->sorted_known = true;
    show(*p);
    view_to_top(*p);
    if (was_preview)
        restore_selection(*p, held);
    p->st.loading = false;
    p->st.loadMs  = ms;
    p->st.error   = !p->listing->error          ? std::string()
                  : mtp::is_mtp(p->path)        ? device_error(p->path, p->listing->error)
                                                : error_text(p->listing->error);
    // The Recent section and the palette: every folder gone to that could be
    // read (a place the shell shows too) -- not a deleted folder opened from
    // the bin, which goes by an inner name ("$RXKEZVG") and is gone once
    // restored or deleted.
    if ((!p->listing->error || !p->listing->entries.empty()) && !(bin::in_bin(p->path) && !bin::is_top(p->path)) &&
        session::add_recent(p->path))
        tree::recent_changed();
    say_counts(*p);
    try_focus(*p);   // not there yet: its change on disk brings it (watch)
    // Read whole: the marks of names no longer in it (deleted or moved by
    // another program) go. Only where it has marks: one look-up a mark.
    if (p->st.canMark && !p->listing->error && marks::count(p->path) > 0) {
        ensure_index(*p);
        marks::prune(p->path, [p](const fx::Char* name, int len) { return lookup(*p, name, len) != kNone; });
        p->st.markCount = (int)marks::count(p->path);
    }
    // The order was asked to change while the folder was read.
    // ("Folders first" too: resort() does nothing while the read previews.)
    if (!same_spec(sorted_by, p->sort))
        resort(*p);
    // What changed on disk while it was read.
    std::vector<std::shared_ptr<watch::Batch>> pending;
    pending.swap(p->pending);
    for (const auto& b : pending)
        if (find(id) == p && !p->st.loading)
            apply_batch(*p, *b);
    if (find(id) == p && !p->st.loading)
        size_all(*p, false);
}

void read(Pane& p)
{
    if (p.cancel)
        p.cancel->store(true);
    p.cancel = std::make_shared<std::atomic<bool>>(false);
    p.read_t0 = std::chrono::steady_clock::now();
    if (g_trace_timing)
        dil::log_info("timing", "%9.1f  read asked %s", since_process_ms(), narrow(p.path).c_str());
    const uint32_t gen = ++p.read_gen;
    // A read before this one that was still streaming its rows (a folder left,
    // or F5, past its first chunk) is over: it never reaches on_read(), which
    // alone cleared `preview`. Left set, this read's chunks went onto that
    // one's partial listing -- names read at the wrong offsets, paths in the
    // folder left (open, rename, delete hit its items) -- the 250 ms clear
    // below kept the old rows, and on_read restored a selection from them.
    if (p.preview) {
        p.preview     = false;
        p.order_valid = false;
    }
    p.st.loading       = true;
    p.st.readCleared   = false;
    ++p.st.readSerial;   // (browser.dil readWait starts over at each read)
    p.st.error.clear();
    p.pending.clear();   // the read sees what they say
    stop_sizes(p);
    say_place(p);
    tree::reveal(p.id, p.path);
    // Still reading 250 ms on (a drive waking up, a share, a phone), nothing of it
    // shown yet: the rows of the folder left go -- they stood under the new path,
    // and could be clicked -- and the list shows it is waiting (browser.dil's
    // readWait). A quick read replaces them at once, with no empty frame between.
    // Not when the rows are this folder's own (F5 in a place, the Recycle Bin
    // read again at each of its changes): they blanked, the scroll and a name
    // being typed lost, at every delete into a big bin.
    {
        const int      wid  = p.id;
        const uint32_t wgen = p.read_gen;
        dil::after(250, [wid, wgen] {
            Pane* q = find(wid);
            if (!q || q->closed || q->read_gen != wgen || !q->st.loading || q->preview || q->order.empty())
                return;
            const fx::PathStr& had = q->listing->dir;
            if (!had.empty() && os::same_text(had.c_str(), (int)had.size(), q->path.c_str(), (int)q->path.size()))
                return;
            q->st.readCleared = true;
            free_later(std::move(q->listing), std::move(q->by_name));
            q->by_name.clear();
            q->listing      = std::make_shared<Listing>();
            q->listing->dir = q->path;
            ++q->listing_epoch;
            q->indexed      = nullptr;
            q->dir_index_dirty = true;
            q->order.clear();
            q->sorted.clear();
            q->sorted_known   = false;
            q->order_valid    = false;
            q->st.fullMatches = 0;
            q->st.total       = 0;
            clear_picked(*q);
            q->model.forget();
            rows_reset(*q);
            view_to_top(*q);
            say_counts(*q);
        });
    }

    const int                                id     = p.id;
    const fx::PathStr                        dir    = p.path;
    const SortSpec                           spec   = p.sort;
    const std::shared_ptr<std::atomic<bool>> cancel = p.cancel;
    const bool                               sized  = p.sizes_on;
    const bool                               fresh  = p.mtp_fresh;
    p.mtp_fresh                                     = false;
    std::shared_ptr<Listing>                 pre;
    pre.swap(p.pre_listed);
    if (pre && !os::same_text(pre->dir.c_str(), -1, dir.c_str(), -1))
        pre.reset();
    work::run("bridge: read", [id, gen, dir, spec, cancel, sized, fresh, pre] {
        const auto t0      = std::chrono::steady_clock::now();
        // FILO_TEST_SLOW_READ=<ms>: every read starts that much later, as with a drive waking up.
        static const uint32_t s_slow = [] {
            const fx::PathStr v = os::env(FX_T("FILO_TEST_SLOW_READ"));
            return v.empty() ? 0u : (uint32_t)fx::ttoi(v.c_str());
        }();
        if (s_slow)
            os::sleep_ms(s_slow);
        auto       listing = std::make_shared<Listing>();
        // A folder that takes long is shown as it is read: what is new since
        // the last time goes over as a listing of its own.
        const auto progress = [&](const Listing& l, size_t from) {
            if (l.entries.size() <= from)
                return;
            auto chunk = std::make_shared<Listing>();
            chunk->entries.assign(l.entries.begin() + (ptrdiff_t)from, l.entries.end());
            chunk->names.assign(l.names.begin() + (ptrdiff_t)l.entries[from].name, l.names.end());
            for (const Entry& e : chunk->entries) {
                if (Listing::is_dir(e))
                    ++chunk->dirs;
                else {
                    ++chunk->files;
                    chunk->bytes += e.size;
                }
            }
            dil::post([id, gen, chunk] { on_chunk(id, gen, chunk); });
        };
        if (pre)
            *listing = *pre;   // (go() has just asked for it)
        else if (mtp::is_mtp(dir))
            mtp::list(dir, *listing, *cancel, fresh);   // what the engine keeps, unless F5
        else if (is_server(dir))
            enumerate_shares(dir, *listing);
        else if (shellfolder::is_shell(dir))
            shellfolder::enumerate(dir, *listing, *cancel);
        else
            read_unheld(dir, *cancel, [&] { enumerate(dir, *listing, *cancel, progress, 120); });
        if (cancel->load())
            return;
        // Folder sizes added up before (sizes.h keeps them): on the entries
        // before they are sorted, so a folder sorted by size comes back in
        // the order it was left (Backspace finds its row and its scroll), not
        // reordered as the kept sizes arrive.
        if (sized) {
            for (Entry& e : listing->entries) {
                if (!Listing::is_dir(e) || (e.attrs & os::kAttrLink))
                    continue;
                int64_t bytes = 0, age = 0;
                bool    partial = false;
                if (sizes::cached(join(dir, listing->name(e), e.len), bytes, age, &partial)) {
                    e.size = bytes;
                    e.flags |= kSized | (partial ? kPartial : 0u);
                }
            }
        }
        // The marks file read at start on a worker of its own (src/marks.h):
        // waited for a moment at most, so the first rows come with their dots
        // and a sort by Mark is right -- no wait at all once it was read.
        // (Folders where nothing is marked are not waited for past it either.)
        if (markable(dir))
            marks::wait_ready(200);
        const auto t_sort = std::chrono::steady_clock::now();
        // The index by name the window's changes need (ensure_index), made here
        // beside the sort: on the window's thread it was ~60 ms of a folder of
        // 500,000 entries, every time it was gone to.
        auto        index = std::make_shared<NameIndex>();
        std::thread indexer;
        if (listing->entries.size() >= 50000)
            indexer = std::thread([&] { index_names(*listing, *index); });
        else
            index_names(*listing, *index);
        auto order = std::make_shared<std::vector<uint32_t>>();
        sort_order(*listing, spec, *order);
        if (indexer.joinable())
            indexer.join();
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (g_trace_timing)
            dil::log_info("timing", "%9.1f  read %s: %zu entries, enumerate %.2f ms, sort+index %.2f ms", since_process_ms(),
                          narrow(dir).c_str(), listing->entries.size(),
                          std::chrono::duration<double, std::milli>(t_sort - t0).count(),
                          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_sort).count());
        dil::post([id, gen, listing = std::move(listing), order, spec, ms, index = std::move(index)]() mutable {
            on_read(id, gen, std::move(listing), order, spec, ms, std::move(index));
        });
    });
}

// The columns a folder has until it is given its own: Modified, Type, Size,
// at widths measured for the usual text size (16), grown with the text as
// the rest of the window is.
int default_width(int field);

const char* const kFieldNames[12] = { "Name", "Modified", "Type", "Size", "Created", "Extension", "Attributes",
                                      "CRC-32", "MD5", "SHA-1", "SHA-256", "Mark" };
// The columns after the name: one for each field, the hash fields sharing one.
const size_t kColSlots = 8;

// The setting "view.columns": "Modified, Type=200, Size" -- names in their
// order, a width after one that has it. What is no field's name is passed over.
// `fit`: the window they are for. The columns given no width of their own
// then take at most 60 % of what its list has across, narrowed together when
// they would take more -- at a large text size they took the whole of it, and
// the name column stood at its 120 dp floor (text 28: 1,075 dp of Modified,
// Type and Size in a window of 1,100).
std::vector<std::pair<int, int>> default_cols(const Pane* fit = nullptr)
{
    std::vector<std::pair<int, int>> out;
    std::vector<bool>                given;   // the setting gave this one its width
    const std::string                text = cfg::s("view.columns");
    size_t                           at   = 0;
    while (at <= text.size() && out.size() < kColSlots) {
        size_t end = text.find(',', at);
        if (end == std::string::npos)
            end = text.size();
        std::string one = text.substr(at, end - at);
        at              = end + 1;
        int          width = 0;
        const size_t eq    = one.find('=');
        if (eq != std::string::npos) {
            width = atoi(one.c_str() + eq + 1);
            one.erase(eq);
        }
        std::string name;
        for (char c : one)
            if (c != ' ' && c != '\t')
                name += (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        for (int f = 1; f <= kLastField; ++f) {
            std::string want = kFieldNames[f];
            for (char& c : want)
                c = (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
            bool have = false;
            for (const auto& o : out)
                have = have || o.first == f || (is_hash_field(f) && is_hash_field(o.first));
            if (name == want && !have) {
                out.push_back({ f, width >= 48 ? (width > 900 ? 900 : width) : default_width(f) });
                given.push_back(width >= 48);
            }
        }
    }
    if (fit && fit->geo.w > 0) {
        const int tree  = fit->geo.tree ? (fit->geo.tree_w >= 120 ? fit->geo.tree_w : 230) : 0;
        const int room  = fit->geo.w - tree - 30;   // (the divider, the scroll bar, the name's margin)
        int       fixed = 0, grown = 0;
        for (size_t i = 0; i < out.size(); ++i)
            (given[i] ? fixed : grown) += out[i].second;
        const int budget = room * 6 / 10 - fixed;
        if (room > 0 && grown > 0 && grown > budget)
            for (size_t i = 0; i < out.size(); ++i)
                if (!given[i])
                    out[i].second = std::max(48, budget > 0 ? out[i].second * budget / grown : 48);
    }
    return out;
}

int default_width(int field)
{
    // At 16 as they were (they were measured at 13 and grown by size / 13 --
    // x2.15 at 28, where the rest of the window grows x1.7).
    // (A hash: its hex digits at about 9.5 dp each, and the margins.)
    static const int at16[12] = { 0, 172, 209, 118, 172, 98, 98, 96, 322, 398, 624, 64 };
    const double grow = std::max(1.0, (cfg::f("ui.fontSize") + 1) / 17.0);
    const int    w    = field >= 1 && field <= kLastField ? (int)std::lround(at16[field] * grow) : 100;
    return w > 900 ? 900 : w;
}

void say_cols(Pane& p)
{
    p.st.cols.assign(kColSlots, 0);
    p.st.colWidths.assign(kColSlots, 0);
    int total = 0;
    for (size_t i = 0; i < p.cols.size() && i < kColSlots; ++i) {
        p.st.cols[i]      = p.cols[i].first;
        p.st.colWidths[i] = p.cols[i].second;
        total += p.cols[i].second;
    }
    p.st.colsTotal = total;
    const int algo = hash_algo(p);
    p.st.hashField = algo < 0 ? 0 : hashes::field_of(algo);
}

void keep_cols(Pane& p)
{
    std::vector<int> flat;
    for (const auto& c : p.cols) {
        flat.push_back(c.first);
        flat.push_back(c.second);
    }
    session::set_columns(p.path, flat);
    say_cols(p);
}

void load_cols(Pane& p)
{
    std::vector<int> flat;
    if (cfg::b("view.perFolder") || p.cols.empty()) {
        p.cols.clear();
        if (cfg::b("view.perFolder") && session::columns_of(p.path, flat)) {
            for (size_t i = 0; i + 1 < flat.size() && p.cols.size() < kColSlots; i += 2)
                if (flat[i] >= 1 && flat[i] <= kLastField && (!is_hash_field(flat[i]) || hash_algo(p) < 0))
                    p.cols.push_back({ flat[i], flat[i + 1] < 48 ? 48 : flat[i + 1] });
        } else
            p.cols = default_cols(&p);
    }
    say_cols(p);
}

// The view of the pane's folder: the one it was last given, else (or with
// "remember the view of each folder" off, after the window's first folder)
// what the window has, which starts as the settings' default.
void load_view(Pane& p)
{
    int mode = p.view, size = p.thumb;
    if (cfg::b("view.perFolder") && !session::view_of(p.path, mode, size)) {
        mode = cfg::i("view.mode");
        size = cfg::i("view.size");
    }
    p.view  = mode < 0 || mode > 2 ? 0 : mode;
    p.thumb = size < 32 ? 32 : size > 256 ? 256 : size;
    // Thumbnails: by the setting, and "local disks only" by the drive.
    const int how = cfg::i("view.thumbnails");
    p.thumbs_ok   = how == 0;
    if (how == 1 && p.path.size() >= 3 && (fx::kDrivePaths && p.path[1] == FX_T(':'))) {
        const uint32_t kind = os::drive_type(p.path.substr(0, 3));
        p.thumbs_ok         = kind == os::kDriveFixed || kind == os::kDriveRemovable || kind == os::kDriveRam;
    } else if (how == 1 && !fx::kDrivePaths)
        p.thumbs_ok = sizes::drive_kind(p.path) != 3;   // (not a network folder)
    // A device's: the pictures it keeps itself, by their own setting.
    if (mtp::is_mtp(p.path))
        p.thumbs_ok = how != 2 && cfg::b("view.deviceThumbnails");
    p.st.view      = p.view;
    p.st.thumbSize = p.thumb;
}

// Goes to `path`. `remember`: where it was goes on the back list.
void navigate(Pane& p, const fx::PathStr& asked, bool remember)
{
    if (asked.empty())
        return;
    // A phone reached through the shell (This PC, a path pasted from
    // Explorer): Filo's own engine, never the shell's slow one.
    fx::PathStr path = asked;
    p.shell_device.clear();
    if (shellfolder::is_shell(path) && !mtp::is_mtp(path) && mtp::is_shell_device(path)) {
        const fx::PathStr device = mtp::from_shell(path);
        if (!device.empty())
            path = device;
        else {
            // The phone is still being opened (Filo just started): This PC
            // meanwhile, and the phone's folder once it is there (devices_changed).
            path           = overview_on() ? shellfolder::kOverview : shellfolder::kThisPC;
            p.shell_device = asked;
        }
    }
    ++p.nav_gen;
    if (remember && !p.path.empty() && p.path != path) {
        p.back.push_back(p.path);
        p.forward.clear();
        // A day of browsing in one window: the oldest steps go past 500.
        if (p.back.size() > 500)
            p.back.erase(p.back.begin(), p.back.begin() + 100);
    }
    // The scroll of the folder left, for coming back to it. Only a filtered
    // list's is not: its rows are not the folder's. Nor one left before it
    // was read: the rows still shown were the folder's before it.
    if (!p.path.empty() && p.filter.empty() && !p.st.loading) {
        // Past 256 folders, the quarter not gone to for the longest is let go
        // (it was all of them: going back up after that found nothing).
        if (p.scrolls.size() >= 256) {
            std::vector<std::pair<uint64_t, fx::PathStr>> by_use;
            by_use.reserve(p.scrolls.size());
            for (const auto& it : p.scrolls)
                by_use.push_back({ it.second.used, it.first });
            const size_t drop = by_use.size() / 4;
            std::nth_element(by_use.begin(), by_use.begin() + (ptrdiff_t)drop, by_use.end());
            for (size_t k = 0; k < drop; ++k)
                p.scrolls.erase(by_use[k].second);
        }
        Pane::Spot spot;
        spot.used     = ++p.scroll_tick;
        spot.y        = p.scroll_y;
        const int row = p.view == 0 ? (p.table ? p.table->current_row() : -1) : p.cursor;
        if (row >= 0 && row < (int)p.order.size()) {
            const Entry& e = p.listing->entries[p.order[(size_t)row]];
            spot.name.assign(p.listing->name(e), e.len);
            spot.offset = std::floor((double)row / (p.view_cols > 0 ? p.view_cols : 1)) * p.view_unit - p.scroll_y;
            spot.item   = true;
            const int nb = row > 0 ? row - 1 : (row + 1 < (int)p.order.size() ? row + 1 : -1);
            if (nb >= 0 && nb != row) {
                const Entry& f = p.listing->entries[p.order[(size_t)nb]];
                spot.next.assign(p.listing->name(f), f.len);
                spot.side = nb > row ? 1 : -1;
            }
        }
        p.scrolls[folded(p.path)] = spot;
    }
    p.path = path;
    p.st.driveFrom.clear();
    if (path == shellfolder::kOverview)
        refresh_drives();   // how full they are now
    p.filter.clear();
    p.st.filter.clear();
    p.order_valid = false;
    stop_walk(p);
    p.found.reset();
    drop_found_index(p);
    forget_walks(p);
    p.watch_tries = 0;
    p.watch_retry.cancel();
    // The folder left's hashing stops: its files were still read through the
    // new one's (slow) read, and their answers looked up by name here.
    stop_hashes(p);
    p.want_many.clear();   // (names of the folder left)
    p.want_name.clear();
    p.want_path.clear();
    // A timed want never shown (a filter hid it) left these set: the next
    // came_back()'s untimed want was dropped as expired before it was looked for.
    p.want_timed  = false;
    p.want_rename = false;
    p.want_scroll = -1.0;
    p.want_at     = false;
    p.scroll_y    = 0.0;
    p.to_top      = true;
    p.view_first  = 0;
    p.view_last   = -1;
    // Watched from before it is read, so nothing that happens meanwhile is missed.
    p.sizes_on = !shellfolder::is_shell(path) && !is_server(path) && sizes::wanted(path);
    start_watch(p);
    // The folder the window is in, for the next start: every folder gone to (a
    // place the shell shows too) -- not a deleted folder opened from the bin,
    // which goes by an inner name ("$RXKEZVG") and is gone once restored or deleted.
    const bool deleted = bin::in_bin(path) && !bin::is_top(path);
    if (!deleted) {
        session::set_last_folder(path);
        session::set_slot_folder(p.slot, path);
        sessions::windows_changed();
        // (Its Recent entry once it is read: on_read. Put in here, a folder
        // that could not be opened -- no access, a path that is a file's --
        // stood at the top of Recent.)
    }
    load_view(p);
    load_cols(p);
    // What the folder was last sorted by; one never sorted by hand, the settings'.
    if (cfg::b("view.perFolder")) {
        int  key        = cfg::i("list.sort");
        bool descending = cfg::b("list.sortDescending");
        session::sort_of(path, key, descending);
        p.sort.key        = (SortKey)(key < 0 || key > kLastField ? 0 : key);
        p.sort.descending = descending;
        say_sort(p);
    }
    // Sorted by a hash the columns do not show (no Hash column -- its columns
    // were not kept -- or another algorithm's): it was an order of name ties
    // under a sort the header could not show. By name instead.
    if (is_hash_field((int)p.sort.key)) {
        const int algo = hash_algo(p);
        if (algo < 0 || (int)p.sort.key != hashes::field_of(algo)) {
            p.sort.key        = SortKey::Name;
            p.sort.descending = false;
            say_sort(p);
        }
    }
    read(p);
}

// ---- opening a file ------------------------------------------------------------

using sys::shell_open;

// ---- drives --------------------------------------------------------------------

// The disks' rows as the last refresh made them (the devices' are made anew at
// each publish, from what the engine keeps). Frame thread.
std::vector<ui::DriveRow> g_disk_rows;
// One refresh of the disks at a time: one asked meanwhile runs once the one
// running has shown its rows (at most kPatienceMs). They were never merged: F5,
// every job's end, and every phone's storage event -- one a file written while
// copying to a phone -- each asked every disk again on threads of its own,
// waking sleeping disks, and a mapped drive whose server is gone held a thread
// per refresh until its timeout.
bool g_drives_running = false;
bool g_drives_again   = false;
// Disks being asked right now (upper-case roots): a refresh does not ask one
// again while it still has not answered -- it shows that disk's last row.
std::mutex                       g_asking_m;
std::unordered_set<fx::PathStr>  g_asking_disks;
dil::TimerHandle                 g_devices_soon;
// Which refresh each disk row shown is the answer of (by its root, as the row
// has it): a row with none here is a placeholder. A refresh that answers late
// (a sleeping disk) puts in its answers where the rows shown have an older one
// or none -- its whole list was dropped once a newer refresh was up, and the
// disk kept its placeholder until some later refresh asked it again. Frame thread.
std::unordered_map<std::string, uint32_t> g_disk_answer;
uint32_t                                  g_drives_shown = 0;   // the newest refresh shown
// How the disks' rows are written (the size format, icons on or off), moved
// when either setting changes: a late answer written the old way is not put
// in -- the disk is asked again (it kept the old format until the next refresh).
uint32_t                                  g_drive_look = 0;

// Phones and cameras: each storage a drive of its own (Overview's tiles, the
// tree's Storage section). From what the engine keeps: nothing is asked.
std::vector<ui::DriveRow> device_rows()
{
    const bool                icons_on = cfg::i("list.icons") == 0;
    std::vector<ui::DriveRow> out;
    for (const mtp::Device& dev : mtp::devices())
        for (const mtp::Storage& s : dev.storages) {
            ui::DriveRow r;
            const fx::PathStr root = mtp::path_of(dev.key, s.id);
            r.root  = narrow(root);
            r.label = narrow(dev.storages.size() == 1 ? dev.name : dev.name + FX_T(" \u2014 ") + s.description);
            r.icon  = icons_on ? icons::for_item(root) : std::string();   // one storage: the device's picture
            if (s.capacity > 0) {
                r.free = format_size((int64_t)s.free) + " free of " + format_size((int64_t)s.capacity);
                r.used = 1.0 - (double)s.free / (double)s.capacity;
            }
            out.push_back(std::move(r));
        }
    return out;
}

// The disks' rows and the devices' as they are now, shown. Frame thread.
void publish_drives(std::vector<ui::DriveRow> disks)
{
    g_disk_rows = disks;
    std::vector<ui::DriveRow> devices = device_rows();
    disks.insert(disks.end(), std::make_move_iterator(devices.begin()), std::make_move_iterator(devices.end()));
    // The same drives in the same order (a free space moved -- 3x a second while
    // a copy goes to a phone): only the rows that differ are set. Assigned, the
    // Overview's tiles were all made again each time: a double click on one
    // fell on two tiles and opened nothing, the hover blinked.
    const std::vector<ui::DriveRow>& was  = g_drives.rows();
    bool                             same = was.size() == disks.size();
    for (size_t i = 0; same && i < disks.size(); ++i)
        same = was[i].root == disks[i].root;
    if (same) {
        for (size_t i = 0; i < disks.size(); ++i) {
            const ui::DriveRow& a = was[i];
            const ui::DriveRow& b = disks[i];
            if (a.label != b.label || a.free != b.free || a.used != b.used || a.icon != b.icon)
                g_drives.set((int)i, b);
        }
    } else
        g_drives.assign(std::move(disks));
    tree::set_storage(g_drives.rows());
}

// A device came, went, or a storage's free space changed (an event a file
// while a copy goes to a phone): only the devices' rows, a moment later, a
// burst of them once. The disks are not asked at all.
// At most one publish every 300 ms, never put off: re-armed at each event, a
// phone copy (an event a file) kept it waiting for as long as the copy ran --
// the phone's free space stood still, and a second phone plugged in or out
// got no tile (or kept one) until the copy paused.
void device_rows_soon()
{
    // No disk refresh shown yet (Filo just started): it shows the devices too.
    // Published now, a phone found at start had its tiles up alone, and the
    // disks came in above them a moment later.
    if (g_drives_shown == 0)
        return;
    if (g_devices_soon.active())
        return;   // (the one due takes this event's state too: it reads the engine when it runs)
    g_devices_soon = dil::after(300, [] { publish_drives(g_disk_rows); });
}

// A refresh's disk rows (`got`: which of them it has the disk's answer for --
// the others are placeholders, or copies of rows shown while an earlier
// refresh still asks that disk), merged into what is shown. Frame thread.
void merge_drives(std::vector<ui::DriveRow> rows, const std::vector<char>& got, uint32_t serial, uint32_t look)
{
    auto shown_row = [](const std::string& root) -> const ui::DriveRow* {
        for (const ui::DriveRow& r : g_disk_rows)
            if (r.root == root)
                return &r;
        return nullptr;
    };
    if (serial >= g_drives_shown) {
        // The newest: its list of drives. A row it has no answer for keeps
        // the one shown when that is an answer (better than a placeholder).
        g_drives_shown = serial;
        // Written before a change of the size format or the icons (a slow
        // disk's answer to a refresh still the newest shown, the one asked
        // after the change not up yet): shown, but not taken as answers --
        // they were, and the next refresh, which had not asked that disk (it
        // was being asked), kept its old-format row. Asked again.
        const bool stale = look != g_drive_look;
        bool       again = false;
        for (size_t i = 0; i < rows.size(); ++i) {
            if (i < got.size() && got[i]) {
                if (stale) {
                    g_disk_answer.erase(rows[i].root);
                    again = true;
                } else
                    g_disk_answer[rows[i].root] = serial;
                continue;
            }
            const ui::DriveRow* was = shown_row(rows[i].root);
            if (was && g_disk_answer.count(rows[i].root))
                rows[i] = *was;
        }
        publish_drives(std::move(rows));
        if (again)
            refresh_drives();   // (merged with one running: g_drives_again)
        return;
    }
    // An older one, late: only its answers, over rows shown that hold an older
    // answer or none. Written before a change of format or icons: asked again.
    if (look != g_drive_look) {
        for (size_t i = 0; i < rows.size() && i < got.size(); ++i)
            if (got[i]) {
                refresh_drives();   // (merged with one running: g_drives_again)
                break;
            }
        return;
    }
    std::vector<ui::DriveRow> now     = g_disk_rows;
    bool                      changed = false;
    for (size_t i = 0; i < rows.size() && i < got.size(); ++i) {
        if (!got[i])
            continue;
        for (ui::DriveRow& r : now)
            if (r.root == rows[i].root) {
                const auto a = g_disk_answer.find(r.root);
                if (a == g_disk_answer.end() || a->second < serial) {
                    r                           = rows[i];
                    g_disk_answer[rows[i].root] = serial;
                    changed                     = true;
                }
            }
    }
    if (changed)
        publish_drives(std::move(now));
}

void refresh_drives()
{
    if (g_drives_running) {
        g_drives_again = true;   // (run once the one running has shown its rows)
        return;
    }
    g_drives_running = true;
    // A sleeping or a network drive can hold these calls for seconds. (The
    // settings are read here: the frame thread writes them.)
    const bool icons_on = cfg::i("list.icons") == 0;
    const int  format   = g_size_format;   // (read here: the frame thread writes it)
    // Each refresh has its number: one that answers after a later one (a
    // sleeping drive held it) is dropped, not put over the newer rows.
    static uint32_t s_serial = 0;
    const uint32_t  serial   = ++s_serial;
    const uint32_t  look     = g_drive_look;
    // A disk still being asked by an earlier refresh shows its last row.
    auto last = std::make_shared<std::vector<ui::DriveRow>>(g_disk_rows);
    work::run("bridge: refresh_drives", [icons_on, format, serial, last, look] {
        // Each drive is asked on a thread of its own: they were asked one
        // after another, so a mapped drive whose server is gone held the
        // whole list -- a stick just put in showed only once that drive's
        // calls gave up, many seconds later. What has answered within
        // kPatienceMs is shown (the others by their kind's name, nothing yet
        // of how full they are), and the list again once all have.
        const int kPatienceMs = 1500;
        struct Ask
        {
            std::mutex                m;
            std::condition_variable   cv;
            std::vector<ui::DriveRow> rows;   // a drive's placeholder until it answers
            std::vector<char>         got;    // ...and whether it has (merge_drives())
            size_t                    left = 0;
        };
        auto ask = std::make_shared<Ask>();
        const std::vector<fx::PathStr> roots = sys::roots();
        auto kind_name = [](uint32_t type) {
            return type == os::kDriveRemovable ? FX_T("Removable Disk")
                 : type == os::kDriveRemote    ? FX_T("Network Drive")
                 : type == os::kDriveDisc      ? FX_T("CD Drive")
                                               : FX_T("Local Disk");
        };
        std::vector<uint32_t> types;
        for (const fx::PathStr& d : roots) {
            const uint32_t type = os::drive_type(d);
            if (type == os::kDriveNone)
                continue;
            ui::DriveRow r;
            r.root  = narrow(d);
            r.label = narrow(sys::root_label(d, kind_name(type)));
            ask->rows.push_back(std::move(r));
            types.push_back(type);
        }
        // Disks an earlier refresh is still asking (a dead share's drive): its
        // last row, not asked again -- each refresh held one more thread on it.
        std::vector<char> asking(ask->rows.size(), 0);
        {
            std::lock_guard<std::mutex> g(g_asking_m);
            for (size_t i = 0; i < ask->rows.size(); ++i) {
                fx::PathStr k = widen(ask->rows[i].root);
                fold(k);
                if (!g_asking_disks.insert(k).second) {
                    asking[i] = 1;
                    for (const ui::DriveRow& was : *last)
                        if (was.root == ask->rows[i].root)
                            ask->rows[i] = was;
                }
            }
        }
        for (char a : asking)
            ask->left += a ? 0 : 1;
        ask->got.assign(ask->rows.size(), 0);
        for (size_t i = 0; i < ask->rows.size(); ++i) {
            if (asking[i])
                continue;
            const fx::PathStr  d    = widen(ask->rows[i].root);
            const uint32_t     type = types[i];
            work::run("bridge: refresh_drives", [ask, i, d, type, icons_on, format, kind_name] {
                fx::PathStr    label;
                bool           sized = false;
                uint64_t       avail = 0, total = 0;
                const bool     has   = sys::drive_facts(d, label, sized, avail, total);
                const fx::PathStr name = has && !label.empty() ? label : fx::PathStr(kind_name(type));
                ui::DriveRow r;
                r.root  = narrow(d);
                r.label = narrow(sys::root_label(d, name));
                // (Its picture whether or not it says how full it is: a card
                // reader or a disc drive with nothing in it had none.)
                r.icon = icons_on ? icons::for_item(d) : std::string();
                if (sized && total > 0) {
                    r.free = format_size_as((int64_t)avail, format) + " free of " +
                             format_size_as((int64_t)total, format);
                    r.used = 1.0 - (double)avail / (double)total;
                }
                {
                    std::lock_guard<std::mutex> g(g_asking_m);
                    fx::PathStr k = d;
                    fold(k);
                    g_asking_disks.erase(k);
                }
                std::lock_guard<std::mutex> g(ask->m);
                ask->rows[i] = std::move(r);
                ask->got[i]  = 1;
                --ask->left;
                ask->cv.notify_all();
            });
        }
        // The devices' rows are made at each publish on the frame thread, as
        // they are then (publish_drives): made here, a refresh that waited on a
        // slow disk put back a phone's storages as they were when it began.
        // `first`: this refresh's first showing -- the next one asked meanwhile may start.
        auto publish = [&](std::unique_lock<std::mutex>& held, bool first) {
            auto rows = std::make_shared<std::vector<ui::DriveRow>>(ask->rows);
            auto got  = std::make_shared<std::vector<char>>(ask->got);
            held.unlock();
            dil::post([rows, got, serial, first, look] {
                // (A later refresh's rows up already: only this one's answers go in.)
                merge_drives(std::move(*rows), *got, serial, look);
                if (first) {
                    g_drives_running = false;
                    if (g_drives_again) {
                        g_drives_again = false;
                        refresh_drives();
                    }
                }
            });
            held.lock();
        };
        std::unique_lock<std::mutex> lock(ask->m);
        if (!ask->cv.wait_for(lock, std::chrono::milliseconds(kPatienceMs), [&] { return ask->left == 0; })) {
            publish(lock, true);   // the ones that answered; the slow ones as placeholders
            ask->cv.wait(lock, [&] { return ask->left == 0; });
            publish(lock, false);
        } else
            publish(lock, true);
    });
}

// ---- settings ---------------------------------------------------------------------

// A row of the list and the tree: the settings' height, but never shorter
// than the text needs (a line of ui.fontSize and 3 dp above and below). The
// two were apart: text of 22 px and more in the usual 28 dp row was cut and
// ran into the next. (At the usual 16 px: 28, the usual row.)
int row_height()
{
    const double text = cfg::f("ui.fontSize");
    return std::max(cfg::i("list.rowHeight"), (int)std::ceil(text * 1.35) + 6);
}

// What the windows read of the settings, as the Cfg global.
// What the system has (src/os.h), for the windows to ask: once, at start.
void push_caps()
{
    const os::Caps& c = os::caps();
    ui::Caps::set_shellMenu(c.shellMenu);
    ui::Caps::set_shellProperties(c.shellProperties);
    ui::Caps::set_shellPlaces(c.shellPlaces);
    ui::Caps::set_shellEngine(c.shellEngine);
    ui::Caps::set_driveLetters(c.driveLetters);
    ui::Caps::set_networkShares(c.networkShares);
    ui::Caps::set_shortNames(c.shortNames);
    ui::Caps::set_compression(c.compression);
    ui::Caps::set_encryption(c.encryption);
    ui::Caps::set_cloudPin(c.cloudPin);
    ui::Caps::set_attributes(c.attributes);
    ui::Caps::set_permissions(c.permissions);
    ui::Caps::set_setCreated(c.setCreated);
    ui::Caps::set_trash(c.trash);
    ui::Caps::set_trashPerVolume(c.trashPerVolume);
    ui::Caps::set_devices(c.devices);
    ui::Caps::set_taskbarPerWindow(c.taskbarPerWindow);
    ui::Caps::set_caseSensitive(c.caseSensitive);
    ui::Caps::set_dilDrops(c.dilDrops);
    ui::Caps::set_openWith(c.openWith);
    ui::Words::set_bin(os::words().bin);
    ui::Words::set_system(os::words().system);
    ui::Words::set_drive(os::words().drive);
    ui::Words::set_drives(os::words().drives);
    ui::Words::set_binNames(os::words().binNames);
}

void push_settings()
{
    ui::Cfg::set_rowHeight(row_height());
    // The accent: one of the named ones, or six hex digits; anything else is Windows' own.
    static const unsigned named[] = { 0, 0x0078D4, 0x038387, 0x107C10, 0x847545, 0xCA5010, 0xD13438, 0xE3008C, 0x8764B8, 0x515C6B };
    const int how    = cfg::i("ui.accent");
    bool      own    = how >= 1 && how <= 9;
    unsigned  colour = own ? named[how] : 0;
    if (how == 10) {
        std::string hex = cfg::s("ui.accentOther");
        if (!hex.empty() && hex[0] == '#')
            hex.erase(0, 1);
        // "#AARRGGBB" (the settings window writes a colour that is not solid
        // so): its alpha left out -- an accent is opaque. It was refused, and
        // Windows' own accent shown while the setting said "Another".
        if (hex.size() == 8)
            hex.erase(0, 2);
        char* end = nullptr;
        const unsigned long v = hex.size() == 6 ? strtoul(hex.c_str(), &end, 16) : 0;
        if (hex.size() == 6 && end && *end == 0) {
            own    = true;
            colour = (unsigned)v;
        }
    }
    ui::Cfg::set_accentRed((int)((colour >> 16) & 0xFF));
    ui::Cfg::set_accentGreen((int)((colour >> 8) & 0xFF));
    ui::Cfg::set_accentBlue((int)(colour & 0xFF));
    ui::Cfg::set_accentOwn(own);

    // The mouse wheel, for every list of every window: the system's lines a
    // notch, a row each (on Windows as Explorer scrolls; what each system has to
    // follow: bridge_os.h follow_wheel(); the speed's first choice), or a
    // multiple of DIL's own step.
    {
        static const float speeds[] = { 1.0f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f };   // [0]: follow the system
        const int          sp       = cfg::i("wheel.speed");
        dil::WheelScroll   w;
        w.scale = speeds[sp >= 0 && sp < 6 ? sp : 3];
        if (sp == 0) {
            w.line_dp = (float)row_height();
            w.lines   = -1.0f;   // the system's, read at each notch
        }
        dil::set_wheel_scroll(w);
    }

    const double text = cfg::f("ui.fontSize");   // one decimal: 16.5
    ui::Cfg::set_fontSize(text);
    // The controls' own texts (menus, the settings window's fields, tooltips)
    // are the style's, 14 where the list's names were 13: they keep that step.
    // Fluent's body is 16.
    dil::screen::set_app_font_scale((float)(text + 1) / 16.0f);
    // Zoom: how big a dp is, as a share of the style's own Theme.desktopScale
    // (read before it is first written). DIL reads it before a frame is built
    // and lays every window out again; written here, not by ui/main.dil, so it
    // is there before the first frame makes the windows -- they would be made
    // at the style's size and keep those pixels. (100 % is the style's own
    // number, not one worked out from it.)
    {
        static double own  = 0.0;
        static int    last = 0;   // the zoom the kept places are in
        if (own <= 0.0)
            own = ui::Theme::desktopScale();
        const int zoom = 50 + 5 * cfg::i("ui.zoomStep");
        ui::Theme::set_desktopScale(zoom == 100 ? own : own * zoom / 100.0);
        // A window keeps its pixels, which are other dp now: the places kept
        // in dp follow, so each is where it was on screen. The windows that
        // are up say their own (moved()); a maximised or minimised one says
        // nothing of the place it goes back to.
        if (last > 0 && zoom != last) {
            const double k = (double)last / zoom;
            session::zoomed(k);
            sessions::zoomed(k);
            for (auto& it : g_panes)
                if (!it.second->closed && (it.second->geo.maximized || it.second->minimized)) {
                    session::zoom_geo(it.second->geo, k);
                    session::update(it.second->slot, it.second->geo);
                }
        }
        last = zoom;
    }
    // The font: the app's own texts by set_app_font(), the controls' by the
    // default family. A name the system has no file for falls back to its own.
    // (The nine named ones are this system's: src/os.h Fonts.)
    const int         which  = cfg::i("ui.font");
    const std::string family = which >= 0 && which < 9 ? std::string(os::fonts().families[which]) : cfg::s("ui.fontOther");
    dil::font::set_app_font(family.c_str(), 0.0f);
    dil::font::set_default_family(family.empty() ? "sans-serif" : family.c_str());
    sys::set_text_render(cfg::i("ui.textRender"));
    ui::Cfg::set_theme(cfg::i("theme"));
    ui::Cfg::set_showStorage(cfg::b("tree.storage"));
    ui::Cfg::set_searchOnTop(cfg::i("search.position") == 1);
    // Where the path's last crumb is cut when it is wider than the box: a Text
    // elide word (browser.dil Crumb).
    static const char* const elides[] = { "ElideLeft", "ElideMiddleStart", "ElideMiddle", "ElideMiddleEnd", "ElideRight" };
    const int elide = cfg::i("ui.pathElide");
    ui::Cfg::set_pathElide(elides[elide >= 0 && elide < 5 ? elide : 2]);
    // The bar's arrangement (src/barorder.h): what its edit mode saved.
    ui::Cfg::set_barOrder(cfg::s("bar.order"));
    ui::Cfg::set_barKnown(cfg::s("bar.known"));
    // The context menus' arrangement (src/menuorder.h): what the Menus page saved.
    ui::Cfg::set_menuItems(cfg::s("menu.items"));
    ui::Cfg::set_menuFolder(cfg::s("menu.folder"));
    ui::Cfg::set_hashAlgorithm(cfg::i("hashes.algorithm"));
    ui::Cfg::set_typeToFilter(cfg::b("search.typeToFilter"));
    // (Where there is no bin, the Delete key is Shift+Delete: for good, asked first.)
    ui::Cfg::set_recycle(cfg::b("ops.recycle") && os::caps().trash);
    // Filo's own copy engine's speed limit, for the copies already running too.
    fastops::set_speed_limit((uint64_t)std::max(0, cfg::i("ops.speedLimit")) << 20);
    ui::Cfg::set_confirmDelete(cfg::b("ops.confirmDelete"));
    ui::Cfg::set_confirmForever(cfg::b("ops.confirmDeleteForever"));
    ui::Cfg::set_cursorBorder(cfg::b("list.cursorBorder"));
    ui::Cfg::set_cursorBorderOpacity((float)cfg::f("list.cursorBorderOpacity"));
    ui::Cfg::set_clickRename(cfg::b("list.clickRename"));
    ui::Cfg::set_showExtensions(cfg::b("list.showExtensions"));
    ui::Cfg::set_foldersFirst(cfg::b("list.foldersFirst"));
    ui::Cfg::set_keysFromChild(cfg::b("nav.keysFromChild"));
    // Kept on screen: a linger no one waits out (the bar still hides when
    // everything fits, which AlwaysOn would not).
    ui::Cfg::set_scrollbarMs(cfg::b("ui.scrollbarsAlways") ? 1000000000 : cfg::i("ui.scrollbarSeconds") * 1000);

    // Zebra rows: on or off for each, and the two colours -- "#RRGGBB" or
    // "#AARRGGBB" (alpha first), anything else (empty) leaves it automatic.
    ui::Cfg::set_zebraList(cfg::b("list.zebra"));
    ui::Cfg::set_zebraTree(cfg::b("tree.zebra"));
    auto zebra = [](const char* key, bool& automatic) -> dil::Color {
        std::string hex = cfg::s(key);
        while (!hex.empty() && hex.back() == ' ')
            hex.pop_back();
        while (!hex.empty() && hex.front() == ' ')
            hex.erase(0, 1);
        if (!hex.empty() && hex[0] == '#')
            hex.erase(0, 1);
        char* end = nullptr;
        const unsigned long v = hex.size() == 6 || hex.size() == 8 ? strtoul(hex.c_str(), &end, 16) : 0;
        automatic = !(end && *end == 0 && (hex.size() == 6 || hex.size() == 8));
        if (automatic)
            return dil::Color::rgba(0, 0, 0, 0);
        const unsigned a = hex.size() == 8 ? (unsigned)((v >> 24) & 0xFF) : 0xFF;
        return dil::Color::rgba((uint8_t)((v >> 16) & 0xFF), (uint8_t)((v >> 8) & 0xFF), (uint8_t)(v & 0xFF), (uint8_t)a);
    };
    // The file list's pair and the tree's, each its own.
    bool automatic = true;
    ui::Cfg::set_listZebraFirst(zebra("list.zebraFirst", automatic));
    ui::Cfg::set_listZebraFirstAuto(automatic);
    ui::Cfg::set_listZebraSecond(zebra("list.zebraSecond", automatic));
    ui::Cfg::set_listZebraSecondAuto(automatic);
    ui::Cfg::set_treeZebraFirst(zebra("tree.zebraFirst", automatic));
    ui::Cfg::set_treeZebraFirstAuto(automatic);
    ui::Cfg::set_treeZebraSecond(zebra("tree.zebraSecond", automatic));
    ui::Cfg::set_treeZebraSecondAuto(automatic);
    // Behind the list and the tree, read as a zebra colour is (empty: the theme's).
    ui::Cfg::set_paneBackground(zebra("ui.paneBackground", automatic));
    ui::Cfg::set_paneBackgroundAuto(automatic);
    zip::configure(cfg::i("ops.zipLevel"), cfg::i("ops.zipLegacyNames") == 0);
    g_size_format = cfg::i("list.sizeFormat");
    g_show_ext    = cfg::b("list.showExtensions");
    g_hide_mask   = (cfg::b("list.showHidden") ? 0u : (uint32_t)os::kAttrHidden) |
                  (cfg::b("list.showSystem") ? 0u : (uint32_t)os::kAttrSystem);
    g_plain_icons = cfg::i("list.icons") == 1;
    g_own_icons   = cfg::b("list.ownIcons");
    appicons::set_shown(cfg::b("list.apkIcons"), cfg::b("list.linuxIcons"));
    appicons::set_most_bare(cfg::i("list.linuxIconsMost"));
    // (Read here at start, before the first window's watch; a change of it
    // later is settings_changed()'s, which starts the watches again.)
    if (!g_watch_mode_read) {
        g_watch_mode_read = true;
        const int mode    = cfg::i("watch.mode");
        g_watch_mode      = mode < 0 || mode > 2 ? 0 : mode;
    }
    g_date_format = cfg::i("list.dateFormat");
}

// The phone and camera engine started. Where a device Filo opens is taken
// from every other program (os::caps().devicesTaken), not with the Devices
// section switched off: the desktop then keeps its phones. (Switched off
// while Filo runs, the devices it has stay its own until it ends.)
void look_for_devices()
{
    static bool begun = false;
    if (begun || (os::caps().devicesTaken && !cfg::b("tree.devices")))
        return;
    begun = true;
    mtp::start([] { dil::post([] { devices_changed(); }); },
               [](const fx::PathStr& folder) { dil::post([folder] { device_folder_changed(folder); }); });
}

void settings_changed(const std::string& key)
{
    push_settings();
    const bool all = key.empty();
    if (all || key == "tree.devices")
        look_for_devices();
    // The saved sessions' times, as the dates are written now.
    if (all || key == "list.dateFormat" || key.compare(0, 9, "sessions.") == 0)
        sessions::retext();
    // How folders are followed: every window's watch started again the new
    // way, and its folder read for what happened between the two. (Only when
    // it is another: a settings file read again says every key.)
    {
        int mode = cfg::i("watch.mode");
        mode     = mode < 0 || mode > 2 ? 0 : mode;
        if (mode != g_watch_mode) {
            g_watch_mode = mode;
            dil::log_info("filo", "watch: folders are followed by %s now",
                          mode == 1 ? "their drive's root" : mode == 2 ? "the change journal" : "a handle of their own");
            for (auto& it : g_panes) {
                Pane& p = *it.second;
                if (p.closed || shellfolder::is_shell(p.path) || is_server(p.path))
                    continue;
                p.watch_tries = 0;
                p.watch_retry.cancel();
                start_watch(p);
                if (p.watcher && !p.st.loading)
                    resync(p);
            }
        }
    }
    // The Menus page's rows follow a menu changed elsewhere (settings.json edited by hand).
    if (all || key.compare(0, 5, "menu.") == 0)
        menus::refresh();
    if (all || key == "list.icons" || key == "list.sizeFormat")
        ++g_drive_look;   // (the disks' rows written the old way are asked again: merge_drives)
    if (all || key.compare(0, 5, "tree.") == 0 || key == "list.icons") {
        tree::rebuild_all();
        refresh_drives();
    }
    // Sizes written another way: the rows are drawn again below ("list."); the
    // drive tiles and the tree's Storage section (their "free of" lines) and
    // each status bar's total (and so the selection's share) are made again --
    // they kept the old way until something else made them.
    if (key == "list.sizeFormat") {
        refresh_drives();
        for (auto& it : g_panes)
            if (!it.second->closed)
                say_counts(*it.second);
    }
    // The jobs' bars on the taskbar buttons switched on or off.
    if (all || key == "ops.taskbarProgress")
        jobs::refresh_bars();
    // The taskbar button's menu of folders switched on or off.
    if (key == "ui.jumpList")
        jump_list_follow();
    // Overview switched off: a window showing it goes to Windows' This PC.
    if ((all || key == "tree.overview") && !overview_on())
        for (auto& it : g_panes)
            if (!it.second->closed && it.second->path == shellfolder::kOverview)
                navigate(*it.second, os::caps().shellPlaces ? fx::PathStr(shellfolder::kThisPC) : sys::home_path(), false);
    // The Hash column's size limit or kinds of drive: what it shows looked at again.
    if (all || key.compare(0, 7, "hashes.") == 0)
        for (auto& it : g_panes)
            if (!it.second->closed)
                hash_soon(*it.second);
    // Folder sizes switched on or off, or for another kind of drive.
    if (all || key.compare(0, 6, "sizes.") == 0) {
        for (auto& it : g_panes) {
            Pane&      p  = *it.second;
            // (As navigate(): never a server's share list -- every share would be walked.)
            const bool on = !p.closed && !shellfolder::is_shell(p.path) && !is_server(p.path) && sizes::wanted(p.path);
            if (p.closed || on == p.sizes_on)
                continue;
            p.sizes_on = on;
            start_watch(p);   // under its folders too, or no longer
            if (on) {
                size_all(p, false);
                continue;
            }
            stop_sizes(p);
            Listing& l = writable(p);
            for (Entry& e : l.entries)
                if (Listing::is_dir(e)) {
                    e.flags &= ~(kSized | kSizing | kPartial);
                    e.size = 0;
                }
            if (p.sort.key == SortKey::Size)
                resort(p);
            else if (!p.order.empty()) {
                p.model.forget();
                p.model.changed(0, (int)p.order.size() - 1);
            }
            say_counts(p);
        }
    }
    // The defaults for a folder not set up: the windows on such a folder take them.
    if (all || key == "view.columns" || key == "list.sort" || key == "list.sortDescending") {
        for (auto& it : g_panes) {
            Pane&            p = *it.second;
            if (p.closed)
                continue;   // (its window is going: no rows started again, no sort begun for it)
            std::vector<int> own;
            if (!session::columns_of(p.path, own)) {
                const std::vector<std::pair<int, int>> cols = default_cols(&p);
                // (Only when they are other columns: a settings file read again
                // says every key, and this started each list over, its selection gone.)
                if (cols != p.cols) {
                    const Held held = hold_selection(p);
                    p.cols          = cols;
                    say_cols(p);
                    p.model.forget();
                    rows_reset(p);
                    restore_selection(p, held);
                }
            }
            int  sort_key   = 0;
            bool descending = false;
            if (!session::sort_of(p.path, sort_key, descending)) {
                const int k = cfg::i("list.sort");
                const SortKey to = (SortKey)(k < 0 || k > 6 ? 0 : k);
                if (p.sort.key != to || p.sort.descending != cfg::b("list.sortDescending")) {
                    p.sort.key        = to;
                    p.sort.descending = cfg::b("list.sortDescending");
                    say_sort(p);
                    resort(p);
                }
            }
        }
    }
    // What changes the rows or their order: every window's list is made again,
    // what was selected staying selected. What only changes how rows look
    // (zebra, dates, sizes, icons, click to rename) has them drawn again -- it
    // made every list anew too, which let go of every window's selection and
    // started every search of the subfolders over.
    const bool rows_change = all || key == "list.showHidden" || key == "list.showSystem" ||
                             key == "list.showExtensions" || key == "list.foldersFirst";
    const bool looks       = !rows_change && key.compare(0, 5, "list.") == 0 && key != "list.rowHeight" &&
                       key != "list.sort" && key != "list.sortDescending";
    for (auto& it : g_panes) {
        Pane& p = *it.second;
        if (p.closed)
            continue;
        if (looks || key == "view.listMaxWidth" || key == "ui.fontSize" || key == "ui.zoomStep" || key == "ui.font" || key == "ui.fontOther") {
            if (!p.order.empty()) {
                p.model.forget();
                p.model.changed(0, (int)p.order.size() - 1);
            }
            say_list_width(p, true);
            continue;
        }
        if (!rows_change)
            continue;
        if (p.sort.folders_first != cfg::b("list.foldersFirst")) {
            p.sort.folders_first = cfg::b("list.foldersFirst");
            resort(p);
        } else if (!p.preview) {
            if (deep_view(p)) {
                // The search matches by these (hidden items, extensions): looked for again.
                if (p.walk_hide != hidden_mask() || p.walk_noext != match_noext(p.filter))
                    start_walk(p);
                else {
                    p.model.forget();
                    if (!p.order.empty())
                        p.model.changed(0, (int)p.order.size() - 1);
                }
            } else {
                const Held held = hold_selection(p);
                show(p);
                restore_selection(p, held);
            }
        }
        say_list_width(p, true);
    }
}

using sys::home_path;
void         quit();

// Start folder "by window number": the window's number is known only once it
// is made (new_pane() takes it), so what is asked for until then is this --
// '?' is in no path -- and new_pane() puts that number's folder in its place.
const fx::Char kBySlot[] = FX_T("?window-number");

fx::PathStr usable_start(fx::PathStr f);

// What a window shows when it is given no folder, by the settings.
fx::PathStr default_folder()
{
    const int how = cfg::i("start.from");
    if (how == 4 && overview_on())
        return shellfolder::kOverview;
    if (how == 2)
        return kBySlot;
    return usable_start(how == 1 ? session::last_folder() : how == 3 ? clean_path(widen(cfg::s("start.custom"))) : fx::PathStr());
}

// A remembered start folder `f`, as it is to be gone to: the home folder when
// there is none or it is no longer a folder.
fx::PathStr usable_start(fx::PathStr f)
{
    if (f == shellfolder::kOverview && overview_on())
        return f;
    // A place (This PC, the Recycle Bin, Network) or a server's shares: taken
    // as it is, as a path on the command line is -- asked of the disk below,
    // it was "not a folder", and Filo closed there opened on the home folder.
    // (Not a phone's folder: its device is not open yet at start.)
    if (!f.empty() && f != shellfolder::kOverview && !mtp::is_mtp(f) && (shellfolder::is_shell(f) || is_server(f)))
        return f;
    if (!f.empty()) {
        // On a share (or a drive mapped to one) the disk is not asked here: a
        // share gone away held the new window for seconds before it opened.
        // The window goes there and its read says why it cannot be shown.
        bool remote = f.compare(0, 2, FX_T("\\\\")) == 0;
        if (!remote && f.size() >= 2 && (fx::kDrivePaths && f[1] == FX_T(':'))) {
            const fx::Char root[4] = { f[0], FX_T(':'), fx::kSep, 0 };
            remote                = os::drive_type(root) == os::kDriveRemote;
        }
        if (remote)
            return f;
        const uint32_t attrs = os::attrs(long_path(f));
        if (attrs != os::kAttrNone && (attrs & os::kAttrDir))
            return f;
    }
    return home_path();
}

// The windows on drive `d` whose watch ended while it was asked to go (one
// served by the drive's root or its change journal ends then; one with a
// handle of its own only lets go) are watched again, and read for what
// happened meanwhile.
void rewatch_windows(fx::Char d)
{
    for (auto& it : g_panes) {
        Pane& p = *it.second;
        if (p.closed || p.watcher || p.path.size() < 2 || p.path[1] != FX_T(':') || shellfolder::is_shell(p.path))
            continue;
        const fx::Char c = p.path[0];
        if ((c >= FX_T('a') && c <= FX_T('z') ? (fx::Char)(c - FX_T('a') + FX_T('A')) : c) != d)
            continue;
        p.watch_tries = 0;
        p.watch_retry.cancel();
        start_watch(p);
        if (p.watcher)
            resync(p);
    }
}

// ---- what the system says (src/bridge_os.h's Events) -------------------------------

// Something was put on the clipboard.
void clipboard_changed()
{
    ui::Fx::set_canPaste(ops::clip_has_files());
    // Something else is on the clipboard now: nothing is cut any longer.
    if (!g_cut.empty() && ops::clip_serial() != g_cut_serial) {
        g_cut.clear();
        cut_changed();
    }
}

// A volume came or went (a USB stick, a card, a disk image): the trees'
// drives and the Storage section follow -- once, a moment later, since a
// device says so several times over.
void volumes_changed()
{
    // A phone or camera (GUID_DEVINTERFACE_WPD) too: the engine looks again
    // (it gathers several notices into one look itself).
    mtp::rescan();
    dil::post([] {
        g_drives_soon.cancel();
        g_drives_soon = dil::after(700, [] {
            // What was known of each letter's drive may be of another one now.
            sizes::drives_changed();
            disks::forget_all();
            // (A letter's last answer may be another disk's now: not kept over the next placeholder.)
            g_disk_answer.clear();
            sys::watch_volumes();   // a drive that came is registered for its "asked to go" notices
            tree::drives_changed();
            refresh_drives();
        });
    });
}

// What the Recycle Bin holds changed.
void bin_changed()
{
    // A delete of many items says so for each: read once, a moment later.
    dil::post([] {
        g_bin_soon.cancel();
        g_bin_soon = dil::after(400, [] {
            for (auto& it : g_panes) {
                Pane& p = *it.second;
                if (!p.closed && bin::is_top(p.path) && !p.st.loading)
                    resync(p);
            }
        });
    });
}

// Between two windows' folders, where one text carries several to the Filo that
// runs: a control character, which is in no Windows name and in none anyone types.
const char kNextMark = '\x1e';

// The windows held until the question about them is answered (ask_windows()).
std::vector<std::string> g_windows_held;

// Whether `n` windows asked for at once are more than Filo opens unasked
// ("ops.openAskCount"; 0: never asked).
bool too_many_windows(size_t n)
{
    const int most = cfg::i("ops.openAskCount");
    return most > 0 && n > (size_t)most;
}

// Asked before they open, in a window of its own: at a start there is no other.
// More asked for while the question is up are added to it.
void ask_windows(const std::vector<std::string>& requests)
{
    static int serial = 0;
    g_windows_held.insert(g_windows_held.end(), requests.begin(), requests.end());
    ui::Fx::set_windowsAsked((int)g_windows_held.size());
    ui::Fx::set_windowsAskSerial(++serial);
}

void request_windows(const std::vector<std::string>& requests)
{
    if (too_many_windows(requests.size()))
        ask_windows(requests);
    else
        for (const std::string& r : requests)
            request_window(r);
}

// Another Filo was started: this one opens its windows.
void open_asked(const std::string& asked)
{
    // (Several, when it was started on several folders: requests_text().)
    dil::post([asked] {
        std::vector<std::string> requests;
        for (size_t at = 0;;) {
            const size_t end = asked.find(kNextMark, at);
            requests.push_back(asked.substr(at, end == std::string::npos ? end : end - at));
            if (end == std::string::npos)
                break;
            at = end + 1;
        }
        request_windows(requests);
    });
}

// The folder Filo was started in (leave_start_folder()): what a relative path
// on the command line is taken from.
fx::PathStr g_start_dir;

// What stands between a folder and each file to select in it, where one text
// carries them all (window_requests() to take_names()): '|', which is in no
// Windows name. Where a name may hold it ("/data/a|b" opened "/data/a" and looked
// for "b"), the unit separator instead, which no name anyone types has.
const fx::Char kPickMark = fx::kDrivePaths ? FX_T('|') : FX_T('\x1f');

// Before a folder, how its window opens ('?' is in no path): minimised, or
// made the active one once the others are up (window_requests() to new_pane()).
const fx::Char kMinimizedMark[] = FX_T("?minimized:");
const fx::Char kFrontMark[]     = FX_T("?in-front:");

// Whether `asked` starts with `mark`, which is then taken off it.
bool take_mark(fx::PathStr& asked, const fx::Char* mark)
{
    const size_t n = fx::tlen(mark);
    if (asked.compare(0, n, mark) != 0)
        return false;
    asked.erase(0, n);
    return true;
}

// The windows that show `paths`: one a folder, in the order they are named,
// each "folder" or "folder|name|name" -- a file is its folder with it selected,
// and the files of one folder are selected together. What is not there is left out.
// "--min" has the path after it open minimised, "--all-min" every one; a folder
// named both with and without "--min" opens as usual.
std::vector<fx::PathStr> window_requests(const std::vector<std::string>& paths)
{
    struct Want
    {
        fx::PathStr folder;
        fx::PathStr names;   // "|name|name"
        bool        minimized = true;   // every path that asks for it says so
    };
    std::vector<Want> wants;
    const bool        all_min  = std::find(paths.begin(), paths.end(), "--all-min") != paths.end();
    bool              next_min = false;
    const auto        want = [&](const fx::PathStr& folder) -> Want& {
        for (Want& w : wants)
            if (os::same_text(w.folder.c_str(), (int)w.folder.size(), folder.c_str(), (int)folder.size()))
                return w;
        wants.push_back({ folder, fx::PathStr() });
        return wants.back();
    };
    for (const std::string& a : paths) {
        if (a == "--min")
            next_min = true;
        if (a.empty() || a.compare(0, 2, "--") == 0)
            continue;
        const bool min = std::exchange(next_min, false) || all_min;
        // (A relative one -- "filo .", "filo sub" -- from where Filo was started.)
        fx::PathStr p = clean_path(widen(a), g_start_dir, false);
        if (shellfolder::is_shell(p) || is_server(p)) {
            want(p).minimized &= min;   // a place the shell shows: "::{20D04FE0-...}", "shell:..."; a server's shares
            continue;
        }
        const uint32_t attrs = os::attrs(long_path(p));
        if (attrs == os::kAttrNone)
            continue;
        const bool dir = (attrs & os::kAttrDir) != 0;
        Want&      w   = want(dir ? p : parent_of(p));
        w.minimized &= min;
        if (!dir)
            w.names += kPickMark + leaf_name(p);
    }
    // Some minimised and some not: a window shown minimised takes the activation
    // too, so the last of the others is made the active one after them.
    size_t front = wants.size();
    bool   any   = false;
    for (size_t i = 0; i < wants.size(); ++i)
        if (wants[i].minimized)
            any = true;
        else
            front = i;
    std::vector<fx::PathStr> out;
    for (size_t i = 0; i < wants.size(); ++i) {
        const Want& w = wants[i];
        out.push_back((w.minimized ? kMinimizedMark : any && i == front ? kFrontMark : FX_T("")) + w.folder + w.names);
    }
    return out;
}

// The windows asked for on the command line; empty for none.
std::vector<fx::PathStr> argument_requests() { return window_requests(dil::platform::arguments()); }

// ...as the one text handed to the Filo that runs (open_asked() reads it).
std::string requests_text()
{
    std::string out;
    for (const fx::PathStr& r : argument_requests()) {
        if (!out.empty())
            out += kNextMark;
        out += narrow(r);
    }
    return out;
}

// "folder|name|name" taken apart: the folder is left in `asked`.
std::vector<fx::PathStr> take_names(fx::PathStr& asked)
{
    std::vector<fx::PathStr> names;
    size_t                   bar = asked.find(kPickMark);
    const size_t             end = bar;
    while (bar != fx::PathStr::npos) {
        const size_t next = asked.find(kPickMark, bar + 1);
        names.push_back(asked.substr(bar + 1, next == fx::PathStr::npos ? next : next - bar - 1));
        bar = next;
    }
    if (end != fx::PathStr::npos)
        asked.erase(end);
    return names;
}

// `names` selected in the folder `p` was just sent to, once it is read.
void want_names(Pane& p, const std::vector<fx::PathStr>& names)
{
    if (names.size() == 1) {
        p.want_name   = names[0];
        p.want_path   = join(p.path, names[0].data(), (int)names[0].size());
        p.want_rename = false;
        p.want_at     = false;
        p.want_timed  = true;
        p.want_due    = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    } else if (!names.empty()) {
        // Those the folder shows when its read ends: they were there already,
        // so one that is hidden is not waited for (due at once).
        p.want_many     = names;
        p.want_many_due = std::chrono::steady_clock::time_point();
    }
}

// Filo ends. It stops being the Filo a new one hands its window to at once,
// so a Filo started meanwhile opens its own. Jobs still running are told to
// stop (the window asked first, when there were any).
bool g_quit_done = false;   // quit() ran: the threads are ended and Filo is no longer the instance

void quit()
{
    g_quit_done = true;
    marks::flush();   // (a mark made in the last moment, by a Filo kept for its jobs too)
    for (auto& it : g_storage_walks)
        it.second->store(true);   // a storage's size walk stops at its next folder
    jobs::shutdown();
    devclip::shutdown();   // its streams cannot outlive Filo: off the clipboard
    mtp::shutdown();
    remove_folder_tree(device_temp_root());   // the device files copied to be opened (one still open stays: the next start)
    sys::stop_listening();
    dil::app_window::quit();
}

} // namespace

void ended()
{
    if (g_quit_done)
        return;
    g_quit_done = true;
    marks::flush();
    for (auto& it : g_storage_walks)
        it.second->store(true);
    jobs::shutdown();
    devclip::shutdown();
    mtp::shutdown();
    sys::stop_listening();
}

// As the list writes sizes, with a unit always: the list's bytes format is a
// bare "12,345,678" under its Size heading, which in a sentence said nothing.
std::string size_shown(int64_t bytes)
{
    std::string s = format_size(bytes);
    if (g_size_format == 2)
        s += bytes == 1 ? " byte" : " bytes";
    return s;
}

std::string bytes_grouped(int64_t bytes) { return grouped(bytes); }

// ---- the model -----------------------------------------------------------------

// `name` as styled text, the letters the filter matched in bold.
// `len` letters are shown; `matched` were matched (more, with extensions
// hidden and a pattern: "*.mp3" goes over the whole name, and was looked for
// in the shown part only -- the row matched and nothing of it was bold).
std::string marked(const fx::Char* name, int len, int matched, const fx::PathStr& needle, bool partial, bool rank)
{
    std::vector<int> hits;
    // Best match first: the letters of the best way it matches (what ranked it).
    if (rank)
        match_score(name, matched, needle.data(), (int)needle.size(), partial, &hits);
    else
        match(name, matched, needle.data(), (int)needle.size(), partial, nullptr, &hits);
    std::string out;
    size_t      h    = 0;
    bool        bold = false;
    for (int i = 0; i < len; ++i) {
        // A pair of surrogates (an emoji) is one letter: bold when either half
        // matched, and both halves' hits passed over -- the low half's was
        // never stepped past, and nothing after the emoji was bold.
        const int n = (name[i] >= 0xD800 && name[i] <= 0xDBFF && i + 1 < len) ? 2 : 1;
        while (h < hits.size() && hits[h] < i)
            ++h;
        const bool hit = h < hits.size() && hits[h] < i + n;
        if (hit != bold) {
            out += hit ? "<b>" : "</b>";
            bold = hit;
        }
        if (name[i] == FX_T('&'))
            out += "&amp;";
        else if (name[i] == FX_T('<'))
            out += "&lt;";
        else if (name[i] == FX_T('>'))
            out += "&gt;";
        else {
            // A pair of surrogates goes over whole.
            out += narrow(name + i, n);
            i += n - 1;
        }
    }
    if (bold)
        out += "</b>";
    return out;
}

// Whether the folder shown has more files with no extension than the setting
// lets be looked into for a program's icon ("list.linuxIconsMost", src/appicons.h):
// then each of them keeps its kind's picture and none is opened. Counted once
// for a listing as it is, and only as far as one too many (the frame thread's:
// kept in the listing; what a search of the subfolders
// found is of many folders, and left to the pictures' worker, which asks each).
bool many_bare(const Listing& l)
{
    if (!l.under.empty())
        return false;
    const int most = appicons::most_bare();
    if (l.bare < 0 || l.bare_of != l.entries.size() || l.bare_most != most) {
        int bare = 0;
        // (A share's folder counts as one with too many: none of its files
        // with a bare name is opened for a picture -- src/appicons.cpp.)
        if (os::on_share(l.dir))
            bare = most + 1;
        else
            for (const Entry& e : l.entries)
                if (e.ext >= e.len && !Listing::is_dir(e) && ++bare > most)
                    break;
        l.bare      = bare;
        l.bare_of   = l.entries.size();
        l.bare_most = most;
    }
    return l.bare > most;
}

int RowModel::count() const { return pane ? (int)pane->order.size() : 0; }

const ui::FileRow& RowModel::row(int i) const
{
    Slot& s = slots_[(unsigned)i % kSlots];
    if (s.row == i && s.stamp == stamp_)
        return s.value;
    s.row   = i;
    s.stamp = stamp_;
    const Listing& l   = shown(*pane);
    const Entry&   e   = l.entries[pane->order[(size_t)i]];
    const bool     dir = Listing::is_dir(e);
    ui::FileRow&   r   = s.value;
    const int name_len = !dir && e.ext > 0 && !g_show_ext ? e.ext : e.len;
    r.name     = narrow(l.name(e), name_len);
    const uint32_t at = pane->order[(size_t)i];
    // A walk's find shows its folder; a Recycle Bin entry where it was deleted from.
    r.where    = !l.in.empty()           ? narrow(l.under[l.in[at]])
               : at < l.origins.size() ? narrow(l.origins[at])
                                         : std::string();
    r.rich     = pane->filter.empty() ? std::string()
               : marked(l.name(e), name_len, shown_len(e, match_noext(pane->filter)), pane->filter, pane->partial, pane->rank);
    // (A hash look-up of the name, only where the folder has marks; none at all
    // in a folder without: marks::has asks its cache first.)
    r.marked = pane->st.canMark && marks::has(l, at);
    std::string* const cells[kColSlots] = { &r.c1, &r.c2, &r.c3, &r.c4, &r.c5, &r.c6, &r.c7, &r.c8 };
    for (size_t k = 0; k < kColSlots; ++k) {
        std::string& cell = *cells[k];
        cell.clear();
        switch (k < pane->cols.size() ? pane->cols[k].first : 0) {
        case 1: cell = format_time(e.mtime); break;
        case 2:
            // In a place the shell names the kind ("Local Disk", not "File folder").
            cell = at < l.kinds.size() && !l.kinds[at].empty() ? narrow(l.kinds[at])
                                                               : type_name(l.name(e) + l.kind_at(e), e.len - l.kind_at(e), dir);
            break;
        case 3:
            if (!dir)
                cell = format_size(e.size);
            else if (e.flags & kSized)   // "≥": some folder under it could not be read
                cell = (e.flags & kPartial ? "\xE2\x89\xA5 " : "") + format_size(e.size);
            else if (e.flags & kSizing)
                cell = "\xE2\x80\xA6";   // being added up
            break;
        case 4: cell = format_time(e.ctime); break;
        case 5: cell = !dir && e.ext + 1 < e.len ? narrow(l.name(e) + e.ext + 1, e.len - e.ext - 1) : std::string(); break;
        case 6:
            if (e.attrs & os::kAttrReadOnly) cell += 'R';
            if (e.attrs & os::kAttrHidden) cell += 'H';
            if (e.attrs & os::kAttrSystem) cell += 'S';
            if (e.attrs & os::kAttrArchive) cell += 'A';
            if (e.attrs & os::kAttrLink) cell += 'L';
            if (e.attrs & os::kAttrCompressed) cell += 'C';
            if (e.attrs & os::kAttrEncrypted) cell += 'E';
            break;
        case 7:
        case 8:
        case 9:
        case 10:
            // The hash; "..." being worked out; "-" none (too large, unreadable,
            // or a kind of drive not hashed). Only once hash_view() has taken
            // this algorithm: until then the hashes are another's.
            if (dir || pane->hash_algo_shown != hashes::algo_of(pane->cols[k].first))
                break;
            if (at < l.hashes.size() && l.hashes[at].size() > 1)
                cell = hashes::hex(l.hashes[at]);
            else if (pane->hash_blocked || (at < l.hashes.size() && !l.hashes[at].empty()))
                cell = "\xE2\x80\x94";   // an em dash
            else if (pane->hash_queued.count(at))
                cell = "\xE2\x80\xA6";   // being worked out
            break;
        case 11:
            if (r.marked)
                cell = "\xE2\x97\x8F";   // a black circle
            break;
        default: break;
        }
    }
    r.dir      = dir;
    // (The Icons view draws only r.thumb: an item's own icon asked for there
    // was a picture key never shown, one more for icons.cpp's trim to churn.)
    if (g_plain_icons || pane->view == 2)
        r.icon.clear();
    // (A device's folder has paths too, but its items are pictured by their kind.)
    else if (pane->order[(size_t)i] < l.paths.size())
        r.icon = icons::for_item(l.paths[pane->order[(size_t)i]]);
    else if (!dir && g_own_icons && !(e.ext >= e.len && many_bare(l)) && icons::own_icon(l.name(e) + e.ext, e.len - e.ext))
        r.icon = icons::for_item(entry_path(*pane, l, pane->order[(size_t)i]), (uint64_t)e.mtime);
    // A folder with its own look (a desktop.ini: Downloads, Music, a folder
    // given an icon) is read-only or system -- what Windows marks them with.
    // Only those are asked of one by one; every other folder is the one picture.
    else if (dir && g_own_icons && icons::own_folder_icon(e.attrs))
        r.icon = icons::for_item(entry_path(*pane, l, pane->order[(size_t)i]), (uint64_t)e.mtime);
    else
        r.icon = icons::for_type(l.name(e) + l.kind_at(e), e.len - l.kind_at(e), dir);
    // Dimmed: hidden or system -- or cut, waiting to be pasted.
    r.hidden   = (e.attrs & (os::kAttrHidden | os::kAttrSystem)) != 0 ||
                 (!g_cut.empty() && cut_has(entry_path(*pane, l, pane->order[(size_t)i])));
    r.picked   = pane->view != 0 && (size_t)i < pane->picked.size() && pane->picked[(size_t)i] != 0;
    // With its date and size: written over, it is another picture.
    r.thumb    = pane->view == 2 ? icons::for_thumb(entry_path(*pane, l, pane->order[(size_t)i]), pane->thumbs_ok,
                                                    (uint64_t)e.mtime ^ ((uint64_t)(dir ? 0 : e.size) << 1))
                                 : std::string();
    return r;
}

// ---- what the windows ask ------------------------------------------------------

bool start()
{
    tmark("start: entered");
    g_start_dir = sys::leave_start_folder();   // (before requests_text(), which reads what it kept)
    listing_init();
    set_type_names(&type_name_wide);
    hashes::on_done(&hash_done);
    hashes::on_kept(&hashes_kept);
    g_no_state.dropRow  = -1;
    g_no_state.dropTree = -1;
    // --instance=<name>: a Filo of its own beside the one in use.
    for (const std::string& a : dil::platform::arguments())
        if (a.compare(0, 11, "--instance=") == 0 && a.size() > 11) {
            sys::name_instance(widen(a.substr(11)));
            g_named_instance = true;
        }
    // Another Filo is up (or coming up): it opens the window, and this one ends.
    if (!sys::be_the_instance(&requests_text))
        return false;
    // What the system says from here on: a second Filo's path, the clipboard,
    // volumes and devices coming and going, the bin, a drive asked to go.
    {
        sys::Events e;
        e.open      = &open_asked;
        e.clipboard = &clipboard_changed;
        e.devices   = &volumes_changed;
        e.bin       = &bin_changed;
        e.rewatch   = &rewatch_windows;
        sys::listen(e);
    }
    // A device's item set aside by a copy over it that broke off (unplugged,
    // Filo killed): put back when its folder is next listed, and said in the
    // windows on that folder (else the one in front).
    mtp::keep_asides(cfg::folder() + FX_SEP FX_T("device-asides.txt"), [](unsigned long pid) { return jobs::filo_alive(pid); },
                     [](const fx::PathStr& folder, const fx::PathStr& text) {
                         dil::post([folder, text] {
                             bool told = false;
                             for (auto& it : g_panes) {
                                 const Pane& p = *it.second;
                                 if (!p.closed && p.path.size() == folder.size() &&
                                     os::same_text(p.path.c_str(), (int)p.path.size(), folder.c_str(), (int)folder.size())) {
                                     note(p.id, narrow(text), 10000);
                                     told = true;
                                 }
                             }
                             if (!told)
                                 note(-1, narrow(text), 10000);
                         });
                     });
    // Filo's own MTP engine: the devices it finds, and what changes on them.
    look_for_devices();
    // A phone's items on the clipboard, pasted by another program: copied
    // first into a folder of their own under the temp folder (a job: the
    // progress window, cancel), then handed over as ordinary files. Runs on
    // a thread of devclip's, which waits for the job (the clipboard's thread
    // meanwhile still serves the windows: see devclip render_waiting()).
    devclip::set_renderer([](const std::vector<fx::PathStr>& paths, fx::PathStr& folder) {
        static std::atomic<int> s_n{ 0 };
        folder = device_temp_root() + FX_SEP FX_T("clip-") + fx::to_text(++s_n);
        os::make_dir(long_path(device_temp_root()));
        if (!os::make_dir(long_path(folder)))
            return false;
        struct Wait
        {
            std::mutex              m;
            std::condition_variable cv;
            bool                    done = false, ok = false;
        };
        auto w = std::make_shared<Wait>();
        dil::post([paths, folder, w] {
            jobs::Request r;
            r.kind    = jobs::Kind::Copy;
            r.pane    = g_front;
            r.journal = false;
            for (const fx::PathStr& p : paths) {
                jobs::Item it;
                it.src      = p;
                it.dest_dir = folder;
                r.items.push_back(it);
            }
            r.done = [w, folder](bool ok) {
                // Whole: kept while the clipboard holds it. Not (cancelled,
                // failed): what came of it goes now -- the next paste copies anew.
                if (ok)
                    keep_clip_copy(folder);
                else
                    work::run("bridge: start", [folder] { remove_folder_tree(folder); });
                std::lock_guard<std::mutex> g(w->m);
                w->done = true;
                w->ok   = ok;
                w->cv.notify_all();
            };
            jobs::submit(std::move(r));
        });
        std::unique_lock<std::mutex> lock(w->m);
        w->cv.wait(lock, [&] { return w->done; });
        return w->ok;
    });
    // ...and media in a reader that stays, and the Recycle Bin's changes.
    sys::listen_broadcasts();
    // No job running any more: the drives are as full as they are now. (Read
    // when the list became empty: a failed job's row, listed until dismissed,
    // kept every later job's change of free space from showing.)
    jobs::on_settled([] { refresh_drives(); });
    // No job left in the list: a Filo kept only for its jobs (the last window
    // closed with "finish in the background") ends.
    jobs::on_idle([] {
        if (g_background && open_windows() == 0 && g_windows_held.empty())
            quit();
    });

    // A place's name, asked of the shell on a worker (shellfolder::name_soon),
    // has arrived: the trees' rows that show it are made again.
    shellfolder::on_names([] {
        tree::pins_changed();
        tree::recent_changed();
        // ...and the windows that show a place: its name in the path and the title.
        for (auto& it : g_panes)
            if (!it.second->closed && shellfolder::is_shell(it.second->path))
                say_place(*it.second);
    });

    icons::start();
    dnd::install();   // before the first window: its drop target is Filo's own
    cfg::load();
    // The marks (src/marks.h), read on a worker of their own: nothing here
    // waits for them; a folder's read waits a moment at most.
    marks::load_async(&marks_loaded);
    jobs::clean_leftovers();   // what an "Extract here" left when Filo was killed
    clean_device_temps();      // ...and the device files a killed Filo copied to open
    session::load();
    keys::load();       // before the commands: theirs are checked against Filo's own
    commands::load();
    menus::migrate();   // (before the windows read the menus' order)
    push_caps();
    sys::follow_wheel();   // (before the settings: wheel.speed's "follow the system")
    push_settings();
    sessions::load();   // (after push_settings(): its times are written as the settings say)
    session::on_changed(&jump_list_follow);
    jump_list_follow();
    cfg::on_change(&settings_changed);
    // Again now the settings are read: where the engine starts only with the
    // Devices section on (off Windows), the call above came before the setting
    // was known and began nothing -- no phone was ever looked for at a start.
    look_for_devices();

    // Whether there are files to paste, kept up to date by the system.
    sys::listen_clipboard();
    ui::Fx::set_canPaste(ops::clip_has_files());

    // Every window is a Window of its own: the app's window is never shown.
    dil::app_window::set_start_hidden(true);
    refresh_drives();
    // This version's one asking for the permissions, once the first window is up.
    dil::after(1200, [] { perms::started(); });
    tmark("start: done");
    return true;
}

std::string start_path() { return narrow(default_folder()); }

void request_window(const std::string& path) { ui::Fx::openRequested(path.empty() ? narrow(default_folder()) : path); }

void open_paths(const std::vector<std::string>& paths, int into)
{
    std::vector<fx::PathStr> requests = window_requests(paths);
    if (too_many_windows(requests.size())) {
        std::vector<std::string> held;
        for (const fx::PathStr& r : requests)
            held.push_back(narrow(r));
        ask_windows(held);
        return;
    }
    for (fx::PathStr& r : requests) {
        Pane* p = find(into);
        into    = -1;   // (the first alone)
        if (!p || p->closed) {
            request_window(narrow(r));
            continue;
        }
        const std::vector<fx::PathStr> names = take_names(r);
        navigate(*p, fx::kDrivePaths ? r : real_case(r), true);
        want_names(*p, names);
    }
}

void answer_windows(bool open)
{
    std::vector<std::string> held;
    held.swap(g_windows_held);
    if (held.empty())
        return;
    if (open)
        for (const std::string& r : held)
            request_window(r);
    ui::Fx::set_windowsAsked(0);
    // Cancelled, and Filo was started for them alone: it ends, the last
    // session's windows kept as they were (unless jobs still run).
    if (open_windows() == 0 && !(g_background && jobs::any()))
        quit();
}

void request_window_from(int pane, const std::string& path)
{
    Pane* p = find(pane);
    if (!p) {
        request_window(path);
        return;
    }
    g_front = pane;
    // The window's own folder: by its path, not by what the window shows of it
    // -- in a place that is its name ("This PC"), which is no path at all.
    request_window(path == p->st.path ? narrow(p->path) : path);
}

// ---- where the windows are -------------------------------------------------------

int  place_x(int pane) { Pane* p = find(pane); return p ? p->geo.x : 0; }
int  place_y(int pane) { Pane* p = find(pane); return p ? p->geo.y : 0; }
int  place_width(int pane) { Pane* p = find(pane); return p ? p->geo.w : 1100; }
int  place_height(int pane) { Pane* p = find(pane); return p ? p->geo.h : 720; }
bool placed(int pane) { Pane* p = find(pane); return p && p->geo.placed; }
bool place_maximized(int pane) { Pane* p = find(pane); return p && p->geo.maximized; }
bool place_tree(int pane) { Pane* p = find(pane); return !p || p->geo.tree; }

void moved(int pane, int x, int y, int width, int height, int visibility, bool tree)
{
    Pane* p = find(pane);
    if (!p || width <= 0 || height <= 0)
        return;
    g_front = pane;
    // Minimised, nothing of it is on screen: its folders' sizes wait (size_dirty_soon).
    const bool minimized = visibility == 3;
    if (p->minimized != minimized) {
        p->minimized = minimized;
        if (!minimized)
            size_dirty_soon(*p);
    }
    // Maximised or minimised, the place it goes back to is the one to keep.
    if (visibility == 4)
        p->geo.maximized = true;
    else if (visibility == 2) {
        const bool wider = p->geo.w != width;
        p->geo.x         = x;
        p->geo.y         = y;
        p->geo.w         = width;
        // The columns of a folder with none of its own are fitted to the
        // window (default_cols()): again when its width changes. They were
        // fitted only as a folder was gone to, so a window made narrower kept
        // the widths of the wide one -- the name squeezed -- until the next
        // folder, where they jumped.
        std::vector<int> own;
        if (wider && !p->closed && !p->cols.empty() && cfg::b("view.perFolder") && !session::columns_of(p->path, own)) {
            std::vector<std::pair<int, int>> fitted = default_cols(p);
            if (fitted != p->cols) {
                p->cols = std::move(fitted);
                say_cols(*p);
            }
        }
        p->geo.h         = height;
        p->geo.placed    = true;
        p->geo.maximized = false;
    }
    p->geo.tree = tree;
    session::update(p->slot, p->geo);
    sessions::windows_changed();
}

// The widths a window opens with: remembered for its number, else the defaults.
int place_tree_width(int pane)
{
    Pane* p = find(pane);
    return p && p->geo.tree_w >= 120 ? p->geo.tree_w : 230;
}

int place_column(int pane, int column)
{
    if (column < 1 || column > 3)
        return 0;
    Pane* p = find(pane);
    // The defaults grow with the text (default_width()).
    return p && p->geo.col[column - 1] >= 48 ? p->geo.col[column - 1] : default_width(column);
}

void layout_changed(int pane, int tree_width, int modified, int type, int size)
{
    Pane* p = find(pane);
    if (!p || p->closed)
        return;
    // 0: the tree is hidden, and its width as it was is the one to keep.
    if (tree_width >= 120)
        p->geo.tree_w = tree_width;
    p->geo.col[0] = modified;
    p->geo.col[1] = type;
    p->geo.col[2] = size;
    session::update(p->slot, p->geo);
}

// The pins changed: the trees' Pinned sections, and each window's pin button.
void pins_said()
{
    tree::pins_changed();
    for (auto& it : g_panes)
        it.second->st.pinned = session::is_pinned(it.second->path);
}

void toggle_pin(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    session::toggle_pin(p->path);
    pins_said();
}

int open_windows()
{
    int n = 0;
    for (const auto& it : g_panes)
        if (!it.second->closed)
            ++n;
    return n;
}

// "The windows closed last", opened by their folders alone: how many more of
// them are made before the one that was used last (-1: none is waited for).
int g_start_front = -1;

std::vector<std::string> session_windows()
{
    std::vector<std::string> out;
    // When Filo starts: the windows closed last (given no folder), or the
    // loaded session's -- given folders, only with auto-save on, theirs then
    // more windows (main.dil opens start_path() when this is empty).
    const std::vector<fx::PathStr> args = argument_requests();
    const int                      how  = sessions::start_choice();
    if (how == 1 && args.empty()) {
        for (const fx::PathStr& f : session::last_windows())
            out.push_back(narrow(f));
        // (The one used last comes forward once they are up: new_pane().)
        g_start_front = session::last_front();
    }
    if (how == 2 && (args.empty() || cfg::b("sessions.autoSave")))
        out = sessions::start_windows();
    std::vector<std::string> asked;
    for (const fx::PathStr& a : args)
        asked.push_back(narrow(a));
    if (too_many_windows(asked.size()))
        ask_windows(asked);
    else
        out.insert(out.end(), asked.begin(), asked.end());
    return out;
}

std::vector<OpenPlace> open_places()
{
    std::vector<const Pane*> open;
    for (const auto& it : g_panes)
        if (!it.second->closed)
            open.push_back(it.second.get());
    std::sort(open.begin(), open.end(), [](const Pane* a, const Pane* b) { return a->slot < b->slot; });
    std::vector<OpenPlace> out;
    for (const Pane* p : open) {
        OpenPlace o;
        o.path      = p->path;
        o.geo       = p->geo;
        o.slot      = p->slot;
        o.minimized = p->minimized;
        out.push_back(std::move(o));
    }
    return out;
}

void* pane_hwnd(int pane);

int front_slot(bool closing)
{
    // Each window's own, then which of them the desktop has on top: the
    // one used last (activating a window puts it on top).
    std::vector<void*>       mine;
    std::vector<const Pane*> whose;
    for (const auto& it : g_panes)
        if (closing || !it.second->closed)
            if (void* const h = pane_hwnd(it.first)) {
                mine.push_back(h);
                whose.push_back(it.second.get());
            }
    const int at = sys::last_used(mine);
    return at >= 0 ? whose[(size_t)at]->slot : -1;
}

// The windows a saved session asked for, until new_pane() makes each: by a
// number, which the path asked for carries ("?session-window:3" -- '?' is in
// no path). The host makes the window from Fx.openRequested(path) alone.
struct Placed
{
    fx::PathStr path;
    session::Geo geo;
    bool         minimized = false;
    bool         front     = false;
};
std::unordered_map<int, Placed> g_placed;
int                             g_placed_next = 0;
const fx::Char                  kPlaced[]     = FX_T("?session-window:");

std::string placed_request(const fx::PathStr& path, const session::Geo& g, bool minimized, bool front)
{
    const int id = ++g_placed_next;
    g_placed[id] = { path, g, minimized, front };
    return narrow(kPlaced + fx::to_text(id));
}

void request_placed(const fx::PathStr& path, const session::Geo& g, bool minimized, bool front)
{
    ui::Fx::openRequested(placed_request(path, g, minimized, front));
}

bool place_minimized(int pane) { Pane* p = find(pane); return p && p->start_minimized; }

std::vector<int> open_panes()
{
    std::vector<int> out;
    for (const auto& it : g_panes)
        if (!it.second->closed)
            out.push_back(it.first);
    return out;
}

void close_window(int pane) { ui::Fx::closeRequested(pane); }

std::string time_text(int64_t ticks) { return format_time(ticks); }

int new_pane(const std::string& path)
{
    // A window again: Filo is no longer there only for its jobs.
    g_background = false;
    ui::Ops::set_background(false);
    auto p       = std::make_unique<Pane>();
    p->id        = g_next_pane++;
    p->listing   = std::make_shared<Listing>();
    p->model.pane = p.get();
    Pane& ref    = *p;
    g_panes.emplace(ref.id, std::move(p));
    ref.show_hold          = dil::windows::hold_first_show(kFirstShowHoldMs);
    ref.view               = cfg::i("view.mode");
    ref.thumb              = cfg::i("view.size");
    ref.sort.key           = (SortKey)cfg::i("list.sort");
    ref.sort.descending    = cfg::b("list.sortDescending");
    ref.sort.folders_first = cfg::b("list.foldersFirst");
    ref.partial            = cfg::b("search.partial");
    ref.deep               = cfg::b("search.deep");
    ref.rank               = cfg::b("search.rank");
    say_sort(ref);
    ref.st.partial  = ref.partial;
    ref.st.deep     = ref.deep;
    ref.st.rank     = ref.rank;
    ref.st.dropRow  = -1;
    ref.st.dropTree = -1;
    // A saved session's window: its folder and its place, as saved.
    fx::PathStr  asked  = widen(path);
    bool         given = false;
    bool         given_front = false;
    fx::PathStr  given_path;
    session::Geo given_geo;
    const size_t pre = fx::tlen(kPlaced);
    if (asked.compare(0, pre, kPlaced) == 0) {
        const auto it = g_placed.find(fx::ttoi(asked.c_str() + pre));
        if (it != g_placed.end()) {
            given               = true;
            given_path          = it->second.path;
            given_geo           = it->second.geo;
            given_front         = it->second.front;
            ref.start_minimized = it->second.minimized;
            g_placed.erase(it);
        }
        asked.clear();
    } else if (g_start_front >= 0 && !asked.empty() && g_start_front-- == 0)
        given_front = true;
    // ...or a folder named on the command line, with "--min" or beside one.
    if (take_mark(asked, kMinimizedMark))
        ref.start_minimized = true;
    else if (take_mark(asked, kFrontMark))
        given_front = true;
    // The session's window used last: the active one once its windows are up
    // (each new window takes the activation as it is shown; this comes after).
    if (given_front) {
        const int id = ref.id;
        dil::after(kFirstShowHoldMs + 400, [id] { ui::Fx::activateRequested(id); });
    }
    // Its place: by the settings, from the window in front.
    Pane* front = find(g_front);
    ref.slot    = session::take_slot();
    if (given) {
        // (A session keeps no tree: shown as the window in front has it, or as the settings say.)
        const bool tree = front ? front->geo.tree : cfg::b("tree.show");
        ref.geo         = given_geo;
        ref.geo.tree    = tree;
    } else
        ref.geo = session::place(ref.slot, front ? &front->geo : nullptr);
    if (ref.geo.w <= 0) {
        ref.geo.w = cfg::i("win.width");
        ref.geo.h = cfg::i("win.height");
    }
    if (!front && !given)
        ref.geo.tree = ref.geo.placed ? ref.geo.tree : cfg::b("tree.show");
    g_front = ref.id;
    tree::create(ref.id);
    // The tree's folders as this window place left them.
    if (cfg::b("tree.keepOpen"))
        tree::restore(ref.id, ref.geo.tree_open);
    // "folder|name|name" (window_requests(): files named on the command line):
    // the folder, with the files selected in it.
    const std::vector<fx::PathStr> names = take_names(asked);
    fx::PathStr start = given                ? clean_path(given_path, fx::PathStr(), false)
                       : asked == kBySlot     ? usable_start(session::slot_folder(ref.slot))
                                              : clean_path(asked, fx::PathStr(), false);
    if (start.empty())
        start = home_path();
    // A folder handed over (the command line, the system's "open"): in the
    // letters the disk has it in, as a typed one is. (Not on Windows, where the
    // shell hands a path over as it is spelled: kDrivePaths.)
    else if (!fx::kDrivePaths && !given && asked != kBySlot)
        start = real_case(start);
    navigate(ref, start, false);
    want_names(ref, names);
    return ref.id;
}

void close_pane(int pane)
{
    Pane* p = find(pane);
    if (!p || p->closed)
        return;
    // Closed, not destroyed: its window is still there for a frame or two and
    // reads its models (destroyed here, the window's next frame called a dead
    // model and Filo aborted -- every close of the last window).
    // destroy_pane() is the end of it.
    p->closed = true;
    journal::undo_answer(pane, false);   // its undo question, if one was open: a no (the undo list waits no longer)
    commands::drop_pending(pane);        // ...and a command's "many items" question
    if (p->cancel)
        p->cancel->store(true);
    stop_walk(*p);
    watch::stop(p->watcher);
    stop_sizes(*p);
    stop_hashes(*p);
    stop_hash_copy(*p);
    // The tree's opened folders go with the window's place (kept whether or not
    // "tree.keepOpen" is on, so switching it on brings back the last ones).
    p->geo.tree_open = tree::open_rows(pane);
    session::update(p->slot, p->geo);
    session::release(p->slot, p->geo, p->path, front_slot(true));
    // The windows still open (this one is closed already): counted once.
    const int open = open_windows();
    sessions::window_closed(p->slot, p->path, p->geo, p->minimized, open > 0);
    p->watch_retry.cancel();
    // Its jobs' taskbar bar goes to the window used last (a failed one's
    // would wait for a tick that no longer comes).
    jobs::refresh_bars();
    if (open > 0)
        return;
    // The last window closed. With jobs to finish in the background (the
    // window asked, keep_for_jobs()): Filo stays, with the progress window,
    // and is still the Filo a new one hands its window to; it ends when the
    // jobs' list is empty (jobs::on_idle, start()).
    sessions::end();
    session::end();
    cfg::flush();
    keys::flush();       // a key or a command changed in the last half second
    commands::flush();
    marks::flush();      // ...or a mark
    if (g_background && jobs::any()) {
        ui::Ops::set_background(true);
        jobs::show();
        return;
    }
    quit();
}

void destroy_pane(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    if (!p->closed)
        close_pane(pane);
    dil::windows::release_first_show(p->show_hold);
    g_panes.erase(pane);
    tree::destroy(pane);
    palette::forget(pane);
    bar::forget(pane);
    menus::forget(pane);
}

dil::Model<ui::FileRow>* rows(int pane)
{
    Pane* p = find(pane);
    return p ? static_cast<dil::Model<ui::FileRow>*>(&p->model) : &g_no_rows;
}

const ui::PaneState& state(int pane)
{
    Pane* p = find(pane);
    return p ? p->st : g_no_state;
}

fx::PathStr folder_path(int pane)
{
    Pane* p = find(pane);
    return p && !shellfolder::is_shell(p->path) ? p->path : fx::PathStr();
}

uint32_t hide_attributes() { return g_hide_mask; }

dil::Model<ui::DriveRow>* drives() { return &g_drives; }

// The path box opens again on what was typed (PaneState.badPath), and the note
// says it is not there.
void say_bad_path(Pane& p, const std::string& typed, const fx::PathStr& shown)
{
    p.st.badPath = typed;
    ++p.st.badSerial;
    note(p.id, "\"" + narrow(shown) + "\" does not exist", 6000);
}

// `rel` ("DCIM\Camera", "..", "..\Music", "\Download") from the device folder
// the window shows: "." and ".." as on a disk, a leading '\' from the
// storage's top, and on a device's own page (its storages) the first part a
// storage's name. ".." past the device's top goes where Up goes from there.
// The device is asked off the frame thread whether the folder is there; a
// file's path shows its folder, the file selected.
void go_device_relative(Pane& p, const fx::PathStr& rel, const std::string& typed)
{
    mtp::Where w;
    if (!mtp::split(p.path, w) || w.device.empty()) {
        say_bad_path(p, typed, rel);
        return;
    }
    std::vector<fx::PathStr> parts;
    {
        fx::PathStr part;
        for (size_t i = 0; i <= rel.size(); ++i) {
            if (i == rel.size() || rel[i] == fx::kSep || rel[i] == FX_T('/')) {
                parts.push_back(part);
                part.clear();
            } else
                part += rel[i];
        }
    }
    fx::PathStr beyond;    // ".." past the device's top: where Up goes from it
    for (size_t k = 0; k < parts.size(); ++k) {
        fx::PathStr part = parts[k];
        while (!part.empty() && part.back() == FX_T(' '))
            part.pop_back();
        if (k == 0 && part.empty() && parts.size() > 1) {   // "\x": from the storage's top
            w.parts.clear();
            continue;
        }
        if (part.empty() || part == FX_T("."))
            continue;
        if (!beyond.empty()) {   // a name after leaving the device: no such path
            say_bad_path(p, typed, rel);
            return;
        }
        if (part == FX_T("..")) {
            if (!w.parts.empty())
                w.parts.pop_back();
            else {
                const fx::PathStr here = mtp::path_of(w.device, w.storage);
                const fx::PathStr up   = mtp::up(here);
                if (!up.empty())
                    w.storage = 0;   // a storage's top: the device's storages
                else
                    beyond = up_of(here);
            }
            continue;
        }
        if (w.storage == 0) {
            // The device's own page: a storage, by its name.
            mtp::Device d;
            uint32_t    id = 0;
            if (mtp::device(w.device, d))
                for (const mtp::Storage& s : d.storages)
                    if (os::same_text(s.description.c_str(), -1, part.c_str(), -1))
                        id = s.id;
            if (!id) {
                say_bad_path(p, typed, rel);
                return;
            }
            w.storage = id;
            continue;
        }
        w.parts.push_back(part);
    }
    if (!beyond.empty()) {
        navigate(p, beyond, true);
        return;
    }
    const fx::PathStr dest = mtp::path_of(w.device, w.storage, w.parts);
    if (dest == p.path) {
        refresh(p.id);
        return;
    }
    if (w.parts.empty()) {   // a storage's top or the device: nothing to ask
        navigate(p, dest, true);
        return;
    }
    const int      pane = p.id;
    const uint32_t gen  = p.nav_gen;
    work::run("bridge: go_device_relative", [pane, gen, dest, rel, typed] {
        mtp::Info  info;
        const bool known = mtp::stat(dest, info);
        dil::post([pane, gen, dest, rel, typed, known, info] {
            Pane* q = find(pane);
            if (!q || q->closed || q->nav_gen != gen)
                return;
            if (!known) {
                say_bad_path(*q, typed, rel);
                return;
            }
            if (info.dir) {
                navigate(*q, dest, true);
                return;
            }
            const fx::PathStr folder = mtp::up(dest);
            const fx::PathStr name   = mtp::leaf(dest);
            if (folder.empty() || name.empty()) {
                say_bad_path(*q, typed, rel);
                return;
            }
            if (folder != q->path)
                navigate(*q, folder, true);
            q->want_name   = name;
            q->want_path   = dest;
            q->want_rename = false;
            q->want_at     = false;
            q->want_timed  = true;
            q->want_due    = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            try_focus(*q);
        });
    });
}

void go(int pane, const std::string& path)
{
    Pane* p = find(pane);
    if (!p)
        return;
    // A device's path typed in a disk folder: the device's folder, unless the
    // window's folder holds that name -- which the worker below asks.
    fx::PathStr device_alt;
    // A place's own name, as the path box shows it ("This PC", "Recycle Bin"):
    // that place. The window's own is read again.
    {
        fx::PathStr typed = widen(path);
        while (!typed.empty() && (typed.back() == FX_T(' ') || typed.back() == FX_T('"')))
            typed.pop_back();
        while (!typed.empty() && (typed[0] == FX_T(' ') || typed[0] == FX_T('"')))
            typed.erase(0, 1);
        auto same_text = [](const fx::PathStr& a, const fx::PathStr& b) {
            return !a.empty() && os::same_text(a.c_str(), (int)a.size(), b.c_str(), (int)b.size());
        };
        if (shellfolder::is_shell(p->path) && same_text(typed, widen(p->st.path))) {
            refresh(pane);
            return;
        }
        // (Their names asked of the shell now when not yet known: these three
        // are this computer's own and answer at once, unlike a phone or a share.)
        // (Both are called "This PC": the drive tiles first, while they are on.)
        for (const fx::Char* place : { shellfolder::kOverview, shellfolder::kThisPC, shellfolder::kRecycleBin, shellfolder::kNetwork })
            if ((place != shellfolder::kOverview || overview_on()) && same_text(typed, shellfolder::display_name(place))) {
                navigate(*p, place, true);
                return;
            }
        // A device's path as shown ("Pixel 8\DCIM"): that device's folder.
        // Not when it is a drive path or a relative path of the window's own disk folder.
        const bool absolute = fx::kDrivePaths ? typed.size() >= 2 && (typed[1] == FX_T(':') || (typed[0] == fx::kSep && typed[1] == fx::kSep))
                                              : !typed.empty() && (typed[0] == fx::kSep || typed[0] == FX_T('~'));
        if (!absolute) {
            const fx::PathStr device = mtp::parse_display(typed);
            if (!device.empty() && !shellfolder::is_shell(p->path)) {
                // (Asked off the frame thread with the rest: the window's
                // folder may be on a share that answers after seconds.)
                device_alt = device;
            } else if (!device.empty()) {
                if (device == p->path)
                    refresh(pane);
                else
                    navigate(*p, device, true);
                return;
            }
            // A relative path in a place that is no disk folder: it went to
            // Filo's own current folder (clean_path has no disk folder to start
            // from), so ".." in a phone's folder left the phone for the parent
            // of wherever Filo was started. In a device's folder it goes from
            // there; anywhere else (This PC, the Recycle Bin, Network) it is
            // not a path.
            if (shellfolder::is_shell(p->path) && !typed.empty() && !shellfolder::is_shell(typed) &&
                typed.find(FX_T('%')) == fx::PathStr::npos) {
                if (mtp::is_mtp(p->path))
                    go_device_relative(*p, typed, path);
                else
                    say_bad_path(*p, path, typed);
                return;
            }
        }
    }
    const fx::PathStr to = clean_path(widen(path), p->path);
    if (to.empty() && !device_alt.empty()) {
        navigate(*p, device_alt, true);   // (no disk path to ask about)
        return;
    }
    if (to.empty())
        return;
    if (shellfolder::is_shell(to)) {
        navigate(*p, to, true);
        return;
    }
    // The disk is asked off the frame thread: a share that is not there
    // answers after seconds, and the path's own letters are looked up part by
    // part. The window goes there only when it has not gone elsewhere meanwhile.
    const uint32_t gen = p->nav_gen;
    work::run("bridge: go", [pane, gen, to, path, device_alt] {
        // A device's name typed that the folder does not hold: that device.
        if (!device_alt.empty() && os::attrs(long_path(to)) == os::kAttrNone) {
            dil::post([pane, gen, device_alt] {
                Pane* q = find(pane);
                if (!q || q->closed || q->nav_gen != gen)
                    return;
                if (device_alt == q->path)
                    refresh(pane);
                else
                    navigate(*q, device_alt, true);
            });
            return;
        }
        fx::PathStr dest  = to;
        // "\\server": no folder of its own -- asked for its shares instead
        // (it has none to give when the name is wrong or it is not there).
        const bool   server = is_server(dest);
        uint32_t     attrs  = os::kAttrDir;
        uint32_t     error  = 0;
        std::shared_ptr<Listing> shares;   // a server's: what the window's read then shows
        if (server) {
            shares = std::make_shared<Listing>();
            enumerate_shares(dest, *shares);
            error = shares->error;
        } else {
            attrs = os::attrs(long_path(dest));
            error = attrs == os::kAttrNone ? os::last_error() : 0;
        }
        // Not there at all (mistyped): the window stays where it is. Anything
        // else that keeps it from being read (no access, a drive not ready)
        // is gone to, and the list says why.
        const bool missing = error == os::err::not_found || error == os::err::path_not_found || error == os::err::bad_name ||
                             error == os::err::bad_net_path || error == os::err::bad_net_name || error == os::err::bad_drive ||
                             error == os::err::bad_path;
        fx::PathStr file;    // a file's path: its name, selected in its folder
        if (!missing && !server) {
            dest = real_case(dest);
            // A file's path shows its folder, the file selected.
            if (attrs != os::kAttrNone && !(attrs & os::kAttrDir)) {
                const size_t cut = dest.find_last_of(fx::kSep);
                if (cut != fx::PathStr::npos)
                    file = dest.substr(cut + 1);
                dest = parent_of(dest);
            }
        }
        dil::post([pane, gen, dest, missing, path, file, shares] {
            Pane* q = find(pane);
            if (!q || q->closed || q->nav_gen != gen)
                return;
            // The shares just asked for: the read takes them (they were asked twice).
            if (shares && !missing && shares->error == 0)
                q->pre_listed = shares;
            if (missing) {
                // The path box opens again on what was typed (PaneState.badPath).
                q->st.badPath = path;
                ++q->st.badSerial;
                note(pane, "\"" + narrow(dest) + "\" does not exist", 6000);
                return;
            }
            // The folder shown already (Ctrl+L, Enter): read again and compared,
            // as F5 -- it was gone to anew, its selection and scroll lost.
            const bool here = os::same_text(dest.c_str(), -1, q->path.c_str(), -1);
            if (here && file.empty()) {
                refresh(pane);
                return;
            }
            if (!here)
                navigate(*q, dest, true);
            if (!file.empty()) {
                q->want_name   = file;
                q->want_path   = join(dest, file.data(), (int)file.size());
                q->want_rename = false;
                q->want_at     = false;
                q->want_timed  = true;   // (a filter that hides it: not waited for long)
                q->want_due    = std::chrono::steady_clock::now() + std::chrono::seconds(60);
                try_focus(*q);
            }
        });
    });
}

std::vector<double> crumb_fit(const std::vector<std::string>& names, double text_size, double box_w, double scale)
{
    const size_t        n = names.size();
    std::vector<double> out(n, 1.0e6);
    if (n == 0 || box_w <= 0.0)
        return out;
    // Each name's width as the crumb draws it (the app's font at the text size,
    // in dp: as the list's own widths are measured), and what each crumb adds
    // round its name: the chip's 12, and the chevron before all but the first
    // (a Segoe icon about as wide as its size: max(9, size * 9 / 16)).
    dil::font::Face*    face = dil::font::default_face();
    // (Measured at the screen's own pixel size, as the Text lays it out, then in dp.)
    const double        k    = scale > 0.0 ? scale : 1.0;
    const float         px   = (float)(text_size * k);
    const double        chev = std::max(9.0, std::round(text_size * 9.0 / 16.0));
    // The widths measured, kept by name while the face and the size stay: a
    // window being resized asks at every width, for the same names. (Asked on
    // the frame thread only: a binding of browser.dil.)
    static std::unordered_map<std::string, double> s_widths;
    static dil::font::Face*                        s_face = nullptr;
    static float                                   s_px   = 0.0f;
    if (s_face != face || s_px != px || s_widths.size() > 512) {
        s_widths.clear();
        s_face = face;
        s_px   = px;
    }
    std::vector<double> text(n), fixed(n);
    for (size_t i = 0; i < n; ++i) {
        const std::string& s    = names[i];
        const auto         seen = s_widths.find(s);
        if (seen != s_widths.end())
            text[i] = seen->second;
        else {
            text[i] = (face ? dil::font::measure(face, px, s.data(), s.data() + s.size()).w : px * 0.6 * (double)s.size()) / k;
            s_widths.emplace(s, text[i]);
        }
        fixed[i] = 12.0 + (i > 0 ? chev : 0.0);
    }
    // A cut-short name keeps about 8 letters (4 text sizes), never more than it has.
    const double kSlack = 4.0;   // (the names measured here may be off by a dp or two)
    const size_t last   = n - 1;
    auto least = [&](size_t i) { return std::min(text[i], 4.0 * text_size); };
    // The crumbs from `from` on fitted in `room`. The last one -- the folder
    // shown -- comes first: it keeps its whole name, up to half the room (a
    // longer one gets what the others leave beyond that). The ones before it
    // share the rest: the widest are cut first, all to the same width `cap`.
    // Not `ok` when they cannot fit even with each of them at its least.
    struct Fit
    {
        bool   ok;
        double cap;      // the most a name before the last may take (1e6: whole)
        double last_w;   // the most the last may take (1e6: whole)
    };
    auto fit_for = [&](size_t from, double room) -> Fit {
        double all = 0.0, lowest = 0.0, widest = 0.0;
        for (size_t i = from; i < last; ++i) {
            all += fixed[i] + text[i];
            lowest += fixed[i] + least(i);
            widest = std::max(widest, text[i]);
        }
        if (all + fixed[last] + text[last] <= room)
            return { true, 1.0e6, 1.0e6 };
        // What the last is sure of. (Alone, its least: it takes all the room there is.)
        const double sure  = from == last ? least(last) : std::min(text[last], std::max(least(last), room / 2.0));
        const double other = room - fixed[last] - sure;   // the room of those before it
        if (lowest > other)
            return { false, 0.0, 0.0 };
        if (all <= other) {
            // They are whole: the last is cut to what they leave.
            const double left = room - all - fixed[last];
            return { true, 1.0e6, left >= text[last] ? 1.0e6 : left };
        }
        double lo = 0.0, hi = widest;
        for (int step = 0; step < 40; ++step) {   // the widest cap that fits
            const double mid = (lo + hi) / 2.0;
            double       w   = 0.0;
            for (size_t i = from; i < last; ++i)
                w += fixed[i] + std::min(text[i], std::max(mid, least(i)));
            (w <= other ? lo : hi) = mid;
        }
        return { true, lo, sure >= text[last] ? 1.0e6 : sure };
    };
    // All of them, from x 4 to 4 short of the end...
    // Room kept free at the end: a click there types the path (with every
    // crumb fitted to the edge, only the crumbs could be clicked).
    const double end  = std::max(24.0, 1.5 * text_size);
    Fit          fit  = fit_for(0, box_w - 4.0 - end - kSlack);
    size_t       from = 0;
    if (!fit.ok) {
        // ...or the first ones behind the « (2..32), the rest from 34: as few
        // behind it as lets the others fit, the last always shown.
        const double room = box_w - 34.0 - end - kSlack;
        for (from = 1; from < n; ++from)
            if ((fit = fit_for(from, room)).ok)
                break;
        if (from >= n) {
            // Not even the last alone at its least: it takes back the room
            // kept at the end (down to 12 dp) before it goes shorter than
            // that -- in a narrow window it was cut to "T...]". The only
            // crumb there is has no « before it and starts at 4 (it was
            // fitted from 34, and cut 30 dp shorter than the box asked).
            from               = last;
            const double start = n == 1 ? 4.0 : 34.0;
            const double tight = box_w - start - 12.0 - kSlack - fixed[last];
            for (size_t i = 0; i < last; ++i)
                out[i] = -1.0;
            out[last] = std::max(0.0, std::min(least(last), tight));
            return out;
        }
    }
    for (size_t i = 0; i < last; ++i)
        out[i] = i < from ? -1.0 : fit.cap >= 1.0e6 ? 1.0e6 : std::max(fit.cap, least(i));
    out[last] = fit.last_w;
    return out;
}

void go_crumb(int pane, int crumb)
{
    Pane* p = find(pane);
    if (!p)
        return;
    // Where the crumb shown goes (say_place), not the path cut again now. (A
    // copy: navigate makes the crumbs anew.)
    if (crumb < 0 || crumb >= (int)p->crumb_paths.size())
        return;
    const fx::PathStr to = p->crumb_paths[(size_t)crumb];
    if (to == p->path)
        refresh(pane);
    else
        navigate(*p, to, true);
}

// Gone back to a folder seen before (Up, Back, Forward), from `from`: shown
// scrolled as it was left, and when `from` is one of its entries (a folder in
// it, or a place it shows), that entry selected.
void came_back(Pane& p, const fx::PathStr& from)
{
    const auto it = p.scrolls.find(folded(p.path));
    if (it != p.scrolls.end()) {
        p.want_scroll    = it->second.y;
        it->second.used  = ++p.scroll_tick;
    }
    // nav.return 0: the item at the height it was (the pixel scroll only when
    // it is gone); 1: the scroll as it was.
    const bool by_item = cfg::i("nav.return") == 0 && it != p.scrolls.end() && it->second.item;
    if (by_item) {
        p.want_at     = true;
        p.want_offset = it->second.offset;
        p.want_next   = it->second.next;
        p.want_side   = it->second.side;
        p.want_name   = it->second.name;
        p.want_path.clear();
        p.want_rename = false;
    }
    // (A place's parent only as far as it is known: never asked of the shell here.)
    fx::PathStr from_up;
    if (!shellfolder::is_shell(from) || mtp::is_mtp(from))
        from_up = up_of(from);
    else if (from != shellfolder::kThisPC && shellfolder::parent_known(from, from_up) && from_up.empty())
        from_up = shellfolder::kThisPC;
    if (from_up != p.path)
        return;
    // Never seen scrolled (Filo started inside it): the entry come from is
    // put in the middle of the list instead (-2, kCentre).
    if (it == p.scrolls.end())
        p.want_scroll = -2.0;
    fx::PathStr name = from;
    if (p.path == shellfolder::kOverview && is_root(from))
        p.st.driveFrom = narrow(from);
    if (mtp::is_mtp(from)) {
        // A device's folder by its own name; a storage or a device: the list
        // names them otherwise (a tile, a storage's description).
        mtp::Where w;
        mtp::split(from, w);
        name = w.parts.empty() ? fx::PathStr() : w.parts.back();
        if (w.parts.empty() && p.path == shellfolder::kOverview)
            p.st.driveFrom = narrow(from);
    } else if (shellfolder::is_shell(from) || (is_root(from) && !is_server(p.path))) {
        name.clear();   // a drive in This PC, a place: the list names them otherwise
                        // (a share in its server's list goes by its name: below)
    } else {
        const size_t cut = name.find_last_of(fx::kSep);
        name             = cut == fx::PathStr::npos ? fx::PathStr() : name.substr(cut + 1);
    }
    // The folder come from is not the item the keys were on when this one was
    // left (it was entered by the tree, the palette, a typed path): that
    // item's height and neighbour say nothing of it. The scroll as it was,
    // then, and the folder come from selected, under the keys, and put in
    // view when it is not. (Kept, the neighbour was taken for a sign that the
    // item had moved by its own sort value: the folder was selected wherever
    // it was, out of sight too, and the keys put on the row beside the old
    // item -- Enter opened that one.)
    if (by_item && !name.empty() &&
        !os::same_text(name.c_str(), (int)name.size(), it->second.name.c_str(), (int)it->second.name.size())) {
        p.want_at = false;
        p.want_next.clear();
        p.want_side = 0;
    }
    p.want_name   = name;
    p.want_path.clear();
    p.want_rename = false;
}

void back(int pane)
{
    Pane* p = find(pane);
    if (!p || p->back.empty())
        return;
    const fx::PathStr to = p->back.back();
    const fx::PathStr from = p->path;
    p->back.pop_back();
    p->forward.push_back(p->path);
    navigate(*p, to, false);
    came_back(*p, from);
}

void forward(int pane)
{
    Pane* p = find(pane);
    if (!p || p->forward.empty())
        return;
    const fx::PathStr to = p->forward.back();
    const fx::PathStr from = p->path;
    p->forward.pop_back();
    p->back.push_back(p->path);
    navigate(*p, to, false);
    came_back(*p, from);
}

void up(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    const fx::PathStr  from = p->path;
    fx::PathStr        known;
    if (shellfolder::is_shell(from) && from != shellfolder::kThisPC && !shellfolder::parent_known(from, known)) {
        // The shell is asked on a worker (a phone, a network place answers
        // after seconds); the window goes up when it answers, if still there.
        const uint32_t gen = p->nav_gen;
        work::run("bridge: up", [pane, gen, from] {
            shellfolder::parent(from);   // kept: up_of() finds it
            dil::post([pane, gen, from] {
                Pane* q = find(pane);
                if (!q || q->closed || q->nav_gen != gen || q->path != from)
                    return;
                const fx::PathStr to = up_of(from);
                if (!to.empty()) {
                    navigate(*q, to, true);
                    came_back(*q, from);
                }
            });
        });
        return;
    }
    const fx::PathStr to = up_of(from);
    if (!to.empty()) {
        navigate(*p, to, true);
        came_back(*p, from);
    }
}

// F5: the folder read again and compared, so the selection and the scroll
// stay; the folders' sizes added up anew; the watch started again if it had
// ended.
// F5 under a search of the subfolders: walked again, what is selected noted
// by path first (on_walked chooses it again in the new results).
static void rewalk(Pane& p)
{
    p.walk_reselect.clear();
    p.walk_reselect_cur.clear();
    p.walk_reselect_anc.clear();
    if (p.found) {
        const Held     h = hold_selection(p);
        const Listing& l = *p.found;
        for (uint32_t e : h.entries)
            if (e < l.entries.size())
                p.walk_reselect.push_back(found_key(l, e));
        if (h.current < l.entries.size())
            p.walk_reselect_cur = found_key(l, h.current);
        if (h.anchor < l.entries.size())
            p.walk_reselect_anc = found_key(l, h.anchor);
    }
    start_walk(p);
    p.walk_reselect_gen = p.walk_gen;
}

void refresh(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    forget_walks(*p);   // F5: no search shown from before it
    // A device's folder: asked of the device anew, compared (selection and scroll stay).
    if (mtp::is_mtp(p->path) && !p->preview) {
        if (!p->st.error.empty() || p->st.loading) {
            p->mtp_fresh = true;
            read(*p);
        } else {
            resync_device(*p, true);
            // A search of the subfolders: walked again (resync only compares the
            // folder's own items, and a phone's subfolders are not watched).
            if (deep_view(*p))
                rewalk(*p);
        }
        tree::refresh(pane);
        refresh_drives();
        return;
    }
    if (p->st.loading || p->preview || shellfolder::is_shell(p->path)) {
        if (p->path == shellfolder::kOverview)
            refresh_drives();
        read(*p);
        return;
    }
    if (!p->watcher) {
        p->watch_tries = 0;   // asked for: the tries start again
        p->watch_retry.cancel();
        start_watch(*p);
    }
    resync(*p);
    // A search of the subfolders: walked again -- commit() stops at a deep
    // view, so what it showed stayed as it was (a watch that gave up said
    // "press F5", and F5 did not change the results).
    if (deep_view(*p))
        rewalk(*p);
    p->size_dirty.clear();   // every folder is added up anew, on screen or not
    size_all(*p, true);
    tree::refresh(pane);     // and the tree's opened folders read again
    refresh_drives();
}

// ---- the folder's columns ---------------------------------------------------------------

void set_column_width(int pane, int column, int width)
{
    Pane* p = find(pane);
    if (!p || column < 1 || column > (int)p->cols.size())
        return;
    width = width < 48 ? 48 : width > 900 ? 900 : width;
    if (p->cols[(size_t)column - 1].second == width)
        return;
    p->cols[(size_t)column - 1].second = width;
    keep_cols(*p);
}

void toggle_field(int pane, int field)
{
    Pane* p = find(pane);
    if (!p || field < 1 || (field > 6 && field != (int)SortKey::Mark))
        return;
    bool was = false;
    for (size_t i = 0; i < p->cols.size(); ++i)
        if (p->cols[i].first == field) {
            p->cols.erase(p->cols.begin() + (ptrdiff_t)i);
            was = true;
            break;
        }
    if (!was)
        p->cols.push_back({ field, default_width(field) });
    keep_cols(*p);
    rows_again(*p);
}

// The Hash column on (in the settings' algorithm, last) or off.
void toggle_hash(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    bool was = false;
    for (size_t i = 0; i < p->cols.size(); ++i)
        if (is_hash_field(p->cols[i].first)) {
            p->cols.erase(p->cols.begin() + (ptrdiff_t)i);
            was = true;
            break;
        }
    if (!was) {
        const int algo  = cfg::i("hashes.algorithm");
        const int field = hashes::field_of(algo >= 0 && algo < hashes::kAlgos ? algo : 0);
        p->cols.push_back({ field, default_width(field) });
    }
    keep_cols(*p);
    rows_again(*p);
    if (was && is_hash_field((int)p->sort.key))
        sort_by_field(pane, 0);   // (sorted by what is no longer there: by name)
    hash_soon(*p);
}

// The Hash column in another algorithm (field 7..10): put where it is, or last.
void set_hash_field(int pane, int field)
{
    Pane* p = find(pane);
    if (!p || !is_hash_field(field))
        return;
    bool placed = false;
    for (auto& c : p->cols)
        if (is_hash_field(c.first)) {
            if (c.first == field)
                return;
            c      = { field, default_width(field) };
            placed = true;
        }
    if (!placed)
        p->cols.push_back({ field, default_width(field) });
    keep_cols(*p);
    rows_again(*p);
    if (is_hash_field((int)p->sort.key) && (int)p->sort.key != field) {
        p->sort.key = (SortKey)field;
        say_sort(*p);
        session::set_sort(p->path, field, p->sort.descending);
    }
    hash_soon(*p);
}

void move_column(int pane, int column, int by)
{
    Pane* p = find(pane);
    const int to = column + by;
    if (!p || column < 1 || column > (int)p->cols.size() || to < 1 || to > (int)p->cols.size())
        return;
    std::swap(p->cols[(size_t)column - 1], p->cols[(size_t)to - 1]);
    keep_cols(*p);
    rows_again(*p);
}

void reset_layout(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    session::forget_layout(p->path);
    p->cols = default_cols(p);
    say_cols(*p);
    const int key      = cfg::i("list.sort");
    p->sort.key        = (SortKey)(key < 0 || key > kLastField ? 0 : key);
    p->sort.descending = cfg::b("list.sortDescending");
    say_sort(*p);
    rows_again(*p);
    resort(*p);
}

void layout_as_default(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    std::string text;
    for (const auto& c : p->cols) {
        if (!text.empty())
            text += ", ";
        text += std::string(kFieldNames[c.first]) + "=" + std::to_string(c.second);
    }
    cfg::set_text("view.columns", text, "column header: make default");
    // (The setting has no hash and no mark: by name then.)
    cfg::set_int("list.sort", is_hash_field((int)p->sort.key) || p->sort.key == SortKey::Mark ? 0 : (int)p->sort.key,
                 "column header: make default");
    cfg::set_bool("list.sortDescending", p->sort.descending, "column header: make default");
}

// `column` is the table's: 0 the name, then the folder's columns in their order.
void sort_by(int pane, int column)
{
    Pane* p = find(pane);
    if (!p || column < 0 || column > (int)p->cols.size())
        return;
    const int key = column == 0 ? 0 : p->cols[(size_t)column - 1].first;
    if ((int)p->sort.key == key)
        sort_reverse(pane);
    else
        sort_by_field(pane, key);
}

void sort_by_field(int pane, int field)
{
    Pane* p = find(pane);
    if (!p || field < 0 || field > kLastField || (int)p->sort.key == field)
        return;
    p->sort.key = (SortKey)field;
    // Newest and largest first is what those fields are sorted for.
    p->sort.descending = field == (int)SortKey::Modified || field == (int)SortKey::Size || field == (int)SortKey::Created;
    say_sort(*p);
    session::set_sort(p->path, (int)p->sort.key, p->sort.descending);
    resort(*p);
}

void sort_reverse(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    p->sort.descending = !p->sort.descending;
    say_sort(*p);
    session::set_sort(p->path, (int)p->sort.key, p->sort.descending);
    resort(*p);
}

// ---- marks (src/marks.h) ----------------------------------------------------------

namespace {

// Past this many names changed at once, a window draws all its rows again (and
// sorts again by Mark) instead of finding each one's row.
const size_t kMarksOneByOne = 4096;

bool same_folder(const fx::PathStr& a, const fx::PathStr& b) { return path_within(a, b) && path_within(b, a); }

// Every row of `p` drawn again -- the marks changed in many places, or the
// marks file came in -- and sorted again when it is sorted by Mark.
void marks_refresh(Pane& p)
{
    if (p.closed)
        return;
    p.st.markCount = p.st.canMark ? (int)marks::count(p.path) : 0;
    if (p.sort.key == SortKey::Mark) {
        resort(p);   // (redraws its rows too)
        return;
    }
    if (p.order.empty())
        return;
    p.model.forget();
    p.model.changed(0, (int)p.order.size() - 1);
}

// Names of folder `dir` marked or unmarked: each window showing it follows --
// only those rows drawn again (found by the name index, a look-up each), or
// moved where they now go when it is sorted by Mark.
void marks_changed(const fx::PathStr& dir, const std::vector<fx::PathStr>& names)
{
    for (auto& it : g_panes) {
        Pane& q = *it.second;
        if (q.closed || !q.st.canMark)
            continue;
        if (deep_view(q)) {   // what a search of the subfolders found
            if (path_within(dir, q.path))
                marks_refresh(q);
            continue;
        }
        if (!same_folder(q.path, dir))
            continue;
        q.st.markCount = (int)marks::count(q.path);
        if (q.st.loading || q.preview || names.size() > kMarksOneByOne) {
            marks_refresh(q);
            continue;
        }
        ensure_index(q);
        Changes ch;
        std::vector<uint32_t>& to = q.sort.key == SortKey::Mark ? ch.moved : ch.changed;
        for (const fx::PathStr& n : names) {
            const uint32_t at = lookup(q, n.data(), (int)n.size());
            if (at != kNone)
                to.push_back(at);
        }
        commit(q, ch, false);   // (not on disk: no folder size let go, nothing hashed again)
    }
}

// Whether row `r` of `p` is marked: `entry_marked` is each entry's (the
// folder's own listing, made here) or empty -- what a search of the subfolders
// found: then asked of marks::has.
struct RowMarks
{
    const Pane&          p;
    const Listing&       l;
    std::vector<uint8_t> entry_marked;
    bool                 any = true;   // false: nothing here is marked

    explicit RowMarks(Pane& pane) : p(pane), l(shown(pane))
    {
        // The folder's own rows: its marked names looked up in the name index
        // once (a look-up a mark), then a byte a row -- not a hash of every
        // row's name.
        if (l.in.empty() && &l == pane.listing.get()) {
            const std::vector<fx::PathStr> names = marks::names(pane.path);
            any                                   = !names.empty();
            if (!any)
                return;
            ensure_index(pane);
            entry_marked.assign(l.entries.size(), 0);
            for (const fx::PathStr& n : names) {
                const uint32_t at = lookup(pane, n.data(), (int)n.size());
                if (at != kNone && at < entry_marked.size())
                    entry_marked[at] = 1;
            }
        }
    }
    bool row(int r) const
    {
        if (!any)
            return false;
        const uint32_t at = p.order[(size_t)r];
        return entry_marked.empty() ? marks::has(l, at) : at < entry_marked.size() && entry_marked[at] != 0;
    }
};

void marks_loaded()
{
    for (auto& it : g_panes)
        if (!it.second->closed && it.second->st.canMark)
            marks_refresh(*it.second);
}

} // namespace

void mark_rows(int pane, const std::vector<int>& rows, int how)
{
    Pane* p = find(pane);
    if (!p || !p->st.canMark)
        return;
    const Listing& l    = shown(*p);
    const int      n    = (int)p->order.size();
    const bool     deep = !l.in.empty();
    // The rows' names by the folder each is in: one for the folder's own rows,
    // one a folder for what a search of the subfolders found.
    struct Group
    {
        fx::PathStr               dir;
        std::vector<fx::PathStr>  names;
    };
    std::vector<Group>                   groups;
    std::unordered_map<uint32_t, size_t> group_of;   // l.in's folder -> its group
    bool                                 all = true;
    for (int r : rows) {
        if (r < 0 || r >= n)
            continue;
        const uint32_t at = p->order[(size_t)r];
        if (at < l.paths.size())
            continue;   // (an item the shell names: not one of a disk's folder)
        if (how == 0 && all)
            all = marks::has(l, at);
        size_t g = 0;
        if (deep) {
            const auto f = group_of.find(l.in[at]);
            if (f == group_of.end()) {
                g = groups.size();
                group_of.emplace(l.in[at], g);
                groups.push_back({ folder_of(*p, l, at), {} });
            } else
                g = f->second;
        } else if (groups.empty())
            groups.push_back({ l.dir.empty() ? p->path : l.dir, {} });
        const Entry& e = l.entries[at];
        groups[g].names.emplace_back(l.name(e), e.len);
    }
    if (groups.empty())
        return;
    const bool on   = how == 1 || (how == 0 && !all);
    size_t     done = 0;
    for (const Group& g : groups) {
        const std::vector<fx::PathStr> did = marks::set(g.dir, g.names, on);
        done += did.size();
        if (!did.empty())
            marks_changed(g.dir, did);
    }
    // Several at once: said, as nothing else shows what happened off screen.
    if (done > 1)
        note(pane, (on ? "Marked " : "Unmarked ") + bytes_grouped((int64_t)done) + " items", 2500);
}

int mark_state(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || !p->st.canMark)
        return 0;
    const Listing& l      = shown(*p);
    const int      n      = (int)p->order.size();
    int            marked = 0, seen = 0;
    for (int r : rows) {
        if (r < 0 || r >= n)
            continue;
        ++seen;
        marked += marks::has(l, p->order[(size_t)r]) ? 1 : 0;
    }
    return seen == 0 || marked == 0 ? 0 : marked == seen ? 2 : 1;
}

void mark_step(int pane, int from, int by)
{
    Pane* p = find(pane);
    if (!p || !p->st.canMark)
        return;
    const int      n = (int)p->order.size();
    const RowMarks m(*p);
    int            r = -1;
    if (m.any && n > 0) {
        if (by > 0) {
            for (int i = from < 0 ? 0 : from + 1; i < n; ++i)
                if (m.row(i)) {
                    r = i;
                    break;
                }
        } else {
            for (int i = from < 0 || from > n ? n - 1 : from - 1; i >= 0; --i)
                if (m.row(i)) {
                    r = i;
                    break;
                }
        }
    }
    if (r < 0) {
        // Stops at the last (no going round): said whether there are others the other way.
        bool any = false;
        for (int i = 0; m.any && i < n && !any; ++i)
            any = m.row(i);
        note(pane, !any ? "No marked items here" : by > 0 ? "No more marked items below" : "No more marked items above", 3000);
        return;
    }
    // Selected and put in view, as an item just made is (browser.dil focusTick).
    p->st.focusRow    = r;
    p->st.focusRename = false;
    p->st.focusScroll = -1.0;
    p->st.focusKeep   = false;
    ++p->st.focusSerial;
}

void select_marked(int pane)
{
    Pane* p = find(pane);
    if (!p || !p->st.canMark)
        return;
    const int      n = (int)p->order.size();
    const RowMarks m(*p);
    Runs           runs;
    int            count = 0;
    for (int r = 0; m.any && r < n; ++r)
        if (m.row(r)) {
            ++count;
            if (!runs.empty() && runs.back().second + 1 == r)
                runs.back().second = r;
            else
                runs.push_back({ r, r });
        }
    if (runs.empty()) {
        note(pane, "No marked items here", 3000);
        return;
    }
    if (p->view == 0) {
        arm_selection(*p, runs, -1);   // (the keys stay where they are)
        return;
    }
    p->picked.assign((size_t)n, 0);
    for (const std::pair<int, int>& run : runs)
        for (int r = run.first; r <= run.second; ++r)
            p->picked[(size_t)r] = 1;
    (void)count;
    say_picked(*p);
    repaint(*p, 0, n - 1);
}

void unmark_all(int pane)
{
    Pane* p = find(pane);
    if (!p || !p->st.canMark)
        return;
    size_t done = 0;
    if (!deep_view(*p)) {
        const std::vector<fx::PathStr> did = marks::clear(p->path);
        done                                = did.size();
        if (!did.empty())
            marks_changed(p->path, did);
    } else {
        // What a search of the subfolders found: the marked ones it shows.
        std::vector<int> rows;
        const RowMarks   m(*p);
        for (int r = 0; r < (int)p->order.size(); ++r)
            if (m.row(r))
                rows.push_back(r);
        done = rows.size();
        if (done > 1) {
            mark_rows(pane, rows, 2);   // (says how many)
            return;
        }
        if (done == 1)
            mark_rows(pane, rows, 2);
    }
    note(pane, done == 0 ? std::string("No marked items here")
                         : "Unmarked " + bytes_grouped((int64_t)done) + (done == 1 ? " item" : " items"),
         2500);
}

namespace {

bool is_link(const fx::PathStr& path)
{
    return path.size() > 4 && os::same_ext(path.c_str() + path.size() - 4, 4, FX_T(".lnk"), 4);
}

using sys::link_target;

// Where a device's files are copied to be opened: a folder of this Filo's own
// under %TEMP%, removed when Filo ends (and, left by one that was killed, at
// the next start).
fx::PathStr device_temp_root()
{
    return temp_folder() + FX_T("Filo-mtp-") + fx::to_text(os::pid());
}

// True when all of it went (a file still open in a program stays).
// Each item through fastops::remove_item: read-only is taken off only for a
// retry, on the item's own handle, and put back when it stays -- a copy still
// open in a program (opened from a device, read-only so that nobody takes it
// for the device's own) keeps its mark. It was taken off by path, which for a
// link reached the link's TARGET.
// Walked with a list of its own, not by recursion (as the jobs' walks are).
bool remove_folder_tree(const fx::PathStr& dir)
{
    bool all = true;
    // Gone already (another remove got there first; a folder never made) is gone.
    auto remove_it = [](const fx::PathStr& path) {
        if (fastops::remove_item(path))
            return true;
        const uint32_t e = os::last_error();
        return e == os::err::not_found || e == os::err::path_not_found;
    };
    // The folders to empty, then each removed deepest first once emptied.
    std::vector<fx::PathStr> to_walk{ dir }, folders;
    while (!to_walk.empty()) {
        const fx::PathStr at = std::move(to_walk.back());
        to_walk.pop_back();
        folders.push_back(at);
        // (No 8.3 names asked for; fetched in large pieces: fewer trips.)
        os::list_dir(long_path(join(at, FX_T("*"), 1)), 0, [&](const os::DirItem& f) {
            if (f.name[0] == FX_T('.') && (f.name[1] == 0 || (f.name[1] == FX_T('.') && f.name[2] == 0)))
                return true;
            fx::PathStr sub = join(at, f.name, (int)fx::tlen(f.name));
            // (A link to a folder is removed itself, never followed.)
            if ((f.attrs & os::kAttrDir) && !(f.attrs & os::kAttrLink))
                to_walk.push_back(std::move(sub));
            else if (!remove_it(sub))
                all = false;
            return true;
        });
    }
    // A folder is listed after the one it is in: from the back, each is empty
    // (or holds what could not go, and stays).
    for (size_t i = folders.size(); i-- > 0;)
        if (!remove_it(folders[i]))
            all = false;
    return all;
}

// The temp folders of Filo that are no longer running (killed): removed, on a worker.
void clean_device_temps()
{
    work::run("bridge: clean_device_temps", [] {
        const fx::PathStr temp = temp_folder();
        // Whether `pid` is a Filo still running: jobs::filo_alive (this
        // program's own name too, so a renamed portable Filo; one that cannot
        // be looked into counts as running -- its folder is not touched).
        auto filo_alive = [](uint32_t pid) { return jobs::filo_alive(pid); };
        // Filo's own folders. (The prefix's length is measured, not written
        // out: the pid is read from right after it.)
        for (const fx::Char* prefix : { FX_T("Filo-mtp-") }) {
            const size_t prefix_n = fx::tlen(prefix);
            os::list_dir(long_path(temp + prefix + FX_T("*")), 0, [&](const os::DirItem& f) {
                if (!(f.attrs & os::kAttrDir) || (f.attrs & os::kAttrLink))
                    return true;
                // Only "<prefix><digits>": anything else of that start is not Filo's.
                const fx::Char* digits = f.name + prefix_n;
                fx::Char*      end    = nullptr;
                const uint32_t    pid    = (uint32_t)fx::ttoul(digits, &end, 10);
                if (!pid || end == digits || *end != 0 || pid == os::pid())
                    return true;
                if (!filo_alive(pid))
                    remove_folder_tree(temp + f.name);
                return true;
            });
        }
    });
}

// ---- the copies made for another program's paste of a phone's items --------------
//
// Each paste in another program of a phone's items on the clipboard copied
// them into a clip-N folder, and every one stayed until Filo ended (a few
// videos: gigabytes in %TEMP%). Now a copy goes once the clipboard has held
// something else for kClipGraceMs: a paste still running in that program has
// that long to take the files (a file it still has open stays, and is tried
// again at the next look). Looked at every kClipLookMs while any is kept, and
// when Filo puts a phone's items on the clipboard.

struct ClipCopy
{
    fx::PathStr  folder;
    uint64_t     off_since = 0;       // when it was first seen off the clipboard; 0 while on it
    bool         removing  = false;   // a worker is at it
};
std::vector<ClipCopy> g_clip_copies;  // (frame thread)
bool                  g_clip_look_set = false;
const uint64_t        kClipGraceMs    = 10 * 60 * 1000;
const int             kClipLookMs     = 60 * 1000;

void prune_clip_copies()
{
    if (g_clip_copies.empty())
        return;
    const fx::PathStr  on  = devclip::clipboard_folder();
    const uint64_t     now = os::ticks_ms();
    for (ClipCopy& c : g_clip_copies) {
        if (c.removing)
            continue;
        if (!on.empty() && c.folder == on) {   // (the very string the renderer handed devclip)
            c.off_since = 0;   // (back on it: a paste of it is possible again)
            continue;
        }
        if (!c.off_since) {
            c.off_since = now;
            continue;
        }
        if (now - c.off_since < kClipGraceMs)
            continue;
        c.removing                = true;
        const fx::PathStr folder = c.folder;
        work::run("bridge: prune_clip_copies", [folder] {
            const bool all = remove_folder_tree(folder);
            dil::post([folder, all] {
                for (size_t i = 0; i < g_clip_copies.size(); ++i)
                    if (g_clip_copies[i].folder == folder) {
                        if (all)
                            g_clip_copies.erase(g_clip_copies.begin() + (ptrdiff_t)i);
                        else
                            g_clip_copies[i].removing = false;   // (one still open: the next look)
                        break;
                    }
            });
        });
    }
}

void keep_clip_copies_pruned()
{
    prune_clip_copies();
    if (g_clip_look_set || g_clip_copies.empty())
        return;
    g_clip_look_set = true;
    dil::after(kClipLookMs, [] {
        g_clip_look_set = false;
        keep_clip_copies_pruned();
    });
}

void keep_clip_copy(const fx::PathStr& folder)
{
    ClipCopy c;
    c.folder = folder;
    g_clip_copies.push_back(std::move(c));
    keep_clip_copies_pruned();
}

// The device files copied to be opened, by their device path (folded): opened
// again unchanged (the same size and date on the device), the copy already
// there is opened -- not copied anew each time. The oldest go past 64 copies
// or 2 GB (one still open in a program stays on disk until Filo ends).
struct OpenedCopy
{
    fx::PathStr  target, dir;
    uint64_t     size  = 0;
    int64_t      mtime = 0;
    uint64_t     used  = 0;   // g_open_tick when last opened
};
std::unordered_map<fx::PathStr, OpenedCopy> g_opened;
uint64_t                                     g_open_tick = 0;
// Device files being looked up or copied to be opened (folded): opened again
// meanwhile (a second double click), nothing more is done -- it made a second
// copy, opened it twice, and left the first copy's folder behind.
std::unordered_set<fx::PathStr>              g_opening;

void prune_opened()
{
    const size_t   most_copies = 64;
    const uint64_t most_bytes  = 2ull << 30;
    for (;;) {
        uint64_t bytes = 0;
        auto     oldest = g_opened.end();
        for (auto it = g_opened.begin(); it != g_opened.end(); ++it) {
            bytes += it->second.size;
            if (oldest == g_opened.end() || it->second.used < oldest->second.used)
                oldest = it;
        }
        if (g_opened.size() <= 1 || (g_opened.size() <= most_copies && bytes <= most_bytes))
            return;
        const fx::PathStr dir = oldest->second.dir;
        g_opened.erase(oldest);
        work::run("bridge: prune_opened", [dir] { remove_folder_tree(dir); });
    }
}

// A device's file opened: copied first (in chunks, with the progress window
// for a big one, cancellable) into a folder of its own under the temp folder,
// read-only -- what is changed there does not go back to the device -- then
// opened by the shell. Its size and date are asked on a worker first: one
// copied before and unchanged is opened at once.
void copy_and_open(int pane, const fx::PathStr& file, const mtp::Info& info);

void open_device_file(Pane& p, const fx::PathStr& file)
{
    const int pane = p.id;
    fx::PathStr key = file;
    fold(key);
    if (!g_opening.insert(key).second)
        return;   // (already on its way)
    work::run("bridge: open_device_file", [pane, file, key] {
        mtp::Info info;
        const bool known = mtp::stat(file, info);
        dil::post([pane, file, key, info, known] {
            const auto it = g_opened.find(key);
            if (it != g_opened.end()) {
                const OpenedCopy& c   = it->second;
                const uint32_t    a   = os::attrs(long_path(c.target));
                if (known && a != os::kAttrNone && c.size == info.size && c.mtime == info.mtime && info.mtime != 0) {
                    it->second.used = ++g_open_tick;
                    g_opening.erase(key);
                    shell_open(c.target, c.dir);
                    return;
                }
                // Changed on the device, or the copy is gone: copied again (the old one away).
                const fx::PathStr dir = c.dir;
                g_opened.erase(it);
                work::run("bridge: open_device_file", [dir] { remove_folder_tree(dir); });
            }
            if (!known) {
                g_opening.erase(key);
                note(pane, "Could not open it: it is no longer on the device", 5000);
                return;
            }
            copy_and_open(pane, file, info);   // (it ends g_opening's entry)
        });
    });
}

void copy_and_open(int pane, const fx::PathStr& file, const mtp::Info& info)
{
    static int        s_next = 0;
    const fx::PathStr  dir   = device_temp_root() + FX_SEP + fx::to_text(++s_next);
    fx::PathStr        key   = file;
    fold(key);
    os::make_dir(long_path(device_temp_root()));
    if (!os::make_dir(long_path(dir)) && os::last_error() != os::err::exists) {
        g_opening.erase(key);
        note(pane, "Could not make a folder to open it from", 5000);
        return;
    }
    const fx::PathStr name   = leaf_name(file);
    const fx::PathStr  target = join(dir, name.data(), (int)name.size());
    jobs::Request      r;
    r.kind    = jobs::Kind::Copy;
    r.pane    = pane;
    r.journal = false;
    jobs::Item it;
    it.src      = file;
    it.dest_dir = dir;
    r.items.push_back(it);
    r.done = [key, target, dir, info](bool ok) {
        g_opening.erase(key);
        if (!ok) {
            // Cancelled or failed: its folder goes (what came of it is not the file).
            work::run("bridge: copy_and_open", [dir] { remove_folder_tree(dir); });
            return;
        }
        os::set_attrs(long_path(target), os::kAttrReadOnly);
        const auto had = g_opened.find(key);
        if (had != g_opened.end() && had->second.dir != dir) {
            const fx::PathStr old = had->second.dir;
            work::run("bridge: copy_and_open", [old] { remove_folder_tree(old); });
        }
        OpenedCopy c;
        c.target      = target;
        c.dir         = dir;
        c.size        = info.size;
        c.mtime       = info.mtime;
        c.used        = ++g_open_tick;
        g_opened[key] = c;
        prune_opened();
        shell_open(target, dir);
    };
    jobs::submit(std::move(r));
}

// A file opened. A shortcut to a folder is gone to in this window, as
// Explorer does (Windows opened it: an Explorer window) -- or, with
// `new_window`, shown in a Filo window of its own; any other shortcut, and
// any other file, is the shell's to open. What a shortcut points to is read
// off the frame thread (its target may be on a share that is slow to answer).
void open_file(Pane& p, const fx::PathStr& file, bool new_window)
{
    if (mtp::is_mtp(file)) {
        open_device_file(p, file);
        return;
    }
    // Started in the file's own folder, as Explorer does -- not the window's:
    // what a search of the subfolders found is in a folder under it (a script
    // found in "tools" started in the folder searched, and found none of the
    // files beside it), and a place's "::{...}" is no folder at all (then
    // none is given: Windows picks).
    const fx::PathStr dir = shellfolder::is_shell(file) ? fx::PathStr() : parent_of(file);
    if (!is_link(file)) {
        shell_open(file, dir);
        return;
    }
    const int          id  = p.id;
    const uint32_t     gen = p.nav_gen;
    work::run("bridge: open_file", [id, gen, file, dir, new_window] {
        const fx::PathStr target = link_target(file);
        const uint32_t attrs  = target.empty() ? os::kAttrNone : os::attrs(long_path(target));
        const bool     folder = attrs != os::kAttrNone && (attrs & os::kAttrDir);
        dil::post([id, gen, file, dir, target, folder, new_window] {
            if (!folder) {
                shell_open(file, dir);
                return;
            }
            Pane* q = find(id);
            if (new_window)
                request_window_from(id, narrow(target));
            else if (q && !q->closed && q->nav_gen == gen)   // (gone elsewhere meanwhile: it stays there)
                navigate(*q, clean_path(target, fx::PathStr(), false), true);
        });
    });
}

} // namespace

void activate(int pane, int row)
{
    Pane* p = find(pane);
    if (!p || row < 0 || row >= (int)p->order.size())
        return;
    const Listing&     l    = shown(*p);
    const Entry&       e    = l.entries[p->order[(size_t)row]];
    const fx::PathStr  path = entry_path(*p, l, p->order[(size_t)row]);
    // (A folder the system shows as one item -- an application -- is opened as one.)
    if (Listing::is_dir(e) && !(e.attrs & os::kAttrPackage))
        navigate(*p, path, true);
    else
        open_file(*p, path, false);
}

void open_held(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    if (!p->open_with_held.empty()) {
        std::vector<fx::PathStr> paths;
        paths.swap(p->open_with_held);
        std::string why;
        if (!openwith::start(p->open_with_app.id, paths, why))
            note(pane, "Could not start " + p->open_with_app.name + (why.empty() ? "" : ": " + why), 5000);
        return;
    }
    std::vector<std::pair<fx::PathStr, bool>> held;
    held.swap(p->open_held);
    for (const auto& h : held) {
        if (h.second)
            request_window_from(pane, narrow(h.first));   // each folder in a window of its own
        else if (Pane* q = find(pane))
            open_file(*q, h.first, true);
    }
}

void activate_rows(int pane, int row, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p)
        return;
    // One row, the row is not among those selected, or the Recycle Bin (whose
    // entries are looked into one at a time): that row alone, as before.
    // (No row at all -- Ctrl+A in a window not clicked in yet, then Enter -- is the selection's.
    // With one item selected that is the item itself: the details table, given
    // no current row by Select all, said -1, and Enter did nothing.)
    if (row < 0 && rows.size() == 1)
        row = rows[0];
    const bool among = row < 0 || std::find(rows.begin(), rows.end(), row) != rows.end();
    if (rows.size() < 2 || !among || bin::in_bin(p->path)) {
        activate(pane, row);
        return;
    }
    // Every row selected: each file opened, each folder in a window of its
    // own. Past the settings' count ("ops.openAskCount"; 0: never) the window
    // asks first -- Enter on a few hundred pictures starts a few hundred programs.
    const Listing& l = shown(*p);
    p->open_held.clear();
    p->open_with_held.clear();
    p->st.openAskWith.clear();
    for (int r : rows)
        if (r >= 0 && r < (int)p->order.size()) {
            const Entry& e = l.entries[p->order[(size_t)r]];
            p->open_held.push_back({ entry_path(*p, l, p->order[(size_t)r]), Listing::is_dir(e) && !(e.attrs & os::kAttrPackage) });
        }
    const int most = cfg::i("ops.openAskCount");
    dil::log_info("filo", "open: %d items selected, asked first past %d", (int)p->open_held.size(), most);
    if (most > 0 && (int)p->open_held.size() > most) {
        p->st.openAskCount = (int)p->open_held.size();
        ++p->st.openAskSerial;
        return;
    }
    open_held(pane);
}

void set_filter(int pane, const std::string& text)
{
    Pane* p = find(pane);
    if (!p)
        return;
    fx::PathStr f = widen(text);
    fold_search(f);
    if (f == p->filter) {
        // The same search ("Foo" to "foo", "ação" to "acao"): only the text
        // the window shows of it follows the field ("Nothing matches ...").
        p->st.filter = text;
        return;
    }
    // What is selected stays selected, and the row under the keys is put in
    // view: a filter typed on keeps what still matches, and one cleared (Escape,
    // the bar's x) shows the item that was found, selected, in the whole
    // folder -- it showed the folder from the top with nothing selected.
    const bool was_deep = deep_view(*p);
    Held       held     = hold_selection(*p);
    held.in_view        = held.current != kNoEntry;
    // From what a search of the subfolders found to the folder's own rows:
    // each by its name in the folder -- an item in a subfolder by the folder
    // of the folder shown that holds it.
    std::vector<fx::PathStr>  names;
    fx::PathStr               cur_name, anc_name;
    if (was_deep) {
        const Listing& l      = *p->found;
        auto           top_of = [&](uint32_t e) -> fx::PathStr {
            if (e >= l.entries.size())
                return fx::PathStr();
            const fx::PathStr under = e < l.in.size() && l.in[e] < l.under.size() ? l.under[l.in[e]] : fx::PathStr();
            if (under.empty())
                return fx::PathStr(l.name(l.entries[e]), l.entries[e].len);
            const size_t cut = under.find(fx::kSep);
            return cut == fx::PathStr::npos ? under : under.substr(0, cut);
        };
        for (uint32_t e : held.entries)
            names.push_back(top_of(e));
        if (held.current != kNoEntry)
            cur_name = top_of(held.current);
        if (held.anchor != kNoEntry)
            anc_name = top_of(held.anchor);
    }
    p->filter    = f;
    p->st.filter = text;
    show(*p);
    if (deep_view(*p))
        return;   // a walk starts: what it finds comes later
    if (!was_deep) {
        restore_selection(*p, held);
        return;
    }
    if (p->preview)
        return;   // (the listing still grows: its index would not hold)
    ensure_index(*p);
    Held h;
    h.in_view = held.in_view;
    auto at   = [&](const fx::PathStr& name) {
        return name.empty() ? kNoEntry : lookup(*p, name.data(), (int)name.size());
    };
    for (const fx::PathStr& name : names) {
        const uint32_t e = at(name);
        if (e != kNoEntry)
            h.entries.push_back(e);
    }
    h.current = at(cur_name);
    h.anchor  = at(anc_name);
    restore_selection(*p, h);
}

// ---- views, and the selection of the List and Icons views ---------------------------

namespace {

// The rows from `first` to `last` are to be read again (their `picked` changed).
void repaint(Pane& p, int first, int last)
{
    const int n = (int)p.order.size();
    if (n == 0)
        return;
    first = first < 0 ? 0 : first;
    last  = last >= n ? n - 1 : last;
    if (first <= last) {
        p.model.forget(first, last);
        p.model.changed(first, last);
    }
}

void say_picked_n(Pane& p, int count);

// Every row picked (1) or none (0): only the rows that change are read again.
void set_all_picked(Pane& p, uint8_t v)
{
    const int n = (int)p.order.size();
    p.picked.resize((size_t)n, 0);
    int lo = n, hi = -1;
    for (int i = 0; i < n; ++i)
        if (p.picked[(size_t)i] != v) {
            p.picked[(size_t)i] = v;
            lo                  = std::min(lo, i);
            hi                  = i;
        }
    say_picked_n(p, v ? n : 0);
    if (hi >= lo)
        repaint(p, lo, hi);
}

// `count`: how many are picked, when the caller counted them on its way; -1: counted here.
void say_picked_n(Pane& p, int count)
{
    if (count < 0) {
        count = 0;
        for (uint8_t on : p.picked)
            count += on ? 1 : 0;
    }
    p.st.pickedCount = count;
    if (p.st.cursor != p.cursor) {
        p.st.cursor = p.cursor;
        ++p.st.cursorSerial;
    }
}

void say_picked(Pane& p) { say_picked_n(p, -1); }

} // namespace

void set_view(int pane, int mode)
{
    Pane* p = find(pane);
    if (!p || mode < 0 || mode > 2 || p->view == mode)
        return;
    // What is selected goes with it into the other view (it was let go).
    Held held  = hold_selection(*p);
    held.in_view = held.current != kNoEntry;   // the item under the keys, in view in the new layout
    p->view    = mode;
    p->st.view = mode;
    session::set_view(p->path, p->view, p->thumb);
    say_list_width(*p, true);
    clear_picked(*p);
    p->model.forget();
    rows_reset(*p);
    restore_selection(*p, held);
}

void set_table(int pane, void* table)
{
    if (Pane* p = find(pane))
        p->table = static_cast<dil::TableView*>(table);
}

void note_view(int pane, double scroll_y, int first, int last, double unit, int cols)
{
    Pane* p = find(pane);
    if (!p)
        return;
    p->scroll_y  = scroll_y < 0.0 ? 0.0 : scroll_y;
    p->view_unit = unit > 0.0 ? unit : 28.0;
    p->view_cols = cols > 0 ? cols : 1;
    if (g_trace_view)
        dil::log_info("filo", "view: y %.1f rows %d..%d", scroll_y, first, last);
    if (first == p->view_first && last == p->view_last)
        return;
    p->view_first = first;
    p->view_last  = last;
    if (last >= first)
        p->view_span = last - first;
    steer_sizes_soon(*p);
    size_dirty_soon(*p);   // a changed folder scrolled into view is added up again
    hash_soon(*p, false);  // ...and the files come into view hashed (a scroll: only those put first)
}

void set_thumb_size(int pane, int size)
{
    Pane* p = find(pane);
    if (!p)
        return;
    size = size < 32 ? 32 : size > 256 ? 256 : size;
    if (size == p->thumb)
        return;
    p->thumb        = size;
    p->st.thumbSize = size;
    session::set_view(p->path, p->view, p->thumb);
}

void set_cursor(int pane, int row)
{
    Pane* p = find(pane);
    if (!p || row < 0 || row >= (int)p->order.size())
        return;
    p->cursor = p->anchor = row;
    p->st.cursor = row;
    ++p->st.cursorSerial;   // the view keeps it in view (it is: where the view came back to)
}

void pick(int pane, int row, bool ctrl, bool shift)
{
    Pane* p = find(pane);
    if (!p || row < 0 || row >= (int)p->order.size())
        return;
    const int n = (int)p->order.size();
    p->picked.resize((size_t)n, 0);
    // One pass that sets, counts and notes which rows changed: only those are
    // read again (it was a count, then every row of the folder told changed,
    // at each click and arrow key -- two passes over 500,000 rows).
    int  lo = n, hi = -1, count = 0;
    auto put = [&](int i, uint8_t v) {
        if (p->picked[(size_t)i] != v) {
            p->picked[(size_t)i] = v;
            lo                   = std::min(lo, i);
            hi                   = std::max(hi, i);
        }
        count += v;
    };
    if (shift && p->anchor >= 0 && p->anchor < n) {
        const int a = std::min(p->anchor, row), b = std::max(p->anchor, row);
        for (int i = 0; i < n; ++i)
            put(i, i >= a && i <= b ? (uint8_t)1 : ctrl ? p->picked[(size_t)i] : (uint8_t)0);
    } else if (ctrl) {
        put(row, p->picked[(size_t)row] ? 0 : 1);
        count     = -1;   // the others are as they were: counted by say_picked
        p->anchor = row;
    } else {
        for (int i = 0; i < n; ++i)
            put(i, i == row ? (uint8_t)1 : (uint8_t)0);
        p->anchor = row;
    }
    p->cursor = row;
    say_picked_n(*p, count);
    if (hi >= lo)
        repaint(*p, lo, hi);
}

void pick_step(int pane, int by, bool shift)
{
    Pane* p = find(pane);
    if (!p || p->order.empty())
        return;
    const int n = (int)p->order.size();
    int       to;
    if (p->cursor < 0) {
        // Nothing under the keys yet (a folder just opened): a step forward is
        // the first item, a step back the last; Home and End (browser.dil's
        // `far`) their own ends. The step was taken from before the first item:
        // Down in an Icons view 6 wide went to the 6th, Up to n - 6.
        // (Not named `far`: a Windows macro.)
        const bool home_end = by >= 100000000 || by <= -100000000;
        to                  = home_end ? (by > 0 ? n - 1 : 0) : (by > 0 ? 0 : n - 1);
    } else
        to = p->cursor + by;
    to = to < 0 ? 0 : to >= n ? n - 1 : to;
    if (shift && p->anchor < 0)
        p->anchor = p->cursor < 0 ? to : p->cursor;
    pick(pane, to, false, shift);
}

void pick_all(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    set_all_picked(*p, 1);
}

void pick_none(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    set_all_picked(*p, 0);
}

std::string selection_size(int pane)
{
    Pane* p = find(pane);
    if (!p || p->closed)
        return std::string();
    const Listing& l       = shown(*p);
    // Folders count as the folder total counts them: their added-up size, only
    // with folder sizes on and in the folder's own listing (not a search's).
    const bool     dir_sum = p->sizes_on && &l == p->listing.get();
    const int      n       = (int)p->order.size();
    int64_t        bytes   = 0;
    bool           unsized = false;   // a folder selected whose size is still being added up
    bool           folders = false;   // ...or one whose size is never added up here (sizes off, a search)
    int            count   = 0;
    int            files_n = 0;
    auto take = [&](int r) {
        const uint32_t k = p->order[(size_t)r];
        if (k >= l.entries.size())
            return;
        const Entry& e = l.entries[k];
        if (e.flags & kGone)
            return;
        ++count;
        if (!Listing::is_dir(e)) {
            bytes += e.size;
            ++files_n;
        } else if (!dir_sum)
            folders = true;
        else if (e.flags & kSized)
            bytes += e.size;
        else
            unsized = true;
    };
    if (p->view == 0) {
        // The table's selected runs: never a question a row (it was one for
        // each of the folder's rows and columns, at every change of selection).
        Runs runs;
        int  current = -1;
        table_selection(*p, runs, current);
        for (const std::pair<int, int>& run : runs)
            for (int r = run.first; r <= run.second && r < n; ++r)
                take(r);
    } else {
        for (int r = 0; r < n && r < (int)p->picked.size(); ++r)
            if (p->picked[(size_t)r])
                take(r);
    }
    if (count == 0 || (folders && files_n == 0))
        return std::string();   // (only folders, none of them added up: no size to say)
    // Folders whose sizes are not added up here: what is said is the files'
    // ("1.2 MB in files of 4.5 MB"), not a "..." that never ends.
    std::string out = format_size(bytes) + (unsized ? "\xE2\x80\xA6" : "") + (folders ? " in files" : "");
    if (p->st.sizeText.empty())
        return out;
    out += " of " + p->st.sizeText;
    if (p->total_bytes > 0) {
        // Whole percent; a part that is not nothing and not all never reads 0 % or 100 %.
        int64_t pct = (bytes * 100 + p->total_bytes / 2) / p->total_bytes;
        if (bytes > 0 && pct == 0)
            out += " (<1%)";
        else {
            if (bytes < p->total_bytes && pct >= 100)
                pct = 99;
            if (pct > 100)
                pct = 100;
            out += " (" + std::to_string(pct) + "%)";
        }
    }
    return out;
}

bool is_picked(int pane, int row)
{
    Pane* p = find(pane);
    return p && row >= 0 && (size_t)row < p->picked.size() && p->picked[(size_t)row] != 0;
}

std::vector<int> picked(int pane)
{
    std::vector<int> out;
    if (Pane* p = find(pane))
        for (size_t i = 0; i < p->picked.size() && i < p->order.size(); ++i)
            if (p->picked[i])
                out.push_back((int)i);
    return out;
}

namespace {
std::vector<fx::PathStr> paths_of(const Pane& p, const std::vector<int>& rows);
void remove_these(int pane, const std::vector<fx::PathStr>& paths, bool permanent);
} // namespace

std::vector<int> table_rows(int pane)
{
    std::vector<int> out;
    Pane*            p = find(pane);
    if (!p)
        return out;
    Runs runs;
    int  current = -1;
    table_selection(*p, runs, current);
    for (const std::pair<int, int>& run : runs)
        for (int r = run.first; r <= run.second; ++r)
            out.push_back(r);
    return out;
}

void select_span(int pane, int first, int last)
{
    Pane* p = find(pane);
    if (!p || p->order.empty())
        return;
    const int n = (int)p->order.size();
    first = first < 0 ? 0 : first;
    last  = last >= n ? n - 1 : last;
    Runs runs;
    if (first <= last)
        runs.push_back({ first, last });
    if (p->view == 0) {
        arm_selection(*p, runs, first <= last ? last : -1);
        return;
    }
    // At every move of the band: only the rows that changed are read again,
    // counted on the way (it was every row repainted and counted again).
    p->picked.resize((size_t)n, 0);
    int lo = n, hi = -1;
    for (int r = 0; r < n; ++r) {
        const uint8_t v = r >= first && r <= last ? 1 : 0;
        if (p->picked[(size_t)r] != v) {
            p->picked[(size_t)r] = v;
            lo                   = std::min(lo, r);
            hi                   = r;
        }
    }
    if (first <= last)
        p->cursor = p->anchor = last;
    say_picked_n(*p, first <= last ? last - first + 1 : 0);
    if (hi >= lo)
        repaint(*p, lo, hi);
}

void pick_block(int pane, int line0, int line1, int col0, int col1, int cols)
{
    Pane* p = find(pane);
    if (!p || cols <= 0)
        return;
    const int n = (int)p->order.size();
    p->picked.resize((size_t)n, 0);
    col0 = col0 < 0 ? 0 : col0;
    col1 = col1 >= cols ? cols - 1 : col1;
    line0 = line0 < 0 ? 0 : line0;
    // As select_span: set and counted in one pass, only the cells that changed repainted.
    int last = -1, count = 0, lo = n, hi = -1;
    for (int r = 0; r < n; ++r) {
        const int     line = r / cols, c = r % cols;
        const uint8_t v    = line >= line0 && line <= line1 && c >= col0 && c <= col1 ? 1 : 0;
        if (v) {
            last = r;
            ++count;
        }
        if (p->picked[(size_t)r] != v) {
            p->picked[(size_t)r] = v;
            lo                   = std::min(lo, r);
            hi                   = r;
        }
    }
    if (last >= 0)
        p->cursor = p->anchor = last;
    say_picked_n(*p, count);
    if (hi >= lo)
        repaint(*p, lo, hi);
}

bool is_cut(const fx::PathStr& path) { return cut_has(path); }

void hold_remove(int pane, const std::vector<int>& rows)
{
    if (Pane* p = find(pane))
        p->remove_held = paths_of(*p, rows);
}

// After a delete for good in the Recycle Bin: the window read again, and a
// failure said (a locked item, an answer of Cancel: it had gone unsaid).
std::function<void(bool)> purged(int pane)
{
    return [pane](bool ok) {
        if (!ok)
            note(pane, os::worded("Not everything could be deleted from the {bin} (in use, or no access)"), 6000);
        refresh(pane);
    };
}

// bin::none_for(), asked off the frame thread and waited for a moment only:
// it asks the disk (the folder's own place, the folders above it, the volume's
// top), and the Delete key pressed in a folder of a share that had stopped
// answering held the whole window until it did. Not answered in time: taken
// as a volume with a bin -- the delete is then asked about as any other, and
// the job itself says so where the volume turns out to have none.
bool none_for_soon(const fx::PathStr& dir)
{
    if (fx::kDrivePaths)
        return bin::none_for(dir);   // (Windows': every drive's answer is the same, with nothing asked of the disk)
    struct Ask
    {
        std::mutex              m;
        std::condition_variable cv;
        bool                    done = false, none = false;
    };
    auto a = std::make_shared<Ask>();
    work::run("bridge: none_for_soon", [a, dir] {
        const bool none = bin::none_for(dir);
        {
            std::lock_guard<std::mutex> g(a->m);
            a->none = none;
            a->done = true;
        }
        a->cv.notify_all();
    });
    std::unique_lock<std::mutex> lock(a->m);
    a->cv.wait_for(lock, std::chrono::milliseconds(300), [&] { return a->done; });
    return a->done && a->none;
}

bool no_bin(int pane)
{
    Pane* p = find(pane);
    return p && os::caps().trash && !shellfolder::is_shell(p->path) && none_for_soon(p->path);
}

bool no_bin_at(const std::string& path)
{
    const fx::PathStr w = widen(path);
    return os::caps().trash && !shellfolder::is_shell(w) && none_for_soon(parent_of(w));
}

void remove_held(int pane, bool permanent)
{
    Pane* p = find(pane);
    if (!p || p->remove_held.empty())
        return;
    std::vector<fx::PathStr> paths;
    paths.swap(p->remove_held);
    if (bin::is_top(p->path)) {
        bin::purge(paths, purged(pane));
        return;
    }
    if (!bin::in_bin(p->path) && !can_make_in(p->path)) {
        cant_change(pane);
        return;
    }
    remove_these(pane, paths, permanent || bin::in_bin(p->path));
}

std::string name_of_row(int pane, int row)
{
    Pane* p = find(pane);
    if (!p || row < 0 || row >= (int)p->order.size())
        return std::string();
    const Listing& l = shown(*p);
    const Entry&   e = l.entries[p->order[(size_t)row]];
    return narrow(l.name(e), e.len);
}

std::string shown_name_of_row(int pane, int row)
{
    Pane* p = find(pane);
    if (!p || row < 0 || row >= (int)p->order.size())
        return std::string();
    const Listing& l = shown(*p);
    const Entry&   e = l.entries[p->order[(size_t)row]];
    return narrow(l.name(e), !Listing::is_dir(e) && e.ext > 0 && e.ext < e.len && !g_show_ext ? e.ext : e.len);
}

void set_deep(int pane, bool deep)
{
    Pane* p = find(pane);
    if (!p || p->deep == deep)
        return;
    p->deep    = deep;
    p->st.deep = deep;
    start_watch(*p);   // the subtree, by path, only while it is on
    if (!p->filter.empty())
        show(*p);
}

void set_partial(int pane, bool partial)
{
    Pane* p = find(pane);
    if (!p || p->partial == partial)
        return;
    p->partial    = partial;
    p->st.partial = partial;
    if (!p->filter.empty())
        show(*p);
}

void set_rank(int pane, bool rank)
{
    Pane* p = find(pane);
    if (!p || p->rank == rank)
        return;
    p->rank    = rank;
    p->st.rank = rank;
    if (p->filter.empty())
        return;
    if (deep_view(*p)) {
        if (!p->st.walking)
            order_found(*p, true);   // while walking, the finds keep coming in arrival order
        return;
    }
    show(*p);
}

// ---- file operations -------------------------------------------------------------

namespace {

std::vector<fx::PathStr> paths_of(const Pane& p, const std::vector<int>& rows)
{
    std::vector<fx::PathStr>  out;
    const Listing&            l = shown(p);
    out.reserve(rows.size());
    for (int row : rows)
        if (row >= 0 && row < (int)p.order.size())
            out.push_back(entry_path(p, l, p.order[(size_t)row]));
    return out;
}

// Something changed on disk: a watched window sees it by its watch; one that
// is not watched (a place the shell shows, a share that cannot be watched)
// reads its folder again and compares.
void reread_unwatched()
{
    for (auto& it : g_panes)
        if (!it.second->closed && !it.second->watcher)
            resync(*it.second);
}

// After an operation in `pane`: the cursor goes to `name` there, once the
// list has it.
// `full`: its whole path, when known (the search's results hold one name in many folders).
ops::Done after(int pane, fx::PathStr name, bool then_rename, fx::PathStr full = fx::PathStr())
{
    return [pane, name, then_rename, full](bool ok) {
        if (Pane* p = find(pane)) {
            if (ok && !name.empty()) {
                p->want_name   = name;
                p->want_path   = full;
                p->want_rename = then_rename;
                p->want_timed  = true;
                p->want_due    = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                try_focus(*p);
            }
        }
        reread_unwatched();
    };
}

fx::PathStr leaf_name(const fx::PathStr& path)
{
    const size_t cut = path.find_last_of(fx::kSep);
    return cut == fx::PathStr::npos ? path : path.substr(cut + 1);
}

// A rename, on the journal once it worked; the cursor follows it.
void rename_to(int pane, const fx::PathStr& path, const fx::PathStr& name)
{
    const fx::PathStr dir  = parent_of(path);
    const fx::PathStr  to   = join(dir, name.data(), (int)name.size());
    const ops::Done    then = after(pane, name, false, to);
    ops::rename(path, name, [path, to, then](bool ok) {
        if (ok) {
            journal::Step s;
            s.what = journal::What::Rename;
            s.pairs.push_back({ path, to, {} });
            journal::add(std::move(s));
            // A rename refused a moment ago is no longer what there is to say
            // (its note stood on, in red, beside the item now renamed).
            for (auto& it : g_panes)
                if (it.second->st.note.compare(0, 12, "Not renamed:") == 0)
                    note(it.first, std::string(), 0);
        }
        then(ok);
        if (ok)
            item_renamed(path, to);   // a window in it goes with it (after `then`: its item wins)
    });
}

// What a search of the subfolders found (Pane.found) is not watched: the
// entries an operation took away (`gone`, and what was inside a folder of
// them) go from every pane's results once they are gone from the disk -- a
// cancelled or failed one stays.
void drop_found(Pane& p, const std::vector<uint32_t>& which);

void prune_found(const std::vector<fx::PathStr>& gone)
{
    if (gone.empty())
        return;
    // Each pane's results that are those paths or under them; then, off the
    // frame thread, which of them are really gone from the disk (one question
    // each: thousands of them under a deleted folder held the window, and on a
    // share each answer takes a while); then those are taken out.
    std::unordered_set<fx::PathStr> set;
    for (const fx::PathStr& g : gone)
        set.insert(folded(g));
    for (auto& it : g_panes) {
        Pane& p = *it.second;
        if (p.closed || !p.found || p.found->entries.empty())
            continue;
        const Listing& l = *p.found;
        // The results' folders first (few), each against the set with the
        // folders above it; then the entries, by their folder's answer.
        std::vector<int8_t> dir_hit(l.under.size(), -1);   // -1 not asked, 0 no, 1 inside something gone
        const fx::PathStr   root = folded(l.dir.empty() ? p.path : l.dir);
        auto under_gone = [&](uint32_t u) {
            if (dir_hit[u] >= 0)
                return dir_hit[u] == 1;
            fx::PathStr f = root;
            if (!l.under[u].empty()) {
                if (f.back() != fx::kSep)
                    f += fx::kSep;
                fx::PathStr sub = l.under[u];
                fold(sub);
                f += sub;
            }
            bool hit = set.count(f) != 0;
            // (Down to the shortest folder there is: "C:\x" where roots are drives, "/x" on one tree.)
            const size_t least = fx::kDrivePaths ? 2 : 0;
            for (size_t cut = f.find_last_of(fx::kSep); !hit && cut != fx::PathStr::npos && cut > least;
                 cut = f.find_last_of(fx::kSep, cut - 1))
                hit = set.count(f.substr(0, cut)) != 0;
            dir_hit[u] = hit ? 1 : 0;
            return hit;
        };
        // The results that are one of the paths themselves: looked up by their
        // path under the folder in the results' index (it was every result's
        // path made and folded, on the frame thread, at every delete).
        std::vector<uint8_t> hit(l.entries.size(), 0);
        ensure_found_index(p);
        const fx::PathStr prefix = !root.empty() && root.back() == fx::kSep ? root : root + fx::kSep;
        for (const fx::PathStr& g : set)
            if (g.size() > prefix.size() && g.compare(0, prefix.size(), prefix) == 0) {
                const auto at = p.found_at.find(g.substr(prefix.size()));
                if (at != p.found_at.end() && at->second < hit.size())
                    hit[at->second] = 1;
            }
        // ...and those in a folder that is one of them, or under one: a test of
        // a number for each, the folders' answers made once each.
        std::vector<uint32_t>     maybe;
        std::vector<fx::PathStr>  paths;
        for (uint32_t i = 0; i < (uint32_t)l.entries.size(); ++i) {
            if (l.entries[i].flags & kGone)
                continue;
            if (!hit[i] && !(i < l.in.size() && l.in[i] < l.under.size() && under_gone(l.in[i])))
                continue;
            maybe.push_back(i);
            paths.push_back(entry_path(p, l, i));
        }
        if (maybe.empty())
            continue;
        const int                      id    = p.id;
        const uint32_t                 gen   = p.walk_gen;
        const std::shared_ptr<Listing> found = p.found;
        work::run("bridge: prune_found", [id, gen, found, maybe, paths] {
            auto out = std::make_shared<std::vector<uint32_t>>();
            for (size_t k = 0; k < maybe.size(); ++k)
                if (os::attrs(long_path(paths[k])) == os::kAttrNone)
                    out->push_back(maybe[k]);
            if (out->empty())
                return;
            dil::post([id, gen, found, out] {
                Pane* q = find(id);
                if (q && !q->closed && q->walk_gen == gen && q->found == found)
                    drop_found(*q, *out);
            });
        });
    }
}

// Results `which` (entries of p.found) gone from the disk: taken out of the
// list and of what was found, rows going as notices so the selection stays.
void drop_found(Pane& p, const std::vector<uint32_t>& which)
{
    forget_walks(p);   // (those kept still hold what is gone)
    Listing& l = *p.found;
    std::vector<uint32_t> idx;
    for (uint32_t i : which)
        if (i < l.entries.size() && !(l.entries[i].flags & kGone)) {
            l.entries[i].flags |= kGone;
            idx.push_back(i);
        }
    if (idx.empty())
        return;
    for (uint32_t i : idx)
        count_out(l, l.entries[i]);
    drop_found_index(p);
    if (deep_view(p))
        remove_found_rows(p);
    say_counts(p);
}


void remove_these(int pane, const std::vector<fx::PathStr>& paths, bool permanent)
{
    if (paths.empty())
        return;
    jobs::Request r;
    r.kind = permanent ? jobs::Kind::Delete : jobs::Kind::Recycle;
    r.pane = pane;
    for (const fx::PathStr& p : paths) {
        jobs::Item it;
        it.src = p;
        r.items.push_back(it);
    }
    r.done = [paths](bool) {
        reread_unwatched();
        prune_found(paths);
    };
    jobs::submit(std::move(r));
}

bool is_within(const fx::PathStr& path, const fx::PathStr& folder) { return path_within(path, folder); }

// Copies or moves `paths` into `dest`: a job, queued with others on its disks.
void transfer_into(int pane, const std::vector<fx::PathStr>& paths, const fx::PathStr& dest, bool move,
                   std::function<void(bool)> then, bool restoring = false)
{
    if (paths.empty() || dest.empty())
        return;
    // Nothing goes into the bin this way, and nothing comes out but a restore.
    // Said (a drop from Explorer's Recycle Bin onto a phone's folder did
    // nothing, and said nothing), and `then` told it did not go.
    bool from_bin = false;
    if (!restoring)
        for (const fx::PathStr& p : paths)
            from_bin = from_bin || bin::in_bin(p);
    if (bin::in_bin(dest) || from_bin) {
        note(pane, os::worded(from_bin ? "Items in the {bin} are not copied or moved: restore them first"
                            : "Nothing is copied or moved into the {bin}: delete it instead"), 5000);
        if (then)
            then(false);
        return;
    }
    // A folder into itself or one of its own folders: refused here, said in
    // the window (the job scanned it, counted its bytes, and then the shell's
    // engine refused it with a dialog of its own).
    for (const fx::PathStr& p : paths)
        if (is_within(dest, p)) {
            const size_t cut  = p.find_last_of(fx::kSep);
            const fx::PathStr name = cut == fx::PathStr::npos ? p : p.substr(cut + 1);
            note(pane, "\"" + narrow(name) + "\" cannot go into itself, nor into a folder inside it", 6000);
            if (then)
                then(false);
            return;
        }
    jobs::Request r;
    r.kind = move ? jobs::Kind::Move : jobs::Kind::Copy;
    r.pane = pane;
    for (const fx::PathStr& p : paths) {
        jobs::Item it;
        it.src      = p;
        it.dest_dir = dest;
        r.items.push_back(it);
    }
    r.done = [then](bool ok) {
        if (then)
            then(ok);
        reread_unwatched();
    };
    jobs::submit(std::move(r));
}

// A folder the file system has: not a place the shell shows, not a drive's root.
bool plain_folder(const fx::PathStr& path)
{
    return !path.empty() && !shellfolder::is_shell(path) && !is_root(path);
}

// A phone's items being pasted onto a disk: when another program's paste
// already copied them whole into the temp folder, those copies are the
// sources (a local copy, not the phone read again). Not for a cut (the
// phone's own items are to go) nor into a phone's folder.
void use_copied(std::vector<fx::PathStr>& paths, bool cut, const fx::PathStr& dest)
{
    if (cut || paths.empty() || !mtp::is_mtp(paths[0]) || mtp::is_mtp(dest))
        return;
    std::vector<fx::PathStr> copies;
    if (devclip::copied_files(copies))
        paths = std::move(copies);
}

// A folder of a phone or camera that holds items: one of its storages or
// under one (not the device itself, whose entries are its storages).
bool device_folder(const fx::PathStr& path)
{
    mtp::Where w;
    return mtp::is_mtp(path) && mtp::split(path, w) && w.storage != 0;
}

} // namespace

void new_item(int pane, bool folder)
{
    Pane* p = find(pane);
    if (!p)
        return;
    // (The buttons and keys are off there, PaneState.canMake; the palette's
    // actions are not, and did nothing without a word.)
    if (!can_make_in(p->path)) {
        note(pane, "Nothing can be made here", 4000);
        return;
    }
    fx::PathStr stem = widen(cfg::s(folder ? "ops.newFolder" : "ops.newFile")), ext;
    if (stem.empty())
        stem = folder ? FX_T("New folder") : FX_T("New file.txt");
    const size_t dot = folder ? fx::PathStr::npos : stem.find_last_of(FX_T('.'));
    if (dot != fx::PathStr::npos && dot > 0) {
        ext = stem.substr(dot);
        stem.erase(dot);
    }
    const fx::PathStr dir = p->path;
    dil::log_info("filo", "new %s asked in %s", folder ? "folder" : "file", narrow(dir).c_str());
    ops::new_free_item(dir, stem, ext, folder, [pane, dir, folder](bool ok, const fx::PathStr& name) {
        dil::log_info("filo", "new item %s: %s", narrow(name).c_str(), ok ? "made" : "failed");
        if (ok) {
            journal::Step s;
            s.what      = journal::What::NewItem;
            s.is_folder = folder;
            s.pairs.push_back({ fx::PathStr(), join(dir, name.data(), (int)name.size()), {} });
            journal::add(std::move(s));
        }
        // Its name typed in the window -- when it is still on that folder.
        const Pane* q = find(pane);
        after(pane, q && q->path == dir ? name : fx::PathStr(), true)(ok);
    });
}

void rename(int pane, int row, const std::string& new_name)
{
    Pane* p = find(pane);
    if (!p || row < 0 || row >= (int)p->order.size() || bin::in_bin(p->path))
        return;
    if (!can_make_in(p->path)) {
        cant_change(pane);   // a drive of This PC: its label, through the shell, was journaled as a rename to a bare name
        return;
    }
    fx::PathStr name = widen(new_name);
    while (!name.empty() && (name.back() == FX_T(' ') || name.back() == FX_T('.')))
        name.pop_back();
    // What the list shows: the folder's listing, or what a search of the
    // subfolders found (the row is one of *its* entries -- read from the
    // folder's own listing, it was another entry or none at all).
    const Listing& l = shown(*p);
    if (p->order[(size_t)row] >= l.entries.size())
        return;
    const Entry&   e = l.entries[p->order[(size_t)row]];
    // Typed without its extension when they are not shown: it keeps the one it has.
    if (!name.empty() && !Listing::is_dir(e) && e.ext > 0 && e.ext < e.len && !g_show_ext)
        name.append(l.name(e) + e.ext, (size_t)(e.len - e.ext));
    if (name.empty() || name == fx::PathStr(l.name(e), e.len))
        return;
    // Said: the editor closed, the name stayed, and nothing told why. (A
    // device's name -- "nul", "COM1.txt" -- and a control character pasted
    // in went to the shell's engine, which put up an error box of its own;
    // batch rename refused them in its list. A phone takes a device's name.)
    const std::string why = bad_name_why(name, !mtp::is_mtp(p->path));
    if (!why.empty()) {
        note(pane, "Not renamed: " + why, 6000);
        return;
    }
    rename_to(pane, paths_of(*p, { row })[0], name);
}

void remove(int pane, const std::vector<int>& rows, bool permanent)
{
    Pane* p = find(pane);
    if (!p || rows.empty())
        return;
    // In the bin, for good: its entries through the bin (their records go
    // too), what is inside a deleted folder straight off the disk.
    if (bin::is_top(p->path)) {
        bin::purge(paths_of(*p, rows), purged(pane));
        return;
    }
    if (bin::in_bin(p->path))
        permanent = true;
    else if (!can_make_in(p->path)) {
        cant_change(pane);   // (a drive of This PC went to the Recycle Bin's job)
        return;
    }
    remove_these(pane, paths_of(*p, rows), permanent);
}

void copy(int pane, const std::vector<int>& rows, bool cut)
{
    Pane* p = find(pane);
    if (!p || rows.empty() || bin::in_bin(p->path))
        return;
    // A drive, a share or a device's storage is copied, never cut (moved).
    if (cut && !can_make_in(p->path)) {
        cant_change(pane);
        return;
    }
    clip_these(paths_of(*p, rows), cut);
}

// Escape after a cut (as Explorer): nothing is cut any longer, the rows are
// drawn as they were, and the clipboard -- while it still holds what was cut
// -- is emptied, so a later Paste does not move them after all.
void cancel_cut()
{
    if (g_cut.empty())
        return;
    if (ops::clip_serial() == g_cut_serial)
        ops::clip_clear();
    g_cut.clear();
    cut_changed();
}

void restore(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || rows.empty())
        return;
    const std::vector<fx::PathStr> paths = paths_of(*p, rows);
    if (bin::is_top(p->path)) {
        bin::restore(paths, [pane](bool) { refresh(pane); });
        return;
    }
    if (!bin::in_bin(p->path))
        return;
    // Inside a deleted folder: each item back to where the folder was, at its
    // place inside it, the folders on the way made; the rest stays in the bin.
    // A clash is the copy engine's usual question.
    std::map<fx::PathStr, std::vector<fx::PathStr>>   by_dest;
    std::unordered_map<fx::PathStr, fx::PathStr>      origins;   // a bin entry -> where it was (its record is read once)
    // One whose record cannot be read is left out and said; the others are
    // still restored (the first such item stopped the whole restore).
    size_t unknown = 0;
    for (const fx::PathStr& path : paths) {
        const fx::PathStr  entry = bin::entry_of(path);
        fx::PathStr        from;
        if (!entry.empty()) {
            const auto known = origins.find(entry);
            from = known != origins.end() ? known->second : (origins[entry] = bin::original_of(entry));
        }
        if (from.empty()) {
            ++unknown;
            continue;
        }
        const fx::PathStr to = from + path.substr(entry.size());
        by_dest[parent_of(to)].push_back(path);
    }
    if (unknown > 0)
        note(pane, unknown == paths.size()
                       ? std::string("Where it was deleted from is not known: nothing was restored")
                       : (unknown == 1 ? std::string("1 item was") : std::to_string(unknown) + " items were") +
                             os::worded(" left in the {bin}: where it was deleted from is not known"),
             6000);
    // The folders on the way are made off the frame thread (the place it was
    // deleted from may be a share that answers after seconds), each noted when
    // it was not there; a restore that does not finish (cancelled, failed)
    // takes those away again while they are still empty -- they stayed, empty.
    for (auto& d : by_dest) {
        const fx::PathStr               dest  = d.first;
        const std::vector<fx::PathStr>  items = d.second;
        work::run("bridge: restore", [pane, dest, items] {
            std::vector<fx::PathStr> made;    // deepest first
            for (fx::PathStr f = dest; !f.empty(); f = parent_of(f)) {
                if (os::attrs(long_path(f)) != os::kAttrNone)
                    break;
                made.push_back(f);
                if (is_root(f))
                    break;
            }
            const bool ok = make_folders(dest);
            dil::post([pane, dest, items, made, ok] {
                if (!ok) {
                    note(pane, "Could not make " + narrow(dest), 4000);
                    return;
                }
                transfer_into(pane, items, dest, true, [made](bool done) {
                    if (done || made.empty())
                        return;
                    work::run("bridge: restore", [made] {
                        for (const fx::PathStr& f : made)    // (only an empty folder goes)
                            if (!os::remove_dir(long_path(f)))
                                break;
                    });
                }, true);
            });
        });
    }
}

void restore_whole(int pane)
{
    Pane* p = find(pane);
    if (!p || bin::is_top(p->path) || !bin::in_bin(p->path))
        return;
    // The deleted folder the window is in (or is): put back whole by the bin,
    // and the window goes back to the bin, the folder shown being gone.
    const fx::PathStr entry = bin::entry_of(p->path + FX_SEP FX_T("_"));
    if (entry.empty())
        return;
    // Out of the folder first: the window's watch holds a handle inside it,
    // and Windows will not move a folder while one is open. The watch thread
    // lets go a moment later: the restore waits for the folder shown to be free.
    const fx::PathStr shown_dir = p->path;
    go(pane, narrow(fx::PathStr(shellfolder::kRecycleBin)));
    bin::restore({ entry }, [pane](bool ok) {
        if (!ok)
            note(pane, "The folder was not restored", 4000);
        refresh(pane);
    }, long_path(shown_dir));
}

void empty_bin(int pane)
{
    Pane* p = find(pane);
    if (!p || !bin::is_top(p->path))
        return;
    bin::empty([pane](bool ok) {
        if (!ok)
            note(pane, os::worded("The {bin} could not be emptied completely (an item in use, or no access)"), 6000);
        refresh(pane);
    });
}

// ---- drag and drop (src/dnd.h) ------------------------------------------------------

void set_window(int pane, const void* window)
{
    if (Pane* p = find(pane))
        p->window = window;
}

int pane_of_window(const void* window)
{
    if (!window)
        return 0;
    for (auto& it : g_panes)
        if (!it.second->closed && it.second->window == window)
            return it.first;
    return 0;
}

// (The pane's `window` is the WindowState its list is shown in, by
// dil::window_of_hook(): see ui/browser.dil tellWindow().)
const dil::Item* window_item(int pane)
{
    const Pane* p = find(pane);
    if (!p || p->closed || !p->window)
        return nullptr;
    return dil::windows::item_of(static_cast<const dil::WindowState*>(p->window));
}

const dil::Item* front_window_item()
{
    if (const dil::Item* w = window_item(g_front))
        return w;
    for (const auto& it : g_panes)
        if (const dil::Item* w = window_item(it.first))
            return w;
    return nullptr;
}

void drag_enter(int pane)
{
    // Until the window says what is under the drag: its folder.
    if (Pane* p = find(pane)) {
        p->drop_to     = p->path == shellfolder::kThisPC || p->path == shellfolder::kOverview || bin::in_bin(p->path) ||
                                 is_server(p->path)
                             ? fx::PathStr() : p->path;
        p->st.dragging = true;
    }
}

void drag_at(int pane, float x, float y)
{
    Pane* p = find(pane);
    if (!p || (p->st.dragX == x && p->st.dragY == y && p->st.dragSerial != 0))
        return;
    p->st.dragX = x;
    p->st.dragY = y;
    ++p->st.dragSerial;
    dil::post([] {});   // a frame, for the window to answer in
}

void drag_on(int pane, int zone, int row)
{
    Pane* p = find(pane);
    if (!p)
        return;
    fx::PathStr  to;
    int          list_row = -1, tree_row = -1;
    if (zone == 1) {
        // A folder's row takes it into that folder; anywhere else, the folder shown.
        if (row >= 0 && row < (int)p->order.size() && row_is_folder(pane, row)) {
            to       = paths_of(*p, { row })[0];
            list_row = row;
        } else if (p->path != shellfolder::kThisPC && p->path != shellfolder::kOverview && !is_server(p->path))
            to = p->path;
    } else if (zone == 2) {
        to       = widen(tree::path_of(pane, row));
        tree_row = to.empty() ? -1 : row;
    } else if (zone == 3 && p->path == shellfolder::kOverview) {
        // A drive tile: into that drive's root (a phone's storage too). The
        // tile lit is said as dropRow (the list's rows are not shown there).
        if (row >= 0 && row < (int)g_drives.rows().size()) {
            to       = widen(g_drives.rows()[(size_t)row].root);
            list_row = row;
        }
    }
    // Nothing is dropped into the bin's list (the tree's Recycle Bin row still
    // takes a drop: that is deleting, from wherever the drag came).
    if (zone == 1 && bin::in_bin(p->path)) {
        to.clear();
        list_row = -1;
    }
    // Over the Pinned heading: the folders dragged are pinned, not copied.
    p->drop_pin = zone == 2 && tree::is_heading(pane, row, "Pinned");
    if (p->drop_pin)
        tree_row = row;
    // FILO_TRACE_DRAG=1: what the window says is under a drag, in the log.
    static const bool trace = os::env_set(FX_T("FILO_TRACE_DRAG"));
    if (trace)
        dil::log_info("filo", "drag on: zone %d row %d at %.0f,%.0f -> %s", zone, row, p->st.dragX, p->st.dragY, narrow(to).c_str());
    p->drop_to     = to;
    p->st.dropRow  = list_row;
    p->st.dropTree = tree_row;
    // What a drop here would do with no key held, for the window's DropArea to
    // say (the pointer shows it, and the program dragged from is told): a
    // move within a volume, a copy to another -- drop_here()'s rule. Known for
    // rows of Filo's own and where the desktop says what another program's
    // drag carries before it is let go (dil::external_drag_files(): Wayland).
    // The volumes are asked once for a place, not at every move.
    int act = 0;
    if (!to.empty() && !p->drop_pin && !bin::is_top(to)) {
        static fx::PathStr s_to, s_first;
        static int         s_act = 0;
        const std::vector<std::string> theirs = dil::external_drag_files();
        const fx::PathStr first = !theirs.empty() ? widen(theirs[0]) : !g_dragged.empty() ? g_dragged[0] : fx::PathStr();
        if (!first.empty()) {
            if (s_to != to || s_first != first) {
                s_to    = to;
                s_first = first;
                s_act   = disks::same_volume(first, to) ? 2 : 1;
            }
            act = s_act;
        }
    }
    p->st.dropAct = act;
}

bool drop_pins(int pane)
{
    Pane* p = find(pane);
    return p && p->drop_pin;
}

void pin_folders(const std::vector<fx::PathStr>& paths)
{
    // Which are folders, asked off the frame thread: this runs inside the
    // drop, and a share gone away held Filo and the program dragged from.
    work::run("bridge: pin_folders", [paths] {
        std::vector<fx::PathStr> dirs;
        for (const fx::PathStr& f : paths) {
            const uint32_t a = os::attrs(long_path(f));
            if (a != os::kAttrNone && (a & os::kAttrDir))
                dirs.push_back(f);
        }
        if (dirs.empty())
            return;
        dil::post([dirs] {
            bool any = false;
            for (const fx::PathStr& f : dirs)
                if (!session::is_pinned(f)) {
                    session::pin_at(f, -1);
                    any = true;
                }
            if (any)
                pins_said();
        });
    });
}

void move_pin(int pane, int row, int by)
{
    const int from = tree::pin_of(pane, row);
    if (from < 0)
        return;
    session::move_pin(from, std::max(0, from + by));
    pins_said();
}

void move_pin_over(int pane, int row, int over_row)
{
    // By the pin the pointer is over (tree::pin_drop), not by rows moved: an
    // opened pin's subfolders counted as places, and the pin went elsewhere
    // than the line showed.
    const int from = tree::pin_of(pane, row);
    int       line = -1;
    bool      below = false;
    const int to   = tree::pin_drop(pane, row, over_row, line, below);
    if (from < 0 || to < 0 || to == from)
        return;
    session::move_pin(from, to);
    pins_said();
}

int pin_line(int pane, int row, int over_row)
{
    int  line  = -1;
    bool below = false;
    if (tree::pin_drop(pane, row, over_row, line, below) < 0 || line < 0)
        return -1;
    return line * 2 + (below ? 1 : 0);
}

int pin_of_row(int pane, int row) { return tree::pin_of(pane, row); }

int pin_count() { return (int)session::pins().size(); }

void drag_left(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    p->drop_to.clear();
    p->drop_pin    = false;
    p->st.dragging = false;
    p->st.dropAct  = 0;
    p->st.dropRow  = -1;
    p->st.dropTree = -1;
}

fx::PathStr drop_path(int pane)
{
    Pane* p = find(pane);
    return p ? p->drop_to : fx::PathStr();
}

bool start_drag(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || rows.empty() || bin::in_bin(p->path))
        return false;
    size_t     missing = 0;
    // (Whether a folder is among them, as the list has it: the tree's Pinned
    // heading asks, and the disk was asked about every item for that.)
    bool           has_folder = false;
    const Listing& l          = shown(*p);
    for (size_t i = 0; i < rows.size() && !has_folder; ++i)
        has_folder = rows[i] >= 0 && rows[i] < (int)p->order.size() && Listing::is_dir(l.entries[p->order[(size_t)rows[i]]]);
    // (Where a drop comes back through the window's DropArea, it says nothing
    // of what is dragged: the rows taken out are kept for drop_here().)
    if (os::caps().dilDrops)
        g_dragged = paths_of(*p, rows);
    const bool ok = dnd::start_drag(paths_of(*p, rows), p->path, &missing, has_folder);
    if (missing > 0)
        note(pane, missing == 1 ? std::string("Not dragged: one selected item is no longer there")
                                : "Not dragged: " + std::to_string(missing) + " selected items are no longer there",
             5000);
    dil::log_info("filo", "drag out: %d item(s) from row %d, %s", (int)rows.size(), rows[0], ok ? "started" : "not started");
    return ok;
}

bool run_command(int pane, int command, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p)
        return false;
    // A program cannot open a device's paths.
    if (mtp::is_mtp(p->path)) {
        note(pane, "Your commands work on disks only, not on a phone or camera", 5000);
        return false;
    }
    const Listing&            l     = shown(*p);
    const std::vector<fx::PathStr>  paths = paths_of(*p, rows);
    std::vector<bool>         folders;
    for (int row : rows)
        if (row >= 0 && row < (int)p->order.size())
            folders.push_back(Listing::is_dir(l.entries[p->order[(size_t)row]]));
    return commands::run(pane, command, paths, folders, p->path);
}

// ---- the context menu's own entries, and the shell's menu ------------------------

bool row_is_folder(int pane, int row)
{
    Pane* p = find(pane);
    if (!p || row < 0 || row >= (int)p->order.size())
        return false;
    return Listing::is_dir(shown(*p).entries[p->order[(size_t)row]]);
}

void open_in_new_window(int pane, int row)
{
    Pane* p = find(pane);
    if (!p || !row_is_folder(pane, row))
        return;
    request_window_from(pane, narrow(paths_of(*p, { row })[0]));
}

void copy_paths(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p)
        return;
    // A device's items as shown ("Pixel 8\DCIM\a.jpg"): what can be typed back.
    auto shown_path = [](const fx::PathStr& path) { return mtp::is_mtp(path) ? mtp::display(path) : path; };
    fx::PathStr text;
    for (const fx::PathStr& path : paths_of(*p, rows)) {
        if (!text.empty())
            text += FX_T("\r\n");
        text += shown_path(path);
    }
    // No row: the folder's own path.
    if (!shell::copy_text(text.empty() ? shown_path(p->path) : text))
        note(pane, "Could not copy: another program is holding the clipboard", 4000);
}

bool row_has_hash(int pane, int row)
{
    const Pane* p = find(pane);
    if (!p || row < 0 || row >= (int)p->order.size() || deep_view(*p))
        return false;
    const uint32_t at = p->order[(size_t)row];
    return p->hash_algo_shown == hash_algo(*p) && at < p->listing->hashes.size() && p->listing->hashes[at].size() > 1;
}

void compute_hashes(int pane, const std::vector<int>& rows, bool open)
{
    Pane* p = find(pane);
    if (!p || p->closed || hash_algo(*p) < 0 || deep_view(*p))
        return;
    if (!hash_here(*p)) {
        note(pane, os::worded("Hashes are not worked out on this kind of {drive} (Settings, File list)"), 5000);
        return;
    }
    Listing& l = writable(*p);
    if (l.hashes.size() < l.entries.size())
        l.hashes.resize(l.entries.size());
    int n = 0;
    for (int row : rows) {
        if (row < 0 || row >= (int)p->order.size())
            continue;
        const uint32_t at = p->order[(size_t)row];
        const Entry&   e  = l.entries[at];
        if (Listing::is_dir(e) || l.hashes[at].size() > 1)
            continue;
        l.hashes[at].clear();   // ("-" or "!": tried again)
        const fx::PathStr name(l.name(e), e.len);
        p->hash_forced.insert(name);
        if (open)
            p->hash_open = name;
        ++n;
    }
    if (n > 1)
        note(pane, "Hashing " + std::to_string(n) + " files...", 3000);
    p->hash_full = true;   // (the forced ones are asked as part of a whole ask)
    hash_view(*p);
}

void copy_hashes(int pane, const std::vector<int>& rows, bool names)
{
    Pane* p = find(pane);
    if (!p || p->closed)
        return;
    int algo = hash_algo(*p);
    if (algo < 0)
        algo = cfg::i("hashes.algorithm");
    if (algo < 0 || algo >= hashes::kAlgos)
        algo = 0;
    const Listing&           l = shown(*p);
    std::vector<hashes::Job> jobs;
    std::vector<std::string> shown_names;
    for (int row : rows) {
        if (row < 0 || row >= (int)p->order.size())
            continue;
        const uint32_t at = p->order[(size_t)row];
        const Entry&   e  = l.entries[at];
        if (Listing::is_dir(e))
            continue;
        jobs.push_back(hashes::Job{ entry_path(*p, l, at), e.size, e.mtime });
        shown_names.push_back(narrow(l.name(e), e.len));
    }
    if (jobs.empty())
        return;
    const size_t count = jobs.size();
    const int    id    = pane;
    stop_hash_copy(*p);   // (pressed again: the one before stops, it would only copy over this one)
    // Read for a while (a large file, a network share): what the user copied
    // meanwhile is not written over -- the hashes are kept, and Copy hash
    // again copies them at once.
    const uint32_t seq = os::clip_serial();
    auto        async = std::make_shared<bool>(false);
    // Those kept are taken at once; the rest read (whatever their size).
    auto ctl = hashes::many(std::move(jobs), algo, [id, algo, names, count, shown_names, seq, async](std::vector<std::string> digests) {
        if (Pane* q = find(id)) {
            q->hash_copy.reset();
            q->hash_copy_tick.cancel();
            q->st.hashCopying = false;
        }
        if (*async && os::clip_serial() != seq) {
            note(id, "The hashes are worked out, but something else was copied meanwhile: Copy hash again to copy them", 6000);
            if (Pane* q = find(id))
                hash_soon(*q);
            return;
        }
        std::string text;
        size_t      failed = 0;
        for (size_t i = 0; i < digests.size(); ++i) {
            if (digests[i].empty()) {
                ++failed;
                continue;
            }
            const std::string h = hashes::hex(digests[i]);
            if (!text.empty())
                text += "\r\n";
            // As sfv files (CRC-32) and md5sum / sha1sum / sha256sum write them.
            text += !names ? h : algo == hashes::Crc32 ? shown_names[i] + " " + h : h + "  " + shown_names[i];
        }
        if (!text.empty())
            hashes::copy(text);
        const std::string algo_name = algo == hashes::Crc32 ? "CRC-32" : algo == hashes::Md5 ? "MD5" : algo == hashes::Sha1 ? "SHA-1" : "SHA-256";
        note(id,
             failed == count ? std::string("The file could not be read")
             : "Copied the " + algo_name + (count == 1 ? std::string()
                                              : count - failed == 1 ? std::string(" of 1 file")
                                                                    : " of " + std::to_string(count - failed) + " files") +
                   (failed ? " (" + std::to_string(failed) + " could not be read)" : std::string()),
             4000);
        // What was read shows in the column too (kept: hash_view takes it).
        if (Pane* q = find(id))
            hash_soon(*q);
    });
    if (!ctl)
        return;   // all kept: copied already
    *async        = true;
    p->hash_copy  = ctl;
    p->st.hashCopying = true;
    // The note stays up while it reads (it went after 60 s, and the copy came
    // minutes later unsaid), and says how far it is; the status bar's Cancel stops it.
    const std::weak_ptr<hashes::Many> weak = ctl;
    // (Said again only when another file is done: every half second it wrote
    // over any other note of the window.)
    auto       said = std::make_shared<int>(-1);
    const auto say  = [id, count, weak, said] {
        const auto c = weak.lock();
        if (!c)
            return;
        const int done = c->files.load();
        if (done == *said)
            return;
        *said = done;
        note(id, count == 1 ? std::string("Hashing...")
                            : "Hashing " + std::to_string(count) + " files... (" + std::to_string(done) + " done)",
             0);
    };
    say();
    if (count > 1)
        p->hash_copy_tick = dil::every(500, say);
}

void cancel_hash_copy(int pane)
{
    Pane* p = find(pane);
    if (!p || !p->hash_copy)
        return;
    stop_hash_copy(*p);
    note(pane, "Copy hash cancelled", 3000);
    hash_soon(*p);   // (what was read is kept: the column shows it)
}

void open_hashes(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || rows.size() != 1 || rows[0] < 0 || rows[0] >= (int)p->order.size())
        return;
    const Listing& l  = shown(*p);
    const uint32_t at = p->order[(size_t)rows[0]];
    const Entry&   e  = l.entries[at];
    if (Listing::is_dir(e) || mtp::is_mtp(p->path))
        return;
    hashes::open(entry_path(*p, l, at), e.size, e.mtime, format_size(e.size) + " (" + format_size_as(e.size, 2) + " bytes)",
                 format_time(e.mtime));
}

void properties(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p)
        return;
    if (mtp::is_mtp(p->path)) {   // (Windows' sheet cannot show a device's item)
        note(pane, "Windows' Properties cannot show a phone's or camera's items", 4000);
        return;
    }
    // Every item selected, in one sheet (it was the first one's only).
    std::vector<fx::PathStr> paths = paths_of(*p, rows);
    if (paths.empty())
        paths.push_back(p->path);
    shell::properties(paths, [pane](size_t lost) {
        note(pane, lost == 1 ? std::string("One selected item is no longer there: the properties show the rest")
                             : std::to_string(lost) + " selected items are no longer there: the properties show the rest",
             6000);
    });
}

std::string path_of_row(int pane, int row)
{
    Pane* p = find(pane);
    if (!p || row < 0 || row >= (int)p->order.size())
        return std::string();
    return narrow(paths_of(*p, { row })[0]);
}

int row_of_path(int pane, const std::string& path, int hint)
{
    Pane* p = find(pane);
    if (!p || path.empty())
        return -1;
    const fx::PathStr  want = widen(path);
    const Listing&     l    = shown(*p);
    auto is = [&](int row) {
        return row >= 0 && row < (int)p->order.size() && p->order[(size_t)row] < l.entries.size() &&
               os::same_text(entry_path(*p, l, p->order[(size_t)row]).c_str(), -1, want.c_str(), -1);
    };
    if (is(hint))
        return hint;
    // The rows moved since (something came or went above it): found by its
    // name first, its whole path only for the rows of that name.
    const size_t       cut  = want.find_last_of(fx::kSep);
    const fx::PathStr name = cut == fx::PathStr::npos ? want : want.substr(cut + 1);
    for (int row = 0; row < (int)p->order.size(); ++row) {
        const Entry& e = l.entries[p->order[(size_t)row]];
        if (e.len == name.size() && same_name(l.name(e), e.len, name.data(), (int)name.size()) && is(row))
            return row;
    }
    return -1;
}

void rename_at(int pane, const std::string& path, int row, const std::string& new_name)
{
    const int now = row_of_path(pane, path, row);
    if (now >= 0)
        rename(pane, now, new_name);
}

void keep_for_jobs()
{
    g_background = true;
}

void show_jobs() { jobs::show(); }

void pin_row(int pane, int row)
{
    Pane* p = find(pane);
    if (!p || !row_is_folder(pane, row))
        return;
    session::toggle_pin(paths_of(*p, { row })[0]);
    pins_said();
}

// Said when the system could make no menu for the items.
std::function<void()> no_menu(int pane)
{
    // (Also when one of them is no longer there: no menu for part of them.)
    return [pane] { note(pane, "Windows has no menu for these items together (or one of them is no longer there)", 4000); };
}

void shell_menu(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p)
        return;
    shell::context_menu(paths_of(*p, rows), p->path, shift_down(), [] { reread_unwatched(); }, no_menu(pane));
}

// The programs the "Open with" submenu last listed (one menu is open at a time).
static std::vector<openwith::App> g_open_with;

std::vector<std::string> open_with_names(const std::string& path, bool folder)
{
    g_open_with.clear();
    std::vector<std::string> names;
    if (!os::caps().openWith || path.empty())
        return names;
    openwith::apps_for(widen(path), folder, g_open_with);
    for (const openwith::App& a : g_open_with) {
        std::string name;   // (a menu item's text: a name's '&' kept)
        for (const char c : a.name)
            name += c == '&' ? std::string("&&") : std::string(1, c);
        names.push_back(name);
    }
    return names;
}

// `paths` opened with `app` -- asked first (the window's "Open them all?",
// answered by open_held()) when they are more than the settings open unasked
// ("ops.openAskCount"; 0: never) and the program is started once for each:
// two thousand pictures were two thousand programs, at once and unasked.
// False when it was to start now and could not (said in the status line).
bool start_with(int pane, const openwith::App& app, const std::vector<fx::PathStr>& paths)
{
    Pane*     p    = find(pane);
    const int most = cfg::i("ops.openAskCount");
    if (p && most > 0 && (int)paths.size() > most && openwith::one_each(app.id)) {
        p->open_held.clear();
        p->open_with_held   = paths;
        p->open_with_app    = app;
        p->st.openAskWith   = app.name;
        p->st.openAskCount  = (int)paths.size();
        ++p->st.openAskSerial;
        return true;
    }
    std::string why;
    if (openwith::start(app.id, paths, why))
        return true;
    note(pane, "Could not start " + app.name + (why.empty() ? "" : ": " + why), 5000);
    return false;
}

void open_with(int pane, int index, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || index < 0 || (size_t)index >= g_open_with.size())
        return;
    const std::vector<fx::PathStr> paths = paths_of(*p, rows);
    if (paths.empty())
        return;
    const openwith::App app = g_open_with[(size_t)index];
    start_with(pane, app, paths);
}

// "Other application...": every program, the ones the filter leaves, and what is to be opened.
static std::vector<openwith::App> g_other_all, g_other_shown;
static std::vector<fx::PathStr>   g_other_paths;
static std::string                g_other_kind;
static int                        g_other_pane = -1;

void open_with_filter(const std::string& text)
{
    const auto low = [](std::string s) {
        for (char& c : s)
            if (c >= 'A' && c <= 'Z')
                c = (char)(c - 'A' + 'a');
        return s;
    };
    const std::string want = low(text);
    g_other_shown.clear();
    std::vector<std::string> names;
    for (const openwith::App& a : g_other_all)
        if (want.empty() || low(a.name).find(want) != std::string::npos) {
            g_other_shown.push_back(a);
            names.push_back(a.name);
        }
    ui::Apps::set_names(names);
}

void open_with_other(int pane, const std::vector<int>& rows, const std::string& path, bool folder)
{
    Pane* p = find(pane);
    if (!p || !os::caps().openWith)
        return;
    g_other_paths = paths_of(*p, rows);
    if (g_other_paths.empty())
        return;
    g_other_pane = pane;
    g_other_all.clear();
    openwith::all_apps(g_other_all);
    g_other_kind             = openwith::kind_of(widen(path), folder);
    const std::string called = openwith::kind_name(g_other_kind);
    const std::string first  = narrow(g_other_paths[0]);
    ui::Apps::set_file(g_other_paths.size() > 1 ? std::to_string(g_other_paths.size()) + " items"
                                                : first.substr(first.find_last_of('/') + 1));
    ui::Apps::set_kind(g_other_kind.empty() ? std::string()
                                            : called.empty() ? g_other_kind : called + " (" + g_other_kind + ")");
    open_with_filter(std::string());
    ui::Apps::set_openSerial(ui::Apps::openSerial() + 1);
}

bool open_with_pick(int index, bool always)
{
    if (index < 0 || (size_t)index >= g_other_shown.size() || g_other_paths.empty())
        return false;
    const openwith::App app = g_other_shown[(size_t)index];
    std::string         why;
    if (!start_with(g_other_pane, app, g_other_paths))
        return false;
    if (always && !g_other_kind.empty() && !openwith::set_default(g_other_kind, app.id, why))
        note(g_other_pane, "Could not make " + app.name + " the default" + (why.empty() ? "" : ": " + why), 5000);
    return true;
}

// The pane's own window (the system's), null when it has none (any more).
void* pane_hwnd(int pane)
{
    const Pane* p = find(pane);
    if (!p || !p->window)
        return nullptr;
    return sys::native_window(p->window);
}

// The system's menu under Filo's own, opened by the keys: `x`, `y` are where
// it was, in the window's own pixels. The window is the one in front (the keys
// went to it).
void shell_menu_at(int pane, const std::vector<int>& rows, double x, double y)
{
    Pane* p = find(pane);
    if (!p)
        return;
    // The pane's own window (the one in front may be another program's: the
    // keys can come by other ways than the keyboard).
    int         sx = 0, sy = 0;
    void* const w  = pane_hwnd(pane);
    if (!w || !sys::to_screen(w, x, y, sx, sy)) {
        shell_menu(pane, rows);
        return;
    }
    shell::context_menu_at(paths_of(*p, rows), p->path, shift_down(), sx, sy, [] { reread_unwatched(); },
                           no_menu(pane));
}
bool shift_down() { return sys::shift_down(); }
void clip_wake() { ops::clip_wake(); }
bool ctrl_down() { return sys::ctrl_down(); }

int command_of(const std::string& picked)
{
    if (picked.size() < 3 || picked[0] != 'c' || picked[1] != ':')
        return -1;
    char*      end = nullptr;
    const long n   = std::strtol(picked.c_str() + 2, &end, 10);
    return end && *end == '\0' && n >= 0 && n <= INT_MAX ? (int)n : -1;
}

void paste(int pane)
{
    Pane* p = find(pane);
    std::vector<fx::PathStr>  paths;
    bool                      cut = false;
    if (!p)
        return;
    // A place the shell shows (This PC, Network) or the bin holds no files; a
    // device's storage or folder does.
    if (!can_make_in(p->path)) {
        note(pane, "Nothing can be pasted here", 4000);
        return;
    }
    // A phone's items Filo put there first (they are not files Explorer could name).
    if (!devclip::from_clipboard(paths, cut) && !ops::clip_get(paths, cut))
        return;
    use_copied(paths, cut, p->path);
    const uint32_t serial = ops::clip_serial();
    transfer_into(pane, paths, p->path, cut, [cut, serial](bool ok) {
        // What was cut is where it was moved to: nothing is left to paste --
        // when the clipboard still holds it. Something copied while the move
        // ran is not ours to empty.
        if (ok && cut && ops::clip_serial() == serial)
            ops::clip_clear();
    });
}

// ---- the status bar's note -----------------------------------------------------------

void note(int pane, const std::string& text, int ms)
{
    Pane* p = find(pane);
    if (!p) {
        // Its window is gone: the window in front says it.
        p = find(g_front);
        if (!p)
            return;
    }
    p->st.note = text;
    const int serial = ++p->st.noteSerial;
    if (ms > 0 && !text.empty()) {
        const int id = p->id;
        dil::after(ms, [id, serial] {
            if (Pane* q = find(id))
                if (q->st.noteSerial == serial)
                    q->st.note.clear();
        });
    }
}

void after_change() { reread_unwatched(); }

namespace {

// Disk folders only: a phone's are not kept by path that way, a place has none.
std::vector<std::pair<fx::PathStr, fx::PathStr>> disk_pairs(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& in)
{
    std::vector<std::pair<fx::PathStr, fx::PathStr>> pairs;
    for (const auto& pr : in)
        if (!pr.first.empty() && !pr.second.empty() && !mtp::is_mtp(pr.first) && !mtp::is_mtp(pr.second) &&
            !shellfolder::is_shell(pr.first) && !shellfolder::is_shell(pr.second))
            pairs.push_back(pr);
    return pairs;
}

} // namespace

void paths_moved(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& in)
{
    records_moved(in);
    spots_moved(in);
}

void records_moved(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& in)
{
    const std::vector<std::pair<fx::PathStr, fx::PathStr>> pairs = disk_pairs(in);
    if (pairs.empty())
        return;
    // Marks: a marked item renamed or moved keeps its mark, and the marks in a
    // folder moved go with it; the windows showing those folders follow.
    {
        std::vector<fx::PathStr> touched;
        if (marks::moved(pairs, &touched))
            for (auto& it : g_panes) {
                Pane& q = *it.second;
                if (q.closed || !q.st.canMark)
                    continue;
                for (const fx::PathStr& d : touched)
                    if (deep_view(q) ? path_within(d, q.path) : path_within(d, q.path) && path_within(q.path, d)) {
                        marks_refresh(q);
                        break;
                    }
            }
    }
    // Pins, Recent, the last folders, each folder's view / columns / sort: they
    // stayed at the old path (a pinned folder renamed in Filo was a dead pin).
    bool pins = false, recent = false;
    session::paths_moved(pairs, pins, recent);
    if (pins)
        pins_said();
    if (recent)
        tree::recent_changed();
}

void spots_moved(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& in)
{
    const std::vector<std::pair<fx::PathStr, fx::PathStr>> pairs = disk_pairs(in);
    // Each window's spots kept for coming back (folded paths): Back into a
    // renamed folder found neither its scroll nor its item.
    std::unordered_map<fx::PathStr, fx::PathStr> to_of;     // folded old path -> where it is now
    for (const auto& pr : pairs) {
        fx::PathStr k = folded(pr.first);
        while (k.size() > fx::kRootLen && k.back() == fx::kSep)
            k.pop_back();
        if (k.size() > fx::kRootLen)
            to_of[k] = pr.second;
    }
    if (to_of.empty())
        return;
    for (auto& it : g_panes) {
        auto&                                          spots = it.second->scrolls;
        std::vector<std::pair<fx::PathStr, Pane::Spot>> moved;
        for (auto s = spots.begin(); s != spots.end();) {
            const fx::PathStr&  key = s->first;
            fx::PathStr         now;
            for (size_t cut = key.size(); cut > 0;) {
                const auto t = to_of.find(key.substr(0, cut));
                if (t != to_of.end()) {
                    now = t->second + key.substr(cut);
                    break;
                }
                const size_t up = key.find_last_of(fx::kSep, cut - 1);
                if (up == fx::PathStr::npos)
                    break;
                cut = up;
            }
            if (now.empty()) {
                ++s;
                continue;
            }
            moved.push_back({ folded(now), s->second });
            s = spots.erase(s);
        }
        for (auto& m : moved)
            spots[m.first] = std::move(m.second);
    }
}

void items_renamed(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& pairs)
{
    // Every path looked up ONCE against the batch's old paths: the pairs
    // applied one after another moved a window along a shifted chain ("1" ->
    // "2", then "2" -> "3": the window in "1" ended in "3"), and both windows
    // of a ring ("a" <-> "b") into one folder.
    auto trim = [](fx::PathStr s) {
        while (s.size() > fx::kRootLen && s.back() == fx::kSep)
            s.pop_back();
        return s;
    };
    std::unordered_map<fx::PathStr, fx::PathStr> to_of;     // folded old path -> its new path
    for (const auto& pr : pairs) {
        if (pr.first.empty() || pr.second.empty() || mtp::is_mtp(pr.first) || shellfolder::is_shell(pr.first))
            continue;
        fx::PathStr k = folded(trim(pr.first));
        if (k.size() > fx::kRootLen)
            to_of[std::move(k)] = trim(pr.second);
    }
    // Where `path` is now: its deepest folder (or it) that was renamed, with
    // the rest of it after; "" when nothing it is in was. (fold() keeps the length.)
    auto now_of = [&](const fx::PathStr& given) -> fx::PathStr {
        const fx::PathStr path = trim(given);
        const fx::PathStr key  = folded(path);
        for (size_t cut = key.size(); cut > 0;) {
            const auto t = to_of.find(key.substr(0, cut));
            if (t != to_of.end())
                return t->second + path.substr(cut);
            const size_t up = key.find_last_of(fx::kSep, cut - 1);
            if (up == fx::PathStr::npos)
                break;
            cut = up;
        }
        return fx::PathStr();
    };
    // What is kept by path first: a window that follows reads the view, the
    // columns and the sort kept for the path it goes to (navigate()), and found
    // none there while they were moved only afterwards -- a folder shown as
    // icons, or sorted by size, came back in rows by name when it was renamed.
    records_moved(pairs);
    if (!to_of.empty()) {
        for (auto& it : g_panes)
            for (std::vector<fx::PathStr>* list : { &it.second->back, &it.second->forward })
                for (fx::PathStr& h : *list) {
                    fx::PathStr now = now_of(h);
                    if (!now.empty())
                        h = std::move(now);
                }
        std::vector<std::pair<int, fx::PathStr>> go;
        for (auto& it : g_panes)
            if (!it.second->closed) {
                fx::PathStr now = now_of(it.second->path);
                if (!now.empty())
                    go.push_back({ it.first, std::move(now) });
            }
        for (auto& g : go)
            if (Pane* p = find(g.first))
                follow_to(*p, g.second);
    }
    // After the windows went (navigate() kept the spot of the folder left, by its old path).
    spots_moved(pairs);
}

void item_renamed(const fx::PathStr& from, const fx::PathStr& to) { items_renamed({ { from, to } }); }

void focus_made(int pane, const fx::PathStr& path, bool rename)
{
    Pane* p = find(pane);
    if (!p || !os::same_text(parent_of(path).c_str(), -1, p->path.c_str(), -1))
        return;
    p->want_name   = leaf_name(path);
    p->want_path   = path;
    p->want_rename = rename;
    p->want_timed  = true;
    p->want_due    = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    try_focus(*p);
}

void select_made(int pane, const std::vector<fx::PathStr>& paths)
{
    Pane* p = find(pane);
    if (!p || p->closed)
        return;
    std::vector<fx::PathStr> names;
    for (const fx::PathStr& path : paths)
        if (os::same_text(parent_of(path).c_str(), -1, p->path.c_str(), -1))
            names.push_back(leaf_name(path));
    if (names.empty())
        return;
    p->want_many     = std::move(names);
    p->want_many_due = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    try_many(*p);
    // Those the list never shows (hidden, filtered out) are not waited for.
    dil::after(3200, [pane] {
        if (Pane* q = find(pane))
            if (!q->closed)
                try_many(*q);
    });
}

// ---- undo / redo -----------------------------------------------------------------------

void ask_undo(int pane, const std::string& what, int count)
{
    Pane* p = find(pane);
    if (!p || p->closed) {
        journal::undo_answer(pane, false);   // no window to ask in
        return;
    }
    p->st.undoAskText = "Undo the " + what + "? " +
                        (count == 1 ? std::string("1 item is deleted from the device")
                                    : std::to_string(count) + " items are deleted from the device") +
                        os::worded(" for good: a phone or camera has no {bin}.");
    // (Where there is no bin for anything: said of what it is, not of a device.)
    if (!os::caps().trash)
        p->st.undoAskText = "Undo the " + what + "? " +
                            (count == 1 ? std::string("1 item is deleted") : std::to_string(count) + " items are deleted") +
                            " for good: there is no trash on this system to put them in yet.";
    ++p->st.undoAskSerial;
}

void undo_answer(int pane, bool yes) { journal::undo_answer(pane, yes); }

void device_answer(int, bool yes)
{
    const fx::PathStr key = g_device_asking;
    g_device_asking.clear();
    if (yes && !key.empty())
        mtp::take(key);
    ask_for_devices();
}

void undo(int pane)
{
    if (!journal::undo(pane))
        note(pane, "Nothing to undo", 2500);
}

void redo(int pane)
{
    if (!journal::redo(pane))
        note(pane, "Nothing to redo", 2500);
}

// ---- the tree's menu: the same entries, on a path -----------------------------------

bool path_is_plain(const std::string& path) { return plain_folder(widen(path)); }

bool path_shell_known(const std::string& path)
{
    const fx::PathStr w = widen(path);
    return !w.empty() && !mtp::is_mtp(w) && w != shellfolder::kOverview;
}

bool path_props_editable(const std::string& path)
{
    const fx::PathStr w = widen(path);
    return !mtp::is_mtp(w) && (plain_folder(w) || is_root(w)) && !is_server(w);
}

bool path_can_make(const std::string& path) { return can_make_in(widen(path)); }

void cant_change(int pane)
{
    note(pane, os::worded("Not here: {drives}, shares and storages are not renamed, moved, deleted or zipped from this list"), 5000);
}

std::string this_pc_path() { return narrow(fx::PathStr(shellfolder::kThisPC)); }

// The status-bar note of a storage's size walk: in the window that asked
// while it is still on that storage, else in the others on it; never in an
// unrelated window (note() alone falls back to the one in front).
namespace {
void storage_note(int pane, const fx::PathStr& root, const std::string& text, int ms)
{
    const Pane* p = find(pane);
    if (p && !p->closed && mtp::same_storage(p->path, root)) {
        note(pane, text, ms);
        return;
    }
    for (auto& it : g_panes)
        if (!it.second->closed && mtp::same_storage(it.second->path, root))
            note(it.second->id, text, ms);
}
} // namespace

void size_storage(int pane)
{
    Pane* p = find(pane);
    if (!p || !device_folder(p->path))
        return;
    mtp::Where w;
    mtp::split(p->path, w);
    const fx::PathStr  root  = mtp::path_of(w.device, w.storage);
    const std::string  shown = narrow(mtp::display(root));
    const fx::PathStr  key   = root;   // (path_of() spells a storage's root one way: not folded)
    // One at a time a storage: a second click says it is on its way.
    if (g_storage_walks.count(key)) {
        note(pane, "Still adding up the folders of " + shown + "...", 3000);
        return;
    }
    auto cancel         = std::make_shared<std::atomic<bool>>(false);
    g_storage_walks[key] = cancel;
    note(pane, "Adding up the folders of " + shown + "...", 0);
    work::run("bridge: size_storage", [pane, root, key, shown, cancel] {
        size_t            folders = 0;
        auto              last    = std::chrono::steady_clock::now();
        const auto        t0      = last;
        const bool        ok      = mtp::walk(root, *cancel, [&](const fx::PathStr&, const Listing&) {
            ++folders;
            const auto now = std::chrono::steady_clock::now();
            if (now - last > std::chrono::milliseconds(500)) {
                last           = now;
                const size_t n = folders;
                dil::post([pane, root, shown, n] {
                    storage_note(pane, root, "Adding up the folders of " + shown + "... " + grouped((int64_t)n) + " folders", 0);
                });
            }
        });
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const bool   stopped = cancel->load();
        dil::post([pane, root, key, shown, ok, stopped, folders, secs] {
            g_storage_walks.erase(key);
            if (stopped)
                return;   // the device went (its windows said so), or Filo is ending
            char buf[64];
            snprintf(buf, sizeof buf, " in %.1f s", secs);
            storage_note(pane, root,
                         ok ? "Folder sizes added up: " + grouped((int64_t)folders) + " folders of " + shown + buf
                            : std::string("Could not add up the folders of ") + shown,
                         6000);
            // Every window on that storage shows the sizes now (from what the engine keeps).
            for (auto& it : g_panes) {
                Pane& q = *it.second;
                if (!q.closed && mtp::same_storage(q.path, root) && !q.st.loading)
                    resync(q);
            }
        });
    });
}

bool path_is_pinned(const std::string& path) { return session::is_pinned(widen(path)); }

void open_path(int pane, const std::string& path)
{
    if (!path.empty())
        go(pane, path);
}

void open_drive(int pane, int i)
{
    if (i >= 0 && i < (int)g_drives.rows().size())
        go(pane, g_drives.rows()[(size_t)i].root);
}

int drive_jump(const std::string& prefix, int from)
{
    const fx::PathStr  want = widen(prefix);
    const int          n    = (int)g_drives.rows().size();
    if (want.empty() || n == 0)
        return -1;
    auto starts = [&](const std::string& s) {
        const fx::PathStr w = widen(s);
        return w.size() >= want.size() &&
               os::same_text(w.c_str(), (int)want.size(), want.c_str(), (int)want.size());
    };
    // One letter: on to the next one that has it (typing "c" again goes on);
    // more: the one picked stays while it still matches.
    const int first = want.size() > 1 && from >= 0 ? from : from + 1;
    for (int k = 0; k < n; ++k) {
        const int i = ((first < 0 ? 0 : first) + k) % n;
        const ui::DriveRow& r = g_drives.rows()[(size_t)i];
        if (starts(r.root) || starts(r.label))
            return i;
    }
    return -1;
}

std::string drive_root(int i)
{
    if (i < 0 || i >= (int)g_drives.rows().size())
        return std::string();
    return g_drives.rows()[(size_t)i].root;
}

int drive_index(const std::string& root)
{
    if (root.empty())
        return -1;
    const fx::PathStr want = widen(root);
    for (size_t i = 0; i < g_drives.rows().size(); ++i) {
        const fx::PathStr r = widen(g_drives.rows()[i].root);
        if (os::same_text(r.c_str(), (int)r.size(), want.c_str(), (int)want.size()))
            return (int)i;
    }
    return -1;
}

void open_path_in_new_window(int pane, const std::string& path)
{
    if (!path.empty())
        request_window_from(pane, path);
}

void clip_path(const std::string& path, bool cut)
{
    if (!path.empty())
        clip_these({ widen(path) }, cut);
}

void paste_into(int pane, const std::string& folder)
{
    std::vector<fx::PathStr>  paths;
    bool                      cut = false;
    if (folder.empty() || (!devclip::from_clipboard(paths, cut) && !ops::clip_get(paths, cut)))
        return;
    use_copied(paths, cut, widen(folder));
    if (mtp::is_mtp(widen(folder)) && !device_folder(widen(folder))) {
        note(pane, "Paste into one of the device's storages", 4000);
        return;
    }
    // This PC, Network, the drive tiles, a server, the bin (a tree row's menu):
    // a copy job that failed, or nothing at all and nothing said.
    if (!can_make_in(widen(folder))) {
        note(pane, "Nothing can be pasted here", 4000);
        return;
    }
    const uint32_t serial = ops::clip_serial();
    transfer_into(pane, paths, widen(folder), cut, [cut, serial](bool ok) {
        if (ok && cut && ops::clip_serial() == serial)   // still what was cut (see paste())
            ops::clip_clear();
    });
}

void copy_path_text(int pane, const std::string& path)
{
    if (path.empty())
        return;
    // As copy_paths(): a device's folder as shown ("Pixel 8\DCIM", what
    // can be typed back -- it was Filo's inner "::mtp\..." path), and a
    // clipboard another program holds is said.
    const fx::PathStr w = widen(path);
    if (!shell::copy_text(mtp::is_mtp(w) ? mtp::display(w) : w))
        note(pane, "Could not copy: another program is holding the clipboard", 4000);
}

void rename_path(int pane, const std::string& path, const std::string& new_name)
{
    fx::PathStr name = widen(new_name);
    while (!name.empty() && (name.back() == FX_T(' ') || name.back() == FX_T('.')))
        name.pop_back();
    const fx::PathStr from = widen(path);
    if (!plain_folder(from) || name.empty() || name == leaf_name(from))
        return;
    const std::string why = bad_name_why(name);   // (as rename())
    if (!why.empty()) {
        note(pane, "Not renamed: " + why, 6000);
        return;
    }
    rename_to(pane, from, name);
}

void remove_path(int pane, const std::string& path, bool permanent)
{
    if (plain_folder(widen(path)))
        remove_these(pane, { widen(path) }, permanent);
}

void pin_path(const std::string& path)
{
    if (path.empty())
        return;
    session::toggle_pin(widen(path));
    pins_said();
}

void properties_path(const std::string& path)
{
    if (!path.empty())
        shell::properties({ widen(path) });
}

void shell_menu_path(int pane, const std::string& path)
{
    const fx::PathStr w = widen(path);
    if (w.empty())
        return;
    // (Said when Windows has none, as the list's: a pin or a Recent row whose
    // folder is gone showed no menu, and nothing said why.)
    shell::context_menu({ w }, parent_of(w), shift_down(), [] { after_change(); }, no_menu(pane));
}

// ---- zip ----------------------------------------------------------------------------------

bool row_is_zip(int pane, int row)
{
    Pane* p = find(pane);
    if (!p || row < 0 || row >= (int)p->order.size() || row_is_folder(pane, row))
        return false;
    return zip::is_zip(paths_of(*p, { row })[0]);
}

// The name a zip of `rows` gets, without ".zip" (a free one is picked from
// it): one item's own name (a file's without its extension), several the
// folder's -- "Archive" where that is none (a drive's root). The row menu's
// "Compress to" says this too (it said the window's title: "C:\" at a root
// while "Archive.zip" was made, a place's shown name elsewhere).
fx::PathStr zip_base(Pane& p, const std::vector<int>& rows, const std::vector<fx::PathStr>& paths)
{
    fx::PathStr base = paths.size() == 1 ? leaf_name(paths[0]) : leaf_name(p.path);
    if (paths.size() == 1 && !rows.empty() && !row_is_folder(p.id, rows[0])) {
        const size_t dot = base.find_last_of(FX_T('.'));
        if (dot != fx::PathStr::npos && dot > 0)
            base.erase(dot);
    }
    if (base.empty() || base.back() == FX_T(':') || base.back() == fx::kSep)
        base = FX_T("Archive");
    return base;
}

std::string zip_name(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || rows.empty())
        return std::string();
    const std::vector<fx::PathStr> paths = paths_of(*p, rows);
    return paths.empty() ? std::string() : narrow(zip_base(*p, rows, paths));
}

void compress(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || rows.empty() || bin::in_bin(p->path))
        return;
    if (mtp::is_mtp(p->path)) {
        note(pane, "Zips are made on disks only: copy the items off the device first", 5000);
        return;
    }
    // (A server's shares: the zip's folder was "" -- a bare name, written
    // wherever Filo's own current folder is.)
    if (!can_make_in(p->path)) {
        cant_change(pane);
        return;
    }
    const std::vector<fx::PathStr> paths = paths_of(*p, rows);
    if (paths.empty())
        return;
    const fx::PathStr base = zip_base(*p, rows, paths);
    // One item beside it; several in the folder shown, whose name the zip has
    // (a subfolder search's first item may be in a subfolder: it went there).
    const fx::PathStr dir = paths.size() == 1 ? parent_of(paths[0]) : p->path;
    if (dir.empty())
        return;
    // The zip's free name is looked for off the frame thread: each name tried
    // is a trip to the disk ("x.zip", "x (2).zip"...), on a share a round trip
    // each, and a share that stopped answering froze the window. Held from
    // there until the job holds it (a second Compress meanwhile picks another).
    work::run("bridge: compress", [pane, dir, base, paths] {
        const fx::PathStr zip = jobs::take_free_path(dir, base + FX_T(".zip"), false);
        dil::post([pane, zip, paths] {
            jobs::hold_name(zip, false);   // the job holds it from submit() on
            jobs::Request r;
            r.kind = jobs::Kind::Compress;
            r.pane = pane;
            r.zip  = zip;
            for (const fx::PathStr& s : paths) {
                jobs::Item it;
                it.src = s;
                r.items.push_back(it);
            }
            r.done = [](bool) { reread_unwatched(); };
            jobs::submit(std::move(r));
        });
    });
}

void extract_to(int pane, const fx::PathStr& zip_path, const fx::PathStr& dest, bool staged, bool strip)
{
    if (bin::in_bin(dest) || bin::in_bin(zip_path))
        return;
    jobs::Request r;
    r.kind      = jobs::Kind::Extract;
    r.pane      = pane;
    r.zip       = zip_path;
    r.dest      = dest;
    r.staged    = staged;
    r.strip_top = strip;
    r.done      = [](bool) { reread_unwatched(); };
    jobs::submit(std::move(r));
}

void extract(int pane, int row, int how)
{
    Pane* p = find(pane);
    if (!p || !row_is_zip(pane, row))
        return;
    const fx::PathStr zip_path = paths_of(*p, { row })[0];
    const fx::PathStr dir      = parent_of(zip_path);
    if (how == 0) {
        // Here: beside it; what clashes is asked.
        extract_to(pane, zip_path, dir, true, false);
    } else if (how == 1) {
        // Into a new folder named after it; its one top folder is not made twice.
        fx::PathStr stem = leaf_name(zip_path);
        stem.erase(stem.size() - 4);
        // A zip named just ".zip": no name left to make a folder of (it was
        // "", and the folder asked for was the zip's own folder).
        if (stem.empty() || stem.find_first_not_of(FX_T(" .")) == fx::PathStr::npos)
            stem = FX_T("Extracted");
        // The free folder name and whether it has one top folder, both off
        // the frame thread (each name tried is a trip; on a share that stopped
        // answering the window froze). Held from the pick: the zip is read
        // first, and a second "Extract to" meanwhile picked the same folder
        // (the second job then wrote into it).
        work::run("bridge: extract", [pane, zip_path, dir, stem] {
            const fx::PathStr  folder = jobs::take_free_path(dir, stem, true);
            const bool         strip  = zip::single_top_folder(zip_path);
            dil::post([pane, zip_path, folder, strip] {
                jobs::hold_name(folder, false);   // the job holds it from submit() on
                extract_to(pane, zip_path, folder, false, strip);
            });
        });
    } else {
        // Somewhere picked. The picker is the pane's own window's (found here,
        // on the frame thread): it was whatever window was in front when the
        // worker got there -- another program's, switched to in that moment,
        // was disabled for as long as the picker stayed up.
        void* const owner = pane_hwnd(pane);
        work::run("bridge: extract", [pane, zip_path, dir, owner] {
            const fx::PathStr picked = sys::pick_folder(owner, FX_T("Extract to"), dir);
            if (!picked.empty())
                dil::post([pane, zip_path, picked] { extract_to(pane, zip_path, picked, true, false); });
        });
    }
}

// ---- batch rename, the properties editor --------------------------------------------------

void batch_rename(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (p && mtp::is_mtp(p->path)) {
        note(pane, "On a phone or camera one item is renamed at a time: batch rename works on disks only", 5000);
        return;
    }
    if (!p || rows.empty() || bin::in_bin(p->path))
        return;
    if (!can_make_in(p->path)) {
        cant_change(pane);
        return;
    }
    // With what the list knows of each (its date, whether it is a folder): the
    // window opens without asking the disk about any of them.
    const Listing&            l = shown(*p);
    std::vector<fx::PathStr>  paths;
    std::vector<int64_t>      modified;
    std::vector<bool>         folders;
    paths.reserve(rows.size());
    modified.reserve(rows.size());
    folders.reserve(rows.size());
    for (int row : rows)
        if (row >= 0 && row < (int)p->order.size()) {
            const Entry& e = l.entries[p->order[(size_t)row]];
            paths.push_back(entry_path(*p, l, p->order[(size_t)row]));
            modified.push_back(e.mtime);
            folders.push_back(Listing::is_dir(e));
        }
    if (!paths.empty())
        batch::open(pane, paths, modified, folders);
}

void edit_props(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p)
        return;
    // It changes attributes and dates: not there.
    if (mtp::is_mtp(p->path)) {
        note(pane, "Dates and attributes are not changed on a phone or camera", 4000);
        return;
    }
    if (bin::in_bin(p->path)) {
        note(pane, os::worded("Nothing in the {bin} is changed: restore it first"), 4000);
        return;
    }
    std::vector<fx::PathStr> paths = paths_of(*p, rows);
    if (paths.empty()) {
        // Nothing selected: the folder shown -- when it is one on a disk. This
        // PC and Network opened nothing and said nothing; a server's list of
        // shares asked for "\\server"'s and said "could not be read".
        if (!can_make_in(p->path)) {
            note(pane, "Select an item first: this place has no dates or attributes of its own", 5000);
            return;
        }
        paths.push_back(p->path);
    }
    props::open(pane, paths);
}

void edit_props_path(int pane, const std::string& path)
{
    if (plain_folder(widen(path)) || is_root(widen(path)))
        props::open(pane, { widen(path) });
}

// ---- drops (src/dnd.h) ----------------------------------------------------------------------

bool drop_files(int pane, const std::vector<fx::PathStr>& paths, const fx::PathStr& dest, bool move)
{
    // Into a device's folder: Filo's own job, as onto a disk.
    if (!paths.empty() && device_folder(dest)) {
        transfer_into(pane, paths, dest, move, nullptr);
        return true;
    }
    if (paths.empty() || dest.empty() || shellfolder::is_shell(dest) || zip::is_zip(dest) || bin::in_bin(dest) ||
        is_server(dest))   // (a server itself holds shares, not files: the shell's)
        return false;
    for (const fx::PathStr& s : paths)
        if (bin::in_bin(s))
            return false;
    // `dest` is a folder by where it came from (drag_on: a folder's row, the
    // folder shown, a tree row, a drive's tile). The disk is not asked here:
    // this runs inside the drop, and a share gone away held Filo and the
    // program dragged from for seconds. One gone meanwhile is the job's error.
    transfer_into(pane, paths, dest, move, nullptr);
    return true;
}

bool path_within(const fx::PathStr& path, const fx::PathStr& folder);

void drop_here(int pane, const std::vector<std::string>& files)
{
    Pane* p = find(pane);
    if (!p)
        return;
    std::vector<fx::PathStr> paths;
    for (const std::string& f : files)
        paths.push_back(widen(f));
    if (paths.empty())
        paths.swap(g_dragged);
    const fx::PathStr dest = p->drop_to;
    const bool        pin  = p->drop_pin;
    drag_left(pane);
    if (paths.empty())
        return;
    if (pin) {
        pin_folders(paths);
        return;
    }
    if (dest.empty()) {
        note(pane, "Nothing can be dropped here", 3000);
        return;
    }
    if (bin::is_top(dest)) {
        for (const fx::PathStr& s : paths)
            if (bin::in_bin(s))
                return;   // (in the trash already)
        remove_these(pane, paths, false);
        return;
    }
    // Onto itself, or into a folder inside itself: nothing.
    bool here = true;
    for (const fx::PathStr& s : paths) {
        if (path_within(dest, s)) {
            note(pane, "A folder cannot be dropped into itself", 4000);
            return;
        }
        here = here && os::same_text(parent_of(s), dest);
    }
    const bool move = sys::shift_down() ? true : sys::ctrl_down() ? false : disks::same_volume(paths[0], dest);
    if (here && move)
        return;   // (let go where it was picked up)
    if (!drop_files(pane, paths, dest, move))
        note(pane, "Nothing can be dropped here", 3000);
}

// A drop that carries a text and no files. A phone's or camera's rows dragged
// out of a window of Filo's say only their addresses, as text no other program
// reads (src/posix/dnd_posix.cpp): those are Filo's own, and the rows kept at
// the drag's start are dropped. Any other text is not for a file manager.
void drop_text(int pane, const std::string& text)
{
    if (text.compare(0, 12, "filo-device:") == 0)
        drop_here(pane, {});
    else
        drag_left(pane);
}

bool path_within(const fx::PathStr& path, const fx::PathStr& folder)
{
    size_t f = folder.size(), n = path.size();
    while (f > 0 && folder[f - 1] == fx::kSep)
        --f;
    while (n > 0 && path[n - 1] == fx::kSep)
        --n;
    if (f == 0 || n < f)
        return false;
    if (!os::same_text(path.data(), (int)f, folder.data(), (int)f))
        return false;
    return n == f || path[f] == fx::kSep;
}

} // namespace bridge
} // namespace fx

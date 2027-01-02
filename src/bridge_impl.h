// What src/bridge.cpp and its parts share (src/bridge_open.cpp: the windows
// the command line asks for; src/bridge_marks.cpp: the marks;
// src/bridge_zip.cpp: the zips): a window's record, and the functions of
// src/bridge.cpp the parts call. Included by those files only.
#pragma once

#include "src/bridge.h"
#include "src/work.h"
#include "src/bridge_os.h"
#include "src/about.h"
#include "src/cmdline.h"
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
namespace impl {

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

// ---- src/bridge.cpp's own, as its parts use them ---------------------------------------

extern std::unordered_map<int, std::unique_ptr<Pane>> g_panes;
extern int                                            g_front;
extern bool                                           g_background;

// What a batch of changes did to the entries (commit()).
struct Changes
{
    std::vector<uint32_t> removed;   // gone
    std::vector<uint32_t> added;     // new
    std::vector<uint32_t> moved;     // changed in what the folder is sorted by
    std::vector<uint32_t> changed;   // changed in what it is not
};
using Runs = std::vector<std::pair<int, int>>;   // rows [first, last], in order
const uint32_t kNone = 0xFFFFFFFFu;               // lookup(): no such entry

// A window's record by its number (null: none), the list it shows, an entry's path.
Pane*                    find(int pane);
bool                     deep_view(const Pane& p);
const Listing&           shown(const Pane& p);
fx::PathStr              entry_path(const Pane& p, const Listing& l, uint32_t index);
fx::PathStr              folder_of(const Pane& p, const Listing& l, uint32_t index);
std::vector<fx::PathStr> paths_of(const Pane& p, const std::vector<int>& rows);

// Paths.
fx::PathStr leaf_name(const fx::PathStr& path);
fx::PathStr parent_of(const fx::PathStr& p);
fx::PathStr join(const fx::PathStr& dir, const fx::Char* name, int len);
fx::PathStr clean_path(const fx::PathStr& in, const fx::PathStr& base, bool typed);
fx::PathStr real_case(const fx::PathStr& p);
bool        is_server(const fx::PathStr& p);
bool        can_make_in(const fx::PathStr& path);

// The list: sorted again, its entries looked up and changed, its rows and selection.
void     resort(Pane& p);
void     ensure_index(Pane& p);
uint32_t lookup(const Pane& p, const fx::Char* name, int len);
Listing& writable(Pane& p);
void     commit(Pane& p, Changes& ch, bool on_disk);
void     table_selection(Pane& p, Runs& runs, int& current);
void     arm_selection(Pane& p, const Runs& runs, int current);
void     repaint(Pane& p, int first, int last);
void     say_picked(Pane& p);
void     navigate(Pane& p, const fx::PathStr& path, bool remember);
void     reread_unwatched();
void     quit();

// ---- src/bridge_open.cpp ------------------------------------------------------------------

// Before a folder asked for, how its window opens ('?' is in no path).
extern const fx::Char kMinimizedMark[];
extern const fx::Char kFrontMark[];
extern fx::PathStr               g_start_dir;      // where Filo was started: a relative path's base
extern std::vector<std::string>  g_windows_held;   // asked about, not opened yet

bool                     take_mark(fx::PathStr& asked, const fx::Char* mark);
std::vector<fx::PathStr> take_names(fx::PathStr& asked);
void                     want_names(Pane& p, const std::vector<fx::PathStr>& names);
bool                     too_many_windows(size_t n);
void                     ask_windows(const std::vector<std::string>& requests);
void                     say_missing(const std::vector<std::string>& missing);
void                     open_asked(const std::string& asked);
std::vector<fx::PathStr> argument_requests(std::vector<std::string>* missing = nullptr);
std::string              requests_text();

// ---- for src/bridge_columns.cpp and src/bridge_items.cpp (all in src/bridge.cpp) --------------

extern bool                            g_show_ext;     // "list.showExtensions"
extern std::unordered_set<fx::PathStr> g_cut;          // the paths cut, drawn faint
extern uint32_t                        g_cut_serial;   // the clipboard's number when they were cut

void                             keep_cols(Pane& p);
int                              default_width(int field);
std::vector<std::pair<int, int>> default_cols(const Pane* fit = nullptr);
void                             say_cols(Pane& p);
void                             say_sort(Pane& p);
void                             rows_again(Pane& p);
void                             hash_soon(Pane& p, bool full = true);
void                             resort(Pane& p);
int                              hash_algo(const Pane& p);
ops::Done                        after(int pane, fx::PathStr name, bool then_rename, fx::PathStr full = fx::PathStr());
void                             rename_to(int pane, const fx::PathStr& path, const fx::PathStr& name);
extern const char* const         kFieldNames[12];   // a field's name in "view.columns", by its number
void                             remove_these(int pane, const std::vector<fx::PathStr>& paths, bool permanent);
void                             clip_these(const std::vector<fx::PathStr>& paths, bool cut);
void                             cut_changed();
bool                             is_root(const fx::PathStr& p);
void                             transfer_into(int pane, const std::vector<fx::PathStr>& paths, const fx::PathStr& dest, bool move,
                                               std::function<void(bool)> then, bool restoring = false);

// ---- src/bridge_marks.cpp -----------------------------------------------------------------

void marks_loaded();
void marks_refresh(Pane& p);

} // namespace impl
using namespace impl;

// (The windows' own, with no place in src/bridge.h: src/bridge_items.cpp asks for it.)
std::function<void(bool)> purged(int pane);

} // namespace bridge
} // namespace fx

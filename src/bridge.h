// Between Filo's windows and the folders (ui/globals.dil is the other side).
//
// A pane is one window's folder: where it is, where it has been, the listing
// (src/listing.h) and the order it is shown in. Windows name their pane by a
// number. Everything here runs on the frame thread; folders are read on worker
// threads that hand their result back with dil::post().
#pragma once

#include "src/os.h"

#include "globals.dil.h"
#include "src/session.h"

#include "dil/runtime/dil_model.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fx {
namespace bridge {

// Before Application::run(): false when another Filo is running and was asked
// to open the window instead (this process should exit).
bool start();

// After Application::run(): the host's loop ended without Filo's own quit (the
// system asked the program to go): what quit() ends is ended here.
void ended();

// What a window shows when Filo starts with none to reopen and none asked for.
std::string start_path();
// Says Fx.openRequested(path): the host window makes the window.
void request_window(const std::string& path);
// Windows on `paths` (absolute): one a folder, the files of one folder selected
// together in its window. The first goes into the window `into`, unless -1.
void open_paths(const std::vector<std::string>& paths, int into);
// The question about many windows asked for at once (Fx.windowsAsked of them)
// answered: they are opened, or let go of.
void answer_windows(bool open);
// The same, asked from the window of `pane`: the new one is placed from it.
void request_window_from(int pane, const std::string& path);

// Where a pane's window opens (src/session.h), in dp, and what its window says
// back as it is moved, sized, maximised, or its tree shown or hidden.
int  place_x(int pane);
int  place_y(int pane);
int  place_width(int pane);
int  place_height(int pane);
bool placed(int pane);
bool place_maximized(int pane);
bool place_tree(int pane);
void moved(int pane, int x, int y, int width, int height, int visibility, bool tree);
int  place_tree_width(int pane);
int  place_column(int pane, int column);   // 1 Modified, 2 Type, 3 Size
void layout_changed(int pane, int tree_width, int modified, int type, int size);
// The pane's folder into the tree's Pinned section, or out of it.
void toggle_pin(int pane);
// The windows Filo starts with: the last session's, when they are to be
// reopened, and those asked for on the command line (unless they are so many
// that they are asked about first: Fx.windowsAsked).
std::vector<std::string> session_windows();
// An open window, as a saved session keeps it.
struct OpenPlace
{
    fx::PathStr path;
    session::Geo geo;
    int          slot      = 0;
    bool         minimized = false;
};
// The open windows in their numbers' order: each one's folder and place (saved sessions).
std::vector<OpenPlace> open_places();
// The number of the Filo window used last: the highest of them in the
// desktop's order, one not minimised first; -1 for none. `closing`: windows
// closing but still on screen count too (the first of "Exit Filo"'s closes).
int front_slot(bool closing = false);
// A window asked for showing `path` at the place `g` (a saved session's), not
// where the settings would put it: minimised, or (`front`) made the active
// window once the windows asked with it are up.
void request_placed(const fx::PathStr& path, const session::Geo& g, bool minimized = false, bool front = false);
// The same, not asked yet: the path new_pane() takes for it (the start's windows).
std::string placed_request(const fx::PathStr& path, const session::Geo& g, bool minimized = false, bool front = false);
// Its window opens minimised (a session's window that was, or "--min" on the command line).
bool place_minimized(int pane);
// The open windows' panes; one of them asked to close (Fx.closeRequested).
std::vector<int> open_panes();
void             close_window(int pane);
// A FILETIME's ticks as the list's Modified column writes them ("list.dateFormat").
std::string time_text(int64_t ticks);
// How many Filo windows are open now (the About page says it).
int open_windows();

int  new_pane(const std::string& path);
void close_pane(int pane);     // its window is closing: remembered, counted out, its work stopped
void destroy_pane(int pane);   // its window is gone: now its rows and tree go too

dil::Model<ui::FileRow>*  rows(int pane);
const ui::PaneState&      state(int pane);
// The folder a window shows, as a path on disk; "" for a place the shell shows.
fx::PathStr               folder_path(int pane);
// The attributes of what the list leaves out (hidden, system), as the settings have them now.
uint32_t                  hide_attributes();
dil::Model<ui::DriveRow>* drives();

void go(int pane, const std::string& path);
void go_crumb(int pane, int crumb);
// The path's crumbs fitted into a box `box_w` dp wide (browser.dil): for each
// name, the most its text may take -- 1e6 whole, less to be cut short (about
// 8 letters at least), -1 behind the « (the first ones, as few as lets the
// rest fit; the last is always shown). The last crumb keeps its whole name
// first, up to half the room; those before it are cut the widest first, all
// to one width, and go behind the « before the last is cut below that half.
// `scale`: the screen's pixels a dp (names measured as drawn there). Room is
// always left at the end of the box (1.5 text sizes, 24 dp at least), for a
// click there to type the path.
std::vector<double> crumb_fit(const std::vector<std::string>& names, double text_size, double box_w, double scale);
void back(int pane);
void forward(int pane);
void up(int pane);
void refresh(int pane);
void sort_by(int pane, int key);   // `key`: the table's column (0 the name); again: the other way round
// The sort menus and actions, by field (a SortKey, listing.h): sorted by it --
// newest and largest first for the dates and the size, as a column's first
// click -- unchanged when it is already; and the order turned round.
void sort_by_field(int pane, int field);
// The Hash column on or off; its algorithm (field 7..10).
void toggle_hash(int pane);
void set_hash_field(int pane, int field);
void sort_reverse(int pane);
void activate(int pane, int row);
// Enter or Open on `row` with `rows` selected: with several, and the row among
// them, every file is opened and every folder shown in a window of its own --
// past the settings' count ("ops.openAskCount") the window asks first
// (PaneState.openAskSerial) and open_held() does it on a yes.
void activate_rows(int pane, int row, const std::vector<int>& rows);
void open_held(int pane);
// An undo that deletes `count` items from a phone or camera for good: the
// window asks (PaneState.undoAskSerial / undoAskText); undo_answer() is its
// answer (journal::undo_answer).
void ask_undo(int pane, const std::string& what, int count);
void undo_answer(int pane, bool yes);
// A device another program holds and can be asked for (mtp::Device::asks):
// the window in front asks once a device (PaneState.deviceAskSerial), and
// this is its answer -- yes: mtp::take().
void device_answer(int pane, bool yes);

// What is typed to find: the list shows the entries that match (see show()).
void set_filter(int pane, const std::string& text);
void set_partial(int pane, bool partial);
void set_deep(int pane, bool deep);   // the subfolders too
void set_rank(int pane, bool rank);   // best match first, not the folder's order

// File operations, through the shell's engine (src/ops.h). Rows are the list's.
void new_item(int pane, bool folder);          // "New folder" / "New file.txt", then its name is typed
void rename(int pane, int row, const std::string& new_name);
void remove(int pane, const std::vector<int>& rows, bool permanent);
// The Recycle Bin (src/bin.h). In the bin, remove() always deletes for good,
// and every other file operation is refused.
void restore(int pane, const std::vector<int>& rows);
void restore_whole(int pane);
void empty_bin(int pane);
void copy(int pane, const std::vector<int>& rows, bool cut);
// What was cut is cut no longer (Escape): undimmed, and off the clipboard.
void cancel_cut();
void paste(int pane);

// The columns of the pane's folder, after the name. `column` counts the
// table's: 1 is the first after the name. A field is a SortKey (listing.h).
void set_column_width(int pane, int column, int width);
void toggle_field(int pane, int field);          // shown (last) or not

// Marks (src/marks.h), on a disk's folder only (PaneState.canMark). `how`: 0
// toggle -- every row marked: all unmarked, else all marked --, 1 mark, 2 unmark.
// Every window showing the folder follows (its dots, its Mark column, its sort).
void mark_rows(int pane, const std::vector<int>& rows, int how);
// 2 every row of `rows` marked, 1 some, 0 none.
int  mark_state(int pane, const std::vector<int>& rows);
// The marked row after `from` (`by` 1) or before it (-1) selected and put in
// view; none: the status bar says so and nothing moves. `from` -1: from the top
// (or the bottom, going up).
void mark_step(int pane, int from, int by);
// Every marked row shown selected (the cursor stays).
void select_marked(int pane);
// Every mark of the folder (and with a search of the subfolders shown, of
// what it found) gone.
void unmark_all(int pane);
void move_column(int pane, int column, int by);  // -1 left, 1 right
// The folder's columns, their order and its sort go back to the settings' (all at once)...
void reset_layout(int pane);
// ...or become the settings': what folders not set up get.
void layout_as_default(int pane);

// The view of the pane's folder (0 details, 1 list, 2 icons), kept for the
// folder; and the selection of the List and Icons views, which the pane keeps
// (the details table keeps its own).
void set_view(int pane, int mode);
void set_thumb_size(int pane, int size);
// Where the window's list is scrolled (dp) and the rows it shows now: the
// folder's scroll is kept for coming back to it, and folder sizes are added
// up for the rows on screen first.
// `unit`: a row's height (dp; a grid's cell height), `cols` the rows a line holds.
void note_view(int pane, double scroll_y, int first, int last, double unit, int cols);
// The details table of the pane's window: what its current row and selection
// are read from (live re-sorts keep them, and the item to come back to).
void set_table(int pane, void* table);
void pick(int pane, int row, bool ctrl, bool shift);
void pick_step(int pane, int by, bool shift);   // the cursor moves by so many rows
void set_cursor(int pane, int row);   // the keys' row only; the selection stays
void pick_all(int pane);
void pick_none(int pane);
bool is_picked(int pane, int row);
// The selection's size against the folder's total, for the status bar:
// "1.2 GB of 4.5 GB (27%)"; "..." after a size while a folder in it is not
// added up. "" with nothing selected.
std::string selection_size(int pane);
// A size as the Size column writes it (list.sizeFormat), and 1234567 as
// "1,234,567". On the frame thread.
std::string size_shown(int64_t bytes);
std::string bytes_grouped(int64_t bytes);
std::vector<int> picked(int pane);
// The details table's selected rows, top to bottom, as the pane's rows are
// now -- read from the table's selected runs, and right while the table has
// yet to take rows that came or went.
std::vector<int> table_rows(int pane);
// A band dragged over the list: rows `first`..`last` are the selection
// (details and list views); in the icons view the cells of lines
// `line0`..`line1`, columns `col0`..`col1`, of `cols` a line. first > last: none.
void select_span(int pane, int first, int last);
void pick_block(int pane, int line0, int line1, int col0, int col1, int cols);
// The delete question: what it is asked about is kept (the rows' paths), and
// that is what an answer deletes -- not whatever is selected by then.
void hold_remove(int pane, const std::vector<int>& rows);
// Whether a delete in the pane's folder (in `path`'s own folder) can only be
// for good: its volume has no bin (src/bin.h none_for). Asked first, then.
bool no_bin(int pane);
bool no_bin_at(const std::string& path);
void remove_held(int pane, bool permanent);
// Whether `path` was cut to the clipboard by Filo and is still there (drawn dimmed).
bool is_cut(const fx::PathStr& path);
std::string name_of_row(int pane, int row);
// The name as the list shows it: without its extension when they are hidden
// (what a rename is typed over; rename() puts the extension back).
std::string shown_name_of_row(int pane, int row);
// A row's path, and the row a path is on now: a menu or a dialog opened on a
// row keeps its path, since rows move while it is open (something came or
// went above it). `hint`: where it was; -1 when it is no longer shown.
std::string path_of_row(int pane, int row);
int         row_of_path(int pane, const std::string& path, int hint);
// rename() of the item at `path` (asked when it was on `row`), wherever its row is by now.
void rename_at(int pane, const std::string& path, int row, const std::string& new_name);

// The last window is closing with jobs still running and the user said
// "finish in the background": Filo stays, with the progress window, until
// they are done.
void keep_for_jobs();
// The progress window in front (the status bar's indicator, the palette).
void show_jobs();

// Drag and drop (src/dnd.h). A window says which DIL window it is shown in
// (the one its drop target was made for), so a drag over it finds its pane.
void set_window(int pane, const void* window);
int  pane_of_window(const void* window);
// The pane's window as a Window value (dil_windows.h), while it is open; null
// once it was closed (or before it said which it is). For the taskbar bars
// (src/jobs.cpp).
const dil::Item* window_item(int pane);
// The same of the window used last, or with that one closed of any still open;
// null with none open.
const dil::Item* front_window_item();
// A drag over the pane's window: it entered, it is at (x, y) client px -- the
// window is asked where that is (PaneState.dragSerial) and answers with
// drag_on() -- and it left or was dropped.
void drag_enter(int pane);
void drag_at(int pane, float x, float y);
// The window's answer: `zone` 1 the list (row, -1 for no row), 2 the tree
// (its row), 0 neither.
void drag_on(int pane, int zone, int row);
void drag_left(int pane);
// The folder (or item that takes drops) a drop would go to now; "" for none.
fx::PathStr drop_path(int pane);
// Rows of the list dragged out of the window (the button that drags is held).
bool start_drag(int pane, const std::vector<int>& rows);

// One of the user's commands (src/commands.h) on the rows selected in the pane.
bool run_command(int pane, int command, const std::vector<int>& rows);

// The context menu: Filo's own entries, and the shell's whole menu when asked
// for (src/shellmenu.h; with no rows, the menu of the folder itself).
bool row_is_folder(int pane, int row);
void open_in_new_window(int pane, int row);
void copy_paths(int pane, const std::vector<int>& rows);   // no rows: the folder's path
void properties(int pane, const std::vector<int>& rows);   // no rows: the folder's
// The Hashes window (src/hashes.h) on the one file of `rows`.
void open_hashes(int pane, const std::vector<int>& rows);
// The rows' files' hashes in the Hash column's algorithm (the settings' when
// it is not shown) onto the clipboard, read first when not kept: a hash a
// line, or with the files' names (sfv / md5sum's lines).
void copy_hashes(int pane, const std::vector<int>& rows, bool names);
// Copy hash still reading (PaneState.hashCopying): stopped, nothing copied.
void cancel_hash_copy(int pane);
// The rows' files hashed for the Hash column, over its size limit too;
// `open`: the first's hash box opens once it is (PaneState.hashEditRow).
void compute_hashes(int pane, const std::vector<int>& rows, bool open);
bool row_has_hash(int pane, int row);
void pin_row(int pane, int row);
void shell_menu(int pane, const std::vector<int>& rows);
void shell_menu_at(int pane, const std::vector<int>& rows, double x, double y);
// The pane's own window (an HWND); null when it has none.
void* pane_hwnd(int pane);
bool shift_down();
// One of Filo's windows has the keyboard again (ui/main.dil): src/ops.h clip_wake().
void clip_wake();
bool ctrl_down();
// "c:3" -> 3: the user's command a palette line names; -1 when it names none.
int  command_of(const std::string& picked);

// A line in the status bar of the pane's window (PaneState.note): for `ms`,
// or until the next one when 0; "" takes it away. A pane gone: the front window's.
void note(int pane, const std::string& text, int ms);
// Filo changed something on disk: windows that are not watched read again.
void after_change();
// Filo renamed `from` to `to` (a rename, a batch rename, an undo or redo of
// one): a window showing it, or a folder under it, goes with it; Back and
// Forward too. (Renamed or moved by another program: the window's watch sees
// where its folder went, a moment later.)
void item_renamed(const fx::PathStr& from, const fx::PathStr& to);
// The same for several (a batch rename, an undo of one), in the order given
// (the deepest first): what is kept by path follows once for all of them.
void items_renamed(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& pairs);
// Folders renamed or moved (each from -> to): the pins, Recent, the last
// folders, each folder's view, columns and sort, and the windows' kept scroll
// spots that are those folders or under them follow them. (item_renamed does
// it; a Move job's end, and a window's folder moved by another program, too.)
void paths_moved(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& pairs);
// Its two halves: what is kept by path (marks, pins, Recent, each folder's
// view, columns and sort), and the windows' kept scroll spots. A window that
// follows its folder goes between the two: navigate() reads the view kept for
// the path it goes to, and keeps the spot of the folder left by its old path.
void records_moved(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& pairs);
void spots_moved(const std::vector<std::pair<fx::PathStr, fx::PathStr>>& pairs);
// The cursor goes to `path` in the pane's window once its list has it (its name typed when `rename`).
void focus_made(int pane, const fx::PathStr& path, bool rename);
// Several items a job made (pasted, dropped, extracted): those in the pane's
// folder are selected once its list has them, the first put in view.
void select_made(int pane, const std::vector<fx::PathStr>& paths);

// Undo / redo (src/journal.h), asked from the pane's window.
void undo(int pane);
void redo(int pane);

// The tree's context menu: the same entries as a row's, on a folder's path.
bool path_is_plain(const std::string& path);     // a folder of the file system, not a drive or a place
// What a tree row's (or a drive tile's) menu offers for `path`: the shell's
// Properties and menu (not on a device, not the drive tiles), Filo's own
// properties editor (a folder or a drive's root of a disk).
bool path_shell_known(const std::string& path);
bool path_props_editable(const std::string& path);
// Whether items can be pasted or dropped into `path` (a disk's folder, a
// device's storage; not a place, the bin, a server's shares): the tree's Paste into.
bool path_can_make(const std::string& path);
// The rows of the pane's folder cannot be renamed, moved or deleted there (the
// drives of This PC, a server's shares, a device's storages): the status bar says so.
void cant_change(int pane);
// Windows' This PC, as a path the windows can go to ("::{20D04FE0-...}").
std::string this_pc_path();
// A device's storage: every folder's size added up, in one walk of all of it
// (the folder menu's "Calculate folder sizes on this storage").
void size_storage(int pane);
bool path_is_pinned(const std::string& path);
void open_path(int pane, const std::string& path);
void open_path_in_new_window(int pane, const std::string& path);
// Overview's tiles: drive `i` of drives() opened in the pane; the row of a drive's root, -1 for none.
void open_drive(int pane, int i);
int  drive_index(const std::string& root);
// The root of the Overview's tile `i` ("C:\"); "" for none.
std::string drive_root(int i);
// Typed on the tiles: the next tile after `from` (or `from` itself, for a
// prefix of more than one letter) whose name or letter starts with `prefix`;
// -1 for none.
int  drive_jump(const std::string& prefix, int from);
void clip_path(const std::string& path, bool cut);
void paste_into(int pane, const std::string& folder);
void copy_path_text(int pane, const std::string& path);   // (as shown, for a device's folder)
void rename_path(int pane, const std::string& path, const std::string& new_name);
void remove_path(int pane, const std::string& path, bool permanent);
void pin_path(const std::string& path);
void properties_path(const std::string& path);
void shell_menu_path(int pane, const std::string& path);

// Zips (src/zip.h): the rows into <name>.zip beside them, and a .zip row
// extracted -- `how` 0 here, 1 into a folder named after it, 2 somewhere picked.
bool row_is_zip(int pane, int row);
// The name compress() starts from for these rows, without ".zip" (UTF-8).
std::string zip_name(int pane, const std::vector<int>& rows);
void compress(int pane, const std::vector<int>& rows);
void extract(int pane, int row, int how);

// Batch rename (src/batch.h) of the rows; the properties editor (src/props.h)
// on the rows (none: the folder shown) or on a tree row's folder.
void batch_rename(int pane, const std::vector<int>& rows);
void edit_props(int pane, const std::vector<int>& rows);
void edit_props_path(int pane, const std::string& path);

// Pins: a pinned row of the tree moved by `by` places (Move up / down, a drag
// along the section); its place among the pins (-1: not a pin); a drag over
// the Pinned heading (its folders are pinned, src/dnd.cpp), and pinning them.
// A pin `by` places up (-) or down (the tree menu's Move up / Move down).
void move_pin(int pane, int row, int by);
// A pin dragged from tree row `row`, let go over `over_row`: moved there.
void move_pin_over(int pane, int row, int over_row);
// ...while it is dragged: the row its line is drawn at, * 2, + 1 under the
// row (0 above it); -1 for no line (it would stay where it is).
int  pin_line(int pane, int row, int over_row);
int  pin_of_row(int pane, int row);
// How many pinned folders there are (the tree menu's Move down: not on the last).
int  pin_count();
bool drop_pins(int pane);
void pin_folders(const std::vector<fx::PathStr>& paths);

// Files dropped on a pane's window (src/dnd.cpp): copied or moved into the
// folder `dest` as Filo's own job. False when it is not a folder Filo does
// this for (the shell's drop target takes it then).
bool drop_files(int pane, const std::vector<fx::PathStr>& paths, const fx::PathStr& dest, bool move);
// A drop through the window's own DropArea (os::caps().dilDrops), where the
// drag last was (drag_on): `files` from another program, none for the rows
// start_drag() took out of one of Filo's windows. Copied or moved as a drop
// is on Windows: Ctrl copies, Shift moves, else moved on one volume and
// copied to another. Onto the Pinned heading folders are pinned; onto the
// trash's row the items go there.
void drop_here(int pane, const std::vector<std::string>& files);
// A drop of a text and no files: Filo's own rows of a phone or camera, or nothing.
void drop_text(int pane, const std::string& text);

// "Open with" (os::caps().openWith, src/openwith.h): what the programs for the
// item at `path` are called, the desktop's own choice first -- asked as the
// items menu opens on it; and the rows opened with the one at `index` of the
// names last asked for.
std::vector<std::string> open_with_names(const std::string& path, bool folder);
void open_with(int pane, int index, const std::vector<int>& rows);
// "Other application..." (the Apps global, ui/tools.dil AppsWindow): the
// window opened for the rows, with every installed program; `path`: the item
// the menu was opened on, whose kind a default would be set for. Its list
// narrowed to the names that have `text`; and the one at `index` of the list
// shown started -- with `always`, also made the kind's default. False when it
// could not be started (said in the pane's status line).
void open_with_other(int pane, const std::vector<int>& rows, const std::string& path, bool folder);
void open_with_filter(const std::string& text);
bool open_with_pick(int index, bool always);

// Whether `path` is `folder` itself or somewhere inside it (case aside; a
// last backslash aside) -- a folder cannot be copied or moved there.
bool path_within(const fx::PathStr& path, const fx::PathStr& folder);

} // namespace bridge
} // namespace fx

// What src/bridge.cpp asks of the system for itself: being the one Filo, and
// what the system says to it meanwhile (a second Filo's path, the clipboard,
// drives and devices coming and going, the bin); the drives there are; a file
// opened as the system opens it; and a few questions about windows and keys.
// One implementation per system (src/win/bridge_win.cpp, ...). Included by
// those two files only.
#pragma once

#include "src/listing.h"
#include "src/os.h"

#include <functional>
#include <string>
#include <vector>

namespace fx {
namespace bridge {
namespace sys {

// ---- one Filo for every window ---------------------------------------------------

// "--instance=<name>" on the command line: a Filo of its own beside the one in
// use, told apart by `name`. Before be_the_instance().
void name_instance(const PathStr& name);

// False when another Filo (of this instance's name) is up or coming up: it was
// handed `path()` -- the folders this one was started on, as one text (UTF-8,
// bridge.cpp requests_text()), asked only then -- to open windows on, and this
// one is to end. True: this one is the
// Filo from here on, until stop_listening().
bool be_the_instance(const std::function<std::string()>& path);

// What the system says while Filo runs. Each on the frame thread, from inside
// the system's own notice: what takes long is posted by the one called.
struct Events
{
    // Another Filo was started: the text its be_the_instance() handed over
    // ("" for no folder named).
    void (*open)(const std::string& path) = nullptr;
    // Something was put on the clipboard.
    void (*clipboard)() = nullptr;
    // A volume or a device came or went (said several times over for one).
    void (*devices)() = nullptr;
    // What the bin holds changed (said once an item).
    void (*bin)() = nullptr;
    // Drive `letter` ('E') was asked to go and stays after all: its watches
    // were let go of (watch::hold_drive), and the windows on it are to be
    // watched again.
    void (*rewatch)(Char letter) = nullptr;
};

// From here on `e` is told: a second Filo's path, drives and devices, and each
// local drive asked to go (its watches are let go of here, by src/watch.h's
// hold, so that the system can eject it). What Filo puts on the clipboard is
// this listener's (src/ops.h set_clip_window).
void listen(const Events& e);
// ...and what the system only broadcasts (a card put into a reader that was
// there already), and the bin's changes. After listen().
void listen_broadcasts();
// ...and the clipboard's changes. After listen().
void listen_clipboard();
// The drives there are now are the ones heard about being asked to go: after
// one came or went.
void watch_volumes();
// All of it let go of, and Filo no longer the instance: one started now is.
void stop_listening();

// ---- this process ------------------------------------------------------------------

// Milliseconds since this process was made (before any of its code ran).
double since_process_ms();

// The folder Filo was started in, which it then leaves for one of the
// system's own: the start folder could not be deleted, renamed or its drive
// ejected for as long as Filo ran. "" when it cannot be said.
PathStr leave_start_folder();

// The user's own folder, never "".
PathStr home_path();

// ---- places ------------------------------------------------------------------------

// A server's shares ("\\server") as a listing of folders: the disk shares
// only, a hidden one marked hidden. out.error: why not.
void enumerate_shares(const PathStr& server, Listing& out);

// Every root the system names ("C:\"), one with nothing behind it too
// (os::drive_type() says so: os::kDriveNone).
std::vector<PathStr> roots();

// A drive's own name ("" for none; false when it cannot be asked) and how
// full it is (`sized`: whether it said). Can take seconds on a sleeping disk
// or a share that is gone: a thread of its own.
bool drive_facts(const PathStr& root, PathStr& label, bool& sized, uint64_t& avail, uint64_t& total);

// A root as the drives' list names it, `name` being its label or its kind:
// "Local Disk (C:)" where roots are drives; the name alone elsewhere.
PathStr root_label(const PathStr& root, const PathStr& name);

// What the system calls a kind of file ("PNG File"), by its extension as
// `key` (".png", lower case), or a folder (`dir`). The file is never touched.
// "" when the system has no name for it. Any thread.
PathStr type_name(const PathStr& key, bool dir);

// ---- opening ------------------------------------------------------------------------

// `file` opened as the system opens it (its default program; a program is
// started), in folder `dir` ("": the system's choice). What the system shows
// of its own is the Filo window's in front. Frame thread; the opening itself
// is on a thread of its own.
void shell_open(const PathStr& file, const PathStr& dir);

// What a shortcut file points to ("" when it cannot be read, or points to no
// file or folder), found again where it was moved or renamed since. Not the
// frame thread: its target may be on a share that is slow to answer.
PathStr link_target(const PathStr& file);

// The system's dialog to pick a folder, titled `title`, opening at `dir`,
// owned by `owner` (native_window()). Runs a loop of its own: not the frame
// thread. "" when it was cancelled.
PathStr pick_folder(void* owner, const Char* title, const PathStr& dir);

// The letters drawn by DIL's own rasteriser (0) or the system's (1; 2: with
// its sub-pixel smoothing), where the system has one of its own to choose
// (the setting ui.textRender); every text is drawn again when it changes.
void set_text_render(int render);

// "Mouse wheel speed"'s first choice follows the system: installs where DIL
// asks how far a notch goes there (dil::set_wheel_lines_hook), once, at start.
// Windows: nothing to install, DIL's host reads the mouse settings' lines.
// Linux: KDE's lines a notch; no other desktop has such a setting (3). macOS:
// a row for each line the system counts -- its scrolling speed is already in
// what a notch says. (The setting's hint says which: src/os.h Words::wheel.)
void follow_wheel();

// ---- the taskbar button's own menu --------------------------------------------------

// Where os::caps().jumpList: the menu of Filo's button on the taskbar lists
// `pins` and then `recent` (folders a "filo <folder>" opens; one said twice
// is listed once), each opening a window on it. Both empty: no list. Written
// on a thread of its own; any thread.
void jump_list(const std::vector<PathStr>& pins, const std::vector<PathStr>& recent);

// ---- windows and keys ---------------------------------------------------------------

// The system's own window of a DIL window (dil::Item's address as the windows
// keep it), null when it has none (any more).
void* native_window(const void* window);

// Which of `windows` (native_window()'s) was used last: the topmost of them
// that is not minimized, else the topmost. Its index; -1 for none.
int last_used(const std::vector<void*>& windows);

// A point of `window`'s own pixels as the screen's. False when it cannot be.
bool to_screen(void* window, double x, double y, int& sx, int& sy);

// Whether the key is held down now, as the last input said.
bool shift_down();
bool ctrl_down();

} // namespace sys
} // namespace bridge
} // namespace fx

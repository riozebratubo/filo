// Saved sessions (☰ > Sessions): the Filo windows open at one moment -- each
// one's folder and place (where it was on the desktop, its size, maximised
// or not) -- kept under a name, with when it was saved, in sessions.json
// beside settings.json. A window whose place is on no screen now (its
// monitor gone) is moved onto the nearest one, its size kept.
//
// One session is always the loaded one: "Default" (always there, never
// deleted) until another is loaded or saved. With When Filo starts on the
// loaded session's windows, the one loaded when Filo last ended is loaded
// again and its windows open; with the other start choices Default is loaded. With
// "Auto save session" on (sessions.autoSave), the loaded session follows the
// windows: written a moment after one opens, moves or goes to another
// folder, or closes while others stay; the windows closed together at the
// end (Filo closed, a shutdown) stay in it.
//
// A session in the menu is added to the windows open, or loaded: the windows
// open close and its own open. The Manage window renames, reorders and
// deletes them. Frame thread only.
#pragma once

#include "src/os.h"

#include "globals.dil.h"
#include "src/session.h"

#include "dil/runtime/dil_model.h"

#include <string>
#include <vector>

namespace fx {
namespace sessions {

// Read sessions.json and fill Sess's lists (start(), after the settings).
void load();
// The lists made again (the dates' format changed, auto-save switched).
void retext();

// When Filo starts, as it applies now: 0 one window at the Start folder, 1
// the windows closed last, 2 the loaded session's (Sessions on: the Sessions
// page's setting; off: General's, never 2).
int start_choice();

// The windows to open at start, as paths new_pane() takes (the loaded
// session's at their places); empty when it has none.
std::vector<std::string> start_windows();

// The open windows saved as a new session named `name` (empty: next_name()),
// the last in the list; it is the loaded one from then on.
void save(const std::string& name);
// "Session 3": the name the save dialog offers.
std::string next_name();

// Session `index`'s windows opened beside those open.
void add(int index);
// Session `index` loaded: its windows open, those open close.
void load_session(int index);
// Loading `index` asks first: auto-save off, "sessions.unsaved" is Ask first,
// and the windows open are not the loaded session's any more.
bool needs_ask(int index);
// The same for "Exit Filo": the loaded session's windows changed and the settings say to ask.
bool unsaved_ask();
// "Exit Filo": every window closed together, so an auto-saved session keeps them all.
void exit_all();
// The loaded session made the windows open now (that question's Save).
void save_loaded();

void rename(int index, const std::string& name);
void move(int index, int by);   // -1 up, +1 down
void remove(int index);         // never Default; the loaded one gone, Default is loaded

void set_auto_save(bool on);

// The Manage window wanted (Sess.openSerial moves).
void manage();

// What the bridge tells: a window opened, moved, sized or went to another
// folder; a window closed (`others`: windows are still open); the last one closed.
void windows_changed();
void window_closed(int slot, const fx::PathStr& path, const session::Geo& g, bool minimized, bool others);
void end();

// The zoom changed: every saved window's place times `k` (session::zoomed()).
void zoomed(double k);

// The Manage window's rows.
dil::Model<ui::SessionRow>* rows();

} // namespace sessions
} // namespace fx

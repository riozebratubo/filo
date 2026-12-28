// What Filo needs the system's (and the user's) leave for, and asking for it:
// the settings window's Permissions page, and the one time Filo asks for
// everything by itself after it was updated. The list and the asking are each
// system's own (src/mac/perms_mac.mm, src/win/perms_win.cpp,
// src/linux/perms_linux.cpp); src/perms.cpp has the page's rows, the worker
// that asks, and what is remembered.
#pragma once

#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include <set>
#include <string>
#include <vector>

namespace fx {
namespace perms {

// ---- the page (the frame thread) ------------------------------------------------

dil::Model<ui::PermRow>* rows();

// How each stands, read again on a worker. Never makes the system ask.
void refresh();

// Asked for: one by its id, or every one that is not given, one after another.
void ask(const std::string& id);
void ask_all();

// Filo has started: when this version has not asked yet, it does, once --
// remembered before anything is asked, so whatever comes of it, it is not
// asked again until the version changes. Only for what the system itself asks
// about (Item::asks): its settings are not opened, nor a password asked for,
// with nobody having pressed anything. Nothing to ask for: nothing is shown.
void started();

// ---- each system's half (a worker) ------------------------------------------------

enum class State
{
    Unknown,    // not asked yet, and looking would make the system ask
    Allowed,
    Refused,    // not given
    Absent,     // nothing there to ask about now (no such drive connected)
    OnDemand,   // cannot be given beforehand: the system asks each time it is needed
};

struct Item
{
    std::string id;       // no '|' in it
    std::string label;
    std::string hint;
    State       state = State::Unknown;
    bool        last  = false;   // of several, asked for after the others: it opens the system's settings, over any prompt
    // The system has a question of its own for it, put in a window of its own
    // and answered there. False: asking opens the system's settings, or wants
    // an administrator's password -- done when the user presses Ask, never by
    // Filo itself at a start (started()).
    bool        asks  = true;
};

namespace sys {

// Everything there is on this system, in the page's order. `asked`: the ids
// asked for already -- only those may be looked at where a look makes the
// system ask; the others are Unknown.
std::vector<Item> items(const std::set<std::string>& asked);

// Asks for one, and waits for the answer where the system gives one. `alone`:
// the user asked for this one, so where the system will not ask again its
// settings are opened; otherwise it is one of several.
void ask(const std::string& id, bool alone);

} // namespace sys
} // namespace perms
} // namespace fx

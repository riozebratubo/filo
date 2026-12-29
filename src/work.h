// Filo's work off the frame thread: one way to start it. (Winzee's
// shell/src/work.h, for Filo.)
//
// A read, a write, a walk, a call into the shell that may take long each run
// on a thread of their own, started by work::run(). Not by
// `std::thread(...).detach()`: a detached thread is nobody's -- not counted,
// not named, still running as the process's statics go -- and one that cannot
// be started ends Filo (the build has no exceptions: std::thread's failure is
// an abort, in the middle of whatever the user was doing).
//
// work::run() starts the thread and keeps track of it:
//   - named, so the log can say which work did not start or did not end;
//   - a thread that cannot be started is said and the work skipped, Filo
//     goes on;
//   - counted (running());
//   - none started once Filo is ending (finish()).
//
// Not a pool: much of this work is one long wait (a job that copies for an
// hour, a watcher that runs for as long as its window, a dialog of the
// system's the user leaves open), and a few fixed workers would queue
// everything else behind it. The pools Filo has are their modules' own
// (src/fastops.cpp, src/zip.cpp), joined where they are made.
//
// Filo's end does not wait for work, as it never did -- a job is told to
// stop and its journal says where it was -- but for the work that says it
// must not be cut short (`Kept`: one of Filo's own files being written),
// which finish() gives a moment.
#pragma once

#include <functional>

namespace fx {
namespace work {

enum Kind
{
    Free,   // may be cut short by Filo's end: nothing of Filo's own is half-written by that
    Kept,   // writes one of Filo's own files: Filo's end waits for it (a little)
};

// Runs `task` on a thread of its own. `name`: a literal, for the log
// ("session: save_soon"). False when it was not started (Filo is ending, or
// the system gave no thread: said in the log) -- the task is then not run at
// all, and whatever it captured is let go.
bool run(const char* name, std::function<void()> task, Kind kind = Free);

// How many pieces of work are running now (both kinds).
int running();

// Filo is ending (finish() was called).
bool ending();

// Filo's end: no new work starts, and the Kept work still running is waited
// for, `wait_ms` at most. What of it is left then is said in the log by name.
void finish(unsigned wait_ms = 3000);

} // namespace work
} // namespace fx

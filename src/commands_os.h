// What the user's commands (src/commands.h) ask of the system: starting a
// program, and the system's own dialogs to pick one, a folder or a font. One
// implementation per system (src/win/commands_win.cpp, ...).
#pragma once

#include "src/os.h"

#include <string>
#include <vector>

namespace fx {
namespace commands {
namespace sys {

// `program` started once for each of `lines` (its parameters), in `dir` ("":
// the system's choice), as the system's shell starts things (a script, a
// shortcut and a document work as a program does). Not on the frame thread: a
// share's answer can be slow. How many did not start (all of them once the
// program itself is not found); `why` then says it, as the system words it.
size_t start_lines(const PathStr& program, const PathStr& dir, const std::vector<PathStr>& lines, std::string& why);

// `program` as written ("notepad.exe") as the file the system would start for
// it, found on its search path; `program` itself when it is not found.
PathStr find_program(const PathStr& program);

// The window a dialog is to be owned by: the one in front now. Frame thread.
void* front_window();

// One of the system's dialogs, run on the calling thread (it has a loop of its
// own: not the frame thread): 0 the program a command runs, 1 a folder, 2 a
// font. `current`: what is written now, where the dialog opens. False when it
// was cancelled; else `out` is what the setting takes.
bool pick(void* owner, int what, const PathStr& current, PathStr& out);

} // namespace sys
} // namespace commands
} // namespace fx

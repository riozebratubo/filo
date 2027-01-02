// One of Filo's own files that is read once and written whole from what is in
// memory (session.json, sessions.json, keys.json, commands.json, marks.txt):
// the rule that keeps a failed read from costing the file.
//
// A file that could not be opened at start (another program holds it: a
// backup, a scanner) or that did not read as Filo's (a hand edit's typo, half
// a file) leaves Filo with nothing of it in memory -- and the next save wrote
// that nothing over everything the file had: every pin, every folder's view,
// every mark. So a file that was there and was not taken in is put aside
// (name.bad, or name.unread for one that could not be opened) before it is
// written over, and while it cannot be put aside it is not written at all.
//
// settings.json has rules of its own (src/config.cpp): it is read again while
// Filo runs, and a change made meanwhile is kept over what the file says.
#pragma once

#include "src/os.h"

#include <atomic>
#include <string>

namespace fx {
namespace own {

class File
{
public:
    // The file at `path` (the plain form) into `out`, tried a few times while
    // another program holds it. True when there is text to take in; false for
    // none yet (a first run), an empty one, or one that could not be read --
    // which of them is kept for may_write().
    bool read(const PathStr& path, std::string& out, int64_t limit, unsigned flags = 0);

    // What read() gave is not Filo's (it did not parse): kept as a bad file.
    void not_ours();

    // Before the file is written from memory: true when it may be. A file
    // that was not taken in is put aside first; false while that cannot be
    // done (the save is skipped, and asked again at the next one). Any thread.
    bool may_write(const PathStr& path);

private:
    enum State { Fine = 0, Unread = 1, Bad = 2 };
    std::atomic<int> state_{ Fine };
};

} // namespace own
} // namespace fx

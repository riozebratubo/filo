// The trash off Windows, beside src/bin.h: what the jobs and the place's
// listing ask of it (src/linux/bin_linux.cpp). On Linux the desktop's own (the freedesktop.org trash specification): a
// folder "Trash" in the user's data folder for what is on the home volume,
// and on any other volume ".Trash/<uid>" (where an administrator made a
// sticky ".Trash") or ".Trash-<uid>" at its top. Each holds "files/<name>",
// the item itself, and "info/<name>.trashinfo", where it was and when it went.
#pragma once

#include "src/listing.h"
#include "src/os.h"

#include <functional>

namespace fx {
namespace bin {

// `path` into its volume's trash; `entry`: where it is now (".../files/<name>").
// 0, or the errno that stopped it -- ENOTSUP when the volume has none and none
// could be made there (read-only, or not the user's to write). `mover`, when
// given, does the one rename in place of this process (the helper that runs
// as root, for an item in a folder the user may not change): 0 or an errno.
int put(const PathStr& path, PathStr& entry, const std::function<int(const PathStr& from, const PathStr& to)>& mover = nullptr);

// A trash entry's record taken away (the item itself was moved out or is gone).
void forget(const PathStr& entry);

// Every trash there is, as one listing: each entry by the name it had, in
// out.paths where it is, in out.origins the folder it was deleted from.
bool list(Listing& out, const std::atomic<bool>& cancel);

// `changed` (any thread) whenever what the trash holds changes: Filo's own
// puts, restores and purges, and what another program does to the home trash.
void on_changed(std::function<void()> changed);

} // namespace bin
} // namespace fx

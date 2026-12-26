// The places that are not folders on a disk: This PC, the Recycle Bin, the
// network, a phone, whatever else the Windows shell shows as a folder. They
// are read through the shell (IShellItem), which is slower than a disk
// folder's own read and can take seconds (a network that has to be looked
// for) -- always on a worker. A place is named by the shell's parsing name:
// "::{20D04FE0-...}" for This PC, and whatever the shell gives its entries.
#pragma once

#include "src/listing.h"

#include <atomic>
#include <functional>
#include <string>

namespace fx {
namespace shellfolder {

extern const fx::Char* const kThisPC;
extern const fx::Char* const kNetwork;
extern const fx::Char* const kRecycleBin;
// Filo's own place, not the shell's: Overview, the drives as tiles (This PC's
// first row in the tree). It reads as empty; its name is "Overview", nothing
// is above it, and its picture is This PC's.
extern const fx::Char* const kOverview;

// Whether `path` names such a place rather than a folder on a disk.
bool is_shell(const fx::PathStr& path);

// Reads the place into `out`: its entries by the names the shell shows, and
// in out.paths what each is opened by (a disk path where it has one: a drive
// in This PC is "C:\"). False when it could not be opened; out.error says why.
bool enumerate(const fx::PathStr& path, Listing& out, const std::atomic<bool>& cancel);

// The name the shell shows for a place ("Recycle Bin"); the path itself when it has none.
fx::PathStr display_name(const fx::PathStr& path);

// The same without waiting for the shell: the name when it is known, else the
// path's last part for now -- it is asked on a worker, and `changed` (on_names,
// called on the frame thread) says when a name has arrived. For what is drawn
// at every folder change and every letter typed (the tree's Recent and Pinned
// rows, the palette).
fx::PathStr name_soon(const fx::PathStr& path);

// The place above `path` once parent() asked for it (kept): false when it
// never was -- never asks the shell itself, so the frame thread may call it.
bool parent_known(const fx::PathStr& path, fx::PathStr& out);
// The shell asked for it, uncached (parent() keeps what it says).
fx::PathStr ask_parent(const fx::PathStr& path);
void         on_names(std::function<void()> changed);

// The place a place is in, "" for none (or the desktop).
fx::PathStr parent(const fx::PathStr& path);

} // namespace shellfolder
} // namespace fx

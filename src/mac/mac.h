// What the Mac backends (src/mac/) say to one another and to the shared POSIX
// ones (src/posix/): plain C++ on the outside, so a file that sees no Cocoa
// can ask.
#pragma once

#include "src/os.h"

#include <string>
#include <vector>

namespace fx {
namespace mac {

// A mounted volume, as the system lists it (getmntinfo).
struct Volume
{
    PathStr     at;            // where it is mounted ("/", "/Volumes/Stick")
    std::string type;          // "apfs", "hfs", "msdos", "exfat", "smbfs", "nfs"...
    std::string from;          // "/dev/disk3s1", "//user@server/share"
    bool        local    = false;
    bool        browse   = true;    // one the Finder lists (not MNT_DONTBROWSE)
    bool        readonly = false;
};
std::vector<Volume> volumes();

// What is known of the disk under `path`'s volume. Asked of the system once a
// volume, kept until volumes_changed().
struct DiskFacts
{
    std::string key;           // "disk:disk3" (the whole disk its volumes share), "net:server", else "dev:<number>"
    int         kind      = 0; // 0 not known, 1 solid state, 2 turning, 3 a share (src/sizes.h drive_kind)
    bool        removable = false;   // taken out, or outside the computer
    std::string name;          // the volume's own name ("Macintosh HD"; "" when it has none)
};
DiskFacts disk_facts(const PathStr& path);
void      volumes_changed();

// Whether a folder named with this extension (".app") is one the system
// shows as a single item (a package): os::kAttrPackage in what a folder's
// read says of it. Asked of the system once an extension; any thread.
bool package_ext(const char* ext, int len);

// The volume `path` is on finds a name whatever its case (the usual Mac volume).
bool folds_names(const PathStr& path);

} // namespace mac
} // namespace fx

// What Linux and macOS do not have: the modules Windows keeps behind
// src/shellmenu.h and src/shellfolder.h. Each answers "nothing" or "not here",
// and os::caps() keeps what would ask it off the screen. (Phones and cameras
// were here until src/posix/mtp_usb.cpp; their clipboard is
// src/posix/devclip_posix.cpp.)
#include "src/bin.h"
#include "src/places.h"
#include "src/shellfolder.h"
#include "src/shellmenu.h"

#include "src/posix/bin_posix.h"
#include "src/posix/os_posix.h"

#include "dil/runtime/dil_screen.h"

#include <unistd.h>

namespace fx {

// ---- the system's own menu and Properties: Windows' -------------------------------

namespace shell {

void context_menu(std::vector<PathStr>, PathStr, bool, std::function<void()>, std::function<void()> none)
{
    if (none)
        none();
}

void context_menu_at(std::vector<PathStr>, PathStr, bool, int, int, std::function<void()>, std::function<void()> none)
{
    if (none)
        none();
}

void properties(const std::vector<PathStr>&, std::function<void(size_t)>) {}

bool copy_text(const PathStr& text)
{
    dil::clipboard::set_text(text);
    return true;
}

} // namespace shell

// ---- the places only a shell shows -------------------------------------------------
// None here but Filo's own Overview and the trash (src/posix/bin_posix.h). (The names are kept as Windows has them:
// a session written there and read here names no place by them.)

namespace shellfolder {

const Char* const kThisPC     = "::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
const Char* const kNetwork    = "::{F02C1A0D-BE21-4350-88B0-7367FC96EF3C}";
const Char* const kRecycleBin = "::{645FF040-5081-101B-9F08-00AA002F954E}";
const Char* const kOverview   = "::files:overview";

bool is_shell(const PathStr& path) { return path.compare(0, 2, "::") == 0; }

bool enumerate(const PathStr& path, Listing& out, const std::atomic<bool>& cancel)
{
    out.dir = path;
    out.entries.clear();
    out.names.clear();
    out.paths.clear();
    out.kinds.clear();
    out.origins.clear();
    out.dirs = out.files = 0;
    out.bytes = 0;
    if (path == kRecycleBin && os::caps().trash)
        return bin::list(out, cancel);   // what every volume's trash holds, as one place
    out.error = path == kOverview ? 0 : os::err::not_found;
    return path == kOverview;
}

PathStr display_name(const PathStr& path)
{
    return path == kOverview ? PathStr(places::heading()) : path == kRecycleBin ? PathStr("Trash") : path;
}
PathStr name_soon(const PathStr& path) { return display_name(path); }

bool parent_known(const PathStr&, PathStr& out)
{
    out.clear();
    return true;
}

PathStr ask_parent(const PathStr&) { return PathStr(); }
void    on_names(std::function<void()>) {}
PathStr parent(const PathStr&) { return PathStr(); }

} // namespace shellfolder

} // namespace fx

// The places to browse from on macOS (src/places.h): the user's own folder,
// Applications, iCloud Drive where the user has it, the startup volume by its
// name, and the volumes mounted beside it (a stick, another disk, a share) as
// src/bridge_os.h's roots() finds them. (Desktop, Documents and their like
// are the first pins: src/session.cpp. The Finder's own sidebar list is not a
// program's to read.)
#include "src/places.h"

#include "src/bridge_os.h"
#include "src/mac/mac.h"

#include <sys/stat.h>

namespace fx {
namespace places {

const Char* heading() { return "Locations"; }

std::vector<Root> roots()
{
    std::vector<Root> out;
    auto leaf = [](const PathStr& p) { return p.substr(p.find_last_of('/') + 1); };
    auto add  = [&](const PathStr& path, const PathStr& label) {
        if (path.empty())
            return;
        for (const Root& r : out)
            if (r.path == path)
                return;
        out.push_back({ path, label });
    };
    // (Asked what each is, not what is in it: nothing here makes the system
    // ask the user for a folder's contents.)
    auto is_dir = [](const PathStr& p) {
        struct stat st;
        return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    };
    const PathStr home = os::known_folder(os::Folder::Home);
    add(home, "Home");
    if (is_dir("/Applications"))
        add("/Applications", "Applications");
    // iCloud Drive is a folder of the user's Library, shown by that name.
    const PathStr cloud = home + "/Library/Mobile Documents/com~apple~CloudDocs";
    if (!home.empty() && is_dir(cloud))
        add(cloud, "iCloud Drive");
    // The startup volume by its own name ("Macintosh HD"), asked once: it never goes.
    static const PathStr startup = [] {
        const std::string name = mac::disk_facts("/").name;
        return name.empty() ? PathStr("Macintosh HD") : PathStr(name);
    }();
    for (const PathStr& v : bridge::sys::roots())
        add(v, v == "/" ? startup : leaf(v));
    return out;
}

} // namespace places
} // namespace fx

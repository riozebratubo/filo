// The places to browse from on Linux (src/places.h): the user's own folder,
// the tree's root, and the volumes mounted beside it (a stick, another disk,
// a share) as src/bridge_os.h's roots() finds them. (Desktop, Documents and
// their like are the first pins: src/session.cpp.)
#include "src/places.h"

#include "src/bridge_os.h"

namespace fx {
namespace places {

const Char* heading() { return "Computer"; }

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
    add(os::known_folder(os::Folder::Home), "Home");
    for (const PathStr& v : bridge::sys::roots())
        add(v, v == "/" ? PathStr("File System") : leaf(v));
    return out;
}

} // namespace places
} // namespace fx

// "Open with": the programs the desktop says can open a kind of file, for
// Filo's own context menu where the system has no menu of its own to ask
// (os::caps().openWith; on Windows the shell's menu has the list, and nothing
// here is called).
#pragma once

#include "src/os.h"

#include <string>
#include <vector>

namespace fx {
namespace openwith {

struct App
{
    std::string id;     // what start() is given back (a desktop file's id)
    std::string name;   // as the desktop calls it, in the user's language
};

#if defined(_WIN32)
inline void apps_for(const fx::PathStr&, bool, std::vector<App>&) {}
inline bool start(const std::string&, const std::vector<fx::PathStr>&, std::string&) { return false; }
#else
// The programs for the item at `path` (`folder`: it is one), the one the
// desktop opens it with first. A file's kind is told by its name; one whose
// name says nothing is looked into, and is text or nothing. Any thread.
void apps_for(const fx::PathStr& path, bool folder, std::vector<App>& out);

// `paths` opened with the program `id`: all at once when it takes several,
// else once each. False with `why` when it could not be started.
bool start(const std::string& id, const std::vector<fx::PathStr>& paths, std::string& why);
#endif

} // namespace openwith
} // namespace fx

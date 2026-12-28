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
inline bool one_each(const std::string&) { return false; }
inline void all_apps(std::vector<App>&) {}
inline std::string kind_of(const fx::PathStr&, bool) { return std::string(); }
inline std::string kind_name(const std::string&) { return std::string(); }
inline bool set_default(const std::string&, const std::string&, std::string&) { return false; }
#else
// The programs for the item at `path` (`folder`: it is one), the one the
// desktop opens it with first. A file's kind is told by its name; one whose
// name says nothing is looked into, and is text or nothing. Any thread.
void apps_for(const fx::PathStr& path, bool folder, std::vector<App>& out);

// `paths` opened with the program `id`: all at once when it takes several,
// else once each. False with `why` when it could not be started.
bool start(const std::string& id, const std::vector<fx::PathStr>& paths, std::string& why);

// Whether start() starts the program `id` once for each item (it takes one
// file at a time), not once for them all: many items are then many programs.
bool one_each(const std::string& id);

// "Other application...": every installed program that takes a file, by name.
void all_apps(std::vector<App>& out);

// The item's kind as the desktop writes it ("image/png"; "" when it has
// none), and what the desktop calls that kind ("PNG image"; "" when unsaid).
std::string kind_of(const fx::PathStr& path, bool folder);
std::string kind_name(const std::string& kind);

// The program `id` made the one the desktop opens `kind` with from now on,
// for every program that asks: written into the user's own mimeapps.list,
// the rest of it kept. False with `why` when it could not be written.
bool set_default(const std::string& kind, const std::string& id, std::string& why);
#endif

} // namespace openwith
} // namespace fx

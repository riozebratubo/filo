// The Windows shell's own context menu -- every installed extension's entries
// (7-Zip, Git, Send to, Open with...) -- shown only when asked for ("More
// options"), so a slow extension never holds up Filo's own menu. It runs on a
// thread of its own with a window of its own: Filo's windows keep drawing
// while it is up, and while an extension loads.
#pragma once

#include "src/os.h"

#include <functional>
#include <string>
#include <vector>

namespace fx {
namespace shell {

// The menu for `paths`, at the pointer; with none, the menu of the folder
// `dir` itself (its background: New, Paste, Properties...). `extended`: the
// entries Shift adds. `done` is called on the frame thread after an entry was
// picked and ran -- not when the menu was dismissed. `none`, when no menu
// could be made for them at all (also when one of them is no longer found:
// never a menu for part of them).
void context_menu(std::vector<fx::PathStr> paths, fx::PathStr dir, bool extended, std::function<void()> done,
                  std::function<void()> none = nullptr);
// ...at a point on the screen (physical pixels): under Filo's own menu when the
// keys opened it, not wherever the pointer happens to be.
void context_menu_at(std::vector<fx::PathStr> paths, fx::PathStr dir, bool extended, int x, int y,
                     std::function<void()> done, std::function<void()> none = nullptr);

// The Properties sheet of a file or a folder; of several, one sheet for all.
// `missing` (frame thread): how many of them the shell could not find (gone
// or renamed meanwhile), when several were given -- the sheet shows the rest.
void properties(const std::vector<fx::PathStr>& paths, std::function<void(size_t)> missing = nullptr);

// Text onto the clipboard; false when it could not be (held by another program).
bool copy_text(const fx::PathStr& text);

} // namespace shell
} // namespace fx

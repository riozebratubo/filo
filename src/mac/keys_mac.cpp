// Filo's default keys on macOS (src/keys_os.h), where the Mac has its own for
// the same thing. Written as DIL writes a shortcut on every system: "Ctrl" is
// the Command key here, "Alt" is Option, "Meta" is the Control key,
// "Backspace" the key the Mac calls Delete, and "Delete" the forward one.
#include "src/keys_os.h"

namespace fx {
namespace keys {
namespace sys {

namespace {

const Other kMac[] = {
    { "back",          "Ctrl+[",             "Alt+Left" },       // Command-[, as the Finder
    { "forward",       "Ctrl+]",             "Alt+Right" },
    { "refresh",       "Ctrl+R",             "F5" },
    { "editPath",      "Ctrl+Shift+G",       "Ctrl+L" },         // Go to Folder
    { "find",          "Ctrl+F",             "" },
    { "editProps",     "Ctrl+I",             "Alt+Return" },     // Get Info
    { "delete",        "Ctrl+Backspace",     "Delete" },         // Move to Trash
    { "deleteForever", "Ctrl+Alt+Backspace", "Shift+Delete" },   // Delete Immediately
    { "copyPath",      "Ctrl+Alt+C",         "Ctrl+Shift+C" },   // Copy as Pathname
    { "redo",          "Ctrl+Shift+Z",       "Ctrl+Y" },
    { "contextMenu",   "Shift+F10",          "" },
    { "viewIcons",     "Ctrl+1",             "" },               // as Icons
    { "viewDetails",   "Ctrl+2",             "" },               // as List
    { "viewList",      "Ctrl+3",             "" },
    { "toggleTree",    "Ctrl+Alt+S",         "" },               // Show or Hide Sidebar
    { "toggleHidden",  "Ctrl+Shift+.",       "" },               // (Command-H hides the application)
};

} // namespace

const Other* other_defaults(int& count)
{
    count = (int)(sizeof kMac / sizeof *kMac);
    return kMac;
}

} // namespace sys
} // namespace keys
} // namespace fx

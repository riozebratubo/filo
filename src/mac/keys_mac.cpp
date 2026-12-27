// Filo's default keys on macOS (src/keys_os.h), where the Mac has its own for
// the same thing. Written as DIL writes a shortcut on every system: "Ctrl" is
// the Command key here, "Alt" is Option, "Meta" is the Control key,
// "Backspace" the key the Mac calls Delete, and "Delete" the forward one.
#include "src/keys_os.h"

#include <string>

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

// "Ctrl+Alt+Backspace" as a Mac's menus write it: the modifiers' signs in the
// system's order (Control, Option, Shift, Command), then the key, nothing
// between. A letter, a digit and an F key are themselves.
std::string shown(const std::string& key)
{
    static const struct
    {
        const char* name;
        const char* sign;
    } kSigns[] = {
        { "Backspace", "\xE2\x8C\xAB" },   // U+232B, the key the Mac calls Delete
        { "Delete", "\xE2\x8C\xA6" },      // U+2326, the forward one
        { "Return", "\xE2\x86\xA9" },      // U+21A9
        { "Enter", "\xE2\x8C\xA4" },       // U+2324, the number pad's
        { "Escape", "\xE2\x8E\x8B" },      // U+238B
        { "Tab", "\xE2\x87\xA5" },         // U+21E5
        { "Left", "\xE2\x86\x90" },        // U+2190
        { "Up", "\xE2\x86\x91" },          // U+2191
        { "Right", "\xE2\x86\x92" },       // U+2192
        { "Down", "\xE2\x86\x93" },        // U+2193
        { "PageUp", "\xE2\x87\x9E" },      // U+21DE
        { "PageDown", "\xE2\x87\x9F" },    // U+21DF
        { "Home", "\xE2\x86\x96" },        // U+2196
        { "End", "\xE2\x86\x98" },         // U+2198
    };
    bool   command = false, option = false, shift = false, control = false;
    size_t at = 0;
    // (A modifier's name with nothing after it is no modifier: "Ctrl++" is Command and "+".)
    for (;;) {
        if (key.compare(at, 5, "Ctrl+") == 0 && key.size() > at + 5) {
            command = true;
            at += 5;
        } else if (key.compare(at, 4, "Alt+") == 0 && key.size() > at + 4) {
            option = true;
            at += 4;
        } else if (key.compare(at, 6, "Shift+") == 0 && key.size() > at + 6) {
            shift = true;
            at += 6;
        } else if (key.compare(at, 5, "Meta+") == 0 && key.size() > at + 5) {
            control = true;
            at += 5;
        } else
            break;
    }
    std::string name = key.substr(at);
    if (name.empty())
        return key;
    for (const auto& s : kSigns)
        if (name == s.name) {
            name = s.sign;
            break;
        }
    std::string out;
    if (control) out += "\xE2\x8C\x83";   // U+2303
    if (option) out += "\xE2\x8C\xA5";    // U+2325
    if (shift) out += "\xE2\x87\xA7";     // U+21E7
    if (command) out += "\xE2\x8C\x98";   // U+2318
    return out + name;
}

} // namespace sys
} // namespace keys
} // namespace fx

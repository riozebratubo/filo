// The default keys a system has of its own for Filo's actions, where they are
// not the ones src/keys.cpp lists (Windows'): the Mac's, as the Finder and
// every Mac program have them, and on Linux the two the desktop keeps. keys.json is the same file on each:
// what the user changed, whatever the defaults were.
#pragma once

#include <string>

namespace fx {
namespace keys {
namespace sys {

struct Other
{
    const char* id;     // the action
    const char* main;   // its two default keys here ("" for none)
    const char* alt;
};

// shown(): one key as this system writes it for the user to read. What
// keys.json holds and every Shortcut is given ("Ctrl+Shift+G") stays the key
// everywhere; only a Mac writes it otherwise, in its own signs.
#if defined(__APPLE__)
// (src/mac/keys_mac.cpp)
const Other* other_defaults(int& count);
std::string  shown(const std::string& key);
#elif defined(__linux__)
// (Alt+Space is the desktop's on GNOME, KDE and the rest -- the window's own
// menu -- and never reaches a program: the marks' two keys are others here.)
inline const Other* other_defaults(int& count)
{
    static const Other kOther[] = {
        { "markNext", "Ctrl+M", "" },
        { "markPrev", "Ctrl+Shift+M", "" },
    };
    count = (int)(sizeof kOther / sizeof *kOther);
    return kOther;
}
inline std::string shown(const std::string& key) { return key; }
#else
inline const Other* other_defaults(int& count)
{
    count = 0;
    return nullptr;
}
inline std::string shown(const std::string& key) { return key; }
#endif

} // namespace sys
} // namespace keys
} // namespace fx

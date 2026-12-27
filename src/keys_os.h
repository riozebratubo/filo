// The default keys a system has of its own for Filo's actions, where they are
// not the ones src/keys.cpp lists (Windows' and Linux's): the Mac's, as the
// Finder and every Mac program have them. keys.json is the same file on each:
// what the user changed, whatever the defaults were.
#pragma once

namespace fx {
namespace keys {
namespace sys {

struct Other
{
    const char* id;     // the action
    const char* main;   // its two default keys here ("" for none)
    const char* alt;
};

#if defined(__APPLE__)
// (src/mac/keys_mac.cpp)
const Other* other_defaults(int& count);
#else
inline const Other* other_defaults(int& count)
{
    count = 0;
    return nullptr;
}
#endif

} // namespace sys
} // namespace keys
} // namespace fx

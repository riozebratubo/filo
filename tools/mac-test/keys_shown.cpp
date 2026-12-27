// The Mac's key signs (src/mac/keys_mac.cpp shown()) tried on any system: the
// function is plain C++, so it is built here as if for a Mac and each key's
// text printed as its code points.
//
//   clang++ -std=c++17 -I <filo> tools/mac-test/keys_shown.cpp -o keys_shown
//   keys_shown            every default key of the Mac's table, and the odd ones
//
// What it cannot say: whether the Mac's fonts draw each sign where Filo shows
// a key (the Keys page, a menu, a tip, the palette). That is looked at there.
#include <cstdio>
#include <string>

#define __APPLE__ 1
#include "src/keys_os.h"
#include "src/mac/keys_mac.cpp"

namespace {

// "U+2318 U+005B": what a text is, whatever the terminal draws.
std::string points(const std::string& s)
{
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        unsigned            cp = c;
        int                 n  = 1;
        if (c >= 0xF0) {
            cp = c & 0x07;
            n  = 4;
        } else if (c >= 0xE0) {
            cp = c & 0x0F;
            n  = 3;
        } else if (c >= 0xC0) {
            cp = c & 0x1F;
            n  = 2;
        }
        for (int k = 1; k < n && i + k < s.size(); ++k)
            cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
        i += n;
        char buf[16];
        if (cp > 0x20 && cp < 0x7F)
            std::snprintf(buf, sizeof buf, "%c", (char)cp);
        else
            std::snprintf(buf, sizeof buf, "<U+%04X>", cp);
        out += buf;
    }
    return out;
}

void say(const char* key) { std::printf("%-22s %s\n", key, points(fx::keys::sys::shown(key)).c_str()); }

} // namespace

int main()
{
    int                         n     = 0;
    const fx::keys::sys::Other* other = fx::keys::sys::other_defaults(n);
    for (int i = 0; i < n; ++i) {
        if (*other[i].main)
            say(other[i].main);
        if (*other[i].alt)
            say(other[i].alt);
    }
    for (const char* odd : { "", "Ctrl++", "Ctrl+,", "Ctrl+Shift+=", "Meta+Alt+Shift+Ctrl+Up", "Ctrl+", "Shift+", "F12", "Space",
                             "Ctrl+Space", "Alt+PageDown", "Home", "Shift+End", "Escape", "Shift+Tab", "Enter" })
        say(odd);
    return 0;
}

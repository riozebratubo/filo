// Where the screens are and which window was used last, on Linux and macOS:
// what src/os.h's work_area_*() and src/bridge_os.h's last_used() ask. Neither
// system is asked here -- DIL's host has told the runtime both already (the
// screens with their work areas, each time they change; the window that has
// the keyboard) -- so one file does for the two.
//
// All of it is the frame thread's to ask (the runtime's lists are its own).
//
// What is not as on Windows:
//  - The pointer's place is no program's to ask on Wayland, so "the screen the
//    pointer is on" is the screen of the window that has the keyboard: the one
//    the user is working in, which is where the pointer is but for a moment.
//  - A window is put at a place only where the desktop lets a program do so
//    (X11, macOS); a Wayland compositor places every window itself, and what
//    is worked out here changes nothing there.
#include "src/bridge_os.h"
#include "src/os.h"

#include "dil/runtime/dil_screen.h"
#include "dil/runtime/dil_windows.h"
#include "dil/support/dil_desktop.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace fx {
namespace os {

namespace {

// A screen's work area in pixels (the runtime keeps dp). False for one that
// says none.
// (On a Mac the host lists its screens in the system's points, not in dp: a
// point is the screen's own ratio of pixels, whatever a dp is.)
float px_per_unit(const dil::screen::Info& s)
{
#ifdef __APPLE__
    return s.device_pixel_ratio > 0.0f ? s.device_pixel_ratio : 1.0f;
#else
    (void)s;
    return dil::desktop::scale() > 0.0f ? dil::desktop::scale() : 1.0f;
#endif
}

bool area_of(const dil::screen::Info& s, Rect& out)
{
    if (s.avail_width <= 0.0f || s.avail_height <= 0.0f)
        return false;
    const float k = px_per_unit(s);
    out.left   = (int)std::lround(s.avail_x * k);
    out.top    = (int)std::lround(s.avail_y * k);
    out.right  = (int)std::lround((s.avail_x + s.avail_width) * k);
    out.bottom = (int)std::lround((s.avail_y + s.avail_height) * k);
    return out.right > out.left && out.bottom > out.top;
}

} // namespace

bool work_area_at_pointer(Rect& out)
{
    // (active() is null for the app's own window and when no window of Filo's
    // has the keyboard: screen_of() answers the app's own window's then.)
    return area_of(dil::screen::screen_of(dil::windows::active()), out);
}

// The screen most of `of` is on; when it is on none, the one nearest to it.
bool work_area_near(const Rect& of, Rect& out)
{
    bool        any = false;
    long long   best_over = -1, best_far = 0;
    for (const dil::screen::Info& s : dil::screen::screens()) {
        const float k = px_per_unit(s);
        Rect area;
        if (!area_of(s, area))
            continue;
        // (By the whole screen, as Windows goes: a window under a panel is on that screen.)
        const int l = (int)std::lround(s.x * k), t = (int)std::lround(s.y * k);
        const int r = (int)std::lround((s.x + s.width) * k), b = (int)std::lround((s.y + s.height) * k);
        const long long w    = (long long)std::min(of.right, r) - std::max(of.left, l);
        const long long h    = (long long)std::min(of.bottom, b) - std::max(of.top, t);
        const long long over = w > 0 && h > 0 ? w * h : 0;
        const long long dx   = of.right < l ? l - of.right : of.left > r ? of.left - r : 0;
        const long long dy   = of.bottom < t ? t - of.bottom : of.top > b ? of.top - b : 0;
        const long long far  = dx * dx + dy * dy;
        if (!any || over > best_over || (over == best_over && far < best_far)) {
            any       = true;
            best_over = over;
            best_far  = far;
            out       = area;
        }
    }
    return any;
}

} // namespace os

namespace bridge {
namespace sys {

// The window used last is the one that had the keyboard last (DIL keeps the
// order: the desktop's order of the windows is not a program's to read here),
// whether it has it now or not, closed or not. A window of a pane's own -- a
// question, a tool -- stands for the pane's.
int last_used(const std::vector<void*>& windows)
{
    for (const dil::Item* used : dil::windows::by_use())
        for (const dil::Item* w = used; w; w = dil::windows::owner(w)) {
            // (A pane knows its window by DIL's state of it: bridge.cpp set_window().)
            const void* const state = dil::windows::state_of(w);
            for (size_t i = 0; i < windows.size(); ++i)
                if (windows[i] == state)
                    return (int)i;
        }
    return -1;
}

// Windows' (os::caps().jumpList is off here: never asked).
void jump_list(const std::vector<PathStr>&, const std::vector<PathStr>&) {}

} // namespace sys
} // namespace bridge
} // namespace fx

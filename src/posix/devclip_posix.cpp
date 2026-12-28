// A phone's or camera's items copied or cut (src/devclip.h), on Linux and
// macOS: Filo's own. The device paths are kept here and pasted by any Filo
// window -- its own job, as on Windows. Another program gets no files of
// them (there is no virtual file to hand a desktop's clipboard): it is given
// the items' names as text, and that text is also how Filo knows the
// clipboard is still its own -- once it reads otherwise, something else was
// copied since and the items are no longer there to paste.
#include "src/devclip.h"

#include "src/mtp.h"
#include "src/ops.h"

#include "dil/runtime/dil_screen.h"

#include <atomic>
#include <mutex>

namespace fx {
namespace devclip {

namespace {

std::mutex           g_m;
std::vector<PathStr> g_paths;
bool                 g_cut = false;
std::string          g_text;   // what was put on the system's clipboard for them
std::atomic<uint32_t> g_puts{ 0 };

} // namespace

bool to_clipboard(const std::vector<PathStr>& paths, bool cut)
{
    if (paths.empty())
        return false;
    std::string text;
    for (const PathStr& p : paths)
        text += (text.empty() ? "" : "\n") + mtp::leaf(p);
    dil::clipboard::set_text(text);
    {
        std::lock_guard<std::mutex> g(g_m);
        g_paths = paths;
        g_cut   = cut;
        g_text  = text;
    }
    ++g_puts;   // (before the look below: Linux tells this put from a text already there by it)
    ops::clip_serial();   // (the change is Filo's own: looked at now, not taken for another program's later)
    return true;
}

// How many times items were put there (src/linux/bridge_linux.cpp's offered()).
uint32_t puts_posix() { return g_puts.load(); }

// (The frame thread's, as the clipboard is.)
bool on_clipboard()
{
    std::string mine;
    {
        std::lock_guard<std::mutex> g(g_m);
        if (g_paths.empty())
            return false;
        mine = g_text;
    }
    dil::clipboard::poll();
    if (dil::clipboard::text() == mine)
        return true;
    std::lock_guard<std::mutex> g(g_m);
    g_paths.clear();
    g_text.clear();
    return false;
}

bool from_clipboard(std::vector<PathStr>& out, bool& cut)
{
    if (!on_clipboard())
        return false;
    std::lock_guard<std::mutex> g(g_m);
    out = g_paths;
    cut = g_cut;
    return !out.empty();
}

void shutdown()
{
    std::lock_guard<std::mutex> g(g_m);
    g_paths.clear();
    g_text.clear();
}

// (No copy is made for another program here: nothing to render, none kept.)
void    set_renderer(Render) {}
bool    copied_files(std::vector<PathStr>&) { return false; }
PathStr clipboard_folder() { return PathStr(); }

} // namespace devclip
} // namespace fx

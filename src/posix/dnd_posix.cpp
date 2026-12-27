// Drag and drop on Linux and macOS (src/dnd.h), through DIL's own: a drag out
// is handed to the display (XDND, the Wayland data device, Cocoa's dragging
// session) as a list of files, and what
// is dropped on a window comes to its DropArea (ui/browser.dil), which tells
// the bridge as Windows' drop target does (bridge::drag_enter / drag_at /
// drop_here). Nothing is installed.
#include "src/dnd.h"

#include "src/bridge.h"
#include "src/mtp.h"

#include "dil/runtime/dil.h"

#include <sys/stat.h>

namespace fx {
namespace dnd {

namespace {

std::string uri_of(const PathStr& path, const char* scheme = "file://")
{
    static const char hex[] = "0123456789ABCDEF";
    std::string       out   = scheme;
    for (unsigned char c : path) {
        if (c == '/' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~')
            out += (char)c;
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

} // namespace

void install() {}

bool start_drag(const std::vector<PathStr>& paths, const PathStr&, size_t* missing, bool)
{
    // A phone's or camera's items are no files to hand another program: the
    // drag carries addresses only Filo reads (a window of Filo's takes the
    // rows it kept: bridge::drop_here), and the names as text.
    if (!paths.empty() && mtp::is_mtp(paths[0])) {
        if (missing)
            *missing = 0;
        const dil::DragOutHost host = dil::drag_out_host();
        if (!host)
            return false;
        dil::DragOut out;
        std::string  names;
        for (const PathStr& p : paths) {
            out.urls.push_back(uri_of(p, "filo-device:"));
            names += (names.empty() ? "" : "\n") + mtp::leaf(p);
        }
        out.data.push_back({ "text/plain", names });
        out.ended = [](bool) {};
        return host(out);
    }
    size_t gone = 0;
    for (const PathStr& p : paths) {
        struct stat st;
        gone += ::lstat(p.c_str(), &st) != 0 ? 1 : 0;
    }
    if (missing)
        *missing = gone;
    const dil::DragOutHost host = dil::drag_out_host();
    if (gone > 0 || paths.empty() || !host)
        return false;
    dil::DragOut out;
    std::string  plain;
    for (const PathStr& p : paths) {
        out.urls.push_back(uri_of(p));
        plain += (plain.empty() ? "" : "\n") + p;
    }
    out.data.push_back({ "text/plain", plain });
    // What took it may have moved the files away: the windows look again.
    out.ended = [](bool dropped) {
        if (dropped)
            bridge::after_change();
    };
    return host(out);
}

} // namespace dnd
} // namespace fx

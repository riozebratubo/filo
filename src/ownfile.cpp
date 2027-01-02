// See src/ownfile.h.
#include "src/ownfile.h"

#include "src/listing.h"

#include "dil/runtime/dil_log.h"

#include <cstdio>

namespace fx {
namespace own {

namespace {

PathStr leaf_of(const PathStr& path)
{
    const size_t cut = path.find_last_of(kSep);
    return cut == PathStr::npos ? path : path.substr(cut + 1);
}

} // namespace

bool File::read(const PathStr& path, std::string& out, int64_t limit, unsigned flags)
{
    out.clear();
    state_.store(Fine);
    const PathStr full = long_path(path);
    // (Half a second at most: what holds one of these at start lets go in
    // moments, and this is the frame thread.)
    for (int tries = 0; tries < 25; ++tries) {
        uint32_t e     = 0;
        bool     whole = false;
        if (os::read_file(full, out, limit, flags, &e, &whole)) {
            if (whole) {
                if (!out.empty())
                    return true;
                // Nothing came: an empty file, which is nothing to lose -- or
                // one past `limit`, which is not taken in and so is kept.
                os::Info a;
                if (!os::stat(full, a) || a.size <= 0)
                    return false;
                break;
            }
            // Opened and not read to its end: as one held.
            out.clear();
        } else if (e == os::err::not_found || e == os::err::path_not_found)
            return false;   // none yet
        os::sleep_ms(20);
    }
    state_.store(Unread);
    dil::log_warning("filo", "%s could not be read: it is put aside before it is next written", narrow(leaf_of(path)).c_str());
    return false;
}

void File::not_ours() { state_.store(Bad); }

bool File::may_write(const PathStr& path)
{
    const int state = state_.load();
    if (state == Fine)
        return true;
    const PathStr full = long_path(path);
    if (os::attrs(full) == os::kAttrNone) {   // gone meanwhile: nothing left to keep
        state_.store(Fine);
        return true;
    }
    const PathStr tail = state == Bad ? FX_T(".bad") : FX_T(".unread");
    PathStr       kept = full + tail;
    if (!os::copy_file(full, kept)) {
        // (That name held open in an editor: one with the time.)
        const os::DateTime t = os::local_now();
        Char               stamp[40];
        FX_SPRINTF(stamp, 40, FX_T("-%04u%02u%02u-%02u%02u%02u"), (unsigned)t.year, (unsigned)t.month, (unsigned)t.day,
                   (unsigned)t.hour, (unsigned)t.minute, (unsigned)t.second);
        kept += stamp;
        if (!os::copy_file(full, kept)) {
            dil::log_warning("filo", "%s not saved: the one there was not read and could not be put aside (error %lu)",
                             narrow(leaf_of(path)).c_str(), (unsigned long)os::last_error());
            return false;
        }
    }
    dil::log_info("filo", "%s put aside as %s", narrow(leaf_of(path)).c_str(), narrow(leaf_of(kept)).c_str());
    state_.store(Fine);
    return true;
}

} // namespace own
} // namespace fx

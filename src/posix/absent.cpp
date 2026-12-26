// What Linux and macOS do not have, or do not have yet: the modules Windows
// keeps behind src/bin.h, src/devclip.h, src/dnd.h, src/shellmenu.h,
// src/shellfolder.h and src/mtp_transport.h. Each answers "nothing" or "not here", and os::caps() keeps
// what would ask it off the screen. One that a later stage brings moves to a
// file of its own then.
#include "src/bin.h"
#include "src/devclip.h"
#include "src/dnd.h"
#include "src/mtp_transport.h"
#include "src/places.h"
#include "src/shellfolder.h"
#include "src/shellmenu.h"

#include "src/posix/os_posix.h"

#include "dil/runtime/dil_screen.h"

#include <unistd.h>

namespace fx {

// ---- the bin (the stage that brings the trash) -----------------------------------

namespace bin {

bool    in_bin(const PathStr&) { return false; }
bool    is_top(const PathStr&) { return false; }
PathStr entry_of(const PathStr&) { return PathStr(); }
PathStr original_of(const PathStr&) { return PathStr(); }

void restore(const std::vector<PathStr>&, std::function<void(bool)> done, const PathStr&)
{
    if (done)
        done(false);
}

void purge(const std::vector<PathStr>&, std::function<void(bool)> done)
{
    if (done)
        done(false);
}

void empty(std::function<void(bool)> done)
{
    if (done)
        done(false);
}

void drop_orphans(const std::vector<PathStr>&) {}

} // namespace bin

// ---- a device's files on the clipboard (with devices) -----------------------------

namespace devclip {

bool    to_clipboard(const std::vector<PathStr>&, bool) { return false; }
bool    from_clipboard(std::vector<PathStr>&, bool&) { return false; }
bool    on_clipboard() { return false; }
void    shutdown() {}
void    set_renderer(Render) {}
bool    copied_files(std::vector<PathStr>&) { return false; }
PathStr clipboard_folder() { return PathStr(); }

} // namespace devclip

// ---- drag and drop (the stage that brings it: DIL's own DropArea and DragOut) ------

namespace dnd {

void install() {}

bool start_drag(const std::vector<PathStr>&, const PathStr&, size_t* missing, bool)
{
    if (missing)
        *missing = 0;
    return false;
}

} // namespace dnd

// ---- the system's own menu and Properties: Windows' -------------------------------

namespace shell {

void context_menu(std::vector<PathStr>, PathStr, bool, std::function<void()>, std::function<void()> none)
{
    if (none)
        none();
}

void context_menu_at(std::vector<PathStr>, PathStr, bool, int, int, std::function<void()>, std::function<void()> none)
{
    if (none)
        none();
}

void properties(const std::vector<PathStr>&, std::function<void(size_t)>) {}

bool copy_text(const PathStr& text)
{
    dil::clipboard::set_text(text);
    return true;
}

} // namespace shell

// ---- the places only a shell shows -------------------------------------------------
// None here but Filo's own Overview. (The names are kept as Windows has them:
// a session written there and read here names no place by them.)

namespace shellfolder {

const Char* const kThisPC     = "::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
const Char* const kNetwork    = "::{F02C1A0D-BE21-4350-88B0-7367FC96EF3C}";
const Char* const kRecycleBin = "::{645FF040-5081-101B-9F08-00AA002F954E}";
const Char* const kOverview   = "::files:overview";

bool is_shell(const PathStr& path) { return path.compare(0, 2, "::") == 0; }

bool enumerate(const PathStr& path, Listing& out, const std::atomic<bool>&)
{
    out.dir = path;
    out.entries.clear();
    out.names.clear();
    out.paths.clear();
    out.kinds.clear();
    out.origins.clear();
    out.dirs = out.files = 0;
    out.bytes = 0;
    out.error = path == kOverview ? 0 : os::err::not_found;
    return path == kOverview;
}

PathStr display_name(const PathStr& path) { return path == kOverview ? PathStr(places::heading()) : path; }
PathStr name_soon(const PathStr& path) { return display_name(path); }

bool parent_known(const PathStr&, PathStr& out)
{
    out.clear();
    return true;
}

PathStr ask_parent(const PathStr&) { return PathStr(); }
void    on_names(std::function<void()>) {}
PathStr parent(const PathStr&) { return PathStr(); }

} // namespace shellfolder

// ---- phones and cameras (the stage that brings a USB transport) ---------------------

namespace mtp {
namespace sys {

Hr      hr_of(uint32_t error) { return error == 0 ? kOk : (Hr)(0x80070000u | (error & 0xFFFFu)); }
PathStr hr_text(Hr hr) { return os::error_text((uint32_t)hr & 0xFFFFu); }

void thread_begin() {}
void thread_end() {}
bool list_devices(std::vector<PathStr>& ids)
{
    ids.clear();
    return true;
}

Link* open(const PathStr&, const std::atomic<bool>*, Facts&, bool& not_ours)
{
    not_ours = false;
    return nullptr;
}

void close(Link*& link) { link = nullptr; }
void listen(Link*, std::function<void(Event, const PathStr&, const PathStr&)>) {}

Resp cmd(Link*, uint16_t, const std::vector<uint32_t>&) { return Resp(); }

Resp cmd_read(Link*, uint16_t, const std::vector<uint32_t>&, const std::function<bool(const uint8_t*, uint32_t)>&, uint32_t,
              bool, uint64_t*)
{
    return Resp();
}

Resp cmd_write(Link*, uint16_t, const std::vector<uint32_t>&, uint64_t, const std::function<bool(uint8_t*, uint32_t)>&,
               uint32_t)
{
    return Resp();
}

struct DiskFile::State
{
    os::File f;
};

bool DiskFile::create(const PathStr& path)
{
    close();
    s_ = new State;
    if (s_->f.open_write(path))
        return true;
    close();
    return false;
}

void DiskFile::reserve(uint64_t) {}

bool DiskFile::open(const PathStr& path)
{
    close();
    s_ = new State;
    if (s_->f.open_read(path))
        return true;
    close();
    return false;
}

void DiskFile::info(uint64_t& size, int64_t& mtime) const
{
    os::Info i;
    size  = 0;
    mtime = 0;
    if (s_ && s_->f.info(i)) {
        size  = (uint64_t)i.size;
        mtime = i.mtime;
    }
}

bool DiskFile::write_at(uint64_t at, const uint8_t* p, uint32_t n)
{
    uint32_t put = 0;
    return s_ && s_->f.write_at(at, p, n, put) && put == n;
}

bool DiskFile::read_at(uint64_t at, uint8_t* to, uint32_t n)
{
    uint32_t got = 0;
    return s_ && s_->f.read_at(at, to, n, got) && got == n;
}

void DiskFile::set_mtime(int64_t ticks)
{
    if (s_)
        s_->f.set_mtime(ticks);
}

void DiskFile::close()
{
    delete s_;
    s_ = nullptr;
}

} // namespace sys
} // namespace mtp

} // namespace fx

// One item's changes on the disk, as Linux and macOS make them: what the copy
// engine's primitives (src/fastops_os.h), the quick operations (src/ops.h),
// the careful engine behind Filo's own (src/posix/jobs_posix.cpp) and the
// properties editor all come down to. Each answers 0, or the errno that
// stopped it (ECANCELED when it was told to stop).
//
// The same calls can be made by a helper that runs as root, for what the user
// may not do: Elevated starts one -- this program again, through the
// desktop's own "authentication is needed" prompt (polkit's pkexec on Linux,
// AppleScript's "with administrator privileges" on macOS) -- and hands it one
// call at a time over a pipe. It lives as long as the Elevated
// does, and does nothing it is not handed.
#pragma once

#include "src/os.h"

#include <sys/types.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fx {
namespace pfile {

// What a copy is told as it goes: the bytes so far. It answers what next.
enum class Next { Go, Cancel /* the partial copy removed */, Stop /* ...kept */ };
using Step = std::function<Next(uint64_t transferred)>;

const unsigned kFresh     = 1;   // refused (EEXIST) when the copy's name is taken
const unsigned kResume    = 2;   // carried on into what is there (a copy cut off)
const unsigned kKeepOwner = 4;   // the owner and group too, where allowed (a move to another volume)

// One item copied as what it is: a file with its bytes (shared with the
// original where the volume can -- a reflink --, else copied by the kernel),
// mode, dates and extended attributes; a link as a link; a pipe or a device
// as one. Not a folder (make_dir, then carry_meta once it is filled).
int copy_item(const PathStr& src, const PathStr& dst, unsigned flags, const Step& step);

// A folder's mode, dates and extended attributes given to its copy.
int carry_meta(const PathStr& src, const PathStr& dst, bool owner);

int make_dir(const PathStr& path);
int make_file(const PathStr& path);                                  // new and empty; EEXIST when the name is taken
int remove_item(const PathStr& path);                                // a file, an empty folder, a link (the link)
int rename_item(const PathStr& from, const PathStr& to, bool replace);   // EEXIST without `replace` when `to` is there

// An item's own mode, owner, group and dates (a link: the link's, where a
// link has them). Times in FILETIME ticks.
struct Meta
{
    bool    set_mode = false, set_uid = false, set_gid = false, set_mtime = false, set_atime = false;
    mode_t  mode = 0;
    uid_t   uid  = 0;
    gid_t   gid  = 0;
    int64_t mtime = 0, atime = 0;
};
int set_meta(const PathStr& path, const Meta& m);

// The same, by the helper that runs as root.
class Elevated
{
public:
    Elevated() = default;
    ~Elevated() { close(); }
    Elevated(const Elevated&)            = delete;
    Elevated& operator=(const Elevated&) = delete;

    // Started, the user asked by the desktop. False: not allowed, or no such
    // prompt on this system (`why` says).
    bool open(PathStr& why);
    bool ok() const { return pid_ > 0; }
    // open() failed because this system has no such prompt to ask with: asking
    // again would fail the same way. (A prompt that was dismissed, or a
    // password that was wrong, is not that: it can be asked for again.)
    bool never() const { return never_; }
    void close();

    int copy_item(const PathStr& src, const PathStr& dst, unsigned flags, const Step& step);
    int carry_meta(const PathStr& src, const PathStr& dst, bool owner);
    int make_dir(const PathStr& path);
    int make_file(const PathStr& path);
    int remove_item(const PathStr& path);
    int rename_item(const PathStr& from, const PathStr& to, bool replace);
    int set_meta(const PathStr& path, const Meta& m);
    // A folder's names ("." and ".." left out), and what an item is (its mode,
    // as lstat says it): for a folder that is closed to the user.
    int list_dir(const PathStr& path, std::vector<PathStr>& names);
    int stat_item(const PathStr& path, uint32_t& mode);

private:
    int call(char op, const PathStr& a, const PathStr& b, uint32_t flags, const Meta* m, const Step* step,
             std::string* data = nullptr);

    pid_t pid_ = 0;
    int   to_  = -1, from_ = -1;
    bool  never_ = false;
};

// What main() asks first: `argv` says this process is that helper. It serves
// its pipe until it closes and the process ends there (never returns then).
void serve_if_helper(int argc, char** argv);

} // namespace pfile
} // namespace fx

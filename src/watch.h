// Watching a folder for changes: ReadDirectoryChangesW on a thread
// of its own per folder watched, the changes gathered for a moment and handed
// over as one batch. Each name that changed is looked up on that thread before
// the batch goes, so what arrives says what is there now -- an entry as the
// folder's read gives it, or that it is gone -- and applying it twice, or late,
// is harmless.
#pragma once

#include "src/listing.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fx {
namespace watch {

struct Batch
{
    // The names in the folder itself that changed, as they are now: in
    // `present` (a Listing: its entries, with their real names), or in `gone`.
    Listing                   present;
    std::vector<std::wstring> gone;
    // With a subtree watch: the folders of the folder under which something
    // changed (their names; each once).
    std::vector<std::wstring> deep;
    // With a subtree watch: where under the folder's folders something changed,
    // as a relative path of three folders at most ("a\b\c" for a change in
    // "a\b\c\d\e.txt"): the folder sizes kept that deep (src/sizes.h) are no
    // longer right. `close_moved`: an entry came, went or was renamed there
    // (what was kept under its name is not right either).
    std::vector<std::wstring> close;
    std::vector<uint8_t>      close_moved;
    // With `paths` asked for (a subfolder search is shown): everything under
    // the folder's folders that changed, by its path relative to the folder
    // ("src\ui\main.dil"), as it is now -- in `deep_present` (each entry's
    // folder in `deep_dirs`, "src\ui") or in `deep_gone` -- and the folders
    // among them that newly came (made, moved or renamed in: what is inside
    // one was never reported). `deep_overflow`: too many to say; the search
    // has to be run again.
    Listing                   deep_present;
    std::vector<std::wstring> deep_dirs;
    std::vector<std::wstring> deep_gone;
    std::vector<std::wstring> deep_added;   // relative paths of folders that came
    // The hidden and system attributes of the folders above each entry of
    // `deep_present` (under the watched folder), and of each `deep_added`
    // folder with its own: the subfolder search's walk does not go into a
    // hidden folder (when hidden items are not shown), so what changes in one
    // is not a result either -- it was put in the results as it changed.
    std::vector<uint32_t>     deep_under;
    std::vector<uint32_t>     deep_added_under;
    // The folder's own names that came (made, moved or renamed in), as
    // reported: a folder among them has its inside searched too.
    std::vector<std::wstring> added;
    bool                      deep_overflow = false;
    // Changes were lost (the system's buffer ran over): the folder has to be
    // read again and compared.
    bool overflow = false;
    // Too many of the folder's own names changed to look each up (a copy of
    // thousands into it): `present`, `gone` and `added` are empty, the folder
    // is to be read again and compared. Nothing was lost: what `deep` and
    // `close` say holds (unlike `overflow`).
    bool relist = false;
    // The watch ended: the folder went away, or can no longer be watched.
    bool     failed = false;
    uint32_t error  = 0;
    // ...with `failed`: it never began -- the folder could not be opened at all
    // (a share's folder is opened on the watch's own thread, start()). What a
    // null Handle from start() says of any other folder: not watched.
    bool unopened = false;
    // ...because the folder itself was renamed or moved (within its volume):
    // where it is now, spelt as the watch was given it ("Z:\new", not the
    // share's UNC path). "" when not known.
    std::wstring moved_to;
};

using Sink = std::function<void(std::shared_ptr<Batch>)>;   // called on the watch's thread

class Watch;
using Handle = std::shared_ptr<Watch>;

// Starts watching `dir`; `subtree`: what happens under its folders too (for
// their sizes). Null when the folder cannot be opened -- on this computer's
// own drives. A share's folder (or a mapped drive's) is opened on the
// watch's own thread: a server that does not answer held the caller (the
// frame thread) for the network's timeout, seconds to a minute. Such a one
// that cannot be opened says so through the sink (Batch.failed + unopened).
// `paths`: the full paths under the subfolders too (Batch.deep_present...).
// `folders_only`: only folders made, removed or renamed, and attributes
// changed (a folder hidden or shown), are reported (the tree's opened
// folders: files coming and going there cost nothing). Such a watch of a
// folder on this computer's own drives holds no handle on the folder: its
// drive's root is watched once, for every such folder on it, and each change
// handed to the folder it is in. (A handle on each opened folder kept every
// folder above it from being renamed or moved -- Windows refuses while
// anything under a folder is open: "the folder or a file in it is open in
// another program".)
// `mode` (a window's folder; the setting "watch.mode"): how it is followed.
//   0  a handle of its own on the folder, on a thread of its own (as above).
//      That handle keeps every folder above it from being renamed or moved by
//      any OTHER program (Filo's own operations let go first: hold_off()).
//   1  no handle: its drive's root folder is watched once, for every window
//      on the drive, and each change handed to the windows it is in or under.
//      Every file change on the drive passes through Filo for that.
//   2  no handle: the volume's change journal is read (NTFS). It says a
//      file's and its folder's ids, not names: a name is asked by the id while
//      the file is there; one gone before that (deleted, renamed away) has the
//      folder read again (Batch.relist). A drive with no journal goes as 1.
// 1 and 2 only on this computer's own drives; a share keeps its own handle.
// Such a watch ends (Batch.failed, moved_to) when its folder is renamed, moved
// or removed, as one with a handle does; when its drive is asked to go
// (hold_drive) it ends too, and is started again by its window.
Handle start(const std::wstring& dir, bool subtree, Sink sink, bool paths = false, bool folders_only = false, int mode = 0);

// Stops it; the sink is not called after this returns... except a call
// already running. Harmless on null.
void stop(Handle& h);

// Filo's own rename, move or delete of a folder: every watch holding a handle
// on a folder UNDER it (a window showing a subfolder) lets it go until the
// Hold is released -- then each opens its folder again. One whose folder was
// moved meanwhile (moved()) ends as a watch of a folder moved elsewhere does
// (Batch.failed, moved_to), one whose folder is gone as for a folder gone.
// A watch started under it before it is released is let go of at once, and
// no Reading opens a folder under it meanwhile. Each watch let go of reads
// its folder again when it opens it once more (what changed there while it
// was not watched was never heard).
// hold_off() returns once the handles are closed and the Readings under it
// have ended (2 s at most); called on a worker, never the frame thread.
struct HoldState;
class Hold
{
public:
    Hold() = default;
    Hold(Hold&& o) noexcept : s_(std::move(o.s_)) {}
    Hold& operator=(Hold&& o) noexcept
    {
        if (this != &o) {
            release();
            s_ = std::move(o.s_);
        }
        return *this;
    }
    Hold(const Hold&)            = delete;
    Hold& operator=(const Hold&) = delete;
    ~Hold() { release(); }

    // A hold was taken (and not yet released): moved() means something.
    bool active() const { return s_ != nullptr; }
    // `from` is at `to` now: what was under it is under `to`.
    void moved(const std::wstring& from, const std::wstring& to);
    void release();

private:
    friend Hold hold_off(const std::vector<std::wstring>& paths);
    friend Hold hold_drive(wchar_t drive);
    std::shared_ptr<HoldState> s_;
};
Hold hold_off(const std::vector<std::wstring>& paths);

// A whole drive ('E') is asked to go -- Eject, "Safely remove", a volume about
// to be locked (chkdsk, format): every watch on it lets go, its root's too
// (the tree's folders there end: Batch.failed), and no watch or Reading opens
// a folder on it until the Hold is released. Filo's handles there made
// Windows answer "this device is currently in use". Released when the drive
// has gone (the watches end as for a folder gone) or stays after all (they
// open their folders again and read them, as after hold_off()).
// Returns once the handles are closed (2 s at most); this one may be called
// on the frame thread -- the system waits for the answer.
// (By the letter a watch was started with: a folder reached through a link
// from another drive is not seen to be on this one.)
Hold hold_drive(wchar_t drive);

// A folder read for a while on a worker (a folder-size walk's visit_dir):
// while it lasts, a hold_off() on a folder above it waits for it. Not ok()
// when a hold is on a folder above it: it is not to be opened now -- its
// handle would keep that folder from being renamed, moved or deleted.
class Reading
{
public:
    explicit Reading(const std::wstring& dir);
    ~Reading();
    Reading(const Reading&)            = delete;
    Reading& operator=(const Reading&) = delete;
    bool ok() const { return ok_; }

private:
    std::wstring dir_;   // trimmed
    bool         ok_ = false;
};

} // namespace watch
} // namespace fx

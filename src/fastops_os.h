// What the copy / move / delete engine (src/fastops.cpp: the plan, the journal,
// the threads, the checks, carrying on) asks of the system, one item at a
// time. One implementation per system (src/win/fastops_win.cpp, ...); on
// Windows each is the code the engine had, moved.
//
// Errors are the engine's own currency throughout: an HRESULT's number (what
// Outcome::fatal carries and the job says), made from a system error by
// hr_of(). Paths are given as the engine holds them: the system's half turns
// them into what its calls take.
#pragma once

#include "src/os.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace fx {
namespace fastops {
namespace sys {

using Hr = long;   // an HRESULT
const Hr kOk = 0;
inline bool ok(Hr hr) { return hr >= 0; }
// A system error (os::err, os::last_error()) as an Hr.
Hr hr_of(uint32_t error);
// An error that is the whole job's, not one file's: every file after it would
// fail the same way (the disk full, the share or the drive gone).
bool job_wide(Hr hr);

// What an item is, asked once (a link is the link). Times in FILETIME ticks.
struct Seen
{
    uint32_t attrs = 0;
    uint64_t size  = 0;
    uint64_t time  = 0;   // written
    uint64_t made  = 0;   // created
};
bool     stat(const PathStr& p, Seen& s);
uint32_t attrs_of(const PathStr& p);   // os::kAttrNone: not there

// Two paths are one file or folder (by the volume and the item's id on it: a
// mapped drive, a junction or a subst drive spells one item two ways).
bool same_file(const PathStr& a, const PathStr& b);
// `inner`, or a folder holding it up to its root, is the folder `outer`, the same way.
bool inside_by_id(const PathStr& inner, const PathStr& outer);

// The attributes an item can be given (what set_own_attrs() takes).
const uint32_t kSettable = os::kAttrReadOnly | os::kAttrHidden | os::kAttrSystem | os::kAttrArchive | os::kAttrTemporary |
                           os::kAttrOffline | os::kAttrNotIndexed | os::kAttrPinned | os::kAttrUnpinned;
// An item's own attributes set, through the item itself: a link is the link,
// never its target. None of kSettable in `attrs`: "normal".
bool set_own_attrs(const PathStr& p, uint32_t attrs);

// A file, an empty folder or a link (the link) deleted through the item
// itself: read-only ignored, or taken off and put back when the item stays;
// the name gone at once even while another program holds the file. False with
// os::last_error() (os::err::not_empty for a folder with something in it).
bool delete_item(const PathStr& p);

// Whether `p` (its attributes `attrs`, already asked) is a link or junction --
// not a cloud placeholder or another reparse point, which are the files
// themselves. Not told: a link.
bool is_link(const PathStr& p, uint32_t attrs);

// Other programs showing these folders told they changed.
void notify_dirs(const std::vector<PathStr>& dirs);

// On a drive that is taken out (a stick, a card).
bool removable(const PathStr& p);

// A name the journal can write and read back as UTF-8 (`n` < 0: to its end).
bool journal_safe(const Char* s, int n);

// `flag` set, as copy_file() reads its `stop`.
void raise(volatile long& flag);

// One file copied, attributes, times and streams with it. `fresh`: refused
// (os::err::file_exists) when `dst` is there; else carried on into, or over,
// what is there. `restartable`: its progress kept in `dst`, so a copy cut off
// can be carried on. `*stop` set by another thread ends it, the partial `dst`
// removed. `step` is called as it goes -- `chunk` true when more bytes are in,
// `transferred` the file's so far -- and answers what next.
enum class Next { Go, Cancel /* the partial copy removed */, Stop /* ...kept, for a restartable one */ };
Hr copy_file(const PathStr& src, const PathStr& dst, bool fresh, bool restartable, volatile long* stop,
             const std::function<Next(bool chunk, uint64_t transferred)>& step);

// `from` put at `to` (over it with `replace`), a read-only flag in the way
// taken off for it and put back when `to` stays.
Hr move_into_place(const PathStr& from, const PathStr& to, bool replace);

// A link inside a folder is copied by copy_file() as the link it is. False:
// the folder goes to the system's engine whole (making a link is not every
// user's to do there).
bool copies_links();

// `name` in folder `dir` is no item of the user's but where the system keeps
// what the volume cannot hold of the item beside it (a Mac's "._name" on FAT
// and on a share: the item's extended attributes, which its own copy carries).
// A folder's copy leaves such a file out; picked by itself it is a file.
bool sidecar(const fx::PathStr& dir, const fx::Char* name);

// What a folder has beyond its attributes given to its copy, once the copy is
// filled: its mode, dates and extended attributes where a folder's are the
// user's to set (nothing on Windows, where a folder's attributes are all).
void carry_folder(const PathStr& original, const PathStr& copy);

// The same bytes in both, `b` read from the disk itself (past the cache).
// `cancelled` is asked between pieces.
bool same_bytes(const PathStr& a, const PathStr& b, const std::function<bool()>& cancelled);

} // namespace sys
} // namespace fastops
} // namespace fx

// What the POSIX backends (src/posix/, src/linux/, src/mac/) share beside
// src/os.h: the system's own forms turned into the ones the records hold.
#pragma once

#include "src/os.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

namespace fx {
namespace os {

// errno as the error number shared code tests (os::err); the calling thread's
// last_error() set from errno, false given back -- `return ok ? true : fail();`.
uint32_t error_of(int no);
bool     fail();

// Seconds and nanoseconds since 1970 as FILETIME ticks, and back.
int64_t ticks_of(int64_t seconds, long nanos);
void    unix_of(int64_t ticks, struct timespec& out);

// An item's mode as FILE_ATTRIBUTE_* bits: a folder, a link (`link_to_dir`: one
// that leads to a folder is a folder too, as a junction is), hidden for a name
// that starts with a dot (`leaf`, null: not asked), read-only for a file nobody
// may write. `flags`: the item's own flags where the system keeps some
// (st_flags on macOS: one marked hidden there is hidden, as ~/Library is).
uint32_t attrs_of(mode_t mode, const char* leaf, bool link_to_dir, uint32_t flags = 0);

// All of `len` bytes written to `fd`; the folder `path` is in put on the disk
// (a rename there is then kept through a power cut).
bool write_all(int fd, const void* buf, size_t len);
void sync_parent(const PathStr& path);

} // namespace os

// The item at `path` put at the end of `l` as enumerate() would give it (what
// a watch found changed). False when there is none.
struct Listing;
bool listing_append(Listing& l, const PathStr& path);

} // namespace fx

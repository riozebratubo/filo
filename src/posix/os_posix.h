// What the POSIX backends (src/posix/, src/linux/, src/mac/) share beside
// src/os.h: the system's own forms turned into the ones the records hold.
#pragma once

#include "src/os.h"

#include <spawn.h>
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

// "a.txt" renamed "A.txt" on a volume that finds names whatever their case
// (FAT, exFAT, NTFS, a case-folding folder): the name asked for "exists" --
// it is the item itself -- so a rename that must not replace is refused
// (EEXIST), and one that may is no rename at all (Linux's vfat keeps the name
// as it was). True when `to` is `from` under another spelling; respell() then
// renames it through a name of its own beside it, 0 or errno.
bool same_item_respelled(const PathStr& from, const PathStr& to);
int  respell(const PathStr& from, const PathStr& to);

// Another program started for the user (one that opens a file, a command, a
// program run): posix_spawn -- posix_spawnp, by PATH, with `search` -- with
// the environment Filo was started in, but for what an AppImage's runtime set
// for Filo's own image, and with SIGPIPE as a program finds it (the host has
// Filo ignore it, and what is ignored is handed down). 0 or an errno.
int spawn_program(pid_t* pid, const char* file, bool search, const posix_spawn_file_actions_t* acts, char* const argv[]);

// Where the desktop lets a new window come to the front only with a token of
// the program that had the user's last key or click (Wayland's xdg-activation):
// who makes one. Asked by spawn_program() for each program it starts, from
// any thread, and handed down as XDG_ACTIVATION_TOKEN (and DESKTOP_STARTUP_ID,
// which older programs read); "" for none. Without it a document opened in a
// program that already runs stayed behind Filo's window.
void set_launch_token(std::string (*make)());

// A started program's end taken when it comes, so it does not stay a zombie:
// every one of them waited for by one thread (the kernel says which ended),
// where each had a thread of its own parked until its program closed.
void reap(pid_t pid);

} // namespace os

// The item at `path` put at the end of `l` as enumerate() would give it (what
// a watch found changed). False when there is none.
struct Listing;
bool listing_append(Listing& l, const PathStr& path);

} // namespace fx

// Zip archives, made and opened by Filo itself (miniz, vendored in
// third_party/miniz): ZIP64 for anything over 4 GB, names in UTF-8, every byte
// through the system's own files (os::File: long paths, any characters), none
// of miniz's stdio. Runs on the job's thread
// (src/jobs.h); `Control` says how far it got and lets it be paused or cancelled.
#pragma once

#include "src/os.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fx {
namespace zip {

struct Control
{
    // False: stop now (cancelled). Also where a paused job waits.
    std::function<bool()> keep_going;
    // The item being worked on, and the bytes done of all of them.
    // Called from several threads at once by extract() (its workers): `done`
    // grows, but two calls may come in either order.
    std::function<void(const fx::PathStr& item, uint64_t done, uint64_t total)> progress;
    // extract(): how many entries are written at once (1 on a hard disk, where
    // more seek back and forth); 0 or less: the machine's cores, at most 4.
    // compress(): at most this many files read and deflated ahead at once (0
    // or less: the machine's cores less one, at most 8).
    int threads = 0;
};

// `sources` (files and folders, with everything under them) into a new
// archive `zip_path`, each by its own name at the archive's top. A failed or
// cancelled archive is deleted. `error` says why it failed.
// `skipped`: a file that cannot be read is left out and listed there ("path
// (why)") instead of ending the archive; without it, the first one ends it.
bool compress(const std::vector<fx::PathStr>& sources, const fx::PathStr& zip_path, Control& c, fx::PathStr& error,
              std::vector<fx::PathStr>* skipped = nullptr);

// Everything in `zip_path` into the folder `dest` (made when missing).
// `strip_top`: the archive's one top folder is not made again inside `dest`
// (its contents go straight in). `made` gets what was made at the top of `dest`.
// A folder whose name a file has (a case apart: "docs" and "Docs/" from
// another system) is made beside it as "Docs (2)".
// `skipped`: an entry that cannot be written (refused, damaged, encrypted) is
// left out and listed there ("path (why)") instead of ending the extract; a
// full disk still ends it. Without it, the first such entry ends it.
bool extract(const fx::PathStr& zip_path, const fx::PathStr& dest, bool strip_top, Control& c,
             std::vector<fx::PathStr>& made, fx::PathStr& error, std::vector<fx::PathStr>* skipped = nullptr);

// Whether the archive holds one folder at its top and nothing else beside it.
bool single_top_folder(const fx::PathStr& zip_path);

// The settings: how hard compress() works (0 fast, 1 normal, 2 best), and
// whether names without the UTF-8 flag are read by this computer's OEM code
// page (as Explorer reads them) or by code page 437 (the format's own). Any thread.
void configure(int level, bool oem_names);

// Whether a path names a .zip file (by its extension).
bool is_zip(const fx::PathStr& path);

} // namespace zip
} // namespace fx

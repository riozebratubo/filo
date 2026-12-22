// Finding by name under a folder, live: the subtree is walked on a few threads
// with the same fast read a folder is listed with, and what matches is handed
// over as it is found. No index: always what is on disk now, on any drive,
// and stopped the moment `cancel` is set.
#pragma once

#include "src/listing.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fx {

// Some of what a walk found.
struct Found
{
    std::vector<Entry>        entries;   // names in `names`, as a Listing's
    std::vector<wchar_t>      names;
    std::vector<uint32_t>     dir_of;    // for each entry, which of `dirs` it is in
    std::vector<std::wstring> dirs;      // folders under the root, relative to it: "", "src", "src\ui"
    std::vector<uint8_t>      kind;      // for each entry, 2: holds the needle as written, 1: its letters in order
};

// Walks everything under `root`. `needle` is folded (fold_search()). `on_chunk` is
// called on a worker thread with matches as they are found; `on_done` once, on
// a worker thread, when the whole subtree was walked -- not when cancelled.
// Folders that are links (junctions, symlinks) are not gone into, and an entry
// with any of `skip_attrs` (hidden, system) is as if it were not there.
// `hide_ext`: extensions are not shown, so a file's name is matched without
// its own (a pattern still sees the whole name).
void walk(const std::wstring& root, const std::wstring& needle, bool partial,
          std::shared_ptr<std::atomic<bool>> cancel, std::function<void(std::shared_ptr<Found>)> on_chunk,
          std::function<void()> on_done, int threads = 4, uint32_t skip_attrs = 0, bool hide_ext = false);

} // namespace fx

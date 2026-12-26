// Folder sizes: everything under a folder added up, on a few
// threads, with the same fast read a folder is listed with. Links (junctions,
// symlinks) are not gone into, so nothing is counted twice; hidden and system
// files count, as in a folder's Properties. Sizes are what the files hold
// (their length), not the space they take on the disk.
//
// What was added up is kept in memory while Filo runs (never on disk): the
// folders a walk passed through, down to a few levels, so opening one of them
// shows its folders' sizes at once.
#pragma once

#include "src/os.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fx {
namespace sizes {

// Whether sizes are added up for the folders of `dir`: the settings
// (sizes.calculate, and sizes.ssd / sizes.hdd / sizes.network by the kind of
// drive it is on). Frame thread; each drive is asked about once.
bool wanted(const fx::PathStr& dir);

// A size kept from an earlier walk; `age_ms` how long ago it was added up;
// `partial`: some folder under it could not be read (no access), so it is at
// least that much.
bool cached(const fx::PathStr& path, int64_t& bytes, int64_t& age_ms, bool* partial = nullptr);
// A folder is no longer as it was added up (something under it changed): its
// size and those of the folders holding it are let go.
void forget(const fx::PathStr& path);
// ...and those kept for everything under it too: an entry came, went or was
// renamed there (a folder renamed back would find its old inside's sizes).
void forget_tree(const fx::PathStr& path);

// The kind of drive `dir` is on: 1 SSD (or RAM disk), 2 hard disk (or a CD),
// 3 network, 0 not known. Frame thread (as wanted()).
int drive_kind(const fx::PathStr& dir);

// How many folders to read at once under `dir`: `asked` (the settings), but one
// on a hard disk -- its head goes back and forth between the folders read at
// once, and several are slower than one. Frame thread (as wanted()).
int threads_for(const fx::PathStr& dir, int asked);

// Drives came or went: the kind of each (SSD, hard disk, network) is asked again.
// Frame thread.
void drives_changed();

// A walk running, to steer: which of its roots go first.
class Walk
{
public:
    virtual ~Walk() = default;
    // `rank[i]` is how soon root i is wanted, lower first (the row it shows
    // on, say). The threads take the folders still to read of the best-ranked
    // root that has any; a root already being read is not stopped, the next
    // folder a thread takes follows the new ranks. Any thread.
    virtual void rank(const std::vector<uint32_t>& rank) = 0;
};

// Adds up each of `roots` (full paths), in the order `rank` gives (see
// Walk::rank; empty: as given). `done(i, bytes, partial)` is called on a worker
// thread as root i is complete (`partial`: a folder under it could not be
// read, its size is a floor); `all_done()` once, when every one is (not when
// cancelled). Everything stops once `cancel` is set.
// `reuse_since`: a folder under a root (two levels down at most) whose size was
// kept at that time or later is not walked again, its kept size is taken --
// for a folder watched since then, under which every change let go of what was
// kept (forget / forget_tree). max(): everything is walked.
std::shared_ptr<Walk> walk(std::vector<fx::PathStr> roots, std::vector<uint32_t> rank,
                           std::shared_ptr<std::atomic<bool>> cancel, int threads,
                           std::function<void(size_t index, int64_t bytes, bool partial)> done,
                           std::function<void()> all_done,
                           std::chrono::steady_clock::time_point reuse_since = std::chrono::steady_clock::time_point::max());

} // namespace sizes
} // namespace fx

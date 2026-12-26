// File hashes: CRC-32, MD5, SHA-1 and SHA-256 of a file's content, for the
// details view's Hash column (one algorithm at a time, picked in the header's
// menu) and for the Hashes window ("Hashes..." on one file), which works out
// all four in one read when its Compute button is pressed.
//
// The column hashes the files on screen first (and every file of the folder
// when it is sorted by hash), on up to four worker threads (one file at a
// time on a hard disk), files up to the size the
// settings give (hashes.maxMB); hard disks and network places only when the
// settings say so. What was worked out is kept in memory while Filo runs (by
// path, size and modified time: a file written since is hashed again), never
// on disk; the window's results are kept the same way, so the column shows a
// hash the window worked out even for a file too large for it.
//
// CRC-32 is miniz's (already in Filo for its zips); the rest dil::crypto's.
// Hex in lower case, as md5sum and sha256sum print it.
#pragma once

#include "src/os.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fx {
namespace hashes {

enum Algo
{
    Crc32  = 0,
    Md5    = 1,
    Sha1   = 2,
    Sha256 = 3,
    kAlgos = 4,
};

// The column's field for an algorithm (7..10: listing.h SortKey) and back (-1: no hash field).
inline int field_of(int algo) { return 7 + algo; }
inline int algo_of(int field) { return field >= 7 && field <= 10 ? field - 7 : -1; }

std::string hex(const std::string& digest);

// A digest kept for the file as it was (`size`, `mtime`), in `algo`.
bool cached(const fx::PathStr& path, int64_t size, int64_t mtime, int algo, std::string& digest);

// ---- the column's worker ------------------------------------------------------------

struct Job
{
    fx::PathStr  path;
    int64_t      size;
    int64_t      mtime;
};

// What `pane` wants hashed in `algo` now, most wanted first: replaces what
// it asked before and was not begun (and stops a file being read for it that
// is no longer asked for -- or asked for in another `gen` or `algo`: its
// digest would be dropped, and the cell stayed "..."). Each digest comes back
// through done() on the frame thread -- "" when the file could not be read.
// An empty `jobs` drops the pane's. `lanes`: how many of the pane's files are
// read at once (1 on a hard disk, where more are slower; up to 4).
void want(int pane, uint32_t gen, int algo, std::vector<Job> jobs, int lanes);
// `jobs` put first among what the pane asked (in this `gen` and `algo`),
// the rest kept: the rows scrolled into view of a folder sorted by hash,
// whose whole ask is not made again at each scroll.
void want_front(int pane, uint32_t gen, int algo, std::vector<Job> jobs, int lanes);

// `jobs` in `algo`, whatever their size (asked for by hand: Copy hash), on a
// thread of their own; `done` gets the digests in the same order ("" for one
// that could not be read) on the frame thread -- not when `cancel` was set.
// Those kept are not read again; with all kept, `done` is called before this
// returns, and it returns nullptr. `files` counts the files done so far.
struct Many
{
    std::atomic<bool> cancel{ false };
    std::atomic<int>  files{ 0 };
};
std::shared_ptr<Many> many(std::vector<Job> jobs, int algo, std::function<void(std::vector<std::string>)> done);

// Set once by the bridge: a job's result, on the frame thread.
using DoneFn = void (*)(int pane, uint32_t gen, int algo, const fx::PathStr& path, int64_t size, int64_t mtime,
                        const std::string& digest);
void on_done(DoneFn fn);
// Set once by the bridge: the Hashes window kept new hashes (the columns
// take them), on the frame thread.
using KeptFn = void (*)();
void on_kept(KeptFn fn);

// ---- the Hashes window (ui/tools.dil HashesWindow, the Hash global) -------------------

// The file the window shows: its texts, nothing worked out yet. Frame thread.
void open(const fx::PathStr& path, int64_t size, int64_t mtime, const std::string& size_text,
          const std::string& time_text);
// All four, in one read, with progress; cancel() (or the window closed) stops it.
void compute();
void cancel();
// Onto the clipboard: one text, or all four ("CRC-32: ..." a line each).
void copy(const std::string& text);
void copy_all();
// A hash typed or pasted to check against those worked out: its algorithm
// by its length (8, 32, 40, 64 hex digits; spaces and case not counted). A
// line of a checksum file is taken too -- "hash  name" (md5sum, sha256sum,
// Copy hash's own), "name CRC" (.sfv), "SHA256 (name) = hash": its first
// word that is a hash of one of those lengths.
// Said in Hash.verdict / verdictState, again when the hashes come.
void verify(const std::string& text);
// The same, as a number: 0..3 it matches that algorithm,
// 10..13 it differs from it; -1 nothing typed, -2 not a hash, -3 that one
// not worked out. `have`: the four hashes in hex, "" for one not worked out.
int verdict_of(const std::string& text, const std::string have[kAlgos]);

} // namespace hashes
} // namespace fx

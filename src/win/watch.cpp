// Watching a folder for changes -- see watch.h.

#include "src/watch.h"
#include "src/work.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include "dil/runtime/dil_log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace watch {

namespace {

// Changes are handed over once none came for this long...
const int kQuietMs = 150;
// ...or this long after the first one waiting, whichever is sooner: a folder
// that never stops changing (a log being written) is still shown.
const int kMostMs = 600;

const DWORD kFilter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES |
                      FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION;

// Past this many paths under the subfolders in one batch, they are not each
// looked up: the batch says deep_overflow (the search is run again).
const size_t kMostPaths = 4000;

// Past this many of the folder's own names in one batch, they are not each
// looked up either (one trip to the disk a name, a round trip each on a share):
// the batch says relist, and the folder is read once instead.
const size_t kMostNames = 2000;

// The system's buffer for one watch: 64 KB is the most a network share takes.
// A watch of folders coming and going only (the tree's) hears little: 8 KB.
const DWORD kBufferBytes       = 64 * 1024;
const DWORD kBufferBytesFolder = 8 * 1024;

// The folders-only filter (the tree's watches, and the drive roots that serve them).
const DWORD kFolderFilter = FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES;

// How long hold_off() waits for the handles to be closed.
const int kHoldWaitMs = 2000;

using clock = std::chrono::steady_clock;

// `key` folded, as names are compared: one entry per name, however often it changed.
std::wstring key_of(const wchar_t* s, int n)
{
    std::wstring k(s, (size_t)n);
    fold(k);
    return k;
}

void add_entry(Listing& l, const WIN32_FIND_DATAW& fd)
{
    const wchar_t* name = fd.cFileName;
    const int      len  = (int)wcslen(name);
    Entry          e;
    e.name  = (uint32_t)l.names.size();
    e.len   = (uint16_t)len;
    e.attrs = fd.dwFileAttributes;
    e.mtime = ((int64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
    e.ctime = ((int64_t)fd.ftCreationTime.dwHighDateTime << 32) | fd.ftCreationTime.dwLowDateTime;
    const bool is_dir = (e.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    e.size            = is_dir ? 0 : (((int64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
    e.ext             = (uint16_t)len;
    if (!is_dir)
        for (int i = len - 1; i > 0; --i)
            if (name[i] == L'.') {
                e.ext = (uint16_t)i;
                break;
            }
    l.names.insert(l.names.end(), name, name + len);
    l.entries.push_back(e);
    if (is_dir)
        ++l.dirs;
    else {
        ++l.files;
        l.bytes += e.size;
    }
}

// A Hold's watches say they have let go of their folders (or ended).
std::mutex              g_ack_m;
std::condition_variable g_ack_cv;

// "D:\a" -> "D:\a" without a last '\' ("D:\" -> "D:").
std::wstring trimmed(const std::wstring& p)
{
    std::wstring out = p;
    while (out.size() > 2 && out.back() == L'\\')
        out.pop_back();
    if (out.size() == 3 && out[1] == L':' && out[2] == L'\\')
        out.pop_back();
    return out;
}

// `dir` is under `path` (not `path` itself), in any case. `path` trimmed.
bool under(const std::wstring& dir, const std::wstring& path)
{
    return !path.empty() && dir.size() > path.size() + 1 && dir[path.size()] == L'\\' &&
           ::CompareStringOrdinal(dir.data(), (int)path.size(), path.data(), (int)path.size(), TRUE) == CSTR_EQUAL;
}

// A Reading of `dir` is held off by a hold on `top` (both trimmed): under it,
// or -- a drive's hold (hold_drive: "E:") -- its root itself, whose handle
// keeps the drive from going just as one under it does. (A folder's own
// handle does not keep it from being renamed: only those under it.)
bool reading_held(const std::wstring& dir, const std::wstring& top)
{
    if (under(dir, top))
        return true;
    return top.size() == 2 && top[1] == L':' && dir.size() == 2 &&
           ::CompareStringOrdinal(dir.data(), 2, top.data(), 2, TRUE) == CSTR_EQUAL;
}

// Under g_ack_m: the folders the holds now on are on (trimmed; one entry a
// hold a folder), and the folders being read by a Reading (their trimmed
// paths). hold_off() waits for those under its own; a Reading under one is
// refused.
std::vector<std::wstring>        g_held_tops;
std::vector<const std::wstring*> g_reading;

// The folder a watch reads, opened for its changes ("D:" as its root).
HANDLE open_watched(const std::wstring& dir)
{
    std::wstring open = dir;
    if (open.size() == 2 && open[1] == L':')
        open += L'\\';
    return ::CreateFileW(long_path(open).c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
}

// A folder's last-write time, as the volume keeps it (0: not known). On NTFS
// and ReFS it moves whenever an entry comes, goes or is renamed in it.
uint64_t write_time(const std::wstring& dir)
{
    std::wstring open = dir;
    if (open.size() == 2 && open[1] == L':')
        open += L'\\';
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!::GetFileAttributesExW(long_path(open).c_str(), GetFileExInfoStandard, &a))
        return 0;
    return ((uint64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
}

// (Below, after Watch.)
std::wstring final_path(HANDLE h);
std::wstring moved_as(const std::wstring& dir, const std::wstring& where, const std::wstring& here);
std::wstring path_by_id(wchar_t drive, uint64_t fid, HANDLE hint = nullptr);
std::wstring path_by_id128(wchar_t drive, const FILE_ID_128& fid);
std::wstring leaf_by_id(HANDLE hint, uint64_t fid);

// The filter of a watch that follows a window's folder (kFilter), the drive's
// root's buffer when it serves windows (a local drive takes more than a
// share's 64 KB; every file change on the drive passes through it), and how
// many ids a journal root keeps paths and names for.
const DWORD  kBufferBytesFull = 256 * 1024;
const size_t kMostIds         = 50000;

} // namespace

// One watched folder: its handle, the read that is out on it, and the changes
// heard and not yet handed over. All of it but `m` and `stopped` belongs to
// the thread that serves the watch -- its own (run()), or the one every
// shared watch is served by (Pool).
class Watch
{
public:
    std::wstring dir;
    bool         subtree = false;
    bool         paths   = false;
    DWORD        filter  = kFilter;
    Sink         sink;
    HANDLE       handle     = INVALID_HANDLE_VALUE;
    HANDLE       stop_event = nullptr;   // a watch with a thread of its own
    bool         shared     = false;     // served by the Pool
    bool         remote     = false;     // on a share or a mapped drive (run(): asked where it is less often)
    std::mutex   m;                      // held while the sink runs, and by stop()
    bool         stopped = false;        // under m

    std::vector<DWORD> buffer;
    OVERLAPPED         ov{};
    bool               reading = false;   // a read is out: its completion is still to come

    std::unordered_map<std::wstring, std::wstring> names;        // folded -> as reported
    std::unordered_map<std::wstring, std::wstring> deep;
    // folded -> (as reported, cut to three folders; moved: came, went or renamed)
    std::unordered_map<std::wstring, std::pair<std::wstring, bool>> closeby;
    std::unordered_map<std::wstring, std::wstring> deep_paths;   // folded -> as reported (`paths`)
    std::unordered_set<std::wstring>               came;         // folded paths added or renamed in
    bool              deep_over = false;
    bool              overflow  = false;
    bool              relist    = false;   // too many own names to look up (kMostNames)
    bool              waiting   = false;
    clock::time_point first_at, last_at;

    // A drive's root (the Pool's): every change under it is handed to the
    // watches of the folders it is in (`subs`, by their folded path under the
    // root, "" the root's own). Their watches hold no handle (`sub`): a
    // handle on each opened folder of the tree kept the folders above it
    // from being renamed. Both the Pool thread's.
    bool                                                                  routes = false;
    std::unordered_map<std::wstring, std::vector<std::shared_ptr<Watch>>> subs;
    std::wstring                                                          route_key;   // route()'s, kept between events
    bool                                                                  sub   = false;
    wchar_t                                                               drive = 0;   // sub: its root's letter
    std::wstring                                                          rel;         // sub: folded, under the root
    // A root: its volume keeps folders' last-write times (NTFS, ReFS), so an
    // overflow re-reads only the folders written since (route()). A sub: its
    // folder as the drive names it ("D:\a\b", through no link), and its
    // last-write time when last looked at (0: not yet).
    bool                                                                  times_ok   = false;
    std::wstring                                                          real;
    uint64_t                                                              seen_write = 0;

    // ---- a window's folder followed with no handle of its own (start()'s `mode`) ----
    //
    // `win`: such a watch. It is one of the `wins` of a root of its drive --
    // `kind` 1: the drive's root folder read with the whole filter (every
    // change on the drive, each handed to the windows it is under); `kind` 2:
    // the volume's change journal (NTFS), which says the file's and its
    // folder's ids, not names. (`kind` 0: the tree's folders-only root, above.)
    // A handle on the folder shown kept every folder above it from being
    // renamed or moved by any other program.
    bool                                win  = false;
    int                                 mode = 0;      // win: 1 the drive's root, 2 the change journal (root when it has none)
    int                                 kind = 0;      // a root's
    std::vector<std::shared_ptr<Watch>> wins;          // a root's (kind 1, 2): the Pool thread's
    uint64_t                            fid = 0;       // win: its folder's file id on the volume
    // win: the same id whole (FILE_ID_INFO), what still_here() asks by. ReFS
    // ids are 128-bit: `fid` (BY_HANDLE_FILE_INFORMATION's 64 bits) is not one
    // there, and a window on a Dev Drive took its renamed folder for gone.
    FILE_ID_128                         fid128{};
    bool                                has_fid128 = false;
    std::wstring                        real_key;      // win: `real` folded, no '\' at its end ("d:\a\b", "d:")
    // win: a folder at or above its own was renamed, moved or removed: where
    // its folder is now is asked (by its id) when it next hands over.
    bool                                ask_where = false;
    bool                                ended     = false;   // win: it said it failed; nothing more is handed to it
    // A journal root: the journal read, where the next read starts, when a
    // read that brought nothing is asked again; the folders' paths and the
    // files' names by their ids, as far as they were asked (both let go when
    // a folder is renamed or removed, or when they grow large).
    // The journal is read on a thread of the root's own (Pool::usn_reader),
    // with plain waiting reads through `usn_h`: read as the other watches are
    // -- overlapped, on the Pool's port -- a read that had waited came back
    // "invalid user buffer" (1784) now and then. What it reads is handed to
    // the Pool's thread (`usn_in`, under usn_m), which alone hands it out;
    // `handle` is that thread's own, for asking paths and names by id.
    uint64_t                                     journal  = 0;
    int64_t                                      next_usn = 0;
    HANDLE                                       usn_h    = INVALID_HANDLE_VALUE;   // the reader's; closed by it
    std::atomic<bool>                            usn_quit{ false };
    std::mutex                                   usn_m;
    std::vector<std::vector<uint8_t>>            usn_in;       // under usn_m: what was read, not yet handed out
    bool                                         usn_lost   = false;   // under usn_m: records were lost (the journal wrapped, or is another)
    DWORD                                        usn_err    = 0;       // under usn_m: it can no longer be read
    bool                                         usn_closed = false;   // under usn_m: the reader ended, its handle closed
    std::unordered_map<uint64_t, std::wstring>   dir_paths;   // folder id -> "D:\a\b" ("" when it cannot be said)
    std::unordered_map<uint64_t, std::wstring>   leafs;       // file id -> its name

    // Holds (hold_off): how many are on it; it has let go of its folder for
    // them (`acked`, or ended); where its folder went meanwhile (under m).
    std::atomic<int>  held{ 0 };
    std::atomic<bool> acked{ false };
    std::wstring      moved_after;
    HANDLE            ctl_event   = nullptr;   // own thread: a hold came or went
    bool              paused      = false;     // the serving thread's: let go for a hold
    bool              cancel_hold = false;     // the Pool's: its read taken back for a hold

    ~Watch()
    {
        if (stop_event)
            ::CloseHandle(stop_event);
        if (ctl_event)
            ::CloseHandle(ctl_event);
        if (handle != INVALID_HANDLE_VALUE)
            ::CloseHandle(handle);
    }

    // Let go of for a hold, or ended: a hold_off() waiting hears it.
    void acknowledge()
    {
        {
            std::lock_guard<std::mutex> lock(g_ack_m);
            acked = true;
        }
        g_ack_cv.notify_all();
    }

    // The folder opened again after a hold. False: the watch ended (fail()
    // said why): its folder was moved (Hold::moved), or is not there.
    bool reopen()
    {
        std::wstring to;
        {
            std::lock_guard<std::mutex> lock(m);
            to.swap(moved_after);
        }
        if (!to.empty()) {
            fail(ERROR_FILE_NOT_FOUND, to);
            return false;
        }
        const HANDLE h = open_watched(dir);
        if (h == INVALID_HANDLE_VALUE) {
            fail(::GetLastError());
            return false;
        }
        handle = h;
        return true;
    }

    // Its folder opened again after a hold: what changed there meanwhile was
    // never heard (a Move cancelled halfway took files out of it), so it is
    // read again, as after an overflow. (It kept the rows it had.)
    void missed()
    {
        overflow       = true;
        const auto now = clock::now();
        if (!waiting)
            first_at = now;
        last_at = now;
        waiting = true;
    }

    // A sub's folder written since it was last looked at (an entry came, went
    // or was renamed there). Not known: true. The time seen is kept.
    bool written_since_seen()
    {
        const uint64_t now = write_time(real);
        if (now != 0 && now == seen_write)
            return false;
        seen_write = now;
        return true;
    }

    // A root's changes, each to the watch of the folder it is in.
    void route(DWORD got)
    {
        const auto now   = clock::now();
        auto       touch = [&now](Watch& s) {
            if (!s.waiting)
                s.first_at = now;
            s.last_at = now;
            s.waiting = true;
        };
        if (got == 0) {
            // More than the buffer held (one buffer for the whole drive: a
            // burst of folders made anywhere on it). Each folder written
            // since it was last looked at is read again -- all of them where
            // the volume keeps no such times. (Every open folder of the tree
            // was read again at each overflow.) A folder only hidden or shown
            // under one moves no time: missed until its next change or F5.
            for (auto& it : subs)
                for (auto& s : it.second) {
                    if (times_ok && !s->written_since_seen())
                        continue;
                    s->overflow = true;
                    touch(*s);
                }
            return;
        }
        const uint8_t* at = (const uint8_t*)buffer.data();
        for (;;) {
            const FILE_NOTIFY_INFORMATION* fni  = (const FILE_NOTIFY_INFORMATION*)at;
            const wchar_t*                 name = fni->FileName;
            const int                      len  = (int)(fni->FileNameLength / sizeof(wchar_t));
            int                            cut  = len;
            while (cut > 0 && name[cut - 1] != L'\\')
                --cut;
            // name[0, cut - 1) is the folder it is in ("" the root), name[cut, len) its name.
            if (cut < len) {
                // Its folder's key in one buffer kept between events: most of a
                // drive's changes are in no folder the tree has open, and each
                // made a string of its own only to miss here.
                route_key.assign(name, (size_t)(cut > 0 ? cut - 1 : 0));
                fold(route_key);
                const auto it = subs.find(route_key);
                if (it != subs.end()) {
                    const std::wstring leaf(name + cut, (size_t)(len - cut));
                    const std::wstring key  = key_of(name + cut, len - cut);
                    const bool         came = fni->Action == FILE_ACTION_ADDED || fni->Action == FILE_ACTION_RENAMED_NEW_NAME;
                    for (auto& s : it->second) {
                        if (!s->relist) {
                            s->names.emplace(key, leaf);
                            if (s->names.size() > kMostNames) {
                                s->relist = true;
                                s->names.clear();
                            } else if (came)
                                s->came.insert(key);
                        }
                        touch(*s);
                    }
                }
            }
            if (fni->NextEntryOffset == 0)
                break;
            at += fni->NextEntryOffset;
        }
    }

    // A root's changes (kind 1: every change on the drive), each to the
    // windows whose folder it is in -- or under, for one that follows what is
    // under its folders too (folder sizes, a search of the subfolders).
    void route_full(DWORD got)
    {
        if (got == 0) {
            // More than the buffer held: every window on the drive reads again.
            for (auto& s : wins)
                if (!s->ended) {
                    s->overflow = true;
                    s->touch();
                }
            return;
        }
        const uint8_t* at = (const uint8_t*)buffer.data();
        for (;;) {
            const FILE_NOTIFY_INFORMATION* fni  = (const FILE_NOTIFY_INFORMATION*)at;
            const wchar_t*                 name = fni->FileName;
            const int                      len  = (int)(fni->FileNameLength / sizeof(wchar_t));
            // (Folded once, in the buffer kept between events; fold() keeps the length.)
            route_key.assign(name, (size_t)len);
            fold(route_key);
            const bool left = fni->Action == FILE_ACTION_REMOVED || fni->Action == FILE_ACTION_RENAMED_OLD_NAME;
            for (auto& s : wins) {
                if (s->ended)
                    continue;
                const std::wstring& r    = s->rel;   // folded; "" the root
                size_t              skip = 0;
                if (!r.empty()) {
                    if (route_key.size() > r.size() && route_key[r.size()] == L'\\' && route_key.compare(0, r.size(), r) == 0)
                        skip = r.size() + 1;
                    else {
                        // Its own folder, or one above it, renamed or removed:
                        // where it is now is asked when it hands over.
                        if (left && (route_key == r || (r.size() > route_key.size() && r[route_key.size()] == L'\\' &&
                                                        r.compare(0, route_key.size(), route_key) == 0))) {
                            s->ask_where = true;
                            s->touch();
                        }
                        continue;
                    }
                }
                const int rest = len - (int)skip;
                if (rest <= 0)
                    continue;
                if (!s->subtree && wmemchr(name + skip, L'\\', (size_t)rest))
                    continue;   // under one of its folders: not followed there
                s->take_one(fni->Action, name + skip, rest);
                s->touch();
            }
            if (fni->NextEntryOffset == 0)
                break;
            at += fni->NextEntryOffset;
        }
    }

    // ---- a journal root (kind 2) ----

    // A folder's path by its id ("D:\a\b"; "" when it is gone or cannot be opened), kept.
    const std::wstring& dir_path(uint64_t id)
    {
        const auto it = dir_paths.find(id);
        if (it != dir_paths.end())
            return it->second;
        if (dir_paths.size() >= kMostIds)
            dir_paths.clear();
        std::wstring p = path_by_id(drive, id, handle);
        if (p.compare(0, 4, L"\\\\?\\") == 0)
            p.erase(0, 4);
        while (p.size() > 2 && p.back() == L'\\')
            p.pop_back();
        return dir_paths.emplace(id, std::move(p)).first->second;
    }

    // What a read of the journal brought: `got` bytes -- where the next read
    // starts, then the records. Each names a file and its folder by their ids
    // (no names: those are not given without administrator rights): the
    // file's name is asked by its id while it is still there; one gone before
    // that (deleted, renamed away) whose name was never asked has the window
    // read its folder again instead.
    void take_usn(const uint8_t* buf, DWORD got)
    {
        if (got < sizeof(USN))
            return;
        bool any_subtree = false;
        for (auto& s : wins)
            any_subtree = any_subtree || (s->subtree && !s->ended);
        for (DWORD off = sizeof(USN); off + sizeof(USN_RECORD_V2) <= got;) {
            const USN_RECORD_V2* rec = (const USN_RECORD_V2*)(buf + off);
            if (rec->RecordLength == 0 || off + rec->RecordLength > got)
                break;
            off += rec->RecordLength;
            if (rec->MajorVersion != 2)
                continue;
            const uint64_t id     = rec->FileReferenceNumber;
            const uint64_t parent = rec->ParentFileReferenceNumber;
            const DWORD    why    = rec->Reason;
            const bool     came   = (why & (USN_REASON_FILE_CREATE | USN_REASON_RENAME_NEW_NAME)) != 0;
            const bool     went   = (why & (USN_REASON_FILE_DELETE | USN_REASON_RENAME_OLD_NAME)) != 0;
            // A folder renamed, moved or removed: the paths kept may be other
            // ones now, and each window asks where its own folder is.
            // A folder removed is empty (Windows removes no folder with anything
            // in it): only its own path goes, and only a window showing that
            // very folder asks. (Every path kept was let go, and every window
            // asked, at each folder of a tree being deleted: each record after
            // it asked its folder's path by id again.)
            if ((rec->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (went || (why & USN_REASON_RENAME_NEW_NAME))) {
                const bool removed = (why & USN_REASON_FILE_DELETE) && !(why & (USN_REASON_RENAME_OLD_NAME | USN_REASON_RENAME_NEW_NAME));
                if (removed)
                    dir_paths.erase(id);
                else
                    dir_paths.clear();
                if (why & (USN_REASON_FILE_DELETE | USN_REASON_RENAME_NEW_NAME))
                    for (auto& s : wins)
                        if (!s->ended && (!removed || s->fid == id)) {
                            s->ask_where = true;
                            s->touch();
                        }
            }
            // Which windows it is for: the folder's own, or -- with what is
            // under its folders followed -- any above it.
            const std::wstring* under = nullptr;   // the folder's path, asked once a record
            std::wstring        under_key;
            bool                named = false;
            std::wstring        leaf;              // "" when it cannot be said
            auto name_it = [&] {
                if (named)
                    return;
                named = true;
                const auto known = leafs.find(id);
                // (A new name: asked again. Gone: the name it had, when known.)
                if (known != leafs.end() && !(why & USN_REASON_RENAME_NEW_NAME))
                    leaf = known->second;
                else if (!went || (why & USN_REASON_RENAME_NEW_NAME))
                    leaf = leaf_by_id(handle, id);
                if (went && !(why & USN_REASON_RENAME_NEW_NAME)) {
                    if (known != leafs.end())
                        leafs.erase(known);
                } else if (!leaf.empty()) {
                    if (leafs.size() >= kMostIds)
                        leafs.clear();
                    leafs[id] = leaf;
                }
            };
            const DWORD action = went && !(why & USN_REASON_RENAME_NEW_NAME) ? FILE_ACTION_REMOVED
                                 : came                                      ? FILE_ACTION_ADDED
                                                                             : FILE_ACTION_MODIFIED;
            for (auto& s : wins) {
                if (s->ended)
                    continue;
                if (parent == s->fid) {
                    name_it();
                    if (leaf.empty()) {
                        s->relist = true;   // not known by name: the folder read again and compared
                        s->names.clear();
                    } else
                        s->take_one(action, leaf.data(), (int)leaf.size());
                    s->touch();
                    continue;
                }
                if (!s->subtree || !any_subtree)
                    continue;
                if (!under) {
                    under     = &dir_path(parent);
                    under_key = *under;
                    fold(under_key);
                }
                const std::wstring& rk = s->real_key;
                if (under->empty() || under_key.size() <= rk.size() || under_key[rk.size()] != L'\\' ||
                    under_key.compare(0, rk.size(), rk) != 0)
                    continue;
                name_it();
                std::wstring rel = under->substr(rk.size() + 1);
                rel += L'\\';
                if (leaf.empty()) {
                    // (Its folder still says where: the sizes there go, and a
                    // search of the subfolders, which needs the name, runs again.)
                    if (s->paths)
                        s->deep_over = true;
                    rel += L'\x01';
                } else
                    rel += leaf;
                s->take_one(action, rel.data(), (int)rel.size());
                s->touch();
            }
        }
    }

    bool is_stopped()
    {
        std::lock_guard<std::mutex> lock(m);
        return stopped;
    }

    void deliver(const std::shared_ptr<Batch>& b)
    {
        std::lock_guard<std::mutex> lock(m);
        if (!stopped)
            sink(b);
    }

    // The next read. False: the folder can no longer be watched.
    bool issue()
    {
        if (ov.hEvent)
            ::ResetEvent(ov.hEvent);
        reading = ::ReadDirectoryChangesW(handle, buffer.data(), (DWORD)(buffer.size() * sizeof(DWORD)),
                                          subtree ? TRUE : FALSE, filter, nullptr, &ov, nullptr) != 0;
        return reading;
    }

    // What a read brought (`got` bytes of the buffer; 0: more than it holds).
    void take(DWORD got)
    {
        if (routes) {
            if (kind == 1)
                route_full(got);
            else
                route(got);
            return;
        }
        if (got == 0)
            overflow = true;
        else {
            const uint8_t* at = (const uint8_t*)buffer.data();
            for (;;) {
                const FILE_NOTIFY_INFORMATION* fni = (const FILE_NOTIFY_INFORMATION*)at;
                take_one(fni->Action, fni->FileName, (int)(fni->FileNameLength / sizeof(wchar_t)));
                if (fni->NextEntryOffset == 0)
                    break;
                at += fni->NextEntryOffset;
            }
        }
        touch();
    }

    // Something was heard: handed over once it has been quiet a moment (due()).
    void touch()
    {
        const auto now = clock::now();
        if (!waiting)
            first_at = now;
        last_at = now;
        waiting = true;
    }

    // One change: `name` (its path under the watched folder: "a.txt",
    // "sub\a.txt") came, went or changed (`action`: a FILE_ACTION_...).
    void take_one(DWORD action, const wchar_t* name, int len)
    {
        int cut = 0;
        while (cut < len && name[cut] != L'\\')
            ++cut;
        if (cut == 0)
            return;
        if (cut < len) {   // under one of the folder's folders
            deep.emplace(key_of(name, cut), std::wstring(name, (size_t)cut));
            // The path, three folders deep at most.
            int end = 0, parts = 0;
            while (end < len && parts < 3) {
                ++end;
                while (end < len && name[end] != L'\\')
                    ++end;
                ++parts;
            }
            const bool moved = action != FILE_ACTION_MODIFIED;
            // A change in the third folder's own entries is that folder's own (not moved).
            const bool deeper = end < len;
            auto& slot = closeby[key_of(name, end)];
            if (slot.first.empty())
                slot.first.assign(name, (size_t)end);
            slot.second = slot.second || (moved && !deeper);
            if (paths) {
                if (deep_paths.size() < kMostPaths)
                    deep_paths.emplace(key_of(name, len), std::wstring(name, (size_t)len));
                else
                    deep_over = true;
            }
        } else if (!relist) {
            names.emplace(key_of(name, len), std::wstring(name, (size_t)len));
            // (Not under a subfolder search, `paths`: what it found
            // follows each name; a relist would start it again.)
            if (!paths && names.size() > kMostNames) {
                relist = true;   // the folder is read instead
                names.clear();
            }
        }
        // Kept only where flush() reads it: the folder's own names
        // looked up, and the paths of a subfolder search. (Every
        // new file under a drive's root watched for its folder
        // sizes alone was a string in a set, read by nothing.)
        const bool read = cut < len ? paths && !deep_over : !relist;
        if (read && (action == FILE_ACTION_ADDED || action == FILE_ACTION_RENAMED_NEW_NAME))
            came.insert(key_of(name, len));
    }

    // When what is waiting is to be handed over.
    clock::time_point due() const
    {
        const auto due1 = last_at + std::chrono::milliseconds(kQuietMs);
        const auto due2 = first_at + std::chrono::milliseconds(kMostMs);
        return due1 < due2 ? due1 : due2;
    }

    // A window's folder followed with no handle (win): where it is now, by
    // its id -- asked because a folder at or above it was renamed, moved or
    // removed. False: it is not where it was, and the watch ended saying so
    // (as a watch with a handle does: Batch.failed, moved_to).
    bool still_here()
    {
        const std::wstring was  = L"\\\\?\\" + real;
        const std::wstring here = has_fid128 ? path_by_id128(drive, fid128) : path_by_id(drive, fid);
        size_t             n    = here.size();
        while (n > 7 && here[n - 1] == L'\\')
            --n;
        size_t m = was.size();
        while (m > 7 && was[m - 1] == L'\\')
            --m;
        if (!here.empty() && ::CompareStringOrdinal(here.c_str(), (int)n, was.c_str(), (int)m, TRUE) == CSTR_EQUAL)
            return true;
        ended = true;
        dil::log_info("filo", "watch: %s is %s now", narrow(dir).c_str(), here.empty() ? "gone" : narrow(here).c_str());
        fail(ERROR_FILE_NOT_FOUND, here.empty() ? std::wstring() : moved_as(dir, was.substr(0, m), here.substr(0, n)));
        return false;
    }

    // What is waiting, looked up and handed over.
    void flush()
    {
        if (win) {
            if (ended) {
                waiting = false;
                return;
            }
            if (ask_where) {
                ask_where = false;
                if (!still_here()) {
                    waiting = false;
                    return;
                }
            }
            // (Only asked where it is, and it is there: nothing to hand over.)
            if (names.empty() && deep.empty() && closeby.empty() && deep_paths.empty() && !overflow && !relist && !deep_over) {
                waiting = false;
                return;
            }
        }
        auto b      = std::make_shared<Batch>();
        b->overflow = overflow;
        b->relist   = relist && !overflow;   // (names is empty then: nothing below looks any up)
        std::wstring base = dir;
        if (base.size() == 2 && base[1] == L':')
            base += L'\\';
        if (base.back() != L'\\')
            base += L'\\';
        if (!overflow) {
            for (const auto& it : names) {
                WIN32_FIND_DATAW fd;
                const HANDLE     h = ::FindFirstFileExW(long_path(base + it.second).c_str(), FindExInfoBasic, &fd,
                                                        FindExSearchNameMatch, nullptr, 0);
                if (h != INVALID_HANDLE_VALUE) {
                    ::FindClose(h);
                    add_entry(b->present, fd);
                    // A short name reported (PROGRA~1) found the long one: the
                    // short name itself is not an entry.
                    if (!same_name(fd.cFileName, (int)wcslen(fd.cFileName), it.second.data(), (int)it.second.size()))
                        b->gone.push_back(it.second);
                } else
                    b->gone.push_back(it.second);
            }
        }
        for (const auto& it : deep)
            b->deep.push_back(it.second);
        for (const auto& it : closeby) {
            b->close.push_back(it.second.first);
            b->close_moved.push_back(it.second.second ? 1 : 0);
        }
        if (!overflow) {
            for (const auto& it : names)
                if (came.count(it.first))
                    b->added.push_back(it.second);
        }
        b->deep_overflow = deep_over;
        if (!overflow && !deep_over && !deep_paths.empty()) {
            // The hidden and system attributes of the folders above a path:
            // each folder asked once a batch (folded relative path -> its own).
            const DWORD                            kHides = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
            std::unordered_map<std::wstring, DWORD> own;
            auto under = [&](const std::wstring& dir) -> uint32_t {
                uint32_t bits = 0;
                for (size_t at = 0; at < dir.size();) {
                    const size_t       cut    = dir.find(L'\\', at);
                    const size_t       end    = cut == std::wstring::npos ? dir.size() : cut;
                    const std::wstring folder = dir.substr(0, end);
                    std::wstring       k      = folder;
                    fold(k);
                    auto o = own.find(k);
                    if (o == own.end()) {
                        const DWORD a = ::GetFileAttributesW(long_path(base + folder).c_str());
                        o             = own.emplace(std::move(k), a == INVALID_FILE_ATTRIBUTES ? 0 : (a & kHides)).first;
                    }
                    bits |= o->second;
                    at = end + 1;
                }
                return bits;
            };
            for (const auto& it : deep_paths) {
                const std::wstring& rel = it.second;
                const size_t        cut = rel.find_last_of(L'\\');
                WIN32_FIND_DATAW    fd;
                const HANDLE h = ::FindFirstFileExW(long_path(base + rel).c_str(), FindExInfoBasic, &fd,
                                                   FindExSearchNameMatch, nullptr, 0);
                if (h != INVALID_HANDLE_VALUE) {
                    ::FindClose(h);
                    add_entry(b->deep_present, fd);
                    const std::wstring dir = cut == std::wstring::npos ? std::wstring() : rel.substr(0, cut);
                    const uint32_t     up  = under(dir);
                    b->deep_dirs.push_back(dir);
                    b->deep_under.push_back(up);
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && came.count(it.first)) {
                        b->deep_added.push_back(rel);
                        b->deep_added_under.push_back(up | (fd.dwFileAttributes & kHides));
                    }
                } else
                    b->deep_gone.push_back(rel);
            }
        }
        names.clear();
        deep.clear();
        closeby.clear();
        deep_paths.clear();
        came.clear();
        deep_over = false;
        overflow  = false;
        relist    = false;
        waiting   = false;
        deliver(b);
    }

    void fail(DWORD error, const std::wstring& moved_to = std::wstring())
    {
        if (routes) {   // a root: every folder it served ends
            for (auto& it : subs)
                for (auto& s : it.second)
                    s->fail(error);
            subs.clear();
            for (auto& s : wins)
                if (!s->ended) {
                    s->ended = true;
                    s->fail(error);
                }
            wins.clear();
            return;
        }
        auto b      = std::make_shared<Batch>();
        b->failed   = true;
        b->error    = error;
        b->moved_to = moved_to;
        deliver(b);
    }

    void run();
};

namespace {

// Where the folder a handle is open on is now ("" when that cannot be said).
std::wstring final_path(HANDLE h)
{
    std::wstring out(1024, L'\0');
    DWORD n = ::GetFinalPathNameByHandleW(h, &out[0], (DWORD)out.size(), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (n >= out.size()) {
        out.assign((size_t)n + 1, L'\0');
        n = ::GetFinalPathNameByHandleW(h, &out[0], (DWORD)out.size(), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    }
    if (n == 0 || n >= out.size())
        return std::wstring();
    out.resize(n);
    return out;
}

// The root folder of `drive`, opened for its attributes only: what OpenFileById
// and the journal's questions are asked through.
HANDLE open_hint(wchar_t drive)
{
    const wchar_t root[4] = { drive, L':', L'\\', 0 };
    return ::CreateFileW(root, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS, nullptr);
}

// The item with file id `fid` on `drive`, opened by that id for its attributes
// (a handle that lives for this one question). `hint`: a handle on the volume
// already open; none: the drive's root is opened for it.
HANDLE open_by_id(wchar_t drive, uint64_t fid, HANDLE hint)
{
    HANDLE own = INVALID_HANDLE_VALUE;
    if (!hint || hint == INVALID_HANDLE_VALUE) {
        own = open_hint(drive);
        if (own == INVALID_HANDLE_VALUE)
            return INVALID_HANDLE_VALUE;
        hint = own;
    }
    FILE_ID_DESCRIPTOR d{};
    d.dwSize          = sizeof d;
    d.Type            = FileIdType;
    d.FileId.QuadPart = (LONGLONG)fid;
    const HANDLE h    = ::OpenFileById(hint, &d, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                       FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT);
    if (own != INVALID_HANDLE_VALUE)
        ::CloseHandle(own);
    return h;
}

// Where the item with that id is now ("\\?\D:\a\b"); "" when it is gone.
std::wstring path_by_id(wchar_t drive, uint64_t fid, HANDLE hint)
{
    const HANDLE h = open_by_id(drive, fid, hint);
    if (h == INVALID_HANDLE_VALUE)
        return std::wstring();
    std::wstring out = final_path(h);
    ::CloseHandle(h);
    return out;
}

// The same by the whole id (FILE_ID_INFO's: ReFS ids do not fit in 64 bits).
std::wstring path_by_id128(wchar_t drive, const FILE_ID_128& fid)
{
    const HANDLE hint = open_hint(drive);
    if (hint == INVALID_HANDLE_VALUE)
        return std::wstring();
    FILE_ID_DESCRIPTOR d{};
    d.dwSize         = sizeof d;
    d.Type           = ExtendedFileIdType;
    d.ExtendedFileId = fid;
    const HANDLE h   = ::OpenFileById(hint, &d, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT);
    ::CloseHandle(hint);
    if (h == INVALID_HANDLE_VALUE)
        return std::wstring();
    std::wstring out = final_path(h);
    ::CloseHandle(h);
    return out;
}

// The name of the item with that id (its last part); "" when it is gone or
// cannot be opened. `hint`: a handle on its volume.
std::wstring leaf_by_id(HANDLE hint, uint64_t fid)
{
    const HANDLE h = open_by_id(0, fid, hint);
    if (h == INVALID_HANDLE_VALUE)
        return std::wstring();
    // Its path from the volume's root ("\a\b\c.txt"), which names no link above it.
    // (One buffer a thread, kept: the Pool's thread asks this at every new file.)
    thread_local std::vector<DWORD> raw((sizeof(FILE_NAME_INFO) + 2 * 32768) / sizeof(DWORD) + 1);
    FILE_NAME_INFO*                 info = (FILE_NAME_INFO*)raw.data();
    std::wstring                    out;
    if (::GetFileInformationByHandleEx(h, FileNameInfo, info, (DWORD)(raw.size() * sizeof(DWORD)))) {
        const wchar_t* s   = info->FileName;
        const int      n   = (int)(info->FileNameLength / sizeof(wchar_t));
        int            cut = n;
        while (cut > 0 && s[cut - 1] != L'\\')
            --cut;
        out.assign(s + cut, (size_t)(n - cut));
    }
    ::CloseHandle(h);
    return out;
}

// Whether `drive`'s volume keeps a change journal, with its id and where its
// next record goes. Asked through a handle of its own (the root's read is
// overlapped, and its answers go to the Pool's port).
bool query_journal(wchar_t drive, uint64_t& id, int64_t& next)
{
    const HANDLE h = open_hint(drive);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    USN_JOURNAL_DATA_V0 jd{};
    DWORD               got = 0;
    const BOOL          ok  = ::DeviceIoControl(h, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &jd, sizeof jd, &got, nullptr);
    ::CloseHandle(h);
    if (!ok)
        return false;
    id   = jd.UsnJournalID;
    next = jd.NextUsn;
    return true;
}

// How often a window's folder is asked where it is: a folder renamed, moved
// or sent to the Recycle Bin says nothing to its own watch (its handle lets
// it go and stays open on it), so the window would show it where it was.
const int kWhereMs    = 2000;
const int kWhereFarMs = 10000;   // a share's folder where nothing has changed for a minute

std::vector<std::wstring> parts_of(const std::wstring& p)
{
    std::vector<std::wstring> out;
    size_t                    at = 0;
    for (;;) {
        const size_t cut = p.find(L'\\', at);
        out.push_back(p.substr(at, cut == std::wstring::npos ? std::wstring::npos : cut - at));
        if (cut == std::wstring::npos)
            break;
        at = cut + 1;
    }
    while (!out.empty() && out.back().empty())
        out.pop_back();
    return out;
}

bool same_part(const std::wstring& a, const std::wstring& b)
{
    return a.size() == b.size() && ::CompareStringOrdinal(a.data(), (int)a.size(), b.data(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

// The folder watched as `dir`, which the system named `where`, is at `here`
// now: `here` spelt as `dir` was. What changed is the end of the path after
// the part `where` and `here` share; when `dir` ends with `where`'s changed
// part, that part of `dir` is put in `here`'s place -- a mapped drive stays
// "Z:\..." (the system names it by its share), a link's own path stays.
// Otherwise `here` without its "\\?\" prefix.
std::wstring moved_as(const std::wstring& dir, const std::wstring& where, const std::wstring& here)
{
    const std::vector<std::wstring> w = parts_of(where), h = parts_of(here), d = parts_of(dir);
    size_t common = 0;
    while (common < w.size() && common < h.size() && same_part(w[common], h[common]))
        ++common;
    const size_t tail = w.size() - common;
    bool         ends = tail > 0 && tail <= d.size();
    for (size_t k = 0; ends && k < tail; ++k)
        ends = same_part(d[d.size() - tail + k], w[common + k]);
    if (ends) {
        std::wstring out;
        for (size_t k = 0; k < d.size() - tail; ++k)
            out += (k ? L"\\" : L"") + d[k];
        for (size_t k = common; k < h.size(); ++k)
            out += L"\\" + h[k];
        return out;
    }
    if (here.compare(0, 8, L"\\\\?\\UNC\\") == 0)
        return L"\\\\" + here.substr(8);
    if (here.compare(0, 4, L"\\\\?\\") == 0)
        return here.substr(4);
    return here;
}

} // namespace

// A watch with a thread of its own: the folder a window shows. Its changes
// are looked up on that thread, so a share that answers slowly holds up
// nothing but its own window's list.
void Watch::run()
{
    // A share's folder, opened here (start() left it): a server that does not
    // answer holds this thread, not the caller's. Not opened: said as a watch
    // that never began (Batch.unopened), as start() returning null.
    if (handle == INVALID_HANDLE_VALUE) {
        // Started under a hold now on (enrol()): opened only once it is
        // released. Opened at once, the folder was held open by this very
        // watch through the step the hold is for (a job renaming a folder
        // above it on the share), until the loop below saw the hold.
        bool waited = false;
        while (held.load() > 0) {
            waited = true;
            acknowledge();
            HANDLE hs[2] = { stop_event, ctl_event };
            if (::WaitForMultipleObjects(2, hs, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
                acknowledge();
                return;   // stopped
            }
        }
        if (waited) {
            std::wstring to;   // moved by the hold's job meanwhile: followed, as reopen()
            {
                std::lock_guard<std::mutex> lock(m);
                to.swap(moved_after);
            }
            if (!to.empty()) {
                fail(ERROR_FILE_NOT_FOUND, to);
                acknowledge();
                return;
            }
        }
        handle = open_watched(dir);
        if (handle == INVALID_HANDLE_VALUE) {
            const DWORD e = ::GetLastError();
            auto        b = std::make_shared<Batch>();
            b->failed     = true;
            b->unopened   = true;
            b->error      = e ? e : ERROR_PATH_NOT_FOUND;
            deliver(b);
            acknowledge();   // (a hold waiting on it need not)
            return;
        }
        if (waited)
            missed();   // (what the job changed there meanwhile: read again, as after any hold)
    }
    ov.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    // Where the folder is at the start, as the system names it (through any
    // link, substituted drive or mapped share): it is compared with that,
    // not with `dir`.
    const std::wstring where = final_path(handle);
    auto               ask_at = clock::now() + std::chrono::milliseconds(kWhereMs);
    // Gone elsewhere: the watch ends as if the folder were gone (the window
    // goes after it, or up to what is still there). True when it ended.
    // Asked when its time comes after a read too: only a timeout asked, and
    // while changes kept coming (a copy into the folder) the wait never timed
    // out -- a folder renamed meanwhile was followed only once they paused.
    // On a share each ask is a trip to its server: after a minute in which
    // nothing changed there (`quiet` asks), every kWhereFarMs; any change
    // heard brings kWhereMs back. (It was every 2 s for as long as the window
    // stood there, minimised or not.)
    int  quiet      = 0;
    auto moved_away = [&]() -> bool {
        const auto now = clock::now();
        if (where.empty() || now < ask_at)
            return false;
        quiet  = quiet < 1000 ? quiet + 1 : quiet;
        ask_at = now + std::chrono::milliseconds(remote && quiet > 30 ? kWhereFarMs : kWhereMs);
        const std::wstring here = final_path(handle);
        if (here.empty() || ::CompareStringOrdinal(here.c_str(), (int)here.size(), where.c_str(), (int)where.size(), TRUE) ==
                                CSTR_EQUAL)
            return false;
        if (waiting)
            flush();
        fail(ERROR_FILE_NOT_FOUND, moved_as(dir, where, here));
        return true;
    };
    // A hold (hold_off): the folder let go of until none is left, then opened
    // again. False: the watch ended (stopped, or its folder moved or gone).
    auto hold_back = [&]() -> bool {
        if (reading) {
            ::CancelIoEx(handle, &ov);
            DWORD got = 0;
            ::GetOverlappedResult(handle, &ov, &got, TRUE);
            reading = false;
        }
        if (waiting)
            flush();
        ::CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
        acknowledge();
        for (;;) {
            HANDLE      hs[2] = { stop_event, ctl_event };
            const DWORD r     = ::WaitForMultipleObjects(2, hs, FALSE, INFINITE);
            if (r != WAIT_OBJECT_0 + 1)
                return false;   // stopped
            if (held.load() > 0) {
                acknowledge();   // (another hold came as the last went: still let go)
                continue;
            }
            break;
        }
        if (!reopen())
            return false;
        missed();   // (and a read cut short above may have brought changes: dropped)
        return true;
    };
    if (!issue()) {
        fail(::GetLastError());
    } else {
        for (;;) {
            auto at = where.empty() ? clock::time_point::max() : ask_at;
            if (waiting && due() < at)
                at = due();
            DWORD timeout = INFINITE;
            if (at != clock::time_point::max()) {
                const auto now = clock::now();
                timeout = at <= now ? 0 : (DWORD)std::chrono::duration_cast<std::chrono::milliseconds>(at - now).count() + 1;
            }
            HANDLE      hs[3] = { stop_event, ov.hEvent, ctl_event };
            const DWORD r     = ::WaitForMultipleObjects(3, hs, FALSE, timeout);
            if (r == WAIT_OBJECT_0)
                break;
            if (r == WAIT_OBJECT_0 + 2) {
                if (held.load() == 0)
                    continue;
                if (!hold_back())
                    break;
                if (!issue()) {
                    fail(::GetLastError());
                    break;
                }
                continue;
            }
            if (r == WAIT_TIMEOUT) {
                const auto now = clock::now();
                if (waiting && due() <= now)
                    flush();
                if (moved_away())
                    break;
                continue;
            }
            if (r != WAIT_OBJECT_0 + 1) {
                fail(::GetLastError());
                break;
            }
            DWORD got = 0;
            if (!::GetOverlappedResult(handle, &ov, &got, FALSE)) {
                const DWORD e = ::GetLastError();
                if (e != ERROR_NOTIFY_ENUM_DIR) {
                    reading = false;
                    fail(e);
                    break;
                }
                got = 0;   // more than the buffer holds
            }
            reading = false;
            take(got);
            if (quiet > 30)   // (something moves there again: asked at the short step, from now)
                ask_at = std::min(ask_at, clock::now() + std::chrono::milliseconds(kWhereMs));
            quiet = 0;
            if (!issue()) {
                const DWORD e = ::GetLastError();   // (the read's own: flush() asks the disk)
                flush();
                fail(e);
                break;
            }
            // Due by now: handed over here too. Only a timeout flushed, and
            // while changes kept coming (a big copy into the folder) the wait
            // never timed out -- the list stood still until they paused,
            // kMostMs was never kept. (The Pool does the same after each event.)
            if (waiting && due() <= clock::now())
                flush();
            if (moved_away())
                break;
        }
    }

    if (reading) {
        ::CancelIoEx(handle, &ov);
        DWORD got = 0;
        ::GetOverlappedResult(handle, &ov, &got, TRUE);
    }
    ::CloseHandle(ov.hEvent);
    ov.hEvent = nullptr;
    if (handle != INVALID_HANDLE_VALUE)
        ::CloseHandle(handle);
    handle = INVALID_HANDLE_VALUE;
    acknowledge();   // (a hold waiting on it need not)
}

// A hold_off(): the folders it is on, the watches let go of for it, and where
// folders went meanwhile (Hold::moved).
struct HoldState
{
    std::vector<std::wstring>                          tops;    // trimmed
    std::vector<std::shared_ptr<Watch>>                held;    // under g_reg_m
    std::vector<std::pair<std::wstring, std::wstring>> moves;   // trimmed; the holder's thread
    wchar_t                                            drive = 0;   // hold_drive(): the whole drive ('E'), its root too
};

namespace {

// (Below: every watch with a handle, and the holds on now.)
bool enrol(const std::shared_ptr<Watch>& w);

// `dir` is on drive `drive` ('E'), its root too.
bool on_letter(const std::wstring& dir, wchar_t drive)
{
    return drive && dir.size() >= 2 && dir[1] == L':' && (dir[0] == drive || dir[0] == drive + (L'a' - L'A'));
}

// The hold is over `dir`: under one of its folders, or on its drive.
bool covers(const HoldState& st, const std::wstring& dir)
{
    if (on_letter(dir, st.drive))
        return true;
    for (const std::wstring& t : st.tops)
        if (under(dir, t))
            return true;
    return false;
}

// Every shared watch on one thread: the tree's opened folders, up to 64 of
// them, each of which hears a change once in a long while. Their reads all
// complete on one port; the thread sleeps on it until one does, or until the
// soonest batch waiting is due. (A thread and a 64 KB buffer for each was 64
// threads asleep.) Only folders on this computer's own drives are shared:
// what a change brings is looked up on the thread that serves it, and a
// share that answers after seconds would hold up the others'.
class Pool
{
public:
    void add(const std::shared_ptr<Watch>& w)
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!port_) {
            port_ = ::CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
            work::run("watch: add", [this] { serve(); });
        }
        fresh_.push_back(w);
        ::PostQueuedCompletionStatus(port_, 0, 0, nullptr);
    }

    // A watch was stopped, or a hold came or went: its read is taken back and
    // its handle closed, or opened again.
    void wake()
    {
        std::lock_guard<std::mutex> lock(m_);
        if (port_)
            ::PostQueuedCompletionStatus(port_, 0, 0, nullptr);
    }

    // A drive is asked to go (hold_drive()): its root's watch ends -- the
    // folders it served are told so (Batch.failed) -- and none is opened on it
    // until back(). Returns once the root's handle is closed (kHoldWaitMs at most).
    void leave(wchar_t drive)
    {
        std::unique_lock<std::mutex> lock(m_);
        if (!port_)
            return;
        asked_.push_back({ drive, true });
        ::PostQueuedCompletionStatus(port_, 0, 0, nullptr);
        left_cv_.wait_for(lock, std::chrono::milliseconds(kHoldWaitMs), [&] {
            // (Taken up by the thread, and no root of the drive open any more.)
            for (const auto& a : asked_)
                if (a.first == drive && a.second)
                    return false;
            const auto it = open_roots_.find(drive);
            return it == open_roots_.end() || it->second == 0;
        });
    }

    // The drive stayed, or went: its root may be opened again.
    void back(wchar_t drive)
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!port_)
            return;
        asked_.push_back({ drive, false });
        ::PostQueuedCompletionStatus(port_, 0, 0, nullptr);
    }

private:
    std::mutex                          m_;
    HANDLE                              port_ = nullptr;
    std::vector<std::shared_ptr<Watch>> fresh_;   // under m_: added, not yet taken up by the thread
    // Under m_: leave() (true) and back() (false) not yet taken up by the
    // thread; how many roots' handles are open on each drive (one that is
    // ending may still be, beside a new one); leave() waits on left_cv_.
    std::vector<std::pair<wchar_t, bool>> asked_;
    std::unordered_map<wchar_t, int>      open_roots_;
    std::condition_variable               left_cv_;
    // The thread's own: the drives let go of (leave()), no root opened on them.
    std::unordered_set<wchar_t>           away_;

    // A root's handle opened (+1) or closed (-1).
    void count_root(wchar_t drive, int by)
    {
        {
            std::lock_guard<std::mutex> lock(m_);
            open_roots_[drive] += by;
        }
        left_cv_.notify_all();
    }

    // The thread's own: the watches it serves. One stays here (and so alive)
    // until the read that is out on it has come back -- the system writes
    // into its buffer until then. The drives' roots among them, by letter.
    // (By their kind: 0 the tree's folders-only roots, 1 the windows' whole
    // ones, 2 the windows' change journals -- Watch::kind.)
    std::vector<std::shared_ptr<Watch>>               served_;
    std::unordered_map<wchar_t, std::shared_ptr<Watch>> roots_[3];
    bool                                                usn_leaving_ = false;   // a journal root's reader is still ending

    void close(Watch& w)
    {
        if (w.handle != INVALID_HANDLE_VALUE) {
            ::CloseHandle(w.handle);
            w.handle = INVALID_HANDLE_VALUE;
            if (w.routes)
                count_root(w.drive, -1);
        }
    }

    void drop(Watch* w)
    {
        if (w->routes) {
            auto&      map = roots_[w->kind];
            const auto r   = map.find(w->drive);
            if (r != map.end() && r->second.get() == w)
                map.erase(r);
        }
        for (size_t i = 0; i < served_.size(); ++i)
            if (served_[i].get() == w) {
                close(*w);
                w->acknowledge();   // (a hold waiting on it need not)
                served_.erase(served_.begin() + (ptrdiff_t)i);
                return;
            }
    }

    // A drive's root, opened and read (its subtree, folders only). Null when
    // it cannot be: `error` says why.
    // `kind`: 0 for the tree's folders (folders only); 1 for windows (every
    // change on the drive, a larger buffer); 2 the volume's change journal,
    // for windows too -- an NTFS volume that keeps one: its root is opened
    // for attributes only, and the journal read from where it stands now.
    std::shared_ptr<Watch> open_root(wchar_t drive, DWORD& error, int kind = 0)
    {
        const wchar_t root[4] = { drive, L':', L'\\', 0 };
        wchar_t       fs[MAX_PATH + 1] = {};
        const bool    known = ::GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, nullptr, fs, MAX_PATH + 1) != 0;
        uint64_t      journal = 0;
        int64_t       next    = 0;
        if (kind == 2 && (!known || ::lstrcmpiW(fs, L"NTFS") != 0 || !query_journal(drive, journal, next))) {
            error = ERROR_NOT_SUPPORTED;
            return nullptr;
        }
        const HANDLE h = kind == 2 ? open_hint(drive)
                                   : ::CreateFileW(root, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                                   nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            error = ::GetLastError();
            return nullptr;
        }
        auto w      = std::make_shared<Watch>();
        w->dir      = root;
        w->routes   = true;
        w->kind     = kind;
        w->drive    = drive;
        w->subtree  = true;
        w->filter   = kind == 1 ? kFilter : kFolderFilter;
        w->shared   = true;
        w->handle   = h;
        w->journal  = journal;
        w->next_usn = next;
        // (The whole drive's folders: more than one folder's 8 KB.)
        w->buffer.resize((kind == 1 ? kBufferBytesFull : kBufferBytes) / sizeof(DWORD));
        // Folders' last-write times kept as entries change (route()'s overflow):
        // NTFS and ReFS. (FAT and exFAT are left out: not relied on there.)
        if (known)
            w->times_ok = ::lstrcmpiW(fs, L"NTFS") == 0 || ::lstrcmpiW(fs, L"ReFS") == 0;
        if (kind == 2) {
            // Its reader's own handle and thread (Watch::usn_h); `handle` stays
            // this thread's, for the questions by id.
            w->buffer.clear();
            w->usn_h = open_hint(drive);
            if (w->usn_h == INVALID_HANDLE_VALUE) {
                error = ::GetLastError();
                return nullptr;
            }
            count_root(drive, 2);   // (two handles on its root: close() and the reader let go of one each)
            work::run("watch: open_root", [this, w] { usn_reader(w); });
            return w;
        }
        if (!::CreateIoCompletionPort(h, port_, 1, 0) || !w->issue()) {
            error = ::GetLastError();
            return nullptr;   // (its handle goes with it)
        }
        count_root(drive, 1);
        return w;
    }

    // A journal root's reader (a thread of its own): waiting reads, one after
    // another from where the last ended; what each brings is put in usn_in and
    // the Pool's thread woken. Records lost (the journal wrapped past where
    // Filo was, or is another one): said, and read on from where it stands
    // now. Ends when told to (usn_quit; the Pool takes its read back) or when
    // the journal can no longer be read.
    void usn_reader(std::shared_ptr<Watch> w)
    {
        std::vector<uint8_t> buf(64 * 1024);
        int64_t              next = w->next_usn;
        uint64_t             id   = w->journal;
        auto tell = [&] {
            std::lock_guard<std::mutex> lock(m_);
            ::PostQueuedCompletionStatus(port_, 0, 0, nullptr);
        };
        while (!w->usn_quit.load()) {
            READ_USN_JOURNAL_DATA_V0 req{};
            req.StartUsn       = next;
            req.ReasonMask     = 0xFFFFFFFFu;
            req.BytesToWaitFor = 1;
            req.UsnJournalID   = id;
            DWORD      got = 0;
            const BOOL ok  = ::DeviceIoControl(w->usn_h, FSCTL_READ_UNPRIVILEGED_USN_JOURNAL, &req, sizeof req, buf.data(),
                                               (DWORD)buf.size(), &got, nullptr);
            if (w->usn_quit.load())
                break;
            if (!ok) {
                const DWORD e    = ::GetLastError();
                const bool  lost = e == ERROR_JOURNAL_ENTRY_DELETED || e == ERROR_JOURNAL_DELETE_IN_PROGRESS ||
                                   e == ERROR_JOURNAL_NOT_ACTIVE || e == ERROR_INVALID_PARAMETER;
                if (e == ERROR_OPERATION_ABORTED)
                    continue;   // (taken back while not told to end: asked again)
                std::lock_guard<std::mutex> lock(w->usn_m);
                if (lost && query_journal(w->drive, id, next))
                    w->usn_lost = true;
                else {
                    w->usn_err = e ? e : ERROR_GEN_FAILURE;
                    break;
                }
            } else if (got >= sizeof(USN)) {
                memcpy(&next, buf.data(), sizeof(USN));
                if (got > sizeof(USN)) {
                    std::lock_guard<std::mutex> lock(w->usn_m);
                    w->usn_in.emplace_back(buf.begin(), buf.begin() + got);
                } else {
                    ::Sleep(200);   // (nothing came after all: not asked in a tight loop)
                    continue;
                }
            }
            tell();
        }
        ::CloseHandle(w->usn_h);
        {
            std::lock_guard<std::mutex> lock(w->usn_m);
            w->usn_closed = true;
        }
        count_root(w->drive, -1);
        tell();
    }

    // The journal roots, each time round: what their readers brought handed
    // out; one stopped (no window left on it, its drive asked to go) has its
    // reader's read taken back -- again each time round until the reader has
    // ended, a read begun just after the first try is not left waiting -- and
    // leaves once it has. True while one is still on its way out.
    bool usn_pass()
    {
        bool leaving = false;
        for (size_t i = served_.size(); i-- > 0;) {
            const std::shared_ptr<Watch> wp = served_[i];
            Watch&                       w  = *wp;
            if (w.kind != 2)
                continue;
            std::vector<std::vector<uint8_t>> in;
            bool                              lost = false, closed = false;
            DWORD                             err  = 0;
            {
                std::lock_guard<std::mutex> lock(w.usn_m);
                in.swap(w.usn_in);
                lost       = w.usn_lost;
                w.usn_lost = false;
                err        = w.usn_err;
                closed     = w.usn_closed;
            }
            bool stopped = w.is_stopped();
            if (!stopped && lost) {
                w.dir_paths.clear();
                w.leafs.clear();
                for (auto& s : w.wins)
                    if (!s->ended) {
                        s->overflow = true;
                        s->touch();
                    }
            }
            if (!stopped)
                for (const auto& chunk : in)
                    w.take_usn(chunk.data(), (DWORD)chunk.size());
            if (!stopped && err) {
                dil::log_info("filo", "watch: the change journal of %lc: can no longer be read (error %lu)", w.drive, err);
                w.fail(err);   // (its windows are told; they start again, by the drive's root if need be)
                {
                    std::lock_guard<std::mutex> lock(w.m);
                    w.stopped = true;
                }
                auto&      map = roots_[2];
                const auto r   = map.find(w.drive);
                if (r != map.end() && r->second.get() == &w)
                    map.erase(r);
                stopped = true;
            }
            if (!stopped)
                continue;
            if (!closed) {
                w.usn_quit.store(true);
                ::CancelIoEx(w.usn_h, nullptr);
                leaving = true;
                continue;
            }
            close(w);
            w.acknowledge();
            served_.erase(served_.begin() + (ptrdiff_t)i);
        }
        return leaving;
    }

    // A watch with a hold on it lets go of its folder: its read is taken back
    // first (it comes back aborted, and the folder is let go of then).
    void hold_back(Watch& w)
    {
        if (w.reading) {
            if (!w.cancel_hold) {
                w.cancel_hold = true;
                ::CancelIoEx(w.handle, &w.ov);
            }
            return;
        }
        if (w.waiting)
            w.flush();
        close(w);
        w.paused = true;
        w.acknowledge();
    }

    // Held no more: its folder opened again and read. False: it ended.
    bool resume(Watch& w)
    {
        w.paused = false;
        if (!w.reopen())
            return false;
        w.missed();
        if (!::CreateIoCompletionPort(w.handle, port_, 1, 0) || !w.issue()) {
            w.fail(::GetLastError());
            return false;
        }
        return true;
    }

    // Each watch waiting to hand over what it heard: those served, and the
    // folders the drives' roots serve.
    template <typename F>
    void each_waiting(F f)
    {
        for (size_t i = 0; i < served_.size(); ++i) {
            Watch& w = *served_[i];
            if (w.routes) {
                for (auto& it : w.subs)
                    for (auto& s : it.second)
                        if (s->waiting)
                            f(*s);
                for (size_t k = 0; k < w.wins.size(); ++k)   // (by number: one that fails as it hands over leaves `wins` alone)
                    if (w.wins[k]->waiting)
                        f(*w.wins[k]);
            } else if (w.waiting)
                f(w);
        }
    }

    void serve()
    {
        for (;;) {
            // Until the soonest batch waiting is due.
            DWORD      timeout = INFINITE;
            const auto now     = clock::now();
            each_waiting([&](Watch& w) {
                const auto  at = w.due();
                const DWORD ms = at <= now ? 0 : (DWORD)std::chrono::duration_cast<std::chrono::milliseconds>(at - now).count() + 1;
                if (ms < timeout)
                    timeout = ms;
            });
            // ...or soon, while a journal's reader is on its way out (usn_pass()).
            if (usn_leaving_ && timeout > 50)
                timeout = 50;
            DWORD        got = 0;
            ULONG_PTR    key = 0;
            OVERLAPPED*  ov  = nullptr;
            const BOOL   ok  = ::GetQueuedCompletionStatus(port_, &got, &key, &ov, timeout);
            const DWORD  err = ok ? 0 : ::GetLastError();

            if (ov) {
                // A read came back: the watch whose it is (it is still served:
                // a watch stays until its read has).
                Watch* w = nullptr;
                for (const auto& s : served_)
                    if (&s->ov == ov) {
                        w = s.get();
                        break;
                    }
                if (w) {
                    w->reading = false;
                    const bool for_hold = w->cancel_hold;
                    w->cancel_hold      = false;
                    if (w->is_stopped()) {
                        drop(w);
                    } else if (for_hold || (!w->routes && w->held.load() > 0)) {
                        // Taken back for a hold (or one came meanwhile): what it
                        // brought kept, then the folder let go of -- or read
                        // again, the hold gone already.
                        if (ok || err == ERROR_NOTIFY_ENUM_DIR)
                            w->take(ok ? got : 0);
                        if (w->held.load() > 0)
                            hold_back(*w);
                        else if (!w->issue()) {
                            const DWORD e = ::GetLastError();
                            w->flush();
                            w->fail(e);
                            drop(w);
                        }
                    } else if (!ok && err != ERROR_NOTIFY_ENUM_DIR) {
                        w->fail(err);
                        drop(w);
                    } else {
                        w->take(ok ? got : 0);
                        if (!w->issue()) {
                            const DWORD e = ::GetLastError();
                            if (!w->routes)
                                w->flush();
                            w->fail(e);
                            drop(w);
                        }
                    }
                }
            } else if (ok) {
                // Woken: watches to take up, stopped ones to let go, holds.
                std::vector<std::shared_ptr<Watch>> fresh;
                std::vector<std::pair<wchar_t, bool>> asked;
                {
                    std::lock_guard<std::mutex> lock(m_);
                    fresh.swap(fresh_);
                    asked.swap(asked_);
                }
                // Drives asked to go (leave()), and back again (back()), in
                // the order asked. One going: its root ends -- its folders are
                // told (the tree stops them; an Eject that fails has them
                // watched again), its read taken back and its handle closed
                // below, as a root left with no folder.
                for (const auto& a : asked) {
                    if (!a.second) {
                        away_.erase(a.first);
                        continue;
                    }
                    away_.insert(a.first);
                    for (auto& map : roots_) {
                        const auto r = map.find(a.first);
                        if (r == map.end())
                            continue;
                        const std::shared_ptr<Watch> root = r->second;
                        root->fail(ERROR_NOT_READY);
                        {
                            std::lock_guard<std::mutex> lock(root->m);
                            root->stopped = true;
                        }
                        map.erase(a.first);
                    }
                }
                if (!asked.empty())
                    left_cv_.notify_all();   // (taken up: leave() looks at the roots still open)
                for (auto& w : fresh) {
                    if (w->is_stopped())
                        continue;   // stopped before it began: its handle goes with it
                    if ((w->sub || w->win) && away_.count(w->drive)) {
                        w->ended = true;
                        w->fail(ERROR_NOT_READY);   // its drive is going: not watched
                        continue;
                    }
                    if (w->win) {
                        // A window's folder: its drive's change journal, or its
                        // root read whole, hands it its changes. A drive with
                        // no journal (not NTFS, or one that keeps none): its root.
                        std::shared_ptr<Watch> root;
                        DWORD                  e = 0;
                        for (int kind = w->mode == 2 ? 2 : 1; kind >= 1 && !root; --kind) {
                            root = roots_[kind][w->drive];
                            if (!root) {
                                root = open_root(w->drive, e, kind);
                                if (root) {
                                    roots_[kind][w->drive] = root;
                                    served_.push_back(root);
                                } else
                                    roots_[kind].erase(w->drive);
                            }
                        }
                        if (!root) {
                            w->ended = true;
                            w->fail(e);
                            continue;
                        }
                        if (root->kind != w->mode)
                            dil::log_info("filo", "watch: %lc: has no change journal, its root is watched instead", w->drive);
                        root->wins.push_back(w);
                        continue;
                    }
                    if (w->sub) {
                        // A folder of the tree: its drive's root hands it its changes.
                        std::shared_ptr<Watch> root = roots_[0][w->drive];
                        if (!root) {
                            DWORD e = 0;
                            root    = open_root(w->drive, e);
                            if (root) {
                                roots_[0][w->drive] = root;
                                served_.push_back(root);
                            } else
                                roots_[0].erase(w->drive);
                        }
                        if (root) {
                            if (root->times_ok)
                                w->seen_write = write_time(w->real);
                            root->subs[w->rel].push_back(w);
                            continue;
                        }
                        // The root cannot be watched (no right to list it):
                        // the folder is watched with a handle of its own, as
                        // before roots served the tree. (It was not watched at all.)
                        w->sub = false;
                        w->buffer.resize(kBufferBytesFolder / sizeof(DWORD));
                        if (!w->reopen())
                            continue;   // (it said why)
                        enrol(w);       // (under a hold now on: let go of below)
                    }
                    if (!::CreateIoCompletionPort(w->handle, port_, 1, 0) || !w->issue()) {
                        w->fail(::GetLastError());
                        continue;
                    }
                    served_.push_back(w);
                }
                // The folders no longer watched leave their roots; a root left
                // with none is stopped (below).
                for (auto& map : roots_)
                    for (auto r = map.begin(); r != map.end();) {
                        Watch& root = *r->second;
                        for (auto it = root.subs.begin(); it != root.subs.end();) {
                            auto& v = it->second;
                            v.erase(std::remove_if(v.begin(), v.end(),
                                                   [](const std::shared_ptr<Watch>& s) { return s->is_stopped(); }),
                                    v.end());
                            it = v.empty() ? root.subs.erase(it) : std::next(it);
                        }
                        root.wins.erase(std::remove_if(root.wins.begin(), root.wins.end(),
                                                       [](const std::shared_ptr<Watch>& s) { return s->is_stopped(); }),
                                        root.wins.end());
                        if (root.subs.empty() && root.wins.empty()) {
                            {
                                std::lock_guard<std::mutex> lock(root.m);
                                root.stopped = true;
                            }
                            r = map.erase(r);
                        } else
                            ++r;
                    }
                for (size_t i = served_.size(); i-- > 0;) {
                    Watch& w = *served_[i];
                    if (w.kind == 2)
                        continue;   // (a journal root: usn_pass(), below)
                    if (!w.is_stopped()) {
                        // A hold came: the folder let go of; gone: opened again.
                        if (w.routes)
                            continue;
                        if (w.held.load() > 0) {
                            if (w.paused)
                                w.acknowledge();   // (another came as the last went)
                            else
                                hold_back(w);
                        } else if (w.paused && !resume(w)) {
                            close(w);
                            served_.erase(served_.begin() + (ptrdiff_t)i);
                        }
                        continue;
                    }
                    if (w.reading)
                        ::CancelIoEx(w.handle, &w.ov);   // it comes back aborted, and the watch goes then
                    else {
                        close(w);
                        w.acknowledge();
                        served_.erase(served_.begin() + (ptrdiff_t)i);
                    }
                }
            }

            // What is due is handed over (each lookup a trip to a local disk).
            const auto then = clock::now();
            each_waiting([&](Watch& w) {
                if (w.due() <= then && !w.is_stopped())
                    w.flush();
            });
            // The journals: what their readers brought, and those on their way out.
            usn_leaving_ = usn_pass();
        }
    }
};

// Made with the first shared watch (on the frame thread) and never taken down:
// its thread runs until Filo ends.
Pool* g_pool = nullptr;

// On one of this computer's own drives (not a share, not a mapped one).
bool local(const std::wstring& dir)
{
    if (dir.size() < 2 || dir[1] != L':')
        return false;
    const wchar_t root[4] = { dir[0], L':', L'\\', 0 };
    const UINT    kind    = ::GetDriveTypeW(root);
    return kind == DRIVE_FIXED || kind == DRIVE_REMOVABLE || kind == DRIVE_RAMDISK;
}

// "\\?\D:\a\b" (a final path) -> 'D' and "a\b" ("" for the root). False for
// anything but a drive letter's path (a share, a volume with no letter).
bool on_drive(const std::wstring& fin, wchar_t& drive, std::wstring& rel)
{
    if (fin.compare(0, 4, L"\\\\?\\") != 0 || fin.size() < 7 || fin[5] != L':' || fin[6] != L'\\')
        return false;
    const wchar_t c = fin[4];
    if (!((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z')))
        return false;
    // On the drive's own volume: a volume with no letter mounted in a folder
    // ("C:\mnt\data") is named through its mount point, and the drive root's
    // watch does not go into another volume -- the tree's folders there were
    // never told of a change.
    // (Asked as a plain path when it is short enough to be one.)
    const std::wstring ask = fin.size() - 4 < MAX_PATH ? fin.substr(4) : fin;
    std::vector<wchar_t> vol(fin.size() + 2, 0);
    if (!::GetVolumePathNameW(ask.c_str(), vol.data(), (DWORD)vol.size()))
        return false;
    std::wstring v = vol.data();
    if (v.compare(0, 4, L"\\\\?\\") == 0)
        v.erase(0, 4);
    if (!(v.size() == 3 && v[1] == L':' && v[2] == L'\\'))
        return false;
    drive = (wchar_t)(c >= L'a' ? c - L'a' + L'A' : c);
    rel   = fin.substr(7);
    while (!rel.empty() && rel.back() == L'\\')
        rel.pop_back();
    return true;
}

// Every watch with a handle of its own, for hold_off() (the drives' roots,
// above every folder, are never held off); and the holds on now. Both under g_reg_m.
std::mutex                              g_reg_m;
std::vector<std::weak_ptr<Watch>>       g_reg;
std::vector<std::shared_ptr<HoldState>> g_holds;

// `w` enrolled. True when a hold now on is over its folder: it is put under
// that hold (let go of until it is released) -- a window opened into a folder
// being moved held it open, and the move's last step failed. The thread
// serving it is to look (signal()).
bool enrol(const std::shared_ptr<Watch>& w)
{
    std::lock_guard<std::mutex> lock(g_reg_m);
    g_reg.erase(std::remove_if(g_reg.begin(), g_reg.end(), [](const std::weak_ptr<Watch>& x) { return x.expired(); }),
                g_reg.end());
    g_reg.push_back(w);
    // Under every hold over it, once each (as hold_off() counts those there
    // when it comes): counted under the first alone, it opened its folder
    // again when that one was released, the other still on.
    bool any = false;
    for (const auto& st : g_holds)
        if (covers(*st, w->dir)) {
            if (w->held.fetch_add(1) == 0) {
                std::lock_guard<std::mutex> ack(g_ack_m);
                w->acked = false;
            }
            st->held.push_back(w);
            any = true;
        }
    return any;
}

// A hold came or went: the thread serving the watch looks.
void signal(Watch& w)
{
    if (w.shared) {
        if (g_pool)
            g_pool->wake();
    } else if (w.ctl_event)
        ::SetEvent(w.ctl_event);
}

} // namespace

Handle start(const std::wstring& dir, bool subtree, Sink sink, bool paths, bool folders_only, int mode)
{
    // On this computer's own drives the folder is opened here; a share's (or a
    // mapped drive's) on the watch's own thread (run()): CreateFile on a server
    // that does not answer waits out the network's timeout, and this is called
    // on the frame thread -- every window going into such a folder, the tree
    // at each F5, froze that long.
    const bool   here = local(dir);
    const HANDLE h    = here ? open_watched(dir) : INVALID_HANDLE_VALUE;
    if (here && h == INVALID_HANDLE_VALUE)
        return nullptr;
    auto w        = std::make_shared<Watch>();
    w->dir        = dir;
    w->subtree    = subtree || paths;
    w->paths      = paths;
    // (Attributes too: a folder made hidden or shown again -- Properties,
    // attrib -- told nothing, and the tree kept it, or left it out, until F5.
    // A file's attribute change brings its name, looked up and passed over.)
    if (folders_only)
        w->filter = kFolderFilter;
    w->sink       = std::move(sink);
    w->handle     = h;
    w->buffer.resize((folders_only ? kBufferBytesFolder : kBufferBytes) / sizeof(DWORD));
    // The tree's watches (folders only, the folder itself) share a thread;
    // a window's folder has its own.
    if (folders_only && !w->subtree && here) {
        w->shared = true;
        if (!g_pool)
            g_pool = new Pool;
        // Where the folder really is (through a link or a substituted drive):
        // on a drive of this computer's own, its drive's root is watched for
        // it, and its own handle let go. Elsewhere (a volume with no letter)
        // it keeps its handle, as before.
        const std::wstring fin = final_path(h);
        wchar_t            drive = 0;
        std::wstring       rel;
        if (on_drive(fin, drive, rel) && local(std::wstring(1, drive) + L":")) {
            ::CloseHandle(h);
            w->handle = INVALID_HANDLE_VALUE;
            w->buffer.clear();
            w->sub   = true;
            w->drive = drive;
            w->real  = std::wstring(1, drive) + L":\\" + rel;
            w->rel   = rel;
            fold(w->rel);
            g_pool->add(w);
            return w;
        }
        enrol(w);   // (under a hold now on: the Pool lets it go as it takes it up)
        g_pool->add(w);
        return w;
    }
    // A window's folder followed with no handle of its own (`mode` 1, 2), on
    // one of this computer's own drives: its drive's root, or its change
    // journal, hands it its changes (Watch::win). Its folder is known by its
    // file id from here on: asked where it is when a folder is renamed or
    // removed. Elsewhere (a share, a volume with no letter) it keeps its handle.
    if (!folders_only && (mode == 1 || mode == 2) && here) {
        const std::wstring         fin = final_path(h);
        wchar_t                    drive = 0;
        std::wstring               rel;
        BY_HANDLE_FILE_INFORMATION info{};
        if (on_drive(fin, drive, rel) && local(std::wstring(1, drive) + L":") && ::GetFileInformationByHandle(h, &info)) {
            FILE_ID_INFO whole{};
            if (::GetFileInformationByHandleEx(h, FileIdInfo, &whole, sizeof whole)) {
                w->fid128     = whole.FileId;
                w->has_fid128 = true;
            }
            ::CloseHandle(h);
            w->handle = INVALID_HANDLE_VALUE;
            w->buffer.clear();
            w->shared = true;
            w->win    = true;
            w->mode   = mode;
            w->drive  = drive;
            w->fid    = ((uint64_t)info.nFileIndexHigh << 32) | info.nFileIndexLow;
            w->real   = std::wstring(1, drive) + L":\\" + rel;
            w->rel    = rel;
            fold(w->rel);
            w->real_key = std::wstring(1, drive) + L":" + (rel.empty() ? std::wstring() : L"\\" + rel);
            fold(w->real_key);
            if (!g_pool)
                g_pool = new Pool;
            g_pool->add(w);
            return w;
        }
    }
    w->remote     = !here;   // (its folder opened by run(), first thing)
    w->stop_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    w->ctl_event  = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (enrol(w))
        ::SetEvent(w->ctl_event);   // under a hold now on: let go of at once
    work::run("watch: start", [w] { w->run(); });
    return w;
}

void stop(Handle& h)
{
    if (!h)
        return;
    {
        std::lock_guard<std::mutex> lock(h->m);
        h->stopped = true;
    }
    if (h->shared && g_pool)
        g_pool->wake();
    else
        ::SetEvent(h->stop_event);
    h.reset();
}

// ---- holds -------------------------------------------------------------------

namespace {

// The hold `st` (its folders, its drive) put on: see hold_off().
void put_on(const std::shared_ptr<HoldState>& st)
{
    // No folder under them is opened by a Reading from now on (a folder-size
    // walk's handle there kept them from being renamed just as a watch's did).
    {
        std::lock_guard<std::mutex> lock(g_ack_m);
        g_held_tops.insert(g_held_tops.end(), st->tops.begin(), st->tops.end());
    }
    // The watches there now are let go of; one started under them before the
    // release is too (enrol()).
    std::vector<std::shared_ptr<Watch>> held;
    {
        std::lock_guard<std::mutex> lock(g_reg_m);
        g_holds.push_back(st);
        for (const auto& weak : g_reg) {
            auto w = weak.lock();
            if (!w || w->is_stopped() || !covers(*st, w->dir))
                continue;
            if (w->held.fetch_add(1) == 0) {
                std::lock_guard<std::mutex> ack(g_ack_m);
                w->acked = false;
            }
            st->held.push_back(w);
            held.push_back(w);
        }
    }
    for (auto& w : held)
        signal(*w);
    // A drive's: its root's watch too (the Pool's), waited for there.
    if (st->drive && g_pool)
        g_pool->leave(st->drive);
    // Until they have let go, and the Readings under them have ended.
    {
        std::unique_lock<std::mutex> lock(g_ack_m);
        g_ack_cv.wait_for(lock, std::chrono::milliseconds(kHoldWaitMs), [&] {
            for (auto& w : held)
                if (!w->acked)
                    return false;
            for (const std::wstring* r : g_reading)
                for (const std::wstring& t : st->tops)
                    if (reading_held(*r, t))
                        return false;
            return true;
        });
    }
}

} // namespace

Hold hold_off(const std::vector<std::wstring>& paths)
{
    Hold out;
    auto st = std::make_shared<HoldState>();
    for (const std::wstring& p : paths)
        if (!p.empty())
            st->tops.push_back(trimmed(p));
    if (st->tops.empty())
        return out;
    put_on(st);
    out.s_ = std::move(st);
    return out;
}

Hold hold_drive(wchar_t drive)
{
    Hold out;
    if (drive >= L'a' && drive <= L'z')
        drive = (wchar_t)(drive - L'a' + L'A');
    if (drive < L'A' || drive > L'Z')
        return out;
    auto st   = std::make_shared<HoldState>();
    st->drive = drive;
    st->tops.push_back(std::wstring(1, drive) + L":");   // (every folder of it is under this one)
    put_on(st);
    out.s_ = std::move(st);
    return out;
}

void Hold::moved(const std::wstring& from, const std::wstring& to)
{
    if (s_ && !from.empty() && !to.empty())
        s_->moves.push_back({ trimmed(from), trimmed(to) });
}

void Hold::release()
{
    if (!s_)
        return;
    // Off the list of holds on (a watch started now is not put under it), and
    // its folders open to Readings again.
    std::vector<std::shared_ptr<Watch>> held;
    {
        std::lock_guard<std::mutex> lock(g_reg_m);
        g_holds.erase(std::remove(g_holds.begin(), g_holds.end(), s_), g_holds.end());
        held.swap(s_->held);
    }
    {
        std::lock_guard<std::mutex> lock(g_ack_m);
        for (const std::wstring& t : s_->tops) {
            const auto it = std::find(g_held_tops.begin(), g_held_tops.end(), t);
            if (it != g_held_tops.end())
                g_held_tops.erase(it);
        }
    }
    for (auto& w : held) {
        // Its folder is under one that moved: where it is now (the deepest move that names it).
        const std::pair<std::wstring, std::wstring>* best = nullptr;
        for (const auto& mv : s_->moves)
            if (under(w->dir, mv.first) && (!best || mv.first.size() > best->first.size()))
                best = &mv;
        if (best) {
            std::lock_guard<std::mutex> lock(w->m);
            w->moved_after = best->second + w->dir.substr(best->first.size());
        }
        if (w->held.fetch_sub(1) == 1)
            signal(*w);
    }
    // A drive's: its root may be watched again.
    if (s_->drive && g_pool)
        g_pool->back(s_->drive);
    s_.reset();
}

Reading::Reading(const std::wstring& dir) : dir_(trimmed(dir))
{
    std::lock_guard<std::mutex> lock(g_ack_m);
    for (const std::wstring& t : g_held_tops)
        if (reading_held(dir_, t))
            return;   // (not ok)
    g_reading.push_back(&dir_);
    ok_ = true;
}

Reading::~Reading()
{
    if (!ok_)
        return;
    {
        std::lock_guard<std::mutex> lock(g_ack_m);
        const auto it = std::find(g_reading.begin(), g_reading.end(), &dir_);
        if (it != g_reading.end())
            g_reading.erase(it);
    }
    g_ack_cv.notify_all();
}

} // namespace watch
} // namespace fx

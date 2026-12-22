// File operation jobs -- see jobs.h.

#include "src/jobs.h"

#include "src/bin.h"
#include "src/bridge.h"
#include "src/config.h"
#include "src/disks.h"
#include "src/fastops.h"
#include "src/journal.h"
#include "src/listing.h"
#include "src/mtp.h"
#include "src/shellmenu.h"
#include "src/sizes.h"
#include "src/watch.h"
#include "src/zip.h"

#include "dil/json/dil_json.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"
#include "dil/runtime/dil_windows.h"
#include "dil/taskbar/dil_taskbar_progress.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <winioctl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <deque>
#include <iterator>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace jobs {

namespace {

using Clock = std::chrono::steady_clock;

// Interrupted: a copy or move of Filo's own engine cut off when a Filo was
// killed or crashed (its journal, src/fastops.h), listed at the next start
// for Resume or Forget. It never runs as itself: Resume submits a new job.
enum State { Preparing = 0, Waiting = 1, Checking = 2, Asking = 3, Running = 4, Paused = 5, Done = 6, Failed = 7, Cancelled = 8,
             Interrupted = 9 };

// A name that clashes, as the conflict window shows it.
struct Clash
{
    size_t       leaf = 0;     // which of the job's leaves
    std::wstring name;
    std::wstring where;        // the folder it is going into
    bool         src_dir = false, dst_dir = false;
    uint64_t     src_size = 0, dst_size = 0;
    FILETIME     src_time{}, dst_time{};
    // Another item of this same job goes to that name (a subfolder search's
    // two "a.txt" pasted into one folder): `holder` is its leaf, and the "dst"
    // fields above are its. It was not seen at all -- each was checked against
    // the folder as it was, and the second replaced the first unasked (a move
    // lost the first for good). `on_disk`: the name is taken in the folder too.
    bool         own     = false;
    size_t       holder  = 0;
    bool         on_disk = false;
};

// One thing the engine is given: an item, where it goes, under what name.
struct Leaf
{
    std::wstring         src, dest_dir, name;
    std::vector<uint8_t> pidl;
    bool                 dir     = false;
    bool                 skip    = false;
    bool                 replace = false;
    // What the scan saw of it (a file's size), so it is not asked of the disk again.
    bool                 known   = false;
    uint64_t             size    = 0;
    FILETIME             time{};   // ...and its date (another item of the job clashing with it is shown it)
};

struct Job
{
    int         id = 0;
    Request     req;
    std::string title;
    HWND        owner = nullptr;
    bool        own_progress  = true;
    bool        own_conflicts = true;
    // Filo's own engine (src/fastops.h, setting ops.engine) for its copies and
    // moves, and for its deletes for good; its check of copies (ops.verify).
    bool        fast_copy   = false;
    bool        fast_delete = false;
    int         verify      = 0;
    // An Interrupted row: the cut-off job's journal, and how far it got.
    std::wstring cut_journal;
    size_t       cut_files = 0, cut_done = 0;

    // On the frame thread.
    std::vector<std::wstring> disks;
    bool              queued = true;
    bool              forced = false;
    int               state  = Preparing;
    Clock::time_point created, started, ended;
    bool              finished_handled = false;
    std::string       blocked_by;

    // Between the job's thread and the frame thread.
    std::mutex              m;
    std::condition_variable cv;
    std::atomic<bool>       cancel{ false };
    std::atomic<bool>       paused{ false };
    std::atomic<bool>       thread_done{ false };  // its thread has finished its work (shutdown() waits for it)
    std::atomic<int>        phase{ 0 };            // 1 checking, 2 asking, 3 running
    std::wstring            item;                  // under m
    std::atomic<uint64_t>   done_bytes{ 0 }, total_bytes{ 0 };
    std::atomic<uint64_t>   work_done{ 0 }, work_total{ 0 };
    // A device transfer's bytes still being counted beside it (transfer_any):
    // no fraction is said meanwhile, only the bytes gone so far.
    std::atomic<bool>       counting{ false };
    std::vector<Clash>      clashes;               // under m, while asking
    std::vector<int>        answers;
    bool                    answered = false;

    // Its result, read on the frame thread once it ended.
    bool          ok        = false;
    bool          cancelled = false;
    std::wstring  error;
    journal::Step step;
    bool          has_step = false;
    std::vector<std::wstring> made;   // what the job made at its destination's top (for the cursor)
    // An undo's job (req.undo_of): the items it did undo, and those it found
    // gone, by the path the undo acted on (journal::undone()).
    std::vector<std::wstring> undid, gone;
    // Folders the job could not list (no access, a share or a phone that did
    // not answer): what is in them was not done, and its end says so. They
    // were taken for empty ones, and the job ended "Done".
    size_t unread = 0;

    // The job's thread's own. What it moves or deletes (run()), and Filo's own
    // watches under those let go -- from its first folder renamed or removed
    // (hold_folders()) to its end.
    std::vector<std::wstring> hold_srcs;
    watch::Hold               hold;
    bool                      holding = false;

    // Speed, smoothed over the last few seconds.
    std::deque<std::pair<Clock::time_point, uint64_t>> samples;
    uint64_t samples_tb = 0;   // the total they were taken against (a count that came in late changes their scale)

    // The state its row was last given (tick()): an ended job's row is the
    // same at every tick, so it is put in once, not again four times a second.
    int row_state = -1;
};

std::vector<std::shared_ptr<Job>> g_jobs;     // queue order; rows of the model in step
dil::VecModel<ui::JobRow>         g_rows;
int                               g_next = 1;
dil::TimerHandle                  g_tick;
std::function<void()>             g_idle;     // on_idle()
// The list was idle (nothing to run, no row) at the last tick: g_idle is told
// when it turns so, once -- it was told at every tick while the list stayed
// empty (the status bar's "done" keeps the timer going two seconds), and
// each refreshed every drive: 5 to 9 drive refreshes for every job ended.
bool                              g_was_idle = true;
// A job was running or waiting at the last tick: g_settled is told when none
// is any more (the drives' free space read again), list empty or not.
bool                              g_was_active = false;
std::function<void()>             g_settled;  // on_settled()
bool                              g_forced = false;   // show(): the window was asked for by hand
// The job that last went well, for the status bars' "done" (kDoneShown after it
// ended, unless another runs) -- kept here: its row may go at once (ops.progressStays 0).
std::string                       g_done_title;
Clock::time_point                 g_done_at;
const auto                        kDoneShown = std::chrono::seconds(2);

// The progress window is wanted in front (the host shows and raises it).
void show_window() { ui::Ops::set_showSerial(ui::Ops::showSerial() + 1); }

// Clashes being asked: the job asking, and where it is in its list.
std::deque<int> g_askers;
int             g_asking = 0;
size_t          g_ask_at = 0;
std::vector<int> g_ask_answers;

// What jobs not yet finished will make (a new archive, a folder to extract
// into), upper case: free_name() does not hand those out again.
std::mutex                g_reserved_lock;
std::vector<std::wstring> g_reserved;

std::wstring upper(std::wstring s);
bool         same(const std::wstring& a, const std::wstring& b);
std::wstring join(const std::wstring& dir, const std::wstring& name);

bool reserved(const std::wstring& path)
{
    const std::wstring          k = upper(path);
    std::lock_guard<std::mutex> g(g_reserved_lock);
    return std::find(g_reserved.begin(), g_reserved.end(), k) != g_reserved.end();
}

void reserve(const std::wstring& path, bool on)
{
    if (path.empty())
        return;
    const std::wstring          k = upper(path);
    std::lock_guard<std::mutex> g(g_reserved_lock);
    const auto                  it = std::find(g_reserved.begin(), g_reserved.end(), k);
    if (on && it == g_reserved.end())
        g_reserved.push_back(k);
    else if (!on && it != g_reserved.end())
        g_reserved.erase(it);
}

// ---- leftovers: pending.json -------------------------------------------------------
//
// A staging folder ("Extract here") is written to pending.json, beside
// settings.json, before it is made and taken out once it is gone. A Filo
// killed outright runs nothing, so the next start deletes what is listed.

const wchar_t kStagePrefix[] = L".filo-extract-";
bool stage_name(const std::wstring& name)
{
    return name.compare(0, wcslen(kStagePrefix), kStagePrefix) == 0;
}

// Each with the process that made it: a Filo of another --instance, still
// running, shares this list and its folders are not touched.
// Also listed: a folder a device's files are being copied into ("parts"):
// each comes as a hidden "~name.filo-part" beside its place (put_leaf), and a
// Filo killed meanwhile left that file there for good. The folder is listed,
// not each file (a write of the list for every photo of a phone's thousands);
// the next start deletes only the part files in it -- and in its subfolders
// only for a folder the copy made itself (`deep`): the folder a file was
// dropped into (D:\, a whole profile) is looked at alone, not walked.
struct Pending
{
    std::wstring dir;
    DWORD        pid   = 0;
    bool         parts = false;
    int          uses  = 0;      // parts: the transfers of this Filo copying into it now
    bool         deep  = false;  // parts: its subfolders too
};

// A folder a device copy writes part files into (part_roots()).
struct PartRoot
{
    std::wstring dir;
    bool         deep = false;
};
std::mutex           g_pending_lock;
std::vector<Pending> g_pending_dirs;

bool process_alive(DWORD pid) { return filo_alive(pid); }

std::wstring pending_file() { return cfg::folder() + L"\\pending.json"; }

// The same in the long form, for the calls that open it (a portable Filo's
// settings folder can be past MAX_PATH). save_file() takes the plain one.
std::wstring pending_file_long() { return long_path(pending_file()); }

// An entry as one, whatever Filo wrote it.
std::wstring pending_key(const Pending& p)
{
    return upper(p.dir) + L"|" + std::to_wstring(p.pid) + (p.parts ? (p.deep ? L"|pd" : L"|p") : L"|s");
}

// Other processes' entries this Filo let go of (cleaned after a Filo that was
// killed): not written back from the file. Under g_pending_lock.
std::unordered_set<std::wstring> g_dropped;

// What the file lists now.
std::vector<Pending> read_pending_file()
{
    std::vector<Pending> all;
    std::string          text;
    const HANDLE h = ::CreateFileW(pending_file_long().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return all;
    LARGE_INTEGER size{};
    if (::GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 20)) {
        text.resize((size_t)size.QuadPart);
        DWORD got = 0;
        if (!::ReadFile(h, &text[0], (DWORD)text.size(), &got, nullptr))
            got = 0;
        text.resize(got);
    }
    ::CloseHandle(h);
    dil::json::Value root;
    if (!text.empty() && dil::json::parse(text, root) && root.is_object()) {
        const dil::json::Value& list = root["staging"];
        if (list.is_array())
            for (size_t i = 0; i < list.size(); ++i)
                if (list[i].is_object() && list[i]["path"].is_string()) {
                    Pending p;
                    p.dir   = widen(list[i]["path"].str());
                    p.pid   = list[i]["pid"].is_number() ? (DWORD)list[i]["pid"].to_int() : 0;
                    p.parts = list[i]["parts"].is_bool() && list[i]["parts"].to_bool();
                    // (Without "deep": a list of before it was told; walked, as then.)
                    p.deep = p.parts && (!list[i]["deep"].is_bool() || list[i]["deep"].to_bool());
                    all.push_back(p);
                }
    }
    return all;
}

// The list on disk: written whole (tmp + rename), or removed when empty. Under g_pending_lock.
// Another Filo (--instance) writes this file too: what it listed since this
// one last looked is read back and kept -- each wrote only its own list, and
// the other's entries made meanwhile were lost (a staging folder or part
// files left for good when that Filo was killed then).
void write_pending()
{
    const std::wstring file = pending_file();
    const DWORD        own  = ::GetCurrentProcessId();
    std::vector<Pending>             all;
    std::unordered_set<std::wstring> seen;
    for (const Pending& p : g_pending_dirs)
        if (seen.insert(pending_key(p)).second)
            all.push_back(p);
    for (const Pending& p : read_pending_file()) {
        const std::wstring k = pending_key(p);
        if (p.pid != own && !g_dropped.count(k) && seen.insert(k).second)
            all.push_back(p);
    }
    if (all.empty()) {
        ::DeleteFileW(long_path(file).c_str());
        return;
    }
    dil::json::Value dirs = dil::json::array();
    for (const Pending& d : all) {
        dil::json::Value e = dil::json::object();
        e.set("path", dil::json::Value(narrow(d.dir)));
        e.set("pid", dil::json::Value((int)d.pid));
        if (d.parts) {
            e.set("parts", dil::json::Value(true));
            e.set("deep", dil::json::Value(d.deep));
        }
        dirs.push_back(e);
    }
    dil::json::Value root = dil::json::object();
    root.set("staging", dirs);
    const std::string  text = root.dump(2);
    unsigned long err = 0;
    if (!save_file(file, text, &err))
        dil::log_warning("filo", "pending.json not written: error %lu", err);
}

void pending(const std::wstring& dir, bool on)
{
    std::lock_guard<std::mutex> g(g_pending_lock);
    const auto it = std::find_if(g_pending_dirs.begin(), g_pending_dirs.end(),
                                 [&](const Pending& p) { return !p.parts && same(p.dir, dir); });   // (in any case, as pending_parts)
    if (on && it == g_pending_dirs.end())
        g_pending_dirs.push_back({ dir, ::GetCurrentProcessId() });
    else if (!on && it != g_pending_dirs.end()) {
        if (it->pid != ::GetCurrentProcessId())
            g_dropped.insert(pending_key(*it));   // (another's, cleaned: not read back from the file)
        g_pending_dirs.erase(it);
    } else
        return;
    write_pending();
}

// Folders device files are coming into (Pending.parts), listed or let go --
// several in one write. Counted: two transfers into one folder keep it listed
// until both ended.
void pending_parts(const std::vector<PartRoot>& dirs, bool on)
{
    if (dirs.empty())
        return;
    std::lock_guard<std::mutex> g(g_pending_lock);
    const DWORD pid     = ::GetCurrentProcessId();
    bool        changed = false;
    for (const PartRoot& r : dirs) {
        const auto it = std::find_if(g_pending_dirs.begin(), g_pending_dirs.end(), [&](const Pending& p) {
            return p.parts && p.pid == pid && p.deep == r.deep && same(p.dir, r.dir);
        });
        if (on) {
            if (it != g_pending_dirs.end())
                ++it->uses;
            else {
                g_pending_dirs.push_back({ r.dir, pid, true, 1, r.deep });
                changed = true;
            }
        } else if (it != g_pending_dirs.end() && --it->uses <= 0) {
            g_pending_dirs.erase(it);
            changed = true;
        }
    }
    if (changed)
        write_pending();
}

// A part file's name, as part_name() makes them.
bool part_file_name(const std::wstring& name)
{
    static const wchar_t kTail[] = L".filo-part";
    const size_t         tail    = wcslen(kTail);
    return (name.size() > tail + 1 && name[0] == L'~' && name.compare(name.size() - tail, tail, kTail) == 0) ||
           name.compare(0, 11, L"~filo-part-") == 0;
}

// The part files this Filo's own transfers are writing now (or have written
// and not yet put in place), by their path in upper case: the start-up
// cleaner, walking a killed Filo's folder, leaves them alone -- the same copy
// started again at once into the same folder lost a finished file between
// download() and its rename ("not found").
std::mutex                       g_live_parts_lock;
std::unordered_set<std::wstring> g_live_parts;

std::wstring live_key(const std::wstring& path)
{
    std::wstring k = path;
    if (!k.empty())
        ::CharUpperBuffW(&k[0], (DWORD)k.size());
    return k;
}

// Held while one part file is this process's.
struct LivePart
{
    std::wstring key;
    explicit LivePart(const std::wstring& path) : key(live_key(path))
    {
        std::lock_guard<std::mutex> g(g_live_parts_lock);
        g_live_parts.insert(key);
    }
    ~LivePart()
    {
        std::lock_guard<std::mutex> g(g_live_parts_lock);
        g_live_parts.erase(key);
    }
    LivePart(const LivePart&)            = delete;
    LivePart& operator=(const LivePart&) = delete;
};

// The part files a killed Filo left in `dir`, and with `deep` in its
// subfolders (a transfer lists only the top folders it makes: part_roots()).
// Linked folders are not followed. Only names part_name() makes are deleted.
// (A stack of its own, not a recursion a folder deep.)
void remove_part_files(const std::wstring& top, bool deep)
{
    std::vector<std::wstring> todo{ top };
    WIN32_FIND_DATAW          fd;
    while (!todo.empty()) {
        const std::wstring dir = std::move(todo.back());
        todo.pop_back();
        const HANDLE h = ::FindFirstFileExW(long_path(join(dir, L"*")).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
                                            nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        std::vector<std::wstring> subs;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
                continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (deep && !(fd.cFileName[0] == L'.' && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))))
                    subs.push_back(join(dir, fd.cFileName));
                continue;
            }
            if (!part_file_name(fd.cFileName))
                continue;
            const std::wstring p       = join(dir, fd.cFileName);
            bool               removed = false;
            DWORD              err     = 0;
            {
                // (Held across the delete: a transfer cannot take the name meanwhile.)
                std::lock_guard<std::mutex> g(g_live_parts_lock);
                if (g_live_parts.count(live_key(p)))
                    continue;   // this Filo's own, being written or about to be put in place
                // (Hidden as it came; read-only ignored by the delete itself.)
                removed = fastops::remove_item(p);
                if (!removed)
                    err = ::GetLastError();
            }
            if (removed)
                dil::log_info("filo", "removed a part file left by a device copy: %s", narrow(p).c_str());
            else
                dil::log_info("filo", "a part file left by a device copy could not be removed (error %lu): %s", err,
                              narrow(p).c_str());
        } while (::FindNextFileW(h, &fd));
        ::FindClose(h);
        // (Taken in the order they were listed, as the recursion took them.)
        todo.insert(todo.end(), std::make_move_iterator(subs.rbegin()), std::make_move_iterator(subs.rend()));
    }
}

// What a job reserves: the archive it makes, or the folder it extracts into.
std::wstring output_of(const Request& r)
{
    if (r.kind == Kind::Compress)
        return r.zip;
    if (r.kind == Kind::Extract && !r.staged)
        return r.dest;
    return std::wstring();
}

std::shared_ptr<Job> find(int id)
{
    for (auto& j : g_jobs)
        if (j->id == id)
            return j;
    return nullptr;
}

int index_of(int id)
{
    for (size_t i = 0; i < g_jobs.size(); ++i)
        if (g_jobs[i]->id == id)
            return (int)i;
    return -1;
}

// ---- small things ------------------------------------------------------------------

std::wstring upper(std::wstring s)
{
    if (!s.empty())
        ::CharUpperBuffW(&s[0], (DWORD)s.size());
    return s;
}

bool same(const std::wstring& a, const std::wstring& b)
{
    return ::CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::wstring leaf_of(const std::wstring& p)
{
    std::wstring s = p;
    while (s.size() > 3 && s.back() == L'\\')
        s.pop_back();
    const size_t cut = s.find_last_of(L'\\');
    return cut == std::wstring::npos ? s : s.substr(cut + 1);
}

std::wstring parent_of(const std::wstring& p)
{
    std::wstring s = p;
    while (s.size() > 3 && s.back() == L'\\')
        s.pop_back();
    const size_t cut = s.find_last_of(L'\\');
    if (cut == std::wstring::npos)
        return std::wstring();
    return cut == 2 && s[1] == L':' ? s.substr(0, 3) : s.substr(0, cut);
}

std::wstring join(const std::wstring& dir, const std::wstring& name)
{
    if (dir.empty() || dir.back() == L'\\')
        return dir + name;
    return dir + L'\\' + name;
}

std::string time_text(const FILETIME& ft)
{
    // Local time as it was on that date (summer or winter time), as the list shows it.
    SYSTEMTIME st;
    if (!utc_to_local(ft, st))
        return std::string();
    char buf[64];
    snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

// Two times compared to the whole second, as the conflict window writes them
// (and as a device keeps them): -1 a older, 0 the same, 1 a newer.
int compare_seconds(const FILETIME& a, const FILETIME& b)
{
    const uint64_t s = (((uint64_t)a.dwHighDateTime << 32) | a.dwLowDateTime) / 10000000ull;
    const uint64_t t = (((uint64_t)b.dwHighDateTime << 32) | b.dwLowDateTime) / 10000000ull;
    return s < t ? -1 : s > t ? 1 : 0;
}

std::string left_text(double seconds)
{
    char buf[64];
    if (seconds < 60)
        snprintf(buf, sizeof buf, "%d s left", (int)seconds + 1);
    else if (seconds < 3600)
        snprintf(buf, sizeof buf, "%d min %d s left", (int)seconds / 60, (int)seconds % 60);
    else
        snprintf(buf, sizeof buf, "%d h %d min left", (int)seconds / 3600, ((int)seconds % 3600) / 60);
    return buf;
}

std::wstring error_text(HRESULT hr)
{
    wchar_t* text = nullptr;
    ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                     (DWORD)hr, 0, (LPWSTR)&text, 0, nullptr);
    std::wstring out = text ? text : L"";
    if (text)
        ::LocalFree(text);
    while (!out.empty() && (out.back() == L'\n' || out.back() == L'\r' || out.back() == L' '))
        out.pop_back();
    if (out.empty()) {
        wchar_t buf[32];
        swprintf(buf, 32, L"Error 0x%08X", (unsigned)hr);
        out = buf;
    }
    return out;
}

std::string count_text(size_t n, const std::wstring& one)
{
    return n == 1 ? "\"" + narrow(one) + "\"" : std::to_string(n) + " items";
}

// "1 item was no longer there", "3 items were no longer there".
std::wstring gone_text(size_t n)
{
    return n == 1 ? std::wstring(L"1 item was no longer there") : std::to_wstring(n) + L" items were no longer there";
}

// "1 folder could not be read", "3 folders could not be read" (Job.unread).
std::wstring unread_text(size_t n)
{
    return n == 1 ? std::wstring(L"1 folder could not be read") : std::to_wstring(n) + L" folders could not be read";
}

// A device's folder by its shown name (a storage's root is not "00010001").
// (A drive's root has nothing after its '\': it goes by its own text, "C:\" --
// its properties' job was titled `Changing the properties of ""`.)
std::wstring shown_leaf(const std::wstring& p)
{
    if (mtp::is_mtp(p))
        return mtp::leaf(p);
    const std::wstring leaf = leaf_of(p);
    return leaf.empty() ? p : leaf;
}

std::string title_of(const Request& r)
{
    const size_t n     = r.items.size();
    const std::wstring first = n ? shown_leaf(r.items[0].src) : std::wstring();
    const std::wstring to    = n ? shown_leaf(r.items[0].dest_dir) : std::wstring();
    bool on_device = false;
    for (const Item& it : r.items)
        on_device = on_device || mtp::is_mtp(it.src);
    std::string t;
    switch (r.kind) {
    case Kind::Copy: t = "Copying " + count_text(n, first) + " to " + narrow(to); break;
    case Kind::Move: t = "Moving " + count_text(n, first) + " to " + narrow(to); break;
    case Kind::Recycle:
        // (A device has no Recycle Bin: what is on one is deleted.)
        t = on_device ? "Deleting " + count_text(n, first) : "Moving " + count_text(n, first) + " to the Recycle Bin";
        break;
    case Kind::Delete: t = "Deleting " + count_text(n, first); break;
    case Kind::Restore: t = "Restoring " + count_text(n, first) + " from the Recycle Bin"; break;
    case Kind::Compress: t = "Compressing to " + narrow(leaf_of(r.zip)); break;
    case Kind::Extract: t = "Extracting " + narrow(leaf_of(r.zip)) + " to " + narrow(leaf_of(r.dest)); break;
    case Kind::Props: t = "Changing the properties of " + count_text(n, first) + (r.props.recursive ? " and what is inside" : ""); break;
    }
    if (r.undo_of)
        t = "Undo: " + t;
    else if (r.redo)
        t = "Redo: " + t;
    return t;
}

bool attrs(const std::wstring& path, WIN32_FILE_ATTRIBUTE_DATA& a)
{
    return ::GetFileAttributesExW(long_path(path).c_str(), GetFileExInfoStandard, &a) != 0;
}

uint64_t size_of(const WIN32_FILE_ATTRIBUTE_DATA& a) { return ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow; }

// Everything under a folder added up, links not followed. (A stack of its
// own: a recursion a folder deep held each folder's find handle open through
// all that is under it, and a WIN32_FIND_DATAW on the stack a level.)
uint64_t tree_bytes(const std::wstring& dir, const std::atomic<bool>& cancel)
{
    uint64_t                  total = 0;
    std::vector<std::wstring> todo{ dir };
    WIN32_FIND_DATAW          f;
    while (!todo.empty() && !cancel) {
        const std::wstring at = std::move(todo.back());
        todo.pop_back();
        const HANDLE h = ::FindFirstFileExW(long_path(join(at, L"*")).c_str(), FindExInfoBasic, &f, FindExSearchNameMatch,
                                            nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (cancel)
                break;
            if (f.cFileName[0] == L'.' && (f.cFileName[1] == 0 || (f.cFileName[1] == L'.' && f.cFileName[2] == 0)))
                continue;
            if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!(f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                    todo.push_back(join(at, f.cFileName));
            } else
                total += ((uint64_t)f.nFileSizeHigh << 32) | f.nFileSizeLow;
        } while (::FindNextFileW(h, &f));
        ::FindClose(h);
    }
    return total;
}

// A disk folder's size as folder sizes (src/sizes.h) last added it up, when
// whole (nothing under it unreadable) and not old: a folder of the list shown
// is one of its walks' roots, so a copy of it need not walk it all again just
// to count. (Only the progress reads it: a size a little off is no harm.)
bool kept_size(const std::wstring& dir, uint64_t& out)
{
    int64_t bytes = 0, age = 0;
    bool    partial = false;
    if (!sizes::cached(dir, bytes, age, &partial) || partial || bytes < 0 || age > 10 * 60 * 1000)
        return false;
    out = (uint64_t)bytes;
    return true;
}

// A folder and everything in it, for good (the staging folder of an extract).
// Each item through fastops::remove_item() (read-only ignored, a link removed
// itself): every item was given FILE_ATTRIBUTE_NORMAL first -- a write more
// each, and by path, on a link, its target's. Walked with a stack of its own,
// each folder's find handle closed before what is in it is removed; the
// folders then deepest first (the walk lists each before what is in it).
void remove_tree(const std::wstring& dir)
{
    std::vector<std::wstring> dirs, todo{ dir };
    WIN32_FIND_DATAW          f;
    while (!todo.empty()) {
        std::wstring at = std::move(todo.back());
        todo.pop_back();
        const HANDLE h = ::FindFirstFileExW(long_path(join(at, L"*")).c_str(), FindExInfoBasic, &f, FindExSearchNameMatch,
                                            nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            std::vector<std::wstring> files;
            do {
                if (f.cFileName[0] == L'.' && (f.cFileName[1] == 0 || (f.cFileName[1] == L'.' && f.cFileName[2] == 0)))
                    continue;
                if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                    todo.push_back(join(at, f.cFileName));
                else
                    files.push_back(join(at, f.cFileName));   // a file, or a link (the link itself)
            } while (::FindNextFileW(h, &f));
            ::FindClose(h);
            for (const std::wstring& p : files)
                fastops::remove_item(p);
        }
        dirs.push_back(std::move(at));
    }
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it)
        fastops::remove_item(*it);
}

// What a folder's listing says of one of its entries.
struct Seen
{
    DWORD    attrs = 0;
    uint64_t size  = 0;
    FILETIME time{};
};

// A folder's entries with what the listing says of each: one trip a few
// hundred entries, where asking each by name is a trip an entry.
// False: it could not be listed (a drive's empty root, which has not even
// "." and "..", is listed: nothing in it) -- or not to its end: what was
// listed before it stopped is in `out` all the same. (A listing cut short --
// a share gone for a moment -- was taken whole: a destination's names it had
// not given were "free", no clash was asked and the engine's
// FOF_NOCONFIRMATION replaced them; a merged folder's other items stayed
// behind, said Done.)
bool list_dir(const std::wstring& dir, std::vector<std::pair<std::wstring, Seen>>& out)
{
    WIN32_FIND_DATAW f;
    const HANDLE h = ::FindFirstFileExW(long_path(join(dir, L"*")).c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, nullptr,
                                        FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE)
        return ::GetLastError() == ERROR_FILE_NOT_FOUND;
    do {
        if (f.cFileName[0] == L'.' && (f.cFileName[1] == 0 || (f.cFileName[1] == L'.' && f.cFileName[2] == 0)))
            continue;
        Seen s;
        s.attrs = f.dwFileAttributes;
        s.size  = ((uint64_t)f.nFileSizeHigh << 32) | f.nFileSizeLow;
        s.time  = f.ftLastWriteTime;
        out.emplace_back(f.cFileName, s);
    } while (::FindNextFileW(h, &f));
    const bool whole = ::GetLastError() == ERROR_NO_MORE_FILES;
    ::FindClose(h);
    return whole;
}

// What is in the folders a copy or move looks into (the sources' and the
// destinations'), for the time of its scan. The first few names asked of a
// folder are asked of the disk one by one -- one file pasted into a folder of
// half a million is not a reason to read it all; past them the folder is read
// once, and every later name is a lookup.
class Dirs
{
public:
    // `live`: set true when the disk itself was just asked (not the listing).
    bool find(const std::wstring& dir, const std::wstring& name, Seen& out, bool* live = nullptr)
    {
        if (live)
            *live = false;
        Dir& d = dirs_[key(dir)];
        if (!d.loaded && !d.unlisted && ++d.asked > kAskEach) {
            // One that cannot be listed is not taken for empty -- a
            // destination so held "nothing", no clash was asked, and the
            // engine replaced what was there unasked: its names go on being
            // asked one by one (not listed again at each).
            std::vector<std::pair<std::wstring, Seen>> all;
            if (list_dir(dir, all)) {
                d.names.reserve(all.size());
                for (auto& e : all)
                    d.names.emplace(upper(e.first), e.second);
                d.loaded = true;
            } else
                d.unlisted = true;
        }
        if (d.loaded) {
            const auto it = d.names.find(upper(name));
            if (it == d.names.end())
                return false;
            out = it->second;
            return true;
        }
        if (live)
            *live = true;
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if (!attrs(join(dir, name), a))
            return false;
        out.attrs = a.dwFileAttributes;
        out.size  = size_of(a);
        out.time  = a.ftLastWriteTime;
        return true;
    }

private:
    enum { kAskEach = 8 };
    struct Dir
    {
        int  asked  = 0;
        bool loaded = false;
        bool unlisted = false;   // its listing failed: asked name by name
        std::unordered_map<std::wstring, Seen> names;
    };
    static std::wstring key(const std::wstring& dir)
    {
        std::wstring k = upper(dir);
        while (k.size() > 3 && k.back() == L'\\')
            k.pop_back();
        return k;
    }
    std::unordered_map<std::wstring, Dir> dirs_;
};

// free_name(); in a copy's scan `dirs` too. A name `dirs` lists in that
// folder is taken without a trip; one it does not list is still asked of the
// disk -- made since the listing (the question can be open for minutes) and
// handed out anyway, the copy's FOF_NOCONFIRMATION would replace it. So a
// "Keep both" costs one trip, not three (the clashing name, whether it is a
// folder, the free one), and `taken` is a set: a list searched whole for each
// name, 100,000 "Keep both" answers were billions of compares.
std::wstring pick_free(const std::wstring& dir, const std::wstring& name, std::unordered_set<std::wstring>* taken,
                       bool is_folder, Dirs* dirs)
{
    bool folder = is_folder;
    if (!folder) {
        Seen                      s;
        WIN32_FILE_ATTRIBUTE_DATA a{};
        folder = dirs ? dirs->find(dir, name, s) && (s.attrs & FILE_ATTRIBUTE_DIRECTORY)
                      : attrs(join(dir, name), a) && (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    }
    const size_t       dot  = folder ? std::wstring::npos : name.find_last_of(L'.');
    const std::wstring stem = dot == std::wstring::npos || dot == 0 ? name : name.substr(0, dot);
    const std::wstring ext  = dot == std::wstring::npos || dot == 0 ? std::wstring() : name.substr(dot);
    for (int n = 1; n < 100000; ++n) {
        const std::wstring cand = n == 1 ? name : stem + L" (" + std::to_wstring(n) + L")" + ext;
        const std::wstring path = join(dir, cand);
        if (taken && taken->count(upper(path)))
            continue;   // handed out earlier in this job
        Seen s;
        bool live = false;   // the listing's answer was the disk's own just now: not asked twice
        if (dirs && dirs->find(dir, cand, s, &live))
            continue;
        if (!live && ::GetFileAttributesW(long_path(path).c_str()) != INVALID_FILE_ATTRIBUTES)
            continue;
        if (reserved(path))
            continue;   // promised to a job that has not made it yet
        if (taken)
            taken->insert(upper(path));
        return cand;
    }
    return name;
}

std::wstring path_of(IShellItem* item)
{
    std::wstring out;
    PWSTR        raw = nullptr;
    if (item && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) && raw)
        out = raw;
    ::CoTaskMemFree(raw);
    return out;
}

std::vector<uint8_t> pidl_of(IShellItem* item)
{
    std::vector<uint8_t> out;
    PIDLIST_ABSOLUTE     pidl = nullptr;
    if (item && SUCCEEDED(::SHGetIDListFromObject(item, &pidl)) && pidl) {
        const UINT n = ::ILGetSize(pidl);
        out.assign((const uint8_t*)pidl, (const uint8_t*)pidl + n);
        ::CoTaskMemFree(pidl);
    }
    return out;
}

// ---- on the job's thread -------------------------------------------------------------

// Where a paused job waits; false once it is cancelled.
bool gate(Job& j)
{
    while (j.paused && !j.cancel)
        ::Sleep(100);
    return !j.cancel;
}

void set_item(Job& j, const std::wstring& item)
{
    std::lock_guard<std::mutex> g(j.m);
    j.item = item;
}

const HRESULT kCancel = HRESULT_FROM_WIN32(ERROR_CANCELLED);

// Filo is ending (shutdown()): a copy of Filo's own engine stopped now keeps
// its journal, to be offered again at the next start (a user's cancel does not).
std::atomic<bool> g_cut_off{ false };

// A folder of the job's is about to be renamed or removed: Filo's own watches
// under what it moves or deletes (a window showing a subfolder) let go from
// here to the job's end -- Windows refuses to move a folder while anything
// under it is open ("the folder or a file in it is open in another program").
// Once a job, on its thread. (It was from the job's start: for
// the minutes of a big move's copying, with its questions and pauses, every
// window under the source went unwatched and folder sizes there were refused
// -- for a step that comes at the end.)
void hold_folders(Job& j)
{
    if (j.holding || j.hold_srcs.empty())
        return;
    j.holding = true;
    j.hold    = watch::hold_off(j.hold_srcs);
}

// How Filo's own engine (src/fastops.h) steers and reports a job.
fastops::Control fast_control(Job& j)
{
    fastops::Control c;
    c.folders = [&j] { hold_folders(j); };
    c.cancel  = &j.cancel;
    c.paused  = &j.paused;
    c.cut_off = &g_cut_off;
    c.bytes   = [&j](uint64_t done, uint64_t total, const std::wstring& item) {
        j.phase       = 3;
        j.total_bytes = total;
        j.work_total  = total;
        j.done_bytes  = done;
        j.work_done   = done;
        if (!item.empty())
            set_item(j, item);
    };
    // (A count, not bytes: no bytes are said, the speed is of the count.)
    c.count = [&j](uint64_t done, uint64_t total, const std::wstring& what) {
        j.phase       = 3;
        j.total_bytes = 0;
        j.work_total  = total;
        j.work_done   = done;
        if (!what.empty())
            set_item(j, what);
    };
    // Listing first (the card says "Looking at what is there"): how far it got.
    c.looking = [&j](size_t found) {
        set_item(j, found == 1 ? std::wstring(L"1 item found") : std::to_wstring(found) + L" items found");
    };
    return c;
}

// What the engine says as it works: the item now, how far, and what it made
// where (for the journal); it also pauses and stops the job.
class Sink final : public IFileOperationProgressSink
{
public:
    Sink(Job& j, const std::vector<Leaf>& leaves) : j_(j)
    {
        for (size_t i = 0; i < leaves.size(); ++i)
            if (!leaves[i].skip && !leaves[i].src.empty())
                top_[upper(leaves[i].src)] = i;
            else if (!leaves[i].skip && !leaves[i].pidl.empty())   // a restore: known by where it goes back to
                back_[upper(join(leaves[i].dest_dir, leaves[i].name))] = i;
    }

    std::vector<journal::Pair> pairs;
    HRESULT                    first_error = S_OK;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (riid == IID_IUnknown || riid == IID_IFileOperationProgressSink) {
            *out = static_cast<IFileOperationProgressSink*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)::InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override { return (ULONG)::InterlockedDecrement(&refs_); }   // on the stack

    HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return go(); }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT hr, IShellItem*) override { return note(hr); }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR name) override { return pre(item, name); }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr, IShellItem* made) override
    {
        return post(item, hr, made);
    }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR name) override { return pre(item, name); }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr, IShellItem* made) override
    {
        return post(item, hr, made);
    }
    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD, IShellItem* item) override { return pre(item, nullptr); }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem* item, HRESULT hr, IShellItem* made) override
    {
        note(hr);
        if (SUCCEEDED(hr) && made) {
            const std::wstring src = path_of(item);
            if (top_.count(upper(src))) {
                journal::Pair p;
                p.from = src;
                p.pidl = pidl_of(made);   // where it is in the Recycle Bin
                if (!p.pidl.empty())
                    pairs.push_back(std::move(p));
                else
                    j_.undid.push_back(src);   // deleted for good (too big for the bin): undone all the same
            }
        } else if (SUCCEEDED(hr)) {
            const std::wstring src = path_of(item);
            if (top_.count(upper(src)))
                j_.undid.push_back(src);
        }
        return go();
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return go(); }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT hr, IShellItem*) override
    {
        return note(hr);
    }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT total, UINT so_far) override
    {
        j_.work_total = total;
        j_.work_done  = so_far;
        return go();
    }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }

private:
    HRESULT go() { return gate(j_) ? S_OK : kCancel; }
    HRESULT note(HRESULT hr)
    {
        if (FAILED(hr) && hr != kCancel && first_error == S_OK)
            first_error = hr;
        return S_OK;
    }
    HRESULT pre(IShellItem* item, LPCWSTR name)
    {
        PWSTR raw = nullptr;
        if (name && *name)
            set_item(j_, name);
        else if (item && SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &raw)) && raw)
            set_item(j_, raw);
        ::CoTaskMemFree(raw);
        return go();
    }
    HRESULT post(IShellItem* item, HRESULT hr, IShellItem* made)
    {
        note(hr);
        if (SUCCEEDED(hr) && made) {
            const std::wstring src = path_of(item);
            if (top_.count(upper(src))) {
                journal::Pair p;
                p.from = src;
                p.to   = path_of(made);
                if (!p.to.empty())
                    pairs.push_back(std::move(p));
            } else if (!back_.empty()) {
                journal::Pair p;   // out of the Recycle Bin: "...\$Rxxx" -> where it was
                p.from = src;
                p.to   = path_of(made);
                if (!p.to.empty() && back_.count(upper(p.to)))
                    pairs.push_back(std::move(p));
            }
        }
        return go();
    }

    Job&                                    j_;
    LONG                                    refs_ = 1;
    std::unordered_map<std::wstring, size_t> top_;
    std::unordered_map<std::wstring, size_t> back_;
};

IShellItem* item_of(const std::wstring& path)
{
    IShellItem* item = nullptr;
    ::SHCreateItemFromParsingName(long_path(path).c_str(), nullptr, IID_PPV_ARGS(&item));
    if (!item)
        ::SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    return item;
}

// The leaves through the engine. False when it failed or was cancelled.
bool perform(Job& j, Kind kind, const std::vector<Leaf>& leaves, DWORD flags, std::vector<journal::Pair>& pairs)
{
    IFileOperation* op = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) || !op) {
        j.error = L"The Windows file engine could not be started";
        return false;
    }
    op->SetOperationFlags(flags);
    if (j.owner)
        op->SetOwnerWindow(j.owner);
    hold_folders(j);   // (Windows' engine moves and removes folders as it comes to them)
    Sink  sink(j, leaves);
    DWORD cookie = 0;
    op->Advise(&sink, &cookie);

    std::unordered_map<std::wstring, IShellItem*> folders;
    auto folder = [&](const std::wstring& dir) -> IShellItem* {
        const std::wstring k  = upper(dir);
        const auto         it = folders.find(k);
        if (it != folders.end())
            return it->second;
        if (::GetFileAttributesW(long_path(dir).c_str()) == INVALID_FILE_ATTRIBUTES)
            make_folders(dir);   // a folder an undo goes back into
        IShellItem* f = item_of(dir);
        folders[k]    = f;
        return f;
    };

    // `refused`: found, but not taken by the engine -- where it goes could not
    // be made or opened, or the engine would not queue it. They were passed
    // over without a count: with other items queued the job ended "Done".
    int queued = 0, missing = 0, refused = 0;
    std::vector<std::wstring> from_bin;   // Restore: where each item is in the Recycle Bin ("...\$Rxxx")
    for (const Leaf& l : leaves) {
        if (l.skip)
            continue;
        IShellItem* item = nullptr;
        if (!l.pidl.empty())
            ::SHCreateItemFromIDList((PCIDLIST_ABSOLUTE)l.pidl.data(), IID_PPV_ARGS(&item));
        else
            item = item_of(l.src);
        if (!item) {
            ++missing;   // gone since it was selected, cut or copied: said at the end
            j.gone.push_back(l.pidl.empty() ? l.src : join(l.dest_dir, l.name));
            continue;
        }
        if (kind == Kind::Restore && !l.pidl.empty()) {
            const std::wstring in_bin = path_of(item);
            if (!in_bin.empty())
                from_bin.push_back(in_bin);
        }
        HRESULT     hr   = E_FAIL;
        const wchar_t* name = l.name.empty() ? nullptr : l.name.c_str();
        switch (kind) {
        case Kind::Copy:
            if (IShellItem* to = folder(l.dest_dir))
                hr = op->CopyItem(item, to, name, nullptr);
            break;
        case Kind::Move:
        case Kind::Restore:
            if (IShellItem* to = folder(l.dest_dir))
                hr = op->MoveItem(item, to, name, nullptr);
            break;
        default:
            hr = op->DeleteItem(item, nullptr);
            break;
        }
        if (SUCCEEDED(hr))
            ++queued;
        else
            ++refused;
        item->Release();
    }
    bool ok = false;
    if (queued > 0) {
        const HRESULT hr = op->PerformOperations();
        BOOL aborted = FALSE;
        op->GetAnyOperationsAborted(&aborted);
        ok = SUCCEEDED(hr) && !aborted && sink.first_error == S_OK;
        if (j.cancel || hr == kCancel)
            j.cancelled = true;
        else if (sink.first_error != S_OK)
            j.error = error_text(sink.first_error);
        else if (FAILED(hr))
            j.error = error_text(hr);
        else if (aborted)
            j.cancelled = true;
        // The rest was done, and the job says what was not: it ended "Done"
        // with fewer items than it was given, without a word.
        if (ok && (missing > 0 || refused > 0)) {
            std::wstring said = missing > 0 ? gone_text((size_t)missing) : std::wstring();
            if (refused > 0)
                said += (said.empty() ? L"" : L"; ") +
                        (refused == 1 ? std::wstring(L"1 item could not be started")
                                      : std::to_wstring(refused) + L" items could not be started");
            ok      = false;
            j.error = said + L"; the rest was done";
        }
        // Out of the bin: the engine moves the item and leaves its record
        // ("$Ixxx") behind, which the bin no longer lists (src/bin.h).
        if (!from_bin.empty())
            bin::drop_orphans(from_bin);
    } else
        // (Found, and none taken: for a copy, a move or a restore it is the
        // folder they go into that could not be made or opened.)
        j.error = refused > 0 && missing == 0 && (kind == Kind::Copy || kind == Kind::Move || kind == Kind::Restore)
                      ? L"The folder it goes into could not be opened"
                      : L"Nothing could be found to work on";
    op->Unadvise(cookie);
    for (auto& f : folders)
        if (f.second)
            f.second->Release();
    op->Release();
    pairs = std::move(sink.pairs);
    return ok;
}

// A copy or move by Filo's own engine (src/fastops.h), its clashes settled:
// what it could not do goes to Windows' engine at the end (`flags`, as for
// perform()), then the copies are checked and a move's originals taken away.
// `pairs` gets each unit that went: its folder's or file's own pair (the
// files Windows' engine did inside a folder are covered by it).
bool run_fast(Job& j, Kind kind, fastops::Transfer& t, DWORD flags, std::vector<journal::Pair>& pairs)
{
    j.phase                        = 1;
    const fastops::Outcome o       = t.run();
    const auto&            units   = t.units();
    for (size_t g : o.gone)
        j.gone.push_back(units[g].src);
    bool ok = true;
    if (!o.cancelled && !o.to_shell.empty()) {
        // Windows' engine says its own progress: the bytes are not the job's any more.
        j.total_bytes = 0;
        j.done_bytes  = 0;
        j.work_total  = 0;
        j.work_done   = 0;
        std::vector<Leaf>                plain, asked;
        std::unordered_set<std::wstring> tops;   // upper(src) of the units handed over whole
        for (const fastops::Left& l : o.to_shell) {
            Leaf x;
            x.src      = l.src;
            x.dest_dir = parent_of(l.dst);
            x.name     = leaf_of(l.dst);
            if (l.whole)
                tops.insert(upper(l.src));
            (l.exists ? asked : plain).push_back(std::move(x));
        }
        auto shell = [&](const std::vector<Leaf>& ls, DWORD f) {
            std::vector<journal::Pair> got;
            const bool                 r = perform(j, kind, ls, f, got);
            for (journal::Pair& p : got)
                if (tops.count(upper(p.from)))
                    pairs.push_back(std::move(p));
            return r;
        };
        // Every clash was settled: what is in the way is to be replaced. A
        // file that turned up meanwhile where one was going is not: kept beside it.
        if (!plain.empty())
            ok = shell(plain, flags | FOF_NOCONFIRMATION) && ok;
        if (!asked.empty() && !j.cancel)
            ok = shell(asked, (flags & ~(DWORD)FOF_NOCONFIRMATION) | FOF_RENAMEONCOLLISION) && ok;
    }
    std::vector<std::wstring> bad, kept;
    t.finish(bad, kept);
    // A move's originals that could not be deleted (in use, no access):
    // Windows' engine tries them (it can ask for elevation and says what holds
    // one); what still stays is said below -- the move became a copy there.
    size_t stayed = 0;
    if (!kept.empty() && !j.cancel) {
        std::vector<Leaf> del;
        for (const std::wstring& k : kept) {
            Leaf x;
            x.src = k;
            del.push_back(std::move(x));
        }
        const std::wstring         error  = j.error;
        const auto                 undid  = j.undid;
        const auto                 gone   = j.gone;
        std::vector<journal::Pair> ignore;
        perform(j, Kind::Delete, del, (DWORD)FOF_NOCONFIRMATION | (j.own_progress ? (DWORD)FOF_SILENT : 0), ignore);
        j.error = error;   // (said below, as one)
        j.undid = undid;   // (not this job's own items: an undo's list stays its own)
        j.gone  = gone;
        for (const std::wstring& k : kept)
            if (::GetFileAttributesW(long_path(k).c_str()) != INVALID_FILE_ATTRIBUTES)
                ++stayed;
        t.sweep_originals();
    }
    // What went, for the undo journal: a move's units only where their
    // originals went (see fastops::Transfer::done()).
    const std::vector<bool> done = t.done();
    for (size_t u = 0; u < units.size(); ++u)
        if (done[u]) {
            journal::Pair p;
            p.from = units[u].src;
            p.to   = units[u].dst;
            pairs.push_back(std::move(p));
        }
    if (o.cancelled || j.cancel) {
        j.cancelled = true;
        return false;
    }
    auto say = [&](const std::wstring& s) {
        ok      = false;
        j.error = j.error.empty() ? s : j.error + L"; " + s;
    };
    if (o.fatal)
        say(error_text((HRESULT)o.fatal) + L": stopped there, the rest was not done");
    if (o.theirs)
        say((o.theirs == 1 ? std::wstring(L"1 file") : std::to_wstring(o.theirs) + L" files") +
            L" put where the copies go after the copy was cut off " + (o.theirs == 1 ? L"was" : L"were") + L" kept, and not copied over");
    if (stayed)
        say((stayed == 1 ? std::wstring(L"1 original") : std::to_wstring(stayed) + L" originals") +
            L" could not be deleted (in use or no access): " + (stayed == 1 ? L"its copy is made" : L"their copies are made"));
    if (!bad.empty()) {
        std::wstring names;
        for (size_t i = 0; i < bad.size() && i < 3; ++i)
            names += (i ? L", " : L"") + leaf_of(bad[i]);
        if (bad.size() > 3)
            names += L"...";
        std::wstring said = (bad.size() == 1 ? std::wstring(L"1 copy does") : std::to_wstring(bad.size()) + L" copies do") +
                            L" not match the original (" + names + L")";
        if (kind == Kind::Move)
            said += bad.size() == 1 ? L"; the original was kept" : L"; their originals were kept";
        ok      = false;
        j.error = j.error.empty() ? said : j.error + L"; " + said;
    }
    return ok;
}

// The leaves (clashes settled) by Filo's own engine.
bool own_transfer(Job& j, Kind kind, const std::vector<Leaf>& leaves, DWORD flags, std::vector<journal::Pair>& pairs)
{
    std::vector<fastops::Unit> units;
    for (const Leaf& l : leaves)
        if (!l.skip)
            units.push_back({ l.src, join(l.dest_dir, l.name.empty() ? leaf_of(l.src) : l.name), l.replace });
    fastops::Transfer t(std::move(units), kind == Kind::Move, (fastops::Verify)std::max(0, std::min(2, j.verify)), widen(j.title),
                        fast_control(j));
    return run_fast(j, kind, t, flags, pairs);
}

// The conflict window asks; the job waits for every answer. False: cancelled.
bool ask(const std::shared_ptr<Job>& jp, const std::vector<Clash>& clashes, std::vector<int>& answers)
{
    Job& j = *jp;
    {
        std::lock_guard<std::mutex> g(j.m);
        j.clashes  = clashes;
        j.answered = false;
    }
    j.phase = 2;
    const int id = j.id;
    dil::post([id] {
        g_askers.push_back(id);
        if (!g_asking)
            dil::after(0, [] { answer(-2, false); });   // shows the first
    });
    std::unique_lock<std::mutex> lock(j.m);
    j.cv.wait(lock, [&] { return j.answered || j.cancel; });
    answers = j.answers;
    return !j.cancel;
}

// The names a job's leaves go to: upper(target) -> the first leaf going there.
using Claims = std::unordered_map<std::wstring, size_t>;

// Leaf `l` goes to `target`, where an earlier leaf of the same job (`holder`)
// goes too: asked as a clash, the other item standing for "what is there".
void own_clash(Leaf l, const std::wstring& target, const std::wstring& where, size_t holder, bool on_disk,
               std::vector<Leaf>& leaves, std::vector<Clash>& clashes)
{
    const Leaf& h = leaves[holder];
    Clash       c;
    c.leaf     = leaves.size();
    c.name     = leaf_of(target);
    c.where    = where;
    c.src_dir  = l.dir;
    c.dst_dir  = h.dir;
    c.src_size = l.dir ? 0 : l.size;
    c.dst_size = h.dir ? 0 : h.size;
    c.src_time = l.time;
    c.dst_time = h.time;
    c.own      = true;
    c.holder   = holder;
    c.on_disk  = on_disk;
    clashes.push_back(c);
    leaves.push_back(std::move(l));
}

// The answers to `clashes` into `leaves`. `free_for`: a free name for a leaf (Keep both).
// A clash of the job's own answered Replace: this one goes to the name and the
// other is skipped -- it would only be written over, and a moved one stays
// where it is rather than being lost. When the other goes elsewhere by now
// (kept both, skipped) and the name is taken in the folder, what is there was
// kept by the answer about the other: this one is kept beside it too.
void apply_answers(const std::vector<Clash>& clashes, const std::vector<int>& answers, std::vector<Leaf>& leaves,
                   const std::function<std::wstring(const Leaf&, const std::wstring&)>& free_for)
{
    Claims owner;   // a name taken over by a Replace: the leaf that has it now
    for (size_t i = 0; i < clashes.size() && i < answers.size(); ++i) {
        const Clash& c = clashes[i];
        Leaf&        l = leaves[c.leaf];
        int          a = answers[i];
        // A file cannot replace a folder, nor a folder a file; and two folders
        // of one job are not poured into one: both are kept.
        if ((c.src_dir != c.dst_dir || (c.own && c.dst_dir)) && (a == 0 || a == 3))
            a = 2;
        if (a == 3) {
            // Against what has the name now: for one of the job's own, the item
            // a Replace before gave it to -- not the first that wanted it (three
            // "a.txt" answered "Replace if newer": the middle one replaced the
            // newest, which was then skipped).
            FILETIME there = c.dst_time;
            if (c.own) {
                const auto o = owner.find(upper(join(l.dest_dir, c.name)));
                there        = leaves[o != owner.end() ? o->second : c.holder].time;
            }
            a = compare_seconds(c.src_time, there) > 0 ? 0 : 1;
        }
        if (c.own) {
            const std::wstring key = upper(join(l.dest_dir, c.name));
            const auto         o   = owner.find(key);
            Leaf&              h   = leaves[o != owner.end() ? o->second : c.holder];
            if (a == 0) {
                const std::wstring h_name = h.name.empty() ? leaf_of(h.src) : h.name;
                if (!h.skip && same(h_name, c.name))
                    h.skip = true;
                else if (c.on_disk)
                    a = 2;
                if (a == 0)
                    owner[key] = c.leaf;
            }
        }
        if (a == 0)
            l.replace = true;
        else if (a == 1)
            l.skip = true;
        else
            l.name = free_for(l, c.name);
    }
}

// An item scan() / scan_any() is still to look at: a merged folder's items
// wait here, each with what its folder's listing said of it.
struct ScanAt
{
    std::wstring src;
    Seen         known{};
    bool         has_known = false;
    std::wstring dest_dir, name;
};

// Each item of `merged_from` (listed in `inside`) put on `more` to be looked
// at next, into `target`: the last first, so they are taken in the listing's
// order -- each with what is in it before the next (as the recursion went).
void scan_next(const std::wstring& merged_from, const std::vector<std::pair<std::wstring, Seen>>& inside,
               const std::wstring& target, std::vector<ScanAt>& more)
{
    for (auto it = inside.rbegin(); it != inside.rend(); ++it) {
        ScanAt n;
        n.src       = join(merged_from, it->first);
        n.known     = it->second;
        n.has_known = true;
        n.dest_dir  = target;
        more.push_back(std::move(n));
    }
}

// Looks at what is already where the leaves go: a clashing folder is merged
// (its contents looked at in turn), any other clash is listed.
// `known`: what the listing of its folder said of `src` (a merged folder's
// entries are listed once, not asked one by one); null: asked through `dirs`.
// One item; a merged folder's items go on `more` (scan() takes them). It
// called itself for each, a call a merged folder deep.
void scan_one(Job& j, const std::wstring& src, const Seen* known, const std::wstring& dest_dir, const std::wstring& name,
              bool move, std::vector<Leaf>& leaves, std::vector<Clash>& clashes, std::vector<std::wstring>& merged,
              std::unordered_set<std::wstring>& taken, Dirs& dirs, Claims& claims, std::vector<ScanAt>& more)
{
    if (j.cancel)
        return;
    const std::wstring leaf   = name.empty() ? leaf_of(src) : name;
    const std::wstring target = join(dest_dir, leaf);
    Seen s, d;
    if (known)
        s = *known;
    else {
        const std::wstring up = parent_of(src);
        // Gone since it was chosen: left out, and said to an undo (journal::undone()).
        if (!up.empty() && !same(up, src)) {
            if (!dirs.find(up, leaf_of(src), s)) {
                j.gone.push_back(src);
                return;
            }
        } else {
            WIN32_FILE_ATTRIBUTE_DATA a{};   // a drive's root: in no folder's listing
            if (!attrs(src, a)) {
                j.gone.push_back(src);
                return;
            }
            s.attrs = a.dwFileAttributes;
            s.size  = size_of(a);
            s.time  = a.ftLastWriteTime;
        }
    }
    Leaf l;
    l.src      = src;
    l.dest_dir = dest_dir;
    l.name     = name;
    l.dir      = (s.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    l.known    = true;
    l.size     = l.dir ? 0 : s.size;
    l.time     = s.time;
    if (same(target, src)) {
        if (move)
            return;   // onto itself: nothing to do
        l.name = pick_free(dest_dir, leaf_of(src), &taken, l.dir, &dirs);   // a copy beside it
        claims.emplace(upper(join(dest_dir, l.name)), leaves.size());
        leaves.push_back(std::move(l));
        return;
    }
    const std::wstring key     = upper(target);
    const auto         claimed = claims.find(key);
    if (claimed != claims.end()) {
        own_clash(std::move(l), target, dest_dir, claimed->second, dirs.find(dest_dir, leaf, d), leaves, clashes);
        return;
    }
    if (!dirs.find(dest_dir, leaf, d)) {
        claims.emplace(key, leaves.size());
        taken.insert(key);   // (a "Keep both" name is never this one)
        leaves.push_back(std::move(l));
        return;
    }
    const bool dst_dir = (d.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (l.dir && dst_dir && !(s.attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
        // (Merged, not claimed: another folder of that name merges too, and
        // their items of one name clash with each other below.)
        merged.push_back(src);
        std::vector<std::pair<std::wstring, Seen>> inside;
        if (!list_dir(src, inside))
            ++j.unread;   // (not an empty folder: said at the end, transfer())
        scan_next(src, inside, target, more);
        return;
    }
    claims.emplace(key, leaves.size());
    Clash c;
    c.leaf     = leaves.size();
    c.name     = leaf_of(target);
    c.where    = dest_dir;
    c.src_dir  = l.dir;
    c.dst_dir  = dst_dir;
    c.src_size = l.dir ? 0 : s.size;
    c.dst_size = dst_dir ? 0 : d.size;
    c.src_time = s.time;
    c.dst_time = d.time;
    clashes.push_back(c);
    leaves.push_back(std::move(l));
}

// `src` and, when it merges into a folder there, everything in it: with a
// list of its own, not by recursion (as the jobs' other walks are) -- a deep
// chain of folders merged into one of the same shape ran the job's thread
// out of stack.
void scan(Job& j, const std::wstring& src, const Seen* known, const std::wstring& dest_dir, const std::wstring& name,
          bool move, std::vector<Leaf>& leaves, std::vector<Clash>& clashes, std::vector<std::wstring>& merged,
          std::unordered_set<std::wstring>& taken, Dirs& dirs, Claims& claims)
{
    std::vector<ScanAt> more;
    scan_one(j, src, known, dest_dir, name, move, leaves, clashes, merged, taken, dirs, claims, more);
    while (!more.empty() && !j.cancel) {
        const ScanAt at = std::move(more.back());
        more.pop_back();
        scan_one(j, at.src, at.has_known ? &at.known : nullptr, at.dest_dir, at.name, move, leaves, clashes, merged, taken,
                 dirs, claims, more);
    }
}

// Copy or move: clashes settled (Filo's own way), the bytes counted (own
// progress), then the engine. `pairs` gets what went where.
DWORD remove_disk_dir(const std::wstring& dir);

bool transfer(const std::shared_ptr<Job>& jp, Kind kind, std::vector<Leaf> leaves, std::vector<journal::Pair>& pairs)
{
    Job&       j    = *jp;
    const bool move = kind == Kind::Move;
    j.phase         = 1;
    set_item(j, L"");
    // Items gone since they were picked (scan() and perform() list them in
    // j.gone): said at the end. scan() left them out without a word, and a
    // job of nothing but vanished items ended "Done".
    const size_t gone_before = j.gone.size();
    const size_t unread_before = j.unread;   // (folders that could not be listed: said at the end too)
    // The bytes being counted beside the copy (below): stopped however this ends.
    std::shared_ptr<std::atomic<bool>> count_stop;
    struct StopCount
    {
        std::shared_ptr<std::atomic<bool>>& s;
        ~StopCount()
        {
            if (s)
                s->store(true);
        }
    } stop_count{ count_stop };

    // Copied into the folder they are in, all of them: the shell's "name - Copy".
    bool in_place = kind == Kind::Copy && !leaves.empty();
    for (const Leaf& l : leaves)
        in_place = in_place && same(parent_of(l.src), l.dest_dir) && l.name.empty();

    std::vector<std::wstring> merged;
    if (j.own_conflicts && !in_place) {
        std::vector<Leaf>         scanned;
        std::vector<Clash>        clashes;
        std::unordered_set<std::wstring> taken;
        Dirs                      dirs;
        Claims                    claims;
        for (const Leaf& l : leaves)
            scan(j, l.src, nullptr, l.dest_dir, l.name, move, scanned, clashes, merged, taken, dirs, claims);
        if (j.cancel) {
            j.cancelled = true;
            return false;
        }
        if (!clashes.empty()) {
            std::vector<int> answers;
            if (!ask(jp, clashes, answers)) {
                j.cancelled = true;
                return false;
            }
            // (A folder's name is not split at a dot.)
            apply_answers(clashes, answers, scanned, [&](const Leaf& l, const std::wstring& name) {
                return pick_free(l.dest_dir, name, &taken, l.dir, &dirs);
            });
        }
        leaves = std::move(scanned);
    }
    j.phase = 1;

    // Filo's own engine (src/fastops.h) when the settings say so and every item
    // is a plain disk or share path; "name - Copy" in the same folder stays the
    // shell's (it makes those names).
    bool fast = j.fast_copy && !in_place && !leaves.empty();
    for (const Leaf& l : leaves)
        fast = fast && (l.skip || (fastops::plain_path(l.src) && fastops::plain_path(l.dest_dir)));

    // The bytes to go, for the speed and the time left: only where bytes are
    // copied -- a move counts the items going to another volume, each asked
    // for itself (the first item's volume decided for all: a paste from two
    // drives counted none or all). Asked once per source and destination folder.
    // (Filo's own engine counts its own, from its plan.)
    if (j.own_progress && !fast && (kind == Kind::Copy || move)) {
        std::unordered_map<std::wstring, bool> crosses;   // upper(source folder|dest) -> another volume
        auto copied = [&](const Leaf& l) {
            if (!move)
                return true;
            const std::wstring k  = upper(parent_of(l.src)) + L'|' + upper(l.dest_dir);
            const auto         it = crosses.find(k);
            if (it != crosses.end())
                return it->second;
            const bool c = !disks::same_volume(l.src, l.dest_dir);
            crosses.emplace(k, c);
            return c;
        };
        // Files and folders whose size is kept count at once; a folder that
        // has to be walked is walked beside the copy, which starts at once
        // (the engine's own fraction is the percent; the bytes and the speed
        // are said once the count is in). It walked them all first: on a hard
        // disk or a share, minutes of "Looking" before a byte went.
        uint64_t                  total = 0;
        std::vector<std::wstring> to_walk;
        for (const Leaf& l : leaves) {
            if (l.skip || !copied(l))
                continue;
            bool     dir  = l.dir;
            uint64_t size = l.size;
            if (!l.known) {
                WIN32_FILE_ATTRIBUTE_DATA a{};
                if (!attrs(l.src, a))
                    continue;
                dir  = (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                size = size_of(a);
            }
            uint64_t kept = 0;
            if (!dir)
                total += size;
            else if (kept_size(l.src, kept))
                total += kept;
            else
                to_walk.push_back(l.src);
        }
        if (to_walk.empty())
            j.total_bytes = total;
        else {
            count_stop = std::make_shared<std::atomic<bool>>(false);
            std::thread([jp, to_walk, total, stop = count_stop] {
                uint64_t t = total;
                for (const std::wstring& d : to_walk) {
                    if (stop->load() || jp->cancel)
                        return;
                    t += tree_bytes(d, *stop);
                }
                if (!stop->load() && !jp->cancel)
                    jp->total_bytes = t;
            }).detach();
        }
    }
    if (j.cancel) {
        j.cancelled = true;
        return false;
    }

    DWORD flags = FOF_ALLOWUNDO | FOFX_ADDUNDORECORD | FOF_NOCONFIRMMKDIR | FOFX_PRESERVEFILEEXTENSIONS;
    if (j.own_progress)
        flags |= FOF_SILENT;
    if (j.own_conflicts && !in_place)
        flags |= FOF_NOCONFIRMATION;   // every clash was settled: what is left to clash is to be replaced
    if (in_place)
        flags |= FOF_RENAMEONCOLLISION;
    j.phase = 3;
    bool any = false;
    for (const Leaf& l : leaves)
        any = any || !l.skip;
    if (!any) {
        const size_t lost = j.gone.size() - gone_before, shut = j.unread - unread_before;
        if (lost == 0 && shut == 0)
            return true;   // everything skipped
        // Nothing left to do: all of it gone, or in folders that could not be read.
        j.error = lost ? gone_text(lost) : unread_text(shut);
        if (lost && shut)
            j.error += L"; " + unread_text(shut);
        return false;
    }
    bool ok = fast ? own_transfer(j, kind, leaves, flags, pairs) : perform(j, kind, leaves, flags, pairs);
    if (count_stop)
        count_stop->store(true);   // the count beside it is of no use any more
    // Gone at the scan and at the engine, said together (perform() says only its own).
    const size_t gone = j.gone.size() - gone_before;
    if (gone > 0 && (ok || j.error.find(L"no longer there; the rest was done") != std::wstring::npos)) {
        ok      = false;
        j.error = gone_text(gone) + L"; the rest was done";
    }
    // A merged folder that could not be listed: what is in it was not done.
    if (const size_t shut = j.unread - unread_before) {
        static const std::wstring tail = L"; the rest was done";
        if (ok) {
            ok      = false;
            j.error = unread_text(shut) + tail;
        } else if (!j.cancelled && j.error.size() >= tail.size() &&
                   j.error.compare(j.error.size() - tail.size(), tail.size(), tail) == 0)
            j.error = j.error.substr(0, j.error.size() - tail.size()) + L"; " + unread_text(shut) + tail;
    }

    // A merged folder that was moved is empty now (unless something was
    // skipped). A read-only one too (a folder given its own icon is): plain
    // RemoveDirectory refuses it, and it stayed behind, empty, unsaid.
    if (move)
        for (auto it = merged.rbegin(); it != merged.rend(); ++it)
            remove_disk_dir(*it);
    return ok;
}

// ---- phones and cameras (src/mtp.h) ---------------------------------------------------
//
// A copy or move with a device on either side goes through Filo's own engine,
// in chunks: pause and cancel act between two (a fraction of a second), the
// bytes and the speed are the job's own, and a file stopped half-way is not
// left behind. Clashes are always asked by Filo's own window (the shell's
// cannot see a device). Within one device, a move is the device's own
// (nothing goes through the PC); a copy too when the device can.

bool on_device(const std::wstring& p) { return mtp::is_mtp(p); }

FILETIME filetime(int64_t ticks)
{
    FILETIME ft;
    ft.dwLowDateTime  = (DWORD)ticks;
    ft.dwHighDateTime = (DWORD)((uint64_t)ticks >> 32);
    return ft;
}

// What is at `path`, on either side. False: nothing.
bool any_stat(const std::wstring& path, Seen& s)
{
    if (on_device(path)) {
        mtp::Info i;
        if (!mtp::stat(path, i))
            return false;
        s.attrs = i.dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        s.size  = i.dir ? 0 : i.size;
        s.time  = filetime(i.mtime);
        return true;
    }
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!attrs(path, a))
        return false;
    s.attrs = a.dwFileAttributes;
    s.size  = size_of(a);
    s.time  = a.ftLastWriteTime;
    return true;
}

// A folder's entries, on either side (a device's from what the engine keeps).
bool any_list(const std::wstring& dir, std::vector<std::pair<std::wstring, Seen>>& out)
{
    out.clear();
    if (!on_device(dir))
        return list_dir(dir, out);
    Listing           l;
    std::atomic<bool> never(false);
    if (!mtp::list(dir, l, never))
        return false;
    out.reserve(l.entries.size());
    for (const Entry& e : l.entries) {
        Seen s;
        s.attrs = e.attrs;
        s.size  = Listing::is_dir(e) ? 0 : (uint64_t)e.size;
        s.time  = filetime(e.mtime);
        out.emplace_back(std::wstring(l.name(e), e.len), s);
    }
    return true;
}

// Dirs for either side: a device's folder is read once (what the engine keeps).
class AnyDirs
{
public:
    bool find(const std::wstring& dir, const std::wstring& name, Seen& out)
    {
        if (!on_device(dir))
            return disk_.find(dir, name, out);
        auto& d = dev_[upper(dir)];
        if (!d.loaded && !d.unlisted) {
            std::vector<std::pair<std::wstring, Seen>> all;
            if (any_list(dir, all)) {
                for (auto& e : all)
                    d.names.emplace(upper(e.first), e.second);
                d.loaded = true;
            } else
                d.unlisted = true;   // (not an empty folder: each name asked of the device, below)
        }
        if (!d.loaded)
            return any_stat(join(dir, name), out);
        const auto it = d.names.find(upper(name));
        if (it == d.names.end())
            return false;
        out = it->second;
        return true;
    }

    // The disk side's (free names on a disk ask it: pick_free()).
    Dirs* disk() { return &disk_; }

private:
    struct Dir
    {
        bool                                   loaded   = false;
        bool                                   unlisted = false;   // its listing failed
        std::unordered_map<std::wstring, Seen> names;
    };
    Dirs                                  disk_;
    std::unordered_map<std::wstring, Dir> dev_;
};

// free_name() for a device's folder: by what it lists.
std::wstring free_name_any(const std::wstring& dir, const std::wstring& name, std::unordered_set<std::wstring>* taken, bool is_folder,
                           AnyDirs& dirs)
{
    if (!on_device(dir))
        return pick_free(dir, name, taken, is_folder, dirs.disk());
    const size_t       dot  = is_folder ? std::wstring::npos : name.find_last_of(L'.');
    const std::wstring stem = dot == std::wstring::npos || dot == 0 ? name : name.substr(0, dot);
    const std::wstring ext  = dot == std::wstring::npos || dot == 0 ? std::wstring() : name.substr(dot);
    for (int n = 1; n < 100000; ++n) {
        const std::wstring cand = n == 1 ? name : stem + L" (" + std::to_wstring(n) + L")" + ext;
        Seen               s;
        if (dirs.find(dir, cand, s) || reserved(join(dir, cand)))
            continue;
        if (taken && !taken->insert(upper(join(dir, cand))).second)
            continue;   // handed out earlier in this job
        return cand;
    }
    return name;
}

// Everything under a folder added up, on either side.
uint64_t any_tree_bytes(const std::wstring& dir, const std::atomic<bool>& cancel)
{
    uint64_t kept = 0;
    if (!on_device(dir))
        return kept_size(dir, kept) ? kept : tree_bytes(dir, cancel);   // (a folder sizes added up: not walked again)
    if (mtp::kept_size(dir, kept))
        return kept;
    // One walk through the engine (a whole storage asked in one go when the
    // device can; what it walked is kept, so the copy after it lists nothing
    // again), cancelled by the job -- not a folder-by-folder trip of its own.
    uint64_t total = 0;
    mtp::walk(dir, cancel, [&](const std::wstring&, const Listing& l) {
        for (const Entry& e : l.entries)
            if (!Listing::is_dir(e))
                total += (uint64_t)e.size;
    });
    return total;
}

// scan_one() for either side.
void scan_any_one(Job& j, const std::wstring& src, const Seen* known, const std::wstring& dest_dir, const std::wstring& name,
                  bool move, std::vector<Leaf>& leaves, std::vector<Clash>& clashes, std::vector<std::wstring>& merged,
                  std::unordered_set<std::wstring>& taken, AnyDirs& dirs, Claims& claims, std::vector<ScanAt>& more)
{
    if (j.cancel)
        return;
    const std::wstring leaf   = name.empty() ? leaf_of(src) : name;
    const std::wstring target = join(dest_dir, leaf);
    Seen s, d;
    if (known)
        s = *known;
    else if (!any_stat(src, s)) {
        j.gone.push_back(src);   // gone since it was picked: counted, said at the end (transfer_any)
        return;
    }
    Leaf l;
    l.src      = src;
    l.dest_dir = dest_dir;
    l.name     = name;
    l.dir      = (s.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    l.known    = true;
    l.size     = l.dir ? 0 : s.size;
    l.time     = s.time;
    if (same(target, src)) {
        if (move)
            return;
        l.name = free_name_any(dest_dir, leaf_of(src), &taken, l.dir, dirs);   // a copy beside it
        claims.emplace(upper(join(dest_dir, l.name)), leaves.size());
        leaves.push_back(std::move(l));
        return;
    }
    // Another item of this job going to that name (see Clash.own).
    const std::wstring key     = upper(target);
    const auto         claimed = claims.find(key);
    if (claimed != claims.end()) {
        own_clash(std::move(l), target, on_device(dest_dir) ? mtp::display(dest_dir) : dest_dir, claimed->second,
                  dirs.find(dest_dir, leaf, d), leaves, clashes);
        return;
    }
    if (!dirs.find(dest_dir, leaf, d)) {
        claims.emplace(key, leaves.size());
        taken.insert(key);   // (a "Keep both" name is never this one)
        leaves.push_back(std::move(l));
        return;
    }
    const bool dst_dir = (d.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (l.dir && dst_dir && !(s.attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
        // A move within one device is the device's own: a clashing folder is
        // merged by moving what is in it, one by one, as anywhere else.
        merged.push_back(src);
        std::vector<std::pair<std::wstring, Seen>> inside;
        if (!any_list(src, inside))
            ++j.unread;   // (refused, or the device did not answer: said at the end, transfer_any())
        scan_next(src, inside, target, more);
        return;
    }
    claims.emplace(key, leaves.size());
    // A device keeps dates to the second, a disk to the 100 ns: compared as
    // seconds, a file copied there and back is as new as it was.
    auto whole_seconds = [](FILETIME& t) {
        uint64_t v = ((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime;
        v -= v % 10000000ull;
        t.dwLowDateTime  = (DWORD)v;
        t.dwHighDateTime = (DWORD)(v >> 32);
    };
    whole_seconds(s.time);
    whole_seconds(d.time);
    Clash c;
    c.leaf     = leaves.size();
    c.name     = leaf_of(target);
    c.where    = on_device(dest_dir) ? mtp::display(dest_dir) : dest_dir;
    c.src_dir  = l.dir;
    c.dst_dir  = dst_dir;
    c.src_size = l.dir ? 0 : s.size;
    c.dst_size = dst_dir ? 0 : d.size;
    c.src_time = s.time;
    c.dst_time = d.time;
    clashes.push_back(c);
    leaves.push_back(std::move(l));
}

// scan() for either side: a merged folder's items on a list of its own (a
// device's folders are the device's word -- a chain thousands deep, merged,
// ran the job's thread out of stack).
void scan_any(Job& j, const std::wstring& src, const Seen* known, const std::wstring& dest_dir, const std::wstring& name,
              bool move, std::vector<Leaf>& leaves, std::vector<Clash>& clashes, std::vector<std::wstring>& merged,
              std::unordered_set<std::wstring>& taken, AnyDirs& dirs, Claims& claims)
{
    std::vector<ScanAt> more;
    scan_any_one(j, src, known, dest_dir, name, move, leaves, clashes, merged, taken, dirs, claims, more);
    while (!more.empty() && !j.cancel) {
        const ScanAt at = std::move(more.back());
        more.pop_back();
        scan_any_one(j, at.src, at.has_known ? &at.known : nullptr, at.dest_dir, at.name, move, leaves, clashes, merged,
                     taken, dirs, claims, more);
    }
}

// The engine's controls for the job: pause waits in keep_going, cancel stops
// at the next chunk; every chunk's bytes counted.
mtp::Control control_for(Job& j)
{
    mtp::Control c;
    c.keep_going = [&j] { return gate(j); };
    c.progress   = [&j](uint64_t n) {
        j.done_bytes += n;
        j.work_done  = j.done_bytes.load();
        if (!j.counting)
            j.work_total = std::max<uint64_t>(j.total_bytes.load(), j.done_bytes.load());
    };
    return c;
}

// A disk file deleted for good (a move's source), read-only or not
// (fastops::remove_item(): read-only ignored, or taken off the file's own
// handle and put back when it stays -- a file open in a program keeps its
// read-only, hidden and system flags; and a link's target is never touched:
// by path, a read-only link's TARGET lost its flag). The last error is the delete's.
bool delete_disk_file(const std::wstring& path) { return fastops::remove_item(path); }

// What a device transfer could not do whole, said at its end.
struct Left
{
    size_t stuck   = 0;   // copied, but the move could not take the source away
    size_t links   = 0;   // a disk's linked folders (junctions, symbolic links): not followed
    size_t kept    = 0;   // moved folders left where they were: something came into them meanwhile
    size_t missing = 0;   // items gone since they were picked (inside a folder being copied)
    // Folders that could not be listed (refused, as a phone's Android\data):
    // left out, nothing made for them, and the rest went on. The first one's
    // path, as shown, for the end's message.
    size_t       unread = 0;
    std::wstring first_unread;
    void         note_unread(const std::wstring& path)
    {
        ++unread;
        if (first_unread.empty())
            first_unread = mtp::is_mtp(path) ? mtp::display(path) : path;
    }
};

// Whether a device path's device is still connected (a disk path: yes).
bool device_there(const std::wstring& path)
{
    if (!mtp::is_mtp(path))
        return true;
    mtp::Where w;
    return mtp::split(path, w) && !w.device.empty() && mtp::present(w.device);
}

// The disk folders a device's files come into, for pending.json: a folder
// leaf's own folder (cleaned all the way down: the copy makes everything in
// it), a file leaf's destination alone (not walked: it is where the user
// dropped it -- D:\ or a whole profile was walked at the next start). None
// inside a deep one, none twice. Listed per new folder, a phone of many
// albums rewrote and flushed a growing list once for every folder.
std::vector<PartRoot> part_roots(const std::vector<Leaf>& leaves)
{
    std::vector<PartRoot> dirs;
    for (const Leaf& l : leaves)
        if (!l.skip && on_device(l.src) && !on_device(l.dest_dir)) {
            if (l.dir)
                dirs.push_back({ join(l.dest_dir, l.name.empty() ? leaf_of(l.src) : l.name), true });
            else
                dirs.push_back({ l.dest_dir, false });
        }
    // Each by its path upper case, no '\' at its end, and '\' written as the
    // lowest character there is: sorted so, everything inside a folder comes
    // right after it, before any other folder ("A\B", "A\B\C", "A\B C").
    // One pass then keeps the deep ones that are in no other, and each of the
    // others is one search away from the deep one that would hold it. (Each
    // was compared with every one kept before it: a phone's thousands of
    // albums merged into folders already there were millions of compares.)
    const wchar_t kLowest = 1;
    auto key_of = [kLowest](const std::wstring& dir) {
        std::wstring k = upper(dir);
        while (!k.empty() && k.back() == L'\\')
            k.pop_back();
        for (wchar_t& c : k)
            if (c == L'\\')
                c = kLowest;
        return k;
    };
    // `k` is `root` or inside it.
    auto inside = [kLowest](const std::wstring& k, const std::wstring& root) {
        return k.size() >= root.size() && k.compare(0, root.size(), root) == 0 &&
               (k.size() == root.size() || k[root.size()] == kLowest);
    };
    std::vector<std::pair<std::wstring, size_t>> deep;   // key, its place in `dirs`
    for (size_t i = 0; i < dirs.size(); ++i)
        if (dirs[i].deep)
            deep.push_back({ key_of(dirs[i].dir), i });
    std::sort(deep.begin(), deep.end());
    std::vector<PartRoot>     roots;
    std::vector<std::wstring> root_keys;   // the deep ones kept, ascending
    for (const auto& d : deep)
        if (root_keys.empty() || !inside(d.first, root_keys.back())) {
            root_keys.push_back(d.first);
            roots.push_back(dirs[d.second]);
        }
    std::unordered_set<std::wstring> flat;   // the others kept, by key
    for (const PartRoot& d : dirs) {
        if (d.deep)
            continue;
        const std::wstring k  = key_of(d.dir);
        // The deep one that could hold it: the last that sorts at or before it.
        const auto         at = std::upper_bound(root_keys.begin(), root_keys.end(), k);
        if (at != root_keys.begin() && inside(k, *(at - 1)))
            continue;
        if (flat.insert(k).second)
            roots.push_back(d);
    }
    return roots;
}

// A disk item gone since it was picked, said as the device's are.
const wchar_t kGoneFromDisk[] = L"The item is no longer there";

// An item no longer there, on either side: counted, and the job goes on.
bool gone_error(const std::wstring& error)
{
    return error == L"Not found on the device" || error == L"The item is no longer on the device" || error == kGoneFromDisk;
}

// A disk folder taken away when empty. Read-only ignored for the removal
// itself (fastops::remove_item()): a folder that stays (something in it)
// keeps its flags -- a folder's read-only or system flag is what shows its own
// icon (Downloads, Music, desktop.ini). 0 when removed, else the error
// (ERROR_DIR_NOT_EMPTY while anything is in it).
DWORD remove_disk_dir(const std::wstring& dir)
{
    if (fastops::remove_item(dir))
        return 0;
    const DWORD err = ::GetLastError();
    return err ? err : ERROR_ACCESS_DENIED;
}

// A device's folder holds nothing now -- asked of the device itself, not of
// what the engine keeps (a photo the camera saved a moment ago counts).
bool device_folder_empty(const std::wstring& dir)
{
    Listing           l;
    std::atomic<bool> never(false);
    return mtp::list(dir, l, never, true) && l.entries.empty();
}

// A move's source folder, once what it held went across: taken away only
// when nothing is left in it. Something that came in meanwhile (a camera
// saving into DCIM while it was moved), a link left behind, or what could not
// be taken away keeps it -- never deleted unseen with it.
void remove_moved_folder(const std::wstring& dir, bool from_dev, Left& left)
{
    if (from_dev) {
        std::wstring e2;
        if (!device_folder_empty(dir))
            ++left.kept;
        else if (!mtp::remove(dir, e2))
            ++left.stuck;
        return;
    }
    if (const DWORD err = remove_disk_dir(dir))   // (fails while anything is in it)
        ++(err == ERROR_DIR_NOT_EMPTY ? left.kept : left.stuck);
}

// A part file beside where a device's file goes: "~name.filo-part", or a
// short one when that would be past a name's 255 characters.
std::wstring part_name(const std::wstring& name)
{
    if (name.size() + 11 <= 255)
        return L"~" + name + L".filo-part";
    static std::atomic<unsigned> s_n{ 0 };
    wchar_t buf[48];
    swprintf(buf, 48, L"~filo-part-%lx-%x", (unsigned long)::GetCurrentProcessId(), ++s_n);
    return buf;
}

// One leaf where it goes: a file in chunks, a folder made and filled. `made`
// is what it became. A move takes each source away once it is across (a
// folder last, and only empty: see remove_moved_folder()).
bool put_leaf(Job& j, const Leaf& l, bool move, mtp::Control& c, std::wstring& made, std::wstring& error, Left& left)
{
    const std::wstring name     = l.name.empty() ? leaf_of(l.src) : l.name;
    const bool         from_dev = on_device(l.src), to_dev = on_device(l.dest_dir);
    set_item(j, name);
    // A disk's linked folder is not walked into: what it points to may be a
    // whole other disk, or above it (a loop that never ends). A device keeps
    // no links, so it is left out, and said.
    if (l.dir && !from_dev) {
        const DWORD a = ::GetFileAttributesW(long_path(l.src).c_str());
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT)) {
            ++left.links;
            return true;
        }
    }
    // A folder moved where the device cannot move it itself (between two
    // devices, or one without MoveObject) goes the way below, item by item:
    // move_on() walked it on its own, and a folder kept because something came
    // into it meanwhile ended "Done" unsaid, and one item gone since the
    // folder was listed stopped the whole move. Here both are counted (Left).
    if (from_dev && to_dev && !(move && l.dir && !mtp::moves_itself(l.src, l.dest_dir))) {
        // (What the device did by itself, reporting no bytes on the way, is
        // counted by transfer_any() once it is done.)
        return move ? mtp::move_on(l.src, l.dest_dir, name, c, made, error)
                    : mtp::copy_on(l.src, l.dest_dir, name, c, made, error);
    }
    if (l.dir) {
        // Listed before its place is made. One that cannot be listed stopped
        // the whole job ("The folder could not be read", naming none), what
        // came after it never went, and its place was left made, empty, as
        // if copied. Now: gone -- counted as any gone item; the device gone
        // -- the job stops; else (refused) it is counted, left out with
        // nothing made for it, and the rest goes on.
        std::vector<std::pair<std::wstring, Seen>> inside;
        if (!any_list(l.src, inside)) {
            if (!device_there(l.src)) {
                error = L"The device is not connected";
                return false;
            }
            Seen s;
            if (!any_stat(l.src, s)) {
                error = kGoneFromDisk;
                return false;
            }
            left.note_unread(l.src);
            return true;   // (`made` empty: nothing to undo; a move leaves it where it is)
        }
        std::wstring target;
        if (to_dev) {
            if (!mtp::make_folder(l.dest_dir, name, target, error))
                return false;
        } else {
            target = join(l.dest_dir, name);
            if (!::CreateDirectoryW(long_path(target).c_str(), nullptr) && ::GetLastError() != ERROR_ALREADY_EXISTS) {
                error = error_text(HRESULT_FROM_WIN32(::GetLastError()));
                return false;
            }
        }
        made = target;
        const size_t links_before = left.links;
        const size_t stuck_before = left.stuck;
        const size_t kept_before  = left.kept;
        const size_t unread_before = left.unread;
        for (const auto& e : inside) {
            if (!gate(j)) {
                error = L"Cancelled";
                return false;
            }
            Leaf sub;
            sub.src      = join(l.src, e.first);
            sub.dest_dir = target;
            sub.dir      = (e.second.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
            sub.size     = e.second.size;
            if (sub.dir && (e.second.attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
                ++left.links;   // (see above; known from the listing, not asked again)
                continue;
            }
            std::wstring m;
            // Each moved as it goes across (not the whole tree deleted after:
            // what came in meanwhile was never copied).
            if (!put_leaf(j, sub, move, c, m, error, left)) {
                // One gone since the folder was read: counted, and the rest of
                // the folder still goes (it stopped the folder, and the end
                // said "the rest was done").
                if (!j.cancel && gone_error(error)) {
                    error.clear();
                    ++left.missing;
                    continue;
                }
                return false;
            }
        }
        // (A folder that kept a link left out stays, said once: as a link. One
        // that kept a file it could not take away stays too, said once as
        // that file -- not also as "something came into it". And one whose
        // subfolder was kept stays too, said once as that subfolder: every
        // folder above it was counted as kept as well, "3 folders" for one
        // photo that came into DCIM\Camera.)
        // (...and one that holds a folder that could not be read stays too, said as that folder.)
        if (move && left.links == links_before && left.stuck == stuck_before && left.kept == kept_before &&
            left.unread == unread_before) {
            if (!from_dev)
                hold_folders(j);
            remove_moved_folder(l.src, from_dev, left);
        }
        return true;
    }
    bool ok;
    if (from_dev) {
        // Into a name of its own beside the file it replaces (hidden while it
        // comes: mtp::download makes it so), then over it: a copy that fails
        // leaves the old file as it was.
        const std::wstring target = join(l.dest_dir, name);
        const std::wstring part   = join(l.dest_dir, part_name(name));
        // (Its folder is under one transfer_any() listed in pending.json before
        // the first file: a kill from here on leaves no part file for good.)
        // This Filo's own until it is renamed or deleted: the start-up cleaner skips it.
        const LivePart live(part);
        ok = mtp::download(l.src, part, c, error);
        if (ok) {
            // A read-only, hidden or system file there would refuse the
            // replace: its flags off for it, and back on if it fails (the old
            // file stays as it was -- it lost them).
            // (Each through the item's own handle, fastops::set_item_attrs: a
            // link is the link. By path, SetFileAttributesW went to a link's
            // TARGET -- a symbolic link in the way had what it points to lose
            // its read-only flag and its pin for good, and a failed replace
            // then wrote the link's flags onto that target.)
            const DWORD was = ::GetFileAttributesW(long_path(target).c_str());
            const DWORD kept_flags = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
                                     FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED | FILE_ATTRIBUTE_TEMPORARY |
                                     FILE_ATTRIBUTE_OFFLINE | 0x00080000 /* PINNED */ | 0x00100000 /* UNPINNED */;
            if (was != INVALID_FILE_ATTRIBUTES && !(was & FILE_ATTRIBUTE_DIRECTORY))
                fastops::set_item_attrs(target, FILE_ATTRIBUTE_NORMAL);
            ok = ::MoveFileExW(long_path(part).c_str(), long_path(target).c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
            if (!ok) {
                error = error_text(HRESULT_FROM_WIN32(::GetLastError()));
                ::DeleteFileW(long_path(part).c_str());
                if (was != INVALID_FILE_ATTRIBUTES && !(was & FILE_ATTRIBUTE_DIRECTORY) && (was & kept_flags))
                    fastops::set_item_attrs(target, was & kept_flags);
            } else {
                // No longer hidden -- that flag (the part file's) alone: given
                // ARCHIVE alone, the new file lost what else it had there (the
                // pin a OneDrive folder kept on this device gives a new file,
                // a folder's not-indexed flag).
                const DWORD now = ::GetFileAttributesW(long_path(target).c_str());
                if (now != INVALID_FILE_ATTRIBUTES && (now & FILE_ATTRIBUTE_HIDDEN))
                    fastops::set_item_attrs(target, now & kept_flags & ~(DWORD)FILE_ATTRIBUTE_HIDDEN);   // (none: NORMAL)
            }
        }
        if (ok)
            made = target;
    } else {
        ok = mtp::upload(l.src, l.dest_dir, name, c, made, error);
        // The disk's file gone since it was picked: counted as a device's
        // would be (it stopped the whole job).
        if (!ok && !j.cancel && ::GetFileAttributesW(long_path(l.src).c_str()) == INVALID_FILE_ATTRIBUTES) {
            const DWORD e = ::GetLastError();
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)
                error = kGoneFromDisk;
        }
    }
    if (ok && move) {
        bool gone;
        if (from_dev) {
            std::wstring e2;
            gone = mtp::remove(l.src, e2) || e2 == L"Not found on the device";
        } else
            gone = delete_disk_file(l.src) || ::GetLastError() == ERROR_FILE_NOT_FOUND ||
                   ::GetLastError() == ERROR_PATH_NOT_FOUND;
        if (!gone)
            ++left.stuck;   // across, and still where it was: said at the end
    }
    return ok;
}

// Copy or move with a device on either side (or both).
bool transfer_any(const std::shared_ptr<Job>& jp, Kind kind, std::vector<Leaf> leaves, std::vector<journal::Pair>& pairs)
{
    Job&       j    = *jp;
    const bool move = kind == Kind::Move;
    j.phase         = 1;
    set_item(j, L"");
    std::vector<Leaf>         scanned;
    std::vector<Clash>        clashes;
    std::vector<std::wstring>        merged;
    std::unordered_set<std::wstring> taken;
    AnyDirs                   dirs;
    Claims                    claims;
    const size_t              gone_before = j.gone.size();
    const size_t              unread_before = j.unread;
    for (const Leaf& l : leaves)
        scan_any(j, l.src, nullptr, l.dest_dir, l.name, move, scanned, clashes, merged, taken, dirs, claims);
    const size_t vanished = j.gone.size() - gone_before;   // gone before the job began
    const size_t shut     = j.unread - unread_before;      // merged folders that could not be listed
    if (j.cancel) {
        j.cancelled = true;
        return false;
    }
    if (!clashes.empty()) {
        std::vector<int> answers;
        if (!ask(jp, clashes, answers)) {
            j.cancelled = true;
            return false;
        }
        apply_answers(clashes, answers, scanned, [&](const Leaf& l, const std::wstring& name) {
            return free_name_any(l.dest_dir, name, &taken, l.dir, dirs);
        });
    }
    j.phase = 1;
    if (j.cancel) {
        j.cancelled = true;
        return false;
    }
    // The bytes to go: only what crosses (a move within one storage is the
    // device's own). Files, and folders whose size is kept, count at once; a
    // folder that has to be walked is walked beside the copy, which starts at
    // once -- it walked them all first: a disk folder of a hard disk or a
    // share going to a phone was minutes of "Looking" before a byte went.
    // Each leaf's bytes are kept too, for what the device does by itself
    // (no bytes said on the way: counted once it is done).
    struct Counted
    {
        std::atomic<bool>                        stop{ false };
        std::unique_ptr<std::atomic<uint64_t>[]> bytes;   // a walked folder's, by its leaf
    };
    auto counted = std::make_shared<Counted>();
    counted->bytes.reset(new std::atomic<uint64_t>[scanned.size() ? scanned.size() : 1]());
    struct StopCounted
    {
        std::shared_ptr<Counted> c;
        ~StopCounted() { c->stop = true; }
    } stop_counted{ counted };
    uint64_t                                    total = 0;
    bool                                        any   = false;
    std::vector<uint64_t>                       leaf_bytes(scanned.size(), 0);
    std::vector<std::pair<size_t, std::wstring>> to_walk;
    for (size_t i = 0; i < scanned.size(); ++i) {
        const Leaf& l = scanned[i];
        if (l.skip)
            continue;
        any = true;
        if (!l.dir) {
            leaf_bytes[i] = l.size;
            total += l.size;
            continue;
        }
        if (move && mtp::same_storage(l.src, l.dest_dir))
            continue;   // (nothing goes through the PC)
        uint64_t kept = 0;
        if (on_device(l.src) ? mtp::kept_size(l.src, kept) : kept_size(l.src, kept)) {
            leaf_bytes[i] = kept;
            total += kept;
        } else
            to_walk.push_back({ i, l.src });
    }
    if (!any) {
        if (!vanished && !shut)
            return true;   // everything skipped
        // Nothing left to do: all of it gone, or in folders that could not be read.
        j.error = vanished ? gone_text(vanished) : unread_text(shut);
        if (vanished && shut)
            j.error += L"; " + unread_text(shut);
        return false;
    }
    j.done_bytes  = 0;
    j.work_done   = 0;
    j.counting    = !to_walk.empty();
    j.total_bytes = to_walk.empty() ? total : 0;
    j.work_total  = to_walk.empty() ? total : 0;
    j.phase       = 3;
    if (!to_walk.empty())
        std::thread([jp, counted, to_walk, total] {
            uint64_t t = total;
            for (const auto& w : to_walk) {
                if (counted->stop || jp->cancel)
                    return;
                const uint64_t b = any_tree_bytes(w.second, counted->stop);
                if (counted->stop || jp->cancel)
                    return;
                counted->bytes[w.first] = b;
                t += b;
            }
            jp->total_bytes = t;
            jp->work_total  = std::max<uint64_t>(t, jp->done_bytes.load());
            jp->work_done   = jp->done_bytes.load();
            jp->counting    = false;
        }).detach();

    mtp::Control c       = control_for(j);
    bool         ok      = true;
    size_t       missing = 0;
    Left         left;
    // (A device-to-device folder copy the engine walks itself: its unreadable folders, counted here too.)
    c.unread = [&left](const std::wstring& folder) { left.note_unread(folder); };
    // Where a device's files come to a disk, listed in pending.json in one
    // write before the first part file (Pending.parts), let go at the end.
    const std::vector<PartRoot> part_dirs = part_roots(scanned);
    pending_parts(part_dirs, true);
    for (size_t i = 0; i < scanned.size(); ++i) {
        const Leaf& l = scanned[i];
        if (l.skip)
            continue;
        if (!gate(j)) {
            j.cancelled = true;
            ok          = false;
            break;
        }
        std::wstring   made, error;
        const uint64_t before = j.done_bytes;
        if (put_leaf(j, l, move, c, made, error, left)) {
            // Done by the device itself (its own move, within one storage or
            // between two): no bytes were said on the way. A move between two
            // storages stood at 0 % to its end while its bytes were in the total.
            if (on_device(l.src) && on_device(l.dest_dir) && j.done_bytes == before && c.progress) {
                const uint64_t b = l.dir ? std::max<uint64_t>(leaf_bytes[i], counted->bytes[i].load()) : leaf_bytes[i];
                if (b)
                    c.progress(b);
            }
            if (made.empty())
                continue;   // a linked folder left out: nothing made, nothing to undo
            journal::Pair p;
            p.from = l.src;
            p.to   = made;
            pairs.push_back(std::move(p));
            continue;
        }
        if (j.cancel) {
            j.cancelled = true;
            ok          = false;
            break;
        }
        // One that is no longer there is counted; anything else stops the job.
        if (gone_error(error)) {
            ++missing;
            continue;
        }
        j.error = error.empty() ? std::wstring(L"It did not work") : error;
        ok      = false;
        break;
    }
    // A merged folder that was moved is empty now -- unless something was
    // skipped, or came in meanwhile: then it stays (asked of the device
    // itself, not of what the engine keeps).
    if (ok && move)
        for (auto it = merged.rbegin(); it != merged.rend(); ++it) {
            if (on_device(*it)) {
                std::wstring e2;
                if (device_folder_empty(*it))
                    mtp::remove(*it, e2);
            } else
                remove_disk_dir(*it);   // (a read-only one too; one that is not empty stays as it was)
        }
    missing += left.missing + vanished;
    pending_parts(part_dirs, false);   // every part file is renamed or deleted by now
    // What it could not do whole, said (the job's card stays for it).
    std::wstring said;
    auto also = [&](const std::wstring& s) { said += (said.empty() ? L"" : L"; ") + s; };
    if (missing)
        also(gone_text(missing));
    // Folders that could not be listed: merged ones (the scan's) and those met on the way.
    if (shut + left.unread)
        also(unread_text(shut + left.unread) +
             (left.first_unread.empty() ? std::wstring() : L" (the first: " + left.first_unread + L")"));
    if (left.stuck)
        also(left.stuck == 1 ? std::wstring(L"1 item was copied but could not be taken away from where it was")
                             : std::to_wstring(left.stuck) + L" items were copied but could not be taken away from where they were");
    if (left.kept)
        also(left.kept == 1 ? std::wstring(L"1 folder was kept where it was: something came into it while it was moved")
                            : std::to_wstring(left.kept) + L" folders were kept where they were: something came into them while they were moved");
    if (left.links)
        also(left.links == 1 ? std::wstring(L"1 linked folder (junction or symbolic link) was left out")
                             : std::to_wstring(left.links) + L" linked folders (junctions or symbolic links) were left out");
    if (ok && !said.empty()) {
        ok      = false;
        j.error = said + L"; the rest was done";
    }
    return ok;
}

// What is on a device deleted (it has no Recycle Bin): one item at a time,
// a folder from the bottom up -- its files, then it, its subfolders before it
// -- so cancel acts between two items (not after a whole DCIM in one call),
// the progress counts every item, and a device that will not delete a folder
// with things in it (a partial deletion) deletes it all the same. False when
// something could not be.
bool delete_on_device(Job& j, const std::vector<std::wstring>& paths)
{
    j.phase = 1;   // what is in them, first
    set_item(j, L"");
    struct Folder
    {
        std::wstring              path;
        std::vector<std::wstring> files;
    };
    std::vector<std::wstring>          files;     // chosen files, deleted first
    std::vector<std::vector<Folder>>   folders;   // per chosen folder: its folders breadth first (itself first)
    std::vector<std::wstring>          whole;     // folders that could not be walked: one call each
    size_t                             count = 0;
    for (const std::wstring& p : paths) {
        if (j.cancel) {
            j.cancelled = true;
            return false;
        }
        mtp::Info i;
        if (!mtp::stat(p, i))
            continue;   // gone already
        if (!i.dir) {
            files.push_back(p);
            ++count;
            continue;
        }
        std::vector<Folder> tree;
        const bool walked = mtp::walk(p, j.cancel, [&](const std::wstring& rel, const Listing& l) {
            Folder f;
            f.path = rel.empty() ? p : join(p, rel);
            for (const Entry& e : l.entries)
                if (!Listing::is_dir(e))
                    f.files.push_back(join(f.path, std::wstring(l.name(e), e.len)));
            count += f.files.size() + 1;
            tree.push_back(std::move(f));
        });
        if (j.cancel) {
            j.cancelled = true;
            return false;
        }
        if (!walked || tree.empty() || !same(tree[0].path, p)) {
            whole.push_back(p);
            ++count;
            continue;
        }
        folders.push_back(std::move(tree));
    }
    j.phase      = 3;
    j.work_total = count;
    j.work_done  = 0;
    auto one = [&](const std::wstring& p) {
        if (!gate(j)) {
            j.cancelled = true;
            return false;
        }
        set_item(j, mtp::leaf(p));
        std::wstring error;
        if (!mtp::remove(p, error) && error != L"Not found on the device") {
            j.error = error;
            return false;
        }
        ++j.work_done;
        return true;
    };
    for (const std::wstring& f : files)
        if (!one(f))
            return false;
    for (const auto& tree : folders)
        for (auto it = tree.rbegin(); it != tree.rend(); ++it) {   // the deepest first
            for (const std::wstring& f : it->files)
                if (!one(f))
                    return false;
            if (!one(it->path))
                return false;
        }
    for (const std::wstring& p : whole)
        if (!one(p))
            return false;
    return true;
}

void finish(const std::shared_ptr<Job>& jp);

// ---- dates and attributes (Props) -----------------------------------------------------

// What SetFileAttributesW takes; the rest (compressed, encrypted, pinned...)
// is changed each its own way.
const uint32_t kBasicAttrs = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE |
                             FILE_ATTRIBUTE_NOT_CONTENT_INDEXED;
const uint32_t kPinned   = 0x00080000;   // FILE_ATTRIBUTE_PINNED
const uint32_t kUnpinned = 0x00100000;   // FILE_ATTRIBUTE_UNPINNED
// What SetFileAttributesW also sets, and so clears when it is left out: kept as
// the item has them whenever the basic ones are written. (Hidden ticked on a
// OneDrive file took its "Always keep on this device" off, and a pin set in
// the same Apply was cleared again by the attributes written after it.)
const uint32_t kKeptAttrs = kPinned | kUnpinned | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_TEMPORARY;

uint64_t u64(const FILETIME& f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; }
FILETIME ft(uint64_t v)
{
    FILETIME f;
    f.dwLowDateTime  = (DWORD)v;
    f.dwHighDateTime = (DWORD)(v >> 32);
    return f;
}

journal::Meta read_meta(const std::wstring& path)
{
    journal::Meta             m;
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!attrs(path, a))
        return m;
    m.has      = true;
    m.created  = u64(a.ftCreationTime);
    m.modified = u64(a.ftLastWriteTime);
    m.accessed = u64(a.ftLastAccessTime);
    m.attrs    = a.dwFileAttributes;
    return m;
}

// CfSetPinState (cldapi.dll, Windows 10 1709 and later), looked up once.
using PinFn = HRESULT(WINAPI*)(HANDLE, int, int, LPOVERLAPPED);
PinFn pin_fn()
{
    static PinFn fn = [] {
        HMODULE m = ::LoadLibraryExW(L"cldapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return m ? (PinFn)(void*)::GetProcAddress(m, "CfSetPinState") : (PinFn) nullptr;
    }();
    return fn;
}

// `path` is a link -- a symbolic link or a junction, a name standing for
// another item -- not merely a reparse point: a OneDrive placeholder is one
// too, and it is the file itself.
bool is_name_link(const std::wstring& path)
{
    const HANDLE h = ::CreateFileW(long_path(path).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    FILE_ATTRIBUTE_TAG_INFO t{};
    const bool link = ::GetFileInformationByHandleEx(h, FileAttributeTagInfo, &t, sizeof t) &&
                      (t.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(t.ReparseTag);
    ::CloseHandle(h);
    return link;
}

// One item to `want`: the dates given, the basic attributes, compression,
// encryption and the cloud pin. `set_*` say which dates; `exact`: every one,
// and attributes exactly as `want.attrs` (an undo). False with `why` on a failure.
bool apply_meta(const std::wstring& path, const journal::Meta& want, bool set_c, bool set_m, bool set_a,
                uint32_t on, uint32_t off, int compress, int encrypt, int pin, std::wstring& why)
{
    const std::wstring lp  = long_path(path);
    DWORD              cur = ::GetFileAttributesW(lp.c_str());
    if (cur == INVALID_FILE_ATTRIBUTES) {
        why = error_text(HRESULT_FROM_WIN32(::GetLastError()));
        return false;
    }
    const bool ro  = (cur & FILE_ATTRIBUTE_READONLY) != 0;
    bool       ok  = true;

    // Encryption and compression need the item writable for a moment.
    const bool enc_now  = (cur & FILE_ATTRIBUTE_ENCRYPTED) != 0;
    const bool comp_now = (cur & FILE_ATTRIBUTE_COMPRESSED) != 0;
    const bool do_enc   = encrypt >= 0 && (encrypt == 1) != enc_now;
    const bool do_comp  = compress >= 0 && (compress == 1) != comp_now && !(encrypt == 1);
    // A link is the link here, as for every other attribute: the editor shows
    // its own, and the undo reads its own. Compression went through a handle
    // on what it points to, and encryption by its path: the TARGET was
    // compressed or encrypted, the link read as unchanged, and an undo left
    // the target so. Compression now goes through the link's own handle;
    // encryption, which Windows does only by path, is refused for a link.
    const bool link = (cur & FILE_ATTRIBUTE_REPARSE_POINT) && (do_enc || do_comp) && is_name_link(path);
    if ((do_enc || do_comp) && ro) {
        // (Nothing left but read-only: "normal", since 0 would change nothing.)
        // (Through the item's own handle, as every attribute written here: a
        // link is the link -- read by GetFileAttributesW as itself, it was
        // written by path, the way that reached a link's target in fastops.)
        const DWORD writable = cur & ~FILE_ATTRIBUTE_READONLY & (kBasicAttrs | kKeptAttrs);
        fastops::set_item_attrs(path, writable);
    }
    if (do_enc && link) {
        why = encrypt == 1 ? L"Not encrypted: it is a link, and encrypting it would encrypt what it points to"
                           : L"Not decrypted: it is a link, and decrypting it would decrypt what it points to";
        ok  = false;
    } else if (do_enc) {
        if (!(encrypt == 1 ? ::EncryptFileW(lp.c_str()) : ::DecryptFileW(lp.c_str(), 0))) {
            why = (encrypt == 1 ? L"Could not encrypt: " : L"Could not decrypt: ") +
                  error_text(HRESULT_FROM_WIN32(::GetLastError()));
            ok  = false;
        }
    }
    if (do_comp) {
        const HANDLE h = ::CreateFileW(lp.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | (link ? FILE_FLAG_OPEN_REPARSE_POINT : 0u),
                                       nullptr);
        USHORT format = compress == 1 ? COMPRESSION_FORMAT_DEFAULT : COMPRESSION_FORMAT_NONE;
        DWORD  got    = 0;
        if (h == INVALID_HANDLE_VALUE ||
            !::DeviceIoControl(h, FSCTL_SET_COMPRESSION, &format, sizeof format, nullptr, 0, &got, nullptr)) {
            why = (compress == 1 ? L"Could not compress: " : L"Could not uncompress: ") +
                  error_text(HRESULT_FROM_WIN32(::GetLastError()));
            ok  = false;
        }
        if (h != INVALID_HANDLE_VALUE)
            ::CloseHandle(h);
    }

    // The dates and the cloud pin, through one handle that only writes attributes.
    if (set_c || set_m || set_a || pin >= 0) {
        const HANDLE h = ::CreateFileW(lp.c_str(), FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                       FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            why = error_text(HRESULT_FROM_WIN32(::GetLastError()));
            ok  = false;
        } else {
            if (set_c || set_m || set_a) {
                const FILETIME c = ft(want.created), m = ft(want.modified), a = ft(want.accessed);
                if (!::SetFileTime(h, set_c ? &c : nullptr, set_a ? &a : nullptr, set_m ? &m : nullptr)) {
                    why = L"Could not set the dates: " + error_text(HRESULT_FROM_WIN32(::GetLastError()));
                    ok  = false;
                }
            }
            if (pin >= 0) {
                // 0 unspecified, 1 pinned, 2 unpinned: CF_PIN_STATE's numbers.
                // Each item by itself, a folder too (no CF_SET_PIN_FLAG_RECURSE):
                // what is inside is set only with "Also apply to everything
                // inside", item by item (expand()), each journaled with its own
                // state. Recursive, a folder's pin changed all it held unasked,
                // undo gave them all the folder's old state, and with the box
                // every subfolder did its whole tree again.
                const PinFn f = pin_fn();
                if (!f || FAILED(f(h, pin, 0, nullptr))) {
                    why = L"Could not change whether it is kept on this device";
                    ok  = false;
                }
            }
            ::CloseHandle(h);
        }
    }

    // The basic attributes last (read-only goes back on only now).
    cur = ::GetFileAttributesW(lp.c_str());
    if (cur != INVALID_FILE_ATTRIBUTES) {
        uint32_t basic = (cur & kBasicAttrs);
        if (ro)
            basic |= FILE_ATTRIBUTE_READONLY;   // as it was, unless told otherwise below
        basic = (basic & ~off) | on;
        const uint32_t all = basic | (cur & kKeptAttrs);   // (read just above: a pin set here is in it)
        if (basic != (cur & kBasicAttrs) && !fastops::set_item_attrs(path, all)) {
            why = L"Could not set the attributes: " + error_text(HRESULT_FROM_WIN32(::GetLastError()));
            ok  = false;
        }
    }
    return ok;
}

// The items, and with `deep` everything inside the folders among them (links
// to folders not followed), parents before what is in them.
// `unread`: the folders among them that could not be listed (what is inside
// those is not in `out`: the job says so -- it passed over them and said Done).
// What is inside is taken from each folder's listing, attributes and all
// (each item was asked of the disk by itself: a trip an item, a share's tree
// of 100,000 a long wait), walked with a stack of its own: each folder's
// items, then what is in its folders -- still every folder before what is in
// it, the order the job needs (the recursion took an item's insides right
// after it).
void expand(const std::wstring& path, bool deep, std::vector<std::wstring>& out, const std::atomic<bool>& cancel,
            size_t& unread)
{
    out.push_back(path);
    if (!deep || cancel)
        return;
    const DWORD a = ::GetFileAttributesW(long_path(path).c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT))
        return;
    std::vector<std::wstring>                  todo{ path };   // folders to list, the next one last
    std::vector<std::pair<std::wstring, Seen>> inside;
    std::vector<std::wstring>                  subs;
    while (!todo.empty() && !cancel) {
        const std::wstring dir = std::move(todo.back());
        todo.pop_back();
        inside.clear();
        if (!list_dir(dir, inside)) {
            ++unread;
            continue;
        }
        // A folder's items, then what is in its folders (each before what is
        // in it, as the job needs: parents first), in the listing's order.
        subs.clear();
        for (auto& e : inside) {
            std::wstring p = join(dir, e.first);
            const DWORD  ea = e.second.attrs;
            if ((ea & FILE_ATTRIBUTE_DIRECTORY) && !(ea & FILE_ATTRIBUTE_REPARSE_POINT))
                subs.push_back(p);
            out.push_back(std::move(p));
        }
        todo.insert(todo.end(), std::make_move_iterator(subs.rbegin()), std::make_move_iterator(subs.rend()));
    }
}

bool run_props(Job& j, std::vector<journal::Pair>& pairs)
{
    const Request& r = j.req;
    j.phase          = 1;
    std::vector<std::wstring>  paths;
    std::vector<journal::Meta> exact;
    if (!r.metas.empty()) {
        for (size_t i = 0; i < r.items.size() && i < r.metas.size(); ++i) {
            paths.push_back(r.items[i].src);
            exact.push_back(r.metas[i]);
        }
    } else
        for (const Item& it : r.items)
            expand(it.src, r.props.recursive, paths, j.cancel, j.unread);
    j.phase      = 3;
    j.work_total = paths.size();
    int failed   = 0;
    for (size_t i = 0; i < paths.size(); ++i) {
        if (!gate(j)) {
            j.cancelled = true;
            break;
        }
        set_item(j, shown_leaf(paths[i]));
        j.work_done = i;
        journal::Pair p;
        p.from   = paths[i];
        p.to     = paths[i];
        p.before = read_meta(paths[i]);
        if (!p.before.has) {
            j.gone.push_back(paths[i]);
            ++failed;
            if (j.error.empty())
                j.error = shown_leaf(paths[i]) + L": it is no longer there";
            continue;
        }
        std::wstring why;
        bool         ok;
        if (!exact.empty()) {
            const journal::Meta& m = exact[i];
            const uint32_t       b = m.attrs & kBasicAttrs;
            const int pin = (m.attrs & kPinned) ? 1 : (m.attrs & kUnpinned) ? 2 : ((p.before.attrs & (kPinned | kUnpinned)) ? 0 : -1);
            ok = apply_meta(paths[i], m, true, true, true, b, kBasicAttrs & ~b, (m.attrs & FILE_ATTRIBUTE_COMPRESSED) ? 1 : 0,
                            (m.attrs & FILE_ATTRIBUTE_ENCRYPTED) ? 1 : 0, pin, why);
        } else {
            const PropsChange& c = r.props;
            journal::Meta      want;
            // Copied from the item's own other date (as it was before this change).
            auto own = [&](int from, uint64_t given) {
                return from == 0 ? p.before.created : from == 1 ? p.before.modified : from == 2 ? p.before.accessed : given;
            };
            want.created  = own(c.created_from, c.created);
            want.modified = own(c.modified_from, c.modified);
            want.accessed = own(c.accessed_from, c.accessed);
            ok = apply_meta(paths[i], want, c.set_created, c.set_modified, c.set_accessed, c.attrs_on, c.attrs_off,
                            c.compress, c.encrypt, c.pin, why);
        }
        p.after = read_meta(paths[i]);
        if (ok)
            j.undid.push_back(paths[i]);
        pairs.push_back(std::move(p));
        if (!ok) {
            ++failed;
            if (j.error.empty())
                j.error = shown_leaf(paths[i]) + L": " + why;
        }
    }
    j.work_done = paths.size();
    if (failed > 1)
        j.error += L" (and " + std::to_wstring(failed - 1) + L" more)";
    // Folders whose inside could not be listed ("Also apply to everything inside").
    if (j.unread > 0 && !j.cancelled)
        j.error = j.error.empty() ? unread_text(j.unread) + L": what is inside was not changed; the rest was done"
                                  : j.error + L"; " + unread_text(j.unread) + L": what is inside was not changed";
    return failed == 0 && j.unread == 0 && !j.cancelled;
}

zip::Control control_of(Job& j)
{
    zip::Control c;
    c.keep_going = [&j] { return gate(j); };
    c.progress   = [&j](const std::wstring& item, uint64_t done, uint64_t total) {
        // The larger kept: an extract's workers say theirs in either order
        // (zip.h), and a count stepping back was a back speed sample under the
        // front one -- an enormous speed for a tick (row_of subtracts unsigned).
        uint64_t was = j.done_bytes.load();
        while (done > was && !j.done_bytes.compare_exchange_weak(was, done)) {
        }
        done          = j.done_bytes.load();
        j.total_bytes = total;
        if (total) {
            j.work_total = 1000000;
            j.work_done  = (uint64_t)((double)done / (double)total * 1000000.0);
        }
        std::lock_guard<std::mutex> g(j.m);
        if (j.item != item)
            j.item = item;
    };
    return c;
}

void run(std::shared_ptr<Job> jp)
{
    Job&          j  = *jp;
    const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const Request& r = j.req;
    std::vector<journal::Pair> pairs;
    bool ok = false;
    bool step_staged = r.staged;   // (an extract into a folder already there goes staged: below)
    // What is moved or deleted: Filo's own watches under it (a window showing
    // a subfolder) let it go meanwhile -- Windows refuses to move a folder
    // while anything under it is open ("the folder or a file in it is open in
    // another program"). A move's folders are followed to where
    // they went (below).
    // (Not from here: from the first folder renamed or removed, hold_folders().)
    watch::Hold& hold = j.hold;
    if (r.kind == Kind::Move || r.kind == Kind::Recycle || r.kind == Kind::Delete)
        for (const Item& it : r.items)
            if (!it.src.empty() && !on_device(it.src))
                j.hold_srcs.push_back(it.src);

    switch (r.kind) {
    case Kind::Copy:
    case Kind::Move: {
        // A copy cut off when a Filo was killed, carried on (Interrupted row's
        // Resume): its plan and answers are its journal's.
        if (!r.resume.empty()) {
            std::unique_ptr<fastops::Transfer> t = fastops::Transfer::resume(r.resume, fast_control(j));
            if (!t)
                j.error = L"What the cut-off copy had done could not be read";
            else
                ok = run_fast(j, r.kind, *t,
                              FOF_ALLOWUNDO | FOFX_ADDUNDORECORD | FOF_NOCONFIRMMKDIR | FOFX_PRESERVEFILEEXTENSIONS | FOF_SILENT |
                                  FOF_NOCONFIRMATION,
                              pairs);
            j.step.what = r.kind == Kind::Copy ? journal::What::Copy : journal::What::Move;
            break;
        }
        std::vector<Leaf> leaves;
        bool              device = false;
        for (const Item& it : r.items) {
            Leaf l;
            l.src      = it.src;
            l.dest_dir = it.dest_dir;
            l.name     = it.name;
            device     = device || on_device(it.src) || on_device(it.dest_dir);
            leaves.push_back(std::move(l));
        }
        // A phone or camera on either side: Filo's own engine.
        ok = device ? transfer_any(jp, r.kind, std::move(leaves), pairs) : transfer(jp, r.kind, std::move(leaves), pairs);
        j.step.what = r.kind == Kind::Copy ? journal::What::Copy : journal::What::Move;
        break;
    }
    case Kind::Recycle:
    case Kind::Delete:
    case Kind::Restore: {
        // What is on a device is deleted by the engine (no Recycle Bin there);
        // the rest as always.
        std::vector<std::wstring> on_dev;
        std::vector<Leaf>         leaves;
        for (const Item& it : r.items) {
            if (r.kind != Kind::Restore && on_device(it.src)) {
                on_dev.push_back(it.src);
                continue;
            }
            Leaf l;
            l.src      = r.kind == Kind::Restore ? std::wstring() : it.src;
            l.dest_dir = it.dest_dir;
            l.name     = it.name;
            l.pidl     = it.pidl;
            leaves.push_back(std::move(l));
        }
        if (!on_dev.empty()) {
            ok = delete_on_device(j, on_dev);
            j.step.what = journal::What::Recycle;
            if (!ok || leaves.empty())
                break;
        }
        // Deleted for good by Filo's own engine (src/fastops.h): the files on
        // several threads, then the folders. What it leaves -- not a plain
        // path, gone, or refused (in use, no access) -- goes to Windows' engine
        // below, which says what is wrong and can ask for elevation.
        // Items gone before it began are said as perform() says its own ("1 item
        // was no longer there; the rest was done"): handed to it alone, they
        // made it say "Nothing could be found to work on", the job Failed.
        size_t lost = 0;
        const size_t gone_before = j.gone.size();
        if (r.kind == Kind::Delete && j.fast_delete && !leaves.empty()) {
            std::vector<std::wstring> paths, left;
            std::vector<Leaf>         rest;
            for (Leaf& l : leaves) {
                if (fastops::plain_path(l.src))
                    paths.push_back(l.src);
                else
                    rest.push_back(std::move(l));
            }
            if (!paths.empty()) {
                j.phase = 1;   // ("Looking at what is there" while it lists; its count sets 3)
                fastops::delete_permanent(paths, fast_control(j), left);
                j.step.what = journal::What::Recycle;
                if (j.cancel) {
                    j.cancelled = true;
                    ok          = false;
                    break;
                }
                std::unordered_set<std::wstring> stays;
                for (const std::wstring& p : left)
                    stays.insert(upper(p));
                for (const std::wstring& p : paths)
                    if (!stays.count(upper(p)))
                        j.undid.push_back(p);   // (as the engine's sink says of its own)
                    else if (::GetFileAttributesW(long_path(p).c_str()) == INVALID_FILE_ATTRIBUTES) {
                        j.gone.push_back(p);    // (as perform() keeps its own missing ones)
                        ++lost;
                    } else {
                        Leaf l;
                        l.src = p;
                        rest.push_back(std::move(l));
                    }
                j.total_bytes = 0;
                j.work_total = j.work_done = 0;
                leaves = std::move(rest);
                if (leaves.empty()) {
                    ok = lost == 0;
                    if (lost)
                        j.error = gone_text(lost) + (lost < paths.size() ? L"; the rest was done" : L"");
                    break;
                }
            } else
                leaves = std::move(rest);
        }
        DWORD flags = r.kind == Kind::Restore ? (FOF_NOCONFIRMMKDIR | FOF_ALLOWUNDO)
                    : r.kind == Kind::Recycle ? (FOF_NOCONFIRMATION | FOF_ALLOWUNDO | FOFX_ADDUNDORECORD | FOFX_RECYCLEONDELETE | FOF_WANTNUKEWARNING)
                                              : (DWORD)FOF_NOCONFIRMATION;
        if (j.own_progress)
            flags |= FOF_SILENT;
        j.phase = 3;
        ok = perform(j, r.kind, leaves, flags, pairs);
        j.step.what = journal::What::Recycle;
        // Gone before Filo's engine and at Windows', said together (perform()
        // says only its own, and nothing of those it was not handed).
        if (lost && !j.cancelled) {
            const size_t gone = j.gone.size() - gone_before;
            static const std::wstring tail = L"; the rest was done";
            if (ok || j.error.find(L"no longer there" + tail) != std::wstring::npos)
                j.error = gone_text(gone) + tail;
            else
                j.error = gone_text(lost) + L"; " + j.error;
            ok = false;
        }
        break;
    }
    case Kind::Props:
        ok          = run_props(j, pairs);
        j.step.what = journal::What::Props;
        break;
    case Kind::Compress: {
        j.phase = 3;
        std::vector<std::wstring> sources;
        for (const Item& it : r.items)
            sources.push_back(it.src);
        zip::Control c = control_of(j);
        // Files read and deflated several at once, but by one worker when they
        // or the archive are on a hard disk (more only seek against each other
        // and the writer). (The first item's drive: a selection is one folder's,
        // a search's results mostly one drive's.)
        c.threads = sizes::threads_for(r.zip, 8);
        if (!sources.empty())
            c.threads = std::min(c.threads, sizes::threads_for(sources[0], 8));
        std::wstring error;
        std::vector<std::wstring> skipped;
        ok = zip::compress(sources, r.zip, c, error, &skipped);
        if (!ok) {
            if (j.cancel)
                j.cancelled = true;
            else
                j.error = error;
        } else {
            for (const std::wstring& s : sources) {
                journal::Pair p;
                p.from = s;
                p.to   = r.zip;
                pairs.push_back(std::move(p));
            }
            // Files it could not read were left out: the archive is kept (and
            // undone as any other), and the job says which -- as a failure, so
            // its card stays; all of it goes to the clipboard by the card's button.
            if (!skipped.empty()) {
                ok      = false;
                // (Folders that could not be listed are among them.)
                // (Left out, or -- one that grew while it was read -- in it cut
                // at its listed size: each line says which.)
                j.error = (skipped.size() == 1 ? std::wstring(L"1 item is not in the archive whole:")
                                               : std::to_wstring(skipped.size()) + L" items are not in the archive whole:");
                const size_t most = 500;
                for (size_t i = 0; i < skipped.size() && i < most; ++i)
                    j.error += L"\r\n" + skipped[i];
                if (skipped.size() > most)
                    j.error += L"\r\n(and " + std::to_wstring(skipped.size() - most) + L" more)";
            }
        }
        j.step.what = journal::What::Compress;
        j.made      = { r.zip };
        break;
    }
    case Kind::Extract: {
        j.phase = 3;
        zip::Control c = control_of(j);
        // Entries written several at once, but one at a time when the archive
        // or where it goes is a hard disk (more would only seek).
        c.threads = std::min(sizes::threads_for(r.zip, 4), sizes::threads_for(r.dest, 4));
        std::wstring error;
        std::vector<std::wstring> made;
        // Entries that could not be written: left out, the rest extracted,
        // and said as compress says its unread files (the card stays).
        std::vector<std::wstring> skipped;
        // A folder of its own that is there already (a redo, after the user
        // made a folder of that name again): extracted into it the "here" way
        // -- what clashes is asked, and each item is its own in the undo step.
        // Written into straight, the user's files of the same names were
        // replaced unasked, and the step named the whole folder: the next
        // Ctrl+Z sent it, with everything the user had put in it, to the bin.
        const DWORD dest_attrs = ::GetFileAttributesW(long_path(r.dest).c_str());
        const bool  staged     = r.staged || dest_attrs != INVALID_FILE_ATTRIBUTES;
        if (dest_attrs != INVALID_FILE_ATTRIBUTES && !(dest_attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            // A file of that name where the folder goes: said so (the hidden
            // folder could not be made "in" it, and that was all it said).
            ok    = false;
            error = L"There is a file named \"" + leaf_of(r.dest) + L"\" where the folder would go";
        } else if (!staged) {
            // A folder of its own, undone as one. One that failed or was
            // cancelled leaves nothing -- no half folder, no step to undo.
            ok = zip::extract(r.zip, r.dest, r.strip_top, c, made, error, &skipped);
            made.clear();
            if (ok)
                made = { r.dest };
            else
                remove_tree(r.dest);
        } else {
            // Into a hidden folder beside where it goes, then moved in: what
            // clashes is asked as for any move.
            // A folder no other has: named by this process and this job, and
            // made here -- one that is already there (left by a Filo that was
            // killed, still on its way out; another Filo's of the same number)
            // is passed over, never written into: its old contents went into
            // the destination with the new ones.
            std::wstring stage;
            bool         have = false;
            DWORD        why  = 0;
            for (int n = 0; n < 100 && !have; ++n) {
                stage = join(r.dest, kStagePrefix + std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(j.id) +
                                         (n ? L"-" + std::to_wstring(n) : std::wstring()));
                if (::GetFileAttributesW(long_path(stage).c_str()) != INVALID_FILE_ATTRIBUTES)
                    continue;
                pending(stage, true);   // listed before it exists: a kill from here on is cleaned up at the next start
                have = ::CreateDirectoryW(long_path(stage).c_str(), nullptr) != 0;
                if (!have) {
                    why = ::GetLastError();
                    pending(stage, false);
                    if (why != ERROR_ALREADY_EXISTS)
                        break;   // no folder can be made there: said below
                }
            }
            std::vector<std::wstring> extracted;   // (into the hidden folder; not `staged`, the bool above)
            if (!have) {
                ok    = false;
                error = L"Could not make a folder to extract into: " + error_text(HRESULT_FROM_WIN32(why ? why : ERROR_ALREADY_EXISTS));
            } else {
                // Hidden added to what it has. Given HIDDEN alone, a folder
                // made in a OneDrive folder kept on this device lost the pin it
                // took from there -- and the files extracted into it, moved
                // in from it, came out not kept on this device.
                const DWORD stage_attrs = ::GetFileAttributesW(long_path(stage).c_str());
                fastops::set_item_attrs(stage, (stage_attrs == INVALID_FILE_ATTRIBUTES ? 0u : stage_attrs) | FILE_ATTRIBUTE_HIDDEN);
                ok = zip::extract(r.zip, stage, r.strip_top, c, extracted, error, &skipped);
                // Said by where they would have gone, not by the hidden folder
                // they were extracted into first.
                auto where = [&](std::wstring& s) {
                    if (s.size() > stage.size() && s[stage.size()] == L'\\' &&
                        ::CompareStringOrdinal(s.c_str(), (int)stage.size(), stage.c_str(), (int)stage.size(), TRUE) == CSTR_EQUAL)
                        s = join(r.dest, s.substr(stage.size() + 1));   // ("D:\" keeps one '\')
                };
                for (std::wstring& s : skipped)
                    where(s);
                where(error);
            }
            if (ok) {
                std::vector<Leaf> leaves;
                for (const std::wstring& s : extracted) {
                    Leaf l;
                    l.src      = s;
                    l.dest_dir = r.dest;
                    leaves.push_back(std::move(l));
                }
                j.work_done = j.work_total = 0;
                std::vector<journal::Pair> moved;
                ok = transfer(jp, Kind::Move, std::move(leaves), moved);
                for (const journal::Pair& p : moved)
                    made.push_back(p.to);
            }
            if (have) {
                remove_tree(stage);
                if (::GetFileAttributesW(long_path(stage).c_str()) == INVALID_FILE_ATTRIBUTES)
                    pending(stage, false);   // still there (a file held open): the next start tries again
            }
        }
        if (!ok && !j.cancelled) {
            if (j.cancel)
                j.cancelled = true;
            else if (j.error.empty())
                j.error = error;
        }
        if (ok && !skipped.empty()) {
            ok      = false;
            j.error = skipped.size() == 1 ? std::wstring(L"1 item could not be extracted and was left out:")
                                          : std::to_wstring(skipped.size()) + L" items could not be extracted and were left out:";
            const size_t most = 500;
            for (size_t i = 0; i < skipped.size() && i < most; ++i)
                j.error += L"\r\n" + skipped[i];
            if (skipped.size() > most)
                j.error += L"\r\n(and " + std::to_wstring(skipped.size() - most) + L" more)";
        }
        for (const std::wstring& m : made) {
            journal::Pair p;
            p.from = r.zip;
            p.to   = m;
            pairs.push_back(std::move(p));
        }
        j.made      = made;
        j.step.what = journal::What::Extract;
        step_staged = staged;   // (the step says how it went: a redo goes the same way)
        break;
    }
    }

    // The watches held off go back: under a folder moved, to where it went
    // (the pairs say what moved; one still at its old place stays). Only when
    // a hold was taken: each pair (a merge: one a file) was asked of the disk
    // for nothing otherwise.
    if (r.kind == Kind::Move && hold.active())
        for (const journal::Pair& p : pairs)
            if (!p.from.empty() && !p.to.empty() &&
                ::GetFileAttributesW(long_path(p.from).c_str()) == INVALID_FILE_ATTRIBUTES)
                hold.moved(p.from, p.to);
    hold.release();

    // An undo: what it undid, by the path it acted on -- the item moved back or
    // recycled (its source here), or where a restored one is again (run_props
    // says its own).
    if (r.undo_of && r.kind != Kind::Props)
        for (const journal::Pair& p : pairs)
            j.undid.push_back(r.kind == Kind::Restore ? p.to : p.from);

    // What it did, for the journal: what worked, even when not all of it did.
    if (!pairs.empty() && r.kind != Kind::Delete && r.kind != Kind::Restore) {
        j.step.pairs     = std::move(pairs);
        j.step.zip       = r.zip;
        j.step.dest      = r.dest;
        j.step.strip_top = r.strip_top;
        j.step.staged    = step_staged;
        j.has_step       = true;
        if (r.kind == Kind::Copy || r.kind == Kind::Move)
            for (const journal::Pair& p : j.step.pairs)
                if (same(parent_of(p.to), r.items.empty() ? std::wstring() : r.items[0].dest_dir))
                    j.made.push_back(p.to);
    }
    j.ok = ok;
    if (SUCCEEDED(co))
        ::CoUninitialize();
    j.thread_done = true;
    dil::post([jp] { finish(jp); });
}

// ---- on the frame thread ---------------------------------------------------------------

void schedule();
void tick();

void ensure_tick()
{
    if (!g_tick.active())
        g_tick = dil::every(250, [] { tick(); });
}

bool overlaps(const std::vector<std::wstring>& a, const std::vector<std::wstring>& b)
{
    for (const std::wstring& x : a)
        for (const std::wstring& y : b)
            if (x == y)
                return true;
    return false;
}

void start(const std::shared_ptr<Job>& j)
{
    j->state   = Checking;
    j->started = Clock::now();
    if (!j->own_progress)
        bridge::note(j->req.pane, std::string(), 0);
    std::thread([j] { run(j); }).detach();
}

// Starts what may start: in queue order, a job whose disks no running job
// holds, nor one waiting before it (so the first in line is not overtaken).
void schedule()
{
    std::vector<std::wstring> held;
    for (auto& j : g_jobs)
        if (j->state >= Checking && j->state <= Paused)
            held.insert(held.end(), j->disks.begin(), j->disks.end());
    // A job before it still finding out its disks (submit()): which they are
    // is not known yet, so a queued one after it waits -- it started first
    // when its own disks were found sooner, and the first in line queued
    // behind it.
    bool unknown_before = false;
    for (auto& j : g_jobs) {
        if (j->state == Preparing) {
            unknown_before = true;
            continue;
        }
        if (j->state != Waiting)
            continue;
        if (!j->queued || j->forced || (!unknown_before && !overlaps(j->disks, held))) {
            start(j);
            held.insert(held.end(), j->disks.begin(), j->disks.end());
        } else {
            held.insert(held.end(), j->disks.begin(), j->disks.end());
            if (!j->own_progress)
                bridge::note(j->req.pane, "Queued: " + j->title, 0);
        }
    }
    ensure_tick();
}

std::string blocker_of(const Job& w)
{
    for (auto& j : g_jobs) {
        if (j.get() == &w)
            break;
        if (j->state >= Waiting && j->state <= Paused && overlaps(j->disks, w.disks))
            return j->title;
    }
    return std::string();
}

// A waiting job's row: what it waits for, and whether it can go up or down
// among the waiting. tick() works these out for every row in one pass (each
// row looking through all the others was quadratic, four times a second).
struct WaitInfo
{
    std::string blocker;
    bool        up = false, down = false;
};

ui::JobRow row_of(Job& j, int index, const WaitInfo* wait = nullptr)
{
    ui::JobRow r;
    r.job     = j.id;
    r.title   = j.title;
    r.state   = j.state;
    r.percent = -1;
    {
        std::lock_guard<std::mutex> g(j.m);
        r.item = narrow(j.item);
    }
    switch (j.state) {
    case Preparing: r.detail = "Getting ready"; break;
    case Waiting: {
        WaitInfo own;
        if (!wait) {
            own.blocker = blocker_of(j);
            for (int i = index - 1; i >= 0 && !own.up; --i)
                own.up = g_jobs[(size_t)i]->state == Waiting;
            for (size_t i = (size_t)index + 1; i < g_jobs.size() && !own.down; ++i)
                own.down = g_jobs[i]->state == Waiting;
            wait = &own;
        }
        r.detail  = wait->blocker.empty() ? std::string("Waiting") : "Waiting for: " + wait->blocker;
        r.canUp   = wait->up;
        r.canDown = wait->down;
        break;
    }
    case Checking:
    case Running:
    case Paused: {
        const uint64_t wt = j.work_total, wd = j.work_done, tb = j.total_bytes;
        const double   f  = wt ? std::min(1.0, (double)wd / (double)wt) : 0.0;
        if (j.phase == 1 && !wt) {
            r.detail = "Looking at what is there";
            break;
        }
        r.percent       = wt ? f * 100.0 : -1;
        const uint64_t done = tb ? (j.req.kind == Kind::Compress || j.req.kind == Kind::Extract ? (uint64_t)j.done_bytes
                                                                                               : (uint64_t)(f * (double)tb))
                                 : 0;
        const auto now = Clock::now();
        // Speed only from samples taken back to back while it ran: a pause (or a
        // question, or anything else that stopped the ticks) is not measured
        // over -- the first tick after it showed a speed near nothing.
        if (j.state != Running || tb != j.samples_tb ||
            (!j.samples.empty() && now - j.samples.back().first > std::chrono::seconds(1)))
            j.samples.clear();
        j.samples_tb = tb;
        if (j.state == Running) {
            // A sample below the last (the shell's engine raised its total as it
            // went, so its fraction stepped back): they start over -- the speed
            // is a difference of unsigned counts, and one that wrapped was an
            // absurd speed and "0 s left" for a tick.
            const uint64_t sample = tb ? done : (uint64_t)(f * 1e9);
            if (!j.samples.empty() && sample < j.samples.back().second)
                j.samples.clear();
            j.samples.emplace_back(now, sample);
            while (j.samples.size() > 2 && now - j.samples.front().first > std::chrono::seconds(4))
                j.samples.pop_front();
        }
        std::string d;
        // (Sizes as the list and the conflict window write them.)
        if (tb)
            d = bridge::size_shown((int64_t)done) + " of " + bridge::size_shown((int64_t)tb);
        else if (j.counting && j.done_bytes > 0)   // (the total still being added up beside it)
            d = bridge::size_shown((int64_t)j.done_bytes.load()) + " so far";
        if (j.samples.size() >= 2 && j.state == Running) {
            const double secs = std::chrono::duration<double>(j.samples.back().first - j.samples.front().first).count();
            const double per  = secs > 0.2 ? (double)(j.samples.back().second - j.samples.front().second) / secs : 0;
            if (per > 0) {
                if (tb)
                    d += (d.empty() ? "" : ", ") + bridge::size_shown((int64_t)per) + "/s";
                const double left = ((tb ? (double)tb : 1e9) - (double)j.samples.back().second) / per;
                if (left >= 0 && left < 360000)
                    d += (d.empty() ? "" : ", ") + left_text(left);
            }
        }
        if (j.state == Paused)
            d = "Paused" + (d.empty() ? std::string() : ", " + d);
        r.detail = d;
        break;
    }
    case Asking: r.detail = "A name clashes: asking you"; break;
    case Done: {
        char buf[64];
        snprintf(buf, sizeof buf, "Done in %.1f s", std::chrono::duration<double>(j.ended - j.started).count());
        r.detail  = buf;
        r.percent = 100;
        break;
    }
    case Failed: {
        r.detail = narrow(j.error);
        // The tooltip: its first lines only (a zip's skipped items are up to
        // 500 lines, a tooltip taller than the screen); all of it is copied
        // by the card's button.
        const size_t kTipLines = 15;
        size_t       at = std::string::npos, lines = 0;   // where the kTipLines-th line ends
        for (size_t k = 0; k < r.detail.size(); ++k)
            if (r.detail[k] == '\n' && ++lines == kTipLines) {
                at = k;
                break;
            }
        if (at == std::string::npos)
            r.tip = r.detail;
        else {
            size_t more = 1;   // the lines after the cut (the last has no '\n')
            for (size_t k = at + 1; k < r.detail.size(); ++k)
                more += r.detail[k] == '\n' ? 1 : 0;
            const size_t cut = at > 0 && r.detail[at - 1] == '\r' ? at - 1 : at;
            r.tip = r.detail.substr(0, cut) + "\r\n(and " + std::to_string(more) +
                    (more == 1 ? " more line" : " more lines") + ": the card's copy button takes all of it)";
        }
        break;
    }
    case Cancelled: r.detail = "Cancelled"; break;
    case Interrupted: {
        // Short enough for one line of a narrow card; the whole of it in the
        // tooltip (it was cut at "Resume carries on..." at the default width).
        const size_t done = std::min(j.cut_done, j.cut_files);
        char         buf[96];
        snprintf(buf, sizeof buf, "Cut off: %zu of %zu files done", done, j.cut_files);
        r.detail = buf;
        char tip[320];
        snprintf(tip, sizeof tip,
                 "Cut off when Filo last ended: %zu of %zu files were done.\r\n"
                 "Resume carries on where it stopped, with the same answers.\r\n"
                 "Forget keeps what was copied and removes the file it was half-way through.",
                 done, j.cut_files);
        r.tip = tip;
        break;
    }
    }
    return r;
}

// ---- the taskbar buttons' bars (jobs.h progress_window(), refresh_bars()) ----

const dil::Item* g_jobs_window    = nullptr;   // the progress window, once it said so
bool             g_jobs_window_up = false;     // ...and whether it is shown

// What a window's button was last given: the job it follows, and its state
// and percent then (the bar is put again only when one of them changed).
struct Bar
{
    const dil::Item* window = nullptr;
    int              job     = 0;
    int              state   = -1;
    double           percent = -1;
};
std::vector<Bar> g_bars;

// A Window that is still there. (dil::taskbar_progress takes any other
// pointer, a closed window's too, for the app's own window -- Filo's host,
// which is never shown.)
bool window_alive(const dil::Item* w) { return w && dil::windows::state_of(w); }

// Where a job's bar goes: the progress window's button while it is up; else
// the window that asked, or with that one closed the Filo window used last;
// with no Filo window left, the progress window (shown then: keep_for_jobs()).
const dil::Item* bar_window(const Job& j)
{
    if (g_jobs_window_up && window_alive(g_jobs_window))
        return g_jobs_window;
    if (const dil::Item* w = bridge::window_item(j.req.pane))
        return w;
    if (const dil::Item* w = bridge::front_window_item())
        return w;
    return window_alive(g_jobs_window) ? g_jobs_window : nullptr;
}

// Each button's bar from the jobs as they are now (tick(), and when a window
// or the setting changed). A button follows one job, as the status bar does:
// the first that runs (checks, asks, is paused), else the first getting
// ready or waiting, else the first that failed -- of the jobs whose bar goes
// there. Getting ready, waiting, or no percent yet: indeterminate; paused or
// asking about a name: the paused colour; failed: the error colour, while it
// is listed. A job that ended well or was cancelled has none: its bar ends
// at once.
void show_bars()
{
    namespace tp = dil::taskbar_progress;
    struct Pick
    {
        const dil::Item* window;
        size_t           index;
        int              rank;
    };
    std::vector<Pick> picks;
    if (cfg::b("ops.taskbarProgress"))
        for (size_t i = 0; i < g_jobs.size(); ++i) {
            const Job& j  = *g_jobs[i];
            const int  st = j.state;
            const int  rank = st >= Checking && st <= Paused ? 0 : st <= Waiting ? 1 : st == Failed ? 2 : -1;
            if (rank < 0 || !j.own_progress)   // (Windows' progress window shows its own)
                continue;
            const dil::Item* w = bar_window(j);
            if (!w)
                continue;
            auto at = std::find_if(picks.begin(), picks.end(), [w](const Pick& p) { return p.window == w; });
            if (at == picks.end())
                picks.push_back({ w, i, rank });
            else if (rank < at->rank)   // (the first of a rank stays: queue order)
                *at = { w, i, rank };
        }

    // A button with no job now: its bar ends (one whose window is gone went with it).
    std::vector<Bar> kept;
    for (const Bar& b : g_bars) {
        const bool still = std::any_of(picks.begin(), picks.end(), [&b](const Pick& p) { return p.window == b.window; });
        if (still)
            kept.push_back(b);
        else if (window_alive(b.window))
            tp::end(b.window);
    }
    g_bars.swap(kept);

    for (const Pick& p : picks) {
        const Job&        j   = *g_jobs[p.index];
        const ui::JobRow& row = g_rows.row((int)p.index);
        auto at = std::find_if(g_bars.begin(), g_bars.end(), [&p](const Bar& b) { return b.window == p.window; });
        if (at == g_bars.end()) {
            g_bars.push_back({ p.window });
            at = g_bars.end() - 1;
        }
        Bar& b = *at;
        if (b.job == j.id && b.state == row.state && b.percent == row.percent)
            continue;
        const bool same_job = b.job == j.id;
        if (row.state == Asking || row.state == Paused || row.state == Failed) {
            // The colour over its value: the one it has now; or, where the row
            // says none (asking, failed), the one this job's bar showed last,
            // which tp keeps under the colour; with none ever, a full bar
            // (tp's own, from indeterminate).
            if (row.percent >= 0)
                tp::set(row.percent, p.window);
            else if (!same_job)
                tp::start(p.window);
            if (row.state == Failed)
                tp::error(p.window);
            else
                tp::pause(p.window);
        } else if ((row.state == Checking || row.state == Running) && row.percent >= 0)
            tp::set(row.percent, p.window);
        else
            tp::start(p.window);
        b.job     = j.id;
        b.state   = row.state;
        b.percent = row.percent;
    }
}

// What the window shows, and the status bars' current job. The window is
// wanted only when asked for (show(): the status bar's job clicked, the
// palette, the last window closed with jobs to finish): it never comes by itself.
void tick()
{
    const auto now = Clock::now();
    bool       active = false;
    int        live = 0, known = 0, failed = 0;
    double     percents = 0;
    // The waiting rows' up / down and blockers, in one pass: the first and the
    // last waiting job, and for each disk the first job (in queue order) that
    // holds it -- a waiting job's blocker is the earliest of its disks' holders
    // before it (as blocker_of()).
    int first_waiting = -1, last_waiting = -1;
    for (size_t i = 0; i < g_jobs.size(); ++i)
        if (g_jobs[i]->state == Waiting) {
            if (first_waiting < 0)
                first_waiting = (int)i;
            last_waiting = (int)i;
        }
    std::unordered_map<std::wstring, int> holder;   // disk -> first job holding it, so far
    for (size_t i = 0; i < g_jobs.size(); ++i) {
        Job& j = *g_jobs[i];
        if (j.state >= Checking && j.state <= Paused) {
            bool answered;
            {
                std::lock_guard<std::mutex> g(j.m);
                answered = j.answered;
            }
            j.state = j.phase == 2 && !answered ? Asking : j.paused ? Paused : j.phase == 1 ? Checking : Running;
        }
        if (j.state <= Paused)
            active = true;
        if (j.state == Failed)
            ++failed;
        // An ended job's row does not change: put in once.
        if (j.state >= Done && j.row_state == j.state)
            continue;
        WaitInfo wait;
        if (j.state == Waiting) {
            int by = -1;
            for (const std::wstring& d : j.disks) {
                const auto it = holder.find(d);
                if (it != holder.end() && (by < 0 || it->second < by))
                    by = it->second;
            }
            if (by >= 0)
                wait.blocker = g_jobs[(size_t)by]->title;
            wait.up   = (int)i > first_waiting;
            wait.down = (int)i < last_waiting;
        }
        if (j.state >= Waiting && j.state <= Paused)
            for (const std::wstring& d : j.disks)
                holder.emplace(d, (int)i);   // (kept when one before holds it)
        const ui::JobRow row = row_of(j, (int)i, &wait);
        if (j.state <= Paused) {
            ++live;
            if (row.percent >= 0) {
                percents += row.percent;
                ++known;
            }
        }
        g_rows.set((int)i, row);
        j.row_state = j.state;
    }
    // The windows' status bars: "2 operations, 43%", "1 operation failed".
    std::string summary;
    if (live > 0) {
        summary = live == 1 ? std::string("1 operation") : std::to_string(live) + " operations";
        if (known > 0)
            summary += ", " + std::to_string((int)(percents / known)) + "%";
        if (failed > 0)
            summary += ", " + std::to_string(failed) + " failed";
    } else if (failed > 0)
        summary = failed == 1 ? std::string("1 operation failed") : std::to_string(failed) + " operations failed";
    ui::Ops::set_summary(summary);
    ui::Ops::set_failed(failed);
    // The status bars' current job: the first that runs (or checks, asks, is
    // paused), else the first getting ready or waiting, else the one that just
    // went well ("done", kDoneShown), else the first that failed.
    int cur = -1;
    for (int pass = 0; pass < 2 && cur < 0; ++pass)
        for (size_t i = 0; i < g_jobs.size() && cur < 0; ++i) {
            const int st = g_jobs[i]->state;
            if (pass == 0 ? st >= Checking && st <= Paused : st <= Waiting)
                cur = (int)i;
        }
    const bool just_done = cur < 0 && !g_done_title.empty() && now - g_done_at < kDoneShown;
    if (cur < 0 && !just_done)
        for (size_t i = 0; i < g_jobs.size() && cur < 0; ++i)
            if (g_jobs[i]->state == Failed)
                cur = (int)i;
    if (cur >= 0 || just_done) {
        ui::JobRow row;
        if (cur >= 0)
            row = g_rows.row(cur);
        else {
            row.title   = g_done_title;
            row.state   = Done;
            row.percent = 100;
        }
        ui::Ops::set_jobTitle(row.title);
        ui::Ops::set_jobState(row.state);
        ui::Ops::set_jobPercent(row.percent);
        // The others: "+2 more", "1 failed", "+1 more, 2 failed" (the current one not counted).
        const int others_live = live - (row.state <= Paused ? 1 : 0);
        const int others_bad  = failed - (row.state == Failed ? 1 : 0);
        std::string more;
        if (others_live > 0)
            more = "+" + std::to_string(others_live) + " more";
        if (others_bad > 0)
            more += (more.empty() ? "" : ", ") + std::to_string(others_bad) + " failed";
        ui::Ops::set_jobMore(more);
    } else {
        ui::Ops::set_jobTitle("");
        ui::Ops::set_jobState(-1);
        ui::Ops::set_jobPercent(-1);
        ui::Ops::set_jobMore("");
    }
    // A finished row that went well goes after the time the settings give
    // ("ops.progressStays"); the window goes with the last of them.
    static const int kStays[] = { 0, 500, 1000, 2000, 3000, 4000, 5000, 10000 };
    const int        pick     = cfg::i("ops.progressStays");
    const auto       stays    = std::chrono::milliseconds(kStays[pick >= 0 && pick < 8 ? pick : 2]);
    for (size_t i = g_jobs.size(); i-- > 0;) {
        Job& j = *g_jobs[i];
        if ((j.state == Done || j.state == Cancelled) && now - j.ended >= stays) {
            g_jobs.erase(g_jobs.begin() + (long)i);
            g_rows.remove((int)i);
        }
    }
    // The taskbar buttons (after the rows that went: g_rows in step with g_jobs).
    show_bars();
    // (Asked for by hand -- the status bar's indicator -- it stays while there is a job to show.)
    if (g_jobs.empty())
        g_forced = false;
    ui::Ops::set_wanted(g_forced);
    ui::Ops::set_running(active);
    // The timer goes on only while something can still change by itself: a
    // job not ended, a finished row still to go, the status bars' "done". A
    // failed job stays listed until dismissed -- it kept this ticking four
    // times a second, every row put in again, for as long as it stayed;
    // dismiss() and the others call tick() themselves.
    bool to_go = false;
    for (const auto& j : g_jobs)
        to_go = to_go || j->state == Done || j->state == Cancelled;
    if (!g_done_title.empty() && now - g_done_at >= kDoneShown)
        g_done_title.clear();
    if (!active && !to_go && g_done_title.empty())
        g_tick.cancel();
    const bool settled = !active && g_was_active;
    g_was_active       = active;
    if (settled && g_settled)
        g_settled();   // (before g_idle: its quit may end Filo)
    // (A cut-off job's row waits for Resume or Forget: it keeps no Filo going.)
    const bool idle = !active && std::all_of(g_jobs.begin(), g_jobs.end(), [](const std::shared_ptr<Job>& j) {
                          return j->state == Interrupted;
                      });
    const bool now_idle = idle && !g_was_idle;
    g_was_idle = idle;
    if (now_idle && g_idle)
        g_idle();   // nothing left in the list: a Filo with no window ends now (bridge)
}

void finish(const std::shared_ptr<Job>& jp)
{
    Job& j  = *jp;
    j.ended = Clock::now();
    j.state = j.ok ? Done : j.cancelled ? Cancelled : Failed;
    reserve(output_of(j.req), false);
    if (!j.ok && !j.cancelled && j.error.empty())
        j.error = L"It did not work";
    if (!j.own_progress)
        bridge::note(j.req.pane, j.state == Failed ? "Failed: " + j.title + ": " + narrow(j.error) : std::string(),
                     j.state == Failed ? 8000 : 0);
    if (j.req.undo_of)
        // Worked in part (or found some gone): the journal splits the step by
        // what it did (it took a part for the whole, either way).
        journal::undone(j.req.undo_of, j.ok && j.gone.empty(), j.undid, j.gone);
    else if (j.has_step && j.req.journal)
        journal::add(j.step, j.req.redo);
    // A folder moved (here, an undo or a redo of a move, done in part too):
    // its pin, its Recent entry, its view and sort go where it went.
    if (j.req.kind == Kind::Move && j.has_step && !j.step.pairs.empty()) {
        std::vector<std::pair<std::wstring, std::wstring>> moved;
        moved.reserve(j.step.pairs.size());
        for (const journal::Pair& p : j.step.pairs)
            moved.push_back({ p.from, p.to });
        bridge::paths_moved(moved);
    }
    if (j.state == Failed) {
        dil::log_info("filo", "job failed: %s: %s", j.title.c_str(), narrow(j.error).c_str());
        // (Not shown by itself: the status bar's job turns red, a click shows it.)
    }
    // The cursor goes to what was made, in the window that asked.
    if (j.made.size() == 1 && j.state == Done)
        bridge::focus_made(j.req.pane, j.made[0], j.req.kind == Kind::Compress);
    // Several (pasted, dropped, extracted): all selected, as Explorer does.
    else if (j.made.size() > 1 && j.state == Done)
        bridge::select_made(j.req.pane, j.made);
    if (j.req.done)
        j.req.done(j.ok);
    // The status bars say "done" a moment (tick(); the timer runs till then).
    // (A job the shell showed the progress of too: the status bar showed it
    // while it ran, so it ends there the same way.)
    if (j.state == Done) {
        g_done_title = j.title;
        g_done_at    = Clock::now();
        ensure_tick();
    }
    // Shell's progress, gone well: nothing to show.
    if (!j.own_progress && j.state != Failed) {
        const int i = index_of(j.id);
        if (i >= 0) {
            g_jobs.erase(g_jobs.begin() + i);
            g_rows.remove(i);
        }
    }
    schedule();
    tick();
}

// The conflict window shows clash `g_ask_at` of the job asking.
void show_ask()
{
    auto j = find(g_asking);
    if (!j)
        return;
    std::lock_guard<std::mutex> g(j->m);
    if (g_ask_at >= j->clashes.size())
        return;
    const Clash& c = j->clashes[g_ask_at];
    ui::Ops::set_askName(narrow(c.name));
    ui::Ops::set_askWhere(narrow(c.where));
    ui::Ops::set_askTitle(j->title);
    // Sizes as the list writes them; two files whose sizes read the same but
    // are not get their bytes too, and the one coming says which is larger.
    const bool  files = !c.src_dir && !c.dst_dir;
    std::string from  = bridge::size_shown((int64_t)c.src_size);
    std::string to    = bridge::size_shown((int64_t)c.dst_size);
    if (files) {
        const bool        exact = c.src_size != c.dst_size && from == to;
        const std::string which = c.src_size > c.dst_size ? "larger" : c.src_size < c.dst_size ? "smaller" : "same size";
        from += " (" + (exact ? bridge::bytes_grouped((int64_t)c.src_size) + " bytes, " : std::string()) + which + ")";
        if (exact)
            to += " (" + bridge::bytes_grouped((int64_t)c.dst_size) + " bytes)";
    }
    // The size and the time on lines of their own: on one, with the bytes,
    // "(larger)" and "(newer)", the line ran past the window's right edge.
    ui::Ops::set_askFrom(c.src_dir ? std::string("Folder") : from);
    ui::Ops::set_askTo(c.dst_dir ? std::string("Folder") : to);
    ui::Ops::set_askFromTime(time_text(c.src_time));
    ui::Ops::set_askToTime(time_text(c.dst_time));
    // (Two folders of one job are never poured into one: only kept both or skipped.)
    ui::Ops::set_askSameKind(c.src_dir == c.dst_dir && !(c.own && c.dst_dir));
    ui::Ops::set_askOwn(c.own);
    // To the second, as the times are written ("newer" beside two equal times said nothing).
    ui::Ops::set_askNewer(compare_seconds(c.src_time, c.dst_time));
    ui::Ops::set_askLeft((int)(j->clashes.size() - g_ask_at));
    ui::Ops::set_askSerial(ui::Ops::askSerial() + 1);
    ui::Ops::set_asking(true);
}

} // namespace

void hold_name(const std::wstring& path, bool on) { reserve(path, on); }

std::wstring free_name(const std::wstring& dir, const std::wstring& name, std::unordered_set<std::wstring>* taken, bool is_folder)
{
    return pick_free(dir, name, taken, is_folder, nullptr);
}

std::wstring take_free_path(const std::wstring& dir, const std::wstring& name, bool is_folder)
{
    // One pick at a time: between one's look and its hold, another found the same name free.
    static std::mutex           one;
    std::lock_guard<std::mutex> g(one);
    const std::wstring          path = join(dir, pick_free(dir, name, nullptr, is_folder, nullptr));
    reserve(path, true);
    return path;
}

void submit(Request r)
{
    auto j           = std::make_shared<Job>();
    j->id            = g_next++;
    j->title         = title_of(r);
    j->created       = Clock::now();
    j->own_progress  = cfg::i("ops.progress") == 0;
    j->own_conflicts = cfg::i("ops.conflicts") == 0;
    // A device's job is Filo's own engine's: its progress and its questions
    // are Filo's own whatever the settings say (the shell's cannot see it).
    for (const Item& it : r.items)
        if (mtp::is_mtp(it.src) || mtp::is_mtp(it.dest_dir))
            j->own_progress = j->own_conflicts = true;
    // Filo's own copy engine and delete (src/fastops.h): with Filo's own
    // progress window, and for copies and moves Filo's own clash dialog
    // (Windows' dialog is its engine's). A cut-off job carried on is the engine's
    // whatever the settings say now: its plan is the engine's journal.
    const bool engine = cfg::i("ops.engine") == 0;
    j->fast_delete    = engine && j->own_progress;
    j->fast_copy      = engine && j->own_progress && j->own_conflicts;
    j->verify         = cfg::i("ops.verify");
    if (!r.resume.empty())
        j->own_progress = j->own_conflicts = j->fast_copy = true;
    // The Filo window in front owns the shell's dialogs.
    const HWND fg = ::GetForegroundWindow();
    DWORD      pid = 0;
    if (fg)
        ::GetWindowThreadProcessId(fg, &pid);
    j->owner = pid == ::GetCurrentProcessId() ? fg : nullptr;
    j->req   = std::move(r);
    reserve(output_of(j->req), true);

    g_jobs.push_back(j);
    g_was_idle   = false;   // (a job ended before the first tick still says idle once it is gone)
    g_was_active = true;    // (...and settled once it ended, seen by a tick or not)
    g_rows.append(row_of(*j, (int)g_jobs.size() - 1));
    ensure_tick();

    // Which disks it touches is asked off the frame thread: a dead share can hang.
    const Request& q = j->req;
    std::vector<std::wstring> paths;
    for (const Item& it : q.items) {
        if (!it.src.empty() && q.kind != Kind::Restore)
            paths.push_back(it.src);
        if (!it.dest_dir.empty())
            paths.push_back(it.dest_dir);
    }
    if (!q.zip.empty())
        paths.push_back(q.zip);
    if (!q.dest.empty())
        paths.push_back(q.dest);
    const bool rename_move = q.kind == Kind::Move && !q.items.empty();
    const bool queue_on    = cfg::b("ops.queue");
    std::thread([j, paths, rename_move, queue_on] {
        // Asked once per folder, not per item: each disk question is a
        // GetVolumePathNameW (~250 us, measured), and 100,000 selected items
        // asked one by one -- with the destination asked again for each --
        // held the job in Preparing for a minute (two for a move). The items
        // of a selection share their folder; a disk path stands for its folder
        // (a folder that is itself a mount point counts as its parent's
        // volume: only which jobs wait for which follows from it).
        auto place_of = [](const std::wstring& p) {
            if (mtp::is_mtp(p) || p.compare(0, 2, L"::") == 0 || p.compare(0, 6, L"shell:") == 0)
                return p;   // (a device's keys are its name; a shell place has none)
            const std::wstring up = parent_of(p);
            return up.empty() ? p : up;
        };
        std::vector<std::wstring>        keys;
        std::unordered_set<std::wstring> asked;   // upper(place)
        for (const std::wstring& p : paths) {
            const std::wstring at = place_of(p);
            if (!asked.insert(upper(at)).second)
                continue;
            for (const std::wstring& k : disks::keys_of(at))
                if (std::find(keys.begin(), keys.end(), k) == keys.end())
                    keys.push_back(k);
        }
        // A move within one volume is a rename: it never waits.
        bool one_volume = rename_move;
        if (rename_move) {
            std::unordered_map<std::wstring, bool> same_vol;   // upper(source folder|dest) -> one volume
            for (const Item& it : j->req.items) {
                if (!one_volume)
                    break;
                if (mtp::is_mtp(it.src) || mtp::is_mtp(it.dest_dir)) {
                    one_volume = mtp::same_storage(it.src, it.dest_dir);   // the device's own move
                    continue;
                }
                const std::wstring from = place_of(it.src);
                const std::wstring k    = upper(from) + L'|' + upper(it.dest_dir);
                const auto         got  = same_vol.find(k);
                one_volume = got != same_vol.end() ? got->second
                                                   : (same_vol[k] = disks::same_volume(from, it.dest_dir));
            }
        }
        const bool queued = queue_on && !one_volume;
        dil::post([j, keys, queued] {
            if (j->state != Preparing)
                return;   // cancelled meanwhile
            j->disks  = keys;
            j->queued = queued;
            j->state  = Waiting;
            schedule();
        });
    }).detach();
}

dil::Model<ui::JobRow>* rows() { return &g_rows; }

void cancel(int id)
{
    auto j = find(id);
    if (!j)
        return;
    if (j->state == Preparing || j->state == Waiting) {
        j->state     = Cancelled;
        j->cancelled = true;
        j->ended = j->started = Clock::now();
        reserve(output_of(j->req), false);
        if (!j->own_progress)
            bridge::note(j->req.pane, std::string(), 0);
        if (j->req.undo_of)
            journal::undone(j->req.undo_of, false);
        if (j->req.done)
            j->req.done(false);
        schedule();
    } else if (g_asking == id) {
        answer(-1, false);   // the conflict window goes too
    } else if (j->state <= Paused) {
        j->cancel = true;
        std::lock_guard<std::mutex> g(j->m);
        j->cv.notify_all();
    }
    tick();
}

void pause(int id, bool paused)
{
    if (auto j = find(id))
        if (j->state >= Checking && j->state <= Paused)
            j->paused = paused;
    tick();
}

void start_now(int id)
{
    if (auto j = find(id)) {
        j->forced = true;
        schedule();
    }
    tick();
}

void move(int id, int by)
{
    const int i = index_of(id);
    if (i < 0 || g_jobs[(size_t)i]->state != Waiting)
        return;
    int k = i + (by < 0 ? -1 : 1);
    while (k >= 0 && k < (int)g_jobs.size() && g_jobs[(size_t)k]->state != Waiting)
        k += by < 0 ? -1 : 1;
    if (k < 0 || k >= (int)g_jobs.size())
        return;
    std::swap(g_jobs[(size_t)i], g_jobs[(size_t)k]);
    g_rows.move(i, k);
    if (std::abs(k - i) > 1)
        g_rows.move(k > i ? k - 1 : k + 1, i);
    schedule();
    tick();
}

void dismiss(int id)
{
    const int i = index_of(id);
    if (i >= 0 && g_jobs[(size_t)i]->state >= Done) {
        // A cut-off job's Forget: its part files and half-written copy go with
        // its journal (on a worker: a share can be slow); what it copied stays.
        if (g_jobs[(size_t)i]->state == Interrupted) {
            const std::wstring journal = g_jobs[(size_t)i]->cut_journal;
            std::thread([journal] { fastops::forget(journal); }).detach();
        }
        g_jobs.erase(g_jobs.begin() + i);
        g_rows.remove(i);
    }
    tick();
}

void resume_cut(int id)
{
    const int i = index_of(id);
    if (i < 0 || g_jobs[(size_t)i]->state != Interrupted)
        return;
    const std::shared_ptr<Job> cut = g_jobs[(size_t)i];
    g_jobs.erase(g_jobs.begin() + i);
    g_rows.remove(i);
    Request r;
    r.kind   = cut->req.kind;
    r.items  = cut->req.items;
    r.resume = cut->cut_journal;   // (no window asked: pane 0, its bar on the window in front)
    submit(std::move(r));
}

void dismiss_all()
{
    g_forced = false;   // the window was closed (or cleared) by hand
    // (A cut-off job's row stays: closing the window is not Forget. Its
    // journal stays too, and it is offered again at the next start.)
    for (size_t i = g_jobs.size(); i-- > 0;)
        if (g_jobs[i]->state >= Done && g_jobs[i]->state != Interrupted) {
            g_jobs.erase(g_jobs.begin() + (long)i);
            g_rows.remove((int)i);
        }
    tick();
}

void answer(int choice, bool all)
{
    // -2: only show the next job's first clash.
    if (choice != -2 && g_asking) {
        auto j = find(g_asking);
        if (!j) {
            g_asking = 0;
        } else if (choice == -1) {
            j->cancel = true;
            std::lock_guard<std::mutex> g(j->m);
            j->cv.notify_all();
            g_asking = 0;
        } else {
            size_t n;
            {
                std::lock_guard<std::mutex> g(j->m);
                n = j->clashes.size();
            }
            g_ask_answers.push_back(choice);
            ++g_ask_at;
            if (all)
                while (g_ask_at < n) {
                    g_ask_answers.push_back(choice);
                    ++g_ask_at;
                }
            if (g_ask_at >= n) {
                std::lock_guard<std::mutex> g(j->m);
                j->answers  = g_ask_answers;
                j->answered = true;
                j->cv.notify_all();
                g_asking = 0;
            }
        }
    }
    if (!g_asking) {
        g_ask_answers.clear();
        g_ask_at = 0;
        while (!g_askers.empty() && !g_asking) {
            const int id = g_askers.front();
            g_askers.pop_front();
            if (auto j = find(id))
                if (!j->cancel)
                    g_asking = id;
        }
    }
    if (g_asking)
        show_ask();
    else
        ui::Ops::set_asking(false);
}

bool filo_alive(unsigned long pid)
{
    if (pid == 0 || pid == ::GetCurrentProcessId())
        return false;   // this process just started: an entry of its own number is an old one
    // A leaf of a full path, upper case.
    auto leaf = [](const wchar_t* p, DWORD n) {
        std::wstring s(p, n);
        const size_t cut = s.find_last_of(L'\\');
        if (cut != std::wstring::npos)
            s.erase(0, cut + 1);
        if (!s.empty())
            ::CharUpperBuffW(&s[0], (DWORD)s.size());
        return s;
    };
    // This program's own name: a portable copy renamed ("filo-1.2.exe") is a
    // Filo too. (Paths past MAX_PATH: the buffer is the longest Windows has.)
    static const std::wstring own = [&] {
        std::vector<wchar_t> buf(32768);
        const DWORD          n = ::GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
        return n > 0 && n < buf.size() ? leaf(buf.data(), n) : std::wstring(L"FILO.EXE");
    }();
    const HANDLE h = ::OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return ::GetLastError() == ERROR_ACCESS_DENIED;   // there, and not ours to look into: left alone
    std::vector<wchar_t> image(32768);
    DWORD                n       = (DWORD)image.size();
    const bool           running = ::WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    const bool           named   = running && ::QueryFullProcessImageNameW(h, 0, image.data(), &n);
    ::CloseHandle(h);
    if (!running)
        return false;
    if (!named)
        return true;   // running, its name not told: taken as a Filo (nothing of it is deleted)
    // A number Windows gave to some other program since: not a Filo.
    const std::wstring name = leaf(image.data(), n);
    return name == own || name == L"FILO.EXE";
}

// The copies and moves of Filo's own engine cut off when a Filo was killed or
// crashed: a row each, for Resume or Forget, and the window shown once.
static void add_cut_off(const std::vector<fastops::Interrupted>& found)
{
    for (const fastops::Interrupted& c : found) {
        auto j       = std::make_shared<Job>();
        j->id        = g_next++;
        j->created = j->started = j->ended = Clock::now();
        j->req.kind  = c.move ? Kind::Move : Kind::Copy;
        for (const fastops::Unit& u : c.units) {
            Item it;
            it.src      = u.src;
            it.dest_dir = parent_of(u.dst);
            it.name     = leaf_of(u.dst);
            j->req.items.push_back(std::move(it));
        }
        j->title       = c.title.empty() ? title_of(j->req) : narrow(c.title);
        j->state       = Interrupted;
        j->cut_journal = c.journal;
        j->cut_files   = c.files;
        j->cut_done    = c.done;
        j->finished_handled = true;
        g_jobs.push_back(j);
        g_rows.append(row_of(*j, (int)g_jobs.size() - 1));
    }
    g_forced = true;
    show_window();
    ensure_tick();
}

void clean_leftovers()
{
    // Filo's own engine's journals (src/fastops.h), beside settings.json; the
    // cut-off ones read on a worker (a big copy's plan is a big file).
    fastops::set_journal_dir(cfg::folder() + L"\\jobs");
    std::thread([] {
        std::vector<fastops::Interrupted> found = fastops::interrupted([](unsigned long pid) { return filo_alive(pid); });
        if (!found.empty())
            dil::post([found] { add_cut_off(found); });
    }).detach();

    // Read now (cfg::folder() is known); deleted on a worker: a large staging
    // folder must not hold up the first window.
    if (::GetFileAttributesW(pending_file_long().c_str()) == INVALID_FILE_ATTRIBUTES)
        return;
    std::vector<Pending> all = read_pending_file();
    // Those of a Filo still running stay listed and are left alone. One with
    // this process's own number is an earlier Filo's that Windows gave the
    // number again (this one has made nothing yet; filo_alive() says dead):
    // kept as pid 0 -- under this one's number, a transfer of this Filo into
    // the same folder took the entry over and dropped it before the cleaner
    // reached it, and the part files stayed for good.
    const DWORD own = ::GetCurrentProcessId();
    for (Pending& p : all)
        if (p.pid == own)
            p.pid = 0;
    std::vector<std::wstring> dirs;
    std::vector<PartRoot>     part_dirs;
    for (const Pending& p : all)
        if (!process_alive(p.pid)) {
            if (p.parts)
                part_dirs.push_back({ p.dir, p.deep });
            else
                dirs.push_back(p.dir);
        }
    {
        // Kept here: what this Filo is to clean (a running Filo's own stay in
        // the file only, read back at each write -- kept here too, an entry that
        // Filo let go of since was written back by this one).
        std::lock_guard<std::mutex> g(g_pending_lock);
        g_pending_dirs.clear();
        for (const Pending& p : all)
            if (!process_alive(p.pid))
                g_pending_dirs.push_back(p);
        if (all.empty())
            write_pending();   // an empty or broken file goes
    }
    if (dirs.empty() && part_dirs.empty())
        return;
    std::thread([dirs, part_dirs] {
        // A device copy's folders: its part files only (by their names), and
        // the folder let go of the list whatever is found.
        for (const PartRoot& r : part_dirs) {
            const DWORD a = ::GetFileAttributesW(long_path(r.dir).c_str());
            if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT))
                remove_part_files(r.dir, r.deep);
            std::lock_guard<std::mutex> g(g_pending_lock);
            const auto it = std::find_if(g_pending_dirs.begin(), g_pending_dirs.end(), [&](const Pending& p) {
                return p.parts && p.dir == r.dir && p.deep == r.deep && !process_alive(p.pid);
            });
            if (it != g_pending_dirs.end()) {
                g_dropped.insert(pending_key(*it));   // (not read back from the file)
                g_pending_dirs.erase(it);
                write_pending();
            }
        }
        for (const std::wstring& d : dirs) {
            // Only what Filo names so: a hand-edited list cannot point it at anything else.
            const std::wstring name = leaf_of(d);
            const DWORD        a    = ::GetFileAttributesW(long_path(d).c_str());
            if (stage_name(name) && a != INVALID_FILE_ATTRIBUTES &&
                (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
                remove_tree(d);
                dil::log_info("filo", "removed a staging folder left by an extract: %s", narrow(d).c_str());
            }
            if (::GetFileAttributesW(long_path(d).c_str()) == INVALID_FILE_ATTRIBUTES || !stage_name(name))
                pending(d, false);
        }
    }).detach();
}

void shutdown()
{
    // Filo is ending: running jobs are told to stop, so each cleans up after
    // itself (a staged extract removes its folder), for at most two seconds.
    // A copy of Filo's own engine stops where it is and keeps its journal: it
    // is offered again at the next start.
    g_cut_off = true;
    bool any = false;
    for (auto& j : g_jobs)
        if (j->state >= Checking && j->state <= Paused) {
            j->cancel = true;
            j->paused = false;
            std::lock_guard<std::mutex> g(j->m);
            j->cv.notify_all();
            any = true;
        }
    if (!any)
        return;
    const auto until = Clock::now() + std::chrono::seconds(2);
    while (Clock::now() < until) {
        bool running = false;
        for (auto& j : g_jobs)
            running = running || (j->state >= Checking && j->state <= Paused && !j->thread_done);
        if (!running)
            break;
        ::Sleep(20);
    }
}

bool busy()
{
    for (auto& j : g_jobs)
        if (j->state <= Paused)
            return true;
    return false;
}

bool any()
{
    // (A cut-off job's row does not keep a Filo with no window going.)
    for (auto& j : g_jobs)
        if (j->state != Interrupted)
            return true;
    return false;
}

void cancel_all()
{
    std::vector<int> ids;
    for (auto& j : g_jobs)
        if (j->state <= Paused)
            ids.push_back(j->id);
    for (int id : ids)
        cancel(id);
}

void on_idle(std::function<void()> fn) { g_idle = std::move(fn); }
void on_settled(std::function<void()> fn) { g_settled = std::move(fn); }

void show()
{
    if (g_jobs.empty())
        return;
    g_forced = true;
    show_window();
    tick();
}

void copy_error(int id)
{
    if (auto j = find(id))
        shell::copy_text(widen(j->title) + L"\r\n" + j->error);
}

void progress_window(const dil::Item* window, bool up)
{
    if (window == g_jobs_window && up == g_jobs_window_up)
        return;
    g_jobs_window    = window;
    g_jobs_window_up = up;
    show_bars();   // every bar moves to its button, or back to the windows that asked
}

void refresh_bars() { show_bars(); }

} // namespace jobs
} // namespace fx

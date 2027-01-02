// Reading a folder, fast. No DIL here: plain Win32 and the standard library.
//
// A folder's entries are kept as compact records (32 bytes each) over one
// buffer of names, so a folder of a million files is about 60 MB and one
// allocation pattern, not a million strings. What the window shows is an
// order over them (a vector of indexes), which sorting and filtering make
// without touching the records.
#pragma once

#include "src/os.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// (The Windows types utc_to_local() takes, declared without windows.h.)
struct _FILETIME;
struct _SYSTEMTIME;

namespace fx {

struct Entry
{
    uint32_t name;    // where its name starts in Listing::names
    uint16_t len;     // the name's length, in UTF-16 units
    uint16_t ext;     // where the extension's dot is within the name; len when it has none
    uint32_t attrs;   // FILE_ATTRIBUTE_*
    uint32_t flags = 0;   // kGone, kSized, kSizing (in what was padding: still 40 bytes)
    int64_t  size;    // bytes; for a folder, 0 until its size is added up (kSized)
    int64_t  mtime;   // FILETIME ticks, UTC
    int64_t  ctime;   // when it was made, the same way; 0 when not known
};

// Entry::flags.
const uint32_t kGone   = 1;   // no longer in the folder (src/watch.h): in no order, its record kept
const uint32_t kSized  = 2;   // a folder whose size (everything under it) is in `size`
const uint32_t kSizing = 4;   // a folder whose size is being added up
const uint32_t kPartial = 8;  // ...and some folder under it could not be read: its size is a floor

// A number no other Listing made in this run has (Listing::serial).
inline uint64_t next_listing_serial()
{
    static std::atomic<uint64_t> next{ 1 };
    return next.fetch_add(1, std::memory_order_relaxed);
}

struct Listing
{
    // Which listing this is: its address says so only while it lives -- the
    // next one made may be given the same memory (src/marks.cpp's cache took
    // a new search's listing for the one before it). A copy has its source's.
    uint64_t             serial = next_listing_serial();
    fx::PathStr          dir;       // the folder, without a trailing separator (but "C:\")
    std::vector<Entry>   entries;
    std::vector<fx::Char> names;    // every name, one after the other, not terminated
    int                  dirs  = 0;
    int                  files = 0;
    int64_t              bytes = 0; // the files' sizes added up
    uint32_t             error = 0; // GetLastError() of what stopped it, 0 for none
    // How many of its files have no extension, counted up to one past `bare_most`
    // for `bare_of` entries (bridge many_bare(): -1 not counted yet).
    mutable int          bare = -1, bare_most = 0;
    mutable size_t       bare_of = 0;

    // Only for what a walk of the subfolders found (src/walk.h): the folder
    // each entry is in, relative to `dir` ("" for `dir` itself).
    std::vector<uint32_t>     in;      // for each entry, which of `under`
    std::vector<fx::PathStr>  under;

    // Only for a place read through the shell (src/shellfolder.h): what each
    // entry is opened by. Its name is then the one the shell shows.
    std::vector<fx::PathStr> paths;
    // Beside `paths`: the shell's own type text for each ("Local Disk"), and
    // where a Recycle Bin entry was deleted from ("" elsewhere).
    std::vector<fx::PathStr> kinds;
    std::vector<fx::PathStr> origins;
    // Beside the entries (src/hashes.h): each file's content hash in the
    // algorithm the Hash column shows, as raw bytes; "" not worked out yet,
    // "-" none to be had (too large for the column, or unreadable). Shorter
    // than `entries` when the last ones have none.
    std::vector<std::string> hashes;

    const fx::Char* name(const Entry& e) const { return names.data() + e.name; }
    static bool    is_dir(const Entry& e) { return (e.attrs & 0x10u) != 0; }   // FILE_ATTRIBUTE_DIRECTORY
    // Where in its name the part that says a file's kind starts (its Type's
    // name, its kind's picture): its extension -- and, on Windows, the whole of
    // a name that is a dot and letters with no other dot (".gitignore",
    // ".editorconfig"), which has no extension here (a leading dot is a name)
    // and is one to the shell: Explorer says "Git Ignore Source File" and shows
    // its program's picture where this said "File" on a blank page.
    int kind_at(const Entry& e) const
    {
        return fx::kDrivePaths && e.ext >= e.len && e.len > 1 && !is_dir(e) && name(e)[0] == FX_T('.') ? 0 : e.ext;
    }
};

// Also the fields a column can show (0 is the name, always the first column).
// 7..10: the Hash column in one algorithm (only one of them shown at a time).
// 11: the Mark column (src/marks.h): marked first, ascending.
enum class SortKey : int { Name = 0, Modified = 1, Type = 2, Size = 3, Created = 4, Extension = 5, Attributes = 6,
                           Crc32 = 7, Md5 = 8, Sha1 = 9, Sha256 = 10, Mark = 11 };
const int kLastField = 11;
inline bool is_hash_field(int f) { return f >= 7 && f <= 10; }

struct SortSpec
{
    SortKey key           = SortKey::Name;
    bool    descending    = false;
    bool    folders_first = true;
};

// Once, before anything else here is called from any thread.
void listing_init();

// Reads `dir` into `out` (which it empties first). `cancel` is looked at between
// buffers. `progress`, when given, is called on the calling thread after a
// buffer when more than `progress_ms` went by since the last call (or the
// start), with the count of entries it was told about before: what is new is
// [from, out.entries.size()). False when the folder could not be opened or the
// read was cancelled; out.error says which (0: cancelled).
bool enumerate(const fx::PathStr& dir, Listing& out, const std::atomic<bool>& cancel,
               const std::function<void(const Listing&, size_t from)>& progress = nullptr, int progress_ms = 100);

// One entry as visit_dir() reads it. `name` is valid only during the call.
struct DirEntry
{
    const fx::Char* name;
    int            len;
    int            ext;     // where the extension's dot is; len when it has none (a folder has none)
    uint32_t       attrs;   // FILE_ATTRIBUTE_*
    int64_t        size;    // 0 for a folder
    int64_t        mtime, ctime;
};

// `dir`'s entries handed to `each` one at a time ("." and ".." left out),
// nothing kept: what a walk needs -- the files' sizes, the folders' names --
// without a Listing of copied names and records for every folder of a drive.
// 0, or the error that stopped it (an empty drive's root is none). `cancel`
// is looked at between buffers.
uint32_t visit_dir(const fx::PathStr& dir, const std::atomic<bool>& cancel, const std::function<void(const DirEntry&)>& each);

// The entries' indexes in the order `spec` asks for (those gone left out).
void sort_order(const Listing& l, const SortSpec& spec, std::vector<uint32_t>& order);

// Whether entry `a` comes before entry `b` in that order.
bool sort_less(const Listing& l, const SortSpec& spec, uint32_t a, uint32_t b);

// The shell's name for a kind of file ("Text Document"; "File folder" for a
// folder), which sorting by Type orders by, as the Type column shows it. Set
// once by whoever knows it (src/bridge.cpp); safe to call from any thread, and
// what it returns stays valid. Without one, Type sorts by extension.
using TypeNameFn = const fx::PathStr& (*)(const fx::Char* ext, int len, bool dir);
void set_type_names(TypeNameFn fn);
// The type name entry `e` of `l` is sorted by: the shell's own text in a place
// it shows (Listing::kinds), else by its extension.
const fx::PathStr* type_of(const Listing& l, uint32_t index);

// Where entry `index` goes among `order` (sorted by `spec`): the first place
// whose entry comes after it.
size_t sort_place(const Listing& l, const SortSpec& spec, const std::vector<uint32_t>& order, uint32_t index);

// A name's hash as names are compared (without case).
uint64_t name_hash(const fx::Char* name, int len);

// The same name, as names are compared.
bool same_name(const fx::Char* a, int na, const fx::Char* b, int nb);

// Names as Explorer orders them: digits by their value, letters without case.
// <0, 0, >0.
int compare_natural(const fx::Char* a, int na, const fx::Char* b, int nb);

// `s` in upper case, as names are compared.
void fold(fx::PathStr& s);

// A name Windows keeps for a device -- CON, PRN, AUX, NUL, COM1-9, LPT1-9
// (also with the superscript digits), CONIN$, CONOUT$ -- alone or before an
// extension ("con.txt"), trailing spaces aside. Written through a "\\?\" path
// it is made anyway, as a file Explorer and most programs can neither open nor
// delete. (One test for batch rename, zip extract and a plain rename.)
bool device_name(const fx::PathStr& name);

// Why `name` cannot be an item's name on a disk ("" when it can): a letter
// Windows refuses (\ / : * ? " < > | or a control character), more than 255
// characters, or a device's name -- that last one not with `disk` false (a
// phone's own storage takes "con.txt"). Said as "Not renamed: ...".
std::string bad_name_why(const fx::PathStr& name, bool disk = true);

// `s` as searches compare it: upper case, and accents dropped ("AÇÃO" -> "ACAO").
// What match() takes as its needle.
void fold_search(fx::PathStr& s);

// Whether a needle has * or ?: a pattern over the whole name.
bool is_pattern(const fx::Char* needle, int n);

// How well `name` matches `needle` (folded by fold_search): 0 for no match;
// higher for better -- the whole name, its start, a word's start, earlier,
// a shorter name; for letters in order (`partial`), letters side by side and
// at word starts. Only scores of the same kind of match (both held as written,
// or both letters in order) are compared. `hits` gets the letters of the best
// way it matches.
int match_score(const fx::Char* name, int len, const fx::Char* needle, int n, bool partial,
                std::vector<int>* hits = nullptr);

// How `name` matches `needle` (folded by fold_search, so without case and
// accents): 2 when it holds it as written, at `*at`;
// 1 when `partial` and it holds its letters in order ("dcmn" in "documents");
// 0 otherwise. A needle with * or ? is a pattern over the whole name ("*.mp3",
// "IMG_20??*"): 2 or 0, `partial` unused. `hits`, when given, gets the index in
// the name of each letter matched.
int match(const fx::Char* name, int len, const fx::Char* needle, int n, bool partial, int* at = nullptr,
          std::vector<int>* hits = nullptr);

// `path` as the wide API takes one of any length: "\\?\C:\..." or "\\?\UNC\...".
fx::PathStr long_path(const fx::PathStr& path);

// `dir` as a folder a program can be started in (ShellExecuteEx's
// lpDirectory, a menu verb's). One past MAX_PATH -- a folder deep in a
// project, a long OneDrive path -- is refused by Windows as a program's
// current folder ("The directory name is invalid": a command of the user's
// never started): its 8.3 form, where the volume keeps those; else "" (none
// given: Windows' own choice -- the program still gets whole paths). It may
// ask the disk: not on the frame thread.
fx::PathStr startable_dir(const fx::PathStr& dir);

// `dir` made, with every folder above it that is not there yet; true when it
// is a folder at the end. Through long_path(): SHCreateDirectoryEx, used where
// this is now, refuses a path past 248 characters.
bool make_folders(const fx::PathStr& dir);

fx::PathStr  widen(const std::string& s);
std::string  narrow(const fx::Char* s, int n);
inline std::string narrow(const fx::PathStr& s) { return narrow(s.data(), (int)s.size()); }

// `s` as a menu item is to show it: a menu item (as a button) takes '&' for
// the mark of its access key ("&Open" shows "Open"), so a name with one --
// a folder "Tom & Jerry" in the crumbs' menu, a session or a command so
// named, "Compress to R&D.zip" -- lost it. Each is doubled ("&&" shows "&").
inline std::string menu_safe(const std::string& s)
{
    if (s.find('&') == std::string::npos)
        return s;
    std::string out;
    out.reserve(s.size() + 4);
    for (const char c : s) {
        out += c;
        if (c == '&')
            out += '&';
    }
    return out;
}

// One of Filo's own files (settings.json, session.json, commands.json,
// keys.json, pending.json) given `text`: written beside as path.tmp, on the
// disk, then moved over the old one, so a reader never sees half a file. A
// program holding the old one open without delete-sharing (an editor: Zed
// keeps the files it shows open so) refuses that move for as long as it has
// it, and every save was lost: then the old file is written over in place,
// which such a program allows. False when neither could be done; `error`
// gets the system's error. `flush` false: not forced to the disk first (a file
// that guards against a kill, not a power cut, written often).
bool save_file(const fx::PathStr& path, const std::string& text, unsigned long* error = nullptr, bool flush = true);

// Local time as it was on that date, by the time zone's rules for that year
// (a zone whose summer time changed or ended -- Brazil's in 2019 -- shows an
// old date as it was then, as Explorer does; the zone's current rules alone
// put it an hour off). False when the time cannot be turned.
bool utc_to_local(const ::_FILETIME& utc, ::_SYSTEMTIME& local);
// The other way: a local time, by the rules of its year, as UTC.
bool local_to_utc(const ::_SYSTEMTIME& local, ::_FILETIME& utc);

// The user's temporary folder, with its last '\' ("C:\Users\x\AppData\Local\Temp\").
fx::PathStr temp_folder();

// A new file of its own in the temporary folder ("<prefix><pid>-<n>-<t>.tmp"),
// opened for reading and writing and gone when its handle is closed (made and
// opened in one step: nothing is left behind if Filo is killed). The HANDLE,
// or INVALID_HANDLE_VALUE with `error` set.
void* open_temp_file(const fx::Char* prefix, unsigned long* error = nullptr);

} // namespace fx

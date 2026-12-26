// What Filo's shared code knows of the system it runs on: the native string a
// path is held in, and the names of the values the records carry. No DIL here,
// and no system header: every module's header includes this one.
//
// Paths and names are held as the system has them -- UTF-16 in a std::wstring
// on Windows, UTF-8 in a std::string elsewhere -- so nothing is converted on the
// way to or from the disk. FX_T("...") writes a literal of that kind.
//
// The records stay in Windows' forms on every system (src/listing.h): an
// entry's attributes are FILE_ATTRIBUTE_* bits, its times FILETIME ticks, an
// error a Windows error number. A system that has other forms turns them into
// these where it reads them; the names below are the ones shared code tests.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace fx {

#ifdef _WIN32
using Char     = wchar_t;
using PathStr  = std::wstring;
using PathView = std::wstring_view;
#define FX_T(s) L##s
const Char kSep = L'\\';
#else
using Char     = char;
using PathStr  = std::string;
using PathView = std::string_view;
#define FX_T(s) s
const Char kSep = '/';
#endif

namespace os {

// Entry::attrs (FILE_ATTRIBUTE_*).
const uint32_t kAttrReadOnly   = 0x0001;
const uint32_t kAttrHidden     = 0x0002;
const uint32_t kAttrSystem     = 0x0004;
const uint32_t kAttrDir        = 0x0010;
const uint32_t kAttrArchive    = 0x0020;
const uint32_t kAttrLink       = 0x0400;   // a reparse point: a link, a junction, a cloud placeholder
const uint32_t kAttrCompressed = 0x0800;
const uint32_t kAttrOffline    = 0x1000;
const uint32_t kAttrEncrypted  = 0x4000;
const uint32_t kAttrNone       = 0xFFFFFFFFu;   // INVALID_FILE_ATTRIBUTES: there is no such item

// Listing::error and every other error number (ERROR_*).
namespace err {
const uint32_t none           = 0;
const uint32_t not_found      = 2;      // ERROR_FILE_NOT_FOUND
const uint32_t path_not_found = 3;      // ERROR_PATH_NOT_FOUND
const uint32_t access_denied  = 5;      // ERROR_ACCESS_DENIED
const uint32_t not_same_device = 17;    // ERROR_NOT_SAME_DEVICE
const uint32_t write_protect  = 19;     // ERROR_WRITE_PROTECT
const uint32_t not_ready      = 21;     // ERROR_NOT_READY
const uint32_t in_use         = 32;     // ERROR_SHARING_VIOLATION
const uint32_t not_supported  = 50;     // ERROR_NOT_SUPPORTED
const uint32_t file_exists    = 80;     // ERROR_FILE_EXISTS
const uint32_t bad_parameter  = 87;     // ERROR_INVALID_PARAMETER
const uint32_t disk_full      = 112;    // ERROR_DISK_FULL
const uint32_t bad_name       = 123;    // ERROR_INVALID_NAME
const uint32_t not_empty      = 145;    // ERROR_DIR_NOT_EMPTY
const uint32_t exists         = 183;    // ERROR_ALREADY_EXISTS
const uint32_t name_too_long  = 206;    // ERROR_FILENAME_EXCED_RANGE
const uint32_t aborted        = 995;    // ERROR_OPERATION_ABORTED
const uint32_t cancelled      = 1223;   // ERROR_CANCELLED
} // namespace err

// ---- the small helper ----------------------------------------------------------
// What the modules ask of the system again and again, each written once per
// system (src/win/os_win.cpp, ...). On Windows each is the block the modules
// repeated, call for call. Any thread.

// A whole file into `out`, when it has more than nothing and less than `limit`
// bytes (else `out` is left empty). False when it could not be opened, with
// the system's error in `error`. A read that failed leaves `out` with what was
// read (nothing); `whole` says the file's size was had and, where it was in
// range, that all of it was read. Opened sharing everything -- another Filo's
// save puts its file in place by a rename, which an open without delete-sharing
// refuses -- but writing with kReadNoShareWrite.
const unsigned kReadSequential   = 1;   // read ahead: a big file taken front to back
const unsigned kReadNoShareWrite = 2;
bool read_file(const PathStr& path, std::string& out, int64_t limit, unsigned flags = 0, uint32_t* error = nullptr,
               bool* whole = nullptr);

// `s` in upper / lower case, as the system folds its own names (no locale).
void upper(PathStr& s);
void lower(PathStr& s);
// The same text, case aside, compared by code unit as the system compares names.
bool same_text(const PathStr& a, const PathStr& b);
bool same_text(const Char* a, int na, const Char* b, int nb);

// Milliseconds since the system started; this process's id; now, in FILETIME
// ticks (UTC).
uint64_t ticks_ms();
uint32_t pid();
int64_t  now_ticks();

// This program's own file, whole ("" when it cannot be said).
PathStr exe_path();

// The user's folders. "" when the system has none.
enum class Folder { Desktop, Documents, Downloads, Pictures, Music, Videos, Home, Settings };
enum class Known { AsNamed, Checked, Made };   // not looked for on the disk; as the system gives it; made if missing
PathStr known_folder(Folder which, Known how = Known::AsNamed);

// A screen's work area (without the taskbar or a dock), in pixels: the screen
// the pointer is on, and the one nearest a rectangle. False when not known.
struct Rect
{
    int left = 0, top = 0, right = 0, bottom = 0;
};
bool work_area_at_pointer(Rect& out);
bool work_area_near(const Rect& of, Rect& out);

} // namespace os

} // namespace fx

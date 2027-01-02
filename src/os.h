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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <functional>
#include <string>
#include <string_view>
#include <vector>
#ifndef _WIN32
#include <strings.h>
#endif

namespace fx {

#ifdef _WIN32
using Char     = wchar_t;
using PathStr  = std::wstring;
using PathView = std::wstring_view;
#define FX_T(s) L##s
#define FX_SEP L"\\"   // kSep as a literal, to write beside another: FX_SEP FX_T("settings.json")
const Char kSep = L'\\';
#else
using Char     = char;
using PathStr  = std::string;
using PathView = std::string_view;
#define FX_T(s) s
#define FX_SEP "/"
const Char kSep = '/';
#endif

// ---- the C library's text calls, by the path's own character ---------------------
// A path's text measured, compared, read as a number and written, whichever
// character it is held in: on Windows each is the wide call it names (wcslen,
// wcscmp, _wtoi, std::to_wstring, swprintf...), elsewhere the plain one.
#ifdef _WIN32
#define FX_SPRINTF swprintf   // (buf, count, FX_T("format"), ...)
inline size_t         tlen(const Char* s) { return wcslen(s); }
inline int            tcmp(const Char* a, const Char* b) { return wcscmp(a, b); }
inline int            tncmp(const Char* a, const Char* b, size_t n) { return wcsncmp(a, b, n); }
inline int            ticmp(const Char* a, const Char* b) { return _wcsicmp(a, b); }   // case aside (ASCII's and the C locale's)
inline int            tmemcmp(const Char* a, const Char* b, size_t n) { return std::wmemcmp(a, b, n); }
inline const Char*    tchr(const Char* s, Char c) { return wcschr(s, c); }
inline int            ttoi(const Char* s) { return _wtoi(s); }
inline unsigned long  ttoul(const Char* s, Char** end, int base) { return wcstoul(s, end, base); }
inline uint64_t       ttou64(const Char* s, Char** end, int base) { return _wcstoui64(s, end, base); }
inline auto           tlower(Char c) { return towlower(c); }
inline int64_t        stoi64(const char* s, char** end, int base) { return _strtoi64(s, end, base); }
template <class N> inline PathStr to_text(N n) { return std::to_wstring(n); }
#else
#define FX_SPRINTF snprintf
inline size_t         tlen(const Char* s) { return strlen(s); }
inline int            tcmp(const Char* a, const Char* b) { return strcmp(a, b); }
inline int            tncmp(const Char* a, const Char* b, size_t n) { return strncmp(a, b, n); }
inline int            ticmp(const Char* a, const Char* b) { return strcasecmp(a, b); }
inline int            tmemcmp(const Char* a, const Char* b, size_t n) { return memcmp(a, b, n); }
inline const Char*    tchr(const Char* s, Char c) { return strchr(s, c); }
inline int            ttoi(const Char* s) { return atoi(s); }
inline unsigned long  ttoul(const Char* s, Char** end, int base) { return strtoul(s, end, base); }
inline uint64_t       ttou64(const Char* s, Char** end, int base) { return strtoull(s, end, base); }
inline int            tlower(Char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }   // a UTF-8 byte past ASCII is left as it is
inline int64_t        stoi64(const char* s, char** end, int base) { return strtoll(s, end, base); }
template <class N> inline PathStr to_text(N n) { return std::to_string(n); }
#endif

// ---- how a path is shaped, known when Filo is built ----------------------------
// (What os::caps() says of driveLetters and networkShares while it runs.)
#ifdef _WIN32
const bool   kDrivePaths = true;   // "C:\x" and "\\server\share\x": a root is a drive or a share
const size_t kRootLen    = 3;      // the shortest root: "C:\"
#else
const bool   kDrivePaths = false;  // one tree from "/"
const size_t kRootLen    = 1;      // "/"
#endif

// ---- a name's letters, as they are ordered and searched ------------------------
// Names are ordered and searched a UTF-16 unit at a time, through two tables of
// 65,536 (src/listing.cpp). On Windows a name is held in those units; elsewhere
// it is UTF-8 and is read into them where it is compared.
//   Unit         what the tables hold and the comparing reads.
//   kNamesFold   whether two names that differ only by case are one name (what
//                Windows' volumes say; elsewhere a name is its own bytes).
//   Units        a name as units, for the length of one comparison; back()
//                turns the places it found (unit indexes) into the name's own.
//   unit_at      the unit at s[i], i moved past it: for ordering alone (a
//                letter past U+FFFF is one unit there, its first half's).
//   map_units    every letter of `s` put through a table.
//   text_of_units  `count` units as they lie in a device's or a file's bytes
//                (low byte first), as a name here.
#ifdef _WIN32
using Unit            = wchar_t;
const bool kNamesFold = true;
struct Units
{
    const Unit* p;
    int         n;
    Units(const Char* s, int len) : p(s), n(len) {}
    void back(int*, std::vector<int>*) const {}
};
inline Unit unit_at(const Char* s, int, int& i) { return s[i++]; }
inline void map_units(PathStr& s, const Unit* table)
{
    for (Char& c : s)
        c = table[(uint16_t)c];
}
inline PathStr text_of_units(const uint8_t* bytes, size_t count)
{
    PathStr s(count, L'\0');
    memcpy(&s[0], bytes, count * 2);
    return s;
}
#else
using Unit            = char16_t;
const bool kNamesFold = false;
class Units
{
public:
    const Unit* p;
    int         n;
    Units(const Char* s, int len);
    ~Units();
    Units(const Units&)            = delete;
    Units& operator=(const Units&) = delete;
    void back(int* at, std::vector<int>* hits) const;

private:
    const Char* s_;
    int         len_;
    Unit        small_[160];
    Unit*       heap_ = nullptr;
};
Unit unit_past_ascii(const Char* s, int n, int& i);
inline Unit unit_at(const Char* s, int n, int& i)
{
    const unsigned char c = (unsigned char)s[i];
    if (c < 0x80) {
        ++i;
        return c;
    }
    return unit_past_ascii(s, n, i);
}
void map_units(PathStr& s, const Unit* table);
PathStr text_of_units(const uint8_t* bytes, size_t count);
#endif

namespace os {

// Entry::attrs (FILE_ATTRIBUTE_*).
const uint32_t kAttrReadOnly   = 0x0001;
const uint32_t kAttrHidden     = 0x0002;
const uint32_t kAttrSystem     = 0x0004;
const uint32_t kAttrDir        = 0x0010;
const uint32_t kAttrArchive    = 0x0020;
const uint32_t kAttrNormal     = 0x0080;   // none of the others
const uint32_t kAttrTemporary  = 0x0100;
const uint32_t kAttrLink       = 0x0400;   // a reparse point: a link, a junction, a cloud placeholder
const uint32_t kAttrCompressed = 0x0800;
const uint32_t kAttrOffline    = 0x1000;
const uint32_t kAttrNotIndexed = 0x2000;
const uint32_t kAttrEncrypted  = 0x4000;
const uint32_t kAttrRecallOpen = 0x00040000;   // a cloud file that is not here: opening it brings it down...
const uint32_t kAttrRecallData = 0x00400000;   // ...or reading it does
// Not on this computer, only its place (OneDrive's and iCloud's online-only
// files, an offline file): nothing that opens a file by itself -- a picture
// read out of it -- may touch one, or the whole file is downloaded for it.
const uint32_t kAttrNotHere    = kAttrOffline | kAttrRecallOpen | kAttrRecallData;
const uint32_t kAttrPinned     = 0x00080000;   // a cloud file kept on this device
const uint32_t kAttrUnpinned   = 0x00100000;
// Not one of Windows': a folder the system shows as a single item and opens as
// one (an application, a bundle: macOS). Set where a folder is read
// (src/listing.h); it is still a folder to everything that goes into it.
const uint32_t kAttrPackage    = 0x01000000;
const uint32_t kAttrNone       = 0xFFFFFFFFu;   // INVALID_FILE_ATTRIBUTES: there is no such item

// Listing::error and every other error number (ERROR_*).
namespace err {
const uint32_t none            = 0;      // ERROR_SUCCESS
const uint32_t bad_function    = 1;      // ERROR_INVALID_FUNCTION
const uint32_t not_found       = 2;      // ERROR_FILE_NOT_FOUND
const uint32_t path_not_found  = 3;      // ERROR_PATH_NOT_FOUND
const uint32_t access_denied   = 5;      // ERROR_ACCESS_DENIED
const uint32_t bad_drive       = 15;     // ERROR_INVALID_DRIVE
const uint32_t not_same_device = 17;     // ERROR_NOT_SAME_DEVICE
const uint32_t no_more         = 18;     // ERROR_NO_MORE_FILES
const uint32_t write_protect   = 19;     // ERROR_WRITE_PROTECT
const uint32_t not_ready       = 21;     // ERROR_NOT_READY
const uint32_t failure         = 31;     // ERROR_GEN_FAILURE
const uint32_t in_use          = 32;     // ERROR_SHARING_VIOLATION
const uint32_t end_of_file     = 38;     // ERROR_HANDLE_EOF
const uint32_t handle_full     = 39;     // ERROR_HANDLE_DISK_FULL
const uint32_t not_supported   = 50;     // ERROR_NOT_SUPPORTED
const uint32_t bad_net_path    = 53;     // ERROR_BAD_NETPATH
const uint32_t no_device       = 55;     // ERROR_DEV_NOT_EXIST
const uint32_t net_error       = 59;     // ERROR_UNEXP_NET_ERR
const uint32_t net_name_gone   = 64;     // ERROR_NETNAME_DELETED
const uint32_t bad_net_name    = 67;     // ERROR_BAD_NET_NAME
const uint32_t file_exists     = 80;     // ERROR_FILE_EXISTS
const uint32_t bad_parameter   = 87;     // ERROR_INVALID_PARAMETER
const uint32_t disk_full       = 112;    // ERROR_DISK_FULL
const uint32_t bad_name        = 123;    // ERROR_INVALID_NAME
const uint32_t not_empty       = 145;    // ERROR_DIR_NOT_EMPTY
const uint32_t bad_path        = 161;    // ERROR_BAD_PATHNAME
const uint32_t busy            = 170;    // ERROR_BUSY
const uint32_t exists          = 183;    // ERROR_ALREADY_EXISTS
const uint32_t name_too_long   = 206;    // ERROR_FILENAME_EXCED_RANGE
const uint32_t more_data       = 234;    // ERROR_MORE_DATA
const uint32_t no_more_items   = 259;    // ERROR_NO_MORE_ITEMS
const uint32_t not_a_folder    = 267;    // ERROR_DIRECTORY
const uint32_t aborted         = 995;    // ERROR_OPERATION_ABORTED
const uint32_t pending         = 997;    // ERROR_IO_PENDING
const uint32_t unplugged       = 1167;   // ERROR_DEVICE_NOT_CONNECTED
const uint32_t cancelled       = 1223;   // ERROR_CANCELLED
const uint32_t net_unreachable = 1231;   // ERROR_NETWORK_UNREACHABLE
const uint32_t over_quota      = 1295;   // ERROR_DISK_QUOTA_EXCEEDED
} // namespace err

// ---- what this system has --------------------------------------------------------
// Read once (caps()), and mirrored into the .dil files' `Caps` global by
// src/bridge.cpp. Shared code and the windows ask these -- "can this place be
// shown?" -- and never which system it is. What only makes sense with one is
// left out without it, not greyed.
struct Caps
{
    bool shellMenu       = false;   // the system's own context menu for an item
    bool shellProperties = false;   // ...and its Properties window
    bool shellPlaces     = false;   // places only the shell shows: This PC, Network, the Recycle Bin as a folder
    bool shellEngine     = false;   // the system's copy engine behind Filo's own (its progress and conflict windows)
    bool driveLetters    = false;   // roots are drives ("C:\"), not one tree from "/"
    bool networkShares   = false;   // "\\server\share" paths, and a server's shares listed
    bool shortNames      = false;   // 8.3 names beside the long ones
    bool compression     = false;   // a file compressed by itself on the disk
    bool encryption      = false;   // ...or encrypted
    bool cloudPin        = false;   // "always keep on this device" for a cloud folder's files
    bool attributes      = false;   // Read-only / Hidden / System / Archive
    bool permissions     = false;   // mode bits, owner and group
    bool setCreated      = false;   // an item's date created can be set
    bool trash           = false;   // deleted items kept to be put back
    bool trashPerVolume  = false;   // ...each volume keeping its own
    bool devices         = false;   // phones and cameras (MTP)
    bool devicesTaken    = false;   // ...and one Filo has opened is no other program's meanwhile (a USB interface has one claim)
    bool taskbarPerWindow = false;  // a job's progress on each window's own button
    bool jumpList        = false;   // the taskbar button has a menu of folders to fill (bridge_os.h jump_list)
    bool caseSensitive   = false;   // names differing only by case are different items (the usual volume's rule)
    bool textRender      = false;   // a choice of who draws the letters (DirectWrite, ClearType, GDI)
    bool watchModes      = false;   // a choice of how a folder is followed (a handle, the drive's root, the change journal)
    bool openWith        = false;   // Filo's own menu lists the programs that open an item (src/openwith.h)
    bool systemItems     = false;   // some items are the system's own, out of sight unless asked for (a setting; none on Linux)
    bool codePages       = false;   // the computer has a code page of its own, for names written before UTF-8 (a choice for old zips)
    bool dilDrops        = false;   // drops come through DIL's DropArea, drags go out by its host (no drop target of Filo's own)
};
const Caps& caps();

// ---- this system's words ----------------------------------------------------------
// What the things Filo's texts name are called here. A text says "{bin}",
// "{system}", "{system's}", "{files}", "{computer}", "{drive}" or "{drives}" and worded() puts the
// word in: on Windows the text as it always read. Mirrored into the .dil files'
// `Words` global by src/bridge.cpp. (A text only shown with a capability that
// one system has -- the shell's menu, its engine -- names that system outright.)
struct Words
{
    const char* bin      = "";   // "Recycle Bin" / "Trash"
    const char* system   = "";   // "Windows" / "Linux" / "macOS"
    const char* systems  = "";   // "Windows'" / "Linux's" / "macOS's"
    const char* files    = "";   // the system's file manager: "Explorer" / "the file manager" / "the Finder"
    const char* computer = "";   // the tree's first section (src/places.h heading()): "This PC" / "Computer" / "Locations"
    const char* drive    = "";   // what a root is ("{drive}"): "drive" / "volume"
    const char* drives   = "";   // "{drives}": "drives" / "volumes"
    const char* bar      = "";   // "{bar}": where a job's progress shows beside Filo's windows: "taskbar button" / "launcher icon" / "Dock icon"
    const char* barHint  = "";   // "{bar hint}": that setting's hint (DIL's taskbar_progress says what each system draws)
    const char* wheel    = "";   // "{wheel follows}": what "Mouse wheel speed"'s first choice follows here (bridge_os.h follow_wheel())
    const char* kept     = "";   // the About page: where Filo's files are when they are not beside the program
    const char* upElse   = "";   // "{up else}": where Up from a root goes without the Overview ("" where there is nowhere)
    const char* trashRow = "";   // "{trash row}": what the tree's first section's hint adds where the bin is its last row ("" elsewhere)
    const char* binNames = "";   // what a command also offered inside the bin is given there (the commands editor's switch)
    const char* ownIcons = "";   // "{own icons}": the files that carry their own picture ("Read from each ...")
    const char* hidden   = "";   // "{hidden items}": what a hidden item is here
    const char* network  = "";   // "{network places}": what a place read over the network is called
    const char* devicesTaken = ""; // "{devices taken}": what the Devices section's hint adds where Filo has a device to itself ("" elsewhere)
};
const Words& words();

// What is built into Filo on this system alone, with its licence, for the
// About page (src/about.cpp lists what every system's Filo has): none on
// Windows. `mit`: `text` is the copyright lines, and the MIT License's usual
// terms follow them; else `text` is the whole notice.
struct Notice
{
    const char* label = "";
    const char* text  = "";
    bool        mit   = false;
};
const Notice* notices(int& count);

// The Font setting's nine fonts here (ui.font; the tenth choice is "Another,
// named below"): what each is called in the list, '|' between them ("{fonts}"),
// the family DIL is asked for (the first empty: the system's own), and what
// "Another font" takes ("{font other}").
struct Fonts
{
    const char* names       = "";
    const char* families[9] = {};
    const char* other       = "";
};
const Fonts& fonts();

inline std::string worded(const char* text)
{
    if (!text)
        return std::string();
    if (!strchr(text, '{'))
        return text;
    const Words& w = words();
    const struct
    {
        const char* mark;
        const char* word;
    } marks[] = { { "{bin}", w.bin },
                  { "{system}", w.system },
                  { "{system's}", w.systems },
                  { "{files}", w.files },
                  { "{computer}", w.computer },
                  { "{drive}", w.drive },
                  { "{drives}", w.drives },
                  { "{wheel follows}", w.wheel },
                  { "{bar}", w.bar },
                  { "{bar hint}", w.barHint },
                  { "{up else}", w.upElse },
                  { "{trash row}", w.trashRow },
                  { "{devices taken}", w.devicesTaken },
                  { "{own icons}", w.ownIcons },
                  { "{hidden items}", w.hidden },
                  { "{network places}", w.network },
                  { "{fonts}", fonts().names },
                  { "{font other}", fonts().other } };
    std::string out;
    for (const char* p = text; *p;) {
        bool put = false;
        if (*p == '{')
            for (const auto& m : marks) {
                const size_t n = strlen(m.mark);
                if (strncmp(p, m.mark, n) == 0) {
                    out += m.word;
                    p   += n;
                    put  = true;
                    break;
                }
            }
        if (!put)
            out += *p++;
    }
    return out;
}
inline std::string worded(const std::string& text) { return worded(text.c_str()); }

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
const unsigned kReadSequential    = 1;   // read ahead: a big file taken front to back
const unsigned kReadNoShareWrite  = 2;
const unsigned kReadNoShareDelete = 4;   // ...nor may another program delete or rename it meanwhile (File::open_read)
bool read_file(const PathStr& path, std::string& out, int64_t limit, unsigned flags = 0, uint32_t* error = nullptr,
               bool* whole = nullptr);

// The system's error for what this thread asked last and was refused.
uint32_t last_error();

// What `path` is: its attributes (kAttrNone when there is no such item, with
// last_error() saying why), or all of `Info` (times in FILETIME ticks, UTC).
struct Info
{
    uint32_t attrs = 0;
    int64_t  size  = 0;
    int64_t  ctime = 0, atime = 0, mtime = 0;
    // Where caps().permissions: who may do what with it (the nine bits and
    // the three above them, 07777), and whose it is. 0 elsewhere.
    uint32_t mode = 0, uid = 0, gid = 0;
};
// Where caps().permissions: a user's and a group's name for its number (the
// number written out when it has none), and the number for a name (or for a
// number written out). False for a name nobody has.
std::string user_name(uint32_t uid);
std::string group_name(uint32_t gid);
// ...and an item's mode set (what a link names: a link has none of its own).
bool        set_mode(const PathStr& path, uint32_t mode);
// ...and a link made at `path` that names `target` (as written: nothing is
// asked of what it names). False where it could not be made, or where there
// are no such links to make (last_error() says).
bool        make_link(const PathStr& target, const PathStr& path);
bool        user_id(const std::string& name, uint32_t& uid);
bool        group_id(const std::string& name, uint32_t& gid);
uint32_t attrs(const PathStr& path);
bool     stat(const PathStr& path, Info& out);
// The same of what a link names, the link followed (a path that is no link:
// the item itself). Asked without leave to read it. False for a link that
// leads nowhere.
bool     stat_target(const PathStr& path, Info& out);

// A folder's items handed to `each` one at a time, "." and ".." among them
// where the system lists them; `each` returning false ends it. `pattern` is
// the folder with "*" after its separator. 0 when it ran to the folder's end
// or was ended; else the error that stopped it -- before the first item
// (`opened` false: err::not_found for a folder with nothing to give) or part
// way (a share gone for a moment). The item's strings live for the call only.
struct DirItem
{
    const Char* name;
    const Char* short_name;   // its 8.3 name ("" for none), with kListShortNames
    uint32_t    attrs;
    int64_t     size;
    int64_t     ctime, mtime;
    bool        link;         // a link or junction: what it names is elsewhere (not a cloud placeholder)
};
const unsigned kListShortNames = 1;
const unsigned kListFolders    = 2;   // folders are all that is wanted: a hint, files may still come
uint32_t list_dir(const PathStr& pattern, unsigned flags, const std::function<bool(const DirItem&)>& each,
                  bool* opened = nullptr);

// The item `path` names, by its own name as the disk spells it (the case it
// was made with), where names are found whatever their case. A link is not
// followed. False when there is no such item.
bool spelled_name(const PathStr& path, PathStr& name);

// The same listing held open and asked an item at a time, for a walk that
// keeps a folder open while it is in another under it. open(): false when
// there is nothing to give, error() saying why (err::not_found for a folder
// that lists nothing at all). next(): false at the folder's end (error() 0) or
// where the listing stopped (error()); the item's strings live until the next
// call on this Dir.
class Dir
{
public:
    Dir() = default;
    ~Dir() { close(); }
    Dir(Dir&& o) noexcept : s_(o.s_), error_(o.error_) { o.s_ = nullptr; }
    Dir& operator=(Dir&& o) noexcept
    {
        if (this != &o) {
            close();
            s_     = o.s_;
            error_ = o.error_;
            o.s_   = nullptr;
        }
        return *this;
    }
    Dir(const Dir&)            = delete;
    Dir& operator=(const Dir&) = delete;

    bool     open(const PathStr& pattern, unsigned flags = 0);   // kListShortNames, kListFolders
    bool     next(DirItem& out);
    uint32_t error() const { return error_; }
    void     close();

private:
    struct State;
    State*   s_     = nullptr;
    uint32_t error_ = 0;
};

// A file held open. Reading shares everything with other programs (a file
// being written, or renamed over, still opens). A failure leaves last_error().
class File
{
public:
    File() = default;
    ~File() { close(); }
    File(File&& o) noexcept : h_(o.h_) { o.h_ = none(); }
    File& operator=(File&& o) noexcept
    {
        if (this != &o) {
            close();
            h_   = o.h_;
            o.h_ = none();
        }
        return *this;
    }
    File(const File&)            = delete;
    File& operator=(const File&) = delete;

    bool open_read(const PathStr& path, unsigned flags = 0);   // kReadSequential, kReadNoShareWrite
    // To add at its end, others reading meanwhile: made new (`fresh`: refused
    // when it is there) or one that is there. To write from its start, alone:
    // made, or emptied when it is there.
    // (`fresh` there too: refused, err::file_exists, when it is there.)
    bool open_append(const PathStr& path, bool fresh);
    bool open_write(const PathStr& path, bool fresh = false);
    bool ok() const { return h_ != none(); }
    void close();
    // What the open file is: its size and times as they are now; its size alone.
    bool info(Info& out) const;
    bool size(int64_t& out) const;
    // Up to `len` bytes from where the last read ended; `got` 0 at the end.
    bool read(void* buf, uint32_t len, uint32_t& got);
    // All of `len` bytes written (false for fewer); what was written put on the disk.
    bool write(const void* buf, uint32_t len);
    bool flush();
    // At a place of the caller's choosing, `at` bytes from the start: up to
    // `len` bytes read (`got` 0, or false with err::end_of_file, past the
    // end), or written (`put` how many went in). The file's own place for
    // read() and write() is not to be counted on after these.
    bool read_at(uint64_t at, void* buf, uint32_t len, uint32_t& got);
    bool write_at(uint64_t at, const void* buf, uint32_t len, uint32_t& put);
    // The file cut (or grown) to `size` bytes; its date written set (FILETIME ticks).
    bool truncate(uint64_t size);
    bool set_mtime(int64_t ticks);

    void* native() const { return h_; }   // the system's own handle
    // A handle the system gave by another way (open_temp_file()), held and
    // closed as this file from here on; what was open is closed first.
    void adopt(void* native)
    {
        close();
        h_ = native;
    }

private:
    static void* none() { return (void*)(intptr_t)-1; }
    void*        h_ = none();
};
void set_last_error(uint32_t e);

// `from` put in place of `to` (which may be there); `from` copied to `to`
// (written over unless `keep`); `text` added at the end of `path`, made when
// missing, in one write (whole lines, even from two programs at once).
bool replace_file(const PathStr& from, const PathStr& to, bool through = false);   // `through`: on the disk before it returns
// The plain calls, by path (a link is followed as the system follows one):
// a file deleted, a folder made, an empty folder removed, an item renamed (not
// over another). False with last_error().
bool remove_file(const PathStr& path);
bool make_dir(const PathStr& path);
bool remove_dir(const PathStr& path);
bool rename(const PathStr& from, const PathStr& to);
bool copy_file(const PathStr& from, const PathStr& to, bool keep = false);
bool append_file(const PathStr& path, const std::string& text);
// `text` (UTF-8) said where the program was started from: its standard output,
// or -- a program with windows has none on Windows -- the console of the
// program that started it, when there is one. Nowhere to say it: not said.
void say_out(const std::string& text);

// What the system says of an error number, in its own words and the user's
// language, with nothing after its last letter or stop ("error 1234" when it
// has no words for it). error_words(): the same, "" when it has none.
PathStr error_text(uint32_t code);
PathStr error_words(uint32_t code);

// A variable of the environment this program was started in: whether it is
// there with anything in it, and what it holds ("" for none).
bool    env_set(const Char* name);
PathStr env(const Char* name);
// The variables written in `s` as the system writes them ("%TEMP%\x") put in;
// `s` is left as it is when the system cannot.
void expand_env(PathStr& s);

// What kind of drive a root ("E:\") is (GetDriveType's numbers).
const uint32_t kDriveUnknown   = 0;
const uint32_t kDriveNone      = 1;   // no such root
const uint32_t kDriveRemovable = 2;
const uint32_t kDriveFixed     = 3;
const uint32_t kDriveRemote    = 4;   // a share's letter
const uint32_t kDriveDisc      = 5;
const uint32_t kDriveRam       = 6;
uint32_t drive_type(const PathStr& root);

// A number that moves whenever anything is put on the clipboard.
uint32_t clip_serial();

// An item's attributes set by its path (a link is followed: its target's).
bool set_attrs(const PathStr& path, uint32_t attrs);

// A name written before names were Unicode (a zip entry's without its UTF-8
// mark): read by this computer's own old code page (`system_page`, as its
// file manager reads them), or by code page 437, the first PC's.
PathStr dos_text(const char* s, bool system_page);

// `p` with its "." and ".." parts worked out ("C:\a\..\b" is "C:\b"); "" when
// the system cannot say.
PathStr full_path(const PathStr& p);

void sleep_ms(unsigned ms);

// A moment as a calendar shows it.
struct DateTime
{
    int year = 0, month = 0, day = 0;   // month 1..12
    int hour = 0, minute = 0, second = 0, ms = 0;
    int weekday = 0;                    // 0 Sunday
};
DateTime local_now();
// FILETIME ticks (UTC) as the local time it was on that date, by the time
// zone's rules for that year, and back. False when it cannot be turned.
bool utc_to_local(int64_t ticks, DateTime& local);
bool local_to_utc(const DateTime& local, int64_t& ticks);
// A moment written as UTC, in FILETIME ticks. False for a date there is none of.
bool utc_ticks(const DateTime& utc, int64_t& ticks);
// A local moment as the user's settings write a short date and a time without
// seconds, a space between ("26/12/2026 14:05"). False when the system cannot.
bool short_date_time(const DateTime& local, std::string& out);

// `s` in upper / lower case, as the system folds its own names (no locale).
void upper(PathStr& s);
void lower(PathStr& s);
// `s` as names are told apart, for a key to look a path up by: in upper case
// (name_key) or lower (name_key_low: what session.json has always held) where
// the system finds a name whatever its case, as it is where it does not.
void name_key(PathStr& s);
void name_key_low(PathStr& s);
// One letter in upper case; whether it is a letter or a digit.
Char upper_char(Char c);
bool is_alnum(Char c);
// The same text, case aside, compared by code unit as the system compares names.
bool same_text(const PathStr& a, const PathStr& b);
bool same_text(const Char* a, int na, const Char* b, int nb);
// `dir` is where a file system of the kernel's own is put into the tree --
// /proc, /sys, /dev and their like on Linux: what is in it is no file on any
// disk (one there says it is as large as all memory), so the folder sizes'
// walk and a watch of everything under a folder do not go into it. A folder
// in it shown by itself is read as any other. Never one on Windows or a Mac.
#if defined(__linux__)
bool kernel_tree(const PathStr& dir);
#else
inline bool kernel_tree(const PathStr&) { return false; }
#endif

// The same extension or word, case aside on every system (".ZIP" is a zip
// where "A" and "a" are two files, too).
bool same_ext(const Char* a, int na, const Char* b, int nb);

// Milliseconds since the system started; this process's id; now, in FILETIME
// ticks (UTC).
uint64_t ticks_ms();
uint32_t pid();
int64_t  now_ticks();
// The system's finest counter, in its own unit: for telling moments apart.
uint64_t fine_ticks();

// This program's own file, whole ("" when it cannot be said).
PathStr exe_path();

// The user's folders. "" when the system has none.
enum class Folder { Desktop, Documents, Downloads, Pictures, Music, Videos, Home, Settings };
enum class Known { AsNamed, Checked, Made };   // not looked for on the disk; as the system gives it; made if missing
PathStr known_folder(Folder which, Known how = Known::AsNamed);

// Where Filo keeps its own files (src/config.cpp folder_now()).
// portable_folder(): the folder a settings.json makes a portable Filo's --
// the program's own (`exe_folder`); beside the AppImage for one; "" where
// there is no such thing (inside a Mac's bundle a file breaks its signature).
// settings_leaf(): the folder under known_folder(Settings) otherwise, given
// the program's folder as one name (`flat`): one a program on Windows
// ("Filo\<flat>"), one a user elsewhere ("filo", "Filo").
PathStr portable_folder(const PathStr& exe_folder);
PathStr settings_leaf(const PathStr& flat);

// A screen's work area (without the taskbar or a dock), in pixels: the screen
// the pointer is on, and the one nearest a rectangle. False when not known.
struct Rect
{
    int left = 0, top = 0, right = 0, bottom = 0;
};
bool work_area_at_pointer(Rect& out);
bool work_area_near(const Rect& of, Rect& out);

// The roots there are to browse from: the drives ("C:\") on Windows.
std::vector<PathStr> drive_roots();

// `path` is on another computer, by its own text and its drive's kind (a
// share, a share's letter): where every file opened is a round trip. Never
// said where a share is mounted into the one tree.
inline bool on_share(const PathStr& path)
{
    if (!kDrivePaths)
        return false;
    if (path.compare(0, 2, FX_T("\\\\")) == 0)
        return true;
    return path.size() >= 3 && path[1] == FX_T(':') && drive_type(path.substr(0, 3)) == kDriveRemote;
}

// What the volume `path` is on can do (FILE_FILE_COMPRESSION, FILE_SUPPORTS_ENCRYPTION, ...:
// GetVolumeInformation's flags); 0 when it cannot be asked.
uint32_t volume_flags(const PathStr& path);
const uint32_t kVolCompression = 0x00000010;   // FILE_FILE_COMPRESSION: a file can be compressed by itself
const uint32_t kVolEncryption  = 0x00020000;   // FILE_SUPPORTS_ENCRYPTION

// For the About page: the system's name and version ("Windows 11 Pro 25H2
// (build 26300.1234)"), and the memory this process holds, in bytes (false
// when it cannot be asked).
std::string system_text();
bool        memory_use(uint64_t& priv, uint64_t& resident);

} // namespace os

} // namespace fx

// The small OS helper on Windows -- see src/os.h. Each function is the block
// the modules had written out themselves, call for call.

#include "src/os.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#include <shlobj.h>

#include <vector>

namespace fx {
namespace os {

// The names in os.h are the system's own numbers.
static_assert(kAttrReadOnly == FILE_ATTRIBUTE_READONLY && kAttrHidden == FILE_ATTRIBUTE_HIDDEN &&
              kAttrSystem == FILE_ATTRIBUTE_SYSTEM && kAttrDir == FILE_ATTRIBUTE_DIRECTORY &&
              kAttrArchive == FILE_ATTRIBUTE_ARCHIVE && kAttrLink == FILE_ATTRIBUTE_REPARSE_POINT &&
              kAttrCompressed == FILE_ATTRIBUTE_COMPRESSED && kAttrOffline == FILE_ATTRIBUTE_OFFLINE &&
              kAttrEncrypted == FILE_ATTRIBUTE_ENCRYPTED && kAttrNone == INVALID_FILE_ATTRIBUTES,
              "os.h: the attribute names");
static_assert(err::not_found == ERROR_FILE_NOT_FOUND && err::path_not_found == ERROR_PATH_NOT_FOUND &&
              err::access_denied == ERROR_ACCESS_DENIED && err::not_same_device == ERROR_NOT_SAME_DEVICE &&
              err::write_protect == ERROR_WRITE_PROTECT && err::not_ready == ERROR_NOT_READY &&
              err::in_use == ERROR_SHARING_VIOLATION && err::not_supported == ERROR_NOT_SUPPORTED &&
              err::file_exists == ERROR_FILE_EXISTS && err::bad_parameter == ERROR_INVALID_PARAMETER &&
              err::disk_full == ERROR_DISK_FULL && err::bad_name == ERROR_INVALID_NAME &&
              err::not_empty == ERROR_DIR_NOT_EMPTY && err::exists == ERROR_ALREADY_EXISTS &&
              err::name_too_long == ERROR_FILENAME_EXCED_RANGE && err::aborted == ERROR_OPERATION_ABORTED &&
              err::cancelled == ERROR_CANCELLED,
              "os.h: the error names");
static_assert(kAttrNormal == FILE_ATTRIBUTE_NORMAL && kAttrTemporary == FILE_ATTRIBUTE_TEMPORARY &&
              kAttrNotIndexed == FILE_ATTRIBUTE_NOT_CONTENT_INDEXED && kAttrPinned == FILE_ATTRIBUTE_PINNED &&
              kAttrUnpinned == FILE_ATTRIBUTE_UNPINNED,
              "os.h: the attribute names");
static_assert(err::none == ERROR_SUCCESS && err::bad_function == ERROR_INVALID_FUNCTION && err::bad_drive == ERROR_INVALID_DRIVE &&
              err::no_more == ERROR_NO_MORE_FILES && err::failure == ERROR_GEN_FAILURE && err::end_of_file == ERROR_HANDLE_EOF &&
              err::handle_full == ERROR_HANDLE_DISK_FULL && err::bad_net_path == ERROR_BAD_NETPATH &&
              err::no_device == ERROR_DEV_NOT_EXIST && err::net_error == ERROR_UNEXP_NET_ERR &&
              err::net_name_gone == ERROR_NETNAME_DELETED && err::bad_net_name == ERROR_BAD_NET_NAME &&
              err::bad_path == ERROR_BAD_PATHNAME && err::busy == ERROR_BUSY && err::more_data == ERROR_MORE_DATA &&
              err::no_more_items == ERROR_NO_MORE_ITEMS && err::not_a_folder == ERROR_DIRECTORY &&
              err::pending == ERROR_IO_PENDING && err::unplugged == ERROR_DEVICE_NOT_CONNECTED &&
              err::net_unreachable == ERROR_NETWORK_UNREACHABLE && err::over_quota == ERROR_DISK_QUOTA_EXCEEDED,
              "os.h: the error names");

bool read_file(const PathStr& path, std::string& out, int64_t limit, unsigned flags, uint32_t* error, bool* whole)
{
    out.clear();
    if (whole)
        *whole = false;
    HANDLE h = ::CreateFileW(path.c_str(), GENERIC_READ,
                             FILE_SHARE_READ | ((flags & kReadNoShareWrite) ? 0u : FILE_SHARE_WRITE) | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, (flags & kReadSequential) ? FILE_FLAG_SEQUENTIAL_SCAN : 0u, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error)
            *error = ::GetLastError();
        return false;
    }
    LARGE_INTEGER size{};
    bool          read_ok = ::GetFileSizeEx(h, &size) != 0;
    if (read_ok && size.QuadPart > 0 && size.QuadPart < limit) {
        out.resize((size_t)size.QuadPart);
        DWORD got = 0;
        if (!::ReadFile(h, &out[0], (DWORD)out.size(), &got, nullptr))
            got = 0;
        read_ok = got == out.size();
        out.resize(got);
    }
    ::CloseHandle(h);
    if (whole)
        *whole = read_ok;
    return true;
}

const Caps& caps()
{
    static const Caps c = [] {
        Caps w;
        w.shellMenu = w.shellProperties = w.shellPlaces = w.shellEngine = true;
        w.driveLetters = w.networkShares = w.shortNames = true;
        w.compression = w.encryption = w.cloudPin = true;
        w.attributes       = true;
        w.permissions      = false;
        w.setCreated       = true;
        w.trash = w.trashPerVolume = true;
        w.devices          = true;
        w.taskbarPerWindow = true;
        w.jumpList         = true;
        w.caseSensitive    = false;
        w.textRender       = true;
        w.watchModes       = true;
        w.codePages        = true;
        w.systemItems      = true;
        return w;
    }();
    return c;
}

const Words& words()
{
    static const Words w = [] {
        Words t;
        t.bin      = "Recycle Bin";
        t.system   = "Windows";
        t.systems  = "Windows'";
        t.files    = "Explorer";
        t.computer = "This PC";
        t.drive    = "drive";
        t.drives   = "drives";
        t.bar      = "taskbar button";
        t.barHint  = "The taskbar button of the window an operation was started from shows how far it is: green as it goes, yellow while it is paused or asks about a name, red when it failed (until it is dismissed). While Filo's progress window is open, its own button shows it. Not for operations shown in Windows' progress window.";
        t.wheel    = "as many rows as Windows' mouse settings say (\"lines to scroll at a time\"; a page when set to one screen), as Explorer does";
        t.kept     = "In your Roaming application data. A settings.json put beside the program makes a portable copy.";
        t.upElse   = " (else to Windows' This PC)";
        t.binNames = "gets the bin's own file names";
        t.ownIcons = ".exe, .lnk and .ico";
        t.hidden   = "Files and folders with the Hidden attribute";
        t.network  = "Shares and mapped drives";
        return t;
    }();
    return w;
}

// (src/os.h Notice: nothing is built into Filo here that is not on every system.)
const Notice* notices(int& count)
{
    count = 0;
    return nullptr;
}

const Fonts& fonts()
{
    static const Fonts f = { "Windows' own (Segoe UI Variable)|Segoe UI|Arial|Calibri|Verdana|Tahoma|Bahnschrift|Consolas|Cascadia Mono",
                             { "", "Segoe UI", "Arial", "Calibri", "Verdana", "Tahoma", "Bahnschrift", "Consolas", "CascadiaMono" },
                             "the font's name as its file in C:\\Windows\\Fonts is called, without .ttf (\"georgia\", \"candara\")" };
    return f;
}

uint32_t last_error() { return ::GetLastError(); }
void     set_last_error(uint32_t e) { ::SetLastError(e); }

// (os::File's "no file" is INVALID_HANDLE_VALUE: (HANDLE)-1.)

bool File::open_read(const PathStr& path, unsigned flags)
{
    close();
    h_ = ::CreateFileW(path.c_str(), GENERIC_READ,
                       FILE_SHARE_READ | ((flags & kReadNoShareWrite) ? 0u : FILE_SHARE_WRITE) |
                           ((flags & kReadNoShareDelete) ? 0u : FILE_SHARE_DELETE),
                       nullptr, OPEN_EXISTING, (flags & kReadSequential) ? FILE_FLAG_SEQUENTIAL_SCAN : 0u, nullptr);
    return ok();
}

bool File::open_append(const PathStr& path, bool fresh)
{
    close();
    h_ = ::CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, fresh ? CREATE_NEW : OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
    return ok();
}

bool File::open_write(const PathStr& path, bool fresh)
{
    close();
    h_ = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, fresh ? CREATE_NEW : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                       nullptr);
    return ok();
}

// (A handle opened without FILE_FLAG_OVERLAPPED takes the place to read or
// write at from an OVERLAPPED all the same, and waits for it.)
bool File::read_at(uint64_t at, void* buf, uint32_t len, uint32_t& got)
{
    OVERLAPPED o{};
    o.Offset     = (DWORD)at;
    o.OffsetHigh = (DWORD)(at >> 32);
    DWORD      n  = 0;
    const bool ok = ::ReadFile((HANDLE)h_, buf, len, &n, &o) != FALSE;
    got = n;
    return ok;
}

bool File::write_at(uint64_t at, const void* buf, uint32_t len, uint32_t& put)
{
    OVERLAPPED o{};
    o.Offset     = (DWORD)at;
    o.OffsetHigh = (DWORD)(at >> 32);
    DWORD      n  = 0;
    const bool ok = ::WriteFile((HANDLE)h_, buf, len, &n, &o) != FALSE;
    put = n;
    return ok;
}

bool File::truncate(uint64_t size)
{
    LARGE_INTEGER end;
    end.QuadPart = (LONGLONG)size;
    return ::SetFilePointerEx((HANDLE)h_, end, nullptr, FILE_BEGIN) && ::SetEndOfFile((HANDLE)h_);
}

bool File::set_mtime(int64_t ticks)
{
    FILETIME ft;
    ft.dwLowDateTime  = (DWORD)(uint64_t)ticks;
    ft.dwHighDateTime = (DWORD)((uint64_t)ticks >> 32);
    return ::SetFileTime((HANDLE)h_, nullptr, nullptr, &ft) != FALSE;
}

bool File::size(int64_t& out) const
{
    LARGE_INTEGER size{};
    if (!::GetFileSizeEx((HANDLE)h_, &size))
        return false;
    out = size.QuadPart;
    return true;
}

bool File::write(const void* buf, uint32_t len)
{
    DWORD put = 0;
    return ::WriteFile((HANDLE)h_, buf, len, &put, nullptr) && put == len;
}

bool File::flush() { return ::FlushFileBuffers((HANDLE)h_) != FALSE; }

void File::close()
{
    if (ok())
        ::CloseHandle((HANDLE)h_);
    h_ = none();
}

bool File::info(Info& out) const
{
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle((HANDLE)h_, &info))
        return false;
    out.attrs = info.dwFileAttributes;
    out.size  = ((int64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    out.ctime = ((int64_t)info.ftCreationTime.dwHighDateTime << 32) | info.ftCreationTime.dwLowDateTime;
    out.atime = ((int64_t)info.ftLastAccessTime.dwHighDateTime << 32) | info.ftLastAccessTime.dwLowDateTime;
    out.mtime = ((int64_t)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime;
    return true;
}

bool File::read(void* buf, uint32_t len, uint32_t& got)
{
    DWORD n = 0;
    const bool ok = ::ReadFile((HANDLE)h_, buf, len, &n, nullptr) != FALSE;
    got = n;
    return ok;
}

uint32_t attrs(const PathStr& path) { return ::GetFileAttributesW(path.c_str()); }

namespace {
int64_t ticks_of(const FILETIME& t) { return ((int64_t)t.dwHighDateTime << 32) | t.dwLowDateTime; }
FILETIME ft_of(int64_t ticks)
{
    FILETIME t;
    t.dwLowDateTime  = (DWORD)(uint64_t)ticks;
    t.dwHighDateTime = (DWORD)((uint64_t)ticks >> 32);
    return t;
}
DateTime date_of(const SYSTEMTIME& t)
{
    DateTime d;
    d.year = t.wYear, d.month = t.wMonth, d.day = t.wDay;
    d.hour = t.wHour, d.minute = t.wMinute, d.second = t.wSecond, d.ms = t.wMilliseconds;
    d.weekday = t.wDayOfWeek;
    return d;
}
} // namespace

// (Who may do what is an access list here, the shell's own to show and change.)
std::string user_name(uint32_t) { return std::string(); }
std::string group_name(uint32_t) { return std::string(); }
bool        set_mode(const PathStr&, uint32_t) { return false; }
bool        make_link(const PathStr&, const PathStr&)
{
    ::SetLastError(ERROR_NOT_SUPPORTED);
    return false;
}
bool        user_id(const std::string&, uint32_t&) { return false; }
bool        group_id(const std::string&, uint32_t&) { return false; }

bool stat(const PathStr& path, Info& out)
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a))
        return false;
    out.attrs = a.dwFileAttributes;
    out.size  = (int64_t)(((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow);
    out.ctime = ticks_of(a.ftCreationTime);
    out.atime = ticks_of(a.ftLastAccessTime);
    out.mtime = ticks_of(a.ftLastWriteTime);
    return true;
}

uint32_t list_dir(const PathStr& pattern, unsigned flags, const std::function<bool(const DirItem&)>& each, bool* opened)
{
    WIN32_FIND_DATAW f;
    const HANDLE     h = ::FindFirstFileExW(pattern.c_str(), (flags & kListShortNames) ? FindExInfoStandard : FindExInfoBasic, &f,
                                            (flags & kListFolders) ? FindExSearchLimitToDirectories : FindExSearchNameMatch,
                                            nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (opened)
        *opened = h != INVALID_HANDLE_VALUE;
    if (h == INVALID_HANDLE_VALUE)
        return ::GetLastError();
    bool ended = false;
    do {
        DirItem it;
        it.name       = f.cFileName;
        it.short_name = (flags & kListShortNames) ? f.cAlternateFileName : L"";
        it.attrs      = f.dwFileAttributes;
        it.size       = (int64_t)(((uint64_t)f.nFileSizeHigh << 32) | f.nFileSizeLow);
        it.ctime      = ticks_of(f.ftCreationTime);
        it.mtime      = ticks_of(f.ftLastWriteTime);
        it.link       = (f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(f.dwReserved0);
        if (!each(it)) {
            ended = true;
            break;
        }
    } while (::FindNextFileW(h, &f));
    const DWORD e = ended ? ERROR_NO_MORE_FILES : ::GetLastError();
    ::FindClose(h);
    return e == ERROR_NO_MORE_FILES ? 0 : e;
}

bool stat_target(const PathStr& path, Info& out)
{
    const HANDLE h = ::CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    BY_HANDLE_FILE_INFORMATION bi{};
    const bool                 ok = ::GetFileInformationByHandle(h, &bi) != FALSE;
    if (ok) {
        out.attrs = bi.dwFileAttributes;
        out.size  = (int64_t)(((uint64_t)bi.nFileSizeHigh << 32) | bi.nFileSizeLow);
        out.ctime = ticks_of(bi.ftCreationTime);
        out.atime = ticks_of(bi.ftLastAccessTime);
        out.mtime = ticks_of(bi.ftLastWriteTime);
    }
    ::CloseHandle(h);
    return ok;
}

bool spelled_name(const PathStr& path, PathStr& name)
{
    WIN32_FIND_DATAW fd;
    const HANDLE     h = ::FindFirstFileExW(path.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    name = fd.cFileName;
    ::FindClose(h);
    return true;
}

struct Dir::State
{
    HANDLE           h = INVALID_HANDLE_VALUE;
    WIN32_FIND_DATAW f{};
    bool             fresh = true;   // `f` is the one FindFirstFileExW gave, not yet handed out
    bool             shorts = false;
};

bool Dir::open(const PathStr& pattern, unsigned flags)
{
    close();
    State* s  = new State;
    s->shorts = (flags & kListShortNames) != 0;
    s->h      = ::FindFirstFileExW(pattern.c_str(), s->shorts ? FindExInfoStandard : FindExInfoBasic, &s->f,
                                   (flags & kListFolders) ? FindExSearchLimitToDirectories : FindExSearchNameMatch, nullptr,
                                   FIND_FIRST_EX_LARGE_FETCH);
    if (s->h == INVALID_HANDLE_VALUE) {
        error_ = ::GetLastError();
        delete s;
        return false;
    }
    error_ = 0;
    s_     = s;
    return true;
}

bool Dir::next(DirItem& out)
{
    if (!s_)
        return false;
    if (s_->fresh)
        s_->fresh = false;
    else if (!::FindNextFileW(s_->h, &s_->f)) {
        const DWORD e = ::GetLastError();
        error_        = e == ERROR_NO_MORE_FILES ? 0 : e;
        return false;
    }
    const WIN32_FIND_DATAW& f = s_->f;
    out.name       = f.cFileName;
    out.short_name = s_->shorts ? f.cAlternateFileName : L"";
    out.attrs      = f.dwFileAttributes;
    out.size       = (int64_t)(((uint64_t)f.nFileSizeHigh << 32) | f.nFileSizeLow);
    out.ctime      = ticks_of(f.ftCreationTime);
    out.mtime      = ticks_of(f.ftLastWriteTime);
    out.link       = (f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(f.dwReserved0);
    return true;
}

void Dir::close()
{
    if (s_) {
        ::FindClose(s_->h);
        delete s_;
        s_ = nullptr;
    }
}

PathStr error_text(uint32_t code)
{
    wchar_t* text = nullptr;
    ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                     code, 0, (LPWSTR)&text, 0, nullptr);
    std::wstring out = text ? text : L"error " + std::to_wstring(code);
    if (text)
        ::LocalFree(text);
    while (!out.empty() && (out.back() == L'\n' || out.back() == L'\r' || out.back() == L' '))
        out.pop_back();
    return out;
}

// (Of the length the message has: into a fixed 512 letters a longer one
// failed, and only its number was said.)
PathStr error_words(uint32_t code)
{
    wchar_t* buf = nullptr;
    DWORD    n   = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                    nullptr, code, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    while (buf && n > 0 && (buf[n - 1] == L'\r' || buf[n - 1] == L'\n' || buf[n - 1] == L' '))
        --n;
    std::wstring text = buf && n ? std::wstring(buf, n) : std::wstring();
    if (buf)
        ::LocalFree(buf);
    return text;
}

bool env_set(const Char* name) { return ::GetEnvironmentVariableW(name, nullptr, 0) > 0; }

PathStr env(const Char* name)
{
    const DWORD need = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (need <= 1)
        return std::wstring();
    std::wstring out(need, L'\0');
    const DWORD  n = ::GetEnvironmentVariableW(name, &out[0], need);
    out.resize(n < need ? n : 0);
    return out;
}

// (Asked for the size it needs first: one longer than a fixed 4,096 was left
// as typed, %VARS% and all.)
void expand_env(PathStr& s)
{
    const DWORD need = ::ExpandEnvironmentStringsW(s.c_str(), nullptr, 0);
    if (need > 1) {
        std::wstring buf(need, L'\0');
        const DWORD  n = ::ExpandEnvironmentStringsW(s.c_str(), &buf[0], need);
        if (n > 0 && n <= need)
            s.assign(buf.data(), n - 1);
    }
}

static_assert(kDriveUnknown == DRIVE_UNKNOWN && kDriveNone == DRIVE_NO_ROOT_DIR && kDriveRemovable == DRIVE_REMOVABLE &&
              kDriveFixed == DRIVE_FIXED && kDriveRemote == DRIVE_REMOTE && kDriveDisc == DRIVE_CDROM && kDriveRam == DRIVE_RAMDISK,
              "os.h: the drive kinds");

uint32_t drive_type(const PathStr& root) { return ::GetDriveTypeW(root.c_str()); }

uint32_t clip_serial() { return ::GetClipboardSequenceNumber(); }

bool set_attrs(const PathStr& path, uint32_t attrs) { return ::SetFileAttributesW(path.c_str(), attrs) != FALSE; }

bool short_date_time(const DateTime& local, std::string& out)
{
    SYSTEMTIME t{};
    t.wYear = (WORD)local.year, t.wMonth = (WORD)local.month, t.wDay = (WORD)local.day;
    t.wHour = (WORD)local.hour, t.wMinute = (WORD)local.minute, t.wSecond = (WORD)local.second;
    t.wMilliseconds = (WORD)local.ms, t.wDayOfWeek = (WORD)local.weekday;
    wchar_t   d[64], h[64];
    const int nd = ::GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &t, nullptr, d, 64, nullptr);
    const int nt = ::GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &t, nullptr, h, 64);
    if (nd <= 1 || nt <= 1)
        return false;
    auto utf8 = [](const wchar_t* s, int n) {
        const int   m = ::WideCharToMultiByte(CP_UTF8, 0, s, n, nullptr, 0, nullptr, nullptr);
        std::string o((size_t)(m > 0 ? m : 0), '\0');
        if (m > 0)
            ::WideCharToMultiByte(CP_UTF8, 0, s, n, &o[0], m, nullptr, nullptr);
        return o;
    };
    out = utf8(d, nd - 1) + " " + utf8(h, nt - 1);
    return true;
}

PathStr dos_text(const char* s, bool system_page)
{
    const UINT codepage = system_page ? CP_OEMCP : 437;
    const int  n        = ::MultiByteToWideChar(codepage, 0, s, -1, nullptr, 0);
    if (n <= 1)
        return std::wstring();
    std::wstring out((size_t)n - 1, L'\0');
    ::MultiByteToWideChar(codepage, 0, s, -1, &out[0], n);
    return out;
}

bool replace_file(const PathStr& from, const PathStr& to, bool through)
{
    return ::MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | (through ? MOVEFILE_WRITE_THROUGH : 0)) != FALSE;
}

bool remove_file(const PathStr& path) { return ::DeleteFileW(path.c_str()) != FALSE; }
bool make_dir(const PathStr& path) { return ::CreateDirectoryW(path.c_str(), nullptr) != FALSE; }
bool remove_dir(const PathStr& path) { return ::RemoveDirectoryW(path.c_str()) != FALSE; }
bool rename(const PathStr& from, const PathStr& to) { return ::MoveFileW(from.c_str(), to.c_str()) != FALSE; }

bool copy_file(const PathStr& from, const PathStr& to, bool keep)
{
    return ::CopyFileW(from.c_str(), to.c_str(), keep ? TRUE : FALSE) != FALSE;
}

void say_out(const std::string& text)
{
    // Handed a file or a pipe ("filo --version > v.txt"): its bytes, as they are.
    HANDLE out  = ::GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD  mode = 0, n = 0;
    if (out && out != INVALID_HANDLE_VALUE && ::GetFileType(out) != FILE_TYPE_UNKNOWN && !::GetConsoleMode(out, &mode)) {
        ::WriteFile(out, text.data(), (DWORD)text.size(), &n, nullptr);
        return;
    }
    // Else the console Filo was started from, if it was from one (its prompt
    // is back already: a program with windows is not waited for).
    if (!::AttachConsole(ATTACH_PARENT_PROCESS) && ::GetLastError() != ERROR_ACCESS_DENIED)
        return;
    out = ::CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (out == INVALID_HANDLE_VALUE)
        return;
    const std::string  said = "\n" + text;
    std::wstring       wide((size_t)::MultiByteToWideChar(CP_UTF8, 0, said.data(), (int)said.size(), nullptr, 0), L'\0');
    if (!wide.empty())
        ::MultiByteToWideChar(CP_UTF8, 0, said.data(), (int)said.size(), &wide[0], (int)wide.size());
    ::WriteConsoleW(out, wide.data(), (DWORD)wide.size(), &n, nullptr);
    ::CloseHandle(out);
}

bool append_file(const PathStr& path, const std::string& text)
{
    HANDLE h = ::CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD      put = 0;
    const bool ok  = ::WriteFile(h, text.data(), (DWORD)text.size(), &put, nullptr) != FALSE;
    ::CloseHandle(h);
    return ok;
}

// (The size it needs asked first: a 32,768-letter buffer made and zeroed at
// every call was felt where this is asked at every letter typed.)
PathStr full_path(const PathStr& p)
{
    const DWORD need = ::GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (need <= 1)
        return PathStr();
    std::wstring full(need, L'\0');
    const DWORD  n = ::GetFullPathNameW(p.c_str(), need, &full[0], nullptr);
    if (n == 0 || n >= need)
        return PathStr();
    full.resize(n);
    return full;
}

void sleep_ms(unsigned ms) { ::Sleep(ms); }

DateTime local_now()
{
    SYSTEMTIME t{};
    ::GetLocalTime(&t);
    return date_of(t);
}

} // namespace os

// (src/listing.h: the zone's rules for the date's own year.)
bool utc_to_local(const ::_FILETIME& utc, ::_SYSTEMTIME& local);
bool local_to_utc(const ::_SYSTEMTIME& local, ::_FILETIME& utc);

namespace os {

bool utc_to_local(int64_t ticks, DateTime& local)
{
    const FILETIME utc = ft_of(ticks);
    SYSTEMTIME     t{};
    if (!fx::utc_to_local(utc, t))
        return false;
    local = date_of(t);
    return true;
}

bool local_to_utc(const DateTime& local, int64_t& ticks)
{
    SYSTEMTIME t{};
    t.wYear = (WORD)local.year, t.wMonth = (WORD)local.month, t.wDay = (WORD)local.day;
    t.wHour = (WORD)local.hour, t.wMinute = (WORD)local.minute, t.wSecond = (WORD)local.second;
    t.wMilliseconds = (WORD)local.ms;
    FILETIME utc{};
    if (!fx::local_to_utc(t, utc))
        return false;
    ticks = ticks_of(utc);
    return true;
}

bool utc_ticks(const DateTime& utc, int64_t& ticks)
{
    SYSTEMTIME t{};
    t.wYear = (WORD)utc.year, t.wMonth = (WORD)utc.month, t.wDay = (WORD)utc.day;
    t.wHour = (WORD)utc.hour, t.wMinute = (WORD)utc.minute, t.wSecond = (WORD)utc.second;
    t.wMilliseconds = (WORD)utc.ms;
    FILETIME ft{};
    if (!::SystemTimeToFileTime(&t, &ft))
        return false;
    ticks = ticks_of(ft);
    return true;
}

Char upper_char(Char c)
{
    wchar_t one[2] = { c, 0 };
    ::CharUpperW(one);
    return one[0];
}

bool is_alnum(Char c) { return ::IsCharAlphaNumericW(c) != FALSE; }

void upper(PathStr& s)
{
    if (!s.empty())
        ::CharUpperBuffW(&s[0], (DWORD)s.size());
}

void lower(PathStr& s)
{
    if (!s.empty())
        ::CharLowerBuffW(&s[0], (DWORD)s.size());
}

bool same_text(const PathStr& a, const PathStr& b)
{
    return ::CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

bool same_text(const Char* a, int na, const Char* b, int nb)
{
    return ::CompareStringOrdinal(a, na, b, nb, TRUE) == CSTR_EQUAL;
}

bool same_ext(const Char* a, int na, const Char* b, int nb)
{
    return ::CompareStringOrdinal(a, na, b, nb, TRUE) == CSTR_EQUAL;
}

void name_key(PathStr& s)
{
    if (!s.empty())
        ::CharUpperBuffW(&s[0], (DWORD)s.size());
}

void name_key_low(PathStr& s)
{
    if (!s.empty())
        ::CharLowerBuffW(&s[0], (DWORD)s.size());
}

uint64_t ticks_ms() { return ::GetTickCount64(); }

uint64_t fine_ticks()
{
    LARGE_INTEGER t{};
    ::QueryPerformanceCounter(&t);
    return (uint64_t)t.QuadPart;
}
uint32_t pid() { return ::GetCurrentProcessId(); }

int64_t now_ticks()
{
    FILETIME ft{};
    ::GetSystemTimeAsFileTime(&ft);
    return (int64_t)(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
}

// (The longest path Windows has: in a folder past MAX_PATH a shorter buffer
// got the name back cut.)
PathStr exe_path()
{
    std::vector<wchar_t> buf(32768);
    const DWORD          n = ::GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
    return std::wstring(buf.data(), n < buf.size() ? n : 0);
}

PathStr portable_folder(const PathStr& exe_folder) { return exe_folder; }
PathStr settings_leaf(const PathStr& flat) { return L"Filo\\" + flat; }

PathStr known_folder(Folder which, Known how)
{
    const KNOWNFOLDERID* id = nullptr;
    switch (which) {
    case Folder::Desktop: id = &FOLDERID_Desktop; break;
    case Folder::Documents: id = &FOLDERID_Documents; break;
    case Folder::Downloads: id = &FOLDERID_Downloads; break;
    case Folder::Pictures: id = &FOLDERID_Pictures; break;
    case Folder::Music: id = &FOLDERID_Music; break;
    case Folder::Videos: id = &FOLDERID_Videos; break;
    case Folder::Home: id = &FOLDERID_Profile; break;
    case Folder::Settings: id = &FOLDERID_RoamingAppData; break;
    }
    const DWORD flags = how == Known::AsNamed ? KF_FLAG_DONT_VERIFY : how == Known::Made ? KF_FLAG_CREATE : KF_FLAG_DEFAULT;
    PWSTR        raw = nullptr;
    std::wstring out;
    if (id && SUCCEEDED(::SHGetKnownFolderPath(*id, flags, nullptr, &raw)) && raw)
        out = raw;
    ::CoTaskMemFree(raw);
    return out;
}

bool work_area_at_pointer(Rect& out)
{
    POINT at{};
    ::GetCursorPos(&at);
    MONITORINFO mi{ sizeof mi };
    if (!::GetMonitorInfoW(::MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST), &mi))
        return false;
    out = { mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom };
    return true;
}

bool work_area_near(const Rect& of, Rect& out)
{
    const RECT  r = { of.left, of.top, of.right, of.bottom };
    MONITORINFO mi{ sizeof mi };
    if (!::GetMonitorInfoW(::MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi))
        return false;
    out = { mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom };
    return true;
}

std::vector<PathStr> drive_roots()
{
    std::vector<PathStr> out;
    wchar_t              all[512];
    const DWORD          n = ::GetLogicalDriveStringsW(511, all);
    for (const wchar_t* d = all; n > 0 && n < 512 && *d; d += wcslen(d) + 1)
        if (::GetDriveTypeW(d) != DRIVE_NO_ROOT_DIR)
            out.push_back(d);
    return out;
}

// Into the longest buffer: an item past MAX_PATH gave no volume and no flags.
uint32_t volume_flags(const PathStr& path)
{
    DWORD                flags = 0;
    std::vector<wchar_t> root(32768, L'\0');
    if (::GetVolumePathNameW(path.c_str(), root.data(), (DWORD)root.size()))
        ::GetVolumeInformationW(root.data(), nullptr, 0, nullptr, nullptr, &flags, nullptr, 0);
    return flags;
}

namespace {

std::wstring reg_text(const wchar_t* name)
{
    wchar_t buf[256];
    DWORD   size = sizeof buf;
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", name, RRF_RT_REG_SZ, nullptr,
                       buf, &size) != ERROR_SUCCESS)
        return std::wstring();
    return buf;
}

DWORD reg_number(const wchar_t* name)
{
    DWORD v = 0, size = sizeof v;
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", name, RRF_RT_REG_DWORD, nullptr,
                       &v, &size) != ERROR_SUCCESS)
        return 0;
    return v;
}

std::string narrow_text(const std::wstring& s)
{
    if (s.empty())
        return std::string();
    const int   n = ::WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out((size_t)(n > 0 ? n : 0), '\0');
    if (n > 0)
        ::WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

} // namespace

// "Windows 11 Pro 25H2 (build 26300.1234)". The registry's product name still
// says "Windows 10" on Windows 11; the build number tells them apart.
std::string system_text()
{
    std::wstring product = reg_text(L"ProductName");
    const std::wstring build = reg_text(L"CurrentBuildNumber");
    const int          number = build.empty() ? 0 : _wtoi(build.c_str());
    if (number >= 22000) {
        const size_t at = product.find(L"Windows 10");
        if (at != std::wstring::npos)
            product.replace(at, 10, L"Windows 11");
    }
    if (product.empty())
        product = L"Windows";
    std::wstring out = product;
    const std::wstring display = reg_text(L"DisplayVersion");
    if (!display.empty())
        out += L" " + display;
    if (!build.empty()) {
        out += L" (build " + build;
        if (const DWORD ubr = reg_number(L"UBR"))
            out += L"." + std::to_wstring(ubr);
        out += L")";
    }
    return narrow_text(out);
}

bool memory_use(uint64_t& priv, uint64_t& resident)
{
    PROCESS_MEMORY_COUNTERS_EX m{};
    m.cb = sizeof m;
    if (!::GetProcessMemoryInfo(::GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&m, sizeof m))
        return false;
    priv     = m.PrivateUsage;
    resident = m.WorkingSetSize;
    return true;
}

} // namespace os
} // namespace fx

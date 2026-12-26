// The small OS helper on Windows -- see src/os.h. Each function is the block
// the modules had written out themselves, call for call.

#include "src/os.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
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

uint64_t ticks_ms() { return ::GetTickCount64(); }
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

} // namespace os
} // namespace fx

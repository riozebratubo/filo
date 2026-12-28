// The copy engine's primitives on Windows -- see src/fastops_os.h. Moved here
// from src/fastops.cpp as they were (ported there from rustyfiles, MIT License,
// Copyright (c) 2026 Özer Güzel (gelenmedya); the full notice is in fastops.h).

#include "src/fastops_os.h"

#include "src/listing.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace fx {
namespace fastops {
namespace sys {

namespace {

std::wstring upper(std::wstring s)
{
    if (!s.empty())
        ::CharUpperBuffW(&s[0], (DWORD)s.size());
    return s;
}

// "C:\a\b" -> "C:\a", "C:\a" -> "C:\", "\\srv\share\a" -> "\\srv\share".
std::wstring parent_of(const std::wstring& p)
{
    const size_t cut = p.find_last_of(L'\\');
    if (cut == std::wstring::npos)
        return std::wstring();
    if (cut == 2 && p.size() > 3 && p[1] == L':')
        return p.substr(0, 3);
    return p.substr(0, cut);
}

uint64_t ticks(const FILETIME& f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; }

} // namespace

Hr hr_of(uint32_t error) { return HRESULT_FROM_WIN32(error); }

bool job_wide(Hr hr)
{
    switch (HRESULT_CODE(hr)) {
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
    case ERROR_NETNAME_DELETED:
    case ERROR_BAD_NETPATH:
    case ERROR_NETWORK_UNREACHABLE:
    case ERROR_UNEXP_NET_ERR:
    case ERROR_DEV_NOT_EXIST:
    case ERROR_WRITE_PROTECT:
    case ERROR_DISK_QUOTA_EXCEEDED:
    case ERROR_NOT_READY: return HRESULT_FACILITY(hr) == FACILITY_WIN32;
    default: return false;
    }
}

uint32_t attrs_of(const std::wstring& p) { return ::GetFileAttributesW(long_path(p).c_str()); }

bool stat(const std::wstring& p, Seen& s)
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!::GetFileAttributesExW(long_path(p).c_str(), GetFileExInfoStandard, &a))
        return false;
    s.attrs = a.dwFileAttributes;
    s.size  = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    s.time  = ticks(a.ftLastWriteTime);
    s.made  = ticks(a.ftCreationTime);
    return true;
}

namespace {

// What an item is on its volume: the volume and the whole file id --
// FILE_ID_INFO's 128 bits. ReFS (a Dev Drive) ids do not fit in
// BY_HANDLE_FILE_INFORMATION's 64: cut to them, two files could seem one, and
// a Replace was taken for a file onto itself (nothing copied, said done). A
// volume that does not answer FileIdInfo is asked for the 64-bit one (as
// ops.cpp same_item()).
struct FileId
{
    bool                       ok    = false;
    bool                       whole = false;
    FILE_ID_INFO               info{};
    BY_HANDLE_FILE_INFORMATION old{};
};

FileId id_of(const std::wstring& p)
{
    FileId       out;
    const HANDLE h = ::CreateFileW(long_path(p).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return out;
    out.whole = ::GetFileInformationByHandleEx(h, FileIdInfo, &out.info, sizeof out.info) != 0;
    out.ok    = out.whole || ::GetFileInformationByHandle(h, &out.old) != 0;
    ::CloseHandle(h);
    return out;
}

bool same_id(const FileId& x, const FileId& y)
{
    if (!x.ok || !y.ok || x.whole != y.whole)
        return false;   // (one volume answers FileIdInfo and the other does not: not one volume)
    if (x.whole)
        return x.info.VolumeSerialNumber == y.info.VolumeSerialNumber &&
               memcmp(&x.info.FileId, &y.info.FileId, sizeof x.info.FileId) == 0;
    return x.old.dwVolumeSerialNumber == y.old.dwVolumeSerialNumber && x.old.nFileIndexHigh == y.old.nFileIndexHigh &&
           x.old.nFileIndexLow == y.old.nFileIndexLow;
}

} // namespace

// Two paths are one file or folder (volume and file id): Z: and
// \\nas\share, a junction, subst. "Replace" wrote the file over itself, and a
// move then deleted the "original", the only copy.
bool same_file(const std::wstring& a, const std::wstring& b)
{
    const FileId x = id_of(a);
    return x.ok && same_id(x, id_of(b));
}

// An item's own attributes, through a handle opened on the item itself: a
// link is the link. (By path, SetFileAttributesW went to a link's target: a
// read-only link in a Replace's way had its TARGET's flag taken off for good.)
bool set_own_attrs(const std::wstring& p, uint32_t attrs)
{
    const HANDLE h = ::CreateFileW(long_path(p).c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    FILE_BASIC_INFO b{};   // (zero times: left as they are)
    b.FileAttributes = (attrs & kSettable) ? (attrs & kSettable) : FILE_ATTRIBUTE_NORMAL;
    const bool ok    = ::SetFileInformationByHandle(h, FileBasicInfo, &b, sizeof b) != 0;
    ::CloseHandle(h);
    return ok;
}

// The same, by the folders themselves (volume serial and file index): a
// mapped drive, a subst drive or a junction spells one folder two ways, and
// "\\nas\share\a" into "Z:\a\sub" was not seen as a folder into itself.
// `inner` and each folder holding it, up to its root, against `outer`.
bool inside_by_id(const std::wstring& inner, const std::wstring& outer)
{
    // (`outer` asked once, not again at every level up.)
    const FileId out = id_of(outer);
    if (!out.ok)
        return false;
    std::wstring at = inner;
    while (!at.empty()) {
        // ("C:" alone is the drive's current folder: its root is meant.)
        // A share's root ("\\server\share") ends it too: above it is no folder.
        const bool drive = (at.size() == 2 || at.size() == 3) && at[1] == L':';
        const bool share = at.size() > 2 && at[0] == L'\\' && at[1] == L'\\' && std::count(at.begin() + 2, at.end(), L'\\') <= 1;
        const bool root  = drive || share;
        if (drive)
            at = at.substr(0, 2) + L"\\";
        if (same_id(id_of(at), out))
            return true;
        if (root)
            break;
        const std::wstring up = parent_of(at);
        if (up.size() >= at.size())
            break;
        at = up;
    }
    return false;
}

namespace {

// FileDispositionInfoEx (Windows 10 1809+), spelled out: older SDK headers
// leave it out.
const FILE_INFO_BY_HANDLE_CLASS kDispositionEx = (FILE_INFO_BY_HANDLE_CLASS)21;
const ULONG kDispDelete = 0x1, kDispPosix = 0x2, kDispIgnoreReadOnly = 0x10;
struct DispositionEx
{
    ULONG Flags;
};

} // namespace

// A file or an empty folder deleted through a handle of its own, opened on the
// item itself: a link is the link. (By path, clearing a read-only link's flag
// with SetFileAttributesW went to its target: the target was given the link's
// attributes.) Read-only is ignored (1809+), or else taken off the item's own
// handle and put back when it stays. POSIX semantics: the name is gone at
// once even while a scanner or the indexer still holds the file, so its
// folder can go right after.
bool delete_item(const std::wstring& p)
{
    const std::wstring lp    = long_path(p);
    const DWORD        share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const DWORD        flags = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS;
    bool               attrs = true;
    HANDLE h = ::CreateFileW(lp.c_str(), DELETE | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, share, nullptr, OPEN_EXISTING, flags, nullptr);
    if (h == INVALID_HANDLE_VALUE && ::GetLastError() == ERROR_ACCESS_DENIED) {
        attrs = false;   // (allowed to delete it, not to change it)
        h     = ::CreateFileW(lp.c_str(), DELETE, share, nullptr, OPEN_EXISTING, flags, nullptr);
    }
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DispositionEx ex{ kDispDelete | kDispPosix | kDispIgnoreReadOnly };
    if (::SetFileInformationByHandle(h, kDispositionEx, &ex, sizeof ex)) {
        ::CloseHandle(h);
        return true;
    }
    DWORD e = ::GetLastError();
    // Not there (before 1809) or not on this file system (FAT, exFAT, some
    // shares): the plain disposition, a read-only flag taken off first.
    if (e == ERROR_INVALID_PARAMETER || e == ERROR_NOT_SUPPORTED || e == ERROR_INVALID_FUNCTION) {
        FILE_BASIC_INFO b{};
        const bool      ro = attrs && ::GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b) &&
                        (b.FileAttributes & FILE_ATTRIBUTE_READONLY);
        const DWORD     was = b.FileAttributes;
        if (ro) {
            FILE_BASIC_INFO off{};   // (zero times: left as they are)
            off.FileAttributes = (was & ~FILE_ATTRIBUTE_READONLY) ? (was & ~FILE_ATTRIBUTE_READONLY) : FILE_ATTRIBUTE_NORMAL;
            ::SetFileInformationByHandle(h, FileBasicInfo, &off, sizeof off);
        }
        FILE_DISPOSITION_INFO d{ TRUE };
        if (::SetFileInformationByHandle(h, FileDispositionInfo, &d, sizeof d)) {
            ::CloseHandle(h);
            return true;
        }
        e = ::GetLastError();
        if (ro) {
            FILE_BASIC_INFO back{};
            back.FileAttributes = was;
            ::SetFileInformationByHandle(h, FileBasicInfo, &back, sizeof back);
        }
    }
    ::CloseHandle(h);
    ::SetLastError(e);
    return false;
}

namespace {

// A link or junction (a name surrogate: what it names is elsewhere), from a
// listing's reparse tag. Other reparse points -- OneDrive's and other cloud
// placeholders, deduplicated files -- are the files themselves: copied as
// files, not handed to Windows' engine whole.
bool surrogate(DWORD attrs, DWORD tag)
{
    return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(tag);
}

} // namespace

// The same of one path (its own entry listed for its tag). Not told: a link.
bool is_link(const std::wstring& p, uint32_t attrs)
{
    if (!(attrs & FILE_ATTRIBUTE_REPARSE_POINT))
        return false;
    WIN32_FIND_DATAW fd{};
    const HANDLE     h = ::FindFirstFileExW(long_path(p).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE)
        return true;
    ::FindClose(h);
    return surrogate(fd.dwFileAttributes, fd.dwReserved0);
}

// Explorer windows told a folder changed (Filo's own watch sees it anyway).
void notify_dirs(const std::vector<std::wstring>& dirs)
{
    std::unordered_set<std::wstring> told;
    for (const std::wstring& d : dirs)
        if (!d.empty() && told.insert(upper(d)).second)
            ::SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, d.c_str(), nullptr);
}

bool removable(const std::wstring& p)
{
    if (p.size() < 2 || p[1] != L':')
        return false;
    wchar_t root[] = L"X:\\";
    root[0]        = p[0];
    return ::GetDriveTypeW(root) == DRIVE_REMOVABLE;
}

// A name the journal can write and read back (UTF-8): not one with half a
// surrogate pair, which NTFS allows and UTF-8 cannot carry.
bool journal_safe(const wchar_t* s, int n)
{
    return n == 0 || ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, n, nullptr, 0, nullptr, nullptr) > 0;
}

// (CopyFile2's cancel flag: written with InterlockedExchange, read by every
// copy thread and by CopyFile2 itself.)
void raise(volatile long& flag) { ::InterlockedExchange(&flag, 1); }

namespace {

COPYFILE2_MESSAGE_ACTION CALLBACK on_chunk(const COPYFILE2_MESSAGE* m, PVOID p)
{
    const auto& step = *static_cast<const std::function<Next(bool, uint64_t)>*>(p);
    const bool  chunk = m->Type == COPYFILE2_CALLBACK_CHUNK_FINISHED;
    switch (step(chunk, chunk ? (uint64_t)m->Info.ChunkFinished.uliTotalBytesTransferred.QuadPart : 0)) {
    case Next::Cancel: return COPYFILE2_PROGRESS_CANCEL;
    // Filo is ending: stopped, not cancelled -- a restartable copy keeps what
    // it has for the next start.
    case Next::Stop: return COPYFILE2_PROGRESS_STOP;
    default: return COPYFILE2_PROGRESS_CONTINUE;
    }
}

} // namespace

// Buffered, as Explorer: rustyfiles measured unbuffered writes of big files
// twice as slow (1 GB: 755 ms against Windows' 348; buffered 285 against 265).
Hr copy_file(const std::wstring& src, const std::wstring& dst, bool fresh, bool restartable, volatile long* stop,
             const std::function<Next(bool chunk, uint64_t transferred)>& step)
{
    COPYFILE2_EXTENDED_PARAMETERS p{};
    p.dwSize      = sizeof p;
    p.dwCopyFlags = fresh ? COPY_FILE_FAIL_IF_EXISTS : 0;
    if (restartable)
        p.dwCopyFlags |= COPY_FILE_RESTARTABLE;
    p.pfCancel           = (BOOL*)(LONG*)stop;   // (BOOL and LONG: one 32-bit int)
    p.pProgressRoutine   = on_chunk;
    p.pvCallbackContext  = (PVOID)&step;
    return ::CopyFile2(long_path(src).c_str(), long_path(dst).c_str(), &p);
}

// `from` over `to` (replacing it when asked), a read-only flag in the way
// cleared for it (and put back when it stays).
Hr move_into_place(const std::wstring& from, const std::wstring& to, bool replace)
{
    const std::wstring f = long_path(from), t = long_path(to);
    const DWORD        flags = replace ? MOVEFILE_REPLACE_EXISTING : 0;
    if (::MoveFileExW(f.c_str(), t.c_str(), flags))
        return S_OK;
    DWORD e = ::GetLastError();
    // (GetFileAttributesW does not follow a link: these are the item's own.
    // Set through the item's own handle too -- by path a link's target's.)
    const DWORD a = replace && e == ERROR_ACCESS_DENIED ? ::GetFileAttributesW(t.c_str()) : INVALID_FILE_ATTRIBUTES;
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY) && set_own_attrs(to, a & ~FILE_ATTRIBUTE_READONLY)) {
        if (::MoveFileExW(f.c_str(), t.c_str(), flags))
            return S_OK;
        e = ::GetLastError();
        set_own_attrs(to, a);
    }
    return HRESULT_FROM_WIN32(e);
}

// (A link's copy is Windows' engine's to make: it takes a privilege.)
bool copies_links() { return false; }

bool sidecar(const std::wstring&, const wchar_t*) { return false; }

// (A folder's attributes are all it has to carry: the engine sets those.)
void carry_folder(const std::wstring&, const std::wstring&) {}

// Same bytes; the copy read past the cache (what the disk holds).
bool same_bytes(const std::wstring& a, const std::wstring& b, const std::function<bool()>& cancelled)
{
    const size_t kChunk = 1u << 20;
    const HANDLE fa     = ::CreateFileW(long_path(a).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (fa == INVALID_HANDLE_VALUE)
        return false;
    const HANDLE fb = ::CreateFileW(long_path(b).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (fb == INVALID_HANDLE_VALUE) {
        ::CloseHandle(fa);
        return false;
    }
    // (Unbuffered reads need a sector-aligned buffer: VirtualAlloc's pages are.)
    uint8_t* bb = (uint8_t*)::VirtualAlloc(nullptr, kChunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    std::vector<uint8_t> ba(kChunk);
    bool same = bb != nullptr;
    while (same && !cancelled()) {
        DWORD n = 0;
        if (!::ReadFile(fb, bb, (DWORD)kChunk, &n, nullptr)) {
            same = false;
            break;
        }
        DWORD m = 0;
        while (m < n) {
            DWORD k = 0;
            if (!::ReadFile(fa, ba.data() + m, n - m, &k, nullptr) || k == 0)
                break;
            m += k;
        }
        if (m != n || memcmp(ba.data(), bb, n) != 0) {
            same = false;
            break;
        }
        if (n < kChunk) {
            DWORD k = 0;   // the copy ended: the original must too
            same = ::ReadFile(fa, ba.data(), 1, &k, nullptr) && k == 0;
            break;
        }
    }
    if (bb)
        ::VirtualFree(bb, 0, MEM_RELEASE);
    ::CloseHandle(fa);
    ::CloseHandle(fb);
    return same;
}

} // namespace sys
} // namespace fastops
} // namespace fx

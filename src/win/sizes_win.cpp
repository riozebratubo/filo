// The kind of drive a folder is on (src/sizes.h drive_kind) on Windows: by the
// drive's type, and for a fixed or removable one by whether seeking costs.

#include "src/sizes.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <atomic>

namespace fx {
namespace sizes {

namespace {

// (The numbers drive_kind() gives: sizes.h.)
enum Kind { Unknown = 0, Ssd, Hdd, Network };

// Each letter's kind once known. Read and written from the frame thread and
// from job threads (an extract asks threads_for() on its own): atomic.
std::atomic<int> g_kinds[26] = {};

Kind seek_kind(wchar_t letter)
{
    wchar_t device[] = L"\\\\.\\X:";
    device[4]        = letter;
    const HANDLE h   = ::CreateFileW(device, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return Hdd;
    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId = StorageDeviceSeekPenaltyProperty;
    q.QueryType  = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR d{};
    DWORD                          got = 0;
    const BOOL ok = ::DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &d, sizeof d, &got, nullptr);
    ::CloseHandle(h);
    // Not known (a volume over several disks, an odd driver): taken as a hard disk.
    return ok && got >= sizeof d && !d.IncursSeekPenalty ? Ssd : Hdd;
}

Kind kind_of(const std::wstring& dir)
{
    if (dir.compare(0, 2, L"\\\\") == 0)
        return Network;
    if (dir.size() < 2 || dir[1] != L':')
        return Unknown;
    wchar_t letter = dir[0];
    if (letter >= L'a' && letter <= L'z')
        letter = (wchar_t)(letter - L'a' + L'A');
    if (letter < L'A' || letter > L'Z')
        return Unknown;
    std::atomic<int>& slot = g_kinds[letter - L'A'];
    const Kind        was  = (Kind)slot.load();
    if (was != Unknown)
        return was;
    wchar_t root[] = L"X:\\";
    root[0]        = letter;
    Kind k;
    switch (::GetDriveTypeW(root)) {
    case DRIVE_REMOTE: k = Network; break;
    case DRIVE_RAMDISK: k = Ssd; break;
    case DRIVE_FIXED:
    case DRIVE_REMOVABLE: k = seek_kind(letter); break;
    case DRIVE_CDROM: k = Hdd; break;
    default: return Unknown;   // not there (yet): asked again next time
    }
    slot.store((int)k);
    return k;
}

} // namespace

int drive_kind(const std::wstring& dir) { return (int)kind_of(dir); }

void drives_changed()
{
    // Asked again when next wanted: a stick in the letter another had.
    for (std::atomic<int>& k : g_kinds)
        k.store((int)Unknown);
}

} // namespace sizes
} // namespace fx

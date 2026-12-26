// Disks under paths -- see disks.h.

#include "src/disks.h"
#include "src/listing.h"
#include "src/mtp.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <winnetwk.h>

#include <mutex>
#include <unordered_map>

namespace fx {
namespace disks {

namespace {

std::mutex                                                    g_lock;
std::unordered_map<std::wstring, std::vector<std::wstring>>   g_by_volume;   // volume root (upper case) -> keys

std::wstring upper(std::wstring s)
{
    if (!s.empty())
        ::CharUpperBuffW(&s[0], (DWORD)s.size());
    return s;
}

// "\\server\share\x" -> "server".
std::wstring server_of(const std::wstring& unc)
{
    size_t at = 2;
    if (unc.compare(0, 8, L"\\\\?\\UNC\\") == 0)
        at = 8;
    const size_t end = unc.find(L'\\', at);
    return upper(unc.substr(at, end == std::wstring::npos ? std::wstring::npos : end - at));
}

// A path without its "\\?\" (or "\\?\UNC\") prefix: GetVolumePathNameW keeps
// the prefix ("\\?\C:\x" -> "\\?\C:\"), which ask() then took for a share
// on a server named "?" -- a local job queued with the network ones.
std::wstring plain(const std::wstring& path)
{
    if (path.compare(0, 8, L"\\\\?\\UNC\\") == 0)
        return L"\\\\" + path.substr(8);
    if (path.compare(0, 4, L"\\\\?\\") == 0 && path.size() >= 6 && path[5] == L':')
        return path.substr(4);
    return path;
}

// A path on a subst drive ("X:\a", X: = C:\work) as the folder it stands for
// ("C:\work\a"): the drive has no volume of its own, so its root "X:\" was
// taken for a disk apart from C: -- a rename move on it was queued and
// counted as a copy, and its jobs ran beside C:'s as if on another disk.
// (Followed a few times: a subst drive of a subst drive.)
std::wstring unsubst(std::wstring path)
{
    for (int hop = 0; hop < 4; ++hop) {
        if (path.size() < 2 || path[1] != L':')
            break;
        const wchar_t drive[3] = { path[0], L':', 0 };
        wchar_t       target[1024] = {};
        if (!::QueryDosDeviceW(drive, target, 1024))
            break;
        // A subst drive's target is "\??\C:\work"; a volume's is "\Device\HarddiskVolume3".
        const std::wstring t = target;
        if (t.compare(0, 4, L"\\??\\") != 0 || t.size() < 6 || t[5] != L':')
            break;
        std::wstring to = t.substr(4);
        while (to.size() > 3 && to.back() == L'\\')
            to.pop_back();
        std::wstring rest = path.substr(2);
        if (!rest.empty() && rest[0] == L'\\' && to.back() == L'\\')
            rest.erase(0, 1);
        else if (!rest.empty() && rest[0] != L'\\' && to.back() != L'\\')
            rest.insert(0, 1, L'\\');   // ("X:a")
        path = to + rest;
    }
    return path;
}

// A mapped network drive's path as its share's ("Z:\a" -> "\\server\share\a"),
// for two paths to be compared: one by its drive, one by the share's name.
std::wstring unmapped(const std::wstring& path)
{
    if (path.size() < 2 || path[1] != L':')
        return path;
    const std::wstring root = path.substr(0, 2) + L"\\";
    if (::GetDriveTypeW(root.c_str()) != DRIVE_REMOTE)
        return path;
    wchar_t remote[1024] = {};
    DWORD   n            = 1024;
    if (::WNetGetConnectionW(path.substr(0, 2).c_str(), remote, &n) != NO_ERROR)
        return path;
    std::wstring share = remote;
    while (!share.empty() && share.back() == L'\\')
        share.pop_back();
    return share + path.substr(2);
}

// The volume root a path is on ("C:\", "D:\mount\", "\\server\share\").
std::wstring root_of(const std::wstring& given)
{
    const std::wstring path = unsubst(plain(given));
    // Through the long form, into the longest buffer: a path past MAX_PATH
    // (deep on a share) gave no volume, and the whole path was taken for its
    // root -- two such paths on one share were "other volumes" (a move counted
    // as a copy, queued apart). The prefix it keeps is taken off again.
    // (The root is never longer than the path it is asked for: sized to it, not
    // 64 KB at every call -- keys_of() is asked for each item of a job.)
    const std::wstring   asked = long_path(path);
    std::vector<wchar_t> buf(asked.size() + 2, L'\0');
    bool                 got = ::GetVolumePathNameW(asked.c_str(), buf.data(), (DWORD)buf.size()) != FALSE;
    if (!got && (::GetLastError() == ERROR_FILENAME_EXCED_RANGE || ::GetLastError() == ERROR_INSUFFICIENT_BUFFER)) {
        buf.assign(32768, L'\0');   // (should it ever be longer after all)
        got = ::GetVolumePathNameW(asked.c_str(), buf.data(), (DWORD)buf.size()) != FALSE;
    }
    if (got)
        return plain(buf.data());
    // Not there (yet): its drive letter, or its share.
    if (path.size() >= 3 && path[1] == L':')
        return path.substr(0, 3);
    return path;
}

std::vector<std::wstring> ask(const std::wstring& root)
{
    std::vector<std::wstring> out;
    if (root.size() >= 2 && root[0] == L'\\' && root[1] == L'\\') {
        out.push_back(L"net:" + server_of(root));
        return out;
    }
    if (root.size() >= 2 && root[1] == L':' && ::GetDriveTypeW(root.substr(0, 3).c_str()) == DRIVE_REMOTE) {
        wchar_t     remote[1024] = {};
        DWORD       n            = 1024;
        std::wstring local = root.substr(0, 2);
        if (::WNetGetConnectionW(local.c_str(), remote, &n) == NO_ERROR)
            out.push_back(L"net:" + server_of(remote));
        else
            out.push_back(L"net:" + upper(local));
        return out;
    }
    wchar_t guid[64] = {};
    if (!::GetVolumeNameForVolumeMountPointW(root.c_str(), guid, 64)) {
        out.push_back(L"vol:" + upper(root));
        return out;
    }
    std::wstring dev = guid;   // "\\?\Volume{...}\" -> without the last '\' it opens the volume
    if (!dev.empty() && dev.back() == L'\\')
        dev.pop_back();
    const HANDLE h = ::CreateFileW(dev.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        union {
            VOLUME_DISK_EXTENTS v;
            BYTE                raw[sizeof(VOLUME_DISK_EXTENTS) + 31 * sizeof(DISK_EXTENT)];
        } buf{};
        DWORD got = 0;
        if (::DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, &buf, sizeof buf, &got, nullptr))
            for (DWORD i = 0; i < buf.v.NumberOfDiskExtents && i < 32; ++i) {
                const std::wstring k = L"disk:" + std::to_wstring(buf.v.Extents[i].DiskNumber);
                bool               have = false;
                for (const std::wstring& o : out)
                    have = have || o == k;
                if (!have)
                    out.push_back(k);
            }
        ::CloseHandle(h);
    }
    if (out.empty())
        out.push_back(L"vol:" + upper(guid));
    return out;
}

} // namespace

std::vector<std::wstring> keys_of(const std::wstring& path)
{
    // A phone or camera is one "disk" (it does one transfer at a time anyway).
    if (mtp::is_mtp(path)) {
        mtp::Where w;
        if (mtp::split(path, w) && !w.device.empty())
            return { L"mtp:" + w.device };
        return {};
    }
    if (path.empty() || path.compare(0, 2, L"::") == 0 || path.compare(0, 6, L"shell:") == 0)
        return {};
    const std::wstring root = upper(root_of(path));
    {
        std::lock_guard<std::mutex> g(g_lock);
        const auto                  it = g_by_volume.find(root);
        if (it != g_by_volume.end())
            return it->second;
    }
    std::vector<std::wstring> keys = ask(root);
    std::lock_guard<std::mutex> g(g_lock);
    g_by_volume[root] = keys;
    return keys;
}

void forget_all()
{
    std::lock_guard<std::mutex> g(g_lock);
    g_by_volume.clear();
}

bool same_volume(const std::wstring& a, const std::wstring& b)
{
    // (A share is one root by either name: its mapped drive or \\server\share.)
    const std::wstring ra = root_of(unmapped(unsubst(plain(a)))), rb = root_of(unmapped(unsubst(plain(b))));
    wchar_t            ga[64] = {}, gb[64] = {};
    if (::GetVolumeNameForVolumeMountPointW(ra.c_str(), ga, 64) && ::GetVolumeNameForVolumeMountPointW(rb.c_str(), gb, 64))
        return ::CompareStringOrdinal(ga, -1, gb, -1, TRUE) == CSTR_EQUAL;
    return ::CompareStringOrdinal(ra.c_str(), -1, rb.c_str(), -1, TRUE) == CSTR_EQUAL;
}

} // namespace disks
} // namespace fx

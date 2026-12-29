// The system's half of the bridge on Windows -- see src/bridge_os.h: the one
// Filo and the window a second one talks to, the notices of drives, devices,
// the clipboard and the bin, a drive asked to go, a server's shares, the
// shell's names and its opening of a file, the windows' order. Each is the
// code src/bridge.cpp had, moved.

#include "src/bridge_os.h"
#include "src/work.h"

#include "src/listing.h"
#include "src/ops.h"
#include "src/tree.h"
#include "src/watch.h"

#include "dil/runtime/dil.h"
#include "dil/render/dil_font.h"
#include "dil/runtime/dil_after.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbt.h>
#include <lm.h>   // NetShareEnum: a server's shares (\\server)
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include "dil/support/dil_desktop_win32.h"

#include <cwchar>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fx {
namespace bridge {
namespace sys {

namespace {

Events                                         g_events;
HWND                                           g_ipc = nullptr;
HANDLE                                         g_one = nullptr;   // the mutex that says a Filo is running
HANDLE                                         g_device_notify = nullptr;   // drives coming and going (ipc_proc)
HANDLE                                         g_wpd_notify    = nullptr;   // phones and cameras coming and going
// A hidden top-level window for what the system only broadcasts: a card or a
// disc put into a reader that was already there (DBT_DEVTYP_VOLUME with
// DBTF_MEDIA) reaches top-level windows, not the message-only g_ipc, nor
// through a device-interface registration (the device did not come or go).
HWND                                           g_media_window = nullptr;
// The Recycle Bin changed (the shell says so, SHChangeNotifyRegister): said
// to the bridge, whose windows showing it read it again.
const UINT                                     kBinChanged = WM_APP + 0x31;
ULONG                                          g_bin_notify = 0;

std::wstring         g_ipc_class = L"FiloIpcWindow";
const wchar_t*       kIpcClass   = L"FiloIpcWindow";
const ULONG_PTR      kIpcOpen  = 0x46584F50;   // 'FXOP': open a window on the path sent

// ---- a drive asked to go ---------------------------------------------------------
//
// "Eject" and "Safely remove" ask every program with a handle on the volume to
// let go (DBT_DEVICEQUERYREMOVE), and so does a volume about to be locked or
// dismounted (chkdsk, format: GUID_IO_VOLUME_LOCK, ..._DISMOUNT) -- but only a
// program that registered for that volume is told. Filo was not: its watches'
// handles (a window's folder, the folder sizes' subtree, the tree's drive
// root) stayed, and Windows said "this device is currently in use". Each local
// drive's volume is registered here; asked to go, every watch on it lets go
// (watch::hold_drive) until it has gone or stays after all. Frame thread.

struct VolumeWatch
{
    HANDLE     vol = INVALID_HANDLE_VALUE;   // the volume itself, no access: what the notices are about
    HDEVNOTIFY reg = nullptr;
};
std::unordered_map<wchar_t, VolumeWatch>      g_volumes;        // by letter ('E')
std::unordered_map<wchar_t, watch::Hold>      g_volume_holds;   // asked to go: its watches let go
std::unordered_map<wchar_t, dil::TimerHandle> g_volume_waits;
// A drive asked to go that neither went nor said it stays within this long is
// taken to have stayed (a notice lost): its watches go back.
const int kVolumeWaitMs = 60000;

// (ioevent.h's, written out: the header only declares them without INITGUID.)
const GUID kVolumeLock           = { 0x50708874, 0xc9af, 0x11d1, { 0x8f, 0xef, 0x00, 0xa0, 0xc9, 0xa0, 0x6d, 0x32 } };
const GUID kVolumeLockFailed     = { 0xae2eed10, 0x0ba8, 0x11d2, { 0x8f, 0xfb, 0x00, 0xa0, 0xc9, 0xa0, 0x6d, 0x32 } };
const GUID kVolumeUnlock         = { 0x9a8c3d68, 0xd0cb, 0x11d1, { 0x8f, 0xef, 0x00, 0xa0, 0xc9, 0xa0, 0x6d, 0x32 } };
const GUID kVolumeDismount       = { 0xd16a55e8, 0x1059, 0x11d2, { 0x8f, 0xfd, 0x00, 0xa0, 0xc9, 0xa0, 0x6d, 0x32 } };
const GUID kVolumeDismountFailed = { 0xe3c5b178, 0x105d, 0x11d2, { 0x8f, 0xfd, 0x00, 0xa0, 0xc9, 0xa0, 0x6d, 0x32 } };
const GUID kVolumeMount          = { 0xb5804878, 0x1a96, 0x11d2, { 0x8f, 0xfd, 0x00, 0xa0, 0xc9, 0xa0, 0x6d, 0x32 } };

// The drive's volume no longer registered; its handle closed.
void unwatch_volume(wchar_t d)
{
    const auto it = g_volumes.find(d);
    if (it == g_volumes.end())
        return;
    if (it->second.reg)
        ::UnregisterDeviceNotification(it->second.reg);
    if (it->second.vol != INVALID_HANDLE_VALUE)
        ::CloseHandle(it->second.vol);
    g_volumes.erase(it);
}

// The drive's volume opened (no access: nothing is read) and registered.
void watch_volume(wchar_t d)
{
    if (!g_ipc || g_volumes.count(d))
        return;
    const wchar_t device[] = { L'\\', L'\\', L'.', L'\\', d, L':', 0 };
    VolumeWatch   v;
    v.vol = ::CreateFileW(device, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (v.vol == INVALID_HANDLE_VALUE)
        return;
    DEV_BROADCAST_HANDLE want{};
    want.dbch_size       = sizeof want;
    want.dbch_devicetype = DBT_DEVTYP_HANDLE;
    want.dbch_handle     = v.vol;
    v.reg                = ::RegisterDeviceNotificationW(g_ipc, &want, DEVICE_NOTIFY_WINDOW_HANDLE);
    if (!v.reg) {
        ::CloseHandle(v.vol);
        return;
    }
    g_volumes[d] = v;
}

// Its watches go back (they open their folders again, or end: the drive went).
// `stays`: it is still there -- registered anew (its handle was closed), and
// the tree's folders on it, which ended, are watched again.

void volume_settled(wchar_t d, bool stays)
{
    const auto w = g_volume_waits.find(d);
    if (w != g_volume_waits.end()) {
        w->second.cancel();
        g_volume_waits.erase(w);
    }
    const bool held = g_volume_holds.erase(d) > 0;   // (the Hold released as it goes)
    unwatch_volume(d);
    if (stays) {
        watch_volume(d);
        if (held) {
            tree::watch_again();
            if (g_events.rewatch)
                g_events.rewatch(d);
        }
    }
}

void volume_wait_arm(wchar_t d);

// A drive asked to go said nothing more for kVolumeWaitMs. Gone: settled so.
// Still there: its volume is opened and registered again and its watches go
// back -- unless it cannot be opened yet (locked: a chkdsk or a format that
// takes longer than the wait). Then the registration made before stays (its
// "unlocked" and "mounted" notices still come through it) and so does the
// hold; looked at again after another wait. It was unregistered first and the
// open then failed: the drive stayed unregistered, and Eject said "in use"
// again until some device came or went.
void volume_wait_over(wchar_t d)
{
    if (!g_volume_holds.count(d))
        return;   // settled by its own notice meanwhile
    if (!(::GetLogicalDrives() & (1u << (d - L'A')))) {
        volume_settled(d, false);
        return;
    }
    const wchar_t device[] = { L'\\', L'\\', L'.', L'\\', d, L':', 0 };
    VolumeWatch   v;
    v.vol = ::CreateFileW(device, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (v.vol == INVALID_HANDLE_VALUE) {
        volume_wait_arm(d);
        return;
    }
    ::CloseHandle(v.vol);   // (it opens: volume_settled() registers it anew)
    volume_settled(d, true);
}

void volume_wait_arm(wchar_t d)
{
    auto& wait = g_volume_waits[d];
    wait.cancel();
    // (Posted: what it calls lets go of this very timer.)
    wait = dil::after(kVolumeWaitMs, [d] { dil::post([d] { volume_wait_over(d); }); });
}

// The drive is asked to go: Filo's handles on it are closed before this
// returns -- the system goes on once every program has answered.
void volume_leaving(wchar_t d)
{
    const auto it = g_volumes.find(d);
    if (it != g_volumes.end() && it->second.vol != INVALID_HANDLE_VALUE) {
        ::CloseHandle(it->second.vol);   // (still registered: what comes of it is told)
        it->second.vol = INVALID_HANDLE_VALUE;
    }
    if (!g_volume_holds.count(d))
        g_volume_holds[d] = watch::hold_drive(d);
    volume_wait_arm(d);
}

// A notice about a registered volume (WM_DEVICECHANGE, DBT_DEVTYP_HANDLE).
void volume_notice(WPARAM what, const DEV_BROADCAST_HANDLE* b)
{
    wchar_t d = 0;
    for (const auto& v : g_volumes)
        if (v.second.reg == b->dbch_hdevnotify)
            d = v.first;
    if (!d)
        return;
    // 1 asked to go, 2 stays, 3 gone.
    int how = 0;
    if (what == DBT_DEVICEQUERYREMOVE)
        how = 1;
    else if (what == DBT_DEVICEQUERYREMOVEFAILED)
        how = 2;
    else if (what == DBT_DEVICEREMOVEPENDING || what == DBT_DEVICEREMOVECOMPLETE)
        how = 3;
    else if (what == DBT_CUSTOMEVENT) {
        const GUID& g = b->dbch_eventguid;
        if (::IsEqualGUID(g, kVolumeLock) || ::IsEqualGUID(g, kVolumeDismount))
            how = 1;
        else if (::IsEqualGUID(g, kVolumeLockFailed) || ::IsEqualGUID(g, kVolumeUnlock) ||
                 ::IsEqualGUID(g, kVolumeDismountFailed) || ::IsEqualGUID(g, kVolumeMount))
            how = 2;
    }
    if (how == 1)
        volume_leaving(d);   // at once: answered when this returns
    else if (how == 2 || how == 3) {
        // (Only one that was asked to go: a mount or an unlock of a volume
        // Filo never let go of is nothing to it.)
        const bool stays = how == 2;
        if (stays && !g_volume_holds.count(d))
            return;
        dil::post([d, stays] { volume_settled(d, stays); });
    }
}

// ---- one Filo for every window ------------------------------------------------

LRESULT CALLBACK ipc_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    // A registered volume asked to go, staying or gone (above).
    if (msg == WM_DEVICECHANGE && lp &&
        (wp == DBT_DEVICEQUERYREMOVE || wp == DBT_DEVICEQUERYREMOVEFAILED || wp == DBT_DEVICEREMOVEPENDING ||
         wp == DBT_DEVICEREMOVECOMPLETE || wp == DBT_CUSTOMEVENT) &&
        ((const DEV_BROADCAST_HDR*)lp)->dbch_devicetype == DBT_DEVTYP_HANDLE) {
        volume_notice(wp, (const DEV_BROADCAST_HANDLE*)lp);
        return TRUE;
    }
    if (msg == WM_CLIPBOARDUPDATE) {
        if (g_events.clipboard)
            g_events.clipboard();
        return 0;
    }
    // A volume came or went (a USB stick, a card, a disk image), a phone or
    // a camera (GUID_DEVINTERFACE_WPD) too.
    if (msg == WM_DEVICECHANGE && (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE)) {
        if (g_events.devices)
            g_events.devices();
        return TRUE;
    }
    if (msg == kBinChanged) {
        LONG             event = 0;
        PIDLIST_ABSOLUTE* ids  = nullptr;
        if (HANDLE lock = ::SHChangeNotification_Lock((HANDLE)wp, (DWORD)lp, &ids, &event))
            ::SHChangeNotification_Unlock(lock);
        if (g_events.bin)
            g_events.bin();
        return 0;
    }
    if (msg == WM_COPYDATA) {
        const COPYDATASTRUCT* cds = (const COPYDATASTRUCT*)lp;
        if (cds && cds->dwData == kIpcOpen) {
            const std::string path = cds->cbData > 1 && cds->lpData
                                         ? std::string((const char*)cds->lpData, (size_t)cds->cbData - 1)
                                         : std::string();
            if (g_events.open)
                g_events.open(path);
            return TRUE;
        }
    }
    return ::DefWindowProcW(w, msg, wp, lp);
}

// What a shortcut points to ("" when it cannot be read, or points to no file
// or folder: a printer, a control panel page). On a thread with an apartment.
std::wstring shortcut_target(const std::wstring& file)
{
    std::wstring out;
    IShellLinkW* link = nullptr;
    if (SUCCEEDED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) && link) {
        IPersistFile* stored = nullptr;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&stored))) && stored) {
            wchar_t buf[2048] = {};
            if (SUCCEEDED(stored->Load(file.c_str(), STGM_READ)) &&
                link->GetPath(buf, (int)(sizeof buf / sizeof *buf), nullptr, 0) == S_OK) {
                out = buf;
                // Its target moved or renamed since (the folder a shortcut on
                // the desktop points to was renamed): found again as the
                // shell finds it (link tracking, then a short search), with no
                // box and the shortcut left unwritten; a second at most. It
                // went to the shell, which opened the found folder in Explorer.
                if (os::attrs(long_path(out)) == INVALID_FILE_ATTRIBUTES &&
                    SUCCEEDED(link->Resolve(nullptr, SLR_NO_UI | SLR_NOUPDATE | (1000u << 16)))) {
                    wchar_t again[2048] = {};
                    if (link->GetPath(again, (int)(sizeof again / sizeof *again), nullptr, 0) == S_OK)
                        out = again;
                }
            }
            stored->Release();
        }
        link->Release();
    }
    return out;
}

} // namespace

// Every local drive there is now registered; one no longer there let go of.
// (Not a share's drive nor a disc: nothing there is ejected through these.)
void watch_volumes()
{
    const DWORD mask = ::GetLogicalDrives();
    for (wchar_t d = L'A'; d <= L'Z'; ++d) {
        if (g_volume_holds.count(d))
            continue;   // asked to go: settled by its own notices (or the wait)
        const wchar_t root[4] = { d, L':', L'\\', 0 };
        const UINT    type    = (mask & (1u << (d - L'A'))) ? ::GetDriveTypeW(root) : DRIVE_NO_ROOT_DIR;
        if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE)
            watch_volume(d);
        else
            unwatch_volume(d);
    }
}

void name_instance(const PathStr& name)
{
    g_ipc_class += L"-" + name;
    kIpcClass = g_ipc_class.c_str();
}

bool be_the_instance(const std::function<std::string()>& ask_path)
{
    // The Filo that is the instance owns the mutex for as long as it lives: a
    // second one can tell "still coming up" (owned: waited for) from "gone"
    // (not owned, or left owned by a thread that ended). It waited 3 s for
    // the first one's message window and then carried on as an instance of
    // its own -- a first Filo slow to start (a cold disk, a scanner) made two,
    // both writing the same settings and session.
    g_one = ::CreateMutexW(nullptr, TRUE, (L"Local\\Filo-dil-one-instance-" + g_ipc_class).c_str());
    if (os::last_error() == ERROR_ALREADY_EXISTS) {
        // Another Filo is up (or coming up): it opens the window.
        HWND first = nullptr;
        for (int i = 0; i < 600 && !first; ++i) {   // (half a minute at most: one that is stuck)
            first = ::FindWindowExW(HWND_MESSAGE, nullptr, kIpcClass, nullptr);
            if (first)
                break;
            const DWORD w = g_one ? ::WaitForSingleObject(g_one, 50) : WAIT_FAILED;
            if (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED)
                break;   // it ended before it had a window: this one is the instance (and owns the mutex now)
            if (w == WAIT_FAILED)
                os::sleep_ms(50);
        }
        if (first) {
            DWORD pid = 0;
            ::GetWindowThreadProcessId(first, &pid);
            ::AllowSetForegroundWindow(pid);
            const std::string path = ask_path();
            COPYDATASTRUCT    cds{};
            cds.dwData = kIpcOpen;
            cds.cbData = (DWORD)path.size() + 1;
            cds.lpData = (PVOID)path.c_str();
            // Not for ever: a Filo that is stuck held every later start in a
            // process nobody could see.
            DWORD_PTR answer = 0;
            ::SendMessageTimeoutW(first, WM_COPYDATA, 0, (LPARAM)&cds, SMTO_ABORTIFHUNG, 5000, &answer);
            return false;
        }
        // The other ended (or never got a window): this one is the instance.
    }
    return true;
}

void listen(const Events& e)
{
    g_events = e;
    WNDCLASSW wc{};
    wc.lpfnWndProc   = &ipc_proc;
    wc.hInstance     = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = kIpcClass;
    ::RegisterClassW(&wc);
    g_ipc = ::CreateWindowExW(0, kIpcClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    ops::set_clip_window(g_ipc);   // what Filo puts on the clipboard is this window's
    // Volumes coming and going, said to this window (a message-only window
    // hears no broadcast: it has to ask). GUID_DEVINTERFACE_VOLUME, written out.
    {
        DEV_BROADCAST_DEVICEINTERFACE_W want{};
        want.dbcc_size       = sizeof want;
        want.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        want.dbcc_classguid  = { 0x53F5630D, 0xB6BF, 0x11D0, { 0x94, 0xF2, 0x00, 0xA0, 0xC9, 0x1E, 0xFB, 0x8B } };
        g_device_notify      = ::RegisterDeviceNotificationW(g_ipc, &want, DEVICE_NOTIFY_WINDOW_HANDLE);
        // GUID_DEVINTERFACE_WPD: phones, cameras, players (src/mtp.h).
        want.dbcc_classguid  = { 0x6AC27878, 0xA6FA, 0x4155, { 0xBA, 0x85, 0xF9, 0x8F, 0x49, 0x1D, 0x4F, 0x33 } };
        g_wpd_notify         = ::RegisterDeviceNotificationW(g_ipc, &want, DEVICE_NOTIFY_WINDOW_HANDLE);
    }
    // ...and each local drive's own notices: asked to go (Eject), locked, dismounted.
    watch_volumes();
}

void listen_broadcasts()
{
    // ...and media in a reader that stays: broadcast, so heard by a top-level
    // window (never shown; WS_EX_TOOLWINDOW keeps it off the taskbar and Alt+Tab).
    {
        WNDCLASSW mc{};
        mc.lpfnWndProc = [](HWND w, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            if (msg == WM_DEVICECHANGE)
                return ipc_proc(w, msg, wp, lp);
            return ::DefWindowProcW(w, msg, wp, lp);
        };
        mc.hInstance     = ::GetModuleHandleW(nullptr);
        mc.lpszClassName = L"FiloMediaWatch";
        ::RegisterClassW(&mc);
        g_media_window = ::CreateWindowExW(WS_EX_TOOLWINDOW, mc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                           mc.hInstance, nullptr);
    }
    // The Recycle Bin's changes, from anything that goes through the shell
    // (Explorer, Filo's own engine, another program's delete to the bin).
    {
        // (The known folder's id list: SHGetSpecialFolderLocation and the
        // CSIDLs are kept only for compatibility.)
        PIDLIST_ABSOLUTE bin = nullptr;
        if (SUCCEEDED(::SHGetKnownFolderIDList(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, &bin)) && bin) {
            SHChangeNotifyEntry entry{ bin, TRUE };
            const LONG events = SHCNE_CREATE | SHCNE_DELETE | SHCNE_MKDIR | SHCNE_RMDIR | SHCNE_RENAMEITEM |
                                SHCNE_RENAMEFOLDER | SHCNE_UPDATEDIR | SHCNE_UPDATEITEM | SHCNE_UPDATEIMAGE;
            g_bin_notify = ::SHChangeNotifyRegister(g_ipc, SHCNRF_ShellLevel | SHCNRF_InterruptLevel | SHCNRF_NewDelivery,
                                                    events, kBinChanged, 1, &entry);
            if (!g_bin_notify)   // a virtual folder may take the shell's own notices only
                g_bin_notify = ::SHChangeNotifyRegister(g_ipc, SHCNRF_ShellLevel | SHCNRF_NewDelivery, events,
                                                        kBinChanged, 1, &entry);
            ::CoTaskMemFree(bin);
        }
    }
}

void listen_clipboard()
{
    // Whether there are files to paste, kept up to date by the system.
    ::AddClipboardFormatListener(g_ipc);
}

void stop_listening()
{
    if (g_device_notify)
        ::UnregisterDeviceNotification(g_device_notify);
    g_device_notify = nullptr;
    if (g_wpd_notify)
        ::UnregisterDeviceNotification(g_wpd_notify);
    g_wpd_notify = nullptr;
    for (auto& w : g_volume_waits)
        w.second.cancel();
    g_volume_waits.clear();
    g_volume_holds.clear();
    while (!g_volumes.empty())
        unwatch_volume(g_volumes.begin()->first);
    if (g_media_window)
        ::DestroyWindow(g_media_window);
    g_media_window = nullptr;
    if (g_bin_notify)
        ::SHChangeNotifyDeregister(g_bin_notify);
    g_bin_notify = 0;
    ops::set_clip_window(nullptr);   // (what it put on the clipboard stays there)
    if (g_ipc)
        ::DestroyWindow(g_ipc);
    g_ipc = nullptr;
    if (g_one) {
        ::ReleaseMutex(g_one);   // (owned since start(): a Filo started now is the instance at once)
        ::CloseHandle(g_one);
    }
    g_one = nullptr;
}

double since_process_ms()
{
    static const int64_t created = [] {
        FILETIME c{}, e{}, k{}, u{};
        ::GetProcessTimes(::GetCurrentProcess(), &c, &e, &k, &u);
        return (int64_t)(((uint64_t)c.dwHighDateTime << 32) | c.dwLowDateTime);
    }();
    FILETIME now{};
    ::GetSystemTimePreciseAsFileTime(&now);
    return (double)((int64_t)(((uint64_t)now.dwHighDateTime << 32) | now.dwLowDateTime) - created) / 10000.0;
}

// Filo's current folder is the system's from here on, as Explorer's is. It
// stayed the folder Filo was started in (a terminal's, a shortcut's "Start
// in") for as long as any window was open: that folder could not be deleted,
// no folder above it renamed or moved -- by anything, Filo's own F2 too -- and
// its drive not ejected.
PathStr leave_start_folder()
{
    std::wstring         start;
    std::vector<wchar_t> buf(32768, L'\0');
    const DWORD          n = ::GetCurrentDirectoryW((DWORD)buf.size(), buf.data());
    if (n > 0 && n < buf.size())
        start.assign(buf.data(), n);
    wchar_t     sys[MAX_PATH];
    const UINT  k = ::GetSystemDirectoryW(sys, MAX_PATH);
    if (k > 0 && k < MAX_PATH)
        ::SetCurrentDirectoryW(sys);
    return start;
}

// The user's own folder, as the system knows it (the variable can be changed
// or missing in what started Filo; it was read into MAX_PATH): the variable
// only when the system does not say.
std::wstring home_path()
{
    PWSTR known = nullptr;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_Profile, KF_FLAG_DEFAULT, nullptr, &known)) && known) {
        const std::wstring out = known;
        ::CoTaskMemFree(known);
        if (!out.empty())
            return out;
    }
    ::CoTaskMemFree(known);
    std::vector<wchar_t> buf(32768, L'\0');
    const DWORD          n = ::GetEnvironmentVariableW(L"USERPROFILE", buf.data(), (DWORD)buf.size());
    return n > 0 && n < buf.size() ? std::wstring(buf.data(), n) : std::wstring(L"C:\\");
}

// A server's shares as a listing of folders (Explorer's \\server): the disk
// shares only, not the special ones (C$, ADMIN$, IPC$). out.error: why not.
void enumerate_shares(const std::wstring& server, Listing& out)
{
    out     = Listing();
    out.dir = server;
    NET_API_STATUS st = NERR_Success;
    DWORD          resume = 0;
    do {
        SHARE_INFO_1* info = nullptr;
        DWORD         got = 0, total = 0;
        st = ::NetShareEnum(const_cast<wchar_t*>(server.c_str()), 1, (LPBYTE*)&info, MAX_PREFERRED_LENGTH, &got,
                            &total, &resume);
        if (st == NERR_Success || st == ERROR_MORE_DATA)
            for (DWORD i = 0; i < got; ++i) {
                const SHARE_INFO_1& s = info[i];
                if ((s.shi1_type & 0xFF) != STYPE_DISKTREE || (s.shi1_type & STYPE_SPECIAL) || !s.shi1_netname)
                    continue;
                const size_t n = wcslen(s.shi1_netname);
                if (n == 0 || n > 0xFFFF)
                    continue;
                Entry e{};
                e.name  = (uint32_t)out.names.size();
                e.len   = (uint16_t)n;
                e.ext   = (uint16_t)n;
                // A share whose name ends in '$' is a hidden one (not "special":
                // that is only C$, ADMIN$, IPC$ and their like): Explorer leaves
                // it out. It was listed with the rest; now it is hidden as a
                // hidden folder is -- shown, dimmed, with "Show hidden items".
                e.attrs = FILE_ATTRIBUTE_DIRECTORY | (s.shi1_netname[n - 1] == L'$' ? FILE_ATTRIBUTE_HIDDEN : 0u);
                out.names.insert(out.names.end(), s.shi1_netname, s.shi1_netname + n);
                out.entries.push_back(e);
                ++out.dirs;
            }
        if (info)
            ::NetApiBufferFree(info);
    } while (st == ERROR_MORE_DATA);
    if (st != NERR_Success)
        out.error = (uint32_t)st;
}

std::vector<PathStr> roots()
{
    std::vector<std::wstring> roots;
    wchar_t     all[512];
    const DWORD n = ::GetLogicalDriveStringsW(511, all);
    for (const wchar_t* d = all; n > 0 && n < 512 && *d; d += wcslen(d) + 1)
        roots.emplace_back(d);
    return roots;
}

bool drive_facts(const PathStr& d, PathStr& name, bool& sized_out, uint64_t& avail_out, uint64_t& total_out)
{
    wchar_t        label[MAX_PATH + 1] = L"";
    // This thread's own: SetErrorMode() is the whole process's, which
    // another thread may be setting and putting back meanwhile.
    DWORD          old                 = 0;
    ::SetThreadErrorMode(SEM_FAILCRITICALERRORS, &old);
    const BOOL     has   = ::GetVolumeInformationW(d.c_str(), label, MAX_PATH, nullptr, nullptr, nullptr, nullptr, 0);
    ULARGE_INTEGER avail{}, total{};
    const BOOL     sized = ::GetDiskFreeSpaceExW(d.c_str(), &avail, &total, nullptr);
    ::SetThreadErrorMode(old, nullptr);
    name      = label;
    sized_out = sized != FALSE;
    avail_out = avail.QuadPart;
    total_out = total.QuadPart;
    return has != FALSE;
}

// USEFILEATTRIBUTES: the file itself is never touched.
PathStr root_label(const PathStr& root, const PathStr& name)
{
    return name + L" (" + root.substr(0, 2) + L")";
}

// (DIL's host asks SPI_GETWHEELSCROLLLINES at each notch.)
void follow_wheel() {}

// Letters by DIL's own rasteriser or by DirectWrite (dil_font_dwrite.cpp).
void set_text_render(int render)
{
    const dil::font::Raster raster = render == 1 ? dil::font::Raster::DWrite
                                   : render == 2 ? dil::font::Raster::DWriteClearType : dil::font::Raster::Stb;
    if (raster != dil::font::raster()) {
        dil::font::set_raster(raster);
        dil::repaint_all();   // every text drawn again, with the new glyphs
    }
}

PathStr type_name(const PathStr& key, bool dir)
{
    // The shell wants an apartment on the asking thread (a sorting worker has
    // none). Let go again when the thread ends: each sort's worker entered one
    // and never left it.
    struct Apartment
    {
        HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        ~Apartment()
        {
            if (SUCCEEDED(hr))
                ::CoUninitialize();
        }
    };
    static thread_local Apartment com;
    (void)com;
    SHFILEINFOW        info{};
    std::wstring       name;
    const std::wstring probe = dir ? std::wstring(L"folder") : L"x" + key;
    if (::SHGetFileInfoW(probe.c_str(), dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &info, sizeof info,
                         SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES))
        name = info.szTypeName;
    return name;
}

// The shell may take its time (a slow handler, a sleeping disk): never on the
// frame thread.
void shell_open(const std::wstring& file, const std::wstring& dir)
{
    // What the shell shows of its own ("Windows can't open this type of file",
    // "How do you want to open this file?", a missing target's box) is the
    // Filo window's in front, when one is: given no window it came up unowned
    // -- its own taskbar button, behind Filo, or nowhere near the window
    // that opened the file. (Found here, on the frame thread: by the time the
    // worker runs another program may be in front.)
    HWND owner = ::GetForegroundWindow();
    {
        DWORD pid = 0;
        if (owner)
            ::GetWindowThreadProcessId(owner, &pid);
        if (pid != os::pid())
            owner = nullptr;
    }
    work::run("bridge_win: shell_open", [file, dir, owner] {
        const HRESULT      co    = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const std::wstring start = startable_dir(dir);   // (past MAX_PATH: refused as the program's folder)
        SHELLEXECUTEINFOW  info{};
        info.cbSize      = sizeof info;
        info.fMask       = SEE_MASK_NOASYNC;   // this thread ends right after: the call must finish first
        info.hwnd        = owner;
        info.lpVerb      = nullptr;   // the default verb
        info.lpFile      = file.c_str();
        info.lpDirectory = start.empty() ? nullptr : start.c_str();   // (none: Windows picks)
        info.nShow       = SW_SHOWNORMAL;
        ::ShellExecuteExW(&info);
        if (SUCCEEDED(co))
            ::CoUninitialize();
    });
}

PathStr link_target(const PathStr& file)
{
    const HRESULT      co     = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const std::wstring target = shortcut_target(file);
    if (SUCCEEDED(co))
        ::CoUninitialize();
    return target;
}

PathStr pick_folder(void* owner, const Char* title, const PathStr& dir)
{
    const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    std::wstring  picked;
    IFileOpenDialog* d = nullptr;
    if (SUCCEEDED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d))) && d) {
        DWORD opts = 0;
        d->GetOptions(&opts);
        d->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        d->SetTitle(title);
        IShellItem* start = nullptr;
        if (SUCCEEDED(::SHCreateItemFromParsingName(dir.c_str(), nullptr, IID_PPV_ARGS(&start))) && start) {
            d->SetFolder(start);
            start->Release();
        }
        if (SUCCEEDED(d->Show((HWND)owner))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(d->GetResult(&item)) && item) {
                PWSTR raw = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) && raw)
                    picked = raw;
                ::CoTaskMemFree(raw);
                item->Release();
            }
        }
        d->Release();
    }
    if (SUCCEEDED(co))
        ::CoUninitialize();
    return picked;
}

void* native_window(const void* window)
{
    for (const dil::desktop::win32::NativeWin* nw : dil::desktop::win32::native_windows())
        if (nw && !nw->dead && nw->hwnd && nw->w && (const void*)nw->w == window)
            return nw->hwnd;
    return nullptr;
}

// The desktop's windows from the top down: the first of `windows` is the one
// used last (activating a window puts it on top).
int last_used(const std::vector<void*>& windows)
{
    int iconic = -1;
    for (HWND h = ::GetTopWindow(nullptr); h; h = ::GetWindow(h, GW_HWNDNEXT))
        for (size_t i = 0; i < windows.size(); ++i)
            if ((HWND)windows[i] == h) {
                if (!::IsIconic(h))
                    return (int)i;
                if (iconic < 0)
                    iconic = (int)i;
            }
    return iconic;
}

bool to_screen(void* window, double x, double y, int& sx, int& sy)
{
    POINT at{ (LONG)x, (LONG)y };
    if (!::ClientToScreen((HWND)window, &at))
        return false;
    sx = at.x;
    sy = at.y;
    return true;
}

bool shift_down() { return (::GetKeyState(VK_SHIFT) & 0x8000) != 0; }
bool ctrl_down() { return (::GetKeyState(VK_CONTROL) & 0x8000) != 0; }

} // namespace sys
} // namespace bridge
} // namespace fx

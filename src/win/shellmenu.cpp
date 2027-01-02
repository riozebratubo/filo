// The shell's own context menu -- see shellmenu.h.

#include "src/shellmenu.h"
#include "src/work.h"
#include "src/listing.h"
#include "src/ops.h"

#include "dil/runtime/dil_after.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <cstdio>
#include <thread>

namespace fx {
namespace shell {

namespace {

const wchar_t* const kClass = L"FiloShellMenuOwner";
const UINT           kFirst = 1, kLast = 0x7FFF;

// The menu being shown, for the owner window's messages: an extension that
// draws its own entries or fills a submenu when it opens ("Send to", "Open
// with") is told through these. One menu a thread.
thread_local IContextMenu2* t_menu2 = nullptr;
thread_local IContextMenu3* t_menu3 = nullptr;

LRESULT CALLBACK owner_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_MENUCHAR:
        if (t_menu3) {
            LRESULT r = 0;
            if (SUCCEEDED(t_menu3->HandleMenuMsg2(msg, wp, lp, &r)))
                return r;
        }
        break;
    case WM_INITMENUPOPUP:
    case WM_DRAWITEM:
    case WM_MEASUREITEM:
        if (t_menu3) {
            LRESULT r = 0;
            if (SUCCEEDED(t_menu3->HandleMenuMsg2(msg, wp, lp, &r)))
                return msg == WM_INITMENUPOPUP ? 0 : TRUE;
        } else if (t_menu2) {
            if (SUCCEEDED(t_menu2->HandleMenuMsg(msg, wp, lp)))
                return msg == WM_INITMENUPOPUP ? 0 : TRUE;
        }
        break;
    }
    return ::DefWindowProcW(w, msg, wp, lp);
}

IShellItem* item_of(const std::wstring& path)
{
    IShellItem* item = nullptr;
    ::SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    return item;
}

// The menu object for the items, or for the folder's background.
IContextMenu* menu_for(const std::vector<std::wstring>& paths, const std::wstring& dir, HWND owner)
{
    IContextMenu* cm = nullptr;
    if (paths.empty()) {
        IShellItem* folder = item_of(dir);
        if (!folder)
            return nullptr;
        IShellFolder* sf = nullptr;
        if (SUCCEEDED(folder->BindToHandler(nullptr, BHID_SFObject, IID_PPV_ARGS(&sf))) && sf) {
            sf->CreateViewObject(owner, IID_PPV_ARGS(&cm));
            sf->Release();
        }
        folder->Release();
        return cm;
    }
    // Every item, or no menu: one the shell no longer finds (renamed or gone
    // meanwhile) was left out, and Delete or Send to acted on part of the
    // selection without a word.
    std::vector<PIDLIST_ABSOLUTE> ids;
    for (const std::wstring& p : paths) {
        PIDLIST_ABSOLUTE id = nullptr;
        if (SUCCEEDED(::SHParseDisplayName(p.c_str(), nullptr, &id, 0, nullptr)) && id)
            ids.push_back(id);
    }
    if (ids.size() == paths.size()) {
        IShellItemArray* items = nullptr;
        if (SUCCEEDED(::SHCreateShellItemArrayFromIDLists((UINT)ids.size(), (PCIDLIST_ABSOLUTE_ARRAY)ids.data(), &items)) &&
            items) {
            items->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&cm));
            items->Release();
        }
        // Items of several folders (a search of the subfolders): an array
        // asks their common parent, and they have none. The desktop takes
        // whole ID lists as its children, as a search's results are.
        if (!cm) {
            IShellFolder* desktop = nullptr;
            if (SUCCEEDED(::SHGetDesktopFolder(&desktop)) && desktop) {
                desktop->GetUIObjectOf(owner, (UINT)ids.size(), (PCUITEMID_CHILD_ARRAY)ids.data(), IID_IContextMenu,
                                       nullptr, (void**)&cm);
                desktop->Release();
            }
        }
    }
    for (PIDLIST_ABSOLUTE id : ids)
        ::CoTaskMemFree(id);
    return cm;
}

// Whether a window of this thread other than `but` is on screen: a dialog or
// a sheet a command opened, owned by the thread's window.
bool thread_has_windows(HWND but)
{
    struct Ask
    {
        HWND but;
        bool any;
    } ask{ but, false };
    ::EnumThreadWindows(::GetCurrentThreadId(), [](HWND w, LPARAM lp) -> BOOL {
        Ask& a = *(Ask*)lp;
        if (w != a.but && ::IsWindowVisible(w)) {
            a.any = true;
            return FALSE;
        }
        return TRUE;
    }, (LPARAM)&ask);
    return ask.any;
}

void pump_once()
{
    MSG msg;
    while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
}

void run(const std::vector<std::wstring>& paths, const std::wstring& dir, bool extended, POINT at,
         const std::function<void()>& done, const std::function<void()>& none)
{
    const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    WNDCLASSW wc{};
    wc.lpfnWndProc   = &owner_proc;
    wc.hInstance     = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    ::RegisterClassW(&wc);   // again on a later menu: fails, and the class is there
    const HWND owner = ::CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"", WS_POPUP, at.x, at.y, 0, 0, nullptr, nullptr,
                                         wc.hInstance, nullptr);
    bool ran  = false;
    bool made = false;
    if (IContextMenu* cm = owner ? menu_for(paths, dir, owner) : nullptr) {
        if (const HMENU menu = ::CreatePopupMenu()) {
            UINT flags = CMF_NORMAL;
            if (extended)
                flags |= CMF_EXTENDEDVERBS;
            // Made only once the menu has its entries: the object alone was
            // counted, and a menu the shell then would not fill (or an empty
            // one) showed nothing, without a word.
            if (SUCCEEDED(cm->QueryContextMenu(menu, 0, kFirst, kLast, flags)) && ::GetMenuItemCount(menu) > 0) {
                made = true;
                cm->QueryInterface(IID_PPV_ARGS(&t_menu3));
                if (!t_menu3)
                    cm->QueryInterface(IID_PPV_ARGS(&t_menu2));
                // A menu closes on a click elsewhere only if its owner is in front.
                ::SetForegroundWindow(owner);
                const UINT cmd = (UINT)::TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, owner, nullptr);
                // (As the documentation asks of a menu whose owner was put in
                // front for it: the next one then opens and closes as it should.)
                ::PostMessageW(owner, WM_NULL, 0, 0);
                // The keys held as the entry was picked: verbs read them as
                // Explorer gives them ("Open" with Ctrl, Shift for the
                // extended ones' own variants).
                const bool shift_held = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
                const bool ctrl_held  = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
                if (t_menu3)
                    t_menu3->Release();
                if (t_menu2)
                    t_menu2->Release();
                t_menu3 = nullptr;
                t_menu2 = nullptr;
                if (cmd >= kFirst) {
                    CMINVOKECOMMANDINFOEX info{};
                    info.cbSize       = sizeof info;
                    info.fMask        = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE |
                                 (shift_held ? CMIC_MASK_SHIFT_DOWN : 0u) | (ctrl_held ? CMIC_MASK_CONTROL_DOWN : 0u);
                    info.hwnd         = owner;
                    info.lpVerb       = MAKEINTRESOURCEA(cmd - kFirst);
                    info.lpVerbW      = MAKEINTRESOURCEW(cmd - kFirst);
                    // (A folder past MAX_PATH is refused as a started program's
                    // own -- "Open in Terminal" there failed: its 8.3 form, or none.)
                    const std::wstring start_in = startable_dir(dir);
                    info.lpDirectoryW = start_in.empty() ? nullptr : start_in.c_str();
                    info.nShow        = SW_SHOWNORMAL;
                    info.ptInvoke     = at;
                    ran               = SUCCEEDED(cm->InvokeCommand((CMINVOKECOMMANDINFO*)&info));
                    // What the command started (a dialog, a copy) may still post to this thread.
                    const ULONGLONG start = ::GetTickCount64();
                    while (::GetTickCount64() - start < 300) {
                        pump_once();
                        ::Sleep(10);
                    }
                    // The list is read again now -- what ran at once has run.
                    if (ran && done)
                        dil::post(done);
                    ran = false;
                    // A window the command opened that does not hold it (Share,
                    // an extension's own dialog) is owned by `owner` and lives on
                    // this thread: it is served until it is closed, and only then
                    // do the window, the menu's objects and COM go. (They went
                    // 300 ms after the command, and such a window with them;
                    // later, after half an hour -- a dialog left open that long
                    // vanished with its thread. No time limit now: it is the user's.)
                    while (thread_has_windows(owner)) {
                        pump_once();
                        ::MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
                    }
                    pump_once();
                }
            }
            ::DestroyMenu(menu);
        }
        cm->Release();
    }
    if (owner)
        ::DestroyWindow(owner);
    if (SUCCEEDED(co))
        ::CoUninitialize();
    if (!made && none)
        dil::post(none);
}

} // namespace

void context_menu(std::vector<std::wstring> paths, std::wstring dir, bool extended, std::function<void()> done,
                  std::function<void()> none)
{
    POINT at{};
    ::GetCursorPos(&at);
    context_menu_at(std::move(paths), std::move(dir), extended, at.x, at.y, std::move(done), std::move(none));
}

void context_menu_at(std::vector<std::wstring> paths, std::wstring dir, bool extended, int x, int y,
                     std::function<void()> done, std::function<void()> none)
{
    const POINT at{ x, y };
    work::run("shellmenu: context_menu_at", [paths, dir, extended, at, done, none] { run(paths, dir, extended, at, done, none); });
}

void properties(const std::vector<std::wstring>& paths, std::function<void(size_t)> missing)
{
    if (paths.empty())
        return;
    work::run("shellmenu: properties", [paths, missing] {
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        bool          shown = false;
        if (paths.size() == 1) {
            SHELLEXECUTEINFOW info{};
            info.cbSize = sizeof info;
            info.fMask  = SEE_MASK_INVOKEIDLIST | SEE_MASK_NOASYNC;
            info.lpVerb = L"properties";
            info.lpFile = paths[0].c_str();
            info.nShow  = SW_SHOWNORMAL;
            shown       = ::ShellExecuteExW(&info) != FALSE;
        } else {
            // Several: one sheet for all of them, as Explorer's ("12 Files, 3 Folders").
            std::vector<PIDLIST_ABSOLUTE> ids;
            for (const std::wstring& p : paths) {
                PIDLIST_ABSOLUTE id = nullptr;
                if (SUCCEEDED(::SHParseDisplayName(p.c_str(), nullptr, &id, 0, nullptr)) && id)
                    ids.push_back(id);
            }
            IShellItemArray* items = nullptr;
            if (!ids.empty() &&
                SUCCEEDED(::SHCreateShellItemArrayFromIDLists((UINT)ids.size(), (PCIDLIST_ABSOLUTE_ARRAY)ids.data(), &items)) &&
                items) {
                IDataObject* data = nullptr;
                if (SUCCEEDED(items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data))) && data) {
                    shown = SUCCEEDED(::SHMultiFileProperties(data, 0));
                    data->Release();
                }
                items->Release();
            }
            // The sheet counts what it was given: said when that is fewer
            // than were selected (it was not).
            if (missing && ids.size() < paths.size()) {
                const size_t lost = paths.size() - ids.size();
                dil::post([missing, lost] { missing(lost); });
            }
            for (PIDLIST_ABSOLUTE id : ids)
                ::CoTaskMemFree(id);
        }
        if (shown) {
            // The sheet lives on this thread: its messages, until it is closed
            // (no window of the thread left). (Not "or half an hour went by": a
            // sheet left open that long vanished with its thread.)
            MSG             msg;
            const ULONGLONG start = ::GetTickCount64();
            for (;;) {
                while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    ::TranslateMessage(&msg);
                    ::DispatchMessageW(&msg);
                }
                bool any = false;
                ::EnumThreadWindows(::GetCurrentThreadId(), [](HWND w, LPARAM seen) -> BOOL {
                    if (::IsWindowVisible(w)) {
                        *(bool*)seen = true;
                        return FALSE;
                    }
                    return TRUE;
                }, (LPARAM)&any);
                const ULONGLONG age = ::GetTickCount64() - start;
                if (!any && age > 1500)
                    break;
                ::MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
            }
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
    });
}

bool copy_text(const std::wstring& text)
{
    const size_t  bytes = (text.size() + 1) * sizeof(wchar_t);
    const HGLOBAL h     = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!h)
        return false;
    void* to = ::GlobalLock(h);
    if (!to) {
        ::GlobalFree(h);
        return false;
    }
    memcpy(to, text.c_str(), bytes);
    ::GlobalUnlock(h);
    // Another program may hold the clipboard a moment (a clipboard manager
    // reading what came): asked again, as the file operations' paste does.
    bool open = false;
    // (With Filo's own window, as ops does: opened with none, the owner was none.)
    for (int i = 0; i < 10 && !(open = ::OpenClipboard((HWND)ops::clip_window()) != FALSE); ++i)
        ::Sleep(10);
    if (!open) {
        ::GlobalFree(h);
        return false;
    }
    ::EmptyClipboard();
    const bool ok = ::SetClipboardData(CF_UNICODETEXT, h) != nullptr;
    if (!ok)
        ::GlobalFree(h);
    ::CloseClipboard();
    return ok;
}

} // namespace shell
} // namespace fx

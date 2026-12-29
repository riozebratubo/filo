// The menu of Filo's taskbar button (Windows' jump list): the pinned folders
// and the newest of the recent ones, each a "filo.exe <folder>" the shell
// starts -- which the running Filo opens a window on (src/win/bridge_win.cpp).
// A taskbar of another's making that reads the shell's lists shows it too.
// See src/bridge_os.h jump_list().
//
// No AppUserModelID of Filo's own is set: the list is kept under the one the
// shell gives the exe by its path, so a Filo pinned to the taskbar before
// this stays one button with its windows.

#include "src/bridge_os.h"
#include "src/work.h"

#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <propsys.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace fx {
namespace bridge {
namespace sys {

namespace {

// System.Title: what a link is shown as in the list.
const PROPERTYKEY kTitle = { { 0xF29F85E0, 0x4FF9, 0x1068, { 0xAB, 0x91, 0x08, 0x00, 0x2B, 0x27, 0xB3, 0xD9 } }, 2 };

// Rows the list shows at most of each kind (the shell cuts the whole to the
// user's own limit, the pins first).
constexpr size_t kMaxPins   = 12;
constexpr size_t kMaxRecent = 10;

std::mutex g_lock;   // one list written at a time

template <class T>
void drop(T*& p)
{
    if (p)
        p->Release();
    p = nullptr;
}

// `folder` as the one argument of a command line: quoted, and the backslashes
// before the closing quote doubled ("C:\" would read as C:" otherwise).
std::wstring as_argument(const std::wstring& folder)
{
    std::wstring a = L"\"" + folder;
    for (size_t i = folder.size(); i > 0 && folder[i - 1] == L'\\'; --i)
        a += L'\\';
    return a + L"\"";
}

// A folder's last name; a root's whole ("C:\", "\\server\share").
std::wstring title_of(const std::wstring& folder)
{
    std::wstring f = folder;
    while (f.size() > 3 && f.back() == L'\\')
        f.pop_back();
    const size_t cut = f.find_last_of(L'\\');
    if (cut == std::wstring::npos || cut + 1 >= f.size())
        return f;   // "C:\"
    // "\\server\share": the share with its server.
    if (f.compare(0, 2, L"\\\\") == 0 && f.find(L'\\', 2) == cut)
        return f;
    return f.substr(cut + 1);
}

std::wstring lower(std::wstring s)
{
    if (!s.empty())
        ::CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

IShellLinkW* link_to(const std::wstring& exe, const std::wstring& folder)
{
    IShellLinkW* link = nullptr;
    if (FAILED(::CoCreateInstance(__uuidof(ShellLink), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))))
        return nullptr;
    wchar_t sys[MAX_PATH] = L"";
    ::GetSystemDirectoryW(sys, MAX_PATH);
    bool ok = SUCCEEDED(link->SetPath(exe.c_str())) && SUCCEEDED(link->SetArguments(as_argument(folder).c_str()));
    link->SetIconLocation((std::wstring(sys) + L"\\shell32.dll").c_str(), 3);   // a folder
    link->SetDescription(folder.size() < INFOTIPSIZE ? folder.c_str() : L"");
    IPropertyStore* props = nullptr;
    if (ok && SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&props)))) {
        PROPVARIANT v;
        ::PropVariantInit(&v);
        const std::wstring title = title_of(folder);
        const size_t       bytes = (title.size() + 1) * sizeof(wchar_t);
        v.pwszVal                = static_cast<wchar_t*>(::CoTaskMemAlloc(bytes));
        if (v.pwszVal) {
            memcpy(v.pwszVal, title.c_str(), bytes);
            v.vt = VT_LPWSTR;
            ok   = SUCCEEDED(props->SetValue(kTitle, v)) && SUCCEEDED(props->Commit());
            ::PropVariantClear(&v);
        } else {
            ok = false;
        }
        drop(props);
    } else {
        ok = false;
    }
    if (!ok)
        drop(link);
    return link;
}

// The first `most` of `folders` that are neither in `skip` (lower case) nor
// said twice, as a category named `name`. What the shell said of it.
// `as_tasks`: as the list's tasks where it takes no category (see below).
HRESULT add_category(ICustomDestinationList* list, const wchar_t* name, const std::wstring& exe,
                     const std::vector<PathStr>& folders, size_t most, std::unordered_set<std::wstring>& skip,
                     bool as_tasks)
{
    IObjectCollection* rows = nullptr;
    HRESULT made = ::CoCreateInstance(__uuidof(EnumerableObjectCollection), nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&rows));
    if (FAILED(made))
        return made;
    size_t n = 0;
    for (const PathStr& f : folders) {
        if (n >= most)
            break;
        if (f.empty() || !skip.insert(lower(as_argument(f))).second)
            continue;
        if (IShellLinkW* link = link_to(exe, f)) {
            if (SUCCEEDED(rows->AddObject(link)))
                ++n;
            link->Release();
        }
    }
    HRESULT       hr  = S_OK;
    IObjectArray* arr = nullptr;
    if (n > 0 && SUCCEEDED(rows->QueryInterface(IID_PPV_ARGS(&arr)))) {
        hr = list->AppendCategory(name, arr);
        // E_ACCESSDENIED: the user has Windows show no recently opened items
        // in these lists, and it then takes no category of an app's own
        // either. The pins are no record of what was opened: they go in as
        // the list's tasks, which it still shows (without the heading).
        if (hr == E_ACCESSDENIED && as_tasks)
            hr = list->AddUserTasks(arr);
        drop(arr);
    }
    drop(rows);
    return hr;
}

void write_list(const std::vector<PathStr>& pins, const std::vector<PathStr>& recent)
{
    std::lock_guard<std::mutex> lock(g_lock);
    const HRESULT           co   = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ICustomDestinationList* list = nullptr;
    if (SUCCEEDED(::CoCreateInstance(__uuidof(DestinationList), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&list)))) {
        if (pins.empty() && recent.empty()) {
            list->DeleteList(nullptr);
        } else {
            wchar_t exe[1024] = L"";
            ::GetModuleFileNameW(nullptr, exe, 1024);
            UINT          slots   = 0;
            IObjectArray* removed = nullptr;
            if (exe[0] && SUCCEEDED(list->BeginList(&slots, IID_PPV_ARGS(&removed)))) {
                // What the user took off the list stays off it: the shell
                // refuses a category that brings one back.
                std::unordered_set<std::wstring> skip;
                UINT                             gone = 0;
                if (removed)
                    removed->GetCount(&gone);
                for (UINT i = 0; i < gone; ++i) {
                    IShellLinkW* was = nullptr;
                    if (SUCCEEDED(removed->GetAt(i, IID_PPV_ARGS(&was)))) {
                        wchar_t args[2048] = L"";
                        if (SUCCEEDED(was->GetArguments(args, 2048)))
                            skip.insert(lower(args));
                        drop(was);
                    }
                }
                drop(removed);
                HRESULT hr = add_category(list, L"Pinned", exe, pins, kMaxPins, skip, true);
                if (SUCCEEDED(hr)) {
                    // (Refused where Windows shows no recent items: left out, as asked.)
                    const HRESULT r = add_category(list, L"Recent", exe, recent, kMaxRecent, skip, false);
                    if (FAILED(r) && r != E_ACCESSDENIED)
                        hr = r;
                }
                if (SUCCEEDED(hr))
                    hr = list->CommitList();
                if (FAILED(hr)) {
                    list->AbortList();
                    dil::log_info("filo", "the taskbar button's list was not written (0x%08lX)", (unsigned long)hr);
                }
            }
        }
        drop(list);
    }
    if (SUCCEEDED(co))
        ::CoUninitialize();
}

} // namespace

void jump_list(const std::vector<PathStr>& pins, const std::vector<PathStr>& recent)
{
    // The shell's own files, on the user's disk: not the frame thread.
    work::run("jumplist: jump_list", [pins, recent] { write_list(pins, recent); });
}

} // namespace sys
} // namespace bridge
} // namespace fx

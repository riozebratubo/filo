// The places that are not folders on a disk -- see shellfolder.h.

#include "src/shellfolder.h"
#include "src/work.h"
#include "src/mtp.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <propsys.h>
#include <shlobj.h>
#include <shobjidl.h>

#include "dil/runtime/dil_after.h"

#include <algorithm>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace shellfolder {

const wchar_t* const kThisPC     = L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
const wchar_t* const kNetwork    = L"::{F02C1A0D-BE21-4350-88B0-7367FC96EF3C}";
const wchar_t* const kRecycleBin = L"::{645FF040-5081-101B-9F08-00AA002F954E}";
const wchar_t* const kOverview   = L"::files:overview";

namespace {

// System.Size and System.DateModified (propkey.h's, written out: the header
// only declares them).
const PROPERTYKEY kSize     = { { 0xB725F130, 0x47EF, 0x101A, { 0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0xEB, 0xAC } }, 12 };
const PROPERTYKEY kModified = { { 0xB725F130, 0x47EF, 0x101A, { 0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0xEB, 0xAC } }, 14 };
// System.ItemTypeText ("Local Disk", "Text Document") and System.ItemNameDisplay
// (the Recycle Bin's "a.txt", where SIGDN_NORMALDISPLAY can give the old path).
const PROPERTYKEY kTypeText    = { { 0xB725F130, 0x47EF, 0x101A, { 0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0xEB, 0xAC } }, 4 };
const PROPERTYKEY kNameDisplay = { { 0xB725F130, 0x47EF, 0x101A, { 0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0xEB, 0xAC } }, 10 };

std::wstring string_of(IShellItem2* item, const PROPERTYKEY& key)
{
    PWSTR        raw = nullptr;
    std::wstring out;
    if (SUCCEEDED(item->GetString(key, &raw)) && raw)
        out = raw;
    ::CoTaskMemFree(raw);
    return out;
}

struct Apartment
{
    HRESULT hr;
    Apartment() : hr(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)) {}
    ~Apartment()
    {
        if (SUCCEEDED(hr))
            ::CoUninitialize();
    }
};

std::wstring name_of(IShellItem* item, SIGDN how)
{
    PWSTR        raw = nullptr;
    std::wstring out;
    if (SUCCEEDED(item->GetDisplayName(how, &raw)) && raw)
        out = raw;
    ::CoTaskMemFree(raw);
    return out;
}

IShellItem* item_of(const std::wstring& path)
{
    IShellItem* item = nullptr;
    ::SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    return item;
}

} // namespace

bool is_shell(const std::wstring& path)
{
    return path.compare(0, 2, L"::") == 0 || path.compare(0, 6, L"shell:") == 0;
}

bool enumerate(const std::wstring& path, Listing& out, const std::atomic<bool>& cancel)
{
    out.dir = path;
    out.entries.clear();
    out.names.clear();
    out.paths.clear();
    out.kinds.clear();
    out.origins.clear();
    out.dirs = out.files = 0;
    out.bytes = 0;
    out.error = 0;
    if (path == kOverview)
        return true;   // the window draws the drives itself
    if (mtp::is_mtp(path))
        return mtp::list(path, out, cancel);   // Filo's own engine, not the shell's

    Apartment   apartment;
    IShellItem* folder = item_of(path);
    if (!folder) {
        out.error = ERROR_PATH_NOT_FOUND;
        return false;
    }
    IEnumShellItems* items = nullptr;
    const HRESULT    hr    = folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items));
    folder->Release();
    if (FAILED(hr) || !items) {
        out.error = hr == E_ACCESSDENIED ? ERROR_ACCESS_DENIED : ERROR_NOT_SUPPORTED;
        return false;
    }
    // System.Recycle.DeletedFrom is in no SDK header: asked of the property
    // system by name.
    PROPERTYKEY kFrom{};
    const bool  has_from = SUCCEEDED(::PSGetPropertyKeyFromName(L"System.Recycle.DeletedFrom", &kFrom));
    bool        any_from = false;

    // A batch of items a call (one a call was a round trip each: a Recycle Bin
    // of 50,000 entries, This PC's devices). Each is let go as it is read.
    const ULONG kBatch = 64;
    IShellItem* batch[kBatch] = {};
    ULONG       have = 0, next = 0;
    bool        later = true;   // the enumerator may have more after this batch
    for (;;) {
        if (next == have) {
            if (!later || cancel.load(std::memory_order_relaxed))
                break;
            have = next = 0;
            const HRESULT hr = items->Next(kBatch, batch, &have);
            later            = hr == S_OK;   // (S_FALSE: these were the last)
            if (FAILED(hr))
                have = 0;
            if (have == 0)
                break;
        }
        IShellItem* child = batch[next];
        batch[next++]     = nullptr;
        if (!child)
            continue;
        if (cancel.load(std::memory_order_relaxed)) {
            child->Release();
            continue;   // (the rest of the batch let go too)
        }
        std::wstring name;
        std::wstring kind;
        std::wstring origin;
        IShellItem2* more = nullptr;
        child->QueryInterface(IID_PPV_ARGS(&more));
        if (more) {
            name = string_of(more, kNameDisplay);
            kind = string_of(more, kTypeText);
            if (has_from)
                origin = string_of(more, kFrom);
        }
        if (name.empty())
            name = name_of(child, SIGDN_NORMALDISPLAY);
        // Still a whole old path ("D:\work\a.txt"): its folder goes to `origins`.
        if (name.size() > 3 && name[1] == L':' && name[2] == L'\\') {
            const size_t cut = name.find_last_of(L'\\');
            if (cut + 1 < name.size()) {
                if (origin.empty())
                    origin = name.substr(0, cut == 2 ? 3 : cut);
                name.erase(0, cut + 1);
            }
        }
        const std::wstring parse = name_of(child, SIGDN_DESKTOPABSOLUTEPARSING);
        SFGAOF             attrs = 0;
        child->GetAttributes(SFGAO_FOLDER | SFGAO_STREAM | SFGAO_HIDDEN, &attrs);
        // A zip is a folder and a stream: a file here, as on a disk.
        const bool is_dir = (attrs & SFGAO_FOLDER) && !(attrs & SFGAO_STREAM);
        Entry e{};
        e.name  = (uint32_t)out.names.size();
        e.len   = (uint16_t)std::min<size_t>(name.size(), 0xFFFE);
        e.attrs = (is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL) | ((attrs & SFGAO_HIDDEN) ? FILE_ATTRIBUTE_HIDDEN : 0);
        e.ext   = e.len;
        if (!is_dir)
            for (int i = e.len - 1; i > 0; --i)
                if (name[(size_t)i] == L'.') {
                    e.ext = (uint16_t)i;
                    break;
                }
        if (more) {
            ULONGLONG size = 0;
            if (!is_dir && SUCCEEDED(more->GetUInt64(kSize, &size)))
                e.size = (int64_t)size;
            FILETIME when{};
            if (SUCCEEDED(more->GetFileTime(kModified, &when)))
                e.mtime = ((int64_t)when.dwHighDateTime << 32) | when.dwLowDateTime;
            more->Release();
        }
        child->Release();
        if (e.len == 0)
            continue;
        out.names.insert(out.names.end(), name.begin(), name.begin() + e.len);
        out.entries.push_back(e);
        out.paths.push_back(parse);
        out.kinds.push_back(std::move(kind));
        any_from = any_from || !origin.empty();
        out.origins.push_back(std::move(origin));
        if (is_dir)
            ++out.dirs;
        else {
            ++out.files;
            out.bytes += e.size;
        }
    }
    items->Release();
    if (!any_from)
        out.origins.clear();
    return !cancel.load();
}

namespace {

// The names the shell gave, by the place's path as written; and the places
// being asked about on a worker. A place the shell cannot reach (a phone
// unplugged, a computer that is off) answers after seconds: it is asked once,
// off the frame thread, and never again while it has not answered.
std::mutex                                     g_names_lock;
std::unordered_map<std::wstring, std::wstring> g_names;
std::unordered_set<std::wstring>               g_asking;
std::function<void()>                          g_names_changed;

std::wstring ask_name(const std::wstring& path)
{
    Apartment    apartment;
    std::wstring out = path;
    if (IShellItem* item = item_of(path)) {
        const std::wstring name = name_of(item, SIGDN_NORMALDISPLAY);
        if (!name.empty())
            out = name;
        item->Release();
    }
    return out;
}

} // namespace

std::wstring display_name(const std::wstring& path)
{
    if (path == kOverview)
        return L"This PC";
    if (mtp::is_mtp(path))
        return mtp::display(path);
    {
        std::lock_guard<std::mutex> lock(g_names_lock);
        const auto it = g_names.find(path);
        if (it != g_names.end())
            return it->second;
    }
    const std::wstring name = ask_name(path);
    std::lock_guard<std::mutex> lock(g_names_lock);
    g_names[path] = name;
    return name;
}

void on_names(std::function<void()> changed) { g_names_changed = std::move(changed); }

std::wstring name_soon(const std::wstring& path)
{
    if (path == kOverview)
        return L"This PC";
    if (mtp::is_mtp(path))
        return mtp::leaf(path);
    // This computer's own places answer at once (go() asks them so too): their
    // names now, not "::{20D04FE0-...}" in the title and the tree meanwhile.
    if (path == kThisPC || path == kRecycleBin || path == kNetwork)
        return display_name(path);
    // Until it answers: the last part of what it is written as -- never an ID
    // ("::{GUID}", a place with no '\'), which reads as nothing but noise.
    auto meanwhile = [&path] {
        const size_t       cut  = path.find_last_of(L'\\');
        const std::wstring last = cut == std::wstring::npos || cut + 1 >= path.size() ? path : path.substr(cut + 1);
        return last.compare(0, 2, L"::") == 0 || last.compare(0, 6, L"shell:") == 0 ? std::wstring(L"…") : last;
    };
    {
        std::lock_guard<std::mutex> lock(g_names_lock);
        const auto it = g_names.find(path);
        if (it != g_names.end())
            return it->second;
        if (!g_asking.insert(path).second)
            return meanwhile();   // being asked (it was the whole path)
    }
    work::run("shellfolder: name_soon", [path] {
        const std::wstring name = ask_name(path);
        {
            std::lock_guard<std::mutex> lock(g_names_lock);
            g_names[path] = name;
            g_asking.erase(path);
        }
        dil::post([] {
            if (g_names_changed)
                g_names_changed();
        });
    });
    return meanwhile();
}

namespace {
std::unordered_map<std::wstring, std::wstring> g_parents;   // under g_names_lock
}

bool parent_known(const std::wstring& path, std::wstring& out)
{
    if (path == kOverview) {
        out.clear();
        return true;
    }
    if (mtp::is_mtp(path)) {
        out = mtp::up(path);
        return true;
    }
    std::lock_guard<std::mutex> lock(g_names_lock);
    const auto it = g_parents.find(path);
    if (it == g_parents.end())
        return false;
    out = it->second;
    return true;
}

std::wstring parent(const std::wstring& path)
{
    {
        std::wstring known;
        if (parent_known(path, known))
            return known;
    }
    const std::wstring out = ask_parent(path);
    std::lock_guard<std::mutex> lock(g_names_lock);
    g_parents[path] = out;
    return out;
}

std::wstring ask_parent(const std::wstring& path)
{
    if (path == kOverview)
        return std::wstring();
    if (mtp::is_mtp(path))
        return mtp::up(path);
    Apartment    apartment;
    std::wstring out;
    if (IShellItem* item = item_of(path)) {
        IShellItem* up = nullptr;
        if (SUCCEEDED(item->GetParent(&up)) && up) {
            out = name_of(up, SIGDN_DESKTOPABSOLUTEPARSING);
            // The desktop itself (which has nothing above it) is no place to go up to.
            IShellItem* above = nullptr;
            if (FAILED(up->GetParent(&above)) || !above)
                out.clear();
            if (above)
                above->Release();
            up->Release();
        }
        item->Release();
    }
    return out;
}

} // namespace shellfolder
} // namespace fx

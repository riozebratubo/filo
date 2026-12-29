// The Recycle Bin -- see bin.h.

#include "src/bin.h"
#include "src/work.h"
#include "src/shellfolder.h"

#include "dil/runtime/dil_after.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <cstring>
#include <thread>
#include <unordered_set>

namespace fx {
namespace bin {

namespace {

const wchar_t kFolder[] = L"\\$RECYCLE.BIN";   // under a drive's root

// Where `path`'s volume root ends (no '\' after it): "X:", "\\?\X:",
// "\\server\share", "\\?\UNC\server\share"; npos for none of them.
size_t root_end(const std::wstring& path)
{
    auto starts = [&path](size_t at, const wchar_t* s) {
        const size_t k = wcslen(s);
        return path.size() >= at + k &&
               ::CompareStringOrdinal(path.c_str() + at, (int)k, s, (int)k, TRUE) == CSTR_EQUAL;
    };
    // A share's root: past its server and its share name.
    auto share_end = [&path](size_t from) {
        const size_t server = path.find(L'\\', from);
        if (server == std::wstring::npos || server == from || server + 1 >= path.size())
            return std::wstring::npos;
        const size_t share = path.find(L'\\', server + 1);
        return share == std::wstring::npos ? path.size() : share;
    };
    if (path.size() >= 2 && path[1] == L':')
        return 2;
    if (starts(0, L"\\\\?\\") || starts(0, L"\\\\.\\")) {
        if (path.size() >= 6 && path[5] == L':')
            return 6;
        return starts(4, L"UNC\\") ? share_end(8) : std::wstring::npos;
    }
    if (starts(0, L"\\\\"))
        return share_end(2);
    return std::wstring::npos;
}

// Where "\$RECYCLE.BIN" starts in `path` (any case), npos for nowhere. Only
// right under a volume's root: a folder of that name deeper down (a drive's
// backup, "E:\Backup\C\$Recycle.Bin") is a plain folder -- it was taken for
// the bin, and nothing in it could be renamed, copied or recycled.
size_t bin_at(const std::wstring& path)
{
    const size_t n = sizeof kFolder / sizeof *kFolder - 1;
    const size_t i = root_end(path);
    if (i != std::wstring::npos && i + n <= path.size() &&
        ::CompareStringOrdinal(path.c_str() + i, (int)n, kFolder, (int)n, TRUE) == CSTR_EQUAL &&
        (i + n == path.size() || path[i + n] == L'\\'))
        return i;
    return std::wstring::npos;
}

bool same(const std::wstring& a, const std::wstring& b)
{
    return ::CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

std::wstring upper(std::wstring s)
{
    if (!s.empty())
        ::CharUpperBuffW(&s[0], (DWORD)s.size());
    return s;
}

// The Filo window in front, to own the shell's dialogs; null when it is not ours.
HWND owner_window()
{
    const HWND w   = ::GetForegroundWindow();
    DWORD      pid = 0;
    if (w)
        ::GetWindowThreadProcessId(w, &pid);
    return pid == ::GetCurrentProcessId() ? w : nullptr;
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

// The bin's own items for `entries` (matched by their parsing names), as one
// array; null when none of them is in the bin now.
IShellItemArray* items_of(const std::vector<std::wstring>& entries)
{
    IShellItem* bin = nullptr;
    if (FAILED(::SHCreateItemFromParsingName(shellfolder::kRecycleBin, nullptr, IID_PPV_ARGS(&bin))) || !bin)
        return nullptr;
    IEnumShellItems* all = nullptr;
    bin->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&all));
    bin->Release();
    if (!all)
        return nullptr;
    // The entries wanted, by name: each of the bin's items is one lookup (it
    // was compared with every entry wanted -- thousands selected in a bin of
    // tens of thousands was hundreds of millions of comparisons).
    std::unordered_set<std::wstring> wanted;
    wanted.reserve(entries.size());
    for (const std::wstring& e : entries)
        wanted.insert(upper(e));
    std::vector<PIDLIST_ABSOLUTE> found;
    // A batch of the bin's items a call (one a call was a round trip each,
    // through a bin of tens of thousands).
    const ULONG kBatch = 64;
    IShellItem* batch[kBatch] = {};
    for (bool more = true; more && !wanted.empty();) {
        ULONG         got = 0;
        const HRESULT hr  = all->Next(kBatch, batch, &got);
        more              = hr == S_OK;   // (S_FALSE: these were the last)
        if (FAILED(hr))
            got = 0;
        more = more && got > 0;
        for (ULONG k = 0; k < got; ++k) {
            IShellItem* child = batch[k];
            batch[k]          = nullptr;
            if (!child)
                continue;
            PWSTR raw = nullptr;
            if (!wanted.empty() && SUCCEEDED(child->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &raw)) && raw) {
                const auto it = wanted.find(upper(raw));
                if (it != wanted.end()) {
                    PIDLIST_ABSOLUTE id = nullptr;
                    if (SUCCEEDED(::SHGetIDListFromObject(child, &id)) && id)
                        found.push_back(id);
                    wanted.erase(it);   // found: the walk ends with the last of them
                }
            }
            ::CoTaskMemFree(raw);
            child->Release();
        }
    }
    all->Release();
    IShellItemArray* out = nullptr;
    if (!found.empty())
        ::SHCreateShellItemArrayFromIDLists((UINT)found.size(), (PCIDLIST_ABSOLUTE_ARRAY)found.data(), &out);
    for (PIDLIST_ABSOLUTE id : found)
        ::CoTaskMemFree(id);
    return out;
}

// The $I record of each entry whose $R item is gone. Neither the copy engine
// (deleting for good) nor the bin's own Restore verb took it:
// an orphan the bin no longer lists.
void drop_orphan_records(const std::vector<std::wstring>& entries)
{
    for (const std::wstring& e : entries) {
        const size_t cut = e.find_last_of(L'\\');
        if (cut == std::wstring::npos || e.compare(cut + 1, 2, L"$R") != 0)
            continue;
        if (::GetFileAttributesW(long_path(e).c_str()) != INVALID_FILE_ATTRIBUTES)
            continue;   // the item is still there (refused, cancelled): so is its record, rightly
        std::wstring record = e;
        record[cut + 2]     = L'I';
        ::DeleteFileW(long_path(record).c_str());
    }
}

// `work` in an apartment of its own; `done(ok)` back on the frame thread.
void off_thread(std::function<bool(HWND)> work, std::function<void(bool)> done)
{
    const HWND owner = owner_window();
    work::run("bin: off_thread", [work, done, owner] {
        bool ok = false;
        {
            Apartment apartment;
            ok = work(owner);
        }
        if (done)
            dil::post([done, ok] { done(ok); });
    });
}

} // namespace

void drop_orphans(const std::vector<std::wstring>& entries) { drop_orphan_records(entries); }

bool in_bin(const std::wstring& path)
{
    return is_top(path) || bin_at(path) != std::wstring::npos;
}

bool is_top(const std::wstring& path)
{
    return same(path, shellfolder::kRecycleBin);
}

bool none_for(const std::wstring&) { return false; }

std::wstring entry_of(const std::wstring& path)
{
    // X:\$RECYCLE.BIN\<sid>\$Rxxx\more: the entry is the part after the sid.
    const size_t at = bin_at(path);
    if (at == std::wstring::npos)
        return std::wstring();
    const size_t sid = path.find(L'\\', at + 1);
    if (sid == std::wstring::npos)
        return std::wstring();
    const size_t entry = path.find(L'\\', sid + 1);
    if (entry == std::wstring::npos)
        return std::wstring();
    const size_t more = path.find(L'\\', entry + 1);
    if (more == std::wstring::npos)
        return std::wstring();   // the entry itself, not inside it
    return path.substr(0, more);
}

std::wstring original_of(const std::wstring& entry)
{
    // The record beside "$Rxxx.ext" is "$Ixxx.ext": version 1 holds the path in
    // 260 UTF-16 units after 24 bytes, version 2 (Windows 10 on) its length at
    // byte 24 and the path after it.
    const size_t cut = entry.find_last_of(L'\\');
    if (cut == std::wstring::npos || entry.compare(cut + 1, 2, L"$R") != 0)
        return std::wstring();
    std::wstring record = entry;
    record[cut + 2]     = L'I';
    // (Through the long form, as drop_orphan_records(): an item with a long
    // extension has a record path past MAX_PATH. The buffer is the heap's:
    // 64 KB on the stack of whatever thread asked.)
    const HANDLE f = ::CreateFileW(long_path(record).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return std::wstring();
    std::vector<unsigned char> raw(24 + 4 + 2 * 32768, 0);
    unsigned char*             buf = raw.data();
    DWORD                      got = 0;
    if (!::ReadFile(f, buf, (DWORD)raw.size(), &got, nullptr))
        got = 0;
    ::CloseHandle(f);
    if (got < 24 + 2)
        return std::wstring();
    long long version = 0;
    std::memcpy(&version, buf, 8);
    const wchar_t* text  = nullptr;
    size_t         units = 0;
    if (version == 2 && got >= 28) {
        int len = 0;
        std::memcpy(&len, buf + 24, 4);
        text  = (const wchar_t*)(buf + 28);
        units = len > 0 ? std::min<size_t>((size_t)len, (got - 28) / 2) : 0;
    } else if (version == 1) {
        text  = (const wchar_t*)(buf + 24);
        units = std::min<size_t>(260, (got - 24) / 2);
    }
    std::wstring out;
    for (size_t i = 0; i < units && text[i]; ++i)
        out += text[i];
    return out;
}

namespace {

// Whether anything has `dir` open: it cannot be opened with no sharing then.
// A folder that is not there (any more) is free.
bool held_open(const std::wstring& dir)
{
    const HANDLE h = ::CreateFileW(long_path(dir).c_str(), FILE_LIST_DIRECTORY, 0, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        ::CloseHandle(h);
        return false;
    }
    return ::GetLastError() == ERROR_SHARING_VIOLATION;
}

} // namespace

void restore(const std::vector<std::wstring>& entries, std::function<void(bool)> done, const std::wstring& wait_free)
{
    off_thread([entries, wait_free](HWND owner) {
        // The window's watch lets go a moment after it left: waited for, then
        // one Restore (it was tried up to twelve times, and an answer of Skip
        // to the bin's clash question brought the question back each time).
        if (!wait_free.empty())
            for (int waited = 0; waited < 3000 && held_open(wait_free); waited += 50)
                ::Sleep(50);
        IShellItemArray* items = items_of(entries);
        if (!items)
            return false;   // none of them is in the bin (any more)
        // The bin's own "Restore": the record goes and a clash is asked about.
        IContextMenu* menu = nullptr;
        if (SUCCEEDED(items->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&menu))) && menu) {
            const HMENU m = ::CreatePopupMenu();
            if (m && SUCCEEDED(menu->QueryContextMenu(m, 0, 1, 0x7FFF, CMF_NORMAL))) {
                CMINVOKECOMMANDINFO ci{};
                ci.cbSize = sizeof ci;
                ci.hwnd   = owner;
                ci.lpVerb = "undelete";
                ci.nShow  = SW_SHOWNORMAL;
                menu->InvokeCommand(&ci);
            }
            if (m)
                ::DestroyMenu(m);
            menu->Release();
        }
        items->Release();
        // Done when no entry is left where it was (one skipped at a clash is).
        bool left = false;
        for (const std::wstring& e : entries)
            left = left || ::GetFileAttributesW(long_path(e).c_str()) != INVALID_FILE_ATTRIBUTES;
        drop_orphan_records(entries);
        return !left;
    }, std::move(done));
}

void purge(const std::vector<std::wstring>& entries, std::function<void(bool)> done)
{
    off_thread([entries](HWND owner) {
        IShellItemArray* items = items_of(entries);
        if (!items)
            return true;   // none of them in the bin any more: gone, as asked (nothing to tell)
        // Asked already (Filo's own question): the engine asks nothing more.
        bool            ok = false;
        IFileOperation* op = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) && op) {
            op->SetOperationFlags(FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT);
            if (owner)
                op->SetOwnerWindow(owner);
            if (SUCCEEDED(op->DeleteItems(items)) && SUCCEEDED(op->PerformOperations())) {
                BOOL aborted = FALSE;
                op->GetAnyOperationsAborted(&aborted);
                ok = !aborted;
            }
            op->Release();
        }
        items->Release();
        drop_orphan_records(entries);
        return ok;
    }, std::move(done));
}

void empty(std::function<void(bool)> done)
{
    off_thread([](HWND owner) {
        // Asked already: no second question. (An empty bin answers
        // E_UNEXPECTED: that is no failure to tell.)
        if (SUCCEEDED(::SHEmptyRecycleBinW(owner, nullptr, SHERB_NOCONFIRMATION)))
            return true;
        SHQUERYRBINFO info{};
        info.cbSize = sizeof info;
        return SUCCEEDED(::SHQueryRecycleBinW(nullptr, &info)) && info.i64NumItems == 0;
    }, std::move(done));
}

} // namespace bin
} // namespace fx

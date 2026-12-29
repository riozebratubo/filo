// The system's half of the jobs on Windows -- see src/jobs_impl.h: the shell's
// file engine (IFileOperation) and the sink it reports to, the properties
// written through handles, the look at another process. Each is the code
// src/jobs.cpp had, moved.

#include "src/jobs_impl.h"

#include "src/bin.h"
#include "src/fastops.h"
#include "src/listing.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <winioctl.h>

#include <cwchar>
#include <unordered_map>

namespace fx {
namespace jobs {
namespace impl {

static_assert(sys::kOpSilent == FOF_SILENT && sys::kOpKeepBoth == FOF_RENAMEONCOLLISION && sys::kOpNoConfirm == FOF_NOCONFIRMATION &&
              sys::kOpAllowUndo == FOF_ALLOWUNDO && sys::kOpMakeFolders == FOF_NOCONFIRMMKDIR &&
              sys::kOpWarnForGood == FOF_WANTNUKEWARNING && sys::kOpRecycle == FOFX_RECYCLEONDELETE &&
              sys::kOpUndoRecord == FOFX_ADDUNDORECORD && sys::kOpKeepExtensions == FOFX_PRESERVEFILEEXTENSIONS,
              "jobs_impl.h: the engine's flags");

std::wstring error_text(HRESULT hr)
{
    wchar_t* text = nullptr;
    ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                     (DWORD)hr, 0, (LPWSTR)&text, 0, nullptr);
    std::wstring out = text ? text : L"";
    if (text)
        ::LocalFree(text);
    while (!out.empty() && (out.back() == L'\n' || out.back() == L'\r' || out.back() == L' '))
        out.pop_back();
    if (out.empty()) {
        wchar_t buf[32];
        swprintf(buf, 32, L"Error 0x%08X", (unsigned)hr);
        out = buf;
    }
    return out;
}


namespace {

std::wstring path_of(IShellItem* item)
{
    std::wstring out;
    PWSTR        raw = nullptr;
    if (item && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) && raw)
        out = raw;
    ::CoTaskMemFree(raw);
    return out;
}

std::vector<uint8_t> pidl_of(IShellItem* item)
{
    std::vector<uint8_t> out;
    PIDLIST_ABSOLUTE     pidl = nullptr;
    if (item && SUCCEEDED(::SHGetIDListFromObject(item, &pidl)) && pidl) {
        const UINT n = ::ILGetSize(pidl);
        out.assign((const uint8_t*)pidl, (const uint8_t*)pidl + n);
        ::CoTaskMemFree(pidl);
    }
    return out;
}

const HRESULT kCancel = HRESULT_FROM_WIN32(ERROR_CANCELLED);

// What the engine says as it works: the item now, how far, and what it made
// where (for the journal); it also pauses and stops the job.
class Sink final : public IFileOperationProgressSink
{
public:
    Sink(Job& j, const std::vector<Leaf>& leaves) : j_(j)
    {
        for (size_t i = 0; i < leaves.size(); ++i)
            if (!leaves[i].skip && !leaves[i].src.empty())
                top_[upper(leaves[i].src)] = i;
            else if (!leaves[i].skip && !leaves[i].pidl.empty())   // a restore: known by where it goes back to
                back_[upper(join(leaves[i].dest_dir, leaves[i].name))] = i;
    }

    std::vector<journal::Pair> pairs;
    HRESULT                    first_error = S_OK;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (riid == IID_IUnknown || riid == IID_IFileOperationProgressSink) {
            *out = static_cast<IFileOperationProgressSink*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)::InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override { return (ULONG)::InterlockedDecrement(&refs_); }   // on the stack

    HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return go(); }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT hr, IShellItem*) override { return note(hr); }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR name) override { return pre(item, name); }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr, IShellItem* made) override
    {
        return post(item, hr, made);
    }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR name) override { return pre(item, name); }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr, IShellItem* made) override
    {
        return post(item, hr, made);
    }
    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD, IShellItem* item) override { return pre(item, nullptr); }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem* item, HRESULT hr, IShellItem* made) override
    {
        note(hr);
        if (SUCCEEDED(hr) && made) {
            const std::wstring src = path_of(item);
            if (top_.count(upper(src))) {
                journal::Pair p;
                p.from = src;
                p.pidl = pidl_of(made);   // where it is in the Recycle Bin
                if (!p.pidl.empty())
                    pairs.push_back(std::move(p));
                else
                    j_.undid.push_back(src);   // deleted for good (too big for the bin): undone all the same
            }
        } else if (SUCCEEDED(hr)) {
            const std::wstring src = path_of(item);
            if (top_.count(upper(src)))
                j_.undid.push_back(src);
        }
        return go();
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return go(); }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT hr, IShellItem*) override
    {
        return note(hr);
    }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT total, UINT so_far) override
    {
        j_.work_total = total;
        j_.work_done  = so_far;
        return go();
    }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }

private:
    HRESULT go() { return gate(j_) ? S_OK : kCancel; }
    HRESULT note(HRESULT hr)
    {
        if (FAILED(hr) && hr != kCancel && first_error == S_OK)
            first_error = hr;
        return S_OK;
    }
    HRESULT pre(IShellItem* item, LPCWSTR name)
    {
        PWSTR raw = nullptr;
        if (name && *name)
            set_item(j_, name);
        else if (item && SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &raw)) && raw)
            set_item(j_, raw);
        ::CoTaskMemFree(raw);
        return go();
    }
    HRESULT post(IShellItem* item, HRESULT hr, IShellItem* made)
    {
        note(hr);
        if (SUCCEEDED(hr) && made) {
            const std::wstring src = path_of(item);
            if (top_.count(upper(src))) {
                journal::Pair p;
                p.from = src;
                p.to   = path_of(made);
                if (!p.to.empty())
                    pairs.push_back(std::move(p));
            } else if (!back_.empty()) {
                journal::Pair p;   // out of the Recycle Bin: "...\$Rxxx" -> where it was
                p.from = src;
                p.to   = path_of(made);
                if (!p.to.empty() && back_.count(upper(p.to)))
                    pairs.push_back(std::move(p));
            }
        }
        return go();
    }

    Job&                                    j_;
    LONG                                    refs_ = 1;
    std::unordered_map<std::wstring, size_t> top_;
    std::unordered_map<std::wstring, size_t> back_;
};

IShellItem* item_of(const std::wstring& path)
{
    IShellItem* item = nullptr;
    ::SHCreateItemFromParsingName(long_path(path).c_str(), nullptr, IID_PPV_ARGS(&item));
    if (!item)
        ::SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    return item;
}

} // namespace

// The leaves through the engine. False when it failed or was cancelled.
bool perform(Job& j, Kind kind, const std::vector<Leaf>& leaves, uint32_t flags, std::vector<journal::Pair>& pairs)
{
    IFileOperation* op = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) || !op) {
        j.error = L"The Windows file engine could not be started";
        return false;
    }
    op->SetOperationFlags(flags);
    if (j.owner)
        op->SetOwnerWindow((HWND)j.owner);
    hold_folders(j);   // (Windows' engine moves and removes folders as it comes to them)
    Sink  sink(j, leaves);
    DWORD cookie = 0;
    op->Advise(&sink, &cookie);

    std::unordered_map<std::wstring, IShellItem*> folders;
    auto folder = [&](const std::wstring& dir) -> IShellItem* {
        const std::wstring k  = upper(dir);
        const auto         it = folders.find(k);
        if (it != folders.end())
            return it->second;
        if (os::attrs(long_path(dir)) == INVALID_FILE_ATTRIBUTES)
            make_folders(dir);   // a folder an undo goes back into
        IShellItem* f = item_of(dir);
        folders[k]    = f;
        return f;
    };

    // `refused`: found, but not taken by the engine -- where it goes could not
    // be made or opened, or the engine would not queue it. They were passed
    // over without a count: with other items queued the job ended "Done".
    // `unnamed`: there, under a name or a path the shell cannot take -- a
    // device's name ("aux", "con.txt"), a dot or a space at its end. They were
    // counted with the missing ones: "1 item was no longer there", of an item
    // still in the list.
    int queued = 0, missing = 0, refused = 0, unnamed = 0;
    std::vector<std::wstring> from_bin;   // Restore: where each item is in the Recycle Bin ("...\$Rxxx")
    for (const Leaf& l : leaves) {
        if (l.skip)
            continue;
        IShellItem* item = nullptr;
        if (!l.pidl.empty())
            ::SHCreateItemFromIDList((PCIDLIST_ABSOLUTE)l.pidl.data(), IID_PPV_ARGS(&item));
        else
            item = item_of(l.src);
        if (!item) {
            if (l.pidl.empty() && os::attrs(long_path(l.src)) != INVALID_FILE_ATTRIBUTES) {
                ++unnamed;
                continue;
            }
            ++missing;   // gone since it was selected, cut or copied: said at the end
            j.gone.push_back(l.pidl.empty() ? l.src : join(l.dest_dir, l.name));
            continue;
        }
        if (kind == Kind::Restore && !l.pidl.empty()) {
            const std::wstring in_bin = path_of(item);
            if (!in_bin.empty())
                from_bin.push_back(in_bin);
        }
        HRESULT     hr   = E_FAIL;
        const wchar_t* name = l.name.empty() ? nullptr : l.name.c_str();
        switch (kind) {
        case Kind::Copy:
            if (IShellItem* to = folder(l.dest_dir))
                hr = op->CopyItem(item, to, name, nullptr);
            break;
        case Kind::Move:
        case Kind::Restore:
            if (IShellItem* to = folder(l.dest_dir))
                hr = op->MoveItem(item, to, name, nullptr);
            break;
        default:
            hr = op->DeleteItem(item, nullptr);
            break;
        }
        if (SUCCEEDED(hr))
            ++queued;
        else
            ++refused;
        item->Release();
    }
    // What the engine would not take, said in the job's own words. To the
    // Recycle Bin, both kinds are items the bin has no place for (a path too
    // long for its record is refused when queued), and deleting for good --
    // Filo's own engine, by the disk -- takes them: said, since "could not be
    // started" told nobody what to do next.
    const int    not_taken = refused + unnamed;
    std::wstring not_taken_said;
    if (not_taken > 0) {
        const bool one = not_taken == 1;
        if (kind == Kind::Recycle)
            not_taken_said = (one ? std::wstring(L"1 item") : std::to_wstring(not_taken) + L" items") +
                             L" could not go to the Recycle Bin (a name or a path Windows cannot put there): \"Delete for good\" removes " +
                             (one ? L"it" : L"them");
        else if (unnamed > 0 && refused == 0)
            not_taken_said = (one ? std::wstring(L"1 item has") : std::to_wstring(not_taken) + L" items have") +
                             L" a name Windows cannot work with (a device's name, or a dot or a space at its end)";
        else
            not_taken_said = one ? std::wstring(L"1 item could not be started") : std::to_wstring(not_taken) + L" items could not be started";
    }
    bool ok = false;
    if (queued > 0) {
        const HRESULT hr = op->PerformOperations();
        BOOL aborted = FALSE;
        op->GetAnyOperationsAborted(&aborted);
        ok = SUCCEEDED(hr) && !aborted && sink.first_error == S_OK;
        if (j.cancel || hr == kCancel)
            j.cancelled = true;
        else if (sink.first_error != S_OK)
            j.error = error_text(sink.first_error);
        else if (FAILED(hr))
            j.error = error_text(hr);
        else if (aborted)
            j.cancelled = true;
        // The rest was done, and the job says what was not: it ended "Done"
        // with fewer items than it was given, without a word.
        if (ok && (missing > 0 || not_taken > 0)) {
            std::wstring said = missing > 0 ? gone_text((size_t)missing) : std::wstring();
            if (not_taken > 0)
                said += (said.empty() ? L"" : L"; ") + not_taken_said;
            ok      = false;
            j.error = said + L"; the rest was done";
        }
        // Out of the bin: the engine moves the item and leaves its record
        // ("$Ixxx") behind, which the bin no longer lists (src/bin.h).
        if (!from_bin.empty())
            bin::drop_orphans(from_bin);
    } else if (unnamed > 0 || (not_taken > 0 && kind == Kind::Recycle))
        j.error = not_taken_said + (missing > 0 ? L"; " + gone_text((size_t)missing) : std::wstring());
    else
        // (Found, and none taken: for a copy, a move or a restore it is the
        // folder they go into that could not be made or opened.)
        j.error = refused > 0 && missing == 0 && (kind == Kind::Copy || kind == Kind::Move || kind == Kind::Restore)
                      ? L"The folder it goes into could not be opened"
                      : L"Nothing could be found to work on";
    op->Unadvise(cookie);
    for (auto& f : folders)
        if (f.second)
            f.second->Release();
    op->Release();
    pairs = std::move(sink.pairs);
    return ok;
}


namespace {

FILETIME ft(uint64_t v)
{
    FILETIME f;
    f.dwLowDateTime  = (DWORD)v;
    f.dwHighDateTime = (DWORD)(v >> 32);
    return f;
}

// CfSetPinState (cldapi.dll, Windows 10 1709 and later), looked up once.
using PinFn = HRESULT(WINAPI*)(HANDLE, int, int, LPOVERLAPPED);
PinFn pin_fn()
{
    static PinFn fn = [] {
        HMODULE m = ::LoadLibraryExW(L"cldapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return m ? (PinFn)(void*)::GetProcAddress(m, "CfSetPinState") : (PinFn) nullptr;
    }();
    return fn;
}

// `path` is a link -- a symbolic link or a junction, a name standing for
// another item -- not merely a reparse point: a OneDrive placeholder is one
// too, and it is the file itself.
bool is_name_link(const std::wstring& path)
{
    const HANDLE h = ::CreateFileW(long_path(path).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    FILE_ATTRIBUTE_TAG_INFO t{};
    const bool link = ::GetFileInformationByHandleEx(h, FileAttributeTagInfo, &t, sizeof t) &&
                      (t.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(t.ReparseTag);
    ::CloseHandle(h);
    return link;
}

} // namespace

// One item to `want`: the dates given, the basic attributes, compression,
// encryption and the cloud pin. `set_*` say which dates; `exact`: every one,
// and attributes exactly as `want.attrs` (an undo). False with `why` on a failure.
bool apply_meta(const std::wstring& path, const journal::Meta& want, bool set_c, bool set_m, bool set_a,
                uint32_t on, uint32_t off, int compress, int encrypt, int pin, std::wstring& why)
{
    const std::wstring lp  = long_path(path);
    DWORD              cur = os::attrs(lp);
    if (cur == INVALID_FILE_ATTRIBUTES) {
        why = error_text(HRESULT_FROM_WIN32(os::last_error()));
        return false;
    }
    const bool ro  = (cur & FILE_ATTRIBUTE_READONLY) != 0;
    bool       ok  = true;

    // Encryption and compression need the item writable for a moment.
    const bool enc_now  = (cur & FILE_ATTRIBUTE_ENCRYPTED) != 0;
    const bool comp_now = (cur & FILE_ATTRIBUTE_COMPRESSED) != 0;
    const bool do_enc   = encrypt >= 0 && (encrypt == 1) != enc_now;
    const bool do_comp  = compress >= 0 && (compress == 1) != comp_now && !(encrypt == 1);
    // A link is the link here, as for every other attribute: the editor shows
    // its own, and the undo reads its own. Compression went through a handle
    // on what it points to, and encryption by its path: the TARGET was
    // compressed or encrypted, the link read as unchanged, and an undo left
    // the target so. Compression now goes through the link's own handle;
    // encryption, which Windows does only by path, is refused for a link.
    const bool link = (cur & FILE_ATTRIBUTE_REPARSE_POINT) && (do_enc || do_comp) && is_name_link(path);
    if ((do_enc || do_comp) && ro) {
        // (Nothing left but read-only: "normal", since 0 would change nothing.)
        // (Through the item's own handle, as every attribute written here: a
        // link is the link -- read by GetFileAttributesW as itself, it was
        // written by path, the way that reached a link's target in fastops.)
        const DWORD writable = cur & ~FILE_ATTRIBUTE_READONLY & (kBasicAttrs | kKeptAttrs);
        fastops::set_item_attrs(path, writable);
    }
    if (do_enc && link) {
        why = encrypt == 1 ? L"Not encrypted: it is a link, and encrypting it would encrypt what it points to"
                           : L"Not decrypted: it is a link, and decrypting it would decrypt what it points to";
        ok  = false;
    } else if (do_enc) {
        if (!(encrypt == 1 ? ::EncryptFileW(lp.c_str()) : ::DecryptFileW(lp.c_str(), 0))) {
            why = (encrypt == 1 ? L"Could not encrypt: " : L"Could not decrypt: ") +
                  error_text(HRESULT_FROM_WIN32(os::last_error()));
            ok  = false;
        }
    }
    if (do_comp) {
        const HANDLE h = ::CreateFileW(lp.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | (link ? FILE_FLAG_OPEN_REPARSE_POINT : 0u),
                                       nullptr);
        USHORT format = compress == 1 ? COMPRESSION_FORMAT_DEFAULT : COMPRESSION_FORMAT_NONE;
        DWORD  got    = 0;
        if (h == INVALID_HANDLE_VALUE ||
            !::DeviceIoControl(h, FSCTL_SET_COMPRESSION, &format, sizeof format, nullptr, 0, &got, nullptr)) {
            why = (compress == 1 ? L"Could not compress: " : L"Could not uncompress: ") +
                  error_text(HRESULT_FROM_WIN32(os::last_error()));
            ok  = false;
        }
        if (h != INVALID_HANDLE_VALUE)
            ::CloseHandle(h);
    }

    // The dates and the cloud pin, through one handle that only writes attributes.
    if (set_c || set_m || set_a || pin >= 0) {
        const HANDLE h = ::CreateFileW(lp.c_str(), FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                       FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            why = error_text(HRESULT_FROM_WIN32(os::last_error()));
            ok  = false;
        } else {
            if (set_c || set_m || set_a) {
                const FILETIME c = ft(want.created), m = ft(want.modified), a = ft(want.accessed);
                if (!::SetFileTime(h, set_c ? &c : nullptr, set_a ? &a : nullptr, set_m ? &m : nullptr)) {
                    why = L"Could not set the dates: " + error_text(HRESULT_FROM_WIN32(os::last_error()));
                    ok  = false;
                }
            }
            if (pin >= 0) {
                // 0 unspecified, 1 pinned, 2 unpinned: CF_PIN_STATE's numbers.
                // Each item by itself, a folder too (no CF_SET_PIN_FLAG_RECURSE):
                // what is inside is set only with "Also apply to everything
                // inside", item by item (expand()), each journaled with its own
                // state. Recursive, a folder's pin changed all it held unasked,
                // undo gave them all the folder's old state, and with the box
                // every subfolder did its whole tree again.
                const PinFn f = pin_fn();
                if (!f || FAILED(f(h, pin, 0, nullptr))) {
                    why = L"Could not change whether it is kept on this device";
                    ok  = false;
                }
            }
            ::CloseHandle(h);
        }
    }

    // The basic attributes last (read-only goes back on only now).
    cur = os::attrs(lp);
    if (cur != INVALID_FILE_ATTRIBUTES) {
        uint32_t basic = (cur & kBasicAttrs);
        if (ro)
            basic |= FILE_ATTRIBUTE_READONLY;   // as it was, unless told otherwise below
        basic = (basic & ~off) | on;
        const uint32_t all = basic | (cur & kKeptAttrs);   // (read just above: a pin set here is in it)
        if (basic != (cur & kBasicAttrs) && !fastops::set_item_attrs(path, all)) {
            why = L"Could not set the attributes: " + error_text(HRESULT_FROM_WIN32(os::last_error()));
            ok  = false;
        }
    }
    return ok;
}

namespace sys {

long hr_of(uint32_t error) { return HRESULT_FROM_WIN32(error); }

// The Recycle Bin's limit for the volume `path` is on: what its Properties
// window sets ("Maximum size"), kept for each volume by its GUID under the
// user's BitBucket key -- megabytes, and whether deletes skip the bin there.
// A volume never set up has no record: then what Windows starts it with, a
// tenth of the volume's first 40 GB and a twentieth of the rest. A drive that
// has no bin at all (a share, most removable drives) is not asked: UINT64_MAX.
uint64_t bin_room(const std::wstring& path)
{
    if (path.size() < 3 || path[1] != L':')
        return UINT64_MAX;
    wchar_t root[4] = { path[0], L':', L'\\', 0 };
    if (::GetDriveTypeW(root) != DRIVE_FIXED)
        return UINT64_MAX;
    wchar_t volume[64] = {};   // "\\?\Volume{GUID}\"
    if (!::GetVolumeNameForVolumeMountPointW(root, volume, 64))
        return UINT64_MAX;
    const wchar_t* open  = wcschr(volume, L'{');
    const wchar_t* close = open ? wcschr(open, L'}') : nullptr;
    if (!close)
        return UINT64_MAX;
    const std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket\\Volume\\" +
                             std::wstring(open, (size_t)(close - open + 1));
    DWORD megabytes = 0, nuke = 0, size = sizeof(DWORD);
    const bool has_nuke = ::RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"NukeOnDelete", RRF_RT_REG_DWORD, nullptr, &nuke, &size) ==
                          ERROR_SUCCESS;
    if (has_nuke && nuke)
        return 0;
    size = sizeof(DWORD);
    if (::RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"MaxCapacity", RRF_RT_REG_DWORD, nullptr, &megabytes, &size) == ERROR_SUCCESS)
        return (uint64_t)megabytes << 20;
    ULARGE_INTEGER total{};
    if (!::GetDiskFreeSpaceExW(root, nullptr, &total, nullptr))
        return UINT64_MAX;
    const uint64_t first = 40ull << 30;
    return total.QuadPart <= first ? total.QuadPart / 10 : first / 10 + (total.QuadPart - first) / 20;
}

// The Filo window in front owns the shell's dialogs.
void* front_window()
{
    const HWND fg = ::GetForegroundWindow();
    DWORD      pid = 0;
    if (fg)
        ::GetWindowThreadProcessId(fg, &pid);
    return pid == ::GetCurrentProcessId() ? fg : nullptr;
}

bool thread_begin() { return SUCCEEDED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)); }

void thread_end(bool begun)
{
    if (begun)
        ::CoUninitialize();
}

// (Windows' engine asks in its own name, through the job's owner window.)
void thread_job(Job&) {}

} // namespace sys

} // namespace impl

bool filo_alive(unsigned long pid)
{
    if (pid == 0 || pid == os::pid())
        return false;   // this process just started: an entry of its own number is an old one
    // A leaf of a full path, upper case.
    auto leaf = [](const wchar_t* p, DWORD n) {
        std::wstring s(p, n);
        const size_t cut = s.find_last_of(L'\\');
        if (cut != std::wstring::npos)
            s.erase(0, cut + 1);
        if (!s.empty())
            ::CharUpperBuffW(&s[0], (DWORD)s.size());
        return s;
    };
    // This program's own name: a portable copy renamed ("filo-1.2.exe") is a
    // Filo too. (Paths past MAX_PATH: the buffer is the longest Windows has.)
    static const std::wstring own = [&] {
        std::vector<wchar_t> buf(32768);
        const DWORD          n = ::GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
        return n > 0 && n < buf.size() ? leaf(buf.data(), n) : std::wstring(L"FILO.EXE");
    }();
    const HANDLE h = ::OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return os::last_error() == ERROR_ACCESS_DENIED;   // there, and not ours to look into: left alone
    std::vector<wchar_t> image(32768);
    DWORD                n       = (DWORD)image.size();
    const bool           running = ::WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    const bool           named   = running && ::QueryFullProcessImageNameW(h, 0, image.data(), &n);
    ::CloseHandle(h);
    if (!running)
        return false;
    if (!named)
        return true;   // running, its name not told: taken as a Filo (nothing of it is deleted)
    // A number Windows gave to some other program since: not a Filo.
    const std::wstring name = leaf(image.data(), n);
    return name == own || name == L"FILO.EXE";
}


// (Windows' engine asks about its own failures: there is no such window to answer.)
void fail_answer(int) {}

} // namespace jobs
} // namespace fx

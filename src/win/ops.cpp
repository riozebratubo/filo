// File operations -- see ops.h.

#include "src/ops.h"
#include "src/work.h"

#include "src/devclip.h"
#include "src/listing.h"
#include "src/mtp.h"
#include "src/watch.h"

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
#include <atomic>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace fx {
namespace bridge {
// (src/bridge.h; pane 0 = the window in front.)
void note(int pane, const std::string& text, int ms);
} // namespace bridge

namespace ops {

namespace {

// The Filo window in front, to own the shell's dialogs; null when it is not ours.
HWND owner_window()
{
    const HWND w   = ::GetForegroundWindow();
    DWORD      pid = 0;
    if (w)
        ::GetWindowThreadProcessId(w, &pid);
    return pid == ::GetCurrentProcessId() ? w : nullptr;
}

IShellItem* item_of(const std::wstring& path)
{
    IShellItem* item = nullptr;
    ::SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    return item;
}

// Runs `fill`'s operations on a thread of their own (an apartment: the engine's
// dialogs live there), then says how it went on the frame thread.
// `held`: a folder renamed -- Filo's own watches under it let it go meanwhile
// (watch::hold_off: Windows refuses to rename a folder while anything under
// it is open, and a window showing a subfolder held one); `held_to`: where
// it is once renamed.
// What `fill` answers: nothing to do (it failed, or refused), the engine is to
// run what it queued, or it did the work itself (kDone: an item the shell
// cannot name).
enum { kNothing = 0, kQueued = 1, kDone = 2 };

void run(DWORD flags, std::function<int(IFileOperation*)> fill, Done done, std::wstring held = std::wstring(),
         std::wstring held_to = std::wstring())
{
    const HWND owner = owner_window();
    work::run("ops: item_of", [flags, fill, done, owner, held, held_to] {
        watch::Hold   hold = held.empty() ? watch::Hold() : watch::hold_off({ held });
        bool          ok = false;
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        IFileOperation* op = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) && op) {
            op->SetOperationFlags(flags);
            if (owner)
                op->SetOwnerWindow(owner);
            const int filled = fill(op);
            if (filled == kDone)
                ok = true;
            else if (filled == kQueued && SUCCEEDED(op->PerformOperations())) {
                BOOL aborted = FALSE;
                op->GetAnyOperationsAborted(&aborted);
                ok = !aborted;
            }
            op->Release();
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        // (A change of case only: the folders under it are where they were.)
        if (ok && !held_to.empty() &&
            ::CompareStringOrdinal(held.c_str(), (int)held.size(), held_to.c_str(), (int)held_to.size(), TRUE) != CSTR_EQUAL &&
            ::GetFileAttributesW(long_path(held).c_str()) == INVALID_FILE_ATTRIBUTES)
            hold.moved(held, held_to);
        hold.release();
        if (done)
            dil::post([done, ok] { done(ok); });
    });
}

const DWORD kUndoable = FOF_ALLOWUNDO | FOFX_ADDUNDORECORD | FOF_NOCONFIRMMKDIR;

UINT drop_effect_format()
{
    static const UINT f = ::RegisterClipboardFormatW(L"Preferred DropEffect");   // CFSTR_PREFERREDDROPEFFECT
    return f;
}

// The clipboard, opened: another program holding it for a moment (a clipboard
// manager reading what was just copied) is waited for, a tenth of a second at
// most -- a copy or a paste at that moment did nothing, and said nothing.
HWND g_clip_window = nullptr;   // set_clip_window()

bool open_clip()
{
    for (int i = 0; i < 10; ++i) {
        if (::OpenClipboard(g_clip_window))
            return true;
        ::Sleep(10);
    }
    return false;
}

} // namespace

std::wstring free_name(const std::wstring& dir, const std::wstring& stem, const std::wstring& ext)
{
    std::wstring base = dir;
    if (!base.empty() && base.back() != L'\\')
        base += L'\\';
    // The folder's names that start with the stem, read once ("New folder*"):
    // each name tried was a look at the disk -- 41 trips on a share for "New
    // folder (41)". (A name taken after this is still refused where it is
    // made: NewItem, the rename's own check.) Short (8.3) names are not
    // asked for: a long name the system gave a short one never clashes with
    // a "stem (n)" here. Not listable: a look per name, as before.
    std::unordered_map<std::wstring, bool> taken;
    bool                                   listed = false;
    {
        WIN32_FIND_DATAW fd;
        const HANDLE     h = ::FindFirstFileExW(long_path(base + stem + L"*").c_str(), FindExInfoBasic, &fd,
                                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            listed = true;
            do {
                std::wstring k = fd.cFileName;
                fold(k);
                taken.emplace(std::move(k), true);
            } while (::FindNextFileW(h, &fd));
            // (Cut short -- a share gone for a moment: a look per name.)
            listed = ::GetLastError() == ERROR_NO_MORE_FILES;
            ::FindClose(h);
        } else
            listed = ::GetLastError() == ERROR_FILE_NOT_FOUND;   // none of that start: every name free
    }
    for (int n = 1; n < 10000; ++n) {
        const std::wstring name = n == 1 ? stem + ext : stem + L" (" + std::to_wstring(n) + L")" + ext;
        if (listed) {
            std::wstring k = name;
            fold(k);
            if (!taken.count(k))
                return name;
        } else if (::GetFileAttributesW(long_path(base + name).c_str()) == INVALID_FILE_ATTRIBUTES)
            return name;
    }
    return stem + ext;
}

namespace {

// A device's operation that did not work, said in the status bar of the
// window in front (the shell's engine shows its own errors; the device's
// went unsaid: a rename on a locked phone just snapped back).
void say_device_error(const std::string& what, const std::wstring& error)
{
    const std::string text = what + (error.empty() ? std::string() : ": " + narrow(error));
    dil::post([text] { bridge::note(0, text, 8000); });
}

// A device's folder (src/mtp.h): its names as the engine keeps them, upper case.
std::unordered_map<std::wstring, bool> device_names(const std::wstring& dir)
{
    std::unordered_map<std::wstring, bool> out;
    Listing           l;
    std::atomic<bool> never(false);
    if (mtp::list(dir, l, never))
        for (const Entry& e : l.entries) {
            std::wstring n(l.name(e), e.len);
            fold(n);
            out.emplace(std::move(n), true);
        }
    return out;
}

std::wstring device_leaf(const std::wstring& path)
{
    const size_t cut = path.find_last_of(L'\\');
    return cut == std::wstring::npos ? path : path.substr(cut + 1);
}

// Whether `a` and `b` are one and the same item on the disk (another case of
// its name, or its 8.3 short name): the same volume and file id -- the whole
// 128-bit id (FILE_ID_INFO): ReFS ids do not fit in BY_HANDLE_FILE_INFORMATION's
// 64 bits, and two items there could seem one. A volume that does not answer
// FileIdInfo is asked for the 64-bit one, as before.
bool same_item(const std::wstring& a, const std::wstring& b)
{
    struct Id
    {
        bool        whole = false;
        FILE_ID_INFO info{};
        BY_HANDLE_FILE_INFORMATION old{};
    };
    auto id = [](const std::wstring& p, Id& out) {
        const HANDLE h = ::CreateFileW(long_path(p).c_str(), FILE_READ_ATTRIBUTES,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                       FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return false;
        out.whole     = ::GetFileInformationByHandleEx(h, FileIdInfo, &out.info, sizeof out.info) != 0;
        const bool ok = out.whole || ::GetFileInformationByHandle(h, &out.old) != 0;
        ::CloseHandle(h);
        return ok;
    };
    Id x, y;
    if (!id(a, x) || !id(b, y))
        return false;
    if (x.whole && y.whole)
        return x.info.VolumeSerialNumber == y.info.VolumeSerialNumber &&
               memcmp(&x.info.FileId, &y.info.FileId, sizeof x.info.FileId) == 0;
    if (x.whole != y.whole)
        return false;   // (one volume answers it and the other does not: not one volume)
    return x.old.dwVolumeSerialNumber == y.old.dwVolumeSerialNumber && x.old.nFileIndexHigh == y.old.nFileIndexHigh &&
           x.old.nFileIndexLow == y.old.nFileIndexLow;
}

} // namespace

void new_item(const std::wstring& dir, const std::wstring& name, bool folder, MadeDone done)
{
    // A name something has now is refused (asked on the worker: on a share
    // each look is a trip). Left to the engine, a folder of that name was
    // "made" by merging into it (a file's name brought its Replace question),
    // and the journal named that item: the next Ctrl+Z sent the OTHER one to
    // the Recycle Bin.
    auto taken_note = [name] {
        const std::string text = "Not made: an item called " + narrow(name) + " is already there";
        dil::post([text] { bridge::note(0, text, 6000); });
    };
    if (mtp::is_mtp(dir)) {
        work::run("ops: new_item", [dir, name, folder, done, taken_note] {
            std::wstring made, error;
            std::wstring key = name;
            fold(key);
            bool ok = false;
            if (device_names(dir).count(key))
                taken_note();
            else {
                ok = folder ? mtp::make_folder(dir, name, made, error) : mtp::make_file(dir, name, made, error);
                if (!ok)
                    say_device_error("Could not make " + narrow(name), error);
            }
            // The path the device gave it (the engine's own), not the one asked for.
            if (done)
                dil::post([done, ok, made] { done(ok, made); });
        });
        return;
    }
    std::wstring path = dir;
    if (!path.empty() && path.back() != L'\\')
        path += L'\\';
    path += name;
    run(kUndoable, [dir, name, folder, path, taken_note](IFileOperation* op) {
        if (::GetFileAttributesW(long_path(path).c_str()) != INVALID_FILE_ATTRIBUTES) {
            taken_note();
            return (int)kNothing;
        }
        IShellItem* where = item_of(dir);
        if (!where)
            return (int)kNothing;
        const HRESULT hr = op->NewItem(where, folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, name.c_str(),
                                       nullptr, nullptr);
        where->Release();
        return SUCCEEDED(hr) ? (int)kQueued : (int)kNothing;
    }, [done, path](bool ok) {
        if (done)
            done(ok, path);
    });
}

// New items one at a time: the next one's free name is looked for once the
// one before is made (two Ctrl+Shift+N in a row both found "New folder" free).
std::mutex g_new_m;

void new_free_item(const std::wstring& dir, const std::wstring& stem, const std::wstring& ext, bool folder,
                   std::function<void(bool ok, const std::wstring& name)> done)
{
    const HWND owner = owner_window();
    work::run("ops: new_item", [dir, stem, ext, folder, done, owner] {
        bool         ok = false;
        std::wstring name;
        // A device's folder: the first name it does not have, made by the engine.
        if (mtp::is_mtp(dir)) {
            std::lock_guard<std::mutex> one(g_new_m);
            const auto taken = device_names(dir);
            for (int n = 1; n < 10000; ++n) {
                name = n == 1 ? stem + ext : stem + L" (" + std::to_wstring(n) + L")" + ext;
                std::wstring k = name;
                fold(k);
                if (!taken.count(k))
                    break;
            }
            std::wstring made, error;
            ok = folder ? mtp::make_folder(dir, name, made, error) : mtp::make_file(dir, name, made, error);
            if (!ok)
                say_device_error("Could not make " + narrow(name), error);
            if (done)
                dil::post([done, ok, name] { done(ok, name); });
            return;
        }
        {
            std::lock_guard<std::mutex> one(g_new_m);
            // Looked for here, not on the frame thread: on a share each name tried is a trip.
            name                = free_name(dir, stem, ext);
            const HRESULT co    = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            IFileOperation* op  = nullptr;
            if (SUCCEEDED(::CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) && op) {
                op->SetOperationFlags(kUndoable);
                if (owner)
                    op->SetOwnerWindow(owner);
                if (IShellItem* where = item_of(dir)) {
                    if (SUCCEEDED(op->NewItem(where, folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL,
                                              name.c_str(), nullptr, nullptr)) &&
                        SUCCEEDED(op->PerformOperations())) {
                        BOOL aborted = FALSE;
                        op->GetAnyOperationsAborted(&aborted);
                        ok = !aborted;
                    }
                    where->Release();
                }
                op->Release();
            }
            if (SUCCEEDED(co))
                ::CoUninitialize();
        }
        if (done)
            dil::post([done, ok, name] { done(ok, name); });
    });
}

namespace {

// Where `path` is once renamed to `new_name` ("" with no folder in it).
std::wstring renamed_path(const std::wstring& path, const std::wstring& new_name)
{
    const size_t cut = path.find_last_of(L'\\');
    return cut == std::wstring::npos ? std::wstring() : path.substr(0, cut + 1) + new_name;
}

} // namespace

void rename(const std::wstring& path, const std::wstring& new_name, Done done)
{
    if (mtp::is_mtp(path)) {
        work::run("ops: rename", [path, new_name, done] {
            std::wstring made, error;
            const bool   ok = mtp::rename(path, new_name, made, error);
            if (!ok)
                say_device_error("Could not rename to " + narrow(new_name), error);
            if (done)
                dil::post([done, ok] { done(ok); });
        });
        return;
    }
    run(kUndoable, [path, new_name](IFileOperation* op) {
        // A name another item has is refused here (asked on this worker: on a
        // share each look is a trip). Left to the engine, its question renamed
        // a file to "b (2).txt" or merged a folder into the other one -- and
        // the journal said "a -> b", so Ctrl+Z renamed the OTHER item.
        // Another case of its own name (or its short name) is the item itself.
        const size_t cut = path.find_last_of(L'\\');
        if (cut != std::wstring::npos) {
            const std::wstring to = path.substr(0, cut + 1) + new_name;
            if (::GetFileAttributesW(long_path(to).c_str()) != INVALID_FILE_ATTRIBUTES && !same_item(path, to)) {
                const std::string text = "Not renamed: an item called " + narrow(new_name) + " is already there";
                dil::post([text] { bridge::note(0, text, 6000); });
                return (int)kNothing;
            }
        }
        IShellItem* item = item_of(path);
        if (!item) {
            // An item the shell cannot name -- "aux", "con.txt" and the other
            // device names, made by a program that writes "\\?\" paths: it is
            // on the disk, and the disk renames it (as a batch rename and an
            // undo do, rename_many()). Nothing was done, and nothing said: the
            // one file a rename is most wanted for kept its name. Gone
            // meanwhile, or refused: said.
            const std::wstring to = renamed_path(path, new_name);
            DWORD              e  = ERROR_FILE_NOT_FOUND;
            if (!to.empty() && ::GetFileAttributesW(long_path(path).c_str()) != INVALID_FILE_ATTRIBUTES) {
                if (::MoveFileExW(long_path(path).c_str(), long_path(to).c_str(), 0)) {
                    ::SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, path.substr(0, path.find_last_of(L'\\')).c_str(),
                                     nullptr);
                    return (int)kDone;
                }
                e = ::GetLastError();
            }
            wchar_t* said = nullptr;
            ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0,
                             (LPWSTR)&said, 0, nullptr);
            std::wstring why = said ? said : L"";
            if (said)
                ::LocalFree(said);
            while (!why.empty() && (why.back() == L'\n' || why.back() == L'\r' || why.back() == L' ' || why.back() == L'.'))
                why.pop_back();
            const std::string text = "Not renamed: " + (why.empty() ? "error " + std::to_string(e) : narrow(why));
            dil::post([text] { bridge::note(0, text, 6000); });
            return (int)kNothing;
        }
        const HRESULT hr = op->RenameItem(item, new_name.c_str(), nullptr);
        item->Release();
        return SUCCEEDED(hr) ? (int)kQueued : (int)kNothing;
    }, std::move(done), path, renamed_path(path, new_name));
}

void rename_many(std::vector<std::pair<std::wstring, std::wstring>> pairs, ManyDone done)
{
    work::run("ops: rename_many", [pairs, done]() mutable {   // (its pairs are put in order, below)
        using Pair = std::pair<std::wstring, std::wstring>;
        // Filo's own watches under the folders renamed let them go meanwhile (ops::run()).
        watch::Hold hold;
        if (!pairs.empty() && !mtp::is_mtp(pairs[0].first)) {
            std::vector<std::wstring> from;
            for (const auto& pr : pairs)
                from.push_back(pr.first);
            hold = watch::hold_off(from);
        }
        std::vector<Pair> renamed;
        bool              all = true;
        // Each item is renamed once, straight to its new name, in an order in
        // which that name is free: an item whose new name another of them
        // still has waits for that one ("a" to "b" after "b" to "c"). Only a
        // ring of names ("a" to "b", "b" to "a") needs one of its items out of
        // the way first, under a temporary name in its folder. (Every item
        // went through a temporary name: two renames each, twice the changes
        // for every window watching, and a Filo killed between the two
        // passes left them all under names nobody knew.)
        const size_t n = pairs.size();
        auto upper = [](std::wstring s) {
            if (!s.empty())
                ::CharUpperBuffW(&s[0], (DWORD)s.size());
            return s;
        };
        auto folder_of = [](const std::wstring& p) {
            const size_t cut = p.find_last_of(L'\\');
            return cut == std::wstring::npos ? std::wstring() : p.substr(0, cut + 1);   // (with its '\')
        };
        auto leaf_of = [](const std::wstring& p) {
            const size_t cut = p.find_last_of(L'\\');
            return cut == std::wstring::npos ? p : p.substr(cut + 1);
        };
        // Each to its new name beside where it is now: the new path's folder
        // may already be written as an ancestor renamed in this batch will be
        // (an undo's), and that folder does not exist until the end.
        for (auto& pr : pairs)
            pr.second = folder_of(pr.first) + leaf_of(pr.second);
        // The deepest first: an item under a folder of the batch is renamed
        // while that folder still has the name its path says.
        {
            std::vector<size_t> depth(n, 0);
            std::vector<size_t> idx(n);
            for (size_t i = 0; i < n; ++i) {
                idx[i] = i;
                for (wchar_t ch : pairs[i].first)
                    depth[i] += ch == L'\\' ? 1 : 0;
            }
            std::stable_sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return depth[a] > depth[b]; });
            std::vector<Pair> sorted;
            sorted.reserve(n);
            for (size_t i : idx)
                sorted.push_back(std::move(pairs[i]));
            pairs.swap(sorted);
        }
        std::unordered_map<std::wstring, size_t> by_name;   // the name an item has now -> which item
        by_name.reserve(n);
        for (size_t i = 0; i < n; ++i)
            if (pairs[i].first != pairs[i].second)
                by_name.emplace(upper(pairs[i].first), i);
        const size_t        kNone = (size_t)-1;
        std::vector<size_t> holder(n, kNone);   // the item that has this one's new name now
        for (size_t i = 0; i < n; ++i) {
            if (pairs[i].first == pairs[i].second)
                continue;
            const auto it = by_name.find(upper(pairs[i].second));
            if (it != by_name.end() && it->second != i)   // (its own name in another case is no one else's)
                holder[i] = it->second;
        }
        std::vector<std::wstring> now(n);        // where each item is at this moment
        for (size_t i = 0; i < n; ++i)
            now[i] = pairs[i].first;
        std::vector<uint8_t> state(n, 0);        // 0 to do, 1 waiting on its holder, 2 done
        std::vector<Pair>    failed;             // left under a temporary name: from -> that name
        // A device's items are renamed by the engine (in their folder: a rename never moves them).
        const bool device = n > 0 && mtp::is_mtp(pairs[0].first);
        auto rename_one = [device](const std::wstring& from, const std::wstring& to) {
            if (device) {
                std::wstring made, error;
                return mtp::rename(from, device_leaf(to), made, error);
            }
            return ::MoveFileExW(long_path(from).c_str(), long_path(to).c_str(), 0) != 0;
        };
        auto move = [&](size_t i, const std::wstring& to) {
            if (!rename_one(now[i], to))
                return false;
            now[i] = to;
            return true;
        };
        std::vector<size_t> chain;
        for (size_t first = 0; first < n; ++first) {
            if (state[first] != 0 || pairs[first].first == pairs[first].second)
                continue;
            // Down the items that are in each other's way, to one whose name is free.
            chain.clear();
            for (size_t at = first;;) {
                state[at] = 1;
                chain.push_back(at);
                const size_t h = holder[at];
                if (h == kNone || state[h] == 2)
                    break;
                if (state[h] == 1) {
                    // A ring: the holder steps aside, and takes its own new
                    // name when the chain comes back to it. A short name: the
                    // item's own with a suffix passed 255 characters for a
                    // long one, and that item could not be renamed at all.
                    const size_t       cut = pairs[h].first.find_last_of(L'\\');
                    const std::wstring dir = cut == std::wstring::npos ? std::wstring() : pairs[h].first.substr(0, cut + 1);
                    move(h, dir + L"~filo-rename-" + std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(h) +
                                L".tmp");
                    break;
                }
                at = h;
            }
            // Back up the chain: each takes the name the one before it left.
            while (!chain.empty()) {
                const size_t k = chain.back();
                chain.pop_back();
                state[k] = 2;
                if (move(k, pairs[k].second))
                    renamed.push_back({ pairs[k].first, pairs[k].second });
                else {
                    all = false;
                    if (now[k] != pairs[k].first)
                        failed.push_back({ pairs[k].first, now[k] });
                }
            }
        }
        // 3: one that could not goes back to its old name -- once every other
        // has its new one, and when another took the old name meanwhile, to
        // "name (2)": never left under the temporary one.
        // Its paths are worked out where things are now: a folder above it
        // in the batch (shallower, so renamed after it) has its new name by
        // then, and a failed one above it is still under its temporary name.
        // (Its paths as the batch began named neither: both renames failed,
        // and the item stayed "~filo-rename-...tmp" for good.)
        std::unordered_map<std::wstring, std::wstring> leaf_now;   // upper(path as the batch began) -> its name now
        if (!failed.empty()) {
            for (const Pair& r : renamed)
                leaf_now[upper(r.first)] = leaf_of(r.second);
            for (const Pair& s : failed)
                leaf_now[upper(s.first)] = leaf_of(s.second);
        }
        // A path as the batch began, rebuilt a folder at a time with each one's name now.
        auto now_of = [&](const std::wstring& p) {
            std::wstring out;
            for (size_t start = 0;;) {
                const size_t       cut = p.find(L'\\', start);
                const std::wstring was = upper(p.substr(0, cut == std::wstring::npos ? p.size() : cut));
                const auto         it  = leaf_now.find(was);
                if (start > 0)
                    out += L'\\';
                out += it != leaf_now.end() ? it->second
                                            : p.substr(start, cut == std::wstring::npos ? std::wstring::npos : cut - start);
                if (cut == std::wstring::npos)
                    break;
                start = cut + 1;
            }
            return out;
        };
        // (Deepest first, as they failed: an item goes back into its folder
        // while that folder is where now_of() says, before it goes back too.)
        for (const Pair& s : failed) {
            const std::wstring from = now_of(s.first);
            const std::wstring dir  = folder_of(from);    // (with its '\')
            const std::wstring name = leaf_of(s.first);   // its old name
            if (rename_one(from, dir + name)) {
                leaf_now.erase(upper(s.first));
                continue;
            }
            bool is_dir;
            if (device) {
                mtp::Info info;
                is_dir = mtp::stat(from, info) && info.dir;
            } else {
                // (INVALID_FILE_ATTRIBUTES has every bit: not found is no folder.)
                const DWORD a = ::GetFileAttributesW(long_path(from).c_str());
                is_dir        = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
            }
            const size_t       dot  = is_dir ? std::wstring::npos : name.find_last_of(L'.');
            const std::wstring stem = dot == std::wstring::npos || dot == 0 ? name : name.substr(0, dot);
            const std::wstring ext  = dot == std::wstring::npos || dot == 0 ? std::wstring() : name.substr(dot);
            for (int n = 2; n < 1000; ++n) {
                const std::wstring free = stem + L" (" + std::to_wstring(n) + L")" + ext;
                if (rename_one(from, dir + free)) {
                    leaf_now[upper(s.first)] = free;
                    break;
                }
                if (device ? n > 50 : (::GetLastError() != ERROR_ALREADY_EXISTS && ::GetLastError() != ERROR_FILE_EXISTS))
                    break;
            }
        }
        // Each renamed item where it is once the whole batch is done: under a
        // folder renamed after it, its path says the folder's new name (what
        // an undo or a redo finds there). Shallowest first, so a folder's own
        // place is known before those under it are looked at.
        if (renamed.size() > 1) {
            std::stable_sort(renamed.begin(), renamed.end(), [](const Pair& a, const Pair& b) {
                return std::count(a.first.begin(), a.first.end(), L'\\') < std::count(b.first.begin(), b.first.end(), L'\\');
            });
            std::unordered_map<std::wstring, std::wstring> moved;   // old path (upper) -> where it is now
            for (Pair& r : renamed) {
                for (size_t cut = r.first.find_last_of(L'\\'); cut != std::wstring::npos && cut > 0;
                     cut = r.first.find_last_of(L'\\', cut - 1)) {
                    const auto it = moved.find(upper(r.first.substr(0, cut)));
                    if (it != moved.end()) {
                        r.second = it->second + L"\\" + leaf_of(r.second);
                        break;
                    }
                }
                moved.emplace(upper(r.first), r.second);
            }
        }
        // Shallowest first (as sorted above), each where it is at the end.
        for (const Pair& r : renamed)
            if (::CompareStringOrdinal(r.first.c_str(), (int)r.first.size(), r.second.c_str(), (int)r.second.size(), TRUE) != CSTR_EQUAL)
                hold.moved(r.first, r.second);
        hold.release();
        if (done)
            dil::post([done, renamed, all] { done(renamed, all); });
    });
}

// ---- the clipboard ---------------------------------------------------------------

bool clip_set(const std::vector<std::wstring>& paths, bool cut)
{
    if (paths.empty())
        return false;
    size_t chars = 1;   // the list's own terminator
    for (const std::wstring& p : paths)
        chars += p.size() + 1;
    const HGLOBAL files = ::GlobalAlloc(GHND, sizeof(DROPFILES) + chars * sizeof(wchar_t));
    const HGLOBAL how   = ::GlobalAlloc(GHND, sizeof(DWORD));
    if (!files || !how) {
        if (files) ::GlobalFree(files);
        if (how) ::GlobalFree(how);
        return false;
    }
    DROPFILES* df  = (DROPFILES*)::GlobalLock(files);
    DWORD*     eff = (DWORD*)::GlobalLock(how);
    if (!df || !eff) {
        if (df)
            ::GlobalUnlock(files);
        if (eff)
            ::GlobalUnlock(how);
        ::GlobalFree(files);
        ::GlobalFree(how);
        return false;
    }
    df->pFiles    = sizeof(DROPFILES);
    df->fWide     = TRUE;
    wchar_t* at   = (wchar_t*)((BYTE*)df + sizeof(DROPFILES));
    for (const std::wstring& p : paths) {
        memcpy(at, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
        at += p.size() + 1;
    }
    *at = L'\0';
    ::GlobalUnlock(files);
    *eff = cut ? DROPEFFECT_MOVE : (DROPEFFECT_COPY | DROPEFFECT_LINK);
    ::GlobalUnlock(how);

    if (!open_clip()) {
        ::GlobalFree(files);
        ::GlobalFree(how);
        return false;
    }
    ::EmptyClipboard();
    // (What the clipboard took is its own; what it refused is still Filo's to free.)
    const bool put = ::SetClipboardData(CF_HDROP, files) != nullptr;
    if (!put)
        ::GlobalFree(files);
    if (!::SetClipboardData(drop_effect_format(), how))
        ::GlobalFree(how);
    ::CloseClipboard();
    return put;
}

// (A phone's items Filo put there count: Filo can paste them.)
bool clip_has_files() { return ::IsClipboardFormatAvailable(CF_HDROP) != FALSE || devclip::on_clipboard(); }

bool clip_get(std::vector<std::wstring>& paths, bool& cut)
{
    paths.clear();
    cut = false;
    if (!clip_has_files() || !open_clip())
        return false;
    if (const HANDLE h = ::GetClipboardData(CF_HDROP)) {
        const HDROP drop = (HDROP)h;
        const UINT  n    = ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < n; ++i) {
            const UINT   len = ::DragQueryFileW(drop, i, nullptr, 0);
            std::wstring p(len, L'\0');
            ::DragQueryFileW(drop, i, &p[0], len + 1);
            paths.push_back(std::move(p));
        }
    }
    // (Another program's block: read only when it holds a DWORD.)
    const HANDLE how = ::GetClipboardData(drop_effect_format());
    if (how && ::GlobalSize(how) >= sizeof(DWORD)) {
        if (const DWORD* effect = (const DWORD*)::GlobalLock(how)) {
            cut = (*effect & DROPEFFECT_MOVE) != 0;
            ::GlobalUnlock(how);
        }
    }
    ::CloseClipboard();
    return !paths.empty();
}

uint32_t clip_serial() { return (uint32_t)::GetClipboardSequenceNumber(); }

void  set_clip_window(void* hwnd) { g_clip_window = (HWND)hwnd; }
void* clip_window() { return g_clip_window; }
void  clip_wake() {}

void clip_clear()
{
    if (open_clip()) {
        ::EmptyClipboard();
        ::CloseClipboard();
    }
}

} // namespace ops
} // namespace fx

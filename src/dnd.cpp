// Drag and drop the shell's way -- see dnd.h.

#include "src/dnd.h"

#include "src/bridge.h"
#include "src/devclip.h"
#include "src/listing.h"
#include "src/mtp.h"

#include "dil/runtime/dil.h"
#include "dil/support/dil_drop_win32.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace fx {
namespace dnd {

namespace {

// The shell's drop target for `path` -- a folder, a drive, a place the shell
// shows, or a file that takes drops (a .zip, a program) -- or null.
IDropTarget* shell_target(const std::wstring& path, HWND hwnd)
{
    if (path.empty())
        return nullptr;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(::SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl)
        return nullptr;
    IDropTarget*   t      = nullptr;
    IShellFolder*  parent = nullptr;
    PCUITEMID_CHILD child = nullptr;
    if (SUCCEEDED(::SHBindToParent(pidl, IID_PPV_ARGS(&parent), &child))) {
        parent->GetUIObjectOf(hwnd, 1, &child, IID_IDropTarget, nullptr, (void**)&t);
        parent->Release();
    }
    ::CoTaskMemFree(pidl);
    return t;
}

bool same_path(const std::wstring& a, const std::wstring& b)
{
    return a.size() == b.size() && ::CompareStringOrdinal(a.data(), (int)a.size(), b.data(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

// The paths of the files a drag carries (CF_HDROP); false when it has none.
bool hdrop_paths(IDataObject* d, std::vector<std::wstring>& out)
{
    FORMATETC fe{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM stg{};
    if (!d || FAILED(d->GetData(&fe, &stg)))
        return false;
    if (const HDROP drop = (HDROP)::GlobalLock(stg.hGlobal)) {
        const UINT n = ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < n; ++i) {
            const UINT   len = ::DragQueryFileW(drop, i, nullptr, 0);
            std::wstring p(len, L'\0');
            ::DragQueryFileW(drop, i, &p[0], len + 1);
            out.push_back(std::move(p));
        }
        ::GlobalUnlock(stg.hGlobal);
    }
    ::ReleaseStgMedium(&stg);
    return !out.empty();
}

// Tells the drag's source what the drop did (CFSTR_PERFORMEDDROPEFFECT and kin).
void set_effect(IDataObject* d, const wchar_t* format, DWORD effect)
{
    const HGLOBAL h = ::GlobalAlloc(GHND, sizeof(DWORD));
    if (!h)
        return;
    DWORD* const at = (DWORD*)::GlobalLock(h);
    if (!at) {
        ::GlobalFree(h);
        return;
    }
    *at = effect;
    ::GlobalUnlock(h);
    FORMATETC fe{ (CLIPFORMAT)::RegisterClipboardFormatW(format), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM stg{};
    stg.tymed   = TYMED_HGLOBAL;
    stg.hGlobal = h;
    if (FAILED(d->SetData(&fe, &stg, TRUE)))
        ::GlobalFree(h);
}

// Our own drag, while it is out.
bool                      g_dragging = false;
std::wstring              g_from;     // the folder of the window it came from
std::vector<std::wstring> g_items;
// The folder every one of its items is in; "" when they are in several (what
// a search of the subfolders found). A drop there is pointless -- not one
// into the window's folder by itself: a search's results dragged onto it,
// to bring them up out of their subfolders, were refused.
std::wstring              g_parent;
bool                      g_has_folder = false;   // one of them is a folder (start_drag: the list knows)

std::wstring parent_dir(const std::wstring& p)
{
    std::wstring s = p;
    while (s.size() > 3 && s.back() == L'\\')
        s.pop_back();
    const size_t cut = s.find_last_of(L'\\');
    if (cut == std::wstring::npos)
        return std::wstring();
    return cut == 2 && s[1] == L':' ? s.substr(0, 3) : s.substr(0, cut);
}

std::wstring common_parent(const std::vector<std::wstring>& items)
{
    std::wstring out;
    for (size_t i = 0; i < items.size(); ++i) {
        const std::wstring up = parent_dir(items[i]);
        if (i == 0)
            out = up;
        else if (!same_path(up, out))
            return std::wstring();
    }
    return out;
}

// The drop target of one Filo window.
class PaneTarget final : public IDropTarget
{
public:
    PaneTarget(HWND hwnd, const dil::WindowState* window) : hwnd_(hwnd), window_(window)
    {
        ::CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper_));
    }
    ~PaneTarget()
    {
        leave_inner();
        if (helper_)
            helper_->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *out = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)::InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG r = ::InterlockedDecrement(&refs_);
        if (r == 0)
            delete this;
        return (ULONG)r;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* d, DWORD keys, POINTL pt, DWORD* effect) override
    {
        if (data_)
            data_->Release();
        data_ = d;
        data_->AddRef();
        allowed_ = *effect;
        right_   = (keys & MK_RBUTTON) != 0;
        pane_    = bridge::pane_of_window(window_);
        dirs_known_ = false;   // looked up when the drag is first over the Pinned heading
        has_dirs_   = false;
        items_known_ = false;  // ...and over a phone's folder
        has_items_   = false;
        pointless_known_ = false;
        if (pane_)
            bridge::drag_enter(pane_);
        *effect = follow(keys, pt);
        if (helper_) {
            POINT p{ pt.x, pt.y };
            helper_->DragEnter(hwnd_, d, &p, *effect);   // the picture, and what a drop would do
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL pt, DWORD* effect) override
    {
        *effect = follow(keys, pt);
        if (helper_) {
            POINT p{ pt.x, pt.y };
            helper_->DragOver(&p, *effect);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override
    {
        if (helper_)
            helper_->DragLeave();
        leave_inner();
        end();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* d, DWORD keys, POINTL pt, DWORD* effect) override
    {
        const DWORD offered = *effect;
        *effect             = follow(keys, pt);
        if (helper_) {
            POINT p{ pt.x, pt.y };
            helper_->Drop(d, &p, *effect);
        }
        // Over the tree's Pinned heading: the folders are pinned.
        if (pane_ && bridge::drop_pins(pane_)) {
            std::vector<std::wstring> paths;
            if (*effect != DROPEFFECT_NONE && hdrop_paths(d, paths))
                bridge::pin_folders(paths);
            leave_inner();
            end();
            return S_OK;
        }
        // Files on disk copied or moved into a folder with the left button:
        // Filo's own job (the queue, its progress and conflicts, the undo
        // journal). The right button's menu, links, zips, programs and the
        // shell's places stay the shell's. A phone's items (Filo's own drag)
        // and anything into a phone's folder are always Filo's own job.
        if ((inner_ || device_) && (!right_ || device_) && (*effect == DROPEFFECT_COPY || *effect == DROPEFFECT_MOVE)) {
            std::vector<std::wstring> paths;
            const bool move = *effect == DROPEFFECT_MOVE;
            const std::wstring dest = device_ ? device_path_ : inner_path_;
            if ((devclip::paths_of(d, paths) || hdrop_paths(d, paths)) && bridge::drop_files(pane_, paths, dest, move)) {
                leave_inner();
                // A move done by the target: the source is not to delete anything.
                set_effect(d, L"Performed DropEffect", move ? DROPEFFECT_NONE : DROPEFFECT_COPY);
                set_effect(d, L"Logical Performed DropEffect", *effect);
                *effect = move ? DROPEFFECT_NONE : DROPEFFECT_COPY;
                end();
                return S_OK;
            }
        }
        if (device_) {
            leave_inner();   // into a phone's folder, and nothing Filo could take
            *effect = DROPEFFECT_NONE;
        } else if (inner_ && *effect != DROPEFFECT_NONE) {
            DWORD e = offered;
            inner_->Drop(d, keys, pt, &e);   // the shell does it: copies, moves, links, asks
            *effect = e;
            inner_->Release();
            inner_ = nullptr;
            inner_path_.clear();
        } else {
            leave_inner();
            *effect = DROPEFFECT_NONE;
        }
        end();
        return S_OK;
    }

private:
    // Where the drag is goes to the pane; the folder the window last named
    // gets the drag. The effect is what that folder's target says.
    DWORD follow(DWORD keys, POINTL pt)
    {
        if (!pane_)
            return DROPEFFECT_NONE;
        POINT p{ pt.x, pt.y };
        ::ScreenToClient(hwnd_, &p);
        bridge::drag_at(pane_, (float)p.x, (float)p.y);
        if (bridge::drop_pins(pane_)) {
            leave_inner();
            return has_dirs() ? DROPEFFECT_LINK : DROPEFFECT_NONE;
        }
        const std::wstring path = bridge::drop_path(pane_);
        // Our own items over the folder they are in, or over one of themselves
        // or a folder inside one of them (it cannot go into itself): nothing to do.
        bool pointless = path.empty();
        if (g_dragging && !pointless) {
            // Asked again only when the target or Ctrl changes: it was a test of
            // every dragged item at every mouse move (50,000 dragged, 50,000
            // compares a move, on the frame thread).
            const bool ctrl = (keys & MK_CONTROL) != 0;
            if (!pointless_known_ || pointless_ctrl_ != ctrl || !same_path(path, pointless_path_)) {
                // (With Ctrl held it is not: a copy beside the items, as Explorer makes.)
                bool p = !g_parent.empty() && same_path(path, g_parent) && !ctrl;
                for (size_t i = 0; i < g_items.size() && !p; ++i)
                    p = bridge::path_within(path, g_items[i]);
                pointless_known_ = true;
                pointless_ctrl_  = ctrl;
                pointless_path_  = path;
                pointless_was_   = p;
            }
            pointless = pointless_was_;
        }
        if (pointless) {
            leave_inner();
            return DROPEFFECT_NONE;
        }
        // A phone's folder: no shell target there -- Filo takes files and a
        // phone's items itself. Moved by default within one storage (the
        // device's own move), copied otherwise; Ctrl copies, Shift moves.
        if (mtp::is_mtp(path)) {
            leave_inner();
            mtp::Where w;
            if (!mtp::split(path, w) || !w.storage || !carries_items())
                return DROPEFFECT_NONE;
            device_      = true;
            device_path_ = path;
            const bool same = g_dragging && mtp::same_storage(g_from, path);
            DWORD e = (keys & MK_CONTROL) ? DROPEFFECT_COPY : (keys & MK_SHIFT) ? DROPEFFECT_MOVE
                    : same ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
            if (!(allowed_ & e))
                e = (allowed_ & DROPEFFECT_COPY) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
            return e;
        }
        DWORD e = allowed_;
        if (!inner_ || !same_path(path, inner_path_)) {
            leave_inner();
            inner_ = shell_target(path, hwnd_);
            if (!inner_)
                return DROPEFFECT_NONE;
            inner_path_ = path;
            if (FAILED(inner_->DragEnter(data_, keys, pt, &e))) {
                leave_inner();
                return DROPEFFECT_NONE;
            }
            return e;
        }
        inner_->DragOver(keys, pt, &e);
        return e;
    }

    // Whether the drag carries a folder: only then can the Pinned heading take
    // it. Asked of the disk once a drag, and only over that heading -- it was
    // asked for every item as the drag came in, on the frame thread.
    // Filo's own drag knows (the list said which rows are folders: nothing is
    // asked). Another program's: its first kAsked items at most are asked, and
    // a longer one is taken to hold a folder (the drop asks every item, off
    // the frame thread, and pins only the folders). Every item was asked here,
    // inside the drag's loop: 50,000 files from a share were seconds with Filo
    // and the program dragged from both frozen.
    bool has_dirs()
    {
        if (!dirs_known_) {
            dirs_known_ = true;
            if (g_dragging) {
                has_dirs_ = g_has_folder;
                return has_dirs_;
            }
            const size_t              kAsked = 200;
            std::vector<std::wstring> paths;
            if (hdrop_paths(data_, paths)) {
                for (size_t i = 0; i < paths.size() && i < kAsked && !has_dirs_; ++i) {
                    const DWORD a = ::GetFileAttributesW(long_path(paths[i]).c_str());
                    has_dirs_     = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
                }
                if (paths.size() > kAsked)
                    has_dirs_ = true;
            }
        }
        return has_dirs_;
    }

    // Whether the drag carries files or a phone's items (what a phone's folder takes).
    bool carries_items()
    {
        if (!items_known_) {
            items_known_ = true;
            FORMATETC files{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
            FORMATETC ours{ (CLIPFORMAT)devclip::format(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
            has_items_ = data_ && (data_->QueryGetData(&files) == S_OK || data_->QueryGetData(&ours) == S_OK);
        }
        return has_items_;
    }

    void leave_inner()
    {
        if (inner_) {
            inner_->DragLeave();
            inner_->Release();
        }
        inner_ = nullptr;
        inner_path_.clear();
        device_ = false;
        device_path_.clear();
    }

    void end()
    {
        if (data_)
            data_->Release();
        data_ = nullptr;
        if (pane_)
            bridge::drag_left(pane_);
        pane_ = 0;
    }

    HWND                    hwnd_;
    const dil::WindowState* window_;
    LONG                    refs_    = 1;
    IDropTargetHelper*      helper_  = nullptr;
    IDataObject*            data_    = nullptr;
    IDropTarget*            inner_   = nullptr;
    std::wstring            inner_path_;
    DWORD                   allowed_ = DROPEFFECT_NONE;
    int                     pane_    = 0;
    bool                    right_   = false;   // dragged with the right button: the shell's menu
    bool                    has_dirs_ = false;  // it carries a folder (the Pinned heading takes those)
    bool                    dirs_known_ = false;
    // Over a phone's folder: Filo's own target (no shell one there).
    bool                    device_ = false;
    std::wstring            device_path_;
    bool                    has_items_ = false, items_known_ = false;
    // Our own drag's last "nothing to do here" answer: for this target and Ctrl.
    bool                    pointless_known_ = false, pointless_ctrl_ = false, pointless_was_ = false;
    std::wstring            pointless_path_;
};

IDropTarget* make_target(HWND hwnd, const dil::WindowState* window)
{
    return new PaneTarget(hwnd, window);
}

// The drag's data when every path is right in `folder` (a folder on a disk or
// a share): the folder is parsed once and each item by its name in it. False
// when that does not apply (a search's results from several folders, a place
// the shell shows): the caller parses each path whole. True: tried this way --
// `data` is the object, or null; with items the folder no longer has, null
// and `missing` says how many (no drag: part of the selection would go).
bool data_in_folder(const std::vector<std::wstring>& paths, const std::wstring& folder, IDataObject*& data, size_t* missing)
{
    data = nullptr;
    if (folder.empty() || folder.compare(0, 2, L"::") == 0 || folder.compare(0, 6, L"shell:") == 0)
        return false;
    size_t f = folder.size();
    while (f > 0 && folder[f - 1] == L'\\')
        --f;
    if (f == 0)
        return false;
    std::vector<std::wstring> names;
    names.reserve(paths.size());
    for (const std::wstring& p : paths) {
        if (p.size() <= f + 1 || p[f] != L'\\' ||
            ::CompareStringOrdinal(p.data(), (int)f, folder.data(), (int)f, TRUE) != CSTR_EQUAL)
            return false;
        std::wstring name = p.substr(f + 1);
        if (name.empty() || name.find(L'\\') != std::wstring::npos)
            return false;
        names.push_back(std::move(name));
    }
    PIDLIST_ABSOLUTE parent = nullptr;
    if (FAILED(::SHParseDisplayName(folder.c_str(), nullptr, &parent, 0, nullptr)) || !parent)
        return false;
    IShellFolder* sf = nullptr;
    if (FAILED(::SHBindToObject(nullptr, parent, nullptr, IID_PPV_ARGS(&sf))) || !sf) {
        ::CoTaskMemFree(parent);
        return false;
    }
    std::vector<PITEMID_CHILD> kids;
    kids.reserve(names.size());
    size_t gone = 0;
    for (std::wstring& name : names) {
        PIDLIST_RELATIVE kid = nullptr;
        if (SUCCEEDED(sf->ParseDisplayName(nullptr, nullptr, &name[0], nullptr, &kid, nullptr)) && kid && ILIsChild(kid))
            kids.push_back((PITEMID_CHILD)kid);
        else {
            ::CoTaskMemFree(kid);
            ++gone;
        }
    }
    if (gone == 0 && !kids.empty()) {
        IShellItemArray* items = nullptr;
        if (SUCCEEDED(::SHCreateShellItemArray(parent, sf, (UINT)kids.size(), (PCUITEMID_CHILD_ARRAY)kids.data(), &items)) &&
            items) {
            items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data));
            items->Release();
        }
    } else if (missing)
        *missing = gone;
    for (PITEMID_CHILD kid : kids)
        ::CoTaskMemFree(kid);
    sf->Release();
    ::CoTaskMemFree(parent);
    return true;
}

// A drag waiting for the main window to run it.
struct Out
{
    IDataObject* data  = nullptr;
    ULONGLONG    since = 0;   // when it began to wait
};
Out g_out;

void run_out(void*)
{
    IDataObject* data = g_out.data;
    g_out.data        = nullptr;
    if (!data)
        return;
    // Let go already (a flick shorter than a frame): nothing to drag.
    const bool held = ((::GetAsyncKeyState(VK_LBUTTON) | ::GetAsyncKeyState(VK_RBUTTON)) & 0x8000) != 0;
    if (held) {
        g_dragging   = true;
        DWORD effect = DROPEFFECT_NONE;
        // A null source: the shell's own, which knows both buttons and Escape,
        // and draws the items' picture.
        ::SHDoDragDrop(::GetActiveWindow(), data, nullptr, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK,
                       &effect);
        g_dragging = false;
    }
    // (Either way: a flick kept its list of items -- 50,000 paths of a big
    // selection -- until the next drag.)
    g_items.clear();
    g_items.shrink_to_fit();
    g_from.clear();
    g_parent.clear();
    g_has_folder = false;
    data->Release();
}

} // namespace

void install()
{
    dil::desktop::win32::set_drop_target_maker(&make_target);
}

bool start_drag(const std::vector<std::wstring>& paths, const std::wstring& folder, size_t* missing, bool has_folder)
{
    if (missing)
        *missing = 0;
    if (paths.empty() || g_dragging)
        return false;
    // One still waiting to be run: a moment ago, it is about to be; longer,
    // its message was never served (the window it was posted to went) -- it
    // is given up, or no drag would start again until Filo is restarted.
    if (g_out.data) {
        if (::GetTickCount64() - g_out.since < 2000)
            return false;
        g_out.data->Release();
        g_out.data = nullptr;
    }
    std::vector<PIDLIST_ABSOLUTE> pidls;
    IDataObject*                  data = nullptr;
    // A phone's items: Filo's own data object (virtual files for other programs).
    if (mtp::is_mtp(paths[0]))
        data = devclip::make(paths, false);
    else if (data_in_folder(paths, folder, data, missing)) {
        // (All in the folder shown: that folder parsed once, each item by its
        // name in it -- not every item's whole path from the desktop down, a
        // few thousand of them a freeze before the drag began.)
        if (!data)
            return false;
    } else {
        for (const std::wstring& p : paths) {
            PIDLIST_ABSOLUTE pidl = nullptr;
            if (SUCCEEDED(::SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, nullptr)) && pidl)
                pidls.push_back(pidl);
        }
        // One the shell no longer finds (gone or renamed meanwhile): no drag. It
        // was left out, and the drop copied or moved part of the selection.
        // (Every one of them gone is said too: the drag did not start without a word.)
        if (pidls.size() < paths.size()) {
            if (missing)
                *missing = paths.size() - pidls.size();
            for (PIDLIST_ABSOLUTE pidl : pidls)
                ::CoTaskMemFree(pidl);
            return false;
        }
    }
    if (!pidls.empty()) {
        IShellItemArray* items = nullptr;
        if (SUCCEEDED(::SHCreateShellItemArrayFromIDLists((UINT)pidls.size(), (PCIDLIST_ABSOLUTE_ARRAY)pidls.data(),
                                                          &items))) {
            items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data));
            items->Release();
        }
    }
    for (PIDLIST_ABSOLUTE pidl : pidls)
        ::CoTaskMemFree(pidl);
    if (!data)
        return false;
    g_out.data  = data;
    g_out.since = ::GetTickCount64();
    g_from      = folder;
    g_items     = paths;
    g_parent    = common_parent(paths);
    g_has_folder = has_folder;
    if (!dil::desktop::win32::run_modal_drag(&run_out, nullptr)) {
        g_has_folder = false;
        g_out.data = nullptr;
        data->Release();
        g_items.clear();
        g_from.clear();
        g_parent.clear();
        return false;
    }
    return true;
}

} // namespace dnd
} // namespace fx

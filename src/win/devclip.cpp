// Device items to other programs and back -- see devclip.h.

#include "src/devclip.h"
#include "src/work.h"

#include "src/listing.h"
#include "src/mtp.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace fx {
namespace devclip {

namespace {

UINT cf(const wchar_t* name)
{
    return ::RegisterClipboardFormatW(name);
}

UINT cf_paths() { static const UINT f = cf(L"Filo.DevicePaths"); return f; }
// (Written out: the CFSTR_ names are TEXT() ones, narrow in a build without UNICODE.)
UINT cf_descriptor() { static const UINT f = cf(L"FileGroupDescriptorW"); return f; }
UINT cf_contents() { static const UINT f = cf(L"FileContents"); return f; }
UINT cf_effect() { static const UINT f = cf(L"Preferred DropEffect"); return f; }

// FILO_DEVCLIP_TRACE=<file>: what other programs ask of the data object, appended there.
// (tracing(): asked before a trace line's arguments are worked out -- a
// process's name, a format's -- which they were at every ask, switched on or not.)
const wchar_t* trace_path()
{
    // Asked once, on whichever thread asks first -- COM's, a stream's lane:
    // a function's static is made by one of them while the others wait (a
    // buffer filled at the first call raced them). A path of any length.
    static const std::wstring path = [] {
        const DWORD n = ::GetEnvironmentVariableW(L"FILO_DEVCLIP_TRACE", nullptr, 0);
        if (n <= 1)
            return std::wstring();
        std::wstring s(n, L'\0');
        const DWORD got = ::GetEnvironmentVariableW(L"FILO_DEVCLIP_TRACE", &s[0], n);
        if (got == 0 || got >= n)
            return std::wstring();
        s.resize(got);
        return s;
    }();
    return path.c_str();
}

bool tracing() { return trace_path()[0] != 0; }

void trace(const char* fmt, ...)
{
    const wchar_t* path = trace_path();
    if (!path[0])
        return;
    char    buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"a") == 0 && f) {
        fprintf(f, "%s\n", buf);
        fclose(f);
    }
}

// A process's program name ("explorer.exe"); "" when it cannot be told.
std::wstring process_name(DWORD pid)
{
    std::wstring out;
    if (!pid)
        return out;
    const HANDLE p = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p)
        return out;
    // (A program deeper than MAX_PATH was "" here.)
    std::vector<wchar_t> buf(32768);
    DWORD                n = (DWORD)buf.size();
    if (::QueryFullProcessImageNameW(p, 0, buf.data(), &n)) {
        out.assign(buf.data(), n);
        const size_t cut = out.find_last_of(L'\\');
        if (cut != std::wstring::npos)
            out.erase(0, cut + 1);
    }
    ::CloseHandle(p);
    return out;
}

// The items right in `folder` (a rendered copy's top level), as whole paths.
// (Two copies of this loop read it with FindFirstFileW: no long form, and
// the 8.3 names asked for that nothing here uses.)
std::vector<std::wstring> folder_items(const std::wstring& folder)
{
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW          fd;
    const HANDLE h = ::FindFirstFileExW(long_path(folder + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
                                        nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE)
        return out;
    do {
        if (fd.cFileName[0] == L'.' && (!fd.cFileName[1] || (fd.cFileName[1] == L'.' && !fd.cFileName[2])))
            continue;
        out.push_back(folder + L"\\" + fd.cFileName);
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
    return out;
}

// ---- the thread the objects live on -------------------------------------------------

const UINT kRun = WM_APP + 0x51;

std::mutex              g_m;
std::condition_variable g_cv;
DWORD                   g_tid = 0;
bool                    g_up  = false;
Render                  g_render;   // set_renderer()

void loop()
{
    ::OleInitialize(nullptr);
    MSG msg;
    ::PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);   // its queue made before it is said to be up
    {
        std::lock_guard<std::mutex> g(g_m);
        g_tid = ::GetCurrentThreadId();
        g_up  = true;
    }
    g_cv.notify_all();
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == kRun && !msg.hwnd) {
            auto* fn = (std::function<void()>*)msg.lParam;
            (*fn)();
            delete fn;
            continue;
        }
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
    ::OleUninitialize();
}

void ensure_thread()
{
    std::unique_lock<std::mutex> lock(g_m);
    if (g_up)
        return;
    work::run("devclip: ensure_thread", [] { loop(); });
    g_cv.wait(lock, [] { return g_up; });
}

// `fn` on the objects' thread; waits for it.
void run_there(const std::function<void()>& fn)
{
    ensure_thread();
    if (::GetCurrentThreadId() == g_tid) {
        fn();
        return;
    }
    struct Wait
    {
        std::mutex              m;
        std::condition_variable cv;
        bool                    done = false;
    };
    auto w  = std::make_shared<Wait>();
    auto* f = new std::function<void()>([fn, w] {
        fn();
        std::lock_guard<std::mutex> g(w->m);
        w->done = true;
        w->cv.notify_all();
    });
    if (!::PostThreadMessageW(g_tid, kRun, 0, (LPARAM)f)) {
        delete f;
        return;
    }
    std::unique_lock<std::mutex> lock(w->m);
    w->cv.wait(lock, [&] { return w->done; });
}

// Filo's own work for the objects' thread (run_there) waiting in its queue:
// done now.
void run_waiting()
{
    MSG msg;
    while (::PeekMessageW(&msg, (HWND)-1, kRun, kRun, PM_REMOVE)) {
        auto* fn = (std::function<void()>*)msg.lParam;
        (*fn)();
        delete fn;
    }
}

// `fn` on a thread of its own, waited for here while the objects' thread
// still does what Filo's windows ask of it (run_waiting): a walk of the
// dragged phone folders took seconds on this thread, and a Ctrl+C or a drag
// in a window meanwhile froze Filo until it ended. (Joined: `fn` may hold
// references to the caller's.)
void run_off(const std::function<void()>& fn)
{
    struct State
    {
        std::mutex              m;
        std::condition_variable cv;
        bool                    done = false;
    };
    auto        s = std::make_shared<State>();
    std::thread t([s, &fn] {
        fn();
        std::lock_guard<std::mutex> g(s->m);
        s->done = true;
        s->cv.notify_all();
    });
    for (;;) {
        {
            std::unique_lock<std::mutex> l(s->m);
            if (s->cv.wait_for(l, std::chrono::milliseconds(15), [&] { return s->done; }))
                break;
        }
        run_waiting();
    }
    t.join();
}

// Another program's paste: the copy made by the renderer (a job), waited for
// here -- while the objects' thread still does what Filo's windows ask of it
// (put something on the clipboard, a drag's object, "is that copy whole?").
// The job ends on the frame thread, which may itself be waiting on this
// thread: the two waited for each other for good, and Filo froze.
bool render_waiting(const std::vector<std::wstring>& paths, std::wstring& folder)
{
    struct State
    {
        std::mutex              m;
        std::condition_variable cv;
        bool                    done = false, ok = false;
        std::wstring            folder;
    };
    auto         s      = std::make_shared<State>();
    const Render render = g_render;
    work::run("devclip: render_waiting", [s, paths, render] {
        std::wstring f;
        const bool   ok = render && render(paths, f);
        std::lock_guard<std::mutex> g(s->m);
        s->folder = f;
        s->ok     = ok;
        s->done   = true;
        s->cv.notify_all();
    });
    for (;;) {
        {
            std::unique_lock<std::mutex> l(s->m);
            if (s->cv.wait_for(l, std::chrono::milliseconds(15), [&] { return s->done; }))
                break;
        }
        run_waiting();
    }
    folder = s->folder;
    return s->ok;
}

// One helper thread a stream: the next chunk read while the other program
// takes this one (was a new thread for every chunk).
class Lane
{
public:
    Lane() : t_([this] { loop(); }) {}
    ~Lane()
    {
        wait();
        {
            std::lock_guard<std::mutex> g(m_);
            quit_ = true;
        }
        cv_.notify_all();
        t_.join();
    }
    void start(std::function<void()> fn)
    {
        wait();
        {
            std::lock_guard<std::mutex> g(m_);
            fn_ = std::move(fn);
        }
        cv_.notify_all();
    }
    void wait()
    {
        std::unique_lock<std::mutex> l(m_);
        cv_.wait(l, [&] { return !fn_; });
    }
    // As wait(), doing meanwhile what Filo's windows ask of the objects'
    // thread (run_waiting): a stream's read is a device round trip, and they
    // waited for it behind another program's copy.
    void wait_serving()
    {
        for (;;) {
            {
                std::unique_lock<std::mutex> l(m_);
                if (cv_.wait_for(l, std::chrono::milliseconds(15), [&] { return !fn_; }))
                    return;
            }
            run_waiting();
        }
    }

private:
    void loop()
    {
        std::unique_lock<std::mutex> l(m_);
        for (;;) {
            cv_.wait(l, [&] { return quit_ || fn_; });
            if (!fn_)
                return;
            std::function<void()> fn = fn_;
            l.unlock();
            fn();
            l.lock();
            fn_ = nullptr;
            cv_.notify_all();
        }
    }
    std::mutex              m_;
    std::condition_variable cv_;
    std::function<void()>   fn_;
    bool                    quit_ = false;
    std::thread             t_;   // last: the rest is made before it runs
};

// ---- one file's bytes, as a stream ----------------------------------------------------

class DevStream final : public IStream
{
public:
    DevStream(std::unique_ptr<mtp::Reader> r, std::wstring name) : r_(std::move(r)), name_(std::move(name))
    {
        size_ = r_->size();
    }
    ~DevStream() { ahead_.wait(); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (riid == IID_IUnknown || riid == IID_IStream || riid == IID_ISequentialStream) {
            *out = static_cast<IStream*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)::InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG n = ::InterlockedDecrement(&refs_);
        if (!n)
            delete this;
        return (ULONG)n;
    }

    HRESULT STDMETHODCALLTYPE Read(void* pv, ULONG cb, ULONG* read) override
    {
        trace("Read %lu at %llu of %llu", cb, (unsigned long long)pos_, (unsigned long long)size_);
        ULONG done = 0;
        while (done < cb && pos_ < size_) {
            if (pos_ < at_ || pos_ >= at_ + buf_.size()) {
                if (!fill(pos_)) {
                    if (read)
                        *read = done;
                    return done ? S_OK : STG_E_READFAULT;
                }
            }
            const size_t off  = (size_t)(pos_ - at_);
            const ULONG  take = (ULONG)std::min<uint64_t>(cb - done, buf_.size() - off);
            memcpy((uint8_t*)pv + done, buf_.data() + off, take);
            done += take;
            pos_ += take;
        }
        if (read)
            *read = done;
        return done < cb ? S_FALSE : S_OK;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* now) override
    {
        // (An origin that is none of the three is refused, as IStream says: it
        // was taken as the end.)
        if (origin != STREAM_SEEK_SET && origin != STREAM_SEEK_CUR && origin != STREAM_SEEK_END)
            return STG_E_INVALIDFUNCTION;
        int64_t base = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? (int64_t)pos_ : (int64_t)size_;
        int64_t to   = base + move.QuadPart;
        if (to < 0)
            return STG_E_INVALIDFUNCTION;
        pos_ = (uint64_t)to;
        if (now)
            now->QuadPart = pos_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream* to, ULARGE_INTEGER cb, ULARGE_INTEGER* read, ULARGE_INTEGER* written) override
    {
        if (!to)
            return STG_E_INVALIDPOINTER;
        // What was read and what was written, each as it was: a failed or
        // short write is the caller's error (it was S_OK, all of it "written").
        uint64_t             left = cb.QuadPart, got_total = 0, put_total = 0;
        HRESULT              hr = S_OK;
        std::vector<uint8_t> tmp(1 << 20);
        while (left) {
            ULONG         got = 0;
            const HRESULT rh  = Read(tmp.data(), (ULONG)std::min<uint64_t>(left, tmp.size()), &got);
            if (FAILED(rh)) {
                hr = rh;
                break;
            }
            if (!got)
                break;
            got_total += got;
            ULONG         put = 0;
            const HRESULT wh  = to->Write(tmp.data(), got, &put);
            put_total += put;
            if (FAILED(wh) || put < got) {
                hr = FAILED(wh) ? wh : STG_E_MEDIUMFULL;
                break;
            }
            left -= got;
        }
        if (read)
            read->QuadPart = got_total;
        if (written)
            written->QuadPart = put_total;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Revert() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* s, DWORD flag) override
    {
        memset(s, 0, sizeof *s);
        s->type           = STGTY_STREAM;
        s->cbSize.QuadPart = size_;
        if (!(flag & STATFLAG_NONAME)) {
            s->pwcsName = (LPOLESTR)::CoTaskMemAlloc((name_.size() + 1) * sizeof(wchar_t));
            if (s->pwcsName)
                memcpy(s->pwcsName, name_.c_str(), (name_.size() + 1) * sizeof(wchar_t));
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }

private:
    // The chunk at `at` into the buffer (the one read ahead, when it is that),
    // and the next one asked for meanwhile: the reader reads while the other
    // program writes.
    bool fill(uint64_t at)
    {
        ahead_.wait_serving();
        if (next_at_ == at && next_ok_ && !next_.empty()) {
            buf_.swap(next_);
            at_ = at;
        } else {
            buf_.resize((size_t)std::min<uint64_t>(kChunk, size_ - at));
            // (Read on the lane too, waited for serving Filo's windows.)
            uint32_t got  = 0;
            bool     read = false;
            ahead_.start([&] { read = r_->read(at, buf_.data(), (uint32_t)buf_.size(), got); });
            ahead_.wait_serving();
            if (!read || !got) {
                // Nothing kept: the buffer was resized and partly written for
                // `at`, still counted as the chunk at at_ -- a seek back into
                // that range was handed those bytes.
                buf_.clear();
                at_      = 0;
                next_at_ = ~0ull;
                return false;
            }
            buf_.resize(got);
            at_ = at;
        }
        next_ok_ = false;
        next_at_ = at_ + buf_.size();
        if (next_at_ < size_) {
            const uint64_t from = next_at_;
            ahead_.start([this, from] {
                next_.resize((size_t)std::min<uint64_t>(kChunk, size_ - from));
                uint32_t got = 0;
                next_ok_ = r_->read(from, next_.data(), (uint32_t)next_.size(), got);
                next_.resize(got);
            });
        }
        return true;
    }

    static const uint32_t        kChunk = 4u << 20;
    LONG                         refs_ = 1;
    std::unique_ptr<mtp::Reader> r_;
    std::wstring                 name_;
    uint64_t                     size_ = 0, pos_ = 0, at_ = 0;
    std::vector<uint8_t>         buf_, next_;
    uint64_t                     next_at_ = ~0ull;
    std::atomic<bool>            next_ok_{ false };
    Lane                         ahead_;   // last: gone first, while the buffers are still there
};

// A stream of a device file, living on the objects' thread, as a reference
// the calling thread may use. Null when the file cannot be opened.
IStream* make_stream(const std::wstring& path, const std::wstring& name)
{
    IStream* marshaled = nullptr;
    IStream* direct    = nullptr;
    const bool here    = ::GetCurrentThreadId() == g_tid;
    run_there([&] {
        std::wstring error;
        auto         r = mtp::open_reader(path, error);
        if (!r)
            return;
        auto* s = new DevStream(std::move(r), name);
        if (here) {
            direct = s;
            return;
        }
        if (FAILED(::CoMarshalInterThreadInterfaceInStream(IID_IStream, s, &marshaled)))
            marshaled = nullptr;
        s->Release();
    });
    if (here)
        return direct;
    IStream* out = nullptr;
    if (marshaled && FAILED(::CoGetInterfaceAndReleaseStream(marshaled, IID_IStream, (void**)&out)))
        out = nullptr;
    return out;
}

// ---- the data object ----------------------------------------------------------------------

struct Item
{
    std::wstring rel;    // its path under the drop ("DCIM\a.jpg")
    std::wstring path;   // its device path
    bool         dir = false;
    uint64_t     size = 0;
    int64_t      mtime = 0;
};

// The copy another program's paste made of a clipboard object's items: read
// by any thread without going to the objects' thread (prune_clip_copies, a
// paste in Filo), which may be busy with another program's copy.
struct ClipState
{
    std::mutex   m;
    std::wstring folder;           // "" until a copy is whole
    HWND         owner = nullptr;  // the clipboard's owner once it was put there
};

// A new block with `n` bytes of `data` (null `data`: a source block that could
// not be locked -- nothing made).
HGLOBAL global_of(const void* data, size_t n)
{
    if (n && !data)
        return nullptr;
    const HGLOBAL h = ::GlobalAlloc(GHND, n ? n : 1);
    if (h && n) {
        void* const to = ::GlobalLock(h);
        if (!to) {
            ::GlobalFree(h);
            return nullptr;
        }
        memcpy(to, data, n);
        ::GlobalUnlock(h);
    }
    return h;
}

// A copy of block `src`, whole (nullptr when it cannot be read).
HGLOBAL global_copy(HGLOBAL src)
{
    const SIZE_T      n    = ::GlobalSize(src);
    const void* const from = ::GlobalLock(src);
    const HGLOBAL     out  = global_of(from, n);
    if (from)
        ::GlobalUnlock(src);
    return out;
}

class DevData final : public IDataObject
{
public:
    DevData(std::vector<std::wstring> paths, bool cut) : paths_(std::move(paths)), cut_(cut) {}
    ~DevData()
    {
        for (auto& s : stored_)
            ::ReleaseStgMedium(&s.second);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *out = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)::InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG n = ::InterlockedDecrement(&refs_);
        if (!n)
            delete this;
        return (ULONG)n;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* fe, STGMEDIUM* stg) override
    {
        if (!fe || !stg)
            return E_INVALIDARG;
        memset(stg, 0, sizeof *stg);
        const UINT f = fe->cfFormat;
        if (tracing()) {
            wchar_t name[128] = L"";
            ::GetClipboardFormatNameW(f, name, 128);
            trace("GetData %u '%s' tymed %lu lindex %ld aspect %lu (thread %lu)", f, narrow(name).c_str(), fe->tymed, fe->lindex,
              fe->dwAspect, ::GetCurrentThreadId());
        }
        if (f == cf_paths() && (fe->tymed & TYMED_HGLOBAL)) {
            // A DWORD (cut or not), then the paths, each ended by a zero, and one more zero.
            std::vector<wchar_t> buf(2, 0);
            *(DWORD*)buf.data() = cut_ ? 1 : 0;
            for (const std::wstring& p : paths_) {
                buf.insert(buf.end(), p.begin(), p.end());
                buf.push_back(0);
            }
            buf.push_back(0);
            stg->tymed   = TYMED_HGLOBAL;
            stg->hGlobal = global_of(buf.data(), buf.size() * sizeof(wchar_t));
            return stg->hGlobal ? S_OK : E_OUTOFMEMORY;
        }
        // Another program pasting (the clipboard's only way to it): the items
        // copied into a folder first, then named as ordinary files. Once a
        // data object: a second paste takes the same copies.
        if (f == CF_HDROP && (fe->tymed & TYMED_HGLOBAL) && for_clipboard_) {
            // Kept alive to the end of this call: while the copy is made the
            // clipboard may be given something else, which lets go of this one.
            struct Hold
            {
                IDataObject* p;
                ~Hold() { p->Release(); }
            } hold{ this };
            AddRef();
            // Only a paste: the program asking is the one in front (Ctrl+V was
            // pressed there). A clipboard manager or Windows' clipboard history
            // reads what is copied the moment it is, from the background: that
            // started the whole copy at Ctrl+C. Asked by a window that cannot
            // be told, a moment after the copy only.
            {
                const HWND open = ::GetOpenClipboardWindow();
                DWORD      pid = 0, fpid = 0;
                if (open)
                    ::GetWindowThreadProcessId(open, &pid);
                if (const HWND fg = ::GetForegroundWindow())
                    ::GetWindowThreadProcessId(fg, &fpid);
                // Through OLE (Explorer's paste) the clipboard is not open under
                // the asker's window: pid 0. Then the window in front tells --
                // at Ctrl+C Filo is, so a reader in the background asks while it
                // still is; a paste comes from the program the user went to. (By
                // time alone, a Ctrl+V within 1.5 s of the copy was refused.)
                const DWORD self  = ::GetCurrentProcessId();
                const bool  soon  = ::GetTickCount64() - set_at_ < 1500;
                const bool  paste = pid ? pid == fpid && pid != self : (fpid && fpid != self) || !soon;
                if (tracing())
                    trace("CF_HDROP asked: clipboard open by window %p pid %lu (%s), foreground pid %lu (%s): %s", (void*)open,
                          pid, narrow(process_name(pid)).c_str(), fpid, narrow(process_name(fpid)).c_str(),
                          paste ? "a paste" : "not a paste: refused");
                if (!paste && !rendered_)
                    return E_FAIL;   // (not rendered: a real paste later still gets it)
            }
            if (!rendered_) {
                // A copy that failed (the phone locked, cancelled) is tried
                // again by a later paste -- not by the same one asking twice.
                if (failed_at_ && ::GetTickCount64() - failed_at_ < 3000)
                    return E_ABORT;
                rendered_ = true;
                std::wstring folder;
                const bool   ok = render_waiting(paths_, folder);
                folder_         = ok ? folder : std::wstring();
                {
                    std::lock_guard<std::mutex> g(clip_->m);
                    clip_->folder = folder_;
                }
                if (folder_.empty()) {
                    rendered_  = false;
                    failed_at_ = ::GetTickCount64();
                }
            }
            if (folder_.empty())
                return E_ABORT;
            const std::vector<std::wstring> files = folder_items(folder_);
            if (files.empty())
                return E_ABORT;
            size_t chars = 1;
            for (const std::wstring& p : files)
                chars += p.size() + 1;
            const HGLOBAL g = ::GlobalAlloc(GHND, sizeof(DROPFILES) + chars * sizeof(wchar_t));
            if (!g)
                return E_OUTOFMEMORY;
            auto* df = (DROPFILES*)::GlobalLock(g);
            if (!df) {
                ::GlobalFree(g);
                return E_OUTOFMEMORY;
            }
            df->pFiles = sizeof(DROPFILES);
            df->fWide  = TRUE;
            wchar_t* at = (wchar_t*)((BYTE*)df + sizeof(DROPFILES));
            for (const std::wstring& p : files) {
                memcpy(at, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
                at += p.size() + 1;
            }
            *at = 0;
            ::GlobalUnlock(g);
            stg->tymed   = TYMED_HGLOBAL;
            stg->hGlobal = g;
            return S_OK;
        }
        if (f == cf_effect() && (fe->tymed & TYMED_HGLOBAL)) {
            // Other programs copy (a device's items cannot be taken away by them).
            const DWORD e = DROPEFFECT_COPY;
            stg->tymed    = TYMED_HGLOBAL;
            stg->hGlobal  = global_of(&e, sizeof e);
            return stg->hGlobal ? S_OK : E_OUTOFMEMORY;
        }
        if (f == cf_descriptor() && (fe->tymed & TYMED_HGLOBAL) && !for_clipboard_) {
            build();
            const size_t n     = items_.size();
            trace("descriptor: %u items, %u left out", (unsigned)n, too_long_);
            const size_t bytes = sizeof(FILEGROUPDESCRIPTORW) + (n ? n - 1 : 0) * sizeof(FILEDESCRIPTORW);
            const HGLOBAL h    = ::GlobalAlloc(GHND, bytes);
            if (!h)
                return E_OUTOFMEMORY;
            auto* g = (FILEGROUPDESCRIPTORW*)::GlobalLock(h);
            if (!g) {
                ::GlobalFree(h);
                return E_OUTOFMEMORY;
            }
            g->cItems = (UINT)n;
            for (size_t i = 0; i < n; ++i) {
                FILEDESCRIPTORW& d = g->fgd[i];
                d.dwFlags          = FD_ATTRIBUTES | FD_FILESIZE | FD_PROGRESSUI | FD_UNICODE | (items_[i].mtime ? FD_WRITESTIME : 0);
                d.dwFileAttributes = items_[i].dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
                d.nFileSizeLow     = (DWORD)items_[i].size;
                d.nFileSizeHigh    = (DWORD)(items_[i].size >> 32);
                d.ftLastWriteTime.dwLowDateTime  = (DWORD)items_[i].mtime;
                d.ftLastWriteTime.dwHighDateTime = (DWORD)((uint64_t)items_[i].mtime >> 32);
                wcsncpy_s(d.cFileName, MAX_PATH, items_[i].rel.c_str(), _TRUNCATE);
            }
            ::GlobalUnlock(h);
            stg->tymed   = TYMED_HGLOBAL;
            stg->hGlobal = h;
            return S_OK;
        }
        if (f == cf_contents() && (fe->tymed & TYMED_ISTREAM) && !for_clipboard_) {
            build();
            if (fe->lindex < 0 || fe->lindex >= (LONG)items_.size() || items_[(size_t)fe->lindex].dir)
                return DV_E_LINDEX;
            const Item&  it   = items_[(size_t)fe->lindex];
            const size_t cut  = it.rel.find_last_of(L'\\');
            const std::wstring name = cut == std::wstring::npos ? it.rel : it.rel.substr(cut + 1);
            // The stream is made on the objects' thread, whichever thread asks:
            // its reads (a device round trip each chunk) wait there, never on a window's.
            IStream* made = make_stream(it.path, name);
            if (!made)
                return STG_E_FILENOTFOUND;
            stg->tymed = TYMED_ISTREAM;
            stg->pstm  = made;
            return S_OK;
        }
        for (auto& s : stored_)
            if (s.first.cfFormat == f && (s.first.tymed & fe->tymed)) {
                if (s.second.tymed == TYMED_HGLOBAL) {
                    stg->tymed   = TYMED_HGLOBAL;
                    stg->hGlobal = global_copy(s.second.hGlobal);
                    return stg->hGlobal ? S_OK : E_OUTOFMEMORY;
                }
                if (s.second.tymed == TYMED_ISTREAM && s.second.pstm) {
                    stg->tymed = TYMED_ISTREAM;
                    stg->pstm  = s.second.pstm;
                    stg->pstm->AddRef();
                    return S_OK;
                }
            }
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* fe) override
    {
        if (!fe)
            return E_INVALIDARG;
        const UINT f = fe->cfFormat;
        trace("QueryGetData %u tymed %lu lindex %ld", f, fe->tymed, fe->lindex);
        if ((f == cf_paths() || f == cf_effect() || (f == cf_descriptor() && !for_clipboard_) || (f == CF_HDROP && for_clipboard_)) &&
            (fe->tymed & TYMED_HGLOBAL))
            return S_OK;
        if (f == cf_contents() && (fe->tymed & TYMED_ISTREAM) && !for_clipboard_)
            return S_OK;
        // (As GetData() hands them out: of a medium it asked for, and one it
        // can give -- "yes" for any medium made a drop target's GetData fail
        // after QueryGetData said it would not.)
        for (auto& s : stored_)
            if (s.first.cfFormat == f && (s.first.tymed & fe->tymed) &&
                (s.second.tymed == TYMED_HGLOBAL || (s.second.tymed == TYMED_ISTREAM && s.second.pstm)))
                return S_OK;
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override
    {
        if (out)
            out->ptd = nullptr;
        return E_NOTIMPL;
    }
    // What the shell puts on a drag (its picture, what the drop did): kept, and handed back.
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC* fe, STGMEDIUM* stg, BOOL release) override
    {
        if (!fe || !stg)
            return E_INVALIDARG;
        STGMEDIUM mine{};
        if (release)
            mine = *stg;
        else if (stg->tymed == TYMED_HGLOBAL) {
            mine.tymed   = TYMED_HGLOBAL;
            mine.hGlobal = global_copy(stg->hGlobal);
            if (!mine.hGlobal)
                return E_OUTOFMEMORY;
        } else if (stg->tymed == TYMED_ISTREAM && stg->pstm) {
            mine = *stg;
            mine.pstm->AddRef();
            mine.pUnkForRelease = nullptr;
        } else
            return DV_E_TYMED;
        for (auto it = stored_.begin(); it != stored_.end(); ++it)
            if (it->first.cfFormat == fe->cfFormat) {
                ::ReleaseStgMedium(&it->second);
                stored_.erase(it);
                break;
            }
        FORMATETC f = *fe;
        f.ptd       = nullptr;
        stored_.emplace_back(f, mine);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dir, IEnumFORMATETC** out) override
    {
        trace("EnumFormatEtc %lu (thread %lu)", dir, ::GetCurrentThreadId());
        if (dir != DATADIR_GET)
            return E_NOTIMPL;
        // On the clipboard: ordinary files (copied when another program pastes)
        // instead of virtual ones, which Windows' clipboard cannot hand across
        // (offered both, the shell took the virtual ones and made empty folders).
        std::vector<FORMATETC> all;
        if (for_clipboard_)
            all.push_back({ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL });
        else {
            all.push_back({ (CLIPFORMAT)cf_descriptor(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL });
            all.push_back({ (CLIPFORMAT)cf_contents(), nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM });
        }
        all.push_back({ (CLIPFORMAT)cf_paths(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL });
        all.push_back({ (CLIPFORMAT)cf_effect(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL });
        for (auto& s : stored_)
            all.push_back(s.first);
        return ::SHCreateStdEnumFmtEtc((UINT)all.size(), all.data(), out);
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

    // On the clipboard (not a drag): it offers ordinary files too, copied on a paste.
    bool      for_clipboard_ = false;
    ULONGLONG set_at_        = ::GetTickCount64();   // when it was put there
    // What another program's paste copied (any thread reads it).
    std::shared_ptr<ClipState> clip_ = std::make_shared<ClipState>();

private:
    // Every item and what is under each folder (walked once, when another
    // program first asks what it is getting). Walked off the objects' thread,
    // which serves Filo's windows meanwhile (run_off).
    void build()
    {
        std::lock_guard<std::mutex> g(build_m_);
        if (built_)
            return;
        built_ = true;
        run_off([this] {
            for (const std::wstring& p : paths_) {
                mtp::Info info;
                if (!mtp::stat(p, info))
                    continue;
                add(p, mtp::leaf(p), info, 0);
            }
        });
    }
    void add(const std::wstring& path, const std::wstring& rel, const mtp::Info& info, int depth)
    {
        // A FILEDESCRIPTORW holds MAX_PATH - 1 characters: a longer path under
        // the drop was cut there (a wrong name, two items on one), so it is
        // left out -- and what is under it with it.
        if (rel.size() >= MAX_PATH) {
            trace("left out (its path under the drop is %u characters): %s", (unsigned)rel.size(), narrow(rel).c_str());
            ++too_long_;
            return;
        }
        Item it;
        it.rel   = rel;
        it.path  = path;
        it.dir   = info.dir;
        it.size  = info.dir ? 0 : info.size;
        it.mtime = info.mtime;
        items_.push_back(it);
        if (!info.dir || depth > 64)
            return;
        Listing           l;
        std::atomic<bool> never(false);
        if (!mtp::list(path, l, never))
            return;
        for (size_t i = 0; i < l.entries.size(); ++i) {
            const Entry& e = l.entries[i];
            mtp::Info    sub;
            sub.dir   = Listing::is_dir(e);
            sub.size  = (uint64_t)e.size;
            sub.mtime = e.mtime;
            const std::wstring name(l.name(e), e.len);
            add(i < l.paths.size() ? l.paths[i] : path + L"\\" + name, rel + L"\\" + name, sub, depth + 1);
        }
    }

    LONG                                            refs_ = 1;
    std::vector<std::wstring>                       paths_;
    bool                                            cut_ = false;
    bool                                            built_ = false;
    unsigned                                        too_long_ = 0;   // items left out by build(): their paths too long
    std::mutex                                      build_m_;
    std::vector<Item>                               items_;
    bool                                            rendered_ = false;   // copied for another program's paste
    ULONGLONG                                       failed_at_ = 0;      // ...and when that copy last failed
    std::wstring                                    folder_;             // ...into here ("" when that failed; also clip_)
    std::vector<std::pair<FORMATETC, STGMEDIUM>>    stored_;
};

DevData* g_on_clipboard = nullptr;   // ours, while the clipboard may hold it (objects' thread)
// Its paste copy's state, for any thread (under g_clip_m).
std::mutex                 g_clip_m;
std::shared_ptr<ClipState> g_clip;

// The clip state of ours that is still the clipboard's: the clipboard's owner
// is the window it had once ours was put there -- OLE's own clipboard window
// (Filo's other clipboard writers open it with Filo's message window, so the
// owner is that one; another program's is another). Any thread, without opening the clipboard -- and without the
// objects' thread, which may be in the middle of another program's copy.
std::shared_ptr<ClipState> current_clip()
{
    std::shared_ptr<ClipState> c;
    {
        std::lock_guard<std::mutex> g(g_clip_m);
        c = g_clip;
    }
    if (!c)
        return c;
    HWND owner;
    {
        std::lock_guard<std::mutex> g(c->m);
        owner = c->owner;
    }
    if (!owner || ::GetClipboardOwner() != owner)
        return nullptr;
    return c;
}

bool parse_paths(HGLOBAL h, std::vector<std::wstring>& out, bool* cut)
{
    const SIZE_T   n = ::GlobalSize(h);
    const wchar_t* p = (const wchar_t*)::GlobalLock(h);
    if (!p || n < 3 * sizeof(wchar_t)) {
        if (p)
            ::GlobalUnlock(h);
        return false;
    }
    if (cut)
        *cut = *(const DWORD*)p != 0;
    const wchar_t* end = p + n / sizeof(wchar_t);
    for (const wchar_t* at = p + 2; at < end && *at;) {
        const wchar_t* e = at;
        while (e < end && *e)
            ++e;
        out.emplace_back(at, e);
        at = e + 1;
    }
    ::GlobalUnlock(h);
    return !out.empty();
}

} // namespace

unsigned format() { return cf_paths(); }

IDataObject* make(const std::vector<std::wstring>& paths, bool cut)
{
    if (paths.empty())
        return nullptr;
    IStream* marshaled = nullptr;
    run_there([&] {
        auto* d = new DevData(paths, cut);
        if (FAILED(::CoMarshalInterThreadInterfaceInStream(IID_IDataObject, d, &marshaled)))
            marshaled = nullptr;
        d->Release();   // the marshaled reference holds it
    });
    IDataObject* out = nullptr;
    if (marshaled && FAILED(::CoGetInterfaceAndReleaseStream(marshaled, IID_IDataObject, (void**)&out)))
        out = nullptr;
    return out;
}

bool to_clipboard(const std::vector<std::wstring>& paths, bool cut)
{
    // Set from the objects' thread, which also renders what another program
    // asks for there (the copy for a paste waits there, not in a window).
    // (On the clipboard it offers ordinary files, copied at a paste: nothing
    // is walked ahead.)
    bool ok = false;
    run_there([&] {
        auto* d           = new DevData(paths, cut);
        d->for_clipboard_ = true;
        HRESULT hr        = E_FAIL;
        for (int i = 0; i < 10; ++i) {
            hr = ::OleSetClipboard(d);
            if (SUCCEEDED(hr))
                break;
            ::Sleep(10);   // another program holding the clipboard a moment
        }
        trace("OleSetClipboard %08X", (unsigned)hr);
        if (FAILED(hr)) {
            d->Release();   // never on it: the one there before (ours or not) stays
            return;
        }
        ok = true;
        if (g_on_clipboard)
            g_on_clipboard->Release();
        g_on_clipboard = d;   // our reference: released when replaced or at the end
        {
            std::lock_guard<std::mutex> g(d->clip_->m);
            d->clip_->owner = ::GetClipboardOwner();
        }
        std::lock_guard<std::mutex> g(g_clip_m);
        g_clip = d->clip_;
    });
    return ok;
}

void set_renderer(Render render) { g_render = std::move(render); }

// (Both read the clip state here, not on the objects' thread: they asked it
// there, and waited behind whatever another program had it reading.)
std::wstring clipboard_folder()
{
    const std::shared_ptr<ClipState> c = current_clip();
    if (!c)
        return std::wstring();
    std::lock_guard<std::mutex> g(c->m);
    return c->folder;
}

bool copied_files(std::vector<std::wstring>& out)
{
    out.clear();
    const std::wstring folder = clipboard_folder();
    if (folder.empty())
        return false;
    out = folder_items(folder);
    return !out.empty();
}

bool paths_of(IDataObject* d, std::vector<std::wstring>& out, bool* cut)
{
    out.clear();
    if (!d)
        return false;
    FORMATETC fe{ (CLIPFORMAT)cf_paths(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM stg{};
    if (FAILED(d->GetData(&fe, &stg)))
        return false;
    const bool ok = parse_paths(stg.hGlobal, out, cut);
    ::ReleaseStgMedium(&stg);
    return ok;
}

bool on_clipboard() { return ::IsClipboardFormatAvailable(cf_paths()) != FALSE; }

bool from_clipboard(std::vector<std::wstring>& out, bool& cut)
{
    out.clear();
    cut = false;
    if (!on_clipboard())
        return false;
    bool opened = false;
    for (int i = 0; i < 10 && !opened; ++i) {
        opened = ::OpenClipboard(nullptr) != FALSE;
        if (!opened)
            ::Sleep(10);
    }
    if (!opened)
        return false;
    bool ok = false;
    if (const HANDLE h = ::GetClipboardData(cf_paths()))
        ok = parse_paths((HGLOBAL)h, out, &cut);
    ::CloseClipboard();
    return ok;
}

void shutdown()
{
    {
        std::lock_guard<std::mutex> g(g_m);
        if (!g_up)
            return;
    }
    {
        std::lock_guard<std::mutex> g(g_clip_m);
        g_clip.reset();
    }
    run_there([] {
        if (g_on_clipboard) {
            // Still the clipboard's: emptied (what it hands out cannot outlive Filo).
            if (::OleIsCurrentClipboard(g_on_clipboard) == S_OK)
                ::OleSetClipboard(nullptr);
            g_on_clipboard->Release();
            g_on_clipboard = nullptr;
        }
    });
    ::PostThreadMessageW(g_tid, WM_QUIT, 0, 0);
}

} // namespace devclip
} // namespace fx

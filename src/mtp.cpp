// Phones and cameras through MTP -- see mtp.h.

#include "src/mtp.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <PortableDeviceApi.h>
#include <PortableDevice.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace mtp {

const wchar_t* const kRoot = L"::mtp";

namespace {

using Clock = std::chrono::steady_clock;

// ---- the driver's MTP extension commands (WpdMtpExtensions.h, written out
// here: PortableDeviceGuids.lib may not hold them) --------------------------------

const GUID kMtpExt = { 0x4d545058, 0x1a2e, 0x4106, { 0xa3, 0x57, 0x77, 0x1e, 0x08, 0x19, 0xfc, 0x56 } };
const PROPERTYKEY kCmdNoData    = { kMtpExt, 12 };
const PROPERTYKEY kCmdRead      = { kMtpExt, 13 };
const PROPERTYKEY kCmdWrite     = { kMtpExt, 14 };
const PROPERTYKEY kCmdReadData  = { kMtpExt, 15 };
const PROPERTYKEY kCmdWriteData = { kMtpExt, 16 };
const PROPERTYKEY kCmdEnd       = { kMtpExt, 17 };
const PROPERTYKEY kOpCode       = { kMtpExt, 1001 };
const PROPERTYKEY kOpParams     = { kMtpExt, 1002 };
const PROPERTYKEY kRespCode     = { kMtpExt, 1003 };
const PROPERTYKEY kRespParams   = { kMtpExt, 1004 };
const PROPERTYKEY kContext      = { kMtpExt, 1006 };
const PROPERTYKEY kTotalSize    = { kMtpExt, 1007 };
const PROPERTYKEY kToRead       = { kMtpExt, 1008 };
const PROPERTYKEY kBytesRead    = { kMtpExt, 1009 };
const PROPERTYKEY kToWrite      = { kMtpExt, 1010 };
const PROPERTYKEY kData         = { kMtpExt, 1012 };

// ---- MTP itself ---------------------------------------------------------------------

enum : uint16_t
{
    OpGetDeviceInfo      = 0x1001,
    OpGetStorageIDs      = 0x1004,
    OpGetStorageInfo     = 0x1005,
    OpGetObjectHandles   = 0x1007,
    OpGetObjectInfo      = 0x1008,
    OpGetObject          = 0x1009,
    OpGetThumb           = 0x100A,
    OpDeleteObject       = 0x100B,
    OpSendObjectInfo     = 0x100C,
    OpSendObject         = 0x100D,
    OpMoveObject         = 0x1019,
    OpCopyObject         = 0x101A,
    OpGetPartialObject   = 0x101B,
    OpGetObjectPropValue = 0x9803,
    OpSetObjectPropValue = 0x9804,
    OpGetObjectPropList  = 0x9805,
    OpGetPartial64       = 0x95C1,   // Android
    OpSendPartial        = 0x95C2,
    OpTruncate           = 0x95C3,
    OpBeginEdit          = 0x95C4,
    OpEndEdit            = 0x95C5,
};

enum : uint16_t
{
    RespOK               = 0x2001,
    RespGeneralError     = 0x2002,
    RespNotSupported     = 0x2005,
    RespInvalidHandle    = 0x2009,
    RespStoreFull        = 0x200C,
    RespObjectProtected  = 0x200D,
    RespStoreReadOnly    = 0x200E,
    RespAccessDenied     = 0x200F,
    RespStoreNotAvail    = 0x2013,
    RespDeviceBusy       = 0x2019,
    RespInvalidParent    = 0x201A,
    RespInvalidParameter = 0x201D,
    RespSessionNotOpen   = 0x2003,
    RespIncompleteXfer   = 0x2007,
    RespCancelled        = 0x201F,
};

enum : uint16_t
{
    PropStorageID   = 0xDC01,
    PropFormat      = 0xDC02,
    PropProtection  = 0xDC03,
    PropSize        = 0xDC04,
    PropFileName    = 0xDC07,
    PropCreated     = 0xDC08,
    PropModified    = 0xDC09,
    PropParent      = 0xDC0B,
    PropName        = 0xDC44,
};

const uint16_t kFormatFolder    = 0x3001;
const uint16_t kFormatUndefined = 0x3000;
const uint32_t kAll             = 0xFFFFFFFF;

// ---- bytes ---------------------------------------------------------------------------

struct In
{
    const uint8_t* p;
    size_t         n, at = 0;
    bool           bad = false;
    In(const uint8_t* data, size_t size) : p(data), n(size) {}
    bool     has(size_t k) { return !bad && (at + k <= n || (bad = true, false)); }
    uint8_t  u8() { return has(1) ? p[at++] : 0; }
    uint16_t u16()
    {
        if (!has(2))
            return 0;
        const uint16_t v = (uint16_t)(p[at] | (p[at + 1] << 8));
        at += 2;
        return v;
    }
    uint32_t u32()
    {
        if (!has(4))
            return 0;
        uint32_t v;
        memcpy(&v, p + at, 4);
        at += 4;
        return v;
    }
    uint64_t u64()
    {
        if (!has(8))
            return 0;
        uint64_t v;
        memcpy(&v, p + at, 8);
        at += 8;
        return v;
    }
    std::wstring str()
    {
        const uint8_t chars = u8();   // with the terminating zero
        if (!chars || !has((size_t)chars * 2))
            return std::wstring();
        std::wstring s((size_t)chars, L'\0');
        memcpy(&s[0], p + at, (size_t)chars * 2);
        at += (size_t)chars * 2;
        while (!s.empty() && s.back() == 0)
            s.pop_back();
        return s;
    }
    void skip(size_t k)
    {
        if (has(k))
            at += k;
    }
    std::vector<uint16_t> a16()
    {
        const uint32_t        c = u32();
        std::vector<uint16_t> v;
        if (!has((size_t)c * 2))
            return v;
        v.reserve(c);
        for (uint32_t i = 0; i < c; ++i)
            v.push_back(u16());
        return v;
    }
    std::vector<uint32_t> a32()
    {
        const uint32_t        c = u32();
        std::vector<uint32_t> v;
        if (!has((size_t)c * 4))
            return v;
        v.reserve(c);
        for (uint32_t i = 0; i < c; ++i)
            v.push_back(u32());
        return v;
    }
    // A value of an MTP data type, passed over. False for one not known.
    bool skip_type(uint16_t t)
    {
        static const size_t widths[] = { 0, 1, 1, 2, 2, 4, 4, 8, 8, 16, 16 };
        if (t >= 1 && t <= 10) {
            skip(widths[t]);
            return true;
        }
        if (t >= 0x4001 && t <= 0x400A) {
            const uint32_t c = u32();
            skip((size_t)c * widths[t - 0x4000]);
            return true;
        }
        if (t == 0xFFFF) {
            str();
            return true;
        }
        bad = true;
        return false;
    }
};

struct Out
{
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void u16(uint16_t v)
    {
        b.push_back((uint8_t)v);
        b.push_back((uint8_t)(v >> 8));
    }
    void u32(uint32_t v)
    {
        for (int i = 0; i < 4; ++i)
            b.push_back((uint8_t)(v >> (8 * i)));
    }
    void str(const std::wstring& s)
    {
        if (s.empty()) {
            u8(0);
            return;
        }
        // At most 254 (MTP's 255 with the zero). Names reach here checked
        // (valid_name: 250); a longer text is cut, never inside a pair.
        size_t n = std::min<size_t>(s.size(), 254);
        if (n < s.size() && n > 0 && s[n - 1] >= 0xD800 && s[n - 1] <= 0xDBFF)
            --n;
        u8((uint8_t)(n + 1));
        for (size_t i = 0; i < n; ++i)
            u16((uint16_t)s[i]);
        u16(0);
    }
};

// "20261118T143005", ".0", "Z" or "+0100": FILETIME ticks UTC. Without a zone
// it is the device's local time (Android's), taken as this PC's.
int64_t parse_date(const std::wstring& s)
{
    if (s.size() < 15)
        return 0;
    auto num = [&](size_t at, size_t len) {
        int v = 0;
        for (size_t i = 0; i < len; ++i) {
            const wchar_t c = s[at + i];
            if (c < L'0' || c > L'9')
                return -1;
            v = v * 10 + (c - L'0');
        }
        return v;
    };
    SYSTEMTIME st{};
    const int y = num(0, 4), mo = num(4, 2), d = num(6, 2), h = num(9, 2), mi = num(11, 2), se = num(13, 2);
    if (y < 1601 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59 || se < 0 || se > 60)
        return 0;
    st.wYear = (WORD)y, st.wMonth = (WORD)mo, st.wDay = (WORD)d, st.wHour = (WORD)h, st.wMinute = (WORD)mi,
    st.wSecond = (WORD)std::min(se, 59);
    size_t at = 15;
    if (at < s.size() && s[at] == L'.')
        while (++at < s.size() && s[at] >= L'0' && s[at] <= L'9') {
        }
    FILETIME ft{};
    if (at < s.size() && (s[at] == L'Z' || s[at] == L'+' || s[at] == L'-')) {
        if (!::SystemTimeToFileTime(&st, &ft))
            return 0;
        int64_t t = ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
        if (s[at] != L'Z' && at + 5 <= s.size()) {
            const int zh = num(at + 1, 2), zm = num(at + 3, 2);
            if (zh >= 0 && zm >= 0) {
                const int64_t off = ((int64_t)zh * 60 + zm) * 60 * 10000000LL;
                t += s[at] == L'+' ? -off : off;
            }
        }
        return t;
    }
    if (!local_to_utc(st, ft))
        return 0;
    return ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

std::wstring format_date(int64_t ticks)
{
    if (ticks <= 0)
        return std::wstring();
    FILETIME   ft{ (DWORD)ticks, (DWORD)(ticks >> 32) };
    SYSTEMTIME local{};
    if (!utc_to_local(ft, local))
        return std::wstring();
    wchar_t buf[32];
    swprintf(buf, 32, L"%04u%02u%02uT%02u%02u%02u", local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute,
             local.wSecond);
    return buf;
}

bool same_name(const std::wstring& a, const std::wstring& b)
{
    return a.size() == b.size() &&
           ::CompareStringOrdinal(a.data(), (int)a.size(), b.data(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

std::wstring hex8(uint32_t v)
{
    wchar_t buf[16];
    swprintf(buf, 16, L"%08X", v);
    return buf;
}

std::wstring resp_text(uint32_t code)
{
    switch (code) {
    case RespGeneralError: return L"The device reported an error";
    case RespNotSupported: return L"The device cannot do that";
    case RespInvalidHandle: return L"The item is no longer on the device";
    case RespStoreFull: return L"The device's storage is full";
    case RespObjectProtected: return L"The item is protected on the device";
    case RespStoreReadOnly: return L"The device's storage is read-only";
    case RespAccessDenied: return L"The device refused access";
    case RespStoreNotAvail: return L"The device's storage is not available (is the phone locked?)";
    case RespDeviceBusy: return L"The device is busy";
    case RespInvalidParent: return L"The folder is no longer on the device";
    case RespInvalidParameter: return L"The device refused the request";
    case RespIncompleteXfer: return L"The transfer did not complete";
    case RespCancelled: return L"Cancelled";
    default: {
        wchar_t buf[64];
        swprintf(buf, 64, L"The device answered 0x%04X", code);
        return buf;
    }
    }
}

std::wstring hr_text(HRESULT hr)
{
    if (hr == HRESULT_FROM_WIN32(ERROR_GEN_FAILURE) || hr == HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED) ||
        hr == HRESULT_FROM_WIN32(ERROR_NOT_READY))
        return L"The device is not connected";
    if (hr == E_ACCESSDENIED)
        return L"Access to the device was refused";
    wchar_t* raw = nullptr;
    ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                     (DWORD)hr, 0, (LPWSTR)&raw, 0, nullptr);
    std::wstring s = raw ? raw : L"";
    ::LocalFree(raw);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.'))
        s.pop_back();
    if (s.empty()) {
        wchar_t buf[48];
        swprintf(buf, 48, L"Error 0x%08X", (unsigned)hr);
        s = buf;
    }
    return s;
}

// FILO_MTP_TRACE=1: what the engine does, on stderr.
bool trace_on()
{
    static const bool on = ::GetEnvironmentVariableW(L"FILO_MTP_TRACE", nullptr, 0) > 0;
    return on;
}

template <class T> void release(T*& p)
{
    if (p) {
        p->Release();
        p = nullptr;
    }
}

// ---- the cache ----------------------------------------------------------------------------

// A storage's root has no handle: its key is kRootKey | storage.
const uint64_t kRootKey = 1ull << 40;
uint64_t root_key(uint32_t storage) { return kRootKey | storage; }
bool     is_root_key(uint64_t k) { return (k & kRootKey) != 0; }

struct Node
{
    uint32_t              storage = 0;
    uint64_t              parent  = 0;   // a key
    uint16_t              format  = 0;
    bool                  dir     = false;
    bool                  read_only = false;
    bool                  listed  = false;   // kids are what the folder holds
    bool                  walked  = false;   // ...and the same for every folder under it
    bool                  unreadable = false; // a walk could not list it (Android/data): its size is a floor
    uint64_t              size    = 0;
    int64_t               mtime = 0, ctime = 0;
    std::wstring          name;
    std::vector<uint32_t> kids;              // handles
    // What subtree_bytes() found for a folder, while nothing kept changed
    // since (Dev.gen): a listing of a walked storage adds up nothing again.
    uint64_t              memo_gen = 0, memo_bytes = 0;
    bool                  memo_ok = false, memo_partial = false;
};

// A node without its kids (a copy for a caller: a folder of thousands is not copied).
Node meta_of(const Node& n)
{
    Node m;
    m.storage    = n.storage;
    m.parent     = n.parent;
    m.format     = n.format;
    m.dir        = n.dir;
    m.read_only  = n.read_only;
    m.listed     = n.listed;
    m.walked     = n.walked;
    m.unreadable = n.unreadable;
    m.size       = n.size;
    m.mtime      = n.mtime;
    m.ctime      = n.ctime;
    m.name       = n.name;
    return m;
}

// A folder's names, upper case -> handle: a name looked up in it is one hash
// lookup, not a pass over every item (a copy of N files out of one folder
// looked each one's path up: N x N compares).
struct FolderIndex
{
    std::unordered_map<std::wstring, uint32_t> by;
    bool                                       dups = false;   // two names of one spelling but for case
};

// ---- a device ---------------------------------------------------------------------------

struct Task
{
    std::function<void()> fn;
    std::shared_ptr<std::atomic<bool>> abandoned;
};

enum Prio { Interactive = 0, Walking = 1, Transfer = 2, Thumbs = 3, kPrios = 4 };

struct Dev
{
    std::wstring pnp;                 // the WPD device id
    Device       info;                // under g_lock (the copy devices() hands out)

    // Only on the device's thread.
    IPortableDevice* dev = nullptr;
    std::vector<uint8_t> zeros;       // what a read hands the driver to fill
    std::unordered_set<uint16_t> ops; // what it can do
    bool         android = false;
    bool         raw     = false;     // the MTP extension commands work
    bool         proplist = true;     // GetObjectPropList works (with all properties)
    bool         proplist_all = true;
    bool         copy_broken = false;  // CopyObject says done and copies nothing (MIUI)
    bool         all_refused = false;  // no GetObjectPropList of every object at once
    int          proplist_misses = 0;  // folders it refused that listed by handles (fetch_children)
    // GetPartialObject64 (Android): a chunk past 4 GB can be asked for. Set
    // once when the device is opened, before anything else sees the device.
    bool         partial64 = false;
    // The read/write chunk now, adapted to the speed. Atomic: two transfers on
    // the device (two jobs) adapt it each from its own thread.
    std::atomic<uint32_t> chunk{ 1u << 20 };

    // The queue.
    std::atomic<unsigned long> tid{ 0 };      // its thread's id
    std::mutex              em;
    std::condition_variable ecv;
    bool                    ended = false;    // its thread has finished (under em)
    std::mutex              qm;
    std::condition_variable qcv;
    std::deque<Task>        q[kPrios];
    bool                    stop = false;
    std::atomic<int>        transfers{ 0 };   // running: thumbnails wait
    std::atomic<bool>       gone{ false };

    // The cache, read from any thread.
    std::mutex                          cm;
    std::unordered_map<uint64_t, Node>  nodes;
    uint64_t                            gen = 1;    // bumped by every change of what is kept (touch())
    std::unordered_map<uint64_t, FolderIndex> index;   // folder key -> its names (kid_named())
    // Items Filo itself just made or changed (note_made): the device's own
    // event for them, coming a moment later, asks nothing again.
    std::unordered_map<uint32_t, Clock::time_point> recent;

    // Events.
    IPortableDeviceEventCallback* sink = nullptr;
    PWSTR                         cookie = nullptr;
    Clock::time_point             last_poll{};
};

std::mutex                             g_lock;
std::vector<std::shared_ptr<Dev>>      g_devs;          // in the order they came
// WPD ids seen and not taken (USB disks, devices that speak neither MTP nor
// PTP), lower case: not opened again at every device change.
std::unordered_set<std::wstring>       g_refused;
std::function<void()>                  g_changed;
std::function<void(const std::wstring&)> g_folder;

// The manager's thread: finds devices.
std::thread             g_manager;
std::mutex              g_mm;
std::condition_variable g_mcv;
bool                    g_rescan = false, g_quit = false;

std::shared_ptr<Dev> find_dev(const std::wstring& key)
{
    std::lock_guard<std::mutex> g(g_lock);
    for (auto& d : g_devs)
        if (d->info.key == key && !d->gone)
            return d;
    return nullptr;
}

void tell_devices()
{
    if (g_changed)
        g_changed();
}

void tell_folder(const std::wstring& path)
{
    if (g_folder)
        g_folder(path);
}

// One helper thread for a transfer: a piece of work at a time beside the
// caller (the next chunk read while this one is written). Was a new thread
// for every chunk.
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

// Runs `fn` on the device's thread at `prio`, waits for it. False when the
// device went, or `cancel` turned before it started.
bool run_on(Dev& d, int prio, const std::function<void()>& fn, const std::atomic<bool>* cancel = nullptr)
{
    if (d.gone)
        return false;
    if (::GetCurrentThreadId() == d.tid.load()) {
        fn();
        return true;
    }
    struct Wait
    {
        std::mutex              m;
        std::condition_variable cv;
        bool                    done = false;
        bool                    ran  = false;
    };
    auto w         = std::make_shared<Wait>();
    auto abandoned = std::make_shared<std::atomic<bool>>(false);
    {
        std::lock_guard<std::mutex> g(d.qm);
        if (d.stop)
            return false;
        Task t;
        t.abandoned = abandoned;
        t.fn        = [w, fn, abandoned] {
            if (!*abandoned) {
                fn();
                std::lock_guard<std::mutex> g2(w->m);
                w->ran = true;
            }
            std::lock_guard<std::mutex> g2(w->m);
            w->done = true;
            w->cv.notify_all();
        };
        d.q[prio].push_back(std::move(t));
    }
    d.qcv.notify_one();
    // Always waited for to the end: the task holds references to the caller's
    // stack. Cancelled (or the device gone) before it started, it is passed
    // over at once; running, it is a single transaction.
    std::unique_lock<std::mutex> lock(w->m);
    while (!w->done) {
        w->cv.wait_for(lock, std::chrono::milliseconds(50));
        if (!w->done && ((cancel && cancel->load()) || d.gone))
            *abandoned = true;
    }
    return w->ran;
}

// ---- raw commands (on the device's thread) -------------------------------------------------

struct Resp
{
    HRESULT               hr   = E_FAIL;
    uint32_t              code = 0;
    std::vector<uint32_t> params;
    bool ok() const { return SUCCEEDED(hr) && code == RespOK; }
    std::wstring text() const { return FAILED(hr) ? hr_text(hr) : resp_text(code); }
};

IPortableDeviceValues* values()
{
    IPortableDeviceValues* v = nullptr;
    ::CoCreateInstance(CLSID_PortableDeviceValues, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&v));
    return v;
}

IPortableDeviceValues* command(const PROPERTYKEY& which)
{
    IPortableDeviceValues* v = values();
    if (v) {
        v->SetGuidValue(WPD_PROPERTY_COMMON_COMMAND_CATEGORY, which.fmtid);
        v->SetUnsignedIntegerValue(WPD_PROPERTY_COMMON_COMMAND_ID, which.pid);
    }
    return v;
}

void set_op(IPortableDeviceValues* v, uint16_t op, const std::vector<uint32_t>& params)
{
    v->SetUnsignedIntegerValue(kOpCode, op);
    IPortableDevicePropVariantCollection* c = nullptr;
    ::CoCreateInstance(CLSID_PortableDevicePropVariantCollection, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&c));
    if (c) {
        for (uint32_t p : params) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            pv.vt    = VT_UI4;
            pv.ulVal = p;
            c->Add(&pv);
        }
        v->SetIUnknownValue(kOpParams, c);
        c->Release();
    }
}

HRESULT send(Dev& d, IPortableDeviceValues* in, IPortableDeviceValues** out)
{
    *out = nullptr;
    if (!d.dev || !in)
        return E_POINTER;
    // The driver answers "busy" while another program (Explorer, a second
    // Filo) has a request of its own on the phone: the request was not
    // carried out, so it is sent again a moment later (seen: listings right
    // after a write failed now and then with 0x800700AA).
    HRESULT hr = E_FAIL;
    for (int attempt = 0;; ++attempt) {
        if (*out) {
            (*out)->Release();
            *out = nullptr;
        }
        hr = d.dev->SendCommand(0, in, out);
        if (SUCCEEDED(hr) && *out) {
            HRESULT inner = S_OK;
            if (SUCCEEDED((*out)->GetErrorValue(WPD_PROPERTY_COMMON_HRESULT, &inner)) && FAILED(inner))
                hr = inner;
        }
        if (hr != HRESULT_FROM_WIN32(ERROR_BUSY) || attempt >= 10 || d.gone)
            break;
        if (trace_on())
            fprintf(stderr, "[mtp] busy: sent again (%d)\n", attempt + 1);
        ::Sleep(attempt < 3 ? 30 : 150);
    }
    return hr;
}

void read_response(IPortableDeviceValues* out, Resp& r)
{
    ULONG code = 0;
    out->GetUnsignedIntegerValue(kRespCode, &code);
    r.code = code;
    IUnknown* u = nullptr;
    if (SUCCEEDED(out->GetIUnknownValue(kRespParams, &u)) && u) {
        IPortableDevicePropVariantCollection* c = nullptr;
        u->QueryInterface(IID_PPV_ARGS(&c));
        if (c) {
            DWORD n = 0;
            c->GetCount(&n);
            for (DWORD i = 0; i < n; ++i) {
                PROPVARIANT pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(c->GetAt(i, &pv)))
                    r.params.push_back(pv.vt == VT_UI4 ? pv.ulVal : 0);
                PropVariantClear(&pv);
            }
            c->Release();
        }
        u->Release();
    }
}

Resp cmd(Dev& d, uint16_t op, const std::vector<uint32_t>& params = {})
{
    Resp                   r;
    IPortableDeviceValues* in  = command(kCmdNoData);
    IPortableDeviceValues* out = nullptr;
    if (in) {
        set_op(in, op, params);
        r.hr = send(d, in, &out);
        if (SUCCEEDED(r.hr) && out)
            read_response(out, r);
    }
    release(out);
    release(in);
    return r;
}

Resp end_transfer(Dev& d, const wchar_t* context)
{
    Resp                   r;
    IPortableDeviceValues* in  = command(kCmdEnd);
    IPortableDeviceValues* out = nullptr;
    if (in) {
        in->SetStringValue(kContext, context);
        r.hr = send(d, in, &out);
        if (SUCCEEDED(r.hr) && out)
            read_response(out, r);
    }
    release(out);
    release(in);
    return r;
}

// An operation with data coming from the device: `sink` gets it piece by
// piece (return false to stop taking it: the rest is still read, unkept).
// `piece`: how much one read call asks for. `whole`: less than the total the
// device announced is a failure (RespIncompleteXfer) -- a part read
// (GetPartialObject) may end short, and its caller sees how much came.
Resp cmd_read(Dev& d, uint16_t op, const std::vector<uint32_t>& params,
              const std::function<bool(const uint8_t*, uint32_t)>& sink, uint32_t piece = 4u << 20, bool whole = true,
              uint64_t* announced = nullptr)
{
    Resp                   r;
    IPortableDeviceValues* in  = command(kCmdRead);
    IPortableDeviceValues* out = nullptr;
    if (!in)
        return r;
    set_op(in, op, params);
    r.hr = send(d, in, &out);
    release(in);
    if (FAILED(r.hr) || !out) {
        release(out);
        return r;
    }
    PWSTR     context = nullptr;
    ULONGLONG total   = 0;
    out->GetStringValue(kContext, &context);
    out->GetUnsignedLargeIntegerValue(kTotalSize, &total);
    release(out);
    if (!context) {
        r.hr = E_UNEXPECTED;
        return r;
    }
    if (announced)
        *announced = total;   // (before the first piece reaches the sink)
    bool      taking = true;
    ULONGLONG got    = 0;
    HRESULT   err    = S_OK;
    while (got < total) {
        const uint32_t ask = (uint32_t)std::min<ULONGLONG>(total - got, piece);
        if (d.zeros.size() < ask)
            d.zeros.assign(ask, 0);
        IPortableDeviceValues* rin  = command(kCmdReadData);
        IPortableDeviceValues* rout = nullptr;
        if (!rin) {
            err = E_OUTOFMEMORY;
            break;
        }
        rin->SetStringValue(kContext, context);
        rin->SetUnsignedIntegerValue(kToRead, ask);
        rin->SetBufferValue(kData, d.zeros.data(), ask);
        err = send(d, rin, &rout);
        release(rin);
        if (FAILED(err) || !rout) {
            release(rout);
            break;
        }
        BYTE* buf = nullptr;
        DWORD cb  = 0;
        ULONG n   = 0;
        rout->GetUnsignedIntegerValue(kBytesRead, &n);
        rout->GetBufferValue(kData, &buf, &cb);
        release(rout);
        const uint32_t have = (uint32_t)std::min<DWORD>(n ? n : cb, cb);
        if (taking && have && buf)
            taking = sink(buf, have);
        ::CoTaskMemFree(buf);
        if (have == 0)
            break;
        got += have;
    }
    Resp e = end_transfer(d, context);
    ::CoTaskMemFree(context);
    r      = e;
    if (FAILED(err))
        r.hr = err;
    else if (whole && got < total && r.ok()) {
        // The data stopped before its announced end (a read that came back
        // empty): what came is not the whole of it.
        if (trace_on())
            fprintf(stderr, "[mtp] op %04X: %llu of %llu bytes came\n", op, (unsigned long long)got,
                    (unsigned long long)total);
        r.code = RespIncompleteXfer;
    }
    return r;
}

Resp cmd_read_all(Dev& d, uint16_t op, const std::vector<uint32_t>& params, std::vector<uint8_t>& data)
{
    data.clear();
    // The size the device announces is reserved at its first piece (capped:
    // the device's word, not proof), not grown by doubling through a large
    // folder's property list.
    uint64_t total = 0;
    bool     first = true;
    return cmd_read(d, op, params, [&](const uint8_t* p, uint32_t n) {
        if (first) {
            first = false;
            data.reserve((size_t)std::min<uint64_t>(total, 64ull << 20));
        }
        data.insert(data.end(), p, p + n);
        return true;
    }, 4u << 20, true, &total);
}

// An operation with `total` bytes going to the device: `source` fills each
// piece (false: stop; the transfer is then ended short and fails).
Resp cmd_write(Dev& d, uint16_t op, const std::vector<uint32_t>& params, uint64_t total,
               const std::function<bool(uint8_t*, uint32_t)>& source, uint32_t piece = 4u << 20)
{
    Resp                   r;
    IPortableDeviceValues* in  = command(kCmdWrite);
    IPortableDeviceValues* out = nullptr;
    if (!in)
        return r;
    set_op(in, op, params);
    in->SetUnsignedLargeIntegerValue(kTotalSize, total);
    r.hr = send(d, in, &out);
    release(in);
    if (FAILED(r.hr) || !out) {
        release(out);
        return r;
    }
    PWSTR context = nullptr;
    out->GetStringValue(kContext, &context);
    release(out);
    if (!context) {
        r.hr = E_UNEXPECTED;
        return r;
    }
    uint64_t             sent = 0;
    HRESULT              err  = S_OK;
    std::vector<uint8_t> buf;
    while (sent < total) {
        const uint32_t n = (uint32_t)std::min<uint64_t>(total - sent, piece);
        buf.resize(n);
        if (!source(buf.data(), n)) {
            err = HRESULT_FROM_WIN32(ERROR_CANCELLED);
            break;
        }
        IPortableDeviceValues* win  = command(kCmdWriteData);
        IPortableDeviceValues* wout = nullptr;
        if (!win) {
            err = E_OUTOFMEMORY;
            break;
        }
        win->SetStringValue(kContext, context);
        win->SetUnsignedIntegerValue(kToWrite, n);
        win->SetBufferValue(kData, buf.data(), n);
        err = send(d, win, &wout);
        release(win);
        release(wout);
        if (FAILED(err))
            break;
        sent += n;
    }
    Resp e = end_transfer(d, context);
    ::CoTaskMemFree(context);
    r = e;
    if (FAILED(err))
        r.hr = err;
    return r;
}

Resp cmd_write_bytes(Dev& d, uint16_t op, const std::vector<uint32_t>& params, const std::vector<uint8_t>& data)
{
    size_t at = 0;
    return cmd_write(d, op, params, data.size(), [&](uint8_t* to, uint32_t n) {
        memcpy(to, data.data() + at, n);
        at += n;
        return true;
    });
}

// ---- what a device holds (on its thread) -----------------------------------------------------

struct Props
{
    uint32_t     storage = 0, parent = 0;
    uint16_t     format = 0, protection = 0;
    uint64_t     size = 0;
    bool         has_size = false;
    std::wstring file, name, modified, created;
};

// A GetObjectPropList dataset into props by handle (in the order they came).
void parse_props(const std::vector<uint8_t>& data, std::vector<std::pair<uint32_t, Props>>& out)
{
    In       in(data.data(), data.size());
    uint32_t n = in.u32();
    std::unordered_map<uint32_t, size_t> at;
    // The count is the device's: an element takes 8 bytes at least (handle,
    // property, type), so no more than the data holds is reserved -- a
    // broken count of 0xFFFFFFFF reserved a billion slots and Filo aborted.
    at.reserve(std::min<size_t>(n, data.size() / 8) / 4 + 16);
    while (n-- && !in.bad) {
        const uint32_t h    = in.u32();
        const uint16_t prop = in.u16();
        const uint16_t type = in.u16();
        if (in.bad)
            break;
        auto it = at.find(h);
        if (it == at.end()) {
            it = at.emplace(h, out.size()).first;
            out.emplace_back(h, Props());
        }
        Props& p = out[it->second].second;
        switch (prop) {
        case PropStorageID:
            if (type == 6 || type == 5)
                p.storage = in.u32();
            else
                in.skip_type(type);
            break;
        case PropParent:
            if (type == 6 || type == 5)
                p.parent = in.u32();
            else
                in.skip_type(type);
            break;
        case PropFormat:
            if (type == 4 || type == 3)
                p.format = in.u16();
            else
                in.skip_type(type);
            break;
        case PropProtection:
            if (type == 4 || type == 3)
                p.protection = in.u16();
            else
                in.skip_type(type);
            break;
        case PropSize:
            if (type == 8 || type == 7) {
                p.size     = in.u64();
                p.has_size = true;
            } else if (type == 6 || type == 5) {
                p.size     = in.u32();
                p.has_size = true;
            } else
                in.skip_type(type);
            break;
        case PropFileName:
            if (type == 0xFFFF)
                p.file = in.str();
            else
                in.skip_type(type);
            break;
        case PropName:
            if (type == 0xFFFF)
                p.name = in.str();
            else
                in.skip_type(type);
            break;
        case PropModified:
            if (type == 0xFFFF)
                p.modified = in.str();
            else
                in.skip_type(type);
            break;
        case PropCreated:
            if (type == 0xFFFF)
                p.created = in.str();
            else
                in.skip_type(type);
            break;
        default: in.skip_type(type); break;
        }
    }
}

// An ObjectInfo dataset (GetObjectInfo).
bool parse_info(const std::vector<uint8_t>& data, Props& p)
{
    In in(data.data(), data.size());
    p.storage    = in.u32();
    p.format     = in.u16();
    p.protection = in.u16();
    p.size       = in.u32();
    p.has_size   = true;
    in.skip(2 + 4 + 4 + 4 + 4 + 4 + 4);   // thumb format, size, width, height; image width, height, depth
    p.parent = in.u32();
    in.skip(2 + 4 + 4);                   // association type, desc, sequence
    p.file     = in.str();
    p.created  = in.str();
    p.modified = in.str();
    return !in.bad;
}

void fill_node(Node& n, const Props& p, uint64_t parent_key)
{
    n.storage   = p.storage;
    n.parent    = parent_key;
    n.format    = p.format;
    n.dir       = p.format == kFormatFolder;
    n.read_only = p.protection != 0;
    if (p.has_size)
        n.size = n.dir ? 0 : p.size;
    n.name  = !p.file.empty() ? p.file : p.name;
    n.mtime = parse_date(p.modified);
    n.ctime = parse_date(p.created);
}

uint64_t parent_key_of(const Props& p) { return p.parent == 0 || p.parent == kAll ? root_key(p.storage) : (uint64_t)p.parent; }

// An ObjectInfo's size has 32 bits: a file of 4 GB or more says 0xFFFFFFFF
// there. Its whole size is then asked by its own property (64 bits).
void big_size(Dev& d, uint32_t h, Props& p)
{
    if (!p.has_size || p.size != 0xFFFFFFFFull || p.format == kFormatFolder || !d.ops.count(OpGetObjectPropValue))
        return;
    std::vector<uint8_t> data;
    if (cmd_read_all(d, OpGetObjectPropValue, { h, PropSize }, data).ok() && data.size() >= 8) {
        In in(data.data(), data.size());
        p.size = in.u64();
    }
}

// The device's objects in folder `key` (handles), with their properties.
// False: it could not be listed (`error`).
bool fetch_children(Dev& d, uint64_t key, std::vector<std::pair<uint32_t, Props>>& out, std::wstring& error, uint32_t& code)
{
    out.clear();
    code = 0;
    const bool     root    = is_root_key(key);
    const uint32_t storage = root ? (uint32_t)(key & 0xFFFFFFFFu) : 0;
    const uint32_t handle  = root ? 0 : (uint32_t)key;
    bool           trial   = false;   // the property list refused for this folder: tried by handles

    if (d.proplist && d.ops.count(OpGetObjectPropList)) {
        std::vector<uint8_t> data;
        Resp r = cmd_read_all(d, OpGetObjectPropList, { handle, 0, d.proplist_all ? kAll : (uint32_t)PropFileName, 0, 1 }, data);
        if (r.ok()) {
            parse_props(data, out);
            if (trace_on()) {
                fprintf(stderr, "[mtp] proplist %llX: %zu bytes, %zu objects:", (unsigned long long)key, data.size(), out.size());
                for (size_t i = 0; i < out.size() && i < 12; ++i)
                    fprintf(stderr, " %X(p%X '%s')", out[i].first, out[i].second.parent, narrow(out[i].second.file).c_str());
                fprintf(stderr, "\n");
            }
            if (root && d.proplist_all) {
                // Every storage's root objects came: this one's only. (With
                // names only, their storages are not known yet: filtered
                // once the storage pass below has filled them in.)
                out.erase(std::remove_if(out.begin(), out.end(),
                                         [&](const std::pair<uint32_t, Props>& e) { return e.second.storage != storage; }),
                          out.end());
            }
            if (!d.proplist_all) {
                // Only names came: the rest one property at a time, for all of them at once.
                for (uint16_t prop : { PropStorageID, PropFormat, PropSize, PropModified, PropProtection }) {
                    std::vector<uint8_t>                     more;
                    std::vector<std::pair<uint32_t, Props>>  got;
                    if (!cmd_read_all(d, OpGetObjectPropList, { handle, 0, prop, 0, 1 }, more).ok())
                        continue;
                    parse_props(more, got);
                    std::unordered_map<uint32_t, const Props*> by;
                    for (auto& g : got)
                        by[g.first] = &g.second;
                    for (auto& e : out) {
                        auto it = by.find(e.first);
                        if (it == by.end())
                            continue;
                        const Props& g = *it->second;
                        switch (prop) {
                        case PropStorageID: e.second.storage = g.storage; break;
                        case PropFormat: e.second.format = g.format; break;
                        case PropSize: e.second.size = g.size, e.second.has_size = g.has_size; break;
                        case PropModified: e.second.modified = g.modified; break;
                        default: e.second.protection = g.protection; break;
                        }
                    }
                }
                // A storage not told (its pass refused, or an item left out of
                // it): a folder's items are on the folder's storage; a root's
                // on the only one, when there is one only.
                uint32_t here = storage;
                if (!root) {
                    std::lock_guard<std::mutex> g(d.cm);
                    const auto it = d.nodes.find(key);
                    here          = it == d.nodes.end() ? 0 : it->second.storage;
                } else {
                    std::lock_guard<std::mutex> g(g_lock);
                    if (d.info.storages.size() > 1)
                        here = 0;
                }
                for (auto& e : out)
                    if (!e.second.storage)
                        e.second.storage = here;
                if (root)
                    out.erase(std::remove_if(out.begin(), out.end(),
                                             [&](const std::pair<uint32_t, Props>& e) { return e.second.storage != storage; }),
                              out.end());
            }
            // Android answers a folder's depth 1 with the folder itself among
            // its contents: only what is in it stays (by its parent, when told).
            out.erase(std::remove_if(out.begin(), out.end(),
                                     [&](const std::pair<uint32_t, Props>& e) {
                                         if (!root && e.first == handle)
                                             return true;
                                         const uint32_t up = e.second.parent;
                                         return root ? (up != 0 && up != kAll) : (up != 0 && up != handle);
                                     }),
                      out.end());
            for (auto& e : out)
                if (!e.second.parent)
                    e.second.parent = root ? 0 : handle;
            return true;
        }
        if (trace_on())
            fprintf(stderr, "[mtp] proplist %llX refused: hr=%08X code=%04X\n", (unsigned long long)key, (unsigned)r.hr, r.code);
        if (FAILED(r.hr) && r.hr != E_INVALIDARG && r.hr != HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)) {
            error = r.text();
            return false;
        }
        code = r.code;
        if (r.code == RespStoreNotAvail || r.code == RespInvalidHandle || r.code == RespInvalidParent) {
            error = r.text();
            return false;
        }
        // Only an answer that says the request itself is not supported turns
        // it off for the device. Any refusal did: one folder refused
        // (Android/data, a protected one, a general error while the phone was
        // busy) and every listing after it, for as long as the phone stayed
        // plugged in, was one transaction per item.
        const bool unsupported = FAILED(r.hr) || r.code == RespNotSupported || r.code == RespInvalidParameter ||
                                 r.code == 0x2014 /* Specification_By_Format_Unsupported */ ||
                                 r.code == 0xA801 /* Invalid_ObjectPropCode */ || r.code == 0xA805 /* Group_Not_Supported */ ||
                                 r.code == 0xA807 /* Specification_By_Group_Unsupported */ ||
                                 r.code == 0xA808 /* Specification_By_Depth_Unsupported */ ||
                                 r.code == 0xA80A /* ObjectProp_Not_Supported */;
        if (unsupported) {
            // All properties at once not taken: names first, the rest by property (5 more transactions).
            if (d.proplist_all) {
                d.proplist_all = false;
                return fetch_children(d, key, out, error, code);
            }
            d.proplist = false;   // not at all: handles and their infos
        } else
            trial = true;   // this folder only, by handles below; the device's way stays
    }

    // GetObjectHandles + GetObjectInfo each (PTP cameras).
    uint32_t storage_of = storage;
    if (!root) {
        std::lock_guard<std::mutex> g(d.cm);
        const auto it = d.nodes.find(key);
        storage_of    = it == d.nodes.end() ? kAll : it->second.storage;
    }
    std::vector<uint8_t> data;
    Resp r = cmd_read_all(d, OpGetObjectHandles, { storage_of ? storage_of : kAll, 0, root ? kAll : handle }, data);
    if (!r.ok()) {
        code  = r.code;
        error = r.text();
        return false;
    }
    // The property list refused for a folder that lists this way: a device
    // that refuses it for no reason of the folder's. Twice (two folders),
    // and it is asked the slower way from then on, as an unsupported one is.
    if (trial && ++d.proplist_misses >= 2) {
        if (d.proplist_all)
            d.proplist_all = false;
        else
            d.proplist = false;
        d.proplist_misses = 0;
    }
    In                    in(data.data(), data.size());
    std::vector<uint32_t> handles = in.a32();
    out.reserve(handles.size());
    for (uint32_t h : handles) {
        std::vector<uint8_t> info;
        Props                p;
        if (cmd_read_all(d, OpGetObjectInfo, { h }, info).ok() && parse_info(info, p)) {
            big_size(d, h, p);
            out.emplace_back(h, std::move(p));
        }
    }
    return true;
}

// One object's properties, fresh.
bool fetch_one(Dev& d, uint32_t handle, Props& p)
{
    if (d.proplist && d.ops.count(OpGetObjectPropList) && d.proplist_all) {
        std::vector<uint8_t> data;
        if (cmd_read_all(d, OpGetObjectPropList, { handle, 0, kAll, 0, 0 }, data).ok()) {
            std::vector<std::pair<uint32_t, Props>> out;
            parse_props(data, out);
            for (auto& e : out)
                if (e.first == handle) {
                    p = e.second;
                    return true;
                }
        }
    }
    std::vector<uint8_t> info;
    if (!cmd_read_all(d, OpGetObjectInfo, { handle }, info).ok() || !parse_info(info, p))
        return false;
    big_size(d, handle, p);
    return true;
}

std::wstring folded(const std::wstring& s)
{
    std::wstring k = s;
    if (!k.empty())
        ::CharUpperBuffW(&k[0], (DWORD)k.size());
    return k;
}

// What is kept changed (cm held): the memoised folder sizes are old.
void touch(Dev& d) { ++d.gen; }
// Folder `key`'s kids or their names changed (cm held): its name index is old.
void reindex(Dev& d, uint64_t key)
{
    d.index.erase(key);
    ++d.gen;
}

// Item `h`, named `name`, is new among folder `key`'s kids (cm held): added to
// the folder's name index as it is, when it has one.
void index_add(Dev& d, uint64_t key, uint32_t h, const std::wstring& name)
{
    ++d.gen;
    const auto ix = d.index.find(key);
    if (ix == d.index.end() || name.empty())
        return;
    const auto r = ix->second.by.emplace(folded(name), h);
    if (!r.second && r.first->second != h)
        ix->second.dups = true;   // ("a" and "A" both there)
}

// Item `h`, named `name`, is no longer among folder `key`'s kids, or no
// longer under that name (cm held): its name out of the folder's index. The
// index stays: dropped, it was made again from every item at the next lookup
// -- a delete of 1,000 photos out of a DCIM of 30,000 (each next one looked up
// by name) made it 1,000 times. (With two names of one spelling the index is
// not trusted anyway: kid_named() scans.)
void unindex(Dev& d, uint64_t key, uint32_t h, const std::wstring& name)
{
    ++d.gen;
    const auto ix = d.index.find(key);
    if (ix == d.index.end() || name.empty())
        return;
    const auto it = ix->second.by.find(folded(name));
    if (it != ix->second.by.end() && it->second == h)
        ix->second.by.erase(it);
}

// Item `h` of folder `key` renamed from `was` to `now` (cm held).
void index_rename(Dev& d, uint64_t key, uint32_t h, const std::wstring& was, const std::wstring& now)
{
    if (was == now) {
        ++d.gen;
        return;
    }
    unindex(d, key, h, was);
    index_add(d, key, h, now);
}

uint32_t kid_by_scan(Dev& d, const Node& f, const std::wstring& name)
{
    for (uint32_t k : f.kids) {
        auto n = d.nodes.find(k);
        if (n != d.nodes.end() && n->second.name == name)
            return k;
    }
    for (uint32_t k : f.kids) {
        auto n = d.nodes.find(k);
        if (n != d.nodes.end() && same_name(n->second.name, name))
            return k;
    }
    return 0;
}

// The kid of folder `key` named `name` (cm held), as written, else without
// case; 0 for none. Through the folder's name index, made at the first
// lookup and kept until its kids change.
uint32_t kid_named(Dev& d, uint64_t key, const std::wstring& name)
{
    auto f = d.nodes.find(key);
    if (f == d.nodes.end())
        return 0;
    auto ix = d.index.find(key);
    if (ix == d.index.end()) {
        FolderIndex fi;
        fi.by.reserve(f->second.kids.size());
        for (uint32_t k : f->second.kids) {
            auto n = d.nodes.find(k);
            if (n != d.nodes.end() && !n->second.name.empty() && !fi.by.emplace(folded(n->second.name), k).second)
                fi.dups = true;
        }
        ix = d.index.emplace(key, std::move(fi)).first;
    }
    if (ix->second.dups)
        return kid_by_scan(d, f->second, name);   // "a" and "A" both there: the exact one first
    const auto it = ix->second.by.find(folded(name));
    if (it == ix->second.by.end())
        return 0;
    const auto n = d.nodes.find(it->second);
    if (n == d.nodes.end() || n->second.parent != key || !same_name(n->second.name, name)) {
        // Kept wrong (never meant to be): made again next time, the folder scanned now.
        d.index.erase(ix);
        return kid_by_scan(d, f->second, name);
    }
    return it->second;
}

// Folder `key` listed into the cache. Its old kids no longer there are let go
// (and all under them).
// (A loop over a list of what is still to go, not a call a folder deep: a
// device's answer is the device's word, and a chain of folders thousands
// deep ran the thread out of stack.)
// `keep`: items a listing being taken in holds now (list_into_cache_only):
// passed over, and what is under them too -- one the device moved up out of
// a folder let go here was erased though the listing named it, and its new
// folder's kids then held a handle with no node.
void forget_under(Dev& d, uint64_t key, const std::unordered_set<uint32_t>* keep = nullptr)
{
    auto it = d.nodes.find(key);
    if (it == d.nodes.end())
        return;
    d.index.erase(key);
    ++d.gen;
    std::vector<uint32_t> todo = std::move(it->second.kids);
    it->second.kids.clear();
    it->second.listed = it->second.walked = false;
    while (!todo.empty()) {
        const uint32_t k = todo.back();
        todo.pop_back();
        const auto n = d.nodes.find(k);
        if (n == d.nodes.end() || k == key || (keep && keep->count(k)))
            continue;   // (a device that named a folder inside itself: never in a loop)
        todo.insert(todo.end(), n->second.kids.begin(), n->second.kids.end());
        d.index.erase(k);
        d.nodes.erase(n);
    }
}

void unwalk_up(Dev& d, uint64_t key)
{
    for (int guard = 0; guard < 4096; ++guard) {
        auto it = d.nodes.find(key);
        if (it == d.nodes.end())
            return;
        it->second.walked = false;
        if (is_root_key(key))
            return;
        key = it->second.parent;
    }
}

void recover_asides(Dev& d, uint64_t key);

bool list_into_cache_only(Dev& d, uint64_t key, std::wstring& error, uint32_t& code)
{
    std::vector<std::pair<uint32_t, Props>> kids;
    if (!fetch_children(d, key, kids, error, code))
        return false;
    std::lock_guard<std::mutex> g(d.cm);
    Node& folder = d.nodes[key];
    if (is_root_key(key)) {
        folder.dir     = true;
        folder.storage = (uint32_t)(key & 0xFFFFFFFFu);
    }
    std::unordered_set<uint32_t> now;
    now.reserve(kids.size());
    for (auto& k : kids)
        now.insert(k.first);
    // Whether what is kept changed in a way the added-up folder sizes see:
    // only then are they dropped (d.gen). A folder read again as it was --
    // every refresh, every window's look -- dropped them all, and the next
    // listing added up every walked folder under it again, under d.cm.
    bool changed = !folder.listed || folder.kids.size() != kids.size();
    for (uint32_t old : folder.kids)
        if (!now.count(old)) {
            changed = true;
            auto o  = d.nodes.find(old);
            if (o != d.nodes.end()) {
                forget_under(d, old, &now);   // (what the listing has now stays: moved up into this folder)
                d.nodes.erase(old);
            }
        }
    std::vector<uint32_t> order;
    order.reserve(kids.size());
    bool new_dir = false;
    for (auto& k : kids) {
        Node& n          = d.nodes[k.first];
        const bool was   = n.listed;
        const bool known = !n.name.empty();
        const bool     was_dir  = n.dir;
        const uint64_t was_size = n.size;
        auto       kept  = std::move(n.kids);
        const bool walked = n.walked;
        fill_node(n, k.second, key);
        n.kids   = std::move(kept);
        n.listed = was;
        n.walked = walked && n.dir;
        // A folder that is a file now (deleted and a file of its name made,
        // the device reusing the handle): what was kept under it goes.
        if (!n.dir && !n.kids.empty()) {
            forget_under(d, k.first, &now);   // (one of them in this listing -- moved up here -- stays)
            changed = true;
        }
        if (n.dir && !known)
            new_dir = true;
        if (!known || n.dir != was_dir || n.size != was_size)
            changed = true;
        order.push_back(k.first);
    }
    // Re-fetched: the node's own pointer may have moved (d.nodes grew).
    Node& f  = d.nodes[key];
    f.kids   = std::move(order);
    f.listed = true;
    if (f.unreadable) {
        // A walk could not read it before; now it lists: what is under it is
        // to be walked again, and its size is no floor any more.
        f.unreadable = false;
        f.walked     = false;
        changed      = true;
        unwalk_up(d, key);
    }
    d.index.erase(key);   // (names may have changed: the index is made again at its next use)
    if (changed)
        touch(d);
    if (new_dir)
        unwalk_up(d, key);
    return true;
}

// Folder `key` listed into the cache, and an item a broken copy left set
// aside in it put back (recover_asides()).
bool list_into_cache(Dev& d, uint64_t key, std::wstring& error, uint32_t& code)
{
    if (!list_into_cache_only(d, key, error, code))
        return false;
    recover_asides(d, key);
    return true;
}

// ---- paths into keys -------------------------------------------------------------------

bool split_path(const std::wstring& path, Where& w)
{
    w = Where();
    if (path.size() < 5 || ::CompareStringOrdinal(path.data(), 5, kRoot, 5, TRUE) != CSTR_EQUAL)
        return false;
    if (path.size() > 5 && path[5] != L'\\')
        return false;
    std::vector<std::wstring> parts;
    size_t at = 6;
    while (at < path.size()) {
        size_t next = path.find(L'\\', at);
        if (next == std::wstring::npos)
            next = path.size();
        if (next > at)
            parts.push_back(path.substr(at, next - at));
        at = next + 1;
    }
    if (parts.empty())
        return true;   // the devices
    w.device = parts[0];
    if (parts.size() >= 2) {
        w.storage = (uint32_t)wcstoul(parts[1].c_str(), nullptr, 16);
        if (!w.storage)
            return false;
    }
    if (parts.size() > 2)
        w.parts.assign(parts.begin() + 2, parts.end());
    return true;
}

// The key of path's object (listing folders on the way that are not yet).
// On the device's thread. 0 when it is not there.
uint64_t resolve(Dev& d, const Where& w, std::wstring& error, uint32_t& code, bool allow_list = true)
{
    uint64_t key = root_key(w.storage);
    for (const std::wstring& part : w.parts) {
        bool listed;
        {
            std::lock_guard<std::mutex> g(d.cm);
            auto it = d.nodes.find(key);
            listed  = it != d.nodes.end() && it->second.listed;
        }
        if (!listed) {
            if (!allow_list || !list_into_cache(d, key, error, code))
                return 0;
        }
        std::lock_guard<std::mutex> g(d.cm);
        auto it = d.nodes.find(key);
        if (it == d.nodes.end())
            return 0;
        // As written first, then without case.
        const uint64_t found = kid_named(d, key, part);
        if (!found) {
            error = L"Not found on the device";
            code  = RespInvalidHandle;
            return 0;
        }
        key = found;
    }
    return key;
}

// The path of a key, from the cache.
std::wstring path_of_key(Dev& d, uint64_t key)
{
    std::vector<std::wstring> parts;
    uint32_t                  storage = 0;
    for (int guard = 0; guard < 4096; ++guard) {
        if (is_root_key(key)) {
            storage = (uint32_t)(key & 0xFFFFFFFFu);
            break;
        }
        auto it = d.nodes.find(key);
        if (it == d.nodes.end())
            return std::wstring();
        parts.push_back(it->second.name);
        if (it->second.parent == key)
            return std::wstring();   // never: a folder its own parent
        key = it->second.parent;
    }
    std::reverse(parts.begin(), parts.end());
    return path_of(d.info.key, storage, parts);
}

// Everything under folder `key` added up, from the cache (lock held): false
// when part of it was never listed. `partial`: some folder in it could not be.
bool subtree_bytes(Dev& d, uint64_t key, uint64_t& bytes, bool& partial, int depth = 0)
{
    if (depth > 512)
        return false;
    auto it = d.nodes.find(key);
    if (it == d.nodes.end())
        return false;
    Node& n = it->second;   // (stays put: nothing is added to the map below)
    if (!n.dir && !is_root_key(key)) {
        bytes += n.size;
        return true;
    }
    // Added up already, and nothing kept changed since: taken as it was.
    if (n.memo_gen != d.gen) {
        uint64_t mine = 0;
        // (One a walk could not read is known as nothing: its size a floor. It is not listed.)
        bool     part = n.unreadable, ok = n.listed || n.unreadable;
        if (ok)
            for (uint32_t k : n.kids)
                if (!subtree_bytes(d, k, mine, part, depth + 1)) {
                    ok = false;
                    break;
                }
        n.memo_gen     = d.gen;
        n.memo_ok      = ok;
        n.memo_bytes   = mine;
        n.memo_partial = part;
    }
    if (!n.memo_ok)
        return false;
    bytes += n.memo_bytes;
    partial = partial || n.memo_partial;
    return true;
}

void entries_of(Dev& d, uint64_t key, const std::wstring& path, Listing& out)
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
    auto it = d.nodes.find(key);
    if (it == d.nodes.end())
        return;
    out.entries.reserve(it->second.kids.size());
    for (uint32_t k : it->second.kids) {
        auto n = d.nodes.find(k);
        if (n == d.nodes.end() || n->second.name.empty())
            continue;
        const Node& nd = n->second;
        Entry       e{};
        e.name  = (uint32_t)out.names.size();
        e.len   = (uint16_t)std::min<size_t>(nd.name.size(), 0xFFFE);
        e.attrs = (nd.dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL) |
                  (nd.read_only ? FILE_ATTRIBUTE_READONLY : 0) | (nd.name[0] == L'.' ? FILE_ATTRIBUTE_HIDDEN : 0);
        e.ext   = e.len;
        if (!nd.dir)
            for (int i = e.len - 1; i > 0; --i)
                if (nd.name[(size_t)i] == L'.') {
                    e.ext = (uint16_t)i;
                    break;
                }
        e.size  = nd.dir ? 0 : (int64_t)nd.size;
        e.mtime = nd.mtime;
        e.ctime = nd.ctime;
        // A folder walked to its end (a search under it, "Calculate folder
        // sizes on this storage"): its size, for nothing.
        if (nd.dir && nd.walked) {
            uint64_t bytes   = 0;
            bool     partial = false;
            if (subtree_bytes(d, k, bytes, partial)) {
                e.size = (int64_t)bytes;
                e.flags |= kSized | (partial ? kPartial : 0u);
            }
        }
        // (No out.paths: an item's path is its folder's and its name -- and a
        // listing changed in place by Filo gets entries no paths are kept for.)
        out.names.insert(out.names.end(), nd.name.begin(), nd.name.begin() + e.len);
        out.entries.push_back(e);
        if (nd.dir)
            ++out.dirs;
        else {
            ++out.files;
            out.bytes += e.size;
        }
    }
}

// ---- storages ----------------------------------------------------------------------------

std::vector<Storage> read_storages(Dev& d, uint32_t& code)
{
    std::vector<Storage> out;
    std::vector<uint8_t> data;
    Resp r = cmd_read_all(d, OpGetStorageIDs, {}, data);
    code   = r.code;
    if (!r.ok())
        return out;
    In in(data.data(), data.size());
    for (uint32_t id : in.a32()) {
        if ((id & 0xFFFF) == 0)
            continue;   // a logical storage that is not there (a card slot without a card)
        std::vector<uint8_t> info;
        Storage              s;
        s.id = id;
        if (cmd_read_all(d, OpGetStorageInfo, { id }, info).ok()) {
            In i(info.data(), info.size());
            i.u16();                          // storage type
            i.u16();                          // file system type
            const uint16_t access = i.u16();  // 0 read-write, 1 read-only no delete, 2 read-only with delete
            s.capacity  = i.u64();
            s.free      = i.u64();
            i.u32();                          // free space in objects
            s.description = i.str();
            const std::wstring volume = i.str();
            s.read_only = access == 1 || access == 2;
            if (s.description.empty())
                s.description = volume;
        }
        if (s.description.empty())
            s.description = L"Storage";
        out.push_back(s);
    }
    // Two of one description told apart.
    for (size_t i = 0; i < out.size(); ++i)
        for (size_t j = i + 1, n = 2; j < out.size(); ++j)
            if (same_name(out[i].description, out[j].description))
                out[j].description += L" (" + std::to_wstring(n++) + L")";
    return out;
}

// The storages read again (on the device's thread); true when they changed.
bool refresh_storages(Dev& d)
{
    uint32_t             code = 0;
    std::vector<Storage> s    = read_storages(d, code);
    bool                 changed;
    std::vector<uint32_t> gone;   // storages kept before that are not there now
    {
        std::lock_guard<std::mutex> g(g_lock);
        std::vector<Storage>& was = d.info.storages;
        // (One of the same number but another size or name: another card, the old one gone.)
        for (const Storage& w : was)
            if (std::none_of(s.begin(), s.end(), [&](const Storage& n) {
                    return n.id == w.id && n.capacity == w.capacity && n.description == w.description;
                }))
                gone.push_back(w.id);
        changed = was.size() != s.size();
        for (size_t i = 0; !changed && i < s.size(); ++i)
            changed = was[i].id != s[i].id || was[i].free != s[i].free || was[i].capacity != s[i].capacity ||
                      was[i].description != s[i].description;
        const std::wstring note =
            s.empty() ? (d.info.kind == Kind::Phone ? L"Unlock the phone, and pick File transfer in its USB settings"
                                                    : L"The device shows no storage")
                      : std::wstring();
        changed = changed || note != d.info.note;
        d.info.storages = s;
        d.info.note     = note;
        d.info.ready    = true;
    }
    // A storage gone: what was kept of it goes. Only then: its free space or a
    // new card is no reason to drop every folder's name index and the folder
    // sizes (a storage event per file written during a copy rebuilt the
    // target folder's index for every file).
    if (!gone.empty()) {
        auto dropped = [&gone](uint32_t id) { return std::find(gone.begin(), gone.end(), id) != gone.end(); };
        std::lock_guard<std::mutex> g(d.cm);
        d.index.clear();
        touch(d);
        for (auto it = d.nodes.begin(); it != d.nodes.end();) {
            bool keep = false;
            for (const Storage& st : s)
                keep = keep || (!dropped(st.id) && (it->second.storage == st.id ||
                                                    (is_root_key(it->first) && (uint32_t)it->first == st.id)));
            it = keep ? std::next(it) : d.nodes.erase(it);
        }
    }
    return changed;
}

// ---- events -------------------------------------------------------------------------------

uint32_t handle_of_id(const wchar_t* id)
{
    // Microsoft's MTP driver: "o<hex>" an object, "s<hex>" a storage.
    if (!id || (id[0] != L'o' && id[0] != L'O') || !id[1])
        return 0;
    wchar_t* end = nullptr;
    const unsigned long v = wcstoul(id + 1, &end, 16);
    return end && !*end ? (uint32_t)v : 0;
}

void on_event(const std::shared_ptr<Dev>& dp, const GUID& what, const std::wstring& id, const std::wstring& parent_id);

class EventSink final : public IPortableDeviceEventCallback
{
public:
    explicit EventSink(std::weak_ptr<Dev> d) : d_(std::move(d)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (riid == IID_IUnknown || riid == __uuidof(IPortableDeviceEventCallback)) {
            *out = static_cast<IPortableDeviceEventCallback*>(this);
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
    HRESULT STDMETHODCALLTYPE OnEvent(IPortableDeviceValues* v) override
    {
        auto d = d_.lock();
        if (!d || !v)
            return S_OK;
        GUID what{};
        v->GetGuidValue(WPD_EVENT_PARAMETER_EVENT_ID, &what);
        PWSTR id = nullptr, parent = nullptr;
        v->GetStringValue(WPD_OBJECT_ID, &id);
        v->GetStringValue(WPD_OBJECT_PARENT_ID, &parent);
        on_event(d, what, id ? id : L"", parent ? parent : L"");
        ::CoTaskMemFree(id);
        ::CoTaskMemFree(parent);
        return S_OK;
    }

private:
    std::weak_ptr<Dev> d_;
    LONG               refs_ = 1;
};

void post(Dev& d, int prio, std::function<void()> fn)
{
    {
        std::lock_guard<std::mutex> g(d.qm);
        if (d.stop)
            return;
        Task t;
        t.fn = std::move(fn);
        d.q[prio].push_back(std::move(t));
    }
    d.qcv.notify_one();
}

void device_gone(const std::shared_ptr<Dev>& d);

void on_event(const std::shared_ptr<Dev>& dp, const GUID& what, const std::wstring& id, const std::wstring& parent_id)
{
    Dev& d = *dp;
    if (what == WPD_EVENT_DEVICE_REMOVED) {
        device_gone(dp);
        return;
    }
    const uint32_t h = handle_of_id(id.c_str());
    if (trace_on())
        fprintf(stderr, "[mtp] event %s id='%s' parent='%s'\n",
                what == WPD_EVENT_OBJECT_ADDED ? "added" : what == WPD_EVENT_OBJECT_REMOVED ? "removed"
                : what == WPD_EVENT_OBJECT_UPDATED ? "updated" : "other",
                narrow(id).c_str(), narrow(parent_id).c_str());
    if (what == WPD_EVENT_OBJECT_REMOVED) {
        std::wstring folder;
        {
            std::lock_guard<std::mutex> g(d.cm);
            auto it = d.nodes.find(h);
            if (h && it != d.nodes.end()) {
                const uint64_t     parent = it->second.parent;
                const std::wstring name   = it->second.name;
                folder                    = path_of_key(d, parent);
                forget_under(d, h);
                d.nodes.erase(h);
                auto p = d.nodes.find(parent);
                if (p != d.nodes.end())
                    p->second.kids.erase(std::remove(p->second.kids.begin(), p->second.kids.end(), h), p->second.kids.end());
                unindex(d, parent, h, name);
            }
        }
        if (!folder.empty())
            tell_folder(folder);
        else if (!id.empty() && (id[0] == L's' || id[0] == L'S'))
            post(d, Interactive, [dp] {
                if (refresh_storages(*dp))
                    tell_devices();
            });
        return;
    }
    if (what == WPD_EVENT_OBJECT_ADDED || what == WPD_EVENT_OBJECT_UPDATED) {
        if (!h) {
            // A storage came (a phone unlocked) or something not an object.
            post(d, Interactive, [dp] {
                if (refresh_storages(*dp))
                    tell_devices();
            });
            return;
        }
        // One Filo itself just made or changed: what note_made() read is
        // what this event would read again.
        {
            std::lock_guard<std::mutex> g(d.cm);
            const auto r = d.recent.find(h);
            if (r != d.recent.end() && Clock::now() - r->second < std::chrono::seconds(3))
                return;
        }
        post(d, Interactive, [dp, h] {
            Dev&  d = *dp;
            Props p;
            if (!fetch_one(d, h, p))
                return;
            const uint64_t parent = parent_key_of(p);
            std::wstring   folder, left;   // the folder it is in now; the one it left (moved)
            {
                std::lock_guard<std::mutex> g(d.cm);
                // Moved out of `from`: no longer among that folder's items (it
                // showed there, and a delete or rename there acted on it), and
                // that folder's windows told.
                auto drop_from = [&](uint64_t from, const std::wstring& was_named) {
                    auto op = d.nodes.find(from);
                    if (op != d.nodes.end())
                        op->second.kids.erase(std::remove(op->second.kids.begin(), op->second.kids.end(), h),
                                              op->second.kids.end());
                    unindex(d, from, h, was_named);
                    left = path_of_key(d, from);
                };
                auto pf = d.nodes.find(parent);
                if (pf == d.nodes.end() || !pf->second.listed) {
                    // A folder not listed: nothing kept to change. Known items only updated.
                    auto it = d.nodes.find(h);
                    if (it != d.nodes.end()) {
                        const uint64_t     was_in   = it->second.parent;
                        const std::wstring was_name = it->second.name;
                        auto kids = std::move(it->second.kids);
                        const bool listed = it->second.listed, walked = it->second.walked;
                        fill_node(it->second, p, parent);
                        it->second.kids = std::move(kids);
                        it->second.listed = listed, it->second.walked = walked;
                        if (was_in != parent)
                            drop_from(was_in, was_name);
                        else
                            index_rename(d, was_in, h, was_name, it->second.name);
                    }
                } else {
                    const bool had = d.nodes.count(h) != 0;
                    Node&      n   = d.nodes[h];
                    auto kids = std::move(n.kids);
                    const bool listed = n.listed, walked = n.walked;
                    const uint64_t     old_parent = n.parent;
                    const std::wstring old_name   = n.name;
                    fill_node(n, p, parent);
                    n.kids   = std::move(kids);
                    n.listed = listed, n.walked = walked && n.dir;
                    const bool         is_dir = n.dir;
                    const std::wstring name   = n.name;
                    if (had && old_parent != parent)
                        drop_from(old_parent, old_name);
                    touch(d);   // (its size or date may be another: the memoised sizes)
                    // The folder's name index is changed, not dropped: a camera's
                    // burst or an app's sync into a big folder (DCIM) dropped it at
                    // every item, and the next lookup made it again from all of them.
                    // (A handle new to the engine is in no folder's items: not
                    // looked for among them -- a scan of DCIM's 30,000 per photo.)
                    Node& f = d.nodes[parent];
                    if (!had || std::find(f.kids.begin(), f.kids.end(), h) == f.kids.end()) {
                        f.kids.push_back(h);
                        index_add(d, parent, h, name);
                        if (is_dir)
                            unwalk_up(d, parent);
                    } else if (name != old_name) {
                        index_rename(d, parent, h, old_name, name);   // renamed where it is
                    }
                    folder = path_of_key(d, parent);
                }
            }
            if (!left.empty())
                tell_folder(left);
            if (!folder.empty())
                tell_folder(folder);
        });
    }
    (void)parent_id;
}

// ---- the device's thread -------------------------------------------------------------------

std::wstring sanitize_key(const std::wstring& s)
{
    std::wstring k;
    for (wchar_t c : s)
        if ((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'-' || c == L'_')
            k += c;
    if (k.size() > 40)
        k.resize(40);
    return k;
}

std::wstring hash_key(const std::wstring& s)
{
    uint64_t h = 1469598103934665603ull;
    for (wchar_t c : s) {
        h ^= (uint64_t)(towlower(c));
        h *= 1099511628211ull;
    }
    wchar_t buf[24];
    swprintf(buf, 24, L"d%016llx", (unsigned long long)h);
    return buf;
}

std::wstring string_prop(IPortableDeviceValues* v, const PROPERTYKEY& k)
{
    PWSTR        raw = nullptr;
    std::wstring s;
    if (v && SUCCEEDED(v->GetStringValue(k, &raw)) && raw)
        s = raw;
    ::CoTaskMemFree(raw);
    return s;
}

// Opens the device and learns what it is. False: not one Filo takes (a USB
// disk WPD also lists), or it could not be opened (`note` says).
bool open_device(Dev& d, bool& not_ours)
{
    not_ours = false;
    HRESULT hr = ::CoCreateInstance(CLSID_PortableDeviceFTM, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d.dev));
    if (FAILED(hr) || !d.dev)
        return false;
    IPortableDeviceValues* client = values();
    if (client) {
        client->SetStringValue(WPD_CLIENT_NAME, L"Filo");
        client->SetUnsignedIntegerValue(WPD_CLIENT_MAJOR_VERSION, 1);
        client->SetUnsignedIntegerValue(WPD_CLIENT_MINOR_VERSION, 0);
        client->SetUnsignedIntegerValue(WPD_CLIENT_REVISION, 0);
        client->SetUnsignedIntegerValue(WPD_CLIENT_SECURITY_QUALITY_OF_SERVICE, SECURITY_IMPERSONATION);
        client->SetUnsignedIntegerValue(WPD_CLIENT_DESIRED_ACCESS, GENERIC_READ | GENERIC_WRITE);
    }
    hr = d.dev->Open(d.pnp.c_str(), client);
    if (hr == E_ACCESSDENIED && client) {
        client->SetUnsignedIntegerValue(WPD_CLIENT_DESIRED_ACCESS, GENERIC_READ);
        hr = d.dev->Open(d.pnp.c_str(), client);
    }
    release(client);
    if (FAILED(hr)) {
        release(d.dev);
        return false;
    }

    // What it is: only MTP and PTP devices.
    IPortableDeviceContent*    content = nullptr;
    IPortableDeviceProperties* props   = nullptr;
    IPortableDeviceValues*     got     = nullptr;
    std::wstring               protocol, serial, friendly, manufacturer, model;
    ULONG                      type    = 0;
    if (SUCCEEDED(d.dev->Content(&content)) && content && SUCCEEDED(content->Properties(&props)) && props) {
        IPortableDeviceKeyCollection* keys = nullptr;
        ::CoCreateInstance(CLSID_PortableDeviceKeyCollection, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&keys));
        if (keys) {
            keys->Add(WPD_DEVICE_PROTOCOL);
            keys->Add(WPD_DEVICE_SERIAL_NUMBER);
            keys->Add(WPD_DEVICE_FRIENDLY_NAME);
            keys->Add(WPD_DEVICE_MANUFACTURER);
            keys->Add(WPD_DEVICE_MODEL);
            keys->Add(WPD_DEVICE_TYPE);
            props->GetValues(WPD_DEVICE_OBJECT_ID, keys, &got);
            keys->Release();
        }
    }
    if (got) {
        protocol     = string_prop(got, WPD_DEVICE_PROTOCOL);
        serial       = string_prop(got, WPD_DEVICE_SERIAL_NUMBER);
        friendly     = string_prop(got, WPD_DEVICE_FRIENDLY_NAME);
        manufacturer = string_prop(got, WPD_DEVICE_MANUFACTURER);
        model        = string_prop(got, WPD_DEVICE_MODEL);
        got->GetUnsignedIntegerValue(WPD_DEVICE_TYPE, &type);
    }
    release(got);
    release(props);
    release(content);
    // ("MTP: 1.00", "PTP"...: in any case -- "Mtp" was refused.)
    const bool mtp = protocol.size() >= 3 && (::CompareStringOrdinal(protocol.c_str(), 3, L"MTP", 3, TRUE) == CSTR_EQUAL ||
                                              ::CompareStringOrdinal(protocol.c_str(), 3, L"PTP", 3, TRUE) == CSTR_EQUAL);
    if (!mtp) {
        not_ours = true;
        d.dev->Close();
        release(d.dev);
        return false;
    }

    // What it can do (GetDeviceInfo): also tells that raw commands work.
    std::vector<uint8_t> info;
    Resp r = cmd_read_all(d, OpGetDeviceInfo, {}, info);
    d.raw  = r.ok();
    std::wstring ext;
    if (d.raw) {
        In in(info.data(), info.size());
        in.u16();   // standard version
        in.u32();   // vendor extension id
        in.u16();
        ext = in.str();
        in.u16();   // functional mode
        for (uint16_t op : in.a16())
            d.ops.insert(op);
        if (serial.empty()) {
            in.a16();   // events
            in.a16();   // device properties
            in.a16();   // capture formats
            in.a16();   // playback formats
            const std::wstring man = in.str();
            const std::wstring mod = in.str();
            in.str();   // device version
            serial = in.str();
            if (manufacturer.empty())
                manufacturer = man;
            if (model.empty())
                model = mod;
        }
    }
    d.android   = ext.find(L"android.com") != std::wstring::npos || d.ops.count(OpGetPartial64);
    d.partial64 = d.raw && d.ops.count(OpGetPartial64) != 0;

    std::wstring key = sanitize_key(serial);
    if (key.empty())
        key = hash_key(d.pnp);
    std::wstring name = friendly.empty() ? (model.empty() ? std::wstring(L"Device") : model) : friendly;
    {
        std::lock_guard<std::mutex> g(g_lock);
        // A key or a name another device has: told apart.
        for (int n = 2;; ++n) {
            bool clash = false;
            for (auto& o : g_devs)
                clash = clash || (o.get() != &d && !o->gone && o->info.key == key);
            if (!clash)
                break;
            key = sanitize_key(serial.empty() ? hash_key(d.pnp) : serial) + L"-" + std::to_wstring(n);
        }
        std::wstring shown = name;
        for (int n = 2;; ++n) {
            bool clash = false;
            for (auto& o : g_devs)
                clash = clash || (o.get() != &d && !o->gone && same_name(o->info.name, shown));
            if (!clash)
                break;
            shown = name + L" (" + std::to_wstring(n) + L")";
        }
        d.info.key          = key;
        d.info.name         = shown;
        d.info.manufacturer = manufacturer;
        d.info.model        = model;
        // (An Android phone calls itself a media player, often.)
        d.info.kind = d.android || type == WPD_DEVICE_TYPE_PHONE                          ? Kind::Phone
                      : type == WPD_DEVICE_TYPE_CAMERA || type == WPD_DEVICE_TYPE_VIDEO   ? Kind::Camera
                      : type == WPD_DEVICE_TYPE_MEDIA_PLAYER || type == WPD_DEVICE_TYPE_AUDIO_RECORDER ? Kind::Player
                                                                                            : Kind::Other;
        d.info.partial_read  = d.raw && (d.ops.count(OpGetPartial64) || d.ops.count(OpGetPartialObject));
        d.info.partial_write = d.raw && d.ops.count(OpSendPartial) && d.ops.count(OpBeginEdit) && d.ops.count(OpEndEdit);
        if (!d.raw)
            d.info.note = L"Filo cannot speak to this device";
    }
    return true;
}

void mark_ended(Dev& d)
{
    std::lock_guard<std::mutex> g(d.em);
    d.ended = true;
    d.ecv.notify_all();
}

void device_loop(std::shared_ptr<Dev> dp)
{
    Dev& d = *dp;
    d.tid  = ::GetCurrentThreadId();
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool not_ours = false;
    if (!open_device(d, not_ours)) {
        d.gone = true;
        {
            std::lock_guard<std::mutex> g(g_lock);
            g_devs.erase(std::remove(g_devs.begin(), g_devs.end(), dp), g_devs.end());
            // Neither MTP nor PTP: not opened again at the next device change
            // (one that could not be opened now is tried again then).
            if (not_ours) {
                std::wstring k = d.pnp;
                for (auto& c : k)
                    c = (wchar_t)towlower(c);
                g_refused.insert(k);
            }
        }
        ::CoUninitialize();
        mark_ended(d);
        return;
    }
    if (d.raw)
        refresh_storages(d);
    else {
        std::lock_guard<std::mutex> g(g_lock);
        d.info.ready = true;
    }
    // Events.
    d.sink = new EventSink(dp);
    if (FAILED(d.dev->Advise(0, d.sink, nullptr, &d.cookie)))
        d.cookie = nullptr;
    tell_devices();

    for (;;) {
        Task t;
        {
            std::unique_lock<std::mutex> lock(d.qm);
            for (;;) {
                if (d.stop)
                    break;
                int pick = -1;
                for (int p = 0; p < kPrios && pick < 0; ++p)
                    if (!d.q[p].empty() && (p != Thumbs || d.transfers.load() == 0))
                        pick = p;
                if (pick >= 0) {
                    t = std::move(d.q[pick].front());
                    d.q[pick].pop_front();
                    break;
                }
                // A phone not unlocked yet: asked again now and then (its
                // event does not always come).
                d.qcv.wait_for(lock, std::chrono::milliseconds(1500));
                if (!d.stop && d.raw && Clock::now() - d.last_poll > std::chrono::milliseconds(1500)) {
                    bool empty;
                    {
                        std::lock_guard<std::mutex> g(g_lock);
                        empty = d.info.storages.empty();
                    }
                    if (empty) {
                        d.last_poll = Clock::now();
                        lock.unlock();
                        if (refresh_storages(d))
                            tell_devices();
                        lock.lock();
                    }
                }
            }
            if (d.stop && !t.fn)
                break;
        }
        if (t.fn)
            t.fn();
    }
    // Whatever still waits is let go: a waiter's task only marks it done (it
    // is abandoned); a posted one (an event's) is dropped.
    {
        std::deque<Task> left[kPrios];
        {
            std::lock_guard<std::mutex> g(d.qm);
            for (int p = 0; p < kPrios; ++p)
                left[p].swap(d.q[p]);
        }
        for (auto& q : left)
            for (auto& t : q)
                if (t.abandoned) {
                    *t.abandoned = true;
                    t.fn();
                }
    }
    if (d.cookie) {
        d.dev->Unadvise(d.cookie);
        ::CoTaskMemFree(d.cookie);
        d.cookie = nullptr;
    }
    release(d.sink);
    if (d.dev) {
        d.dev->Close();
        release(d.dev);
    }
    ::CoUninitialize();
    mark_ended(d);
}

void device_gone(const std::shared_ptr<Dev>& d)
{
    if (d->gone.exchange(true))
        return;
    {
        std::lock_guard<std::mutex> g(d->qm);
        d->stop = true;
    }
    d->qcv.notify_all();
    {
        std::lock_guard<std::mutex> g(g_lock);
        g_devs.erase(std::remove(g_devs.begin(), g_devs.end(), d), g_devs.end());
    }
    // Its thread (detached) ends by itself once its call in hand returns.
    tell_devices();
}

// ---- the manager: which devices are there -----------------------------------------------------

void scan_now()
{
    IPortableDeviceManager* mgr = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_PortableDeviceManager, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mgr))) || !mgr)
        return;
    mgr->RefreshDeviceList();
    // The list asked for twice (its count, then the ids). A device that came
    // between the two made the second call fail (too small a buffer), and the
    // list was taken as empty: every phone and camera plugged in was dropped
    // as gone -- its windows left, a copy to or from it failed. Asked again
    // then; a list that still cannot be had changes nothing.
    std::vector<std::wstring> now;
    bool                      listed = false;
    for (int attempt = 0; attempt < 3 && !listed; ++attempt) {
        DWORD n = 0;
        if (FAILED(mgr->GetDevices(nullptr, &n)))
            break;
        std::vector<PWSTR> ids(n, nullptr);
        if (n && FAILED(mgr->GetDevices(ids.data(), &n))) {
            for (PWSTR id : ids)
                ::CoTaskMemFree(id);   // (none, as a rule: freed should one have been given)
            continue;
        }
        for (DWORD i = 0; i < n && i < ids.size(); ++i) {
            if (ids[i])
                now.push_back(ids[i]);
            ::CoTaskMemFree(ids[i]);
        }
        listed = true;
    }
    mgr->Release();
    if (!listed)
        return;

    std::vector<std::shared_ptr<Dev>> went;
    {
        std::lock_guard<std::mutex> g(g_lock);
        for (auto& d : g_devs) {
            bool there = false;
            for (const std::wstring& id : now)
                there = there || same_name(id, d->pnp);
            if (!there)
                went.push_back(d);
        }
    }
    for (auto& d : went)
        device_gone(d);
    // Ids seen already and not taken (USB disks, not MTP/PTP) are not opened again.
    for (const std::wstring& id : now) {
        std::wstring k = id;
        for (auto& c : k)
            c = (wchar_t)towlower(c);
        // WPD's file-system devices (USB disks: "SWD\WPDBUSENUM\{...}") are drives already.
        const bool           disk = k.find(L"wpdbusenum") != std::wstring::npos;
        std::shared_ptr<Dev> d;
        {
            std::lock_guard<std::mutex> g(g_lock);
            bool have = false;
            for (auto& o : g_devs)
                have = have || same_name(o->pnp, id);
            if (have || g_refused.count(k))
                continue;
            if (disk) {
                g_refused.insert(k);
                continue;
            }
            // (Made only for a device new to it: one was made -- its queues,
            // its maps -- for every id at every scan, and dropped.)
            d      = std::make_shared<Dev>();
            d->pnp = id;
            g_devs.push_back(d);
        }
        std::thread(device_loop, d).detach();
    }
}

void manager_loop()
{
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    scan_now();
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(g_mm);
            g_mcv.wait(lock, [] { return g_rescan || g_quit; });
            if (g_quit)
                break;
            g_rescan = false;
        }
        // Several notices in a row: one scan, a moment after the last.
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        {
            std::lock_guard<std::mutex> g(g_mm);
            g_rescan = false;
        }
        scan_now();
    }
    ::CoUninitialize();
}

// ---- transfers -----------------------------------------------------------------------

struct TransferMark
{
    Dev& d;
    explicit TransferMark(Dev& dev) : d(dev) { ++d.transfers; }
    ~TransferMark()
    {
        if (--d.transfers == 0)
            d.qcv.notify_one();   // thumbnails may go on
    }
};

// The next chunk's size from how long the last one took: about 120 ms each.
void adapt(Dev& d, uint32_t bytes, double ms)
{
    if (bytes < (64u << 10) || ms <= 0.5)
        return;
    double want = (double)bytes * 120.0 / ms;
    want        = std::max(256.0 * 1024, std::min(want, 32.0 * 1024 * 1024));
    // Smoothed, in 64 KB steps.
    const double next = 0.6 * (double)d.chunk.load() + 0.4 * want;
    d.chunk.store(std::max<uint32_t>(256u << 10, ((uint32_t)next) & ~((64u << 10) - 1)));
}

// A chunk of the object at `offset` into `to` (on the device's thread).
Resp read_chunk(Dev& d, uint32_t handle, uint64_t offset, uint32_t n, uint8_t* to, uint32_t& got)
{
    got = 0;
    auto sink = [&](const uint8_t* p, uint32_t k) {
        const uint32_t room = n - got;
        const uint32_t take = std::min(room, k);
        memcpy(to + got, p, take);
        got += take;
        return true;
    };
    if (d.ops.count(OpGetPartial64))
        return cmd_read(d, OpGetPartial64, { handle, (uint32_t)offset, (uint32_t)(offset >> 32), n }, sink, n, false);
    // GetPartialObject's offset has 32 bits: past 4 GB it read the file's
    // start again, and a camera's long video was copied wrong, said done.
    // (reads_in_chunks() keeps such a file whole; this only refuses.)
    if (offset + n > 0xFFFFFFFFull) {
        Resp r;
        r.hr   = S_OK;
        r.code = RespNotSupported;
        return r;
    }
    return cmd_read(d, OpGetPartialObject, { handle, (uint32_t)offset, n }, sink, n, false);
}

// Whether a file of `size` bytes is read in chunks (read_chunk()), or whole
// (OpGetObject): a device with only GetPartialObject reads one of 4 GB or
// more whole -- its 32-bit offset cannot reach past 4 GB.
bool reads_in_chunks(const Dev& d, uint64_t size)
{
    return d.info.partial_read && (d.partial64 || size <= 0xFFFFFFFFull);
}

struct Overlapped
{
    OVERLAPPED o{};
    bool       pending = false;
    Overlapped() { o.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~Overlapped()
    {
        if (o.hEvent)
            ::CloseHandle(o.hEvent);
    }
};

bool finish_io(HANDLE f, Overlapped& ov, DWORD& done)
{
    done = 0;
    if (!ov.pending)
        return true;
    ov.pending = false;
    return ::GetOverlappedResult(f, &ov.o, &done, TRUE) != 0;
}

std::wstring long_name(const std::wstring& p) { return long_path(p); }

// Which device and object a path is (on the caller's thread: resolves on the device's).
struct Ref
{
    std::shared_ptr<Dev> d;
    Where                w;
    uint64_t             key = 0;
    Node                 node;
};

bool find_ref(const std::wstring& path, Ref& r, std::wstring& error, const std::atomic<bool>* cancel = nullptr)
{
    if (!split_path(path, r.w) || r.w.device.empty() || !r.w.storage) {
        error = L"Not a device item";
        return false;
    }
    r.d = find_dev(r.w.device);
    if (!r.d) {
        error = L"The device is not connected";
        return false;
    }
    uint32_t code = 0;
    bool     ok   = run_on(*r.d, Interactive, [&] {
        r.key = resolve(*r.d, r.w, error, code);
        if (r.key) {
            std::lock_guard<std::mutex> g(r.d->cm);
            auto it = r.d->nodes.find(r.key);
            if (it != r.d->nodes.end())
                r.node = meta_of(it->second);
            else if (is_root_key(r.key))
                r.node.dir = true;
        }
    }, cancel);
    if (!ok && error.empty())
        error = L"The device is not connected";
    return ok && r.key;
}

// A file's size and date as the device has them now, not as its folder was
// listed (hours ago, maybe; a photo still being saved then, a recording that
// grew since without an event): what a copy reads to. The cache follows, and
// the folder's windows when it changed. Kept as it was when the device does
// not answer (the transfer then says why). On the caller's thread.
void freshen(Ref& r)
{
    if (!r.d || r.node.dir || is_root_key(r.key))
        return;
    // Only a file still being written can have changed since it was listed --
    // one dated within the last day (26 hours: a phone's clock read in another
    // zone than this PC's), in the future, or not dated at all. An older one is
    // taken as listed: asking each file again was one more round trip to the
    // device per file -- minutes over a copy of thousands of photos.
    if (r.node.mtime > 0) {
        FILETIME now_ft{};
        ::GetSystemTimeAsFileTime(&now_ft);
        const int64_t now  = ((int64_t)now_ft.dwHighDateTime << 32) | now_ft.dwLowDateTime;
        const int64_t kDay = 26LL * 3600 * 10000000LL;
        if (r.node.mtime < now - kDay)
            return;
    }
    Props p;
    bool  got = false;
    run_on(*r.d, Interactive, [&] { got = fetch_one(*r.d, (uint32_t)r.key, p); });
    if (!got || !p.has_size || p.format == kFormatFolder)
        return;
    const int64_t mtime = parse_date(p.modified);
    if (p.size == r.node.size && (!mtime || mtime == r.node.mtime))
        return;
    r.node.size = p.size;
    if (mtime)
        r.node.mtime = mtime;
    std::wstring folder;
    {
        std::lock_guard<std::mutex> g(r.d->cm);
        auto it = r.d->nodes.find(r.key);
        if (it != r.d->nodes.end()) {
            it->second.size = p.size;
            if (mtime)
                it->second.mtime = mtime;
            touch(*r.d);
            folder = path_of_key(*r.d, it->second.parent);
        }
    }
    if (!folder.empty())
        tell_folder(folder);
}

// The item was made / changed / removed by Filo: the cache follows, and the
// windows on its folder hear of it.
void note_made(Dev& d, uint64_t parent, uint32_t handle)
{
    Props p;
    const bool got = fetch_one(d, handle, p);
    if (trace_on())
        fprintf(stderr, "[mtp] made %08X in %llX: got=%d file='%s' name='%s' parent=%08X storage=%08X fmt=%04X size=%llu\n",
                handle, (unsigned long long)parent, (int)got, narrow(p.file).c_str(), narrow(p.name).c_str(), p.parent,
                p.storage, p.format, (unsigned long long)p.size);
    if (!got)
        return;
    std::wstring folder;
    {
        std::lock_guard<std::mutex> g(d.cm);
        const auto now = Clock::now();
        if (d.recent.size() > 256)
            for (auto it = d.recent.begin(); it != d.recent.end();)
                it = now - it->second > std::chrono::seconds(3) ? d.recent.erase(it) : std::next(it);
        d.recent[handle] = now;
        const bool had = d.nodes.count(handle) != 0;   // (no folder's kids hold one not in d.nodes)
        Node& n = d.nodes[handle];
        const bool         known    = !n.name.empty();
        const uint64_t     was_in   = n.parent;
        const std::wstring was_name = n.name;
        auto kids = std::move(n.kids);
        const bool listed = n.listed;
        fill_node(n, p, parent);
        n.kids   = std::move(kids);
        n.listed = listed;
        const bool         is_dir = n.dir;
        const std::wstring name   = n.name;
        touch(d);
        if (known) {
            // Renamed or moved: the names of the folder(s) it is and was in,
            // changed for it alone. Moved: out of its old folder's items too
            // (it stayed among them, a second row there, until that folder
            // was read again).
            if (was_in != parent) {
                auto op = d.nodes.find(was_in);
                if (op != d.nodes.end())
                    op->second.kids.erase(std::remove(op->second.kids.begin(), op->second.kids.end(), handle),
                                          op->second.kids.end());
                unindex(d, was_in, handle, was_name);
            } else
                index_rename(d, parent, handle, was_name, name);
        }
        auto pf = d.nodes.find(parent);
        // A handle new to the engine is in no folder's items: not looked for
        // among them (a scan of the whole folder per item -- DCIM's 30,000 at
        // each file a copy put there).
        if (pf != d.nodes.end() && pf->second.listed &&
            (!had || std::find(pf->second.kids.begin(), pf->second.kids.end(), handle) == pf->second.kids.end())) {
            pf->second.kids.push_back(handle);
            // New in it: added to its name index as it is (not made again).
            index_add(d, parent, handle, name);
            if (is_dir)
                unwalk_up(d, parent);
        }
        folder = path_of_key(d, parent);
    }
    tell_folder(folder);
}

void note_removed(Dev& d, uint32_t handle)
{
    std::wstring folder;
    {
        std::lock_guard<std::mutex> g(d.cm);
        auto it = d.nodes.find(handle);
        if (it == d.nodes.end())
            return;
        const uint64_t     parent = it->second.parent;
        const std::wstring name   = it->second.name;
        forget_under(d, handle);
        d.nodes.erase(handle);
        auto p = d.nodes.find(parent);
        if (p != d.nodes.end())
            p->second.kids.erase(std::remove(p->second.kids.begin(), p->second.kids.end(), handle), p->second.kids.end());
        unindex(d, parent, handle, name);   // (the folder's index kept: the next delete there looks its item up)
        folder = path_of_key(d, parent);
    }
    tell_folder(folder);
}

uint32_t parent_param(uint64_t key) { return is_root_key(key) ? kAll : (uint32_t)key; }

// A new object in folder `parent` (on the device's thread): SendObjectInfo,
// then SendObject of `size` bytes from `source` (none for a folder).
Resp send_object(Dev& d, uint32_t storage, uint64_t parent, const std::wstring& name, bool folder, uint64_t size,
                 int64_t mtime, uint32_t& made, const std::function<bool(uint8_t*, uint32_t)>& source)
{
    made = 0;
    Out o;
    o.u32(storage);
    o.u16(folder ? kFormatFolder : kFormatUndefined);
    o.u16(0);                                              // protection
    o.u32(size >= 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)size);
    o.u16(0);                                              // thumb format
    for (int i = 0; i < 6; ++i)
        o.u32(0);                                          // thumb size, w, h; image w, h, depth
    o.u32(parent_param(parent) == kAll ? 0 : parent_param(parent));
    o.u16(folder ? 0x0001 : 0);                            // association: a generic folder
    o.u32(0);
    o.u32(0);                                              // sequence
    o.str(name);
    o.str(std::wstring());                                 // created
    o.str(format_date(mtime));                             // modified
    o.str(std::wstring());                                 // keywords
    Resp r = cmd_write_bytes(d, OpSendObjectInfo, { storage, parent_param(parent) }, o.b);
    if (!r.ok())
        return r;
    made = r.params.size() >= 3 ? r.params[2] : 0;
    if (folder)
        return r;
    // The bytes (none: an empty file -- still a SendObject, or the device forgets the item).
    Resp s = cmd_write(d, OpSendObject, {}, size, source, 4u << 20);
    if (!s.ok() && made) {
        cmd(d, OpDeleteObject, { made, 0 });
        made = 0;
    }
    return s;
}

// The kept child of `parent` named `name`, 0 for none (takes the cache lock).
uint32_t child_named(Dev& d, uint64_t parent, const std::wstring& name)
{
    std::lock_guard<std::mutex> g(d.cm);
    return kid_named(d, parent, name);
}

bool keep_going(Control& c) { return !c.keep_going || c.keep_going(); }

// Folder `key` listed into the cache unless it is (on the device's thread).
void ensure_listed(Dev& d, uint64_t key)
{
    bool listed;
    {
        std::lock_guard<std::mutex> g(d.cm);
        auto it = d.nodes.find(key);
        listed  = it != d.nodes.end() && it->second.listed;
    }
    if (!listed) {
        std::wstring e;
        uint32_t     code = 0;
        list_into_cache(d, key, e, code);
    }
}

// An item's name changed on the device (on its thread); the cache and the
// windows on its folder follow.
bool set_name(Dev& d, uint32_t h, const std::wstring& name)
{
    Out o;
    o.str(name);
    if (!cmd_write_bytes(d, OpSetObjectPropValue, { h, PropFileName }, o.b).ok())
        return false;
    std::wstring folder;
    {
        std::lock_guard<std::mutex> g(d.cm);
        auto it = d.nodes.find(h);
        if (it != d.nodes.end()) {
            const std::wstring was = std::move(it->second.name);
            it->second.name        = name;
            index_rename(d, it->second.parent, h, was, name);
            folder = path_of_key(d, it->second.parent);
        }
    }
    if (!folder.empty())
        tell_folder(folder);
    return true;
}

// ---- items set aside, remembered until settled ---------------------------------------
//
// An item being replaced is renamed "~name.filo-old" until the new one is
// whole (put_aside / settle). A copy broken off -- the device unplugged, its
// session dropped, Filo killed -- never put it back: the item looked gone,
// under a name only Filo knew, and nothing said so. Each is remembered (and
// kept in a file, keep_asides()) from before its rename until it is settled;
// one left over is put back, or deleted when the new one was whole, the next
// time its folder is listed (recover_asides()).

struct AsideRec
{
    std::wstring folder;      // the folder's device path ("::mtp\<device>\<storage>\DCIM")
    std::wstring name;        // the item's own name
    std::wstring aside;       // its name while set aside
    int64_t      size = -1;   // the new item's whole size (-1: not known)
    bool         done = false;  // the new one is whole: the old one is only to be deleted
    unsigned long pid = 0;    // the Filo that set it aside
    // What tells the new item cut short from another of that name put there
    // after the break (the phone's own app, Explorer) -- only ours is deleted:
    int64_t      mtime = 0;   // the source's modified time given to the new one (FILETIME; 0 not known)
    uint32_t     made  = 0;   // the new one's handle, once the device gave it (chunked sends)
};

std::mutex                                                      g_aside_m;
std::wstring                                                    g_aside_file;   // keep_asides(); "" kept in memory only
std::function<bool(unsigned long)>                              g_aside_alive;
std::function<void(const std::wstring&, const std::wstring&)>   g_aside_said;
std::vector<AsideRec>                                           g_asides;        // under g_aside_m
std::unordered_set<std::wstring>                                g_aside_live;    // this Filo's, in use now (aside_key)
std::unordered_set<std::wstring>                                g_aside_dropped; // another Filo's, settled here
std::atomic<bool>                                               g_aside_any{ false };
// The file holds records this Filo has since forgotten (a copy that ended
// clean): written with the next change, or at shutdown -- not at the end of
// every replaced file (a record left over names nothing: dropped at the next
// listing of its folder).
bool                                                            g_aside_dirty = false;
// The file's last-write time as this Filo last read or wrote it (0: no file):
// another Filo's records are read again only when it moved. They were read and
// parsed at every folder listing of every device while any record was known --
// this Filo's own too, for each file a copy was replacing.
int64_t                                                         g_aside_seen = 0;
bool                                                            g_aside_seen_ok = false;

int64_t aside_file_time()
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    // (Each look at the file in the long form: the settings folder of a
    // portable Filo can be past MAX_PATH.)
    if (g_aside_file.empty() || !::GetFileAttributesExW(long_path(g_aside_file).c_str(), GetFileExInfoStandard, &a))
        return 0;
    return ((int64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
}

std::wstring aside_key(const AsideRec& r)
{
    return folded(r.folder) + L"|" + folded(r.aside) + L"|" + std::to_wstring(r.pid);
}

// One line an item: pid, done, size, mtime, made, folder, name, aside name --
// tab-separated, UTF-8. (A line of 6 -- no mtime, no made -- from before them.)
std::vector<AsideRec> read_aside_file()
{
    std::vector<AsideRec> out;
    if (g_aside_file.empty())
        return out;
    const HANDLE h = ::CreateFileW(long_path(g_aside_file).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return out;
    std::string   text;
    LARGE_INTEGER size{};
    if (::GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 20)) {
        text.resize((size_t)size.QuadPart);
        DWORD got = 0;
        if (!::ReadFile(h, &text[0], (DWORD)text.size(), &got, nullptr))
            got = 0;
        text.resize(got);
    }
    ::CloseHandle(h);
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(at, end - at);
        at               = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        std::vector<std::string> f;
        for (size_t s = 0;;) {
            const size_t t = line.find('\t', s);
            f.push_back(line.substr(s, t == std::string::npos ? std::string::npos : t - s));
            if (t == std::string::npos)
                break;
            s = t + 1;
        }
        if (f.size() != 6 && f.size() != 8)
            continue;
        const size_t k = f.size() == 8 ? 2 : 0;   // (where folder, name and aside start past 3)
        AsideRec r;
        r.pid    = strtoul(f[0].c_str(), nullptr, 10);
        r.done   = f[1] == "1";
        r.size   = _strtoi64(f[2].c_str(), nullptr, 10);
        if (k) {
            r.mtime = _strtoi64(f[3].c_str(), nullptr, 10);
            r.made  = strtoul(f[4].c_str(), nullptr, 10);
        }
        r.folder = widen(f[3 + k]);
        r.name   = widen(f[4 + k]);
        r.aside  = widen(f[5 + k]);
        if (!r.folder.empty() && !r.name.empty() && !r.aside.empty())
            out.push_back(std::move(r));
    }
    return out;
}

// Another Filo's records (--instance) taken as the file has them now (under
// g_aside_m): its own copies' records are its to add and drop. (They were
// merged into this one's and written back from memory at every save -- one
// that Filo had settled came back into the file.) Those settled here stay out.
void take_others()
{
    if (g_aside_file.empty())
        return;
    const int64_t at = aside_file_time();
    if (g_aside_seen_ok && at == g_aside_seen) {
        g_aside_any = !g_asides.empty();
        return;   // (as last read or written: what is held of the others' is what it has)
    }
    g_aside_seen    = at;
    g_aside_seen_ok = true;
    const unsigned long own = ::GetCurrentProcessId();
    g_asides.erase(std::remove_if(g_asides.begin(), g_asides.end(), [own](const AsideRec& r) { return r.pid != own; }),
                   g_asides.end());
    for (AsideRec& r : read_aside_file())
        if (r.pid != own && !g_aside_dropped.count(aside_key(r)))
            g_asides.push_back(std::move(r));
    g_aside_any = !g_asides.empty();
}

// The file written again (under g_aside_m): this Filo's records from memory,
// another's as the file has them.
void write_asides()
{
    g_aside_dirty = false;
    if (g_aside_file.empty())
        return;
    take_others();
    if (g_asides.empty()) {
        ::DeleteFileW(long_path(g_aside_file).c_str());
        g_aside_seen = aside_file_time();
        return;
    }
    // (A name with a tab or a line break in it -- MTP allows them -- is kept in memory only.)
    auto plain = [](const std::wstring& s) { return s.find_first_of(L"\t\r\n") == std::wstring::npos; };
    std::string text;
    for (const AsideRec& r : g_asides)
        if (plain(r.folder) && plain(r.name) && plain(r.aside))
            text += std::to_string(r.pid) + '\t' + (r.done ? "1" : "0") + '\t' + std::to_string(r.size) + '\t' +
                    std::to_string(r.mtime) + '\t' + std::to_string(r.made) + '\t' + narrow(r.folder) + '\t' +
                    narrow(r.name) + '\t' + narrow(r.aside) + '\n';
    // Not flushed to the disk: what it guards against is Filo killed or the
    // device pulled, not a power cut -- and it is written on the device's
    // thread, once for every file a copy replaces.
    save_file(g_aside_file, text, nullptr, false);
    g_aside_seen = aside_file_time();   // (this write is no news from another Filo)
}

// Remembered (before the rename: a Filo killed between the two leaves an entry
// for nothing, dropped when its folder is next listed).
void aside_begin(const AsideRec& r)
{
    std::lock_guard<std::mutex> g(g_aside_m);
    g_asides.push_back(r);
    g_aside_live.insert(aside_key(r));
    g_aside_any = true;
    write_asides();
}

// The new item's handle known (a chunked send): kept with its record, so a
// copy cut short is told by it.
void aside_made(const AsideRec& r, uint32_t made)
{
    std::lock_guard<std::mutex> g(g_aside_m);
    const std::wstring key = aside_key(r);
    for (AsideRec& x : g_asides)
        if (aside_key(x) == key) {
            x.made = made;
            write_asides();
            return;
        }
}

// Its copy is over. `clean`: nothing left set aside (forgotten -- the file
// written later: g_aside_dirty); else it stays remembered, no longer in use --
// the next listing of its folder settles it.
void aside_end(const AsideRec& r, bool clean, bool done)
{
    std::lock_guard<std::mutex> g(g_aside_m);
    const std::wstring key = aside_key(r);
    g_aside_live.erase(key);
    for (auto it = g_asides.begin(); it != g_asides.end(); ++it)
        if (aside_key(*it) == key) {
            if (clean)
                g_asides.erase(it);
            else
                it->done = it->done || done;
            break;
        }
    if (clean) {
        g_aside_dirty = true;
        g_aside_any   = !g_asides.empty();
    } else
        write_asides();
}

// Records forgotten since the last write, written now (Filo ending).
void flush_asides()
{
    std::lock_guard<std::mutex> g(g_aside_m);
    if (g_aside_dirty)
        write_asides();
}

// What a broken copy left set aside in folder `key`, settled now that the
// folder was listed (on the device's thread; d.cm not held): put back under
// its name -- the new one cut short deleted first -- or deleted when the new
// one was whole. Another running Filo's are left to it.
void recover_asides(Dev& d, uint64_t key)
{
    if (!g_aside_any.load())
        return;
    const unsigned long own = ::GetCurrentProcessId();
    // Only those that may be settled here: not in use by a copy of this
    // Filo's, nor another running Filo's. (With none -- the usual case while a
    // copy replaces files -- the folder's path is not even made.)
    std::vector<AsideRec> may;
    {
        std::lock_guard<std::mutex> g(g_aside_m);
        take_others();   // (another Filo's, as it has them now -- one that ended may have left some; read when the file moved)
        for (const AsideRec& r : g_asides)
            if (!g_aside_live.count(aside_key(r)) && (r.pid == own || !g_aside_alive || !g_aside_alive(r.pid)))
                may.push_back(r);
    }
    if (may.empty())
        return;
    std::wstring folder;
    {
        std::lock_guard<std::mutex> g(d.cm);
        folder = path_of_key(d, key);
    }
    if (folder.empty())
        return;
    std::vector<AsideRec> todo;
    for (AsideRec& r : may)
        if (same_name(r.folder, folder))
            todo.push_back(std::move(r));
    if (todo.empty())
        return;
    std::vector<AsideRec> settled;
    std::vector<std::wstring> said;
    for (const AsideRec& r : todo) {
        uint32_t old = 0, now = 0;
        uint64_t now_size  = 0;
        int64_t  now_mtime = 0;
        {
            std::lock_guard<std::mutex> g(d.cm);
            old = kid_named(d, key, r.aside);
            now = kid_named(d, key, r.name);
            if (now) {
                const auto n = d.nodes.find(now);
                now_size     = n != d.nodes.end() ? n->second.size : 0;
                now_mtime    = n != d.nodes.end() ? n->second.mtime : 0;
            }
        }
        if (!old) {
            settled.push_back(r);   // not there any more (deleted, renamed, or never renamed): nothing to do
            continue;
        }
        if (r.done) {
            if (cmd(d, OpDeleteObject, { old, 0 }).ok()) {
                note_removed(d, old);
                settled.push_back(r);
            }
            continue;
        }
        // The new one cut short (not its whole size): it goes, and the old one
        // comes back. Only when it is that copy's -- its handle, or the source's
        // modified time it was given (the device keeps seconds: 2 s either way).
        // Another item of that name put there since the break (the phone's own
        // app, Explorer) was taken for it by its size alone, and deleted.
        const int64_t kTwoSeconds = 20000000;   // (FILETIME units)
        const bool    ours = now && ((r.made && now == r.made) ||
                                  (r.mtime > 0 && now_mtime > 0 && std::llabs(now_mtime - r.mtime) <= kTwoSeconds));
        if (ours && r.size >= 0 && now_size != (uint64_t)r.size && cmd(d, OpDeleteObject, { now, 0 }).ok()) {
            note_removed(d, now);
            now = 0;
        }
        if (!now) {
            settled.push_back(r);
            if (set_name(d, old, r.name))
                said.push_back(L"\"" + r.name + L"\" was put back: a copy over it had broken off");
            else
                // Refused (it was retried at every listing of the folder, unsaid): said once, and left so.
                said.push_back(L"\"" + r.aside + L"\" is the old \"" + r.name +
                               L"\", set aside by a copy over it that broke off -- the device would not give it its name back");
            continue;
        }
        // Something of its name there that may be whole: both kept, and said once.
        settled.push_back(r);
        said.push_back(L"\"" + r.aside + L"\" is the old \"" + r.name + L"\", set aside by a copy over it that broke off");
    }
    {
        std::lock_guard<std::mutex> g(g_aside_m);
        for (const AsideRec& r : settled) {
            const std::wstring k = aside_key(r);
            if (r.pid != own)
                g_aside_dropped.insert(k);
            g_asides.erase(std::remove_if(g_asides.begin(), g_asides.end(),
                                          [&](const AsideRec& x) { return aside_key(x) == k; }),
                           g_asides.end());
        }
        if (!settled.empty())
            write_asides();
    }
    if (g_aside_said)
        for (const std::wstring& s : said)
            g_aside_said(folder, s);
}

// An item about to be replaced: renamed out of the way first, deleted only
// once the new one is whole -- a copy cancelled, failed or cut off by the
// phone half-way leaves the old one as it was (it was deleted first).
struct Aside
{
    uint32_t     old = 0;    // the item put aside; 0: none was there (or it is gone)
    std::wstring name;       // its own name, given back when the new one failed
    AsideRec     rec;        // ...as remembered meanwhile
};

std::wstring aside_name(const std::wstring& name, uint32_t h)
{
    std::wstring s = L"~" + name + L".filo-old";
    if (s.size() > 250)
        s = L"~filo-old-" + hex8(h);
    return s;
}

// On the device's thread. `except`: the source itself (never put aside).
// `size`: the new item's whole size, -1 not known (recover_asides() tells a
// new one cut short by it); `mtime`: the source's modified time the new one is
// given (0 not known: tells it from another item of that name). False: one is
// there and could be neither renamed nor deleted.
bool put_aside(Dev& d, uint64_t parent, const std::wstring& name, uint32_t except, int64_t size, int64_t mtime, Aside& a,
               std::wstring& error)
{
    a      = Aside();
    a.name = name;
    ensure_listed(d, parent);
    const uint32_t old = child_named(d, parent, name);
    if (!old || old == except)
        return true;
    AsideRec rec;
    {
        std::lock_guard<std::mutex> g(d.cm);
        rec.folder = path_of_key(d, parent);
    }
    rec.name  = name;
    rec.aside = aside_name(name, old);
    // One of that name left by an earlier broken copy (still to be put back): another name.
    if (child_named(d, parent, rec.aside))
        rec.aside = L"~filo-old-" + hex8(old);
    rec.size        = size;
    rec.mtime       = mtime;
    rec.pid         = ::GetCurrentProcessId();
    const bool kept = !rec.folder.empty();
    if (kept)
        aside_begin(rec);
    if (set_name(d, old, rec.aside)) {
        a.old = old;
        a.rec = rec;
        return true;
    }
    if (kept)
        aside_end(rec, true, false);   // (not renamed: nothing to remember)
    // A device that cannot rename: deleted first, as the only way left.
    if (cmd(d, OpDeleteObject, { old, 0 }).ok()) {
        note_removed(d, old);
        return true;
    }
    error = L"The item there could not be replaced";
    return false;
}

// After the new one: `done` -> the old one deleted; not -> given its name back.
// False when it could not be given back (it stays set aside, remembered).
bool settle(Dev& d, const Aside& a, bool done)
{
    if (!a.old)
        return true;
    bool clean;
    if (!done)
        clean = set_name(d, a.old, a.name);
    else {
        clean = cmd(d, OpDeleteObject, { a.old, 0 }).ok();
        if (clean)
            note_removed(d, a.old);
    }
    if (!a.rec.folder.empty())
        aside_end(a.rec, clean, done);
    // (Done, the old one not deleted: one item more there, deleted at its folder's next listing.)
    return clean || done;
}

// settle() from a job's thread: also when the device is gone (the old item
// stays set aside, remembered). False: it was not given back.
bool settle_on(Dev& d, const Aside& a, bool done)
{
    if (!a.old)
        return true;
    bool       back = false;
    const bool ran  = run_on(d, Interactive, [&] { back = settle(d, a, done); });
    if (!ran && !a.rec.folder.empty())
        aside_end(a.rec, false, done);
    return ran && back;
}

// What a failed copy adds to its error when the item it replaced stays set aside.
std::wstring kept_note(const Aside& a)
{
    return L" -- the old \"" + a.name + L"\" is kept on the device as \"" + a.rec.aside +
           L"\", and is put back when its folder is next opened";
}

// Whether put_bytes() sends a file of `size` in chunks (each its own
// transaction) rather than in one SendObject that holds the device's thread.
bool writes_in_chunks(const Dev& d, uint64_t size) { return d.info.partial_write && size > (8ull << 20); }

// Bytes into a device folder as a new file `name`, from `fill` (offset, to,
// n -> false on an error) -- in chunks when the device can (cancel between
// two), else in one SendObject. `made` the new handle. On the job's thread.
// `on_made`: told the new handle as soon as the device gives it, before the
// chunks (chunked only: a one-transaction send leaves no partial object).
bool put_bytes(Dev& d, uint32_t storage, uint64_t parent, const std::wstring& name, uint64_t size, int64_t mtime, Control& c,
               const std::function<bool(uint64_t, uint8_t*, uint32_t)>& fill, uint32_t& made, std::wstring& error,
               const std::function<void(uint32_t)>& on_made = nullptr)
{
    made = 0;
    TransferMark mark(d);
    // (One already there of that name was put aside by the caller: put_aside().)

    const bool chunked = writes_in_chunks(d, size);
    bool       ok      = false;
    if (!chunked) {
        // Small (or no chunked writes): one transaction. The source is read as it goes.
        uint64_t at = 0;
        Resp     r;
        bool     filled = true;
        run_on(d, Transfer, [&] {
            r = send_object(d, storage, parent, name, false, size, mtime, made, [&](uint8_t* to, uint32_t n) {
                if (!fill(at, to, n)) {
                    filled = false;
                    return false;
                }
                at += n;
                if (c.progress)
                    c.progress(n);
                return keep_going(c);
            });
        });
        ok = r.ok() && filled && made;
        if (!ok)
            error = !filled ? L"The file could not be read" : !keep_going(c) ? L"Cancelled" : r.text();
    } else {
        Resp r;
        run_on(d, Transfer, [&] { r = send_object(d, storage, parent, name, false, 0, mtime, made, [](uint8_t*, uint32_t) { return true; }); });
        if (!r.ok() || !made) {
            error = r.text();
            return false;
        }
        if (on_made)
            on_made(made);   // (a cut-short one is told by its handle: recover_asides())
        Resp b;
        run_on(d, Interactive, [&] { b = cmd(d, OpBeginEdit, { made }); });
        ok                  = b.ok();
        const bool editing  = ok;   // (no EndEdit for an edit never begun)
        if (!ok)
            error = b.text();
        // Double-buffered: the next chunk is read from the PC while this one goes.
        std::vector<uint8_t> bufs[2];
        uint64_t             at = 0;
        int                  cur = 0;
        uint32_t             n   = (uint32_t)std::min<uint64_t>(size, d.chunk.load());
        bufs[0].resize(std::max<uint32_t>(n, 1));
        if (ok && !fill(0, bufs[0].data(), n)) {
            ok    = false;
            error = L"The file could not be read";
        }
        Lane sender;   // one helper for every chunk of the file
        while (ok && at < size) {
            if (!keep_going(c)) {
                ok    = false;
                error = L"Cancelled";
                break;
            }
            const uint32_t this_n = n;
            // Send this one on the device's thread; meanwhile read the next.
            // The chunk size follows how long the send took on the wire
            // alone: timed around the read of the next one too, a slow disk
            // on the PC side made the chunks small for a fast phone.
            Resp   s;
            double send_ms = 0;
            sender.start([&] {
                run_on(d, Transfer, [&] {
                    const auto t0  = Clock::now();
                    size_t     pos = 0;
                    s = cmd_write(d, OpSendPartial, { made, (uint32_t)at, (uint32_t)(at >> 32), this_n }, this_n,
                                  [&](uint8_t* to, uint32_t k) {
                                      memcpy(to, bufs[cur].data() + pos, k);
                                      pos += k;
                                      return true;
                                  }, this_n);
                    send_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                });
            });
            const uint64_t next_at = at + this_n;
            uint32_t       next_n  = (uint32_t)std::min<uint64_t>(size - next_at, d.chunk.load());
            bool           read_ok = true;
            if (next_n) {
                bufs[cur ^ 1].resize(next_n);
                read_ok = fill(next_at, bufs[cur ^ 1].data(), next_n);
            }
            sender.wait();
            if (!s.ok()) {
                ok    = false;
                error = s.text();
                break;
            }
            adapt(d, this_n, send_ms);
            if (c.progress)
                c.progress(this_n);
            at  = next_at;
            cur ^= 1;
            n   = next_n;
            if (!read_ok) {
                ok    = false;
                error = L"The file could not be read";
            }
        }
        if (editing)
            run_on(d, Interactive, [&] {
                Resp e = cmd(d, OpEndEdit, { made });
                if (ok && !e.ok()) {
                    ok    = false;
                    error = e.text();
                }
            });
    }
    if (!ok) {
        if (made)
            run_on(d, Interactive, [&] { cmd(d, OpDeleteObject, { made, 0 }); });
        made = 0;
        return false;
    }
    run_on(d, Interactive, [&] { note_made(d, parent, made); });
    return true;
}

// Bytes of a device file, in chunks, to `sink` (offset, data, n -> false on an
// error). The next chunk is asked while the sink writes the last.
bool get_bytes(Dev& d, uint32_t handle, uint64_t size, Control& c,
               const std::function<bool(uint64_t, const uint8_t*, uint32_t)>& sink, std::wstring& error)
{
    TransferMark mark(d);
    if (!reads_in_chunks(d, size)) {
        // The whole object in one transaction: progress as it comes, stopped only between files.
        uint64_t at = 0;
        bool     sunk = true;
        Resp     r;
        run_on(d, Transfer, [&] {
            r = cmd_read(d, OpGetObject, { handle }, [&](const uint8_t* p, uint32_t n) {
                if (!sink(at, p, n)) {
                    sunk = false;
                    return false;
                }
                at += n;
                if (c.progress)
                    c.progress(n);
                return true;
            });
        });
        if (!r.ok() || !sunk) {
            error = !sunk ? L"The file could not be written" : r.text();
            return false;
        }
        // Not as many bytes as the file has (it changed on the device while it
        // was read): not a whole copy.
        if (at != size) {
            error = L"The file changed on the device while it was copied";
            return false;
        }
        return true;
    }
    std::vector<uint8_t> bufs[2];
    uint64_t             at  = 0;
    int                  cur = 0;
    Lane                 writer;   // one helper for every chunk of the file
    bool                 write_ok = true;
    bool                 ok       = true;
    while (at < size || size == 0) {
        if (size == 0)
            break;
        if (!keep_going(c)) {
            ok    = false;
            error = L"Cancelled";
            break;
        }
        const uint32_t n = (uint32_t)std::min<uint64_t>(size - at, d.chunk.load());
        bufs[cur].resize(n);
        uint32_t   got = 0;
        Resp       r;
        const auto t0 = Clock::now();
        const bool ran = run_on(d, Transfer, [&] { r = read_chunk(d, handle, at, n, bufs[cur].data(), got); });
        if (!ran || !r.ok()) {
            ok    = false;
            error = ran ? r.text() : L"The device is not connected";
            break;
        }
        adapt(d, got, std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
        writer.wait();
        if (!write_ok) {
            ok    = false;
            error = L"The file could not be written";
            break;
        }
        if (got == 0) {
            ok    = false;
            error = L"The device sent less than the file's size";
            break;
        }
        const uint64_t this_at = at;
        const int      this_b  = cur;
        writer.start([&, this_at, this_b, got] { write_ok = sink(this_at, bufs[this_b].data(), got); });
        if (c.progress)
            c.progress(got);
        at += got;
        cur ^= 1;
    }
    writer.wait();
    if (ok && !write_ok) {
        ok    = false;
        error = L"The file could not be written";
    }
    return ok;
}

} // namespace

// ---- paths ------------------------------------------------------------------------------

bool is_mtp(const std::wstring& path)
{
    return path.size() >= 5 && ::CompareStringOrdinal(path.data(), 5, kRoot, 5, TRUE) == CSTR_EQUAL &&
           (path.size() == 5 || path[5] == L'\\');
}

bool split(const std::wstring& path, Where& out) { return split_path(path, out); }

std::wstring path_of(const std::wstring& device, uint32_t storage, const std::vector<std::wstring>& parts)
{
    std::wstring p = kRoot;
    if (device.empty())
        return p;
    p += L'\\';
    p += device;
    if (!storage)
        return p;
    p += L'\\';
    p += hex8(storage);
    for (const std::wstring& s : parts) {
        p += L'\\';
        p += s;
    }
    return p;
}

std::wstring open_path(const std::wstring& key)
{
    Device d;
    if (!device(key, d))
        return path_of(key);
    return d.storages.size() == 1 ? path_of(key, d.storages[0].id) : path_of(key);
}

namespace {

const Storage* storage_in(const Device& d, uint32_t id)
{
    for (const Storage& s : d.storages)
        if (s.id == id)
            return &s;
    return nullptr;
}

} // namespace

std::vector<std::pair<std::wstring, std::wstring>> crumbs(const std::wstring& path)
{
    std::vector<std::pair<std::wstring, std::wstring>> out;
    Where w;
    if (!split_path(path, w) || w.device.empty())
        return out;
    Device d;
    const bool known = device(w.device, d);
    out.emplace_back(known ? d.name : w.device, known && d.storages.size() == 1 ? path_of(w.device, d.storages[0].id) : path_of(w.device));
    if (!w.storage)
        return out;
    if (!known || d.storages.size() != 1) {
        const Storage* s = known ? storage_in(d, w.storage) : nullptr;
        out.emplace_back(s ? s->description : hex8(w.storage), path_of(w.device, w.storage));
    }
    std::vector<std::wstring> parts;
    for (const std::wstring& p : w.parts) {
        parts.push_back(p);
        out.emplace_back(p, path_of(w.device, w.storage, parts));
    }
    return out;
}

std::wstring display(const std::wstring& path)
{
    std::wstring s;
    for (auto& c : crumbs(path)) {
        if (!s.empty())
            s += L'\\';
        s += c.first;
    }
    return s.empty() ? std::wstring(L"Devices") : s;
}

std::wstring leaf(const std::wstring& path)
{
    Where w;
    if (split_path(path, w) && !w.device.empty()) {
        Device d;
        if (!device(w.device, d))
            // Not connected (a Recent row from another day): its folder's name, else "Device".
            return w.parts.empty() ? std::wstring(L"Device") : w.parts.back();
    }
    const auto c = crumbs(path);
    return c.empty() ? std::wstring(L"Devices") : c.back().first;
}

std::wstring up(const std::wstring& path)
{
    Where w;
    if (!split_path(path, w) || w.device.empty())
        return std::wstring();
    if (!w.parts.empty()) {
        w.parts.pop_back();
        return path_of(w.device, w.storage, w.parts);
    }
    if (w.storage) {
        Device d;
        if (device(w.device, d) && d.storages.size() > 1)
            return path_of(w.device);
    }
    return std::wstring();
}

std::wstring parse_display(const std::wstring& typed)
{
    std::wstring t = typed;
    for (auto& c : t)
        if (c == L'/')
            c = L'\\';
    while (!t.empty() && t.back() == L'\\')
        t.pop_back();
    if (t.empty())
        return std::wstring();
    std::vector<Device> all = devices();
    for (const Device& d : all) {
        const size_t n = d.name.size();
        if (t.size() < n || ::CompareStringOrdinal(t.data(), (int)n, d.name.data(), (int)n, TRUE) != CSTR_EQUAL ||
            (t.size() > n && t[n] != L'\\'))
            continue;
        std::wstring rest = t.size() > n ? t.substr(n + 1) : std::wstring();
        std::vector<std::wstring> parts;
        size_t at = 0;
        while (at < rest.size()) {
            size_t next = rest.find(L'\\', at);
            if (next == std::wstring::npos)
                next = rest.size();
            if (next > at)
                parts.push_back(rest.substr(at, next - at));
            at = next + 1;
        }
        if (d.storages.size() == 1)
            return path_of(d.key, d.storages[0].id, parts);
        if (parts.empty())
            return path_of(d.key);
        for (const Storage& s : d.storages)
            if (same_name(s.description, parts[0])) {
                parts.erase(parts.begin());
                return path_of(d.key, s.id, parts);
            }
        return std::wstring();
    }
    return std::wstring();
}

bool is_shell_device(const std::wstring& shell_path)
{
    std::wstring low = shell_path;
    for (auto& c : low)
        c = (wchar_t)towlower(c);
    return low.find(L"{6ac27878-a6fa-4155-ba85-f98f491d4f33}") != std::wstring::npos;
}

std::wstring from_shell(const std::wstring& shell_path)
{
    std::wstring low = shell_path;
    for (auto& c : low)
        c = (wchar_t)towlower(c);
    // The device's id is the part after This PC: "\\?\usb#...#{6ac27878-a6fa-4155-ba85-f98f491d4f33}".
    const size_t mark = low.find(L"{6ac27878-a6fa-4155-ba85-f98f491d4f33}");
    if (mark == std::wstring::npos)
        return std::wstring();
    const size_t start = low.rfind(L"\\\\?\\", mark);
    if (start == std::wstring::npos)
        return std::wstring();
    const std::wstring id = shell_path.substr(start, mark + 38 - start);
    // (Found and copied under one hold of the lock.)
    Device d;
    bool   hit = false;
    {
        std::lock_guard<std::mutex> g(g_lock);
        for (auto& dev : g_devs)
            if (!dev->gone && same_name(dev->pnp, id)) {
                d   = dev->info;
                hit = true;
                break;
            }
    }
    if (!hit || !d.ready || d.key.empty())
        return std::wstring();   // still opening: asked again once it is (is_shell_device())
    // "\SID-{10001,...}": the storage.
    const size_t sid = low.find(L"sid-{", mark);
    if (sid != std::wstring::npos) {
        const uint32_t id32 = (uint32_t)wcstoul(low.c_str() + sid + 5, nullptr, 16);
        if (storage_in(d, id32))
            return path_of(d.key, id32);
    }
    return open_path(d.key);
}

// ---- devices ---------------------------------------------------------------------------------

void keep_asides(const std::wstring& file, std::function<bool(unsigned long pid)> alive,
                 std::function<void(const std::wstring& folder, const std::wstring& text)> said)
{
    std::lock_guard<std::mutex> g(g_aside_m);
    g_aside_file  = file;
    g_aside_alive = std::move(alive);
    g_aside_said  = std::move(said);
    g_asides      = read_aside_file();
    g_aside_any   = !g_asides.empty();
    g_aside_seen    = aside_file_time();
    g_aside_seen_ok = true;
}

void start(std::function<void()> changed, std::function<void(const std::wstring& folder)> folder)
{
    g_changed = std::move(changed);
    g_folder  = std::move(folder);
    if (!g_manager.joinable())
        g_manager = std::thread(manager_loop);
}

void rescan()
{
    {
        std::lock_guard<std::mutex> g(g_mm);
        g_rescan = true;
    }
    g_mcv.notify_one();
}

void shutdown()
{
    {
        std::lock_guard<std::mutex> g(g_mm);
        g_quit = true;
    }
    g_mcv.notify_one();
    if (g_manager.joinable())
        g_manager.join();
    std::vector<std::shared_ptr<Dev>> all;
    {
        std::lock_guard<std::mutex> g(g_lock);
        all = g_devs;
    }
    for (auto& d : all) {
        d->gone = true;
        {
            std::lock_guard<std::mutex> g(d->qm);
            d->stop = true;
        }
        d->qcv.notify_all();
    }
    // Two seconds for them all (a call to an unplugged device can hang): each
    // was given two of its own, one after another -- three hung devices held
    // Filo's end six seconds.
    const auto deadline = Clock::now() + std::chrono::seconds(2);
    for (auto& d : all) {
        std::unique_lock<std::mutex> lock(d->em);
        d->ecv.wait_until(lock, deadline, [&] { return d->ended; });
    }
    // Records forgotten since the file was last written (aside_end's lazy write).
    flush_asides();
    std::lock_guard<std::mutex> g(g_lock);
    g_devs.clear();
}

std::vector<Device> devices()
{
    std::vector<Device>         out;
    std::lock_guard<std::mutex> g(g_lock);
    for (auto& d : g_devs)
        if (!d->gone && d->info.ready && !d->info.key.empty())
            out.push_back(d->info);
    return out;
}

bool device(const std::wstring& key, Device& out)
{
    std::lock_guard<std::mutex> g(g_lock);
    for (auto& d : g_devs)
        if (!d->gone && d->info.key == key && d->info.ready) {
            out = d->info;
            return true;
        }
    return false;
}

bool present(const std::wstring& key)
{
    std::lock_guard<std::mutex> g(g_lock);
    for (auto& d : g_devs)
        if (!d->gone && (d->info.key == key || d->info.key.empty()))
            return true;   // (one still opening has no key yet: it may be this one)
    return false;
}

bool device_of(const std::wstring& path, Device& out)
{
    Where w;
    return split_path(path, w) && !w.device.empty() && device(w.device, out);
}

// ---- reading ---------------------------------------------------------------------------------

namespace {

void storages_listing(const Device& d, Listing& out)
{
    out.dir = path_of(d.key);
    out.entries.clear();
    out.names.clear();
    out.paths.clear();
    out.kinds.clear();
    out.origins.clear();
    out.dirs = out.files = 0;
    out.bytes = 0;
    out.error = 0;
    for (const Storage& s : d.storages) {
        Entry e{};
        e.name  = (uint32_t)out.names.size();
        e.len   = (uint16_t)std::min<size_t>(s.description.size(), 0xFFFE);
        e.ext   = e.len;
        e.attrs = FILE_ATTRIBUTE_DIRECTORY | (s.read_only ? FILE_ATTRIBUTE_READONLY : 0);
        e.size  = 0;
        out.names.insert(out.names.end(), s.description.begin(), s.description.begin() + e.len);
        out.entries.push_back(e);
        out.paths.push_back(path_of(d.key, s.id));
        out.kinds.push_back(L"Storage");
        ++out.dirs;
    }
}

void devices_listing(Listing& out)
{
    out = Listing();
    out.dir = kRoot;
    for (const Device& d : devices()) {
        Entry e{};
        e.name  = (uint32_t)out.names.size();
        e.len   = (uint16_t)std::min<size_t>(d.name.size(), 0xFFFE);
        e.ext   = e.len;
        e.attrs = FILE_ATTRIBUTE_DIRECTORY;
        out.names.insert(out.names.end(), d.name.begin(), d.name.begin() + e.len);
        out.entries.push_back(e);
        out.paths.push_back(open_path(d.key));
        out.kinds.push_back(d.kind == Kind::Phone ? L"Phone" : d.kind == Kind::Camera ? L"Camera" : d.kind == Kind::Player ? L"Media player" : L"Device");
        ++out.dirs;
    }
}

} // namespace

bool list(const std::wstring& path, Listing& out, const std::atomic<bool>& cancel, bool fresh)
{
    Where w;
    if (!split_path(path, w)) {
        out       = Listing();
        out.error = ERROR_PATH_NOT_FOUND;
        return false;
    }
    if (w.device.empty()) {
        devices_listing(out);
        return true;
    }
    auto d = find_dev(w.device);
    Device info;
    if (!d || !device(w.device, info)) {
        out       = Listing();
        out.dir   = path;
        out.error = ERROR_DEVICE_NOT_CONNECTED;
        return false;
    }
    if (!w.storage) {
        storages_listing(info, out);
        if (info.storages.empty()) {
            out.error = ERROR_NOT_READY;
            return false;
        }
        return true;
    }
    if (!storage_in(info, w.storage)) {
        out       = Listing();
        out.dir   = path;
        out.error = info.storages.empty() ? ERROR_NOT_READY : ERROR_PATH_NOT_FOUND;
        return false;
    }
    std::wstring error;
    uint32_t     code = 0;
    bool         found = false;
    const bool   ran = run_on(*d, Interactive, [&] {
        const uint64_t key = resolve(*d, w, error, code);
        if (!key)
            return;
        bool listed;
        {
            std::lock_guard<std::mutex> g(d->cm);
            auto it = d->nodes.find(key);
            listed  = it != d->nodes.end() && it->second.listed;
            if (it != d->nodes.end() && !it->second.dir && !is_root_key(key)) {
                code  = 0;
                error = L"Not a folder";
                return;
            }
        }
        if ((fresh || !listed) && !list_into_cache(*d, key, error, code))
            return;
        std::lock_guard<std::mutex> g(d->cm);
        entries_of(*d, key, path, out);
        found = true;
    }, &cancel);
    if (!ran) {
        out       = Listing();
        out.dir   = path;
        out.error = cancel ? 0 : ERROR_DEVICE_NOT_CONNECTED;
        return false;
    }
    if (!found) {
        out       = Listing();
        out.dir   = path;
        out.error = code == RespStoreNotAvail ? ERROR_NOT_READY
                  : code == RespInvalidHandle || code == RespInvalidParent || error == L"Not found on the device"
                      ? ERROR_PATH_NOT_FOUND
                  : error == L"Not a folder"                               ? ERROR_DIRECTORY
                  : code == RespAccessDenied || code == RespObjectProtected ? ERROR_ACCESS_DENIED
                                                                            : ERROR_GEN_FAILURE;
        return false;
    }
    return true;
}

bool cached(const std::wstring& path, Listing& out)
{
    Where w;
    if (!split_path(path, w))
        return false;
    if (w.device.empty()) {
        devices_listing(out);
        return true;
    }
    auto   d = find_dev(w.device);
    Device info;
    if (!d || !device(w.device, info))
        return false;
    if (!w.storage) {
        storages_listing(info, out);
        return !info.storages.empty();
    }
    std::lock_guard<std::mutex> g(d->cm);
    uint64_t key = root_key(w.storage);
    for (const std::wstring& part : w.parts) {
        auto it = d->nodes.find(key);
        if (it == d->nodes.end() || !it->second.listed)
            return false;
        const uint64_t found = kid_named(*d, key, part);
        if (!found)
            return false;
        key = found;
    }
    auto it = d->nodes.find(key);
    if (it == d->nodes.end() || !it->second.listed)
        return false;
    entries_of(*d, key, path, out);
    return true;
}

bool stat(const std::wstring& path, Info& out, const std::atomic<bool>* cancel)
{
    out = Info();
    Where w;
    if (!split_path(path, w) || w.device.empty())
        return false;
    if (!w.storage || w.parts.empty()) {
        Device d;
        if (!device(w.device, d) || (w.storage && !storage_in(d, w.storage)))
            return false;
        out.dir  = true;
        out.name = leaf(path);
        return true;
    }
    Ref          r;
    std::wstring error;
    if (!find_ref(path, r, error, cancel))
        return false;
    out.dir   = r.node.dir;
    out.size  = r.node.size;
    out.mtime = r.node.mtime;
    out.name  = r.node.name;
    return true;
}

namespace {

// A whole storage in one transaction (GetObjectPropList of every object, as
// Android has it): every folder of it listed and walked at once. The answer
// holds every storage's objects: each of the device's storages it has items
// of is kept the same way (a walk of the SD card after one of the phone's
// own storage asked the device for everything again). False when the device
// does not, and then it is not asked again.
bool fetch_all(Dev& d, uint32_t storage)
{
    if (d.all_refused || !d.proplist || !d.proplist_all || !d.ops.count(OpGetObjectPropList))
        return false;
    std::vector<uint8_t> data;
    const auto           t0 = Clock::now();
    Resp                 r  = cmd_read_all(d, OpGetObjectPropList, { kAll, 0, kAll, 0, 0 }, data);
    if (trace_on())
        fprintf(stderr, "[mtp] all objects: code=%04X %zu bytes in %.0f ms\n", r.code, data.size(),
                std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
    if (!r.ok()) {
        d.all_refused = true;
        return false;
    }
    std::vector<std::pair<uint32_t, Props>> all;
    parse_props(data, all);
    // The storages it is the whole of: the one asked for (empty, maybe), and
    // every other storage of the device it holds items of. (One with no item
    // in it is left as it was kept: not there for the moment, or empty.)
    std::unordered_set<uint32_t> whole{ storage };
    {
        std::unordered_set<uint32_t> known;
        {
            std::lock_guard<std::mutex> g(g_lock);
            for (const Storage& s : d.info.storages)
                known.insert(s.id);
        }
        for (auto& e : all)
            if (known.count(e.second.storage))
                whole.insert(e.second.storage);
    }
    auto taken = [&](const std::pair<uint32_t, Props>& e) {
        return whole.count(e.second.storage) && e.first != 0 && e.first != kAll;
    };
    std::lock_guard<std::mutex> g(d.cm);
    d.index.clear();
    touch(d);
    // What was kept of those storages goes: the answer is the whole of them.
    for (auto it = d.nodes.begin(); it != d.nodes.end();)
        it = whole.count(it->second.storage) || (is_root_key(it->first) && whole.count((uint32_t)it->first))
                 ? d.nodes.erase(it)
                 : std::next(it);
    for (uint32_t s : whole) {
        Node& root   = d.nodes[root_key(s)];
        root.dir     = root.listed = root.walked = true;
        root.storage = s;
    }
    for (auto& e : all) {
        if (!taken(e))
            continue;
        Node& n = d.nodes[e.first];
        fill_node(n, e.second, parent_key_of(e.second));
        n.listed = n.walked = n.dir;
    }
    for (auto& e : all) {
        if (!taken(e))
            continue;
        const uint64_t parent = parent_key_of(e.second);
        auto           p      = d.nodes.find(parent);
        if (p != d.nodes.end() && parent != e.first)
            p->second.kids.push_back(e.first);
    }
    if (trace_on())
        fprintf(stderr, "[mtp] all objects: %zu storage(s) kept whole\n", whole.size());
    return true;
}

} // namespace

bool walk(const std::wstring& path, const std::atomic<bool>& cancel,
          const std::function<void(const std::wstring& rel, const Listing& entries)>& found)
{
    Where w;
    if (!split_path(path, w) || w.device.empty() || !w.storage)
        return false;
    auto d = find_dev(w.device);
    if (!d)
        return false;
    std::wstring error;
    uint32_t     code = 0;
    uint64_t     top  = 0;
    // A whole storage not kept yet: asked in one go when the device can.
    if (w.parts.empty()) {
        bool kept;
        {
            std::lock_guard<std::mutex> g(d->cm);
            auto it = d->nodes.find(root_key(w.storage));
            kept    = it != d->nodes.end() && it->second.walked;
        }
        if (!kept)
            run_on(*d, Walking, [&] { fetch_all(*d, w.storage); }, &cancel);
    }
    if (!run_on(*d, Interactive, [&] { top = resolve(*d, w, error, code); }, &cancel) || !top)
        return false;
    // Breadth first: each folder listed (unless kept), then handed over.
    std::deque<std::pair<uint64_t, std::wstring>> todo;   // key, relative path
    todo.emplace_back(top, std::wstring());
    bool ok = true;
    std::vector<uint64_t> done;
    while (!todo.empty()) {
        if (cancel) {
            ok = false;
            break;
        }
        const uint64_t     key = todo.front().first;
        const std::wstring rel = todo.front().second;
        todo.pop_front();
        bool listed;
        {
            std::lock_guard<std::mutex> g(d->cm);
            auto it = d->nodes.find(key);
            listed  = it != d->nodes.end() && it->second.listed;
        }
        if (!listed) {
            bool got = false;
            if (!run_on(*d, Walking, [&] { got = list_into_cache(*d, key, error, code); }, &cancel)) {
                ok = false;
                break;
            }
            if (!got) {
                // Every failure was kept as a listed, empty folder: the window
                // showed it empty with no error, and a copy from the phone
                // (which lists from what is kept) made it empty and said Done.
                // Now by why it failed:
                // - gone meanwhile: out of its folder, as a delete is;
                if ((code == RespInvalidHandle || code == RespInvalidParent) && !is_root_key(key)) {
                    note_removed(*d, (uint32_t)key);   // (the cache only: takes d.cm itself)
                    continue;
                }
                // - for a moment (the storage away, the device busy past the
                //   retries, a transport error -- no answer code at all): the
                //   walk stops, nothing marked (its callers take it as not whole);
                const bool passing = code == 0 || code == RespStoreNotAvail || code == RespDeviceBusy ||
                                     code == RespIncompleteXfer || code == RespSessionNotOpen || code == RespCancelled;
                if (passing || is_root_key(key)) {
                    ok = false;
                    break;
                }
                // - refused for this folder (Android/data, a protected one):
                //   passed over -- walked, so what is above it counts as
                //   walked (its size a floor) -- but NOT listed: opened or
                //   copied, it is asked again and its real error is said.
                std::lock_guard<std::mutex> g(d->cm);
                auto it = d->nodes.find(key);
                if (it != d->nodes.end()) {
                    forget_under(*d, key);   // (what was kept under it is not known to be so any more)
                    it = d->nodes.find(key);
                    if (it != d->nodes.end()) {
                        it->second.walked = it->second.unreadable = true;
                        it->second.listed = false;
                    }
                    reindex(*d, key);
                }
                continue;
            }
        }
        Listing l;
        std::vector<std::pair<uint64_t, std::wstring>> sub;
        {
            std::lock_guard<std::mutex> g(d->cm);
            const std::wstring here = rel.empty() ? path : path + L"\\" + rel;
            entries_of(*d, key, here, l);
            auto it = d->nodes.find(key);
            if (it != d->nodes.end())
                for (uint32_t k : it->second.kids) {
                    auto n = d->nodes.find(k);
                    if (n != d->nodes.end() && n->second.dir)
                        sub.emplace_back(k, rel.empty() ? n->second.name : rel + L"\\" + n->second.name);
                }
        }
        found(rel, l);
        done.push_back(key);
        for (auto& s : sub)
            todo.push_back(std::move(s));
    }
    if (ok) {
        // Everything under each is listed: walked, deepest first.
        std::lock_guard<std::mutex> g(d->cm);
        for (auto it = done.rbegin(); it != done.rend(); ++it) {
            auto n = d->nodes.find(*it);
            if (n == d->nodes.end() || !n->second.listed)
                continue;
            bool all = true;
            for (uint32_t k : n->second.kids) {
                auto c = d->nodes.find(k);
                if (c != d->nodes.end() && c->second.dir && !c->second.walked)
                    all = false;
            }
            n->second.walked = all;
        }
    }
    return ok;
}

namespace {

bool key_of_cached(Dev& d, const Where& w, uint64_t& key)
{
    key = root_key(w.storage);
    for (const std::wstring& part : w.parts) {
        auto it = d.nodes.find(key);
        if (it == d.nodes.end() || !it->second.listed)
            return false;
        const uint64_t found = kid_named(d, key, part);
        if (!found)
            return false;
        key = found;
    }
    return true;
}

} // namespace

bool walked(const std::wstring& path)
{
    Where w;
    if (!split_path(path, w) || w.device.empty() || !w.storage)
        return false;
    auto d = find_dev(w.device);
    if (!d)
        return false;
    std::lock_guard<std::mutex> g(d->cm);
    uint64_t key;
    if (!key_of_cached(*d, w, key))
        return false;
    auto it = d->nodes.find(key);
    return it != d->nodes.end() && it->second.walked;
}

bool kept_size(const std::wstring& path, uint64_t& bytes)
{
    bytes = 0;
    Where w;
    if (!split_path(path, w) || w.device.empty() || !w.storage)
        return false;
    auto d = find_dev(w.device);
    if (!d)
        return false;
    std::lock_guard<std::mutex> g(d->cm);
    uint64_t key;
    if (!key_of_cached(*d, w, key))
        return false;
    bool partial = false;
    return subtree_bytes(*d, key, bytes, partial);
}

std::vector<uint8_t> thumbnail(const std::wstring& path, const std::atomic<bool>* cancel)
{
    std::vector<uint8_t> out;
    Ref                  r;
    std::wstring         error;
    if (!find_ref(path, r, error, cancel) || r.node.dir || is_root_key(r.key) || !r.d->ops.count(OpGetThumb))
        return out;
    run_on(*r.d, Thumbs, [&] {
        if (!cmd_read_all(*r.d, OpGetThumb, { (uint32_t)r.key }, out).ok())
            out.clear();
    }, cancel);
    return out;
}

// ---- changing ------------------------------------------------------------------------------------

namespace {

bool folder_ref(const std::wstring& dir, Ref& r, std::wstring& error)
{
    if (!find_ref(dir, r, error))
        return false;
    if (!r.node.dir && !is_root_key(r.key)) {
        error = L"Not a folder";
        return false;
    }
    return true;
}

const wchar_t* const kNameTaken = L"An item of that name is already there";

bool valid_name(const std::wstring& name, std::wstring& error)
{
    if (name.empty() || name == L"." || name == L".." || name.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) {
        error = L"That name cannot be used";
        return false;
    }
    if (name.size() > 250) {
        error = L"That name is too long";
        return false;
    }
    return true;
}

} // namespace

bool make_folder(const std::wstring& dir, const std::wstring& name, std::wstring& made, std::wstring& error)
{
    made.clear();
    if (!valid_name(name, error))
        return false;
    Ref r;
    if (!folder_ref(dir, r, error))
        return false;
    bool ok = false;
    run_on(*r.d, Interactive, [&] {
        // A device lets two items have one name: Filo never makes the second.
        ensure_listed(*r.d, r.key);
        if (child_named(*r.d, r.key, name)) {
            error = kNameTaken;
            return;
        }
        uint32_t h = 0;
        Resp     s = send_object(*r.d, r.w.storage, r.key, name, true, 0, 0, h, nullptr);
        if (!s.ok() || !h) {
            error = s.text();
            return;
        }
        note_made(*r.d, r.key, h);
        // Made now: empty, so known as listed (going into it asks nothing).
        std::lock_guard<std::mutex> g(r.d->cm);
        auto it = r.d->nodes.find(h);
        if (it != r.d->nodes.end() && it->second.dir && it->second.kids.empty())
            it->second.listed = it->second.walked = true;
        made = path_of_key(*r.d, h);
        ok   = true;
    });
    if (ok && made.empty())
        made = dir + L"\\" + name;
    return ok;
}

bool make_file(const std::wstring& dir, const std::wstring& name, std::wstring& made, std::wstring& error)
{
    made.clear();
    if (!valid_name(name, error))
        return false;
    Ref r;
    if (!folder_ref(dir, r, error))
        return false;
    bool ok = false;
    run_on(*r.d, Interactive, [&] {
        ensure_listed(*r.d, r.key);
        if (child_named(*r.d, r.key, name)) {
            error = kNameTaken;
            return;
        }
        uint32_t h = 0;
        FILETIME ft;
        ::GetSystemTimeAsFileTime(&ft);
        Resp s = send_object(*r.d, r.w.storage, r.key, name, false, 0, ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime, h,
                             [](uint8_t*, uint32_t) { return true; });
        if (!s.ok() || !h) {
            error = s.text();
            return;
        }
        note_made(*r.d, r.key, h);
        std::lock_guard<std::mutex> g(r.d->cm);
        made = path_of_key(*r.d, h);
        ok   = true;
    });
    // (As make_folder: the device made it, its path from the folder and the name.)
    if (ok && made.empty())
        made = dir + L"\\" + name;
    return ok;
}

bool rename(const std::wstring& path, const std::wstring& name, std::wstring& made, std::wstring& error)
{
    made.clear();
    if (!valid_name(name, error))
        return false;
    Ref r;
    if (!find_ref(path, r, error))
        return false;
    if (is_root_key(r.key)) {
        error = L"A storage cannot be renamed";
        return false;
    }
    bool ok = false;
    run_on(*r.d, Interactive, [&] {
        // Another item of that name there: refused (a device may keep both,
        // or an older Android replace the other one). Its own name in
        // another case is fine.
        const uint64_t parent = r.node.parent;
        ensure_listed(*r.d, parent);
        const uint32_t other = child_named(*r.d, parent, name);
        if (other && other != (uint32_t)r.key) {
            error = kNameTaken;
            return;
        }
        Out o;
        o.str(name);
        Resp s = cmd_write_bytes(*r.d, OpSetObjectPropValue, { (uint32_t)r.key, PropFileName }, o.b);
        if (!s.ok()) {
            error = s.text();
            return;
        }
        note_made(*r.d, parent, (uint32_t)r.key);
        std::lock_guard<std::mutex> g(r.d->cm);
        made = path_of_key(*r.d, r.key);
        ok   = true;
    });
    return ok;
}

bool remove(const std::wstring& path, std::wstring& error)
{
    Ref r;
    if (!find_ref(path, r, error))
        return false;
    if (is_root_key(r.key)) {
        error = L"A storage cannot be deleted";
        return false;
    }
    bool ok = false;
    run_on(*r.d, Interactive, [&] {
        Resp s = cmd(*r.d, OpDeleteObject, { (uint32_t)r.key, 0 });
        if (!s.ok()) {
            error = s.text();
            return;
        }
        note_removed(*r.d, (uint32_t)r.key);
        ok = true;
    });
    return ok;
}

bool download(const std::wstring& src, const std::wstring& dest, Control& c, std::wstring& error)
{
    Ref r;
    if (!find_ref(src, r, error))
        return false;
    if (r.node.dir || is_root_key(r.key)) {
        error = L"A folder is not a file";
        return false;
    }
    freshen(r);   // its size now, not as listed: the copy is read to its real end
    // Hidden while it comes (it is a part file beside where it goes: not a row
    // in the destination's list until it is renamed over its name).
    const HANDLE f = ::CreateFileW(long_name(dest).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OVERLAPPED, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = hr_text(HRESULT_FROM_WIN32(::GetLastError()));
        return false;
    }
    // The file's whole size first: written into, not grown at each chunk.
    if (r.node.size > 0) {
        FILE_END_OF_FILE_INFO eof{};
        eof.EndOfFile.QuadPart = (LONGLONG)r.node.size;
        ::SetFileInformationByHandle(f, FileEndOfFileInfo, &eof, sizeof eof);
    }
    Overlapped ov;
    bool       ok = get_bytes(*r.d, (uint32_t)r.key, r.node.size, c, [&](uint64_t at, const uint8_t* p, uint32_t n) {
        ov.o.Offset     = (DWORD)at;
        ov.o.OffsetHigh = (DWORD)(at >> 32);
        ::ResetEvent(ov.o.hEvent);
        DWORD wrote = 0;
        if (!::WriteFile(f, p, n, nullptr, &ov.o) && ::GetLastError() != ERROR_IO_PENDING)
            return false;
        ov.pending = true;
        return finish_io(f, ov, wrote) && wrote == n;
    }, error);
    if (ok && r.node.mtime > 0) {
        FILETIME ft{ (DWORD)r.node.mtime, (DWORD)(r.node.mtime >> 32) };
        ::SetFileTime(f, nullptr, nullptr, &ft);
    }
    ::CloseHandle(f);
    if (!ok)
        ::DeleteFileW(long_name(dest).c_str());
    return ok;
}

bool upload(const std::wstring& src, const std::wstring& dir, const std::wstring& name, Control& c, std::wstring& made,
            std::wstring& error)
{
    made.clear();
    if (!valid_name(name, error))
        return false;
    Ref r;
    if (!folder_ref(dir, r, error))
        return false;
    const HANDLE f = ::CreateFileW(long_name(src).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OVERLAPPED, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = hr_text(HRESULT_FROM_WIN32(::GetLastError()));
        return false;
    }
    LARGE_INTEGER size{};
    ::GetFileSizeEx(f, &size);
    FILETIME mt{};
    ::GetFileTime(f, nullptr, nullptr, &mt);
    // One of that name there (the job asked to replace it): out of the way
    // until the new one is whole.
    Aside a;
    bool  aside_ok = false;
    run_on(*r.d, Interactive, [&] { aside_ok = put_aside(*r.d, r.key, name, 0, (int64_t)size.QuadPart,
                                                                ((int64_t)mt.dwHighDateTime << 32) | mt.dwLowDateTime, a, error); });
    if (!aside_ok) {
        ::CloseHandle(f);
        if (error.empty())
            error = L"The device is not connected";
        return false;
    }
    Overlapped ov;
    uint32_t   h  = 0;
    const bool ok = put_bytes(*r.d, r.w.storage, r.key, name, (uint64_t)size.QuadPart,
                              ((int64_t)mt.dwHighDateTime << 32) | mt.dwLowDateTime, c,
                              [&](uint64_t at, uint8_t* to, uint32_t n) {
                                  ov.o.Offset     = (DWORD)at;
                                  ov.o.OffsetHigh = (DWORD)(at >> 32);
                                  ::ResetEvent(ov.o.hEvent);
                                  if (!::ReadFile(f, to, n, nullptr, &ov.o) && ::GetLastError() != ERROR_IO_PENDING)
                                      return false;
                                  ov.pending = true;
                                  DWORD got  = 0;
                                  return finish_io(f, ov, got) && got == n;
                              },
                              h, error,
                              [&](uint32_t made) {
                                  if (a.old && !a.rec.folder.empty())
                                      aside_made(a.rec, made);   // (a cut short one told by its handle)
                              });
    ::CloseHandle(f);
    if (!settle_on(*r.d, a, ok) && !ok)
        error += kept_note(a);
    if (ok) {
        std::lock_guard<std::mutex> g(r.d->cm);
        made = path_of_key(*r.d, h);
    }
    return ok;
}

bool same_storage(const std::wstring& a, const std::wstring& b)
{
    Where wa, wb;
    return split_path(a, wa) && split_path(b, wb) && !wa.device.empty() && wa.device == wb.device && wa.storage &&
           wa.storage == wb.storage;
}

bool moves_itself(const std::wstring& src, const std::wstring& dir)
{
    Where ws, wd;
    if (!split_path(src, ws) || !split_path(dir, wd) || ws.device.empty() || ws.device != wd.device)
        return false;
    const auto d = find_dev(ws.device);
    // (d.ops is filled once, when the device is opened, before anyone sees it.)
    return d && d->ops.count(OpMoveObject) != 0;
}

namespace {

// The same device on both ends, with a transfer that holds the device's
// thread for the whole file (one SendObject, or one GetObject): the reads
// cannot get in between (they queued behind the send, which waited for
// them: a copy that never ended), so the file is read whole first -- into
// memory, a big one into a temporary file -- then written.
bool pipe_buffered(Ref& from, Ref& to_dir, const std::wstring& name, Control& c, uint32_t& made, std::wstring& error)
{
    const uint64_t size = from.node.size;
    // Half the bytes counted while reading, the other half while writing.
    uint64_t read_seen = 0, written = 0, reported = 0;
    auto     report = [&](uint64_t want) {
        if (want <= reported)
            return;
        if (c.progress)
            c.progress(want - reported);
        reported = want;
    };
    Control rc;
    rc.keep_going = c.keep_going;
    rc.progress   = [&](uint64_t n) {
        read_seen += n;
        report(read_seen / 2);
    };
    Control wc;
    wc.keep_going = c.keep_going;
    wc.progress   = [&](uint64_t n) {
        written += n;
        report(size / 2 + (written - written / 2));
    };
    const uint64_t kInMemory = 64ull << 20;
    if (size <= kInMemory) {
        std::vector<uint8_t> all((size_t)size);
        if (!get_bytes(*from.d, (uint32_t)from.key, size, rc,
                       [&](uint64_t at, const uint8_t* p, uint32_t n) {
                           if (at + n > all.size())
                               return false;
                           memcpy(all.data() + at, p, n);
                           return true;
                       },
                       error))
            return false;
        return put_bytes(*to_dir.d, to_dir.w.storage, to_dir.key, name, size, from.node.mtime, wc,
                         [&](uint64_t at, uint8_t* to, uint32_t n) {
                             if (at + n > all.size())
                                 return false;
                             memcpy(to, all.data() + at, n);
                             return true;
                         },
                         made, error);
    }
    // (Made and opened in one step, gone when closed: open_temp_file.)
    unsigned long tmp_err = 0;
    const HANDLE  f       = (HANDLE)open_temp_file(L"fxm", &tmp_err);
    if (f == INVALID_HANDLE_VALUE) {
        error = L"The file's temporary copy could not be made: " + hr_text(HRESULT_FROM_WIN32(tmp_err));
        return false;
    }
    auto at_offset = [](uint64_t at) {
        OVERLAPPED o{};
        o.Offset     = (DWORD)at;
        o.OffsetHigh = (DWORD)(at >> 32);
        return o;
    };
    bool ok = get_bytes(*from.d, (uint32_t)from.key, size, rc,
                        [&](uint64_t at, const uint8_t* p, uint32_t n) {
                            OVERLAPPED o = at_offset(at);
                            DWORD      w = 0;
                            return ::WriteFile(f, p, n, &w, &o) && w == n;
                        },
                        error);
    if (ok)
        ok = put_bytes(*to_dir.d, to_dir.w.storage, to_dir.key, name, size, from.node.mtime, wc,
                       [&](uint64_t at, uint8_t* to, uint32_t n) {
                           OVERLAPPED o = at_offset(at);
                           DWORD      g = 0;
                           return ::ReadFile(f, to, n, &g, &o) && g == n;
                       },
                       made, error);
    ::CloseHandle(f);   // (deleted on close)
    return ok;
}

// Between devices, or on one that cannot copy by itself: through the PC, chunk by chunk.
bool pipe_file(Ref& from, Ref& to_dir, const std::wstring& name, Control& c, uint32_t& made, std::wstring& error)
{
    freshen(from);   // its size now, not as listed
    const uint64_t size = from.node.size;
    if (from.d == to_dir.d && (!writes_in_chunks(*to_dir.d, size) || !reads_in_chunks(*from.d, size)))
        return pipe_buffered(from, to_dir, name, c, made, error);
    // The source is read in chunks into a ring the destination takes from.
    struct Ring
    {
        std::mutex                        m;
        std::condition_variable           cv;
        std::deque<std::vector<uint8_t>>  full;
        bool                              ended = false, failed = false;
    } ring;
    std::wstring   read_error;
    std::thread    reader([&] {
        Control rc;
        rc.keep_going = c.keep_going;
        const bool ok = get_bytes(*from.d, (uint32_t)from.key, size, rc, [&](uint64_t, const uint8_t* p, uint32_t n) {
            std::unique_lock<std::mutex> lock(ring.m);
            ring.cv.wait(lock, [&] { return ring.full.size() < 3 || ring.failed; });
            if (ring.failed)
                return false;
            ring.full.emplace_back(p, p + n);
            ring.cv.notify_all();
            return true;
        }, read_error);
        std::lock_guard<std::mutex> g(ring.m);
        ring.ended  = true;
        ring.failed = ring.failed || !ok;
        ring.cv.notify_all();
    });
    std::vector<uint8_t> carry;
    size_t               carry_at = 0;
    const bool ok = put_bytes(*to_dir.d, to_dir.w.storage, to_dir.key, name, size, from.node.mtime, c,
                              [&](uint64_t, uint8_t* to, uint32_t n) {
                                  uint32_t have = 0;
                                  while (have < n) {
                                      if (carry_at >= carry.size()) {
                                          std::unique_lock<std::mutex> lock(ring.m);
                                          // Waited for, and a cancel heard meanwhile.
                                          while (ring.full.empty() && !ring.ended) {
                                              if (ring.cv.wait_for(lock, std::chrono::milliseconds(200)) ==
                                                  std::cv_status::timeout) {
                                                  lock.unlock();
                                                  const bool go = keep_going(c);
                                                  lock.lock();
                                                  if (!go) {
                                                      ring.failed = true;
                                                      ring.cv.notify_all();
                                                      return false;
                                                  }
                                              }
                                          }
                                          if (ring.full.empty())
                                              return false;
                                          carry    = std::move(ring.full.front());
                                          carry_at = 0;
                                          ring.full.pop_front();
                                          ring.cv.notify_all();
                                      }
                                      const uint32_t take = (uint32_t)std::min<size_t>(n - have, carry.size() - carry_at);
                                      memcpy(to + have, carry.data() + carry_at, take);
                                      have += take;
                                      carry_at += take;
                                  }
                                  return true;
                              },
                              made, error);
    {
        std::lock_guard<std::mutex> g(ring.m);
        ring.failed = ring.failed || !ok;
        ring.cv.notify_all();
    }
    reader.join();
    if (!ok && (error.empty() || error == L"The file could not be read") && !read_error.empty())
        error = read_error;
    return ok;
}

bool copy_inner(Ref& from, Ref& to, const std::wstring& name, Control& c, std::wstring& made, std::wstring& error);

// A device folder copied file by file into another device folder.
bool pipe_tree(Ref& from, Ref& to_dir, const std::wstring& name, Control& c, std::wstring& made, std::wstring& error)
{
    std::wstring sub;
    const std::wstring dir_path = [&] {
        std::lock_guard<std::mutex> g(to_dir.d->cm);
        return path_of_key(*to_dir.d, to_dir.key);
    }();
    const std::wstring src_path = [&] {
        std::lock_guard<std::mutex> g(from.d->cm);
        return path_of_key(*from.d, from.key);
    }();
    // Listed before its place is made: one that cannot be listed was made
    // there all the same, empty, and the whole copy stopped at it. Now it is
    // told (Control.unread), left out, and the rest goes on -- unless the
    // device itself is gone.
    Listing           l;
    std::atomic<bool> never(false);
    if (!list(src_path, l, never)) {
        if (l.error == ERROR_DEVICE_NOT_CONNECTED || from.d->gone) {
            error = L"The device is not connected";
            return false;
        }
        if (c.unread) {
            c.unread(src_path);
            made.clear();
            return true;
        }
        error = L"The folder could not be read: " + display(src_path);
        return false;
    }
    if (!make_folder(dir_path, name, sub, error))
        return false;
    made = sub;
    for (size_t i = 0; i < l.entries.size(); ++i) {
        if (!keep_going(c)) {
            error = L"Cancelled";
            return false;
        }
        // (A device folder's listing has no paths: its items are the folder's and their names.)
        const std::wstring cname(l.name(l.entries[i]), l.entries[i].len);
        const std::wstring child = src_path + L"\\" + cname;
        std::wstring       m;
        if (!copy_on(child, sub, cname, c, m, error))
            return false;
    }
    return true;
}

// copy_on() once what is in the way was put aside.
bool copy_inner(Ref& from, Ref& to, const std::wstring& name, Control& c, std::wstring& made, std::wstring& error)
{
    // The device's own copy: one transaction, nothing through the PC. Some
    // phones (MIUI) answer OK and copy nothing: then never again on that one.
    if (from.d == to.d && from.d->ops.count(OpCopyObject) && !from.d->copy_broken) {
        bool ok = false, refused = false;
        run_on(*to.d, Transfer, [&] {
            Resp s = cmd(*to.d, OpCopyObject, { (uint32_t)from.key, to.w.storage, parent_param(to.key) });
            if (trace_on())
                fprintf(stderr, "[mtp] CopyObject %08X -> %08X/%08X: hr=%08X code=%04X params=%zu %08X\n", (uint32_t)from.key,
                        to.w.storage, parent_param(to.key), (unsigned)s.hr, s.code, s.params.size(),
                        s.params.empty() ? 0 : s.params[0]);
            if (FAILED(s.hr)) {
                error = s.text();
                return;
            }
            // Refused, or "done" with no real copy to show: the device cannot.
            Props          made_props;
            const uint32_t h = s.ok() && !s.params.empty() ? s.params[0] : 0;
            if (!h || h == 0xFFFF || h == kAll || !fetch_one(*to.d, h, made_props) || made_props.file.empty()) {
                to.d->copy_broken = true;
                refused           = true;
                return;
            }
            if (from.node.name != name) {
                Out o;
                o.str(name);
                // Refused: the copy is taken back and the copy fails -- it was
                // left under the source's name (a second item of that name
                // beside it) and reported done under the name asked for.
                const Resp named = cmd_write_bytes(*to.d, OpSetObjectPropValue, { h, PropFileName }, o.b);
                if (!named.ok()) {
                    cmd(*to.d, OpDeleteObject, { h, 0 });
                    error = L"The device made the copy but would not give it its name: " + named.text();
                    return;
                }
            }
            note_made(*to.d, to.key, h);
            std::lock_guard<std::mutex> g(to.d->cm);
            made = path_of_key(*to.d, h);
            ok   = true;
        });
        if (ok && c.progress) {
            // A folder's bytes are what is under it (listed by the job already, so kept).
            uint64_t bytes = from.node.size;
            if (from.node.dir) {
                bytes = 0;
                std::lock_guard<std::mutex> g(from.d->cm);
                bool partial = false;
                if (!subtree_bytes(*from.d, from.key, bytes, partial))
                    bytes = 0;
            }
            c.progress(bytes);
        }
        if (!refused)
            return ok;
        error.clear();   // through the PC, below
    }
    if (from.node.dir)
        return pipe_tree(from, to, name, c, made, error);
    uint32_t h = 0;
    if (!pipe_file(from, to, name, c, h, error))
        return false;
    std::lock_guard<std::mutex> g(to.d->cm);
    made = path_of_key(*to.d, h);
    return true;
}

} // namespace

bool copy_on(const std::wstring& src, const std::wstring& dir, const std::wstring& name, Control& c, std::wstring& made,
             std::wstring& error)
{
    made.clear();
    if (!valid_name(name, error))
        return false;
    Ref from, to;
    if (!find_ref(src, from, error) || !folder_ref(dir, to, error))
        return false;
    if (is_root_key(from.key)) {
        error = L"A storage cannot be copied as one item";
        return false;
    }
    // A file of that name there (the job asked to replace it): out of the
    // way until the copy is whole. (A folder over a folder is merged by the
    // job, item by item.)
    Aside a;
    if (!from.node.dir) {
        bool aside_ok = false;
        // (Its size is not known for sure: read again by the copy. -1: a new one
        // left of that name is never taken for one cut short.)
        run_on(*to.d, Interactive, [&] { aside_ok = put_aside(*to.d, to.key, name, (uint32_t)from.key, -1, 0, a, error); });
        if (!aside_ok) {
            if (error.empty())
                error = L"The device is not connected";
            return false;
        }
    }
    const bool ok = copy_inner(from, to, name, c, made, error);
    if (!settle_on(*to.d, a, ok) && !ok)
        error += kept_note(a);
    return ok;
}

bool move_on(const std::wstring& src, const std::wstring& dir, const std::wstring& name, Control& c, std::wstring& made,
             std::wstring& error)
{
    made.clear();
    if (!valid_name(name, error))
        return false;
    Ref from, to;
    if (!find_ref(src, from, error) || !folder_ref(dir, to, error))
        return false;
    if (is_root_key(from.key)) {
        error = L"A storage cannot be moved";
        return false;
    }
    if (from.d == to.d && from.d->ops.count(OpMoveObject)) {
        bool ok = false;
        run_on(*to.d, Interactive, [&] {
            // A file of that name there (the job asked to replace it): out of
            // the way until the move is done, then deleted; given its name
            // back when the move failed.
            Aside a;
            if (!from.node.dir && !put_aside(*to.d, to.key, name, (uint32_t)from.key, -1, 0, a, error))
                return;
            struct Settle
            {
                Dev&          d;
                const Aside&  a;
                bool&         ok;
                std::wstring& error;
                ~Settle()
                {
                    if (!settle(d, a, ok) && !ok)
                        error += kept_note(a);
                }
            } settle_after{ *to.d, a, ok, error };
            uint64_t old_parent;
            {
                std::lock_guard<std::mutex> g(to.d->cm);
                auto it    = to.d->nodes.find(from.key);
                old_parent = it != to.d->nodes.end() ? it->second.parent : 0;
            }
            Resp s = cmd(*to.d, OpMoveObject, { (uint32_t)from.key, to.w.storage, parent_param(to.key) });
            if (!s.ok()) {
                error = s.text();
                return;
            }
            // Under a new name (Keep both): the device has to give it that
            // name. One that would not left two items of one name there, and
            // the job said it was done. It goes back where it was, and the
            // move fails; when it cannot go back, it stays moved under its
            // own name (the cache follows), and the move still fails.
            bool        named = true;
            std::wstring why;
            if (from.node.name != name) {
                Out o;
                o.str(name);
                const Resp rn = cmd_write_bytes(*to.d, OpSetObjectPropValue, { (uint32_t)from.key, PropFileName }, o.b);
                if (!rn.ok()) {
                    named = false;
                    why   = rn.text();
                    if (old_parent &&
                        cmd(*to.d, OpMoveObject, { (uint32_t)from.key, from.w.storage, parent_param(old_parent) }).ok()) {
                        error = L"The device would not give it its new name: " + why;
                        return;   // (back where it was: nothing kept changed)
                    }
                }
            }
            const std::wstring now_name = named ? name : from.node.name;
            // Out of its old folder, into the new.
            std::wstring old_folder;
            {
                std::lock_guard<std::mutex> g(to.d->cm);
                // (Both folders' name indexes changed for it alone, as note_made.)
                const uint32_t h = (uint32_t)from.key;
                auto           p = to.d->nodes.find(old_parent);
                if (p != to.d->nodes.end())
                    p->second.kids.erase(std::remove(p->second.kids.begin(), p->second.kids.end(), h), p->second.kids.end());
                old_folder = path_of_key(*to.d, old_parent);
                unindex(*to.d, old_parent, h, from.node.name);
                auto n = to.d->nodes.find(from.key);
                if (n != to.d->nodes.end()) {
                    n->second.parent = to.key;
                    n->second.name   = now_name;
                    // Among the new folder's items now (note_made() below adds
                    // nothing it finds there), when that folder is listed.
                    auto np = to.d->nodes.find(to.key);
                    if (np != to.d->nodes.end() && np->second.listed &&
                        std::find(np->second.kids.begin(), np->second.kids.end(), h) == np->second.kids.end()) {
                        np->second.kids.push_back(h);
                        index_add(*to.d, to.key, h, now_name);
                        if (n->second.dir)
                            unwalk_up(*to.d, to.key);
                    }
                }
            }
            note_made(*to.d, to.key, (uint32_t)from.key);
            tell_folder(old_folder);
            if (!named) {
                error = L"The device would not give it its new name (it was moved under its own): " + why;
                return;
            }
            std::lock_guard<std::mutex> g(to.d->cm);
            made = path_of_key(*to.d, from.key);
            ok   = true;
        });
        return ok;
    }
    // Elsewhere: copied, then the original deleted -- a folder item by item,
    // each moved as it goes, and the folder deleted only once the device says
    // it is empty. Deleted whole after its copy, it took with it whatever came
    // in meanwhile (a camera saving into DCIM) and was never copied.
    if (from.node.dir) {
        // (Listed before its place is made, as pipe_tree: one that cannot be
        // listed is told and left where it is, nothing made for it.)
        Listing           l;
        std::atomic<bool> never(false);
        if (!list(src, l, never, true)) {
            if (l.error == ERROR_DEVICE_NOT_CONNECTED || from.d->gone) {
                error = L"The device is not connected";
                return false;
            }
            if (c.unread) {
                c.unread(src);
                return true;   // (`made` empty: nothing moved)
            }
            error = L"The folder could not be read: " + display(src);
            return false;
        }
        if (!make_folder(dir, name, made, error))
            return false;
        for (const Entry& e : l.entries) {
            if (c.keep_going && !c.keep_going()) {
                error = L"Cancelled";
                return false;
            }
            const std::wstring child(l.name(e), e.len);
            std::wstring       m;
            if (!move_on(src + L"\\" + child, made, child, c, m, error))
                return false;
        }
        Listing now;
        if (list(src, now, never, true) && now.entries.empty()) {
            std::wstring e2;
            remove(src, e2);   // (still holding something: it stays)
        }
        return true;
    }
    if (!copy_on(src, dir, name, c, made, error))
        return false;
    return remove(src, error);
}

namespace {

class DevReader final : public Reader
{
public:
    DevReader(Ref r) : r_(std::move(r)) { ++r_.d->transfers; }
    ~DevReader() override
    {
        if (spill_ != INVALID_HANDLE_VALUE)
            ::CloseHandle(spill_);   // (deleted on close)
        if (--r_.d->transfers == 0)
            r_.d->qcv.notify_one();
    }
    uint64_t size() const override { return r_.node.size; }
    bool read(uint64_t offset, uint8_t* to, uint32_t n, uint32_t& got) override
    {
        got = 0;
        if (offset >= r_.node.size || n == 0)
            return true;
        n = (uint32_t)std::min<uint64_t>(n, r_.node.size - offset);
        if (!reads_in_chunks(*r_.d, r_.node.size)) {
            // Whole-object devices (and a file past 4 GB on one with only
            // 32-bit chunks): read once, kept -- in memory, or past 64 MB in
            // a temporary file (a camera's video of gigabytes).
            if (!fetched_)
                fetch_ok_ = fetch();
            if (!fetch_ok_)
                return false;
            const uint64_t have = kept_ > offset ? kept_ - offset : 0;
            const uint32_t want = (uint32_t)std::min<uint64_t>(n, have);
            if (spill_ == INVALID_HANDLE_VALUE) {
                memcpy(to, whole_.data() + offset, want);
                got = want;
                return true;
            }
            OVERLAPPED o{};
            o.Offset     = (DWORD)offset;
            o.OffsetHigh = (DWORD)(offset >> 32);
            DWORD g      = 0;
            if (want && !::ReadFile(spill_, to, want, &g, &o))
                return false;
            got = g;
            return true;
        }
        Resp rr;
        if (!run_on(*r_.d, Transfer, [&] { rr = read_chunk(*r_.d, (uint32_t)r_.key, offset, n, to, got); }))
            return false;
        return rr.ok();
    }

private:
    bool fetch()
    {
        fetched_ = true;
        if (r_.node.size > (64ull << 20)) {
            // (Made and opened in one step, gone when closed: open_temp_file.)
            spill_ = (HANDLE)open_temp_file(L"fxm");
            if (spill_ == INVALID_HANDLE_VALUE)
                return false;
        } else
            whole_.reserve((size_t)r_.node.size);   // (grown by doubling, up to 64 MB was copied over again and again)
        Resp rr;
        bool wrote = true;
        const bool ran = run_on(*r_.d, Transfer, [&] {
            rr = cmd_read(*r_.d, OpGetObject, { (uint32_t)r_.key }, [&](const uint8_t* p, uint32_t k) {
                if (spill_ == INVALID_HANDLE_VALUE)
                    whole_.insert(whole_.end(), p, p + k);
                else {
                    DWORD w = 0;
                    if (!::WriteFile(spill_, p, k, &w, nullptr) || w != k)
                        return wrote = false;
                }
                kept_ += k;
                return true;
            });
        });
        return ran && rr.ok() && wrote;
    }

    Ref                  r_;
    std::vector<uint8_t> whole_;
    HANDLE               spill_   = INVALID_HANDLE_VALUE;
    uint64_t             kept_    = 0;
    bool                 fetched_ = false, fetch_ok_ = false;
};

} // namespace

std::unique_ptr<Reader> open_reader(const std::wstring& path, std::wstring& error)
{
    Ref r;
    if (!find_ref(path, r, error))
        return nullptr;
    if (r.node.dir || is_root_key(r.key)) {
        error = L"A folder is not a file";
        return nullptr;
    }
    freshen(r);   // read to the file's end now, not as listed
    return std::unique_ptr<Reader>(new DevReader(std::move(r)));
}

std::wstring describe(const std::wstring& key)
{
    auto d = find_dev(key);
    if (!d)
        return L"(no such device)";
    std::wstring s;
    run_on(*d, Interactive, [&] {
        // (The device id put in whole: through a fixed 256 letters a long one
        // cut the line, and the rest of it, off.)
        wchar_t buf[160];
        swprintf(buf, 160, L"\r\nraw: %d  android: %d  proplist: %d/%d  chunk: %u\r\nops:", (int)d->raw, (int)d->android,
                 (int)d->proplist, (int)d->proplist_all, d->chunk.load());
        s = L"pnp: " + d->pnp + buf;
        std::vector<uint16_t> ops(d->ops.begin(), d->ops.end());
        std::sort(ops.begin(), ops.end());
        for (uint16_t op : ops) {
            swprintf(buf, 256, L" %04X", op);
            s += buf;
        }
    });
    return s;
}

} // namespace mtp
} // namespace fx

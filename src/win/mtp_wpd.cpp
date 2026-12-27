// Phones and cameras through Windows Portable Devices -- see src/mtp_transport.h.
// The engine's own code for it (src/mtp.cpp), moved: the stock driver's MTP
// extension commands, a device opened and its events, the list of devices,
// and the overlapped file a transfer reads or writes on this computer.

#include "src/mtp_transport.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <PortableDeviceApi.h>
#include <PortableDevice.h>

#include <algorithm>
#include <cstdio>

namespace fx {
namespace mtp {
namespace sys {

static_assert(kFail == E_FAIL && kBadArg == E_INVALIDARG && kNotSupported == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED) &&
              kOk == S_OK,
              "mtp_transport.h: the error names");

// What a device opened is, here.
struct Link
{
    IPortableDevice*              dev = nullptr;
    std::vector<uint8_t>          zeros;            // what a read hands the driver to fill
    const std::atomic<bool>*      gone = nullptr;   // the engine's word that the device left
    // Events.
    IPortableDeviceEventCallback* sink = nullptr;
    PWSTR                         cookie = nullptr;
};

namespace {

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

template <class T> void release(T*& p)
{
    if (p) {
        p->Release();
        p = nullptr;
    }
}

} // namespace

Hr hr_of(uint32_t error) { return HRESULT_FROM_WIN32(error); }

PathStr hr_text(Hr hr)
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

void thread_begin() { ::CoInitializeEx(nullptr, COINIT_MULTITHREADED); }
void thread_end() { ::CoUninitialize(); }

// ---- raw commands (on the device's thread) -------------------------------------------------

namespace {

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

HRESULT send(Link* d, IPortableDeviceValues* in, IPortableDeviceValues** out)
{
    *out = nullptr;
    if (!d || !d->dev || !in)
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
        hr = d->dev->SendCommand(0, in, out);
        if (SUCCEEDED(hr) && *out) {
            HRESULT inner = S_OK;
            if (SUCCEEDED((*out)->GetErrorValue(WPD_PROPERTY_COMMON_HRESULT, &inner)) && FAILED(inner))
                hr = inner;
        }
        if (hr != HRESULT_FROM_WIN32(ERROR_BUSY) || attempt >= 10 || (d->gone && d->gone->load()))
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

} // namespace

Resp cmd(Link* d, uint16_t op, const std::vector<uint32_t>& params)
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

namespace {

Resp end_transfer(Link* d, const wchar_t* context)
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

} // namespace

Resp cmd_read(Link* d, uint16_t op, const std::vector<uint32_t>& params,
              const std::function<bool(const uint8_t*, uint32_t)>& sink, uint32_t piece, bool whole, uint64_t* announced)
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
        if (d->zeros.size() < ask)
            d->zeros.assign(ask, 0);
        IPortableDeviceValues* rin  = command(kCmdReadData);
        IPortableDeviceValues* rout = nullptr;
        if (!rin) {
            err = E_OUTOFMEMORY;
            break;
        }
        rin->SetStringValue(kContext, context);
        rin->SetUnsignedIntegerValue(kToRead, ask);
        rin->SetBufferValue(kData, d->zeros.data(), ask);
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

Resp cmd_write(Link* d, uint16_t op, const std::vector<uint32_t>& params, uint64_t total,
               const std::function<bool(uint8_t*, uint32_t)>& source, uint32_t piece)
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

// ---- events -------------------------------------------------------------------------------

namespace {

class EventSink final : public IPortableDeviceEventCallback
{
public:
    explicit EventSink(std::function<void(Event, const PathStr&, const PathStr&)> told) : told_(std::move(told)) {}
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
        if (!v)
            return S_OK;
        GUID what{};
        v->GetGuidValue(WPD_EVENT_PARAMETER_EVENT_ID, &what);
        PWSTR id = nullptr, parent = nullptr;
        v->GetStringValue(WPD_OBJECT_ID, &id);
        v->GetStringValue(WPD_OBJECT_PARENT_ID, &parent);
        told_(what == WPD_EVENT_DEVICE_REMOVED   ? Event::DeviceGone
              : what == WPD_EVENT_OBJECT_ADDED   ? Event::Added
              : what == WPD_EVENT_OBJECT_REMOVED ? Event::Removed
              : what == WPD_EVENT_OBJECT_UPDATED ? Event::Updated
                                                 : Event::Other,
              id ? id : L"", parent ? parent : L"");
        ::CoTaskMemFree(id);
        ::CoTaskMemFree(parent);
        return S_OK;
    }

private:
    std::function<void(Event, const PathStr&, const PathStr&)> told_;
    LONG               refs_ = 1;
};

std::wstring string_prop(IPortableDeviceValues* v, const PROPERTYKEY& k)
{
    PWSTR        raw = nullptr;
    std::wstring s;
    if (v && SUCCEEDED(v->GetStringValue(k, &raw)) && raw)
        s = raw;
    ::CoTaskMemFree(raw);
    return s;
}

} // namespace

void listen(Link* link, std::function<void(Event what, const PathStr& id, const PathStr& parent)> told)
{
    if (!link || !link->dev)
        return;
    link->sink = new EventSink(std::move(told));
    if (FAILED(link->dev->Advise(0, link->sink, nullptr, &link->cookie)))
        link->cookie = nullptr;
}

// ---- a device opened and closed ---------------------------------------------------------------

Link* open(const PathStr& id, const std::atomic<bool>* gone, Facts& facts, bool& not_ours)
{
    not_ours = false;
    IPortableDevice* dev = nullptr;
    HRESULT hr = ::CoCreateInstance(CLSID_PortableDeviceFTM, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dev));
    if (FAILED(hr) || !dev)
        return nullptr;
    IPortableDeviceValues* client = values();
    if (client) {
        client->SetStringValue(WPD_CLIENT_NAME, L"Filo");
        client->SetUnsignedIntegerValue(WPD_CLIENT_MAJOR_VERSION, 1);
        client->SetUnsignedIntegerValue(WPD_CLIENT_MINOR_VERSION, 0);
        client->SetUnsignedIntegerValue(WPD_CLIENT_REVISION, 0);
        client->SetUnsignedIntegerValue(WPD_CLIENT_SECURITY_QUALITY_OF_SERVICE, SECURITY_IMPERSONATION);
        client->SetUnsignedIntegerValue(WPD_CLIENT_DESIRED_ACCESS, GENERIC_READ | GENERIC_WRITE);
    }
    hr = dev->Open(id.c_str(), client);
    if (hr == E_ACCESSDENIED && client) {
        client->SetUnsignedIntegerValue(WPD_CLIENT_DESIRED_ACCESS, GENERIC_READ);
        hr = dev->Open(id.c_str(), client);
    }
    release(client);
    if (FAILED(hr)) {
        release(dev);
        return nullptr;
    }

    // What it is: only MTP and PTP devices.
    IPortableDeviceContent*    content = nullptr;
    IPortableDeviceProperties* props   = nullptr;
    IPortableDeviceValues*     got     = nullptr;
    std::wstring               protocol, serial, friendly, manufacturer, model;
    ULONG                      type    = 0;
    if (SUCCEEDED(dev->Content(&content)) && content && SUCCEEDED(content->Properties(&props)) && props) {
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
        dev->Close();
        release(dev);
        return nullptr;
    }

    facts.serial       = serial;
    facts.friendly     = friendly;
    facts.manufacturer = manufacturer;
    facts.model        = model;
    facts.kind         = type == WPD_DEVICE_TYPE_PHONE                                                  ? Kind::Phone
                         : type == WPD_DEVICE_TYPE_CAMERA || type == WPD_DEVICE_TYPE_VIDEO              ? Kind::Camera
                         : type == WPD_DEVICE_TYPE_MEDIA_PLAYER || type == WPD_DEVICE_TYPE_AUDIO_RECORDER ? Kind::Player
                                                                                                        : Kind::Other;
    Link* link = new Link();
    link->dev  = dev;
    link->gone = gone;
    return link;
}

// (The driver shares a device with every program: none is ever held.)
void let_take(const PathStr&) {}

void close(Link*& link)
{
    if (!link)
        return;
    Link& d = *link;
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
    delete link;
    link = nullptr;
}

// ---- which devices are there ------------------------------------------------------------------

bool list_devices(std::vector<PathStr>& now)
{
    now.clear();
    IPortableDeviceManager* mgr = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_PortableDeviceManager, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mgr))) || !mgr)
        return false;
    mgr->RefreshDeviceList();
    // The list asked for twice (its count, then the ids). A device that came
    // between the two made the second call fail (too small a buffer), and the
    // list was taken as empty: every phone and camera plugged in was dropped
    // as gone -- its windows left, a copy to or from it failed. Asked again
    // then; a list that still cannot be had changes nothing.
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
    return listed;
}

// ---- this computer's side of a transfer ---------------------------------------------------

namespace {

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

} // namespace

struct DiskFile::State
{
    HANDLE     f = INVALID_HANDLE_VALUE;
    Overlapped ov;
};

bool DiskFile::create(const PathStr& path)
{
    close();
    // Hidden while it comes (it is a part file beside where it goes: not a row
    // in the destination's list until it is renamed over its name).
    const HANDLE f = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OVERLAPPED, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    s_    = new State();
    s_->f = f;
    return true;
}

void DiskFile::reserve(uint64_t size)
{
    if (!s_)
        return;
    FILE_END_OF_FILE_INFO eof{};
    eof.EndOfFile.QuadPart = (LONGLONG)size;
    ::SetFileInformationByHandle(s_->f, FileEndOfFileInfo, &eof, sizeof eof);
}

bool DiskFile::open(const PathStr& path)
{
    close();
    const HANDLE f = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OVERLAPPED, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    s_    = new State();
    s_->f = f;
    return true;
}

void DiskFile::info(uint64_t& size_out, int64_t& mtime) const
{
    size_out = 0;
    mtime    = 0;
    if (!s_)
        return;
    LARGE_INTEGER size{};
    ::GetFileSizeEx(s_->f, &size);
    FILETIME mt{};
    ::GetFileTime(s_->f, nullptr, nullptr, &mt);
    size_out = (uint64_t)size.QuadPart;
    mtime    = ((int64_t)mt.dwHighDateTime << 32) | mt.dwLowDateTime;
}

bool DiskFile::write_at(uint64_t at, const uint8_t* p, uint32_t n)
{
    if (!s_)
        return false;
    const HANDLE f  = s_->f;
    Overlapped&  ov = s_->ov;
    ov.o.Offset     = (DWORD)at;
    ov.o.OffsetHigh = (DWORD)(at >> 32);
    ::ResetEvent(ov.o.hEvent);
    DWORD wrote = 0;
    if (!::WriteFile(f, p, n, nullptr, &ov.o) && ::GetLastError() != ERROR_IO_PENDING)
        return false;
    ov.pending = true;
    return finish_io(f, ov, wrote) && wrote == n;
}

bool DiskFile::read_at(uint64_t at, uint8_t* to, uint32_t n)
{
    if (!s_)
        return false;
    const HANDLE f  = s_->f;
    Overlapped&  ov = s_->ov;
    ov.o.Offset     = (DWORD)at;
    ov.o.OffsetHigh = (DWORD)(at >> 32);
    ::ResetEvent(ov.o.hEvent);
    if (!::ReadFile(f, to, n, nullptr, &ov.o) && ::GetLastError() != ERROR_IO_PENDING)
        return false;
    ov.pending = true;
    DWORD got  = 0;
    return finish_io(f, ov, got) && got == n;
}

void DiskFile::set_mtime(int64_t ticks)
{
    if (!s_)
        return;
    FILETIME ft{ (DWORD)ticks, (DWORD)(ticks >> 32) };
    ::SetFileTime(s_->f, nullptr, nullptr, &ft);
}

void DiskFile::close()
{
    if (!s_)
        return;
    ::CloseHandle(s_->f);
    delete s_;
    s_ = nullptr;
}

} // namespace sys
} // namespace mtp
} // namespace fx

# The split of src/mtp.cpp (M1d of the multiplatform plan), as it was done: the
# record of the edit, not a tool to run again. What speaks to Windows Portable
# Devices -- the driver's MTP extension commands, a device opened and its
# events, the list of devices -- and the overlapped file a transfer reads or
# writes on this computer go to src/win/mtp_wpd.cpp, the long blocks as they
# were written; what the engine asks is declared in src/mtp_transport.h
# (written by hand, beside this). The engine's own small calls to Windows go
# through src/os.h.
#
#   python tools/mtp-split.py        (from a tree where src/mtp.cpp is still whole)
import io
import os
import re
import sys

filo = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
path = os.path.join(filo, 'src', 'mtp.cpp')
text = io.open(path, encoding='utf-8', newline='').read()
if 'IPortableDevice' not in text:
    sys.exit('src/mtp.cpp is split already')
eol = '\r\n' if '\r\n' in text else '\n'
L = text.split(eol)


def find(pattern, start=0):
    rx = re.compile(pattern)
    for i in range(start, len(L)):
        if rx.search(L[i]):
            return i
    sys.exit('nothing matches ' + pattern)


def cut(frm, until, put=()):
    """The lines from the first matching `frm` to the one before the next matching `until`, taken out."""
    global L
    a = find(frm)
    b = find(until, a + 1)
    out = L[a:b]
    L[a:b] = list(put)
    return out


def sub(old, new, count=1):
    """`old` (whole lines, their text exact) becomes `new`, `count` times in the file."""
    global L
    whole = '\n'.join(L)
    n = whole.count(old)
    if n != count:
        sys.exit('%d of %d: %s' % (n, count, old))
    L = whole.replace(old, new).split('\n')


def swap(lines, old, new, count=1):
    whole = '\n'.join(lines)
    n = whole.count(old)
    if n != count:
        sys.exit('in a cut, %d of %d: %s' % (n, count, old))
    return whole.replace(old, new).split('\n')


def trimmed(lines):
    lines = list(lines)
    while lines and lines[-1] == '':
        lines.pop()
    return lines


# ---- out of the shared file -----------------------------------------------------------

# The includes: Windows' own go, the seam's header comes.
cut(r'^#ifndef NOMINMAX$', r'^#include <algorithm>$')
sub('#include "src/mtp.h"\n', '#include "src/mtp.h"\n#include "src/mtp_transport.h"\n')

keys = cut(r"^// ---- the driver's MTP extension commands", r'^// ---- MTP itself')

# The response codes: in the seam's header now (the transport says "incomplete" itself).
at = find(r'^    RespOK               = 0x2001,$')
end = find(r'^};$', at)
del L[at - 2:end + 2]

hr_text = cut(r'^std::wstring hr_text\(HRESULT hr\)$', r'^// FILO_MTP_TRACE=1')
cut(r'^// FILO_MTP_TRACE=1', r'^template <class T> void release')
release = cut(r'^template <class T> void release', r'^// ---- the cache')

# trace_on() is the transport's to ask too: out of the unnamed namespace.
sub('const wchar_t* const kRoot = L"::mtp";\n',
    'const wchar_t* const kRoot = L"::mtp";\n'
    '\n'
    '// FILO_MTP_TRACE=1: what the engine does, on stderr.\n'
    'bool trace_on()\n'
    '{\n'
    '    static const bool on = os::env_set(L"FILO_MTP_TRACE");\n'
    '    return on;\n'
    '}\n')

# Dates: through the helper's calendar.
sub('    SYSTEMTIME st{};\n', '    os::DateTime st;\n')
sub('    st.wYear = (WORD)y, st.wMonth = (WORD)mo, st.wDay = (WORD)d, st.wHour = (WORD)h, st.wMinute = (WORD)mi,\n'
    '    st.wSecond = (WORD)std::min(se, 59);\n',
    '    st.year = y, st.month = mo, st.day = d, st.hour = h, st.minute = mi, st.second = std::min(se, 59);\n')
sub('    FILETIME ft{};\n'
    "    if (at < s.size() && (s[at] == L'Z' || s[at] == L'+' || s[at] == L'-')) {\n"
    '        if (!::SystemTimeToFileTime(&st, &ft))\n'
    '            return 0;\n'
    '        int64_t t = ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;\n',
    '    int64_t t = 0;\n'
    "    if (at < s.size() && (s[at] == L'Z' || s[at] == L'+' || s[at] == L'-')) {\n"
    '        if (!os::utc_ticks(st, t))\n'
    '            return 0;\n')
sub('    if (!local_to_utc(st, ft))\n'
    '        return 0;\n'
    '    return ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;\n',
    '    if (!os::local_to_utc(st, t))\n'
    '        return 0;\n'
    '    return t;\n')
sub('    FILETIME   ft{ (DWORD)ticks, (DWORD)(ticks >> 32) };\n'
    '    SYSTEMTIME local{};\n'
    '    if (!utc_to_local(ft, local))\n',
    '    os::DateTime local;\n'
    '    if (!os::utc_to_local(ticks, local))\n')
sub('    swprintf(buf, 32, L"%04u%02u%02uT%02u%02u%02u", local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute,\n'
    '             local.wSecond);\n',
    '    swprintf(buf, 32, L"%04d%02d%02dT%02d%02d%02d", local.year, local.month, local.day, local.hour, local.minute,\n'
    '             local.second);\n')

# Names compared and folded.
sub('    return a.size() == b.size() &&\n'
    '           ::CompareStringOrdinal(a.data(), (int)a.size(), b.data(), (int)b.size(), TRUE) == CSTR_EQUAL;\n',
    '    return a.size() == b.size() && os::same_text(a.data(), (int)a.size(), b.data(), (int)b.size());\n')
sub('    std::wstring k = s;\n'
    '    if (!k.empty())\n'
    '        ::CharUpperBuffW(&k[0], (DWORD)k.size());\n'
    '    return k;\n',
    '    std::wstring k = s;\n'
    '    os::upper(k);\n'
    '    return k;\n')
sub('    if (path.size() < 5 || ::CompareStringOrdinal(path.data(), 5, kRoot, 5, TRUE) != CSTR_EQUAL)\n',
    '    if (path.size() < 5 || !os::same_text(path.data(), 5, kRoot, 5))\n')
sub('    return path.size() >= 5 && ::CompareStringOrdinal(path.data(), 5, kRoot, 5, TRUE) == CSTR_EQUAL &&\n',
    '    return path.size() >= 5 && os::same_text(path.data(), 5, kRoot, 5) &&\n')
sub('        if (t.size() < n || ::CompareStringOrdinal(t.data(), (int)n, d.name.data(), (int)n, TRUE) != CSTR_EQUAL ||\n',
    '        if (t.size() < n || !os::same_text(t.data(), (int)n, d.name.data(), (int)n) ||\n')

# A device: what was the driver's is behind the link.
sub('    std::wstring pnp;                 // the WPD device id\n', "    std::wstring pnp;                 // the system's id for it (sys::open)\n")
sub('    IPortableDevice* dev = nullptr;\n'
    '    std::vector<uint8_t> zeros;       // what a read hands the driver to fill\n',
    '    sys::Link*   link = nullptr;      // the device opened (src/mtp_transport.h)\n')
sub('    std::atomic<unsigned long> tid{ 0 };      // its thread\'s id\n', '    std::atomic<std::thread::id> tid{};       // its thread\n')
sub('    // Events.\n'
    '    IPortableDeviceEventCallback* sink = nullptr;\n'
    '    PWSTR                         cookie = nullptr;\n'
    '    Clock::time_point             last_poll{};\n',
    '    // When its storages were last asked for while it showed none (device_loop).\n'
    '    Clock::time_point             last_poll{};\n')
sub('    if (::GetCurrentThreadId() == d.tid.load()) {\n', '    if (std::this_thread::get_id() == d.tid.load()) {\n')

# The raw commands: the transport's, behind three calls of the same names.
raw = cut(r'^struct Resp$', r'^Resp cmd_read_all\(', [
    'using sys::Resp;',
    '',
    'Resp cmd(Dev& d, uint16_t op, const std::vector<uint32_t>& params = {}) { return sys::cmd(d.link, op, params); }',
    '',
    '// An operation with data coming from the device: `sink` gets it piece by',
    '// piece (return false to stop taking it: the rest is still read, unkept).',
    '// `piece`: how much one read call asks for. `whole`: less than the total the',
    '// device announced is a failure (RespIncompleteXfer) -- a part read',
    '// (GetPartialObject) may end short, and its caller sees how much came.',
    'Resp cmd_read(Dev& d, uint16_t op, const std::vector<uint32_t>& params,',
    '              const std::function<bool(const uint8_t*, uint32_t)>& sink, uint32_t piece = 4u << 20, bool whole = true,',
    '              uint64_t* announced = nullptr)',
    '{',
    '    return sys::cmd_read(d.link, op, params, sink, piece, whole, announced);',
    '}',
    '',
])
raw_write = cut(r'^// An operation with `total` bytes going to the device', r'^Resp cmd_write_bytes\(', [
    '// An operation with `total` bytes going to the device: `source` fills each',
    '// piece (false: stop; the transfer is then ended short and fails).',
    'Resp cmd_write(Dev& d, uint16_t op, const std::vector<uint32_t>& params, uint64_t total,',
    '               const std::function<bool(uint8_t*, uint32_t)>& source, uint32_t piece = 4u << 20)',
    '{',
    '    return sys::cmd_write(d.link, op, params, total, source, piece);',
    '}',
    '',
])

sub('        if (FAILED(r.hr) && r.hr != E_INVALIDARG && r.hr != HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)) {\n',
    '        if (!sys::ok(r.hr) && r.hr != sys::kBadArg && r.hr != sys::kNotSupported) {\n')
sub('        const bool unsupported = FAILED(r.hr) || r.code == RespNotSupported || r.code == RespInvalidParameter ||\n',
    '        const bool unsupported = !sys::ok(r.hr) || r.code == RespNotSupported || r.code == RespInvalidParameter ||\n')
sub('            if (FAILED(s.hr)) {\n', '            if (!sys::ok(s.hr)) {\n')
sub('        r.hr   = S_OK;\n', '        r.hr   = sys::kOk;\n')

# Events: the transport says which, by name.
sink = cut(r'^class EventSink final', r'^void post\(Dev& d, int prio')
sub('const GUID& what, const std::wstring& id, const std::wstring& parent_id)', 'sys::Event what, const std::wstring& id, const std::wstring& parent_id)', 2)
sub('    if (what == WPD_EVENT_DEVICE_REMOVED) {\n', '    if (what == sys::Event::DeviceGone) {\n')
sub('                what == WPD_EVENT_OBJECT_ADDED ? "added" : what == WPD_EVENT_OBJECT_REMOVED ? "removed"\n'
    '                : what == WPD_EVENT_OBJECT_UPDATED ? "updated" : "other",\n',
    '                what == sys::Event::Added ? "added" : what == sys::Event::Removed ? "removed"\n'
    '                : what == sys::Event::Updated ? "updated" : "other",\n')
sub('    if (what == WPD_EVENT_OBJECT_REMOVED) {\n', '    if (what == sys::Event::Removed) {\n')
sub('    if (what == WPD_EVENT_OBJECT_ADDED || what == WPD_EVENT_OBJECT_UPDATED) {\n',
    '    if (what == sys::Event::Added || what == sys::Event::Updated) {\n')

# A device opened: the system's half says what it is, the engine asks what it can do.
string_prop = cut(r'^std::wstring string_prop\(', r'^// Opens the device and learns what it is')
opening = cut(r'^    not_ours = false;$', r'^    // What it can do \(GetDeviceInfo\)', [
    '    sys::Facts facts;',
    '    d.link = sys::open(d.pnp, &d.gone, facts, not_ours);',
    '    if (!d.link)',
    '        return false;',
    '    std::wstring serial = facts.serial, manufacturer = facts.manufacturer, model = facts.model;',
    '    const std::wstring friendly = facts.friendly;',
    '',
])
sub('        d.info.kind = d.android || type == WPD_DEVICE_TYPE_PHONE                          ? Kind::Phone\n'
    '                      : type == WPD_DEVICE_TYPE_CAMERA || type == WPD_DEVICE_TYPE_VIDEO   ? Kind::Camera\n'
    '                      : type == WPD_DEVICE_TYPE_MEDIA_PLAYER || type == WPD_DEVICE_TYPE_AUDIO_RECORDER ? Kind::Player\n'
    '                                                                                            : Kind::Other;\n',
    '        d.info.kind = d.android ? Kind::Phone : facts.kind;\n')

# Its thread.
sub('    d.tid  = ::GetCurrentThreadId();\n'
    '    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);\n',
    '    d.tid  = std::this_thread::get_id();\n'
    '    sys::thread_begin();\n')
sub('        ::CoUninitialize();\n'
    '        mark_ended(d);\n',
    '        sys::thread_end();\n'
    '        mark_ended(d);\n')
sub('    d.sink = new EventSink(dp);\n'
    '    if (FAILED(d.dev->Advise(0, d.sink, nullptr, &d.cookie)))\n'
    '        d.cookie = nullptr;\n',
    '    sys::listen(d.link, [weak = std::weak_ptr<Dev>(dp)](sys::Event what, const std::wstring& id, const std::wstring& parent) {\n'
    '        if (auto dev = weak.lock())\n'
    '            on_event(dev, what, id, parent);\n'
    '    });\n')
sub('    if (d.cookie) {\n'
    '        d.dev->Unadvise(d.cookie);\n'
    '        ::CoTaskMemFree(d.cookie);\n'
    '        d.cookie = nullptr;\n'
    '    }\n'
    '    release(d.sink);\n'
    '    if (d.dev) {\n'
    '        d.dev->Close();\n'
    '        release(d.dev);\n'
    '    }\n'
    '    ::CoUninitialize();\n',
    '    sys::close(d.link);\n'
    '    sys::thread_end();\n')

# The manager: the list is the transport's.
listing = cut(r'^    IPortableDeviceManager\* mgr = nullptr;$', r'^    std::vector<std::shared_ptr<Dev>> went;$', [
    '    std::vector<std::wstring> now;',
    '    if (!sys::list_devices(now))',
    '        return;',
    '',
])
sub('    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);\n'
    '    scan_now();\n',
    '    sys::thread_begin();\n'
    '    scan_now();\n')
sub('        scan_now();\n'
    '    }\n'
    '    ::CoUninitialize();\n',
    '        scan_now();\n'
    '    }\n'
    '    sys::thread_end();\n')

overlapped = cut(r'^struct Overlapped$', r'^std::wstring long_name\(')

# Now, this process, the asides' file: the helper's.
sub('        FILETIME now_ft{};\n'
    '        ::GetSystemTimeAsFileTime(&now_ft);\n'
    '        const int64_t now  = ((int64_t)now_ft.dwHighDateTime << 32) | now_ft.dwLowDateTime;\n',
    '        const int64_t now  = os::now_ticks();\n')
sub('    WIN32_FILE_ATTRIBUTE_DATA a{};\n', '    os::Info a;\n')
sub('    if (g_aside_file.empty() || !::GetFileAttributesExW(long_path(g_aside_file).c_str(), GetFileExInfoStandard, &a))\n'
    '        return 0;\n'
    '    return ((int64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;\n',
    '    if (g_aside_file.empty() || !os::stat(long_path(g_aside_file), a))\n'
    '        return 0;\n'
    '    return a.mtime;\n')
sub('    const HANDLE h = ::CreateFileW(long_path(g_aside_file).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,\n'
    '                                   OPEN_EXISTING, 0, nullptr);\n'
    '    if (h == INVALID_HANDLE_VALUE)\n'
    '        return out;\n'
    '    std::string   text;\n'
    '    LARGE_INTEGER size{};\n'
    '    if (::GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 20)) {\n'
    '        text.resize((size_t)size.QuadPart);\n'
    '        DWORD got = 0;\n'
    '        if (!::ReadFile(h, &text[0], (DWORD)text.size(), &got, nullptr))\n'
    '            got = 0;\n'
    '        text.resize(got);\n'
    '    }\n'
    '    ::CloseHandle(h);\n',
    '    // (More than nothing and less than 1 MB of it; others may read it meanwhile, not write.)\n'
    '    std::string text;\n'
    '    if (!os::read_file(long_path(g_aside_file), text, 1 << 20, os::kReadNoShareWrite))\n'
    '        return out;\n')
sub('    const unsigned long own = ::GetCurrentProcessId();\n', '    const unsigned long own = os::pid();\n', 2)
sub('    rec.pid         = ::GetCurrentProcessId();\n', '    rec.pid         = os::pid();\n')
sub('        ::DeleteFileW(long_path(g_aside_file).c_str());\n', '        os::remove_file(long_path(g_aside_file));\n')

# A listing's errors by name.
sub('        out.error = ERROR_PATH_NOT_FOUND;\n', '        out.error = os::err::path_not_found;\n')
sub('        out.error = ERROR_DEVICE_NOT_CONNECTED;\n', '        out.error = os::err::unplugged;\n')
sub('            out.error = ERROR_NOT_READY;\n', '            out.error = os::err::not_ready;\n')
sub('        out.error = info.storages.empty() ? ERROR_NOT_READY : ERROR_PATH_NOT_FOUND;\n',
    '        out.error = info.storages.empty() ? os::err::not_ready : os::err::path_not_found;\n')
sub('        out.error = cancel ? 0 : ERROR_DEVICE_NOT_CONNECTED;\n', '        out.error = cancel ? 0 : os::err::unplugged;\n')
sub('        out.error = code == RespStoreNotAvail ? ERROR_NOT_READY\n'
    '                  : code == RespInvalidHandle || code == RespInvalidParent || error == L"Not found on the device"\n'
    '                      ? ERROR_PATH_NOT_FOUND\n'
    '                  : error == L"Not a folder"                               ? ERROR_DIRECTORY\n'
    '                  : code == RespAccessDenied || code == RespObjectProtected ? ERROR_ACCESS_DENIED\n'
    '                                                                            : ERROR_GEN_FAILURE;\n',
    '        out.error = code == RespStoreNotAvail ? os::err::not_ready\n'
    '                  : code == RespInvalidHandle || code == RespInvalidParent || error == L"Not found on the device"\n'
    '                      ? os::err::path_not_found\n'
    '                  : error == L"Not a folder"                               ? os::err::not_a_folder\n'
    '                  : code == RespAccessDenied || code == RespObjectProtected ? os::err::access_denied\n'
    '                                                                            : os::err::failure;\n')
sub('l.error == ERROR_DEVICE_NOT_CONNECTED || from.d->gone', 'l.error == os::err::unplugged || from.d->gone', 2)

# A new file's date: now.
sub('        FILETIME ft;\n'
    '        ::GetSystemTimeAsFileTime(&ft);\n'
    '        Resp s = send_object(*r.d, r.w.storage, r.key, name, false, 0, ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime, h,\n',
    '        Resp s = send_object(*r.d, r.w.storage, r.key, name, false, 0, os::now_ticks(), h,\n')

# A download and an upload: this computer's file is the transport header's DiskFile.
sub('    const HANDLE f = ::CreateFileW(long_name(dest).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,\n'
    '                                   FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OVERLAPPED, nullptr);\n'
    '    if (f == INVALID_HANDLE_VALUE) {\n'
    '        error = hr_text(HRESULT_FROM_WIN32(::GetLastError()));\n'
    '        return false;\n'
    '    }\n'
    '    // The file\'s whole size first: written into, not grown at each chunk.\n'
    '    if (r.node.size > 0) {\n'
    '        FILE_END_OF_FILE_INFO eof{};\n'
    '        eof.EndOfFile.QuadPart = (LONGLONG)r.node.size;\n'
    '        ::SetFileInformationByHandle(f, FileEndOfFileInfo, &eof, sizeof eof);\n'
    '    }\n'
    '    Overlapped ov;\n'
    '    bool       ok = get_bytes(*r.d, (uint32_t)r.key, r.node.size, c, [&](uint64_t at, const uint8_t* p, uint32_t n) {\n'
    '        ov.o.Offset     = (DWORD)at;\n'
    '        ov.o.OffsetHigh = (DWORD)(at >> 32);\n'
    '        ::ResetEvent(ov.o.hEvent);\n'
    '        DWORD wrote = 0;\n'
    '        if (!::WriteFile(f, p, n, nullptr, &ov.o) && ::GetLastError() != ERROR_IO_PENDING)\n'
    '            return false;\n'
    '        ov.pending = true;\n'
    '        return finish_io(f, ov, wrote) && wrote == n;\n'
    '    }, error);\n'
    '    if (ok && r.node.mtime > 0) {\n'
    '        FILETIME ft{ (DWORD)r.node.mtime, (DWORD)(r.node.mtime >> 32) };\n'
    '        ::SetFileTime(f, nullptr, nullptr, &ft);\n'
    '    }\n'
    '    ::CloseHandle(f);\n'
    '    if (!ok)\n'
    '        ::DeleteFileW(long_name(dest).c_str());\n'
    '    return ok;\n',
    '    sys::DiskFile f;\n'
    '    if (!f.create(long_name(dest))) {\n'
    '        error = sys::hr_text(sys::hr_of(os::last_error()));\n'
    '        return false;\n'
    '    }\n'
    '    // The file\'s whole size first: written into, not grown at each chunk.\n'
    '    if (r.node.size > 0)\n'
    '        f.reserve(r.node.size);\n'
    '    bool ok = get_bytes(*r.d, (uint32_t)r.key, r.node.size, c,\n'
    '                        [&](uint64_t at, const uint8_t* p, uint32_t n) { return f.write_at(at, p, n); }, error);\n'
    '    if (ok && r.node.mtime > 0)\n'
    '        f.set_mtime(r.node.mtime);\n'
    '    f.close();\n'
    '    if (!ok)\n'
    '        os::remove_file(long_name(dest));\n'
    '    return ok;\n')
sub('    const HANDLE f = ::CreateFileW(long_name(src).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,\n'
    '                                   OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OVERLAPPED, nullptr);\n'
    '    if (f == INVALID_HANDLE_VALUE) {\n'
    '        error = hr_text(HRESULT_FROM_WIN32(::GetLastError()));\n'
    '        return false;\n'
    '    }\n'
    '    LARGE_INTEGER size{};\n'
    '    ::GetFileSizeEx(f, &size);\n'
    '    FILETIME mt{};\n'
    '    ::GetFileTime(f, nullptr, nullptr, &mt);\n',
    '    sys::DiskFile f;\n'
    '    if (!f.open(long_name(src))) {\n'
    '        error = sys::hr_text(sys::hr_of(os::last_error()));\n'
    '        return false;\n'
    '    }\n'
    '    uint64_t size = 0;\n'
    '    int64_t  mt   = 0;\n'
    '    f.info(size, mt);\n')
sub('    run_on(*r.d, Interactive, [&] { aside_ok = put_aside(*r.d, r.key, name, 0, (int64_t)size.QuadPart,\n'
    '                                                                ((int64_t)mt.dwHighDateTime << 32) | mt.dwLowDateTime, a, error); });\n'
    '    if (!aside_ok) {\n'
    '        ::CloseHandle(f);\n',
    '    run_on(*r.d, Interactive, [&] { aside_ok = put_aside(*r.d, r.key, name, 0, (int64_t)size, mt, a, error); });\n'
    '    if (!aside_ok) {\n'
    '        f.close();\n')
sub('    Overlapped ov;\n'
    '    uint32_t   h  = 0;\n'
    '    const bool ok = put_bytes(*r.d, r.w.storage, r.key, name, (uint64_t)size.QuadPart,\n'
    '                              ((int64_t)mt.dwHighDateTime << 32) | mt.dwLowDateTime, c,\n'
    '                              [&](uint64_t at, uint8_t* to, uint32_t n) {\n'
    '                                  ov.o.Offset     = (DWORD)at;\n'
    '                                  ov.o.OffsetHigh = (DWORD)(at >> 32);\n'
    '                                  ::ResetEvent(ov.o.hEvent);\n'
    '                                  if (!::ReadFile(f, to, n, nullptr, &ov.o) && ::GetLastError() != ERROR_IO_PENDING)\n'
    '                                      return false;\n'
    '                                  ov.pending = true;\n'
    '                                  DWORD got  = 0;\n'
    '                                  return finish_io(f, ov, got) && got == n;\n'
    '                              },\n'
    '                              h, error,\n',
    '    uint32_t   h  = 0;\n'
    '    const bool ok = put_bytes(*r.d, r.w.storage, r.key, name, size, mt, c,\n'
    '                              [&](uint64_t at, uint8_t* to, uint32_t n) { return f.read_at(at, to, n); },\n'
    '                              h, error,\n')
sub('                              });\n'
    '    ::CloseHandle(f);\n'
    '    if (!settle_on(*r.d, a, ok) && !ok)\n',
    '                              });\n'
    '    f.close();\n'
    '    if (!settle_on(*r.d, a, ok) && !ok)\n')

# A temporary file (gone when closed): held as an os::File, read and written at a place.
sub('    const HANDLE  f       = (HANDLE)open_temp_file(L"fxm", &tmp_err);\n'
    '    if (f == INVALID_HANDLE_VALUE) {\n'
    '        error = L"The file\'s temporary copy could not be made: " + hr_text(HRESULT_FROM_WIN32(tmp_err));\n'
    '        return false;\n'
    '    }\n'
    '    auto at_offset = [](uint64_t at) {\n'
    '        OVERLAPPED o{};\n'
    '        o.Offset     = (DWORD)at;\n'
    '        o.OffsetHigh = (DWORD)(at >> 32);\n'
    '        return o;\n'
    '    };\n',
    '    os::File      f;\n'
    '    f.adopt(open_temp_file(L"fxm", &tmp_err));\n'
    '    if (!f.ok()) {\n'
    '        error = L"The file\'s temporary copy could not be made: " + sys::hr_text(sys::hr_of(tmp_err));\n'
    '        return false;\n'
    '    }\n')
sub('                            OVERLAPPED o = at_offset(at);\n'
    '                            DWORD      w = 0;\n'
    '                            return ::WriteFile(f, p, n, &w, &o) && w == n;\n',
    '                            uint32_t w = 0;\n'
    '                            return f.write_at(at, p, n, w) && w == n;\n')
sub('                           OVERLAPPED o = at_offset(at);\n'
    '                           DWORD      g = 0;\n'
    '                           return ::ReadFile(f, to, n, &g, &o) && g == n;\n',
    '                           uint32_t g = 0;\n'
    '                           return f.read_at(at, to, n, g) && g == n;\n')
sub('    ::CloseHandle(f);   // (deleted on close)\n', '    f.close();   // (deleted on close)\n')
sub('        if (spill_ != INVALID_HANDLE_VALUE)\n'
    '            ::CloseHandle(spill_);   // (deleted on close)\n',
    '        spill_.close();   // (deleted on close)\n')
sub('            if (spill_ == INVALID_HANDLE_VALUE) {\n'
    '                memcpy(to, whole_.data() + offset, want);\n',
    '            if (!spill_.ok()) {\n'
    '                memcpy(to, whole_.data() + offset, want);\n')
sub('            OVERLAPPED o{};\n'
    '            o.Offset     = (DWORD)offset;\n'
    '            o.OffsetHigh = (DWORD)(offset >> 32);\n'
    '            DWORD g      = 0;\n'
    '            if (want && !::ReadFile(spill_, to, want, &g, &o))\n'
    '                return false;\n',
    '            uint32_t g = 0;\n'
    '            if (want && !spill_.read_at(offset, to, want, g))\n'
    '                return false;\n')
sub('            spill_ = (HANDLE)open_temp_file(L"fxm");\n'
    '            if (spill_ == INVALID_HANDLE_VALUE)\n'
    '                return false;\n',
    '            spill_.adopt(open_temp_file(L"fxm"));\n'
    '            if (!spill_.ok())\n'
    '                return false;\n')
sub('                if (spill_ == INVALID_HANDLE_VALUE)\n'
    '                    whole_.insert(whole_.end(), p, p + k);\n'
    '                else {\n'
    '                    DWORD w = 0;\n'
    '                    if (!::WriteFile(spill_, p, k, &w, nullptr) || w != k)\n'
    '                        return wrote = false;\n'
    '                }\n',
    '                if (!spill_.ok())\n'
    '                    whole_.insert(whole_.end(), p, p + k);\n'
    '                else if (!spill_.write(p, k))\n'
    '                    return wrote = false;\n')
sub('    HANDLE               spill_   = INVALID_HANDLE_VALUE;\n', '    os::File             spill_;\n')

# An entry's attributes by the helper's names.
sub('FILE_ATTRIBUTE_DIRECTORY', 'os::kAttrDir', 3)
sub('FILE_ATTRIBUTE_NORMAL', 'os::kAttrNormal')
sub('FILE_ATTRIBUTE_READONLY', 'os::kAttrReadOnly', 2)
sub('FILE_ATTRIBUTE_HIDDEN', 'os::kAttrHidden')

# What the device answered, in words: the response's own text() (src/mtp_transport.h).
sub('// ---- the cache ----------------------------------------------------------------------------\n',
    '} // namespace\n'
    '\n'
    'std::wstring sys::Resp::text() const { return !sys::ok(hr) ? sys::hr_text(hr) : resp_text(code); }\n'
    '\n'
    'namespace {\n'
    '\n'
    '// ---- the cache ----------------------------------------------------------------------------\n')

io.open(path, 'w', encoding='utf-8', newline='').write(eol.join(L))

# ---- the Windows file ------------------------------------------------------------------

# The raw commands as they were, speaking to a link in place of the engine's device.
raw = raw[next(i for i, x in enumerate(raw) if x.startswith('IPortableDeviceValues* values()')):]
raw = trimmed(raw)
raw = swap(raw, 'HRESULT send(Dev& d, IPortableDeviceValues* in, IPortableDeviceValues** out)', 'HRESULT send(Link* d, IPortableDeviceValues* in, IPortableDeviceValues** out)')
raw = swap(raw, '    if (!d.dev || !in)', '    if (!d || !d->dev || !in)')
raw = swap(raw, '        hr = d.dev->SendCommand(0, in, out);', '        hr = d->dev->SendCommand(0, in, out);')
raw = swap(raw, '        if (hr != HRESULT_FROM_WIN32(ERROR_BUSY) || attempt >= 10 || d.gone)',
           '        if (hr != HRESULT_FROM_WIN32(ERROR_BUSY) || attempt >= 10 || (d->gone && d->gone->load()))')
raw = swap(raw, 'Resp cmd(Dev& d, uint16_t op, const std::vector<uint32_t>& params = {})', 'Resp cmd(Link* d, uint16_t op, const std::vector<uint32_t>& params)')
raw = swap(raw, 'Resp end_transfer(Dev& d, const wchar_t* context)', 'Resp end_transfer(Link* d, const wchar_t* context)')
raw = swap(raw,
           'Resp cmd_read(Dev& d, uint16_t op, const std::vector<uint32_t>& params,\n'
           '              const std::function<bool(const uint8_t*, uint32_t)>& sink, uint32_t piece = 4u << 20, bool whole = true,\n'
           '              uint64_t* announced = nullptr)',
           'Resp cmd_read(Link* d, uint16_t op, const std::vector<uint32_t>& params,\n'
           '              const std::function<bool(const uint8_t*, uint32_t)>& sink, uint32_t piece, bool whole, uint64_t* announced)')
raw = swap(raw, '        if (d.zeros.size() < ask)\n            d.zeros.assign(ask, 0);',
           '        if (d->zeros.size() < ask)\n            d->zeros.assign(ask, 0);')
raw = swap(raw, '        rin->SetBufferValue(kData, d.zeros.data(), ask);', '        rin->SetBufferValue(kData, d->zeros.data(), ask);')
# (The end_transfer / cmd / send helpers are the file's own: unnamed namespace; the three the header names are not.)
raw_write = trimmed(raw_write)
raw_write = swap(raw_write,
                 'Resp cmd_write(Dev& d, uint16_t op, const std::vector<uint32_t>& params, uint64_t total,\n'
                 '               const std::function<bool(uint8_t*, uint32_t)>& source, uint32_t piece = 4u << 20)',
                 'Resp cmd_write(Link* d, uint16_t op, const std::vector<uint32_t>& params, uint64_t total,\n'
                 '               const std::function<bool(uint8_t*, uint32_t)>& source, uint32_t piece)')

hr_text = trimmed(hr_text)
hr_text = swap(hr_text, 'std::wstring hr_text(HRESULT hr)', 'PathStr hr_text(Hr hr)')

sink = trimmed(sink)
sink = swap(sink, '    explicit EventSink(std::weak_ptr<Dev> d) : d_(std::move(d)) {}',
            '    explicit EventSink(std::function<void(Event, const PathStr&, const PathStr&)> told) : told_(std::move(told)) {}')
sink = swap(sink,
            '        auto d = d_.lock();\n'
            '        if (!d || !v)\n'
            '            return S_OK;',
            '        if (!v)\n'
            '            return S_OK;')
sink = swap(sink, "        on_event(d, what, id ? id : L\"\", parent ? parent : L\"\");",
            "        told_(what == WPD_EVENT_DEVICE_REMOVED   ? Event::DeviceGone\n"
            "              : what == WPD_EVENT_OBJECT_ADDED   ? Event::Added\n"
            "              : what == WPD_EVENT_OBJECT_REMOVED ? Event::Removed\n"
            "              : what == WPD_EVENT_OBJECT_UPDATED ? Event::Updated\n"
            "                                                 : Event::Other,\n"
            "              id ? id : L\"\", parent ? parent : L\"\");")
sink = swap(sink, '    std::weak_ptr<Dev> d_;', '    std::function<void(Event, const PathStr&, const PathStr&)> told_;')

# open(): the first half of the engine's open_device(), as it was.
opening = trimmed(opening)
opening = swap(opening, '    HRESULT hr = ::CoCreateInstance(CLSID_PortableDeviceFTM, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d.dev));\n'
                        '    if (FAILED(hr) || !d.dev)\n'
                        '        return false;',
               '    IPortableDevice* dev = nullptr;\n'
               '    HRESULT hr = ::CoCreateInstance(CLSID_PortableDeviceFTM, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dev));\n'
               '    if (FAILED(hr) || !dev)\n'
               '        return nullptr;')
opening = swap(opening, 'hr = d.dev->Open(d.pnp.c_str(), client);', 'hr = dev->Open(id.c_str(), client);', 2)
opening = swap(opening, '    if (FAILED(hr)) {\n        release(d.dev);\n        return false;\n    }',
               '    if (FAILED(hr)) {\n        release(dev);\n        return nullptr;\n    }')
opening = swap(opening, '    if (SUCCEEDED(d.dev->Content(&content))', '    if (SUCCEEDED(dev->Content(&content))')
opening = swap(opening, '        d.dev->Close();\n        release(d.dev);\n        return false;\n    }',
               '        dev->Close();\n        release(dev);\n        return nullptr;\n    }')

listing = trimmed(listing)
listing = swap(listing, '        return;\n    mgr->RefreshDeviceList();', '        return false;\n    mgr->RefreshDeviceList();')
listing = swap(listing, '    std::vector<std::wstring> now;\n', '')
listing = swap(listing, '    if (!listed)\n        return;', '    return listed;')

overlapped = trimmed(overlapped)

win = r'''// Phones and cameras through Windows Portable Devices -- see src/mtp_transport.h.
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

@KEYS@
template <class T> void release(T*& p)
{
    if (p) {
        p->Release();
        p = nullptr;
    }
}

} // namespace

Hr hr_of(uint32_t error) { return HRESULT_FROM_WIN32(error); }

@HRTEXT@

void thread_begin() { ::CoInitializeEx(nullptr, COINIT_MULTITHREADED); }
void thread_end() { ::CoUninitialize(); }

// ---- raw commands (on the device's thread) -------------------------------------------------

namespace {

@RAW_HEAD@

} // namespace

@RAW_CMD@

namespace {

@RAW_END@

} // namespace

@RAW_READ@

@RAW_WRITE@

// ---- events -------------------------------------------------------------------------------

namespace {

@SINK@

@STRING_PROP@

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
@OPENING@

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
@LISTING@
}

// ---- this computer's side of a transfer ---------------------------------------------------

namespace {

@OVERLAPPED@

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
'''


def part(lines, frm, until=None):
    a = next(i for i, x in enumerate(lines) if re.search(frm, x))
    b = len(lines) if until is None else next(i for i in range(a + 1, len(lines)) if re.search(until, lines[i]))
    return trimmed(lines[a:b])


# (The comment over cmd_read is in the header; here the function alone.)
raw_head = part(raw, r'^IPortableDeviceValues\* values\(\)', r'^Resp cmd\(Link\* d')
raw_cmd = part(raw, r'^Resp cmd\(Link\* d', r'^Resp end_transfer\(')
raw_end = part(raw, r'^Resp end_transfer\(', r'^// An operation with data coming from the device')
raw_read = part(raw, r'^Resp cmd_read\(Link\* d')
raw_wr = part(raw_write, r'^Resp cmd_write\(Link\* d')
keys = trimmed(keys)
fill = {
    '@KEYS@': keys + [''],
    '@HRTEXT@': hr_text,
    '@RAW_HEAD@': raw_head,
    '@RAW_CMD@': raw_cmd,
    '@RAW_END@': raw_end,
    '@RAW_READ@': raw_read,
    '@RAW_WRITE@': raw_wr,
    '@SINK@': sink,
    '@STRING_PROP@': trimmed(string_prop),
    '@OPENING@': opening,
    '@LISTING@': listing,
    '@OVERLAPPED@': overlapped,
}
out = []
for line in win.split('\n'):
    out.extend(fill[line] if line in fill else [line])
io.open(os.path.join(filo, 'src', 'win', 'mtp_wpd.cpp'), 'w', encoding='utf-8', newline='').write(eol.join(out))
print('src/mtp.cpp and src/win/mtp_wpd.cpp written')

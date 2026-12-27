// What the phone and camera engine (src/mtp.cpp: the protocol, what is kept of
// a device, its queue, the transfers, the items set aside) asks of the system:
// which devices are there, one of them opened, an MTP operation sent to it --
// with data coming or going -- and its events. One implementation per system:
// src/win/mtp_wpd.cpp speaks through Windows Portable Devices (the stock
// driver's MTP extension commands), the code the engine had, moved;
// src/posix/mtp_usb.cpp speaks MTP over the USB cable itself, where the
// system has no driver for it (Linux, macOS).
//
// A device is spoken to from one thread only, the engine's thread for it
// (thread_begin() first on it, thread_end() last); the list of devices is
// asked from the engine's manager thread, the same way.
//
// Errors are an HRESULT's number here too (as src/fastops_os.h): what the
// Windows driver answers, kept as it is; another transport makes them with
// hr_of().
#pragma once

#include "src/mtp.h"
#include "src/os.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

namespace fx {
namespace mtp {

// MTP's response codes (the ones the engine tells apart).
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

// FILO_MTP_TRACE=1: what the engine does, on stderr (src/mtp.cpp).
bool trace_on();

namespace sys {

using Hr = int32_t;   // an HRESULT
const Hr kOk           = 0;
const Hr kFail         = (Hr)0x80004005u;   // E_FAIL
const Hr kBadArg       = (Hr)0x80070057u;   // E_INVALIDARG
const Hr kNotSupported = (Hr)0x80070032u;   // ERROR_NOT_SUPPORTED, as an HRESULT
inline bool ok(Hr hr) { return hr >= 0; }
// A system error (os::err, os::last_error()) as an Hr; what an Hr says, in words.
Hr      hr_of(uint32_t error);
PathStr hr_text(Hr hr);

// What came back of one operation: whether it reached the device at all (hr),
// and the device's own answer.
struct Resp
{
    Hr                    hr   = kFail;
    uint32_t              code = 0;
    std::vector<uint32_t> params;
    bool    ok() const { return sys::ok(hr) && code == RespOK; }
    PathStr text() const;   // (src/mtp.cpp: the device's answers in words)
};

// The calling thread made ready to speak to devices, and done with it.
void thread_begin();
void thread_end();

// The ids of the devices there are now, as open() takes them. False when the
// list could not be had (then nothing is known: not "none").
bool list_devices(std::vector<PathStr>& ids);

// A device opened.
struct Link;
// What the system itself knows of it ("" for what it does not).
struct Facts
{
    PathStr serial, friendly, manufacturer, model;
    Kind    kind = Kind::Other;
    // Why it cannot be spoken to though it is there (another program holds
    // it): shown with the device, which then answers no operation. "" as a rule.
    PathStr note;
    // ...and what holds it can be asked to let go: let_take() does, once the
    // user has said yes (src/mtp.h take()).
    bool    askable = false;
};
// Opens device `id` and says what it is. nullptr: it could not be opened, or
// (`not_ours`) it speaks neither MTP nor PTP. `gone` is the engine's word that
// the device left: an operation the driver says to try again is not, then.
Link* open(const PathStr& id, const std::atomic<bool>* gone, Facts& facts, bool& not_ours);
// Its events no longer told, the device closed, `link` nullptr after.
void  close(Link*& link);
// Device `id`, shown as held and askable: what holds it is asked to let go,
// and the device is opened again. (Nothing where no device is ever held.)
void  let_take(const PathStr& id);

// The device's events: something of it added, removed or changed -- `id` the
// item as the system names it ("o<hex handle>" an object, "s<hex>" a storage),
// `parent` its folder the same way -- or the device itself gone. Called on a
// thread of the system's own, until close().
enum class Event { Other, Added, Removed, Updated, DeviceGone };
void listen(Link* link, std::function<void(Event what, const PathStr& id, const PathStr& parent)> told);

// One operation without data.
Resp cmd(Link* link, uint16_t op, const std::vector<uint32_t>& params);
// An operation with data coming from the device: `sink` gets it piece by
// piece (return false to stop taking it: the rest is still read, unkept).
// `piece`: how much one read call asks for. `whole`: less than the total the
// device announced is a failure (RespIncompleteXfer) -- a part read
// (GetPartialObject) may end short, and its caller sees how much came.
Resp cmd_read(Link* link, uint16_t op, const std::vector<uint32_t>& params,
              const std::function<bool(const uint8_t*, uint32_t)>& sink, uint32_t piece, bool whole, uint64_t* announced);
// An operation with `total` bytes going to the device: `source` fills each
// piece (false: stop; the transfer is then ended short and fails).
Resp cmd_write(Link* link, uint16_t op, const std::vector<uint32_t>& params, uint64_t total,
               const std::function<bool(uint8_t*, uint32_t)>& source, uint32_t piece);

// ---- this computer's side of a transfer --------------------------------------------
// A file a download writes or an upload reads, a piece at a place of the
// caller's choosing, each call waited for. A failure leaves os::last_error().
class DiskFile
{
public:
    DiskFile() = default;
    ~DiskFile() { close(); }
    DiskFile(const DiskFile&)            = delete;
    DiskFile& operator=(const DiskFile&) = delete;

    // Made, or emptied when it is there, to be written front to back; hidden
    // while it comes. reserve(): its whole size at once, not grown at each piece.
    bool create(const PathStr& path);
    void reserve(uint64_t size);
    // One that is there, to be read front to back; its size and date written
    // (FILETIME ticks).
    bool open(const PathStr& path);
    void info(uint64_t& size, int64_t& mtime) const;
    // All of `n` bytes at `at`, or false.
    bool write_at(uint64_t at, const uint8_t* p, uint32_t n);
    bool read_at(uint64_t at, uint8_t* to, uint32_t n);
    void set_mtime(int64_t ticks);
    void close();

private:
    struct State;
    State* s_ = nullptr;
};

} // namespace sys
} // namespace mtp
} // namespace fx

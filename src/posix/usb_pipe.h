// A phone or camera on the USB, as src/posix/mtp_usb.cpp (the MTP transport
// where the system has no MTP of its own: src/mtp_transport.h) asks for it:
// which devices carry an MTP or PTP interface, one of them taken -- its two
// bulk pipes, its interrupt pipe, a class request to the interface -- and a
// word when one comes or goes. One implementation a system, each by the
// system's own calls and no library: src/linux/usb_linux.cpp (usbfs),
// src/mac/usb_mac.cpp (IOKit).
//
// A device taken is taken from every other program: there is one claim to an
// interface. Where the desktop has its own phone mount, open() can ask it to
// let go (the user is asked before: src/mtp.h take()), and says who holds the
// device when it cannot be had.
#pragma once

#include "src/os.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

namespace fx {
namespace mtp {
namespace usb {

// One device with such an interface.
struct Found
{
    PathStr  id;               // as open() takes it: the device's while it stays plugged in
    PathStr  manufacturer, product, serial;   // its own strings, "" for one it has not
    uint16_t vendor = 0, model = 0;
    bool     still_image = false;   // the interface is the still image class's (PTP: a camera, or a phone as one)
    bool     named_mtp   = false;   // the interface calls itself "MTP"
};
// The devices there are now. False when they could not be listed at all.
bool list(std::vector<Found>& out);

// What a transfer answers when it moved nothing: (the bytes moved otherwise, 0 too).
enum : int
{
    kTimeout = -1,   // nothing came in the time given (nothing is lost: ask again)
    kStall   = -2,   // the pipe is halted: clear it
    kGone    = -3,   // the device left
    kError   = -4,
};

class Pipe
{
public:
    virtual ~Pipe() = default;
    // `n` bytes to the device; (n 0: an empty packet, which ends a transfer
    // whose last packet was a full one).
    virtual int out(const uint8_t* p, uint32_t n, int ms) = 0;
    // Up to `n` bytes from it (a multiple of packet_in()): what one transfer
    // of the device's brought -- it ends at a packet that is not full.
    virtual int in(uint8_t* to, uint32_t n, int ms) = 0;
    // The same from the interrupt pipe (the device's events). Called from a
    // thread of its own, beside in() and out(); stop_event() makes a call in
    // hand return (kError) where a time alone would not.
    virtual int  event(uint8_t* to, uint32_t n, int ms) = 0;
    virtual void stop_event() {}
    // A class request to the interface (bmRequestType 0x21 with `n` bytes
    // going, 0xA1 with up to `n` coming): the bytes moved, or one of the above.
    virtual int control(uint8_t type, uint8_t request, uint16_t value, uint8_t* data, uint16_t n, int ms) = 0;
    // A halted pipe made to go again.
    virtual void clear_in()  = 0;
    virtual void clear_out() = 0;
    // The size of a full packet each way; the most one in() or out() moves;
    // and how long one in() may wait before it is asked again (a wait given
    // up costs something here and nothing there).
    virtual uint32_t packet_in() const  = 0;
    virtual uint32_t packet_out() const = 0;
    virtual uint32_t most() const       = 0;
    virtual int      patience() const   = 0;
};

// Why a device could not be taken.
enum class Why
{
    None,
    Held,     // another program has it, and did not let go
    Denied,   // this user may not open it
    Gone,     // it is not there (any more)
    Failed,
};
// Takes device `id`. `ask`: what holds it is asked to let go first (the
// desktop's own phone mount is ejected) -- only ever with the user's yes.
// nullptr: `why`, and `said` for the user when it is Held or Denied;
// `can_ask`: it is held by something `ask` could move.
Pipe* open(const PathStr& id, bool ask, Why& why, PathStr& said, bool& can_ask);

// `changed` is called (any thread) whenever a device may have come or gone,
// from now on. Called once.
void watch(std::function<void()> changed);

} // namespace usb
} // namespace mtp
} // namespace fx

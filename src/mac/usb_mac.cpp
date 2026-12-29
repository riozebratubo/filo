// A phone's or camera's USB interface on macOS (src/posix/usb_pipe.h), through
// IOKit's USB family and no library: what is plugged in is read from the I/O
// registry (each interface's class and name, its device's strings), the
// interface is opened by its user client (IOUSBInterfaceInterface: its pipes
// read and written with a time limit), and a device coming or going is told
// by the registry's notices.
//
// macOS has no MTP of its own, so nothing holds a phone as a rule. A camera --
// and a phone set to hand over its pictures as one -- is taken by the
// system's picture programs as it is plugged in (Image Capture's helper, the
// Photos library), and another MTP program (Android File Transfer) holds a
// phone while it runs: the interface is then asked for all the same (a seize,
// which a holder may answer), and said to be held when it is not given.
#include "src/posix/usb_pipe.h"
#include "src/work.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>
#include <unistd.h>

namespace fx {
namespace mtp {
namespace usb {

namespace {

const char* const kInterfaceClass = "IOUSBHostInterface";

// ---- the registry's properties ----------------------------------------------------

// A number an interface's entry has itself.
bool number_of(io_registry_entry_t entry, CFStringRef key, long& out)
{
    CFTypeRef v = IORegistryEntryCreateCFProperty(entry, key, kCFAllocatorDefault, 0);
    if (!v)
        return false;
    const bool ok = CFGetTypeID(v) == CFNumberGetTypeID() && CFNumberGetValue((CFNumberRef)v, kCFNumberLongType, &out);
    CFRelease(v);
    return ok;
}

std::string text_of(CFTypeRef v)
{
    std::string out;
    if (v && CFGetTypeID(v) == CFStringGetTypeID()) {
        char buf[512];
        if (CFStringGetCString((CFStringRef)v, buf, sizeof buf, kCFStringEncodingUTF8))
            out = buf;
    }
    if (v)
        CFRelease(v);
    while (!out.empty() && (out.back() == ' ' || out.back() == '\0'))
        out.pop_back();
    return out;
}

// A text of the entry or, failing that, of what it is part of (the device).
std::string text_up(io_registry_entry_t entry, CFStringRef key)
{
    return text_of(IORegistryEntrySearchCFProperty(entry, kIOServicePlane, key, kCFAllocatorDefault,
                                                   kIORegistryIterateRecursively | kIORegistryIterateParents));
}

long number_up(io_registry_entry_t entry, CFStringRef key)
{
    long      out = 0;
    CFTypeRef v   = IORegistryEntrySearchCFProperty(entry, kIOServicePlane, key, kCFAllocatorDefault,
                                                    kIORegistryIterateRecursively | kIORegistryIterateParents);
    if (v) {
        if (CFGetTypeID(v) == CFNumberGetTypeID())
            CFNumberGetValue((CFNumberRef)v, kCFNumberLongType, &out);
        CFRelease(v);
    }
    return out;
}

// One interface's entry as a device Filo takes; false for any other interface.
bool found_of(io_service_t itf, Found& f)
{
    long cls = 0, sub = 0, proto = 0;
    if (!number_of(itf, CFSTR("bInterfaceClass"), cls))
        return false;
    number_of(itf, CFSTR("bInterfaceSubClass"), sub);
    number_of(itf, CFSTR("bInterfaceProtocol"), proto);
    // (The interface's own name, where it has one: an entry's "kUSBString".)
    const std::string label = text_of(IORegistryEntryCreateCFProperty(itf, CFSTR("kUSBString"), kCFAllocatorDefault, 0));
    f.still_image = cls == 6 && sub == 1 && proto == 1;
    f.named_mtp   = label.find("MTP") != std::string::npos || label.find("mtp") != std::string::npos;
    if (!f.still_image && !f.named_mtp)
        return false;
    uint64_t entry = 0;
    if (IORegistryEntryGetRegistryEntryID(itf, &entry) != KERN_SUCCESS)
        return false;
    char buf[40];
    snprintf(buf, sizeof buf, "usb:%llx", (unsigned long long)entry);
    f.id           = buf;   // (an entry's number is never given twice: plugged in again, it is another)
    f.manufacturer = text_up(itf, CFSTR("USB Vendor Name"));
    f.product      = text_up(itf, CFSTR("USB Product Name"));
    f.serial       = text_up(itf, CFSTR("USB Serial Number"));
    f.vendor       = (uint16_t)number_up(itf, CFSTR("idVendor"));
    f.model        = (uint16_t)number_up(itf, CFSTR("idProduct"));
    return true;
}

// ---- a device taken ------------------------------------------------------------------

int result_of(IOReturn r)
{
    if (r == kIOUSBTransactionTimeout || r == kIOReturnTimeout)
        return kTimeout;
    if (r == kIOUSBPipeStalled)
        return kStall;
    if (r == kIOReturnNoDevice || r == kIOReturnNotResponding || r == kIOReturnNotOpen || r == kIOReturnNotAttached)
        return kGone;
    return kError;
}

class IoKitPipe final : public Pipe
{
public:
    explicit IoKitPipe(IOUSBInterfaceInterface300** itf) : itf_(itf) {}
    ~IoKitPipe() override
    {
        (*itf_)->USBInterfaceClose(itf_);
        (*itf_)->Release(itf_);
    }

    // The interface's pipes found: false when it has not the two bulk ones.
    bool find_pipes()
    {
        UInt8 count = 0;
        if ((*itf_)->GetNumEndpoints(itf_, &count) != kIOReturnSuccess)
            return false;
        for (UInt8 ref = 1; ref <= count; ++ref) {
            UInt8  direction = 0, number = 0, type = 0, interval = 0;
            UInt16 packet = 0;
            if ((*itf_)->GetPipeProperties(itf_, ref, &direction, &number, &type, &packet, &interval) != kIOReturnSuccess)
                continue;
            if (type == kUSBBulk && direction == kUSBIn && !in_)
                in_ = ref, pin_ = packet ? packet : 512;
            else if (type == kUSBBulk && direction == kUSBOut && !out_)
                out_ = ref, pout_ = packet ? packet : 512;
            else if (type == kUSBInterrupt && direction == kUSBIn && !irq_)
                irq_ = ref, pirq_ = packet ? packet : 64;
        }
        return in_ && out_;
    }

    int out(const uint8_t* p, uint32_t n, int ms) override
    {
        uint8_t        none = 0;
        const IOReturn r    = (*itf_)->WritePipeTO(itf_, out_, n ? (void*)p : (void*)&none, n, (UInt32)ms, (UInt32)ms);
        if (r == kIOReturnSuccess)
            return (int)n;
        if (r == kIOUSBTransactionTimeout)
            (*itf_)->ClearPipeStallBothEnds(itf_, out_);   // (a transfer given up leaves the pipe stopped here)
        return result_of(r);
    }

    int in(uint8_t* to, uint32_t n, int ms) override
    {
        UInt32         size = n;
        const IOReturn r    = (*itf_)->ReadPipeTO(itf_, in_, to, &size, (UInt32)ms, (UInt32)ms);
        if (r == kIOReturnSuccess)
            return (int)size;
        if (r == kIOUSBTransactionTimeout)
            (*itf_)->ClearPipeStallBothEnds(itf_, in_);
        return result_of(r);
    }

    // (An interrupt pipe takes no time limit: the read waits until an event
    // comes, the device goes, or stop_event() gives it up.)
    int event(uint8_t* to, uint32_t n, int ms) override
    {
        if (!irq_ || n < pirq_ || stopped_) {
            ::usleep((useconds_t)ms * 1000);
            return kTimeout;
        }
        UInt32         size = n / pirq_ * pirq_;
        const IOReturn r    = (*itf_)->ReadPipe(itf_, irq_, to, &size);
        if (r == kIOReturnSuccess)
            return (int)size;
        if (r == kIOReturnAborted)
            return kError;
        if (r == kIOUSBPipeStalled)
            (*itf_)->ClearPipeStallBothEnds(itf_, irq_);
        return result_of(r);
    }
    void stop_event() override
    {
        stopped_ = true;
        if (irq_)
            (*itf_)->AbortPipe(itf_, irq_);
    }

    int control(uint8_t type, uint8_t request, uint16_t value, uint8_t* data, uint16_t n, int ms) override
    {
        UInt8 number = 0;
        (*itf_)->GetInterfaceNumber(itf_, &number);
        IOUSBDevRequestTO req{};
        req.bmRequestType     = type;
        req.bRequest          = request;
        req.wValue            = value;
        req.wIndex            = number;
        req.wLength           = n;
        req.pData             = data;
        req.noDataTimeout     = (UInt32)ms;
        req.completionTimeout = (UInt32)ms;
        const IOReturn r = (*itf_)->ControlRequestTO(itf_, 0, &req);
        return r == kIOReturnSuccess ? (int)req.wLenDone : result_of(r);
    }

    void clear_in() override { (*itf_)->ClearPipeStallBothEnds(itf_, in_); }
    void clear_out() override { (*itf_)->ClearPipeStallBothEnds(itf_, out_); }

    uint32_t packet_in() const override { return pin_; }
    uint32_t packet_out() const override { return pout_; }
    uint32_t most() const override { return 1u << 20; }
    // (A wait given up stops the pipe and clears it at both ends: not often.)
    int patience() const override { return 30000; }

private:
    IOUSBInterfaceInterface300** itf_;
    UInt8                        in_ = 0, out_ = 0, irq_ = 0;   // pipe references (1...)
    uint32_t                     pin_ = 512, pout_ = 512, pirq_ = 64;
    std::atomic<bool>            stopped_{ false };
};

io_service_t service_of(const PathStr& id)
{
    if (id.compare(0, 4, "usb:") != 0)
        return IO_OBJECT_NULL;
    const uint64_t entry = strtoull(id.c_str() + 4, nullptr, 16);
    return IOServiceGetMatchingService(kIOMainPortDefault, IORegistryEntryIDMatching(entry));
}

void drain(io_iterator_t it)
{
    while (io_object_t o = IOIteratorNext(it))
        IOObjectRelease(o);
}

} // namespace

bool list(std::vector<Found>& out)
{
    out.clear();
    io_iterator_t it = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching(kInterfaceClass), &it) != KERN_SUCCESS)
        return false;
    while (io_service_t itf = IOIteratorNext(it)) {
        Found f;
        if (found_of(itf, f)) {
            // One interface a device (the first that fits).
            bool have = false;
            for (const Found& o : out)
                have = have || (o.vendor == f.vendor && o.model == f.model && o.serial == f.serial && !f.serial.empty());
            if (!have)
                out.push_back(f);
        }
        IOObjectRelease(itf);
    }
    IOObjectRelease(it);
    return true;
}

Pipe* open(const PathStr& id, bool ask, Why& why, PathStr& said, bool& can_ask)
{
    why = Why::Gone;
    said.clear();
    can_ask = false;
    const io_service_t service = service_of(id);
    if (!service)
        return nullptr;
    IOCFPlugInInterface** plug  = nullptr;
    SInt32                score = 0;
    const kern_return_t   made  = IOCreatePlugInInterfaceForService(service, kIOUSBInterfaceUserClientTypeID,
                                                                    kIOCFPlugInInterfaceID, &plug, &score);
    IOObjectRelease(service);
    if (made != KERN_SUCCESS || !plug) {
        why = Why::Failed;
        return nullptr;
    }
    IOUSBInterfaceInterface300** itf = nullptr;
    (*plug)->QueryInterface(plug, CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID300), (LPVOID*)&itf);
    (*plug)->Release(plug);
    if (!itf) {
        why = Why::Failed;
        return nullptr;
    }
    IOReturn r = (*itf)->USBInterfaceOpen(itf);
    if (r == kIOReturnExclusiveAccess && ask)
        r = (*itf)->USBInterfaceOpenSeize(itf);
    if (r != kIOReturnSuccess) {
        if (r == kIOReturnExclusiveAccess) {
            why     = Why::Held;
            can_ask = !ask;   // (a seize not tried yet; one that was refused is not offered again)
            said = "Another program is using this device (Image Capture, Photos or Android File Transfer, as a rule). "
                   "Quit it, or plug the device in again with it closed: Filo takes the device then";
        } else if (r == kIOReturnNotPermitted || r == kIOReturnNotPrivileged) {
            why  = Why::Denied;
            said = "macOS does not let Filo open this device";
        } else
            why = r == kIOReturnNoDevice ? Why::Gone : Why::Failed;
        (*itf)->Release(itf);
        return nullptr;
    }
    IoKitPipe* pipe = new IoKitPipe(itf);   // (closes and releases it)
    if (!pipe->find_pipes()) {
        delete pipe;
        why = Why::Failed;
        return nullptr;
    }
    why = Why::None;
    return pipe;
}

void watch(std::function<void()> changed)
{
    work::run("usb_mac: watch", [changed = std::move(changed)] {
        static std::function<void()> told;
        told = changed;
        IONotificationPortRef port = IONotificationPortCreate(kIOMainPortDefault);
        if (!port)
            return;
        CFRunLoopAddSource(CFRunLoopGetCurrent(), IONotificationPortGetRunLoopSource(port), kCFRunLoopDefaultMode);
        const IOServiceMatchingCallback on = [](void*, io_iterator_t it) {
            drain(it);   // (read to its end, or it tells nothing more)
            if (told)
                told();
        };
        io_iterator_t came = IO_OBJECT_NULL, went = IO_OBJECT_NULL;
        if (IOServiceAddMatchingNotification(port, kIOFirstMatchNotification, IOServiceMatching(kInterfaceClass), on, nullptr,
                                             &came) == KERN_SUCCESS)
            drain(came);
        if (IOServiceAddMatchingNotification(port, kIOTerminatedNotification, IOServiceMatching(kInterfaceClass), on, nullptr,
                                             &went) == KERN_SUCCESS)
            drain(went);
        CFRunLoopRun();
    });
}

} // namespace usb
} // namespace mtp
} // namespace fx

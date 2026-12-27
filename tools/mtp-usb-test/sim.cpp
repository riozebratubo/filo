// A phone made of code, behind src/posix/usb_pipe.h: what Filo's MTP-over-USB
// layer (src/posix/mtp_usb.cpp) speaks to when no cable is there -- so that
// layer, and the engine over it, can be run on any system (tools/mtp-usb-test
// builds them on Windows, where the real pipes are Linux's and macOS's).
//
// It answers as a device does on the wire: containers on two bulk pipes cut
// into packets, a transfer ended by a packet that is not full (an empty one
// after a full last packet), events on an interrupt pipe. And it checks what
// it is sent the same way: a command that is not one, data that is not whole
// packets, an empty packet missing or a transaction number that is not the
// next is a "SIM VIOLATION" line on stderr.
//
// FILO_SIM sets how it behaves, "key=value" with commas between:
//   packet=512     the bulk pipes' packet size (64, 512, 1024)
//   most=65536     the most one transfer moves
//   android=1      0: a camera -- whole objects only, no Android operations
//   split=1        a data header goes in a packet of its own
//   nozlp=1        no empty packet after data that fills its last packet
//   biglen=1       GetObject announces "to the last packet" (as past 4 GB)
//   open=1         a session is found open (left by another program)
//   held=2         the first two tries to take it find it held
//   askable=1      held by the desktop until it is asked to let go
//   stall=1        the storage is full: a SendObject's data halts the pipe
//
// What it holds at the start: DCIM\Camera (two pictures), Download (files
// whose data fills its last packet exactly, and a longer one), Notes (a name
// past ASCII), Android\data (refused).

#include "src/posix/usb_pipe.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace fx {
namespace mtp {
namespace usb {

namespace {

int knob(const char* name, int otherwise)
{
    const char* all = std::getenv("FILO_SIM");
    if (!all)
        return otherwise;
    const std::string s = std::string(",") + all + ",", key = std::string(",") + name + "=";
    const size_t      at = s.find(key);
    return at == std::string::npos ? otherwise : std::atoi(s.c_str() + at + key.size());
}

uint16_t get16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

struct Bytes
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
    void u64(uint64_t v)
    {
        u32((uint32_t)v);
        u32((uint32_t)(v >> 32));
    }
    void str(const std::u16string& s)
    {
        if (s.empty()) {
            u8(0);
            return;
        }
        u8((uint8_t)(s.size() + 1));
        for (char16_t c : s)
            u16((uint16_t)c);
        u16(0);
    }
    void a16(const std::vector<uint16_t>& v)
    {
        u32((uint32_t)v.size());
        for (uint16_t x : v)
            u16(x);
    }
    void a32(const std::vector<uint32_t>& v)
    {
        u32((uint32_t)v.size());
        for (uint32_t x : v)
            u32(x);
    }
};

struct Reader
{
    const std::vector<uint8_t>& b;
    size_t                      at = 0;
    explicit Reader(const std::vector<uint8_t>& bytes) : b(bytes) {}
    uint16_t u16()
    {
        if (at + 2 > b.size())
            return 0;
        at += 2;
        return get16(b.data() + at - 2);
    }
    uint32_t u32()
    {
        if (at + 4 > b.size())
            return 0;
        at += 4;
        return get32(b.data() + at - 4);
    }
    std::u16string str()
    {
        std::u16string s;
        if (at >= b.size())
            return s;
        const uint8_t n = b[at++];
        for (uint8_t i = 0; i < n && at + 2 <= b.size(); ++i, at += 2)
            if (get16(b.data() + at))
                s += (char16_t)get16(b.data() + at);
        return s;
    }
};

enum : uint16_t
{
    Ok = 0x2001, GeneralError = 0x2002, SessionNotOpen = 0x2003, NotSupported = 0x2005, InvalidHandle = 0x2009,
    StoreFull = 0x200C, AccessDenied = 0x200F, NoThumbnail = 0x2010, InvalidParent = 0x201A, SessionAlreadyOpen = 0x201E,
};
const uint32_t kStorage = 0x00010001, kRoot = 0xFFFFFFFF;

struct Obj
{
    uint32_t             parent = 0;   // 0: at the storage's top
    bool                 dir    = false;
    std::u16string       name, modified;
    std::vector<uint8_t> data;
    bool                 refused = false;   // its items are not listed (Android\data)
};

class Phone final : public Pipe
{
public:
    Phone()
    {
        packet_  = (uint32_t)knob("packet", 512);
        most_    = (uint32_t)knob("most", 1 << 16) / packet_ * packet_;
        android_ = knob("android", 1) != 0;
        split_   = knob("split", 0) != 0;
        nozlp_   = knob("nozlp", 0) != 0;
        biglen_  = knob("biglen", 0) != 0;
        session_ = knob("open", 0) != 0;
        stall_   = knob("stall", 0) != 0;
        const uint32_t dcim = add(0, u"DCIM", true), camera = add(dcim, u"Camera", true);
        add(camera, u"IMG_0001.jpg", false, 3000, 11);
        add(camera, u"IMG_0002.jpg", false, 70000, 12);
        const uint32_t down = add(0, u"Download", true);
        // (With their 12-byte header these fill their last packet, at every packet size.)
        add(down, u"a exact.bin", false, 1024 - 12, 13);
        add(down, u"b two packets.bin", false, 2048 - 12, 14);
        add(down, u"c long.bin", false, (1 << 20) + 17, 15);
        const uint32_t notes = add(0, u"Notes", true);
        add(notes, u"a\u00E7\u00E3o tr\u00EAs \U0001F600.txt", false, 100, 16);
        const uint32_t droid = add(0, u"Android", true);
        objs_[add(droid, u"data", true)].refused = true;
    }

    // ---- the pipes, as the host has them ------------------------------------------

    int out(const uint8_t* p, uint32_t n, int) override
    {
        std::lock_guard<std::mutex> g(m_);
        if (halted_out_)
            return kStall;
        if (n > most_)
            violation("a transfer of %u bytes to the device, past the pipe's %u", n, most_);
        taken(p, n);
        cv_.notify_all();
        return halted_out_ ? kStall : (int)n;
    }

    int in(uint8_t* to, uint32_t n, int ms) override
    {
        std::unique_lock<std::mutex> lock(m_);
        if (n % packet_ != 0 || n == 0 || n > most_)
            violation("a read of %u bytes: not whole packets of %u, or past the pipe's %u", n, packet_, most_);
        if (!cv_.wait_for(lock, std::chrono::milliseconds(ms), [&] { return !to_host_.empty(); }))
            return kTimeout;
        uint32_t got = 0;
        for (;;) {
            std::vector<uint8_t>& t = to_host_.front();
            if (ended_) {   // (only its empty packet was left)
                ended_ = false;
                to_host_.pop_front();
                sent_ = 0;
                return (int)got;
            }
            const uint32_t k = (uint32_t)std::min<size_t>(n - got, t.size() - sent_);
            memcpy(to + got, t.data() + sent_, k);
            sent_ += k;
            got += k;
            if (sent_ < t.size())
                return (int)got;   // the read is full, the transfer goes on
            const bool on_edge = t.size() % packet_ == 0;
            if (got == n && on_edge && !nozlp_) {
                ended_ = true;   // its empty packet is what the next read brings
                return (int)got;
            }
            to_host_.pop_front();
            sent_ = 0;
            // Nothing says "the end" after a full last packet: a read that
            // asked for more goes on into whatever the device sends next.
            if (on_edge && nozlp_ && got < n && !to_host_.empty())
                continue;
            return (int)got;
        }
    }

    int event(uint8_t* to, uint32_t n, int ms) override
    {
        std::unique_lock<std::mutex> lock(m_);
        if (!cv_.wait_for(lock, std::chrono::milliseconds(ms), [&] { return !events_.empty() || stop_events_; }))
            return kTimeout;
        if (events_.empty())
            return kError;
        const std::vector<uint8_t> e = events_.front();
        events_.pop_front();
        const uint32_t k = (uint32_t)std::min<size_t>(n, e.size());
        memcpy(to, e.data(), k);
        return (int)k;
    }
    void stop_event() override
    {
        std::lock_guard<std::mutex> g(m_);
        stop_events_ = true;
        cv_.notify_all();
    }

    int control(uint8_t type, uint8_t request, uint16_t, uint8_t* data, uint16_t n, int) override
    {
        std::lock_guard<std::mutex> g(m_);
        if (type == 0xA1 && request == 0x67 && n >= 4) {   // how the device is
            data[0] = 4, data[1] = 0;
            data[2] = (uint8_t)Ok, data[3] = (uint8_t)(Ok >> 8);
            return 4;
        }
        if (type == 0x21 && request == 0x64) {   // the transaction in hand given up
            taking_ = false, want_empty_ = false;
            to_host_.clear();
            sent_ = 0, ended_ = false;
            ++cancels_;
            return (int)n;
        }
        return kStall;
    }
    void clear_in() override {}
    void clear_out() override
    {
        std::lock_guard<std::mutex> g(m_);
        halted_out_ = false;
    }
    uint32_t packet_in() const override { return packet_; }
    uint32_t packet_out() const override { return packet_; }
    uint32_t most() const override { return most_; }
    int      patience() const override { return 200; }

private:
    void violation(const char* fmt, ...)
    {
        va_list ap;
        va_start(ap, fmt);
        std::fprintf(stderr, "SIM VIOLATION: ");
        std::vfprintf(stderr, fmt, ap);
        std::fputc('\n', stderr);
        std::fflush(stderr);
        va_end(ap);
    }

    uint32_t add(uint32_t parent, const std::u16string& name, bool dir, size_t size = 0, uint32_t seed = 0)
    {
        Obj o;
        o.parent   = parent;
        o.dir      = dir;
        o.name     = name;
        o.modified = u"20200304T050608";
        o.data.resize(size);
        uint32_t x = seed;
        for (uint8_t& b : o.data) {
            x = x * 1103515245u + 12345u;
            b = (uint8_t)(x >> 16);
        }
        objs_[next_] = o;
        return next_++;
    }

    // ---- what the host sent ----------------------------------------------------------

    static bool wants_data(uint16_t op) { return op == 0x100C || op == 0x100D || op == 0x9804 || op == 0x95C2; }

    void taken(const uint8_t* p, uint32_t n)
    {
        if (want_empty_) {
            want_empty_ = false;
            if (n != 0)
                violation("no empty packet after data that filled its last packet (op %04X)", op_);
            done_taking();
            if (n == 0)
                return;
        }
        if (!taking_) {
            if (n < 12 || get16(p + 4) != 1 || get32(p) != n) {
                violation("%u bytes that are no command", n);
                return;
            }
            op_  = get16(p + 6);
            tid_ = get32(p + 8);
            params_.clear();
            for (uint32_t i = 12; i + 4 <= n; i += 4)
                params_.push_back(get32(p + i));
            if (op_ == 0x1002 ? tid_ != 0 : (session_ && tid_ != expect_tid_))
                violation("op %04X numbered %u, not %u", op_, tid_, op_ == 0x1002 ? 0 : expect_tid_);
            expect_tid_ = tid_ + 1;
            data_.clear();
            if (wants_data(op_)) {
                taking_ = true, header_ = false;
                return;
            }
            run();
            return;
        }
        if (!header_) {
            if (n < 12 || get16(p + 4) != 2 || get16(p + 6) != op_ || get32(p + 8) != tid_) {
                violation("op %04X: %u bytes that are no data header", op_, n);
                taking_ = false;
                return;
            }
            header_ = true;
            known_  = get32(p) != 0xFFFFFFFFu;
            due_    = known_ ? get32(p) - 12 : 0;
            data_.assign(p + 12, p + n);
            // A full storage refuses the bytes themselves: the pipe halts.
            if (stall_ && op_ == 0x100D && due_ > packet_) {
                taking_     = false;
                halted_out_ = true;
                respond(StoreFull);
                return;
            }
        } else
            data_.insert(data_.end(), p, p + n);
        const bool is_short = n % packet_ != 0 || n == 0;
        if (known_ ? data_.size() >= due_ : is_short) {
            if (known_ && data_.size() > due_)
                violation("op %04X: %zu bytes of data, %llu announced", op_, data_.size(), (unsigned long long)due_);
            if (!is_short) {
                want_empty_ = true;   // (a full last packet: the empty one ends it)
                return;
            }
            done_taking();
        } else if (is_short)
            violation("op %04X: a packet that is not full inside the data (%zu of %llu)", op_, data_.size(),
                      (unsigned long long)due_);
    }

    void done_taking()
    {
        taking_ = false;
        run();
    }

    // ---- what it answers ---------------------------------------------------------------

    void respond(uint16_t code, std::vector<uint32_t> params = {})
    {
        Bytes c;
        c.u32((uint32_t)(12 + params.size() * 4));
        c.u16(3);
        c.u16(code);
        c.u32(tid_);
        for (uint32_t v : params)
            c.u32(v);
        to_host_.push_back(c.b);
    }

    void send(const std::vector<uint8_t>& data, bool to_last_packet = false)
    {
        Bytes c;
        c.u32(to_last_packet ? 0xFFFFFFFFu : (uint32_t)(12 + data.size()));
        c.u16(2);
        c.u16(op_);
        c.u32(tid_);
        if (split_) {
            to_host_.push_back(c.b);
            if (!data.empty())
                to_host_.push_back(data);
            // (A header by itself is a packet that is not full: no empty one
            // of its own. Empty data after it: nothing more to send.)
            return;
        }
        c.b.insert(c.b.end(), data.begin(), data.end());
        to_host_.push_back(c.b);
    }

    void event_of(uint16_t code, uint32_t what)
    {
        Bytes e;
        e.u32(16);
        e.u16(4);
        e.u16(code);
        e.u32(0xFFFFFFFF);
        e.u32(what);
        events_.push_back(e.b);
    }

    uint32_t param(size_t i) const { return i < params_.size() ? params_[i] : 0; }
    static uint32_t parent_of_param(uint32_t p) { return p == kRoot ? 0 : p; }

    void drop(uint32_t h)
    {
        std::vector<uint32_t> kids;
        for (const auto& o : objs_)
            if (o.second.parent == h)
                kids.push_back(o.first);
        for (uint32_t k : kids)
            drop(k);
        objs_.erase(h);
    }

    uint32_t copy(uint32_t h, uint32_t parent)
    {
        Obj o    = objs_[h];
        o.parent = parent;
        const uint32_t made = next_++;
        std::vector<uint32_t> kids;
        for (const auto& k : objs_)
            if (k.second.parent == h)
                kids.push_back(k.first);
        objs_[made] = o;
        for (uint32_t k : kids)
            copy(k, made);
        return made;
    }

    void run()
    {
        const uint32_t h  = param(0);
        const auto     it = objs_.find(h);
        const bool     is = it != objs_.end();
        if (!session_ && op_ != 0x1001 && op_ != 0x1002) {
            respond(SessionNotOpen);
            return;
        }
        switch (op_) {
        case 0x1001: {   // GetDeviceInfo
            Bytes d;
            d.u16(100);
            d.u32(6);
            d.u16(100);
            d.str(android_ ? u"microsoft.com: 1.0; android.com: 1.0;" : u"microsoft.com: 1.0;");
            d.u16(0);
            std::vector<uint16_t> ops = { 0x1001, 0x1002, 0x1003, 0x1004, 0x1005, 0x1007, 0x1008, 0x1009, 0x100A,
                                          0x100B, 0x100C, 0x100D, 0x1019, 0x101A, 0x101B, 0x9804 };
            if (android_)
                ops.insert(ops.end(), { 0x95C1, 0x95C2, 0x95C3, 0x95C4, 0x95C5 });
            d.a16(ops);
            d.a16({ 0x4002, 0x4003, 0x4004, 0x4005 });
            d.a16({});
            d.a16({});
            d.a16({ 0x3000, 0x3001 });
            d.str(u"Filo");
            d.str(u"Sim phone");
            d.str(u"1.0");
            d.str(u"SIM0001");
            send(d.b);
            respond(Ok);
            break;
        }
        case 0x1002:   // OpenSession
            if (session_) {
                respond(SessionAlreadyOpen);
                break;
            }
            session_ = true;
            respond(Ok);
            break;
        case 0x1003:
            session_ = false;
            respond(Ok);
            break;
        case 0x1004: {
            Bytes d;
            d.a32({ kStorage });
            send(d.b);
            respond(Ok);
            break;
        }
        case 0x1005: {
            Bytes d;
            d.u16(3);
            d.u16(2);
            d.u16(0);
            d.u64(64ull << 30);
            d.u64(20ull << 30);
            d.u32(0xFFFFFFFF);
            d.str(u"Internal shared storage");
            d.str(u"");
            send(d.b);
            respond(Ok);
            break;
        }
        case 0x1007: {   // GetObjectHandles: storage, format, parent
            const uint32_t parent = param(2);
            if (parent != kRoot && parent != 0 && !objs_.count(parent)) {
                respond(InvalidParent);
                break;
            }
            if (parent != kRoot && parent != 0 && objs_[parent].refused) {
                respond(AccessDenied);
                break;
            }
            std::vector<uint32_t> all;
            for (const auto& o : objs_)
                if (parent == 0 || o.second.parent == parent_of_param(parent))
                    all.push_back(o.first);
            Bytes d;
            d.a32(all);
            send(d.b);
            respond(Ok);
            // (A folder of this name, once listed: the phone puts a file in
            // it by itself, and says so -- the event's way to Filo.)
            if (parent != kRoot && parent != 0 && objs_[parent].name == u"make-event" && all.empty())
                event_of(0x4002, add(parent, u"appeared.txt", false, 5, 99));
            break;
        }
        case 0x1008: {   // GetObjectInfo
            if (!is) {
                respond(InvalidHandle);
                break;
            }
            const Obj& o = it->second;
            Bytes      d;
            d.u32(kStorage);
            d.u16(o.dir ? 0x3001 : 0x3000);
            d.u16(0);
            d.u32((uint32_t)o.data.size());
            d.u16(0);
            for (int i = 0; i < 6; ++i)
                d.u32(0);
            d.u32(o.parent);
            d.u16(o.dir ? 1 : 0);
            d.u32(0);
            d.u32(0);
            d.str(o.name);
            d.str(u"");
            d.str(o.modified);
            d.str(u"");
            send(d.b);
            respond(Ok);
            break;
        }
        case 0x1009:   // GetObject
            if (!is || it->second.dir) {
                respond(InvalidHandle);
                break;
            }
            send(it->second.data, biglen_);
            respond(Ok);
            break;
        case 0x100A:
            respond(is ? NoThumbnail : InvalidHandle);
            break;
        case 0x100B:   // DeleteObject
            if (!is) {
                respond(InvalidHandle);
                break;
            }
            drop(h);
            respond(Ok);
            break;
        case 0x100C: {   // SendObjectInfo: storage, parent; the dataset
            Reader r(data_);
            r.u32();
            const uint16_t format = r.u16();
            r.u16();
            r.u32();
            r.u16();
            for (int i = 0; i < 6; ++i)
                r.u32();
            r.u32();
            r.u16();
            r.u32();
            r.u32();
            const std::u16string name = r.str();
            r.str();
            const std::u16string modified = r.str();
            const uint32_t       parent   = parent_of_param(param(1));
            if (parent && (!objs_.count(parent) || !objs_[parent].dir)) {
                respond(InvalidParent);
                break;
            }
            const uint32_t made   = add(parent, name, format == 0x3001);
            objs_[made].modified  = modified.empty() ? u"20260102T030405" : modified;
            pending_              = made;
            respond(Ok, { kStorage, parent ? parent : kRoot, made });
            break;
        }
        case 0x100D:   // SendObject
            if (!objs_.count(pending_)) {
                respond(GeneralError);
                break;
            }
            objs_[pending_].data = data_;
            pending_             = 0;
            respond(Ok);
            break;
        case 0x1019:   // MoveObject: handle, storage, parent
        case 0x101A: {
            const uint32_t parent = parent_of_param(param(2));
            if (!is) {
                respond(InvalidHandle);
                break;
            }
            if (parent && (!objs_.count(parent) || !objs_[parent].dir)) {
                respond(InvalidParent);
                break;
            }
            if (op_ == 0x1019) {
                it->second.parent = parent;
                respond(Ok);
            } else
                respond(Ok, { copy(h, parent) });
            break;
        }
        case 0x101B:     // GetPartialObject: handle, offset, most
        case 0x95C1: {   // ...64: handle, offset low, high, most
            if (!is || it->second.dir) {
                respond(InvalidHandle);
                break;
            }
            const uint64_t off  = op_ == 0x101B ? param(1) : ((uint64_t)param(2) << 32) | param(1);
            const uint32_t most = op_ == 0x101B ? param(2) : param(3);
            const std::vector<uint8_t>& all = it->second.data;
            const size_t   from = (size_t)std::min<uint64_t>(off, all.size());
            const size_t   n    = std::min<size_t>(most, all.size() - from);
            send(std::vector<uint8_t>(all.begin() + (std::ptrdiff_t)from, all.begin() + (std::ptrdiff_t)(from + n)));
            respond(Ok, { (uint32_t)n });
            break;
        }
        case 0x9804: {   // SetObjectPropValue: handle, property; its value
            if (!is) {
                respond(InvalidHandle);
                break;
            }
            if (param(1) != 0xDC07) {
                respond(NotSupported);
                break;
            }
            Reader r(data_);
            it->second.name = r.str();
            respond(Ok);
            break;
        }
        case 0x95C2: {   // SendPartialObject: handle, offset low, high, size
            if (!is || !android_) {
                respond(is ? NotSupported : InvalidHandle);
                break;
            }
            const uint64_t off = ((uint64_t)param(2) << 32) | param(1);
            if (data_.size() != param(3))
                violation("SendPartialObject: %zu bytes of data, %u in the command", data_.size(), param(3));
            std::vector<uint8_t>& all = it->second.data;
            if (all.size() < off + data_.size())
                all.resize((size_t)(off + data_.size()));
            memcpy(all.data() + off, data_.data(), data_.size());
            respond(Ok);
            break;
        }
        case 0x95C3:   // TruncateObject: handle, size low, high
            if (!is || !android_) {
                respond(is ? NotSupported : InvalidHandle);
                break;
            }
            it->second.data.resize((size_t)(((uint64_t)param(2) << 32) | param(1)));
            respond(Ok);
            break;
        case 0x95C4:
        case 0x95C5:
            respond(!android_ ? NotSupported : is ? Ok : InvalidHandle);
            break;
        default: respond(NotSupported); break;
        }
    }

    std::mutex              m_;
    std::condition_variable cv_;
    uint32_t                packet_ = 512, most_ = 1 << 16;
    bool                    android_ = true, split_ = false, nozlp_ = false, biglen_ = false, stall_ = false;
    // What it holds.
    std::map<uint32_t, Obj> objs_;
    uint32_t                next_ = 1, pending_ = 0;
    bool                    session_ = false;
    // What is on its way to the host: whole transfers, the first partly read.
    std::deque<std::vector<uint8_t>> to_host_, events_;
    size_t                  sent_  = 0;
    bool                    ended_ = false, stop_events_ = false, halted_out_ = false;
    // The transaction in hand.
    uint16_t                op_ = 0;
    uint32_t                tid_ = 0, expect_tid_ = 0;
    std::vector<uint32_t>   params_;
    std::vector<uint8_t>    data_;
    bool                    taking_ = false, header_ = false, known_ = true, want_empty_ = false;
    uint64_t                due_ = 0;
    int                     cancels_ = 0;
};

std::mutex g_m;
int        g_held = -1;   // tries still to be refused

} // namespace

bool list(std::vector<Found>& out)
{
    out.clear();
    Found f;
    f.id           = FX_T("usb:sim");
    f.manufacturer = FX_T("Filo");
    f.product      = FX_T("Sim phone (held)");
    f.serial       = FX_T("SIM0001");
    f.still_image  = true;
    f.named_mtp    = knob("android", 1) != 0;
    out.push_back(f);
    return true;
}

Pipe* open(const PathStr& id, bool ask, Why& why, PathStr& said, bool& can_ask)
{
    std::lock_guard<std::mutex> g(g_m);
    said.clear();
    can_ask = false;
    // Held by the desktop until it is asked to let go.
    if (id == FX_T("usb:sim") && knob("askable", 0) && !ask) {
        why     = Why::Held;
        can_ask = true;
        said    = FX_T("Another program (the desktop) is using this device");
        return nullptr;
    }
    if (id != FX_T("usb:sim")) {
        why = Why::Gone;
        return nullptr;
    }
    if (g_held < 0)
        g_held = knob("held", 0);
    if (g_held > 0) {
        --g_held;
        why  = Why::Held;
        said = FX_T("Another program (sim) is using this device");
        return nullptr;
    }
    why = Why::None;
    return new Phone();
}

void watch(std::function<void()>) {}

} // namespace usb
} // namespace mtp
} // namespace fx

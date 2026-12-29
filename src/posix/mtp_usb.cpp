// Phones and cameras where the system has no MTP of its own to speak through
// (Linux, macOS) -- see src/mtp_transport.h. MTP as it goes over a USB cable,
// by Filo itself: a command, its data and the device's answer each a
// "container" on the interface's two bulk pipes, the device's events on its
// interrupt pipe, a session opened when the device is taken. The pipes are
// src/posix/usb_pipe.h's, one implementation a system; nothing here asks the
// system anything, so tools/mtp-usb-test runs this file against a phone made
// of code on any of them.
//
// A device is taken from every other program while Filo has it. One that
// another program holds (or this user may not open) is shown all the same,
// with why (Facts::note), and looked at again every few seconds: once it can
// be had it is listed under a new id, so the engine opens it afresh. The
// program holding it is asked to let go only after let_take(): the user's yes.

#include "src/mtp_transport.h"
#include "src/work.h"

#include "src/posix/usb_pipe.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace fx {
namespace mtp {
namespace sys {

// What a device opened is, here.
struct Link
{
    usb::Pipe*               pipe = nullptr;   // nullptr: held by another program (it shows, and says so)
    PathStr                  base;             // usb_pipe.h's id for it
    const std::atomic<bool>* gone = nullptr;   // the engine's word that the device left
    uint32_t                 tid  = 0;         // the next transaction's number
    bool                     session = false;
    uint32_t                 pin = 512, pout = 512, most = 1u << 16;
    std::vector<uint8_t>     head, buf;
    // Events.
    std::thread              events;
    std::atomic<bool>        stop{ false };
};

namespace {

// ---- MTP over USB (the still image class's bulk-only transport) ------------------

enum : uint16_t { BlockCommand = 1, BlockData = 2, BlockResponse = 3, BlockEvent = 4 };
enum : uint16_t
{
    OpOpenSession  = 0x1002,
    OpCloseSession = 0x1003,
    RespSessionAlreadyOpen = 0x201E,
};
enum : uint16_t
{
    EvObjectAdded       = 0x4002,
    EvObjectRemoved     = 0x4003,
    EvStoreAdded        = 0x4004,
    EvStoreRemoved      = 0x4005,
    EvObjectInfoChanged = 0x4007,
    EvStorageInfoChanged = 0x400C,
    EvObjectPropChanged = 0xC801,   // MTP's own
};
// The class's requests to the interface.
const uint8_t kReqCancel = 0x64, kReqStatus = 0x67;
const uint8_t kToDevice = 0x21, kFromDevice = 0xA1;

// How long the device's answer is waited for: one that deletes a folder of
// thousands, or copies a film from one of its folders to another, says
// nothing until it is done. (A device unplugged meanwhile ends the wait at
// once; one that only hangs is waited for this long, or until the engine
// says it left.)
const int kAnswerWait = 15 * 60 * 1000;
// ...but not that long for what the device is asked to send (a list, a file,
// a picture): it has nothing to do first but find it, and a Cancel pressed
// meanwhile is only heard once this wait is over. (A folder of tens of
// thousands of items is a minute or two to list on a slow phone.)
const int kReadWait = 5 * 60 * 1000;
// ...and for the next piece of data that has begun to come, or to be taken.
const int kDataWait = 30 * 1000;
// (ERROR_TIMEOUT: os::err has no name for it.)
const uint32_t kErrTimeout = 1460;

void put16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
void put32(uint8_t* p, uint32_t v)
{
    for (int i = 0; i < 4; ++i)
        p[i] = (uint8_t)(v >> (8 * i));
}
uint16_t get16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

Hr hr_of_rc(int rc)
{
    return rc == usb::kGone ? hr_of(os::err::unplugged) : rc == usb::kTimeout ? hr_of(kErrTimeout) : hr_of(os::err::failure);
}

bool left(const Link* d) { return d->gone && d->gone->load(); }

// The device asked how it is until it says "ready", its pipes cleared first:
// after a transfer that broke off (a halted pipe, a cancel, an answer that
// never came).
void recover(Link* d)
{
    usb::Pipe& p = *d->pipe;
    p.clear_in();
    p.clear_out();
    for (int i = 0; i < 20 && !left(d); ++i) {
        uint8_t st[32];
        const int n = p.control(kFromDevice, kReqStatus, 0, st, sizeof st, 1000);
        if (n == usb::kGone || (n >= 4 && get16(st + 2) == RespOK))
            break;
        os::sleep_ms(100);
    }
}

// The transaction in hand given up: the device told so, what it was still
// sending read away.
void cancel(Link* d, uint32_t tid)
{
    usb::Pipe& p = *d->pipe;
    uint8_t    c[6];
    put16(c, 0x4001);   // (the code the class gives a cancel)
    put32(c + 2, tid);
    p.control(kToDevice, kReqCancel, 0, c, sizeof c, 2000);
    d->head.resize(d->pin);
    for (int i = 0; i < 4; ++i)
        if (p.in(d->head.data(), d->pin, 300) < 0)
            break;
    recover(d);
}

// One transfer from the device, waited for `limit` ms in all -- a packet at
// most, so a wait given up half-way has taken nothing off the pipe.
int in_wait(Link* d, uint8_t* to, int limit)
{
    const int slice = std::max(1000, d->pipe->patience());
    for (int waited = 0;;) {
        const int ms = std::min(slice, limit - waited);
        const int rc = d->pipe->in(to, d->pin, ms);
        if (rc != usb::kTimeout)
            return rc;
        waited += ms;
        if (waited >= limit || left(d))
            return usb::kTimeout;
    }
}

// One whole transaction: the command; `total` bytes to the device when
// `source` is given; then what the device sends -- data (to `sink`, when it
// sends any) and its answer.
Resp run(Link* d, uint16_t op, const std::vector<uint32_t>& params, const std::function<bool(const uint8_t*, uint32_t)>* sink,
         uint32_t piece, bool whole, uint64_t* announced, const std::function<bool(uint8_t*, uint32_t)>* source, uint64_t total)
{
    Resp r;
    if (!d || !d->pipe) {
        r.hr = hr_of(d ? os::err::busy : os::err::unplugged);
        return r;
    }
    usb::Pipe&     p   = *d->pipe;
    const uint32_t tid = d->tid;
    d->tid             = d->tid >= 0xFFFFFFFEu ? 1 : d->tid + 1;
    // A piece is whole packets, and no more than the pipe moves at once.
    auto pieces = [&](uint32_t packet) { return std::max(packet, std::min(std::max(piece, packet), d->most) / packet * packet); };

    // ---- the command
    {
        uint8_t      c[12 + 5 * 4];
        const size_t np = std::min<size_t>(params.size(), 5);
        put32(c, (uint32_t)(12 + np * 4));
        put16(c + 4, BlockCommand);
        put16(c + 6, op);
        put32(c + 8, tid);
        for (size_t i = 0; i < np; ++i)
            put32(c + 12 + i * 4, params[i]);
        const int rc = p.out(c, (uint32_t)(12 + np * 4), 10000);
        if (rc < 0) {
            if (rc != usb::kGone)
                recover(d);
            r.hr = hr_of_rc(rc);
            return r;
        }
    }

    // ---- data to the device
    int out_rc = 0;
    if (source) {
        std::vector<uint8_t>& b     = d->buf;
        const uint64_t        all   = total + 12;
        // The header and what fills the first packet with it, then pieces.
        const uint32_t        first = (uint32_t)std::min<uint64_t>(total, d->pout - 12);
        b.resize(12 + first);
        put32(b.data(), all > 0xFFFFFFFEull ? 0xFFFFFFFFu : (uint32_t)all);   // (past 4 GB: "to the last packet")
        put16(b.data() + 4, BlockData);
        put16(b.data() + 6, op);
        put32(b.data() + 8, tid);
        bool stopped = first && !(*source)(b.data() + 12, first);
        if (!stopped)
            out_rc = p.out(b.data(), 12 + first, kDataWait);
        uint64_t       sent = first;
        const uint32_t cap  = pieces(d->pout);
        while (!stopped && out_rc >= 0 && sent < total) {
            const uint32_t n = (uint32_t)std::min<uint64_t>(total - sent, cap);
            b.resize(n);
            if (!(*source)(b.data(), n)) {
                stopped = true;
                break;
            }
            out_rc = p.out(b.data(), n, kDataWait);
            if (out_rc >= 0 && (uint32_t)out_rc != n)
                out_rc = usb::kError;
            sent += n;
        }
        // A last packet that was a full one does not say "the end": an empty one does.
        if (!stopped && out_rc >= 0 && all % d->pout == 0)
            out_rc = p.out(nullptr, 0, 10000);
        if (stopped) {
            cancel(d, tid);
            r.hr = hr_of(os::err::cancelled);
            return r;
        }
        if (out_rc == usb::kGone) {
            r.hr = hr_of_rc(out_rc);
            return r;
        }
        // Refused half-way (a full storage halts the pipe): the device's
        // answer says why, and is read below.
        if (out_rc < 0)
            p.clear_out();
    }

    // ---- what the device sends: data, perhaps, and its answer
    d->head.resize(d->pin);
    uint8_t* const h        = d->head.data();
    bool           data     = false, unknown = false, taking = true, answered = false;
    uint64_t       got = 0, said = 0;
    int            fail     = 0;
    auto deliver = [&](const uint8_t* at, uint32_t n) {
        if (taking && n && sink)
            taking = (*sink)(at, n);
    };
    auto answer = [&](const uint8_t* at, int n) {
        r.hr   = kOk;
        r.code = get16(at + 6);
        const uint32_t len = std::min<uint32_t>(get32(at), (uint32_t)n);
        for (uint32_t i = 12; i + 4 <= len && r.params.size() < 5; i += 4)
            r.params.push_back(get32(at + i));
        answered = true;
    };
    for (int tries = 0; tries < 12 && !answered; ++tries) {
        // (Not for long where the device refused the data: its answer is on its way.)
        const int n = in_wait(d, h, out_rc < 0 ? 5000 : sink && !source ? kReadWait : kAnswerWait);
        if (n == 0)
            continue;   // an empty packet: the end of data whose last packet was a full one
        if (n < 0) {
            fail = n;
            break;
        }
        if (n < 12) {
            fail = usb::kError;
            break;
        }
        const uint32_t len  = get32(h);
        const uint16_t type = get16(h + 4);
        if (type == BlockResponse) {
            if (get32(h + 8) != tid && d->session)
                continue;   // an earlier transaction's, left on the pipe
            answer(h, n);
            break;
        }
        if (type != BlockData || data)
            continue;   // nothing known: passed over
        data    = true;
        unknown = len == 0xFFFFFFFFu;   // past 4 GB: it ends where a packet is not full
        said    = unknown || len < 12 ? 0 : len - 12;
        if (announced)
            *announced = said;   // (before the first piece reaches the sink)
        deliver(h + 12, (uint32_t)n - 12);
        got = (uint64_t)n - 12;
        // (A header by itself in the first packet is not the end: some send it so.)
        bool           ended = (uint32_t)n < d->pin && n != 12;
        const uint32_t cap   = pieces(d->pin);
        std::vector<uint8_t>& b = d->buf;
        while (!ended && (unknown || got < said)) {
            const uint64_t rest = unknown ? cap : (said - got + d->pin - 1) / d->pin * d->pin;
            const uint32_t ask  = (uint32_t)std::min<uint64_t>(rest, cap);
            if (b.size() < ask)
                b.resize(ask);
            const int m = p.in(b.data(), ask, kDataWait);
            if (m < 0) {
                fail = m;
                break;
            }
            // The device's answer where data was still due: it stopped sending.
            if (!unknown && m >= 12 && m <= 32 && got + (uint64_t)m != said && get32(b.data()) == (uint32_t)m &&
                get16(b.data() + 4) == BlockResponse && get32(b.data() + 8) == tid) {
                answer(b.data(), m);
                break;
            }
            deliver(b.data(), (uint32_t)m);
            got += (uint64_t)m;
            if ((uint32_t)m < ask && (unknown || m == 0))
                ended = true;
        }
        if (fail)
            break;
    }
    if (!answered) {
        if (trace_on())
            fprintf(stderr, "[mtp] op %04X: no answer (%d)\n", op, fail);
        if (fail != usb::kGone) {
            // It never came, or what came made no sense: the transaction is
            // given up, so the next one starts clean.
            if (fail == usb::kTimeout)
                cancel(d, tid);
            else
                recover(d);
        }
        r.hr = out_rc < 0 ? hr_of_rc(out_rc) : hr_of_rc(fail ? fail : usb::kError);
        return r;
    }
    if (data && whole && !unknown && got < said && r.ok()) {
        if (trace_on())
            fprintf(stderr, "[mtp] op %04X: %llu of %llu bytes came\n", op, (unsigned long long)got, (unsigned long long)said);
        r.code = RespIncompleteXfer;
    }
    return r;
}

// ---- the devices there are, and the ones waited for ----------------------------------

std::mutex                  g_m;
std::map<PathStr, usb::Found> g_found;     // the last list, by usb_pipe.h's id
std::map<PathStr, int>      g_turn;        // how many times each was listed anew (the id's "#n")
std::set<PathStr>           g_waiting;     // held by another program, or not this user's to open: looked at again
std::set<PathStr>           g_allowed;     // the user said yes: what holds it is asked to let go (let_take)
bool                        g_waiter = false;
bool                        g_watching = false;

PathStr base_of(const PathStr& id)
{
    const size_t mark = id.rfind(FX_T('#'));
    return mark == PathStr::npos ? id : id.substr(0, mark);
}

void wait_for(const PathStr& base)
{
    std::lock_guard<std::mutex> g(g_m);
    g_waiting.insert(base);
    if (g_waiter)
        return;
    g_waiter = true;
    work::run("mtp_usb: wait_for", [] {
        for (;;) {
            os::sleep_ms(3000);
            std::vector<PathStr> all;
            {
                std::lock_guard<std::mutex> g(g_m);
                if (g_waiting.empty()) {
                    g_waiter = false;
                    return;
                }
                all.assign(g_waiting.begin(), g_waiting.end());
            }
            bool changed = false;
            for (const PathStr& base : all) {
                usb::Why   why = usb::Why::None;
                PathStr    said;
                bool       can_ask = false;
                usb::Pipe* p   = usb::open(base, false, why, said, can_ask);
                if (!p && why != usb::Why::Gone)
                    continue;
                delete p;
                std::lock_guard<std::mutex> g(g_m);
                if (g_waiting.erase(base) && p) {
                    ++g_turn[base];   // (the engine sees one device go and another come)
                    changed = true;
                }
            }
            if (changed)
                fx::mtp::rescan();
        }
    });
}

} // namespace

Hr hr_of(uint32_t error) { return error == 0 ? kOk : (Hr)(0x80070000u | (error & 0xFFFFu)); }

PathStr hr_text(Hr hr)
{
    const uint32_t code = (uint32_t)hr & 0xFFFFu;
    if (code == os::err::unplugged || code == os::err::failure || code == os::err::not_ready)
        return FX_T("The device is not connected");
    if (code == os::err::access_denied)
        return FX_T("Access to the device was refused");
    if (code == os::err::busy)
        return FX_T("Another program is using the device");
    if (code == kErrTimeout)
        return FX_T("The device did not answer");
    return os::error_text(code);
}

void thread_begin() {}
void thread_end() {}

bool list_devices(std::vector<PathStr>& ids)
{
    ids.clear();
    bool watch = false;
    {
        std::lock_guard<std::mutex> g(g_m);
        watch      = !g_watching;
        g_watching = true;
    }
    if (watch)
        usb::watch([] { fx::mtp::rescan(); });
    std::vector<usb::Found> now;
    if (!usb::list(now))
        return false;
    std::lock_guard<std::mutex> g(g_m);
    g_found.clear();
    for (const usb::Found& f : now)
        g_found[f.id] = f;
    for (auto it = g_turn.begin(); it != g_turn.end();)
        it = g_found.count(it->first) ? std::next(it) : g_turn.erase(it);
    for (auto it = g_waiting.begin(); it != g_waiting.end();)
        it = g_found.count(*it) ? std::next(it) : g_waiting.erase(it);
    for (auto it = g_allowed.begin(); it != g_allowed.end();)
        it = g_found.count(*it) ? std::next(it) : g_allowed.erase(it);   // (plugged in again: asked again)
    for (const usb::Found& f : now)
        ids.push_back(f.id + FX_T("#") + fx::to_text(g_turn[f.id]));
    return true;
}

Link* open(const PathStr& id, const std::atomic<bool>* gone, Facts& facts, bool& not_ours)
{
    not_ours = false;   // (only devices with an MTP or PTP interface are listed)
    const PathStr base = base_of(id);
    usb::Found    f;
    bool          ask = false;
    {
        std::lock_guard<std::mutex> g(g_m);
        const auto it = g_found.find(base);
        if (it == g_found.end())
            return nullptr;
        f   = it->second;
        ask = g_allowed.count(base) != 0;
    }
    // A camera, or a phone set to hand over its pictures as one; what an
    // MTP device is it says itself (the engine asks).
    facts.kind = f.still_image && !f.named_mtp ? Kind::Camera : Kind::Other;

    usb::Why   why = usb::Why::None;
    PathStr    said;
    bool       can_ask = false;
    usb::Pipe* pipe = usb::open(base, ask, why, said, can_ask);
    if (!pipe) {
        if (trace_on())
            fprintf(stderr, "[mtp] usb: not opened (%d)\n", (int)why);
        if (why != usb::Why::Held && why != usb::Why::Denied)
            return nullptr;
        // It shows, by the names its USB descriptor has, and says why it is closed.
        facts.serial       = f.serial;
        facts.manufacturer = f.manufacturer;
        facts.model        = f.product;
        facts.note         = said;
        facts.askable      = can_ask && !ask;
        Link* held = new Link();
        held->base = base;
        held->gone = gone;
        wait_for(base);
        return held;
    }
    Link* d = new Link();
    d->pipe = pipe;
    d->base = base;
    d->gone = gone;
    d->pin  = std::max<uint32_t>(pipe->packet_in(), 16);
    d->pout = std::max<uint32_t>(pipe->packet_out(), 16);
    d->most = std::max<uint32_t>(pipe->most(), std::max(d->pin, d->pout));

    // What the program that had it before left: a halted pipe is cleared.
    {
        uint8_t st[32];
        const int n = pipe->control(kFromDevice, kReqStatus, 0, st, sizeof st, 1000);
        if (n >= 4 && get16(st + 2) != RespOK)
            recover(d);
    }
    // The session every other operation needs. (One left open: closed, and opened again.)
    Resp r;
    for (int attempt = 0; attempt < 4; ++attempt) {
        d->tid = 0;
        r      = run(d, OpOpenSession, { 1 }, nullptr, 0, true, nullptr, nullptr, 0);
        if (r.ok() || !ok(r.hr) || left(d))
            break;
        if (r.code == RespSessionAlreadyOpen) {
            d->session = true;
            run(d, OpCloseSession, {}, nullptr, 0, true, nullptr, nullptr, 0);
            d->session = false;
        } else
            os::sleep_ms(300);   // busy: still starting
    }
    if (!r.ok()) {
        if (trace_on())
            fprintf(stderr, "[mtp] usb: no session (hr %08X, answer %04X)\n", (unsigned)r.hr, (unsigned)r.code);
        delete pipe;
        delete d;
        return nullptr;
    }
    d->session = true;
    return d;
}

void let_take(const PathStr& id)
{
    const PathStr base = base_of(id);
    {
        std::lock_guard<std::mutex> g(g_m);
        if (!g_found.count(base) || !g_allowed.insert(base).second)
            return;
        g_waiting.erase(base);
        ++g_turn[base];   // (listed anew: the engine opens it again, asking this time)
    }
    fx::mtp::rescan();
}

void close(Link*& link)
{
    if (!link)
        return;
    Link& d = *link;
    d.stop  = true;
    if (d.pipe)
        d.pipe->stop_event();
    if (d.events.joinable())
        d.events.join();
    if (d.pipe) {
        if (d.session && !left(&d))
            run(&d, OpCloseSession, {}, nullptr, 0, true, nullptr, nullptr, 0);
        delete d.pipe;
    } else {
        std::lock_guard<std::mutex> g(g_m);
        g_waiting.erase(d.base);
    }
    delete link;
    link = nullptr;
}

// ---- events -------------------------------------------------------------------------------

void listen(Link* link, std::function<void(Event what, const PathStr& id, const PathStr& parent)> told)
{
    if (!link || !link->pipe || link->events.joinable())
        return;
    link->events = std::thread([link, told = std::move(told)] {
        uint8_t e[1024];
        int     errors = 0;
        while (!link->stop) {
            const int n = link->pipe->event(e, sizeof e, 1000);
            if (link->stop)
                break;
            if (n == usb::kTimeout)
                continue;
            if (n == usb::kGone) {
                told(Event::DeviceGone, PathStr(), PathStr());
                break;
            }
            if (n < 0) {
                if (++errors > 20)
                    break;
                os::sleep_ms(250);
                continue;
            }
            errors = 0;
            if (n < 12 || get16(e + 4) != BlockEvent)
                continue;
            const uint16_t code = get16(e + 6);
            const uint32_t what = n >= 16 ? get32(e + 12) : 0;
            // (The ids as the engine reads them: "o<hex>" an object, "s<hex>" a storage.)
            Event      ev   = Event::Other;
            fx::Char   kind = FX_T('o');
            switch (code) {
            case EvObjectAdded: ev = Event::Added; break;
            case EvObjectRemoved: ev = Event::Removed; break;
            case EvObjectInfoChanged:
            case EvObjectPropChanged: ev = Event::Updated; break;
            case EvStoreAdded: ev = Event::Added, kind = FX_T('s'); break;
            case EvStoreRemoved: ev = Event::Removed, kind = FX_T('s'); break;
            case EvStorageInfoChanged: ev = Event::Updated, kind = FX_T('s'); break;
            default: break;
            }
            fx::Char id[16];
            FX_SPRINTF(id, 16, FX_T("%c%X"), (int)kind, (unsigned)what);
            if (trace_on())
                fprintf(stderr, "[mtp] usb event %04X %08X\n", (unsigned)code, (unsigned)what);
            told(ev, ev == Event::Other ? PathStr() : PathStr(id), PathStr());
        }
    });
}

// ---- operations ---------------------------------------------------------------------------

Resp cmd(Link* link, uint16_t op, const std::vector<uint32_t>& params)
{
    return run(link, op, params, nullptr, 0, true, nullptr, nullptr, 0);
}

Resp cmd_read(Link* link, uint16_t op, const std::vector<uint32_t>& params,
              const std::function<bool(const uint8_t*, uint32_t)>& sink, uint32_t piece, bool whole, uint64_t* announced)
{
    if (announced)
        *announced = 0;
    return run(link, op, params, &sink, piece, whole, announced, nullptr, 0);
}

Resp cmd_write(Link* link, uint16_t op, const std::vector<uint32_t>& params, uint64_t total,
               const std::function<bool(uint8_t*, uint32_t)>& source, uint32_t piece)
{
    return run(link, op, params, nullptr, piece, true, nullptr, &source, total);
}

// ---- this computer's side of a transfer ---------------------------------------------------

struct DiskFile::State
{
    os::File f;
};

bool DiskFile::create(const PathStr& path)
{
    close();
    s_ = new State;
    if (s_->f.open_write(path))
        return true;
    close();
    return false;
}

void DiskFile::reserve(uint64_t) {}

bool DiskFile::open(const PathStr& path)
{
    close();
    s_ = new State;
    if (s_->f.open_read(path))
        return true;
    close();
    return false;
}

void DiskFile::info(uint64_t& size, int64_t& mtime) const
{
    os::Info i;
    size  = 0;
    mtime = 0;
    if (s_ && s_->f.info(i)) {
        size  = (uint64_t)i.size;
        mtime = i.mtime;
    }
}

bool DiskFile::write_at(uint64_t at, const uint8_t* p, uint32_t n)
{
    uint32_t put = 0;
    return s_ && s_->f.write_at(at, p, n, put) && put == n;
}

bool DiskFile::read_at(uint64_t at, uint8_t* to, uint32_t n)
{
    uint32_t got = 0;
    return s_ && s_->f.read_at(at, to, n, got) && got == n;
}

void DiskFile::set_mtime(int64_t ticks)
{
    if (s_)
        s_->f.set_mtime(ticks);
}

void DiskFile::close()
{
    delete s_;
    s_ = nullptr;
}

} // namespace sys
} // namespace mtp
} // namespace fx

// File hashes -- see hashes.h.

#include "src/hashes.h"

#include "src/listing.h"
#include "src/shellmenu.h"

#include "globals.dil.h"

#include "dil/crypto/dil_crypto.h"
#include "dil/runtime/dil_after.h"

#include "third_party/miniz/miniz.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <iterator>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace hashes {

namespace {

// ---- reading a file ------------------------------------------------------------------

const DWORD kBuf = 1 << 20;

// One algorithm's running state, fed a buffer at a time.
struct Digest
{
    int                 algo;
    mz_ulong            crc = MZ_CRC32_INIT;
    dil::crypto::Md5    md5;
    dil::crypto::Sha1   sha1;
    dil::crypto::Sha256 sha256;

    explicit Digest(int a) : algo(a) {}
    void feed(const unsigned char* p, DWORD n)
    {
        switch (algo) {
        case Crc32: crc = mz_crc32(crc, p, n); break;
        case Md5: md5.update(p, n); break;
        case Sha1: sha1.update(p, n); break;
        default: sha256.update(p, n); break;
        }
    }
    std::string finish()
    {
        switch (algo) {
        case Crc32: {
            const uint32_t c = (uint32_t)crc;
            return std::string{ (char)(c >> 24), (char)(c >> 16), (char)(c >> 8), (char)c };
        }
        case Md5: return md5.finish();
        case Sha1: return sha1.finish();
        default: return sha256.finish();
        }
    }
};

// `path` opened to be read, with what it is as opened (the cache's key).
HANDLE open_file(const std::wstring& path, int64_t& size, int64_t& mtime)
{
    HANDLE h = ::CreateFileW(long_path(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return h;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(h, &info)) {
        const DWORD err = ::GetLastError();
        ::CloseHandle(h);
        ::SetLastError(err);
        return INVALID_HANDLE_VALUE;
    }
    size  = ((int64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    mtime = ((int64_t)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime;
    return h;
}

// One algorithm: read and fed on this thread. `size`: the file's as opened
// (read_file() comes here for one of a buffer or less).
bool read_one(HANDLE h, int64_t size, int algo, std::string out[kAlgos], const std::atomic<bool>& cancel,
              std::atomic<int64_t>* done)
{
    Digest d(algo);
    // A buffer the file's size (and one more byte: the read after it says the
    // end), 4 KB at least -- not 1 MB for every file. A block that large is
    // the system's to give and take back each time, and a Hash column over a
    // folder of small files asked for one file after file. (One that grew
    // since it was opened is read on in buffers of this size.)
    const DWORD                      len = (DWORD)std::max<int64_t>(4096, std::min<int64_t>(kBuf, size + 1));
    std::unique_ptr<unsigned char[]> buf(new unsigned char[len]);
    int64_t                          so_far = 0;
    for (;;) {
        if (cancel.load())
            return false;
        DWORD got = 0;
        if (!::ReadFile(h, buf.get(), len, &got, nullptr))
            return false;
        if (got == 0)
            break;
        d.feed(buf.get(), got);
        so_far += got;
        if (done)
            done->store(so_far);
    }
    out[algo] = d.finish();
    return true;
}

// Several algorithms: each on a thread of its own over the same buffers (a
// ring of a few), read here. dil::crypto's are plain C++ -- fed one after
// another on one thread, the four went at some 100-150 MB/s together; side by
// side they go at the slowest one's speed (SHA-256's).
bool read_many(HANDLE h, unsigned mask, std::string out[kAlgos], const std::atomic<bool>& cancel, std::atomic<int64_t>* done)
{
    const int kSlots = 4;
    struct Ring
    {
        std::mutex                       m;
        std::condition_variable          cv;
        std::unique_ptr<unsigned char[]> buf[kSlots];
        DWORD                            got[kSlots] = {};
        uint64_t                         produced    = 0;
        uint64_t                         used[kAlgos] = {};
        bool                             eof = false, failed = false;
    } ring;
    for (auto& b : ring.buf)
        b.reset(new unsigned char[kBuf]);
    std::vector<int> algos;
    for (int a = 0; a < kAlgos; ++a)
        if (mask & (1u << a))
            algos.push_back(a);
    std::string              got[kAlgos];
    std::vector<std::thread> feeders;
    for (int a : algos)
        feeders.emplace_back([&ring, &got, a] {
            Digest   d(a);
            uint64_t n = 0;
            for (;;) {
                const unsigned char* b;
                DWORD                len;
                {
                    std::unique_lock<std::mutex> lock(ring.m);
                    ring.cv.wait(lock, [&] { return n < ring.produced || ring.eof || ring.failed; });
                    if (ring.failed)
                        return;
                    if (n >= ring.produced)
                        break;   // the end, all fed
                    b   = ring.buf[n % kSlots].get();
                    len = ring.got[n % kSlots];
                }
                d.feed(b, len);
                {
                    std::lock_guard<std::mutex> lock(ring.m);
                    ring.used[a] = ++n;
                }
                ring.cv.notify_all();
            }
            got[a] = d.finish();
        });
    // The slowest feeder's count: a slot is filled again once all are past it.
    const auto slowest = [&] {
        uint64_t m = ring.produced;
        for (int a : algos)
            m = std::min(m, ring.used[a]);
        return m;
    };
    int64_t so_far = 0;
    bool    ok     = true;
    for (;;) {
        uint64_t slot;
        {
            std::unique_lock<std::mutex> lock(ring.m);
            ring.cv.wait(lock, [&] { return ring.produced - slowest() < (uint64_t)kSlots || cancel.load(); });
            slot = ring.produced % kSlots;
        }
        DWORD n = 0;
        if (cancel.load() || !::ReadFile(h, ring.buf[slot].get(), kBuf, &n, nullptr)) {
            ok = false;
            break;
        }
        if (n == 0)
            break;
        {
            std::lock_guard<std::mutex> lock(ring.m);
            ring.got[slot] = n;
            ++ring.produced;
        }
        ring.cv.notify_all();
        so_far += n;
        if (done)
            done->store(so_far);
    }
    const DWORD err = ::GetLastError();
    {
        std::lock_guard<std::mutex> lock(ring.m);
        (ok ? ring.eof : ring.failed) = true;
    }
    ring.cv.notify_all();
    for (auto& t : feeders)
        t.join();
    ::SetLastError(err);
    if (!ok)
        return false;
    for (int a : algos)
        out[a] = got[a];
    return true;
}

// `path` read once, each algorithm of `mask` (1 << Algo) fed from the same
// buffers. `size` and `mtime` are what the file is as it was opened (the
// cache's key). `done`, when given, follows the bytes read. False when it
// could not be opened or read, or `cancel` was set (GetLastError says why).
bool read_file(const std::wstring& path, unsigned mask, std::string out[kAlgos], const std::atomic<bool>& cancel,
               int64_t& size, int64_t& mtime, std::atomic<int64_t>* done = nullptr)
{
    HANDLE h = open_file(path, size, mtime);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    int algo = -1, count = 0;
    for (int a = 0; a < kAlgos; ++a)
        if (mask & (1u << a)) {
            algo = a;
            ++count;
        }
    // One algorithm over a file of more than one buffer: through the ring too,
    // its one feeder hashing a buffer while the next is read. Read and hashed
    // in turn on one thread, the disk stood idle while it hashed and the CPU
    // while it read. (A file of one buffer or less: here, no thread for it.)
    const bool  ok  = count == 0                     ? true
                      : count == 1 && size <= kBuf ? read_one(h, size, algo, out, cancel, done)
                                                   : read_many(h, mask, out, cancel, done);
    const DWORD err = ::GetLastError();
    ::CloseHandle(h);
    ::SetLastError(err);
    return ok;
}

// ---- what was worked out ---------------------------------------------------------------

struct Kept
{
    int64_t     size, mtime;
    std::string digest;
};
std::mutex                              g_keep_m;
std::unordered_map<std::wstring, Kept> g_keep;   // path + '|' + algo digit

std::wstring key_of(const std::wstring& path, int algo) { return path + L'|' + (wchar_t)(L'0' + algo); }

void keep(const std::wstring& path, int64_t size, int64_t mtime, int algo, const std::string& digest)
{
    std::lock_guard<std::mutex> lock(g_keep_m);
    if (g_keep.size() >= 200000)
        g_keep.clear();   // (some 30 MB by then: started again rather than tracked by age)
    g_keep[key_of(path, algo)] = Kept{ size, mtime, digest };
}

// ---- the column's worker ------------------------------------------------------------

struct Queued
{
    int      pane;
    uint32_t gen;
    int      algo;
    int      lanes;   // how many of the pane's are read at once
    Job      job;
};

// A file being read by a worker, for what it was asked.
struct Running
{
    int                                pane;
    uint32_t                           gen;
    int                                algo;
    std::wstring                       path;
    std::shared_ptr<std::atomic<bool>> cancel;
    bool                               wanted;   // (want()'s own, while it looks)
};

const int kMaxWorkers = 4;

std::mutex              g_m;
std::condition_variable g_more;
std::deque<Queued>      g_queue;
std::list<Running>      g_running;
int                     g_workers = 0;
std::atomic<DoneFn>     g_done{ nullptr };
std::atomic<KeptFn>     g_kept{ nullptr };

// The first job asked whose pane has a lane free (g_m held).
std::deque<Queued>::iterator next_job()
{
    if (g_running.empty())
        return g_queue.begin();
    std::vector<std::pair<int, int>> busy;   // pane, files being read
    for (const Running& r : g_running) {
        bool found = false;
        for (auto& b : busy)
            if (b.first == r.pane) {
                ++b.second;
                found = true;
            }
        if (!found)
            busy.push_back({ r.pane, 1 });
    }
    for (auto it = g_queue.begin(); it != g_queue.end(); ++it) {
        int n = 0;
        for (const auto& b : busy)
            if (b.first == it->pane)
                n = b.second;
        if (n < std::max(1, it->lanes))
            return it;
    }
    return g_queue.end();
}

// Workers enough for `lanes` (g_m held).
void start_workers(int lanes);

// Whether `j` is being read for the pane in this gen and algo already, and
// that one marked as still wanted (g_m held). Not a read already told to stop
// (its result is dropped: the file is queued again).
bool running_for(int pane, uint32_t gen, int algo, const Job& j)
{
    for (Running& r : g_running)
        if (r.pane == pane && r.gen == gen && r.algo == algo && r.path == j.path && !r.cancel->load()) {
            r.wanted = true;
            return true;
        }
    return false;
}

void worker()
{
    for (;;) {
        Queued                             q;
        std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
        std::list<Running>::iterator       me;
        {
            std::unique_lock<std::mutex> lock(g_m);
            std::deque<Queued>::iterator it;
            g_more.wait(lock, [&] { return (it = next_job()) != g_queue.end(); });
            q = std::move(*it);
            g_queue.erase(it);
            me = g_running.insert(g_running.end(), Running{ q.pane, q.gen, q.algo, q.job.path, cancel, false });
        }
        std::string out[kAlgos];
        int64_t     size = q.job.size, mtime = q.job.mtime;
        const bool  ok   = read_file(q.job.path, 1u << q.algo, out, *cancel, size, mtime);
        bool        cancelled;
        {
            std::lock_guard<std::mutex> lock(g_m);
            cancelled = cancel->load();
            g_running.erase(me);
        }
        g_more.notify_all();   // a lane is free
        if (cancelled)
            continue;
        if (ok)
            keep(q.job.path, size, mtime, q.algo, out[q.algo]);
        const std::string digest = ok ? out[q.algo] : std::string();
        dil::post([q, size, mtime, digest] {
            if (DoneFn fn = g_done.load())
                fn(q.pane, q.gen, q.algo, q.job.path, size, mtime, digest);
        });
    }
}

// ---- the window ------------------------------------------------------------------------

const char* const kNames[kAlgos] = { "CRC-32", "MD5", "SHA-1", "SHA-256" };

std::wstring                       g_win_path;
int64_t                            g_win_size = 0;
uint32_t                           g_win_gen  = 0;
std::shared_ptr<std::atomic<bool>> g_win_cancel;
dil::TimerHandle                   g_win_tick;
std::string                        g_hex[kAlgos];   // what the window shows, "" before Compute
std::string                        g_verify;        // what Verify holds

const std::string& hex_now(int a) { return g_hex[a]; }

void set_hex(int a, const std::string& text)
{
    g_hex[a] = text;
    if (a == Crc32)
        ui::Hash::set_crc32(text);
    else if (a == Md5)
        ui::Hash::set_md5(text);
    else if (a == Sha1)
        ui::Hash::set_sha1(text);
    else
        ui::Hash::set_sha256(text);
}

void say_status(const std::string& text, bool failed)
{
    ui::Hash::set_status(text);
    ui::Hash::set_failed(failed);
}

void say_verdict();

void clear_results()
{
    for (int a = 0; a < kAlgos; ++a)
        set_hex(a, "");
    say_status("", false);
    ui::Hash::set_progress(0.0);
    say_verdict();
}

} // namespace

std::string hex(const std::string& digest)
{
    static const char d[] = "0123456789abcdef";
    std::string       out;
    out.reserve(digest.size() * 2);
    for (unsigned char c : digest) {
        out += d[c >> 4];
        out += d[c & 15];
    }
    return out;
}

bool cached(const std::wstring& path, int64_t size, int64_t mtime, int algo, std::string& digest)
{
    std::lock_guard<std::mutex> lock(g_keep_m);
    const auto                  it = g_keep.find(key_of(path, algo));
    if (it == g_keep.end() || it->second.size != size || it->second.mtime != mtime)
        return false;
    digest = it->second.digest;
    return true;
}

namespace {

void start_workers(int lanes)
{
    const int want_n = std::min(kMaxWorkers, std::max(1, lanes));
    while (g_workers < want_n) {
        ++g_workers;
        std::thread(worker).detach();
    }
}

} // namespace

void want(int pane, uint32_t gen, int algo, std::vector<Job> jobs, int lanes)
{
    {
        std::lock_guard<std::mutex> lock(g_m);
        // (One pass: erased one by one, the asks of two windows side by side
        // in the queue were moved over and over.)
        g_queue.erase(std::remove_if(g_queue.begin(), g_queue.end(), [pane](const Queued& q) { return q.pane == pane; }),
                      g_queue.end());
        for (Running& r : g_running)
            r.wanted = false;
        for (Job& j : jobs) {
            if (running_for(pane, gen, algo, j))
                continue;   // being read already, for this very ask
            g_queue.push_back(Queued{ pane, gen, algo, lanes, std::move(j) });
        }
        // Being read for the pane and no longer asked (or asked in another
        // gen or algorithm, whose digest the pane would drop): stopped.
        for (Running& r : g_running)
            if (r.pane == pane && !r.wanted)
                r.cancel->store(true);
        if (!g_queue.empty())
            start_workers(lanes);
    }
    g_more.notify_all();
}

void want_front(int pane, uint32_t gen, int algo, std::vector<Job> jobs, int lanes)
{
    if (jobs.empty())
        return;
    {
        std::lock_guard<std::mutex> lock(g_m);
        std::unordered_set<std::wstring> paths;
        paths.reserve(jobs.size() * 2);
        for (const Job& j : jobs)
            paths.insert(j.path);
        g_queue.erase(std::remove_if(g_queue.begin(), g_queue.end(),
                                     [&](const Queued& q) { return q.pane == pane && paths.count(q.job.path) != 0; }),
                      g_queue.end());
        std::vector<Queued> front;
        front.reserve(jobs.size());
        for (Job& j : jobs)
            if (!running_for(pane, gen, algo, j))
                front.push_back(Queued{ pane, gen, algo, lanes, std::move(j) });
        g_queue.insert(g_queue.begin(), std::make_move_iterator(front.begin()), std::make_move_iterator(front.end()));
        if (!g_queue.empty())
            start_workers(lanes);
    }
    g_more.notify_all();
}

void on_done(DoneFn fn) { g_done.store(fn); }
void on_kept(KeptFn fn) { g_kept.store(fn); }

std::shared_ptr<Many> many(std::vector<Job> jobs, int algo, std::function<void(std::vector<std::string>)> done)
{
    auto out  = std::make_shared<std::vector<std::string>>(jobs.size());
    bool read = false;
    for (size_t i = 0; i < jobs.size(); ++i)
        read = !cached(jobs[i].path, jobs[i].size, jobs[i].mtime, algo, (*out)[i]) || read;
    if (!read) {
        done(std::move(*out));
        return nullptr;
    }
    auto ctl = std::make_shared<Many>();
    std::thread([jobs = std::move(jobs), algo, out, ctl, done = std::move(done)] {
        for (size_t i = 0; i < jobs.size() && !ctl->cancel.load(); ++i) {
            if ((*out)[i].empty()) {
                std::string got[kAlgos];
                int64_t     size = 0, mtime = 0;
                if (read_file(jobs[i].path, 1u << algo, got, ctl->cancel, size, mtime)) {
                    keep(jobs[i].path, size, mtime, algo, got[algo]);
                    (*out)[i] = got[algo];
                }
            }
            ctl->files.store((int)i + 1);
        }
        if (ctl->cancel.load())
            return;
        dil::post([out, ctl, done] {
            if (!ctl->cancel.load())
                done(std::move(*out));
        });
    }).detach();
    return ctl;
}

void open(const std::wstring& path, int64_t size, int64_t mtime, const std::string& size_text, const std::string& time_text)
{
    (void)mtime;
    cancel();
    g_win_path = path;
    g_win_size = size;
    g_verify.clear();
    const size_t cut = path.find_last_of(L'\\');
    ui::Hash::set_name(narrow(cut == std::wstring::npos ? path : path.substr(cut + 1)));
    ui::Hash::set_where(narrow(cut == std::wstring::npos ? std::wstring() : path.substr(0, cut)));
    ui::Hash::set_info(time_text.empty() ? size_text : size_text + "  \xC2\xB7  Modified " + time_text);
    clear_results();
    ui::Hash::set_openSerial(ui::Hash::openSerial() + 1);
}

void compute()
{
    if (g_win_path.empty() || ui::Hash::running())
        return;
    clear_results();
    ui::Hash::set_running(true);
    say_status("Reading the file... 0%", false);
    const uint32_t gen    = ++g_win_gen;
    auto           cancel = std::make_shared<std::atomic<bool>>(false);
    auto           done   = std::make_shared<std::atomic<int64_t>>(0);
    g_win_cancel          = cancel;
    // The bar follows the bytes read, a few times a second.
    const int64_t total = g_win_size;
    g_win_tick          = dil::every(100, [done, total] {
        if (total <= 0)
            return;
        // (A file grown since it was listed is read past `total`: held at 100 %.)
        const double f = std::min(1.0, (double)done->load() / (double)total);
        ui::Hash::set_progress(f);
        say_status("Reading the file... " + std::to_string((int)(f * 100.0)) + "%", false);
    });
    const std::wstring path = g_win_path;
    std::thread([gen, cancel, done, path] {
        auto       out  = std::make_shared<std::array<std::string, kAlgos>>();
        int64_t    size = 0, mtime = 0;
        const bool ok   = read_file(path, (1u << kAlgos) - 1, out->data(), *cancel, size, mtime, done.get());
        const DWORD err = ok ? 0 : ::GetLastError();
        if (ok)
            for (int a = 0; a < kAlgos; ++a)
                keep(path, size, mtime, a, (*out)[a]);
        dil::post([gen, ok, err, out] {
            if (gen != g_win_gen)
                return;   // cancelled, or another file since
            g_win_tick.cancel();
            ui::Hash::set_running(false);
            ui::Hash::set_progress(0.0);
            if (!ok) {
                say_status(err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND ? "The file is gone"
                           : err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION
                               ? "The file could not be read (no access, or in use)"
                               : "The file could not be read",
                           true);
                return;
            }
            say_status("", false);
            for (int a = 0; a < kAlgos; ++a)
                set_hex(a, hex((*out)[a]));
            say_verdict();
            // Kept: a Hash column showing the file takes its hash now, not at its next scroll.
            if (KeptFn fn = g_kept.load())
                fn();
        });
    }).detach();
}

void cancel()
{
    if (g_win_cancel)
        g_win_cancel->store(true);
    g_win_cancel.reset();
    ++g_win_gen;
    g_win_tick.cancel();
    if (ui::Hash::running()) {
        ui::Hash::set_running(false);
        ui::Hash::set_progress(0.0);
        say_status("", false);
    }
}

void copy(const std::string& text) { shell::copy_text(widen(text)); }

void copy_all()
{
    std::string text;
    for (int a = 0; a < kAlgos; ++a)
        text += std::string(kNames[a]) + ": " + hex_now(a) + (a + 1 < kAlgos ? "\r\n" : "");
    copy(text);
}

namespace {

int algo_of_len(size_t n) { return n == 8 ? Crc32 : n == 32 ? Md5 : n == 40 ? Sha1 : n == 64 ? Sha256 : -1; }
bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
char lower_hex(char c) { return c >= 'A' && c <= 'F' ? (char)(c - 'A' + 'a') : c; }
bool is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

} // namespace

int verdict_of(const std::string& text, const std::string have[kAlgos])
{
    // All of it a hash, spaces anywhere (typed in groups, or pasted wrapped).
    std::string t;
    bool        all_hex = true;
    for (char c : text) {
        if (is_blank(c))
            continue;
        c = lower_hex(c);
        all_hex = all_hex && is_hex(c);
        t += c;
    }
    if (t.empty())
        return -1;
    if (!all_hex || algo_of_len(t.size()) < 0) {
        // A checksum file's line: its first word that is a hash.
        std::string found;
        size_t      at = 0;
        while (found.empty() && at < text.size()) {
            while (at < text.size() && is_blank(text[at]))
                ++at;
            size_t end = at;
            while (end < text.size() && !is_blank(text[end]))
                ++end;
            std::string word;
            bool        hex_word = end > at;
            for (size_t k = at; k < end && hex_word; ++k) {
                const char c = lower_hex(text[k]);
                hex_word     = is_hex(c);
                word += c;
            }
            if (hex_word && algo_of_len(word.size()) >= 0)
                found = word;
            at = end;
        }
        if (found.empty())
            return -2;
        t = found;
    }
    const int algo = algo_of_len(t.size());
    if (have[algo].empty())
        return -3;
    return have[algo] == t ? algo : 10 + algo;
}

void verify(const std::string& text)
{
    g_verify = text;
    say_verdict();
}

namespace {

void say_verdict()
{
    const int v = verdict_of(g_verify, g_hex);
    ui::Hash::set_verdict(v == -1   ? std::string()
                          : v == -2 ? std::string("Not a CRC-32, MD5, SHA-1 or SHA-256 hash")
                          : v == -3 ? std::string("Press Compute to check it")
                          : v >= 10 ? "Does not match the " + std::string(kNames[v - 10])
                                    : "Matches the " + std::string(kNames[v]));
    ui::Hash::set_verdictState(v >= 0 && v < 10 ? 1 : v >= 10 || v == -2 ? 2 : 0);
}

} // namespace

} // namespace hashes
} // namespace fx

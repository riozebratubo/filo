// Finding by name under a folder -- see walk.h.

#include "src/os.h"

#include "src/walk.h"
#include "src/mtp.h"
#include "src/watch.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <cwchar>
#include <deque>
#include <mutex>
#include <thread>

namespace fx {

namespace {

// What the threads of one walk share.
struct Shared
{
    fx::PathStr                                    root;
    fx::PathStr                                    needle;
    bool                                           partial = false;
    uint32_t                                       skip    = 0;
    bool                                           hide_ext = false;   // match a file's name without its extension
    std::shared_ptr<std::atomic<bool>>             cancel;
    std::function<void(std::shared_ptr<Found>)>    on_chunk;
    std::function<void()>                          on_done;

    std::mutex               m;
    std::condition_variable  more;
    std::deque<fx::PathStr>  todo;       // folders to read, relative to the root
    int                      busy  = 0;  // threads reading one
    int                      alive = 0;  // threads not yet returned
    int                      threads = 1;
};

// The hidden folder an "Extract here" unpacks into before its items are moved
// in (src/jobs.cpp kStagePrefix):
// never shown, and never searched -- the list leaves it out (bridge staging()),
// and a search showed what was being unpacked in it.
bool staging_folder(uint32_t attrs, const fx::Char* name, int len)
{
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY))
        return false;
    for (const fx::Char* prefix : { FX_T(".filo-extract-") }) {
        const int n = (int)wcslen(prefix);
        if (len > n && wcsncmp(name, prefix, (size_t)n) == 0)
            return true;
    }
    return false;
}

void flush(Shared& s, std::shared_ptr<Found>& chunk)
{
    if (chunk && !chunk->entries.empty() && !s.cancel->load())
        s.on_chunk(chunk);
    chunk = std::make_shared<Found>();
}

void worker(std::shared_ptr<Shared> sp)
{
    Shared& s = *sp;
    using clock = std::chrono::steady_clock;
    std::shared_ptr<Found>    chunk = std::make_shared<Found>();
    auto                      sent  = clock::now();
    std::vector<fx::PathStr>  subs;

    for (;;) {
        fx::PathStr rel;
        {
            std::unique_lock<std::mutex> lock(s.m);
            // Nothing to read now, and another thread is reading (a slow
            // share, a huge folder): what was found goes out before waiting --
            // it was held until this thread got a folder again, or the end.
            if (s.todo.empty() && s.busy > 0 && !chunk->entries.empty()) {
                lock.unlock();
                flush(s, chunk);
                sent = clock::now();
                lock.lock();
            }
            s.more.wait(lock, [&] { return !s.todo.empty() || s.busy == 0 || s.cancel->load(); });
            if (s.cancel->load() || s.todo.empty())
                break;   // cancelled, or nothing left and nobody reading: the walk is over
            rel = std::move(s.todo.front());
            s.todo.pop_front();
            ++s.busy;
        }

        fx::PathStr dir = s.root;
        if (!rel.empty()) {
            if (dir.back() != FX_T('\\'))
                dir += FX_T('\\');
            dir += rel;
        }
        subs.clear();
        uint32_t here = 0xFFFFFFFFu;   // this folder's place in the chunk's dirs, once it has a match
        // Each entry matched as it is read: only what matches is copied (every
        // name of every folder was copied into a Listing first).
        // Not under a folder Filo is renaming, moving or deleting right now
        // (watch::hold_off, as the folder sizes' walk): this read's handle
        // there failed the rename ("open in another program"). Such a folder
        // is passed over; the search's watch says what comes of it after.
        const watch::Reading reading(dir);
        if (reading.ok())
            visit_dir(dir, *s.cancel, [&](const DirEntry& d) {
            const fx::Char* name   = d.name;
            const bool     is_dir = (d.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if ((d.attrs & s.skip) || staging_folder(d.attrs, name, d.len))
                return;
            if (is_dir && !(d.attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
                fx::PathStr sub = rel;
                if (!sub.empty())
                    sub += FX_T('\\');
                sub.append(name, (size_t)d.len);
                subs.push_back(std::move(sub));
            }
            const int shown = s.hide_ext && !is_dir && d.ext > 0 && d.ext < d.len ? d.ext : d.len;
            const int kind  = match(name, shown, s.needle.data(), (int)s.needle.size(), s.partial);
            if (!kind)
                return;
            if (here == 0xFFFFFFFFu) {
                here = (uint32_t)chunk->dirs.size();
                chunk->dirs.push_back(rel);
            }
            Entry copy{};
            copy.name  = (uint32_t)chunk->names.size();
            copy.len   = (uint16_t)d.len;
            copy.ext   = (uint16_t)d.ext;
            copy.attrs = d.attrs;
            copy.flags = 0;
            copy.size  = d.size;
            copy.mtime = d.mtime;
            copy.ctime = d.ctime;
            chunk->names.insert(chunk->names.end(), name, name + d.len);
            chunk->entries.push_back(copy);
            chunk->dir_of.push_back(here);
            chunk->kind.push_back((uint8_t)kind);
        });
        // Waiting threads are woken for the folders there are to read, one
        // each -- not all of them for every folder read (most of a deep walk's
        // folders have no subfolder, and every thread woke to find nothing).
        // All of them only when the walk may be over: nothing left, nobody reading.
        size_t added = subs.size();
        bool   over  = false;
        {
            std::lock_guard<std::mutex> lock(s.m);
            for (fx::PathStr& sub : subs)
                s.todo.push_back(std::move(sub));
            --s.busy;
            over = s.busy == 0 && s.todo.empty();
        }
        if (over || added >= (size_t)s.threads)
            s.more.notify_all();
        else
            for (; added > 0; --added)
                s.more.notify_one();

        const auto now = clock::now();
        if (chunk->entries.size() >= 512 ||
            (!chunk->entries.empty() && std::chrono::duration_cast<std::chrono::milliseconds>(now - sent).count() >= 80)) {
            flush(s, chunk);
            sent = now;
        }
    }
    flush(s, chunk);

    bool last = false;
    {
        std::lock_guard<std::mutex> lock(s.m);
        last = --s.alive == 0;
    }
    s.more.notify_all();
    if (last && !s.cancel->load())
        s.on_done();
}

// A phone's or camera's folder (src/mtp.h): one walk through Filo's engine,
// which keeps what it walked -- the next search under it asks the device
// nothing. Matched as a disk's walk matches.
void walk_device(std::shared_ptr<Shared> sp)
{
    std::thread([sp] {
        Shared&                s     = *sp;
        using clock                  = std::chrono::steady_clock;
        std::shared_ptr<Found> chunk = std::make_shared<Found>();
        auto                   sent  = clock::now();
        const bool done = mtp::walk(s.root, *s.cancel, [&](const fx::PathStr& rel, const Listing& l) {
            uint32_t here = 0xFFFFFFFFu;
            for (const Entry& e : l.entries) {
                if (e.attrs & s.skip)
                    continue;
                const fx::Char* name  = l.name(e);
                const int      shown = s.hide_ext && !Listing::is_dir(e) && e.ext > 0 && e.ext < e.len ? e.ext : e.len;
                const int      kind  = match(name, shown, s.needle.data(), (int)s.needle.size(), s.partial);
                if (!kind)
                    continue;
                if (here == 0xFFFFFFFFu) {
                    here = (uint32_t)chunk->dirs.size();
                    chunk->dirs.push_back(rel);
                }
                Entry copy = e;
                copy.name  = (uint32_t)chunk->names.size();
                chunk->names.insert(chunk->names.end(), name, name + e.len);
                chunk->entries.push_back(copy);
                chunk->dir_of.push_back(here);
                chunk->kind.push_back((uint8_t)kind);
            }
            const auto now = clock::now();
            if (chunk->entries.size() >= 512 ||
                (!chunk->entries.empty() && std::chrono::duration_cast<std::chrono::milliseconds>(now - sent).count() >= 80)) {
                flush(s, chunk);
                sent = now;
            }
        });
        flush(s, chunk);
        // Ended either way (a disk's walk ends past folders it cannot read too):
        // the device unplugged or locked part way leaves what was found, not
        // "Looking..." for ever.
        if (!s.cancel->load())
            s.on_done();
        (void)done;
    }).detach();
}

} // namespace

void walk(const fx::PathStr& root, const fx::PathStr& needle, bool partial,
          std::shared_ptr<std::atomic<bool>> cancel, std::function<void(std::shared_ptr<Found>)> on_chunk,
          std::function<void()> on_done, int threads, uint32_t skip_attrs, bool hide_ext)
{
    auto s      = std::make_shared<Shared>();
    s->root     = root;
    s->needle   = needle;
    s->hide_ext = hide_ext && !is_pattern(needle.data(), (int)needle.size());
    s->partial  = partial;
    s->skip     = skip_attrs;
    s->cancel   = std::move(cancel);
    s->on_chunk = std::move(on_chunk);
    s->on_done  = std::move(on_done);
    if (mtp::is_mtp(root)) {
        walk_device(s);
        return;
    }
    s->todo.push_back(fx::PathStr());
    const int n = threads < 1 ? 1 : threads;
    s->alive    = n;   // before the first thread runs: they count themselves out
    s->threads  = n;
    for (int i = 0; i < n; ++i)
        std::thread(worker, s).detach();
}

} // namespace fx

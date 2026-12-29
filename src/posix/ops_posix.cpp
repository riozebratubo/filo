// The quick file operations (src/ops.h) on Linux and macOS: a new item, a
// rename, many renames -- each on a thread of its own over the item's own
// calls (src/posix/fileops_posix.h), and asked about when it does not work
// (src/posix/ask_posix.h: again, or as the administrator).
// The clipboard's half is with the window system's (src/linux/bridge_linux.cpp).
//
// An item on a phone or a camera (src/mtp.h) is the phone engine's to make
// and to rename: its path is no path of the disk's.
#include "src/ops.h"
#include "src/work.h"

#include "src/bridge.h"
#include "src/listing.h"
#include "src/mtp.h"
#include "src/posix/ask_posix.h"
#include "src/posix/fileops_posix.h"
#include "src/posix/os_posix.h"
#include "src/watch.h"

#include "dil/runtime/dil.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <mutex>
#include <thread>
#include <unordered_map>

#include <sys/stat.h>
#include <unistd.h>

namespace fx {
namespace ops {

namespace {

bool there(const PathStr& p)
{
    struct stat st;
    return ::lstat(p.c_str(), &st) == 0;
}

bool same_item(const PathStr& a, const PathStr& b)
{
    struct stat x, y;
    return ::lstat(a.c_str(), &x) == 0 && ::lstat(b.c_str(), &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

PathStr folder_of(const PathStr& p)   // (with its '/')
{
    const size_t cut = p.find_last_of('/');
    return cut == PathStr::npos ? PathStr() : p.substr(0, cut + 1);
}

PathStr leaf_of(const PathStr& p)
{
    const size_t cut = p.find_last_of('/');
    return cut == PathStr::npos ? p : p.substr(cut + 1);
}

PathStr in_dir(const PathStr& dir, const PathStr& name)
{
    PathStr path = dir;
    if (!path.empty() && path.back() != '/')
        path += '/';
    return path + name;
}

void say(const std::string& text, int ms = 6000)
{
    dil::post([text, ms] { bridge::note(0, text, ms); });
}

// The failure, said in the status bar (the question was answered Cancel, or
// was never asked: it says nothing of its own).
void say_error(const std::string& what, int error)
{
    if (error != 0 && error != ECANCELED)
        say(what + ": " + pask::words(error), 8000);
}

// A device's operation that did not work, with the device's own word for it.
void say_device_error(const std::string& what, const PathStr& error)
{
    say(what + (error.empty() ? std::string() : ": " + error), 8000);
}

// A device's folder: its names as the engine keeps them, in upper case (a
// phone's storage finds a name whatever its case).
std::unordered_map<PathStr, bool> device_names(const PathStr& dir)
{
    std::unordered_map<PathStr, bool> out;
    Listing                           l;
    std::atomic<bool>                 never(false);
    if (mtp::list(dir, l, never))
        for (const Entry& e : l.entries) {
            PathStr n(l.name(e), e.len);
            os::upper(n);
            out.emplace(std::move(n), true);
        }
    return out;
}

PathStr device_key(PathStr name)
{
    os::upper(name);
    return name;
}

} // namespace

PathStr free_name(const PathStr& dir, const PathStr& stem, const PathStr& ext)
{
    for (int n = 1; n < 10000; ++n) {
        const PathStr name = n == 1 ? stem + ext : stem + " (" + std::to_string(n) + ")" + ext;
        if (!there(in_dir(dir, name)))
            return name;
    }
    return stem + ext;
}

void new_item(const PathStr& dir, const PathStr& name, bool folder, MadeDone done)
{
    if (mtp::is_mtp(dir)) {
        work::run("ops_posix: new_item", [dir, name, folder, done] {
            PathStr made, error;
            bool    ok = false;
            if (device_names(dir).count(device_key(name)))
                say("Not made: an item called " + name + " is already there");
            else {
                ok = folder ? mtp::make_folder(dir, name, made, error) : mtp::make_file(dir, name, made, error);
                if (!ok)
                    say_device_error("Could not make " + name, error);
            }
            // The path the device gave it (the engine's own), not the one asked for.
            if (done)
                dil::post([done, ok, made] { done(ok, made); });
        });
        return;
    }
    work::run("ops_posix: new_item", [dir, name, folder, done] {
        const PathStr path = in_dir(dir, name);
        bool          ok   = false;
        // A name something has now is refused: a redo's item is that one, or none.
        if (there(path))
            say("Not made: an item called " + name + " is already there");
        else {
            pask::Doer doer(folder ? "New folder" : "New file", false, nullptr);
            ok = doer.run(
                     "Could not make \"" + name + "\" in " + dir,
                     [&] { return folder ? pfile::make_dir(path) : pfile::make_file(path); },
                     [&](pfile::Elevated& r) { return folder ? r.make_dir(path) : r.make_file(path); }) == pask::Doer::Ok;
        }
        if (done)
            dil::post([done, ok, path] { done(ok, path); });
    });
}

// New items one at a time: the next one's free name is looked for once the
// one before is made.
static std::mutex g_new_m;

void new_free_item(const PathStr& dir, const PathStr& stem, const PathStr& ext, bool folder,
                   std::function<void(bool ok, const PathStr& name)> done)
{
    work::run("ops_posix: new_item", [dir, stem, ext, folder, done] {
        std::lock_guard<std::mutex> g(g_new_m);
        // A device's folder: the first name it does not have, made by the engine.
        if (mtp::is_mtp(dir)) {
            const auto taken = device_names(dir);
            PathStr    name;
            for (int n = 1; n < 10000; ++n) {
                name = n == 1 ? stem + ext : stem + " (" + std::to_string(n) + ")" + ext;
                if (!taken.count(device_key(name)))
                    break;
            }
            PathStr    made, error;
            const bool ok = folder ? mtp::make_folder(dir, name, made, error) : mtp::make_file(dir, name, made, error);
            if (!ok)
                say_device_error("Could not make " + name, error);
            if (done)
                dil::post([done, ok, name] { done(ok, name); });
            return;
        }
        pask::Doer doer(folder ? "New folder" : "New file", false, nullptr);
        PathStr    name;
        bool       ok = false;
        for (int tries = 0; tries < 8 && !ok; ++tries) {
            name               = free_name(dir, stem, ext);
            const PathStr path = in_dir(dir, name);
            bool          taken = false;   // by another program, between the look and the making
            const auto    r     = doer.run(
                "Could not make \"" + name + "\" in " + dir,
                [&] {
                    const int e = folder ? pfile::make_dir(path) : pfile::make_file(path);
                    taken       = e == EEXIST;
                    return taken ? 0 : e;
                },
                [&](pfile::Elevated& root) {
                    const int e = folder ? root.make_dir(path) : root.make_file(path);
                    taken       = e == EEXIST;
                    return taken ? 0 : e;
                });
            if (r != pask::Doer::Ok)
                break;
            ok = !taken;
        }
        if (done)
            dil::post([done, ok, name] { done(ok, name); });
    });
}

void rename(const PathStr& path, const PathStr& new_name, Done done)
{
    if (mtp::is_mtp(path)) {
        work::run("ops_posix: rename", [path, new_name, done] {
            PathStr    made, error;
            const bool ok = mtp::rename(path, new_name, made, error);
            if (!ok)
                say_device_error("Could not rename to " + new_name, error);
            if (done)
                dil::post([done, ok] { done(ok); });
        });
        return;
    }
    work::run("ops_posix: rename", [path, new_name, done] {
        const PathStr to = folder_of(path) + new_name;
        bool          ok = false;
        if (to == path)
            ok = true;
        else if (new_name.empty() || new_name.find('/') != PathStr::npos || new_name == "." || new_name == "..")
            say("Not renamed: \"" + new_name + "\" cannot be a name");
        else if (there(to) && !same_item(path, to))
            say("Not renamed: an item called " + new_name + " is already there");
        else {
            // Filo's own watches under a folder renamed follow it.
            watch::Hold hold = watch::hold_off({ path });
            pask::Doer  doer("Rename", false, nullptr);
            ok = doer.run(
                     "Could not rename \"" + leaf_of(path) + "\" to \"" + new_name + "\"",
                     [&] { return pfile::rename_item(path, to, false); },
                     [&](pfile::Elevated& r) { return r.rename_item(path, to, false); }) == pask::Doer::Ok;
            if (ok)
                hold.moved(path, to);
        }
        if (done)
            dil::post([done, ok] { done(ok); });
    });
}

void rename_many(std::vector<std::pair<PathStr, PathStr>> pairs, ManyDone done)
{
    work::run("ops_posix: rename_many", [pairs, done]() mutable {
        using Pair = std::pair<PathStr, PathStr>;
        // A device's items are renamed by the engine (in their folder: a
        // rename never moves them); no watch of the disk's is on them.
        const bool  device = !pairs.empty() && mtp::is_mtp(pairs[0].first);
        watch::Hold hold;
        if (!device) {
            std::vector<PathStr> from;
            for (const auto& pr : pairs)
                from.push_back(pr.first);
            hold = watch::hold_off(from);
        }
        const size_t n = pairs.size();
        // Each to its new name beside where it is now (see src/ops.h).
        for (auto& pr : pairs)
            pr.second = folder_of(pr.first) + leaf_of(pr.second);
        // The deepest first: an item under a folder of the batch is renamed
        // while that folder still has the name its path says.
        std::stable_sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) {
            return std::count(a.first.begin(), a.first.end(), '/') > std::count(b.first.begin(), b.first.end(), '/');
        });
        // Each item is renamed once, straight to its new name, in an order in
        // which that name is free: an item whose new name another of them
        // still has waits for that one. Only a ring of names ("a" to "b", "b"
        // to "a") needs one of its items out of the way first, under a
        // temporary name in its folder.
        std::unordered_map<PathStr, size_t> by_name;
        for (size_t i = 0; i < n; ++i)
            if (pairs[i].first != pairs[i].second)
                by_name.emplace(pairs[i].first, i);
        const size_t        kNone = (size_t)-1;
        std::vector<size_t> holder(n, kNone);   // the item that has this one's new name now
        for (size_t i = 0; i < n; ++i) {
            if (pairs[i].first == pairs[i].second)
                continue;
            const auto it = by_name.find(pairs[i].second);
            if (it != by_name.end() && it->second != i)
                holder[i] = it->second;
        }
        std::vector<PathStr> now(n);             // where each item is at this moment
        for (size_t i = 0; i < n; ++i)
            now[i] = pairs[i].first;
        std::vector<uint8_t> state(n, 0);        // 0 to do, 1 waiting on its holder, 2 renamed, 3 not
        pask::Doer           doer("Rename", n > 1, nullptr);
        bool                 stopped = false;
        int                  temps   = 0;
        auto move_to = [&](size_t i, const PathStr& to, bool asked) {
            const PathStr from = now[i];
            if (device) {
                // (A name that is taken is the device's own to refuse.)
                PathStr    made, error;
                const bool ok = mtp::rename(from, leaf_of(to), made, error);
                if (ok)
                    now[i] = to;
                return ok;
            }
            int           e    = 0;
            if (there(to) && !same_item(from, to))
                e = EEXIST;
            bool ok = false;
            if (e == 0 && asked) {
                const auto r = doer.run(
                    "Could not rename \"" + leaf_of(pairs[i].first) + "\" to \"" + leaf_of(to) + "\"",
                    [&] { return pfile::rename_item(from, to, false); },
                    [&](pfile::Elevated& root) { return root.rename_item(from, to, false); });
                ok      = r == pask::Doer::Ok;
                stopped = stopped || r == pask::Doer::Cancelled;
            } else if (e == 0)
                ok = pfile::rename_item(from, to, false) == 0;
            if (ok)
                now[i] = to;
            return ok;
        };
        // (The items that wait on each other are kept in a list, the last of
        // them renamed first: this called itself for each holder, and names
        // moved up by one -- "photo 1" to "photo 2", "photo 2" to "photo 3",
        // a thousand of them -- were a thousand calls deep on a thread whose
        // stack is half a megabyte on a Mac.)
        std::vector<size_t> chain;
        const auto          go = [&](size_t first) {
            chain.clear();
            for (size_t i = first; state[i] == 0 && !stopped;) {
                if (pairs[i].first == pairs[i].second) {
                    state[i] = 2;
                    break;
                }
                state[i] = 1;
                chain.push_back(i);
                if (holder[i] == kNone)
                    break;
                i = holder[i];
            }
            for (size_t k = chain.size(); k-- > 0;) {
                const size_t i = chain[k];
                const size_t h = holder[i];
                if (h != kNone && state[h] == 1) {
                    // A ring: the holder steps aside, and takes its own name when its turn comes.
                    PathStr temp;
                    do
                        temp = folder_of(now[h]) + ".filo-rename-" + std::to_string(::getpid()) + "-" + std::to_string(++temps);
                    while (!device && there(temp));
                    move_to(h, temp, false);
                }
                state[i] = !stopped && move_to(i, pairs[i].second, true) ? 2 : 3;
            }
        };
        for (size_t i = 0; i < n; ++i)
            go(i);
        // What could not be renamed is put back under the name it had.
        bool all = true;
        for (size_t i = 0; i < n; ++i) {
            if (state[i] == 2)
                continue;
            all = false;
            if (now[i] != pairs[i].first)
                move_to(i, pairs[i].first, false);
        }
        // Each renamed item's path after the whole batch: the folders above
        // it that were renamed too have their new names in it.
        std::unordered_map<PathStr, PathStr> new_leaf;   // a renamed item's old path -> its name now
        for (size_t i = 0; i < n; ++i)
            if (state[i] == 2 && now[i] != pairs[i].first)
                new_leaf.emplace(pairs[i].first, leaf_of(now[i]));
        std::vector<Pair> renamed;
        for (size_t i = 0; i < n; ++i) {
            if (state[i] != 2 || now[i] == pairs[i].first)
                continue;
            const PathStr& from = pairs[i].first;
            PathStr        after;
            size_t         at = 0;
            while (at < from.size()) {
                size_t end = from.find('/', at + 1);   // (each part with the '/' before it)
                if (end == PathStr::npos)
                    end = from.size();
                const auto it = new_leaf.find(from.substr(0, end));
                if (it != new_leaf.end())
                    after = folder_of(after + from.substr(at, end - at)) + it->second;
                else
                    after += from.substr(at, end - at);
                at = end;
            }
            renamed.push_back({ from, after });
        }
        // Filo's own watches follow the folders, the outermost first.
        if (hold.active())
            for (size_t i = n; i-- > 0;)
                if (state[i] == 2 && now[i] != pairs[i].first)
                    hold.moved(pairs[i].first, now[i]);
        hold.release();
        if (!all && !stopped && doer.skipped() == 0)
            say("Some items could not be renamed: their new names are already there");
        if (done)
            dil::post([done, renamed, all] { done(renamed, all); });
    });
}

} // namespace ops
} // namespace fx

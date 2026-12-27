# The edit that gave src/posix/ops_posix.cpp its phone branches: a new item, a
# rename and many renames on a device go to the phone engine (src/mtp.h), as
# src/win/ops.cpp has always sent them -- M8 brought phones to Linux and macOS
# and left these on the disk's own calls, which a device's path never answers.
# Kept as the edit's record; run once, from the repository's top.
import io

P = 'src/posix/ops_posix.cpp'
s = io.open(P, encoding='utf-8', newline='').read()
assert '\r\n' in s


def rep(a, b):
    global s
    a = a.replace('\n', '\r\n')
    b = b.replace('\n', '\r\n')
    assert s.count(a) == 1, (s.count(a), a[:70])
    s = s.replace(a, b)


rep('''// The clipboard's half is with the window system's (src/linux/bridge_linux.cpp).
#include "src/ops.h"

#include "src/bridge.h"
''', '''// The clipboard's half is with the window system's (src/linux/bridge_linux.cpp).
//
// An item on a phone or a camera (src/mtp.h) is the phone engine's to make
// and to rename: its path is no path of the disk's.
#include "src/ops.h"

#include "src/bridge.h"
#include "src/listing.h"
#include "src/mtp.h"
''')

rep('''#include <algorithm>
#include <cerrno>
''', '''#include <algorithm>
#include <atomic>
#include <cerrno>
''')

rep('''} // namespace

PathStr free_name(const PathStr& dir, const PathStr& stem, const PathStr& ext)
''', '''// A device's operation that did not work, with the device's own word for it.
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
''')

rep('''void new_item(const PathStr& dir, const PathStr& name, bool folder, MadeDone done)
{
    std::thread([dir, name, folder, done] {
        const PathStr path = in_dir(dir, name);
''', '''void new_item(const PathStr& dir, const PathStr& name, bool folder, MadeDone done)
{
    if (mtp::is_mtp(dir)) {
        std::thread([dir, name, folder, done] {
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
        }).detach();
        return;
    }
    std::thread([dir, name, folder, done] {
        const PathStr path = in_dir(dir, name);
''')

rep('''    std::thread([dir, stem, ext, folder, done] {
        std::lock_guard<std::mutex> g(g_new_m);
        pask::Doer doer(folder ? "New folder" : "New file", false, nullptr);
''', '''    std::thread([dir, stem, ext, folder, done] {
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
''')

rep('''void rename(const PathStr& path, const PathStr& new_name, Done done)
{
    std::thread([path, new_name, done] {
''', '''void rename(const PathStr& path, const PathStr& new_name, Done done)
{
    if (mtp::is_mtp(path)) {
        std::thread([path, new_name, done] {
            PathStr    made, error;
            const bool ok = mtp::rename(path, new_name, made, error);
            if (!ok)
                say_device_error("Could not rename to " + new_name, error);
            if (done)
                dil::post([done, ok] { done(ok); });
        }).detach();
        return;
    }
    std::thread([path, new_name, done] {
''')

rep('''        using Pair = std::pair<PathStr, PathStr>;
        watch::Hold hold;
        {
            std::vector<PathStr> from;
''', '''        using Pair = std::pair<PathStr, PathStr>;
        // A device's items are renamed by the engine (in their folder: a
        // rename never moves them); no watch of the disk's is on them.
        const bool  device = !pairs.empty() && mtp::is_mtp(pairs[0].first);
        watch::Hold hold;
        if (!device) {
            std::vector<PathStr> from;
''')

rep('''            const PathStr from = now[i];
            int           e    = 0;
            if (there(to) && !same_item(from, to))
''', '''            const PathStr from = now[i];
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
''')

rep('''                while (there(temp));
''', '''                while (!device && there(temp));
''')

io.open(P, 'w', encoding='utf-8', newline='').write(s)
print('ok')
